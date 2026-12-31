#include "patches/patches.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/patch_set.hpp"
#include "core/pattern.hpp"
#include "game/frame_clock.hpp"
#include "game/game_vars.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

// Ported from FusionFix's frameratevigilante.ixx (GPL-3.0), Copyright (c) ThirteenAG and contributors, who found
// these places and worked out the formulas. The implementation differs: wherever possible the game's own code keeps
// running and only the constant it reads is replaced by one that follows the frame rate.
// All of them give the original result at 30 FPS.

namespace ModernUnlock {

namespace {

using FrameClock::Mode;

PatchSet g_patches;
PatchSet g_hoodCameraPatches;
InlineHook g_hoodCameraHook;
InlineHook g_handbrakeHook;

uintptr_t Locate(const char* what, const char* pattern, ptrdiff_t offset = 0) {
    size_t hits = 0;
    const uintptr_t addr = Pattern::FindUnique(pattern, 0, &hits);
    if (!addr) {
        LOG_WARN("High-FPS fix '%s' skipped: code not matched uniquely (hits=%zu).", what, hits);
        return 0;
    }
    return addr + offset;
}

// `site` is an SSE instruction with a 32-bit address at +4. Makes it read `value` instead.
bool Repoint(uintptr_t site, const float* value) {
    return site && value && g_patches.Value(site + 4, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(value)));
}

// Makes the constant that the instruction at `site` reads follow the frame rate.
bool ScaleConstant(uintptr_t site, Mode mode) {
    return site && Repoint(site, FrameClock::PerFrameConstant(Pattern::ReadValue<const float*>(site + 4), mode));
}

void Report(const char* what, bool ok) {
    if (ok) {
        LOG_INFO("High-FPS fix active: %s.", what);
    } else {
        LOG_WARN("High-FPS fix incomplete: %s.", what);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Water: buoyancy pushes the water a fixed amount per frame; wakes and ripples appear every N frames.
// ---------------------------------------------------------------------------------------------------------------

void __cdecl OnAddWaterSpeed(HookContext* ctx, void*) { // (int x, int y, float speed, char)
    ctx->Stack<float>(0x0C) *= FrameClock::Scale();
}

void __cdecl OnModifyWaterSpeed(HookContext* ctx, void*) { // (int x, int y, float speed, float change, char)
    ctx->Stack<float>(0x10) *= FrameClock::Scale();
}

uint32_t ScaleInterval(uint32_t frames) {
    const float scale = std::min(FrameClock::Scale(), 1.0f);
    if (scale <= 0.0f || frames == 0 || frames > 100000) return frames;
    return std::max(1u, static_cast<uint32_t>(static_cast<float>(frames) / scale));
}

void __cdecl OnIntervalInEdi(HookContext* ctx, void*) { ctx->edi = ScaleInterval(ctx->edi); }
void __cdecl OnIntervalInEcx(HookContext* ctx, void*) { ctx->ecx = ScaleInterval(ctx->ecx); }

void InstallWater() {
    const uintptr_t add = Locate("water speed (add)",
        "83 3D ? ? ? ? ? 74 ? A1 ? ? ? ? 3B 05 ? ? ? ? 75 ? 83 3D ? ? ? ? ? 74 ? 33 C0 EB ? B8 ? ? ? ? 3A 44 24");
    const uintptr_t modify = Locate("water speed (modify)",
        "83 3D ? ? ? ? ? 74 ? A1 ? ? ? ? 3B 05 ? ? ? ? 75 ? 83 3D ? ? ? ? ? 74 ? 33 C0 EB ? B8 ? ? ? ? 8A 4C 24");
    bool ok = add && modify && g_patches.Mid(add, &OnAddWaterSpeed, 7) && g_patches.Mid(modify, &OnModifyWaterSpeed, 7);

    // xor edx,edx; div edi; test edx,edx
    const uintptr_t downwash = Locate("helicopter downwash", "33 D2 F7 F7 85 D2 75");
    ok = downwash && g_patches.Mid(downwash, &OnIntervalInEdi, 6) && ok;
    // add eax,[ebp+0C]; div ecx
    const uintptr_t wake = Locate("boat wake", "03 45 ? F7 F1 85 D2 75 ? 8B 45");
    ok = wake && g_patches.Mid(wake, &OnIntervalInEcx, 5) && ok;
    // add eax,[esp+24]; div ecx
    const uintptr_t swim = Locate("swimming ripples", "03 44 24 ? F7 F1 85 D2 0F 85 ? ? ? ? FF 74 24");
    ok = swim && g_patches.Mid(swim, &OnIntervalInEcx, 6) && ok;
    Report("water, wakes and ripples", ok);
}

// ---------------------------------------------------------------------------------------------------------------
// Helicopters
// ---------------------------------------------------------------------------------------------------------------

void __cdecl OnRearRotorDamage(HookContext* ctx, void*) {
    ctx->xmm2.f32[0] *= FrameClock::Scale();
}

void InstallHelicopters() {
    bool ok = ScaleConstant(Locate("main rotor damage", "F3 0F 59 15 ? ? ? ? F3 0F 58 D0 F3 0F 10 87"), Mode::Linear);
    ok = ScaleConstant(Locate("tail damage", "F3 0F 59 0D ? ? ? ? F3 0F 59 4C 24 ? F3 0F 5C C1"), Mode::Linear) && ok;
    ok = ScaleConstant(Locate("main rotor speed", "F3 0F 59 05 ? ? ? ? F3 0F 59 C4 F3 0F 5C C8"), Mode::Linear) && ok;
    ok = ScaleConstant(Locate("rear rotor speed", "F3 0F 59 1D ? ? ? ? F3 0F 10 87 ? ? ? ? F3 0F 59 DC"), Mode::Linear) && ok;
    const uintptr_t rear = Locate("rear rotor damage", "F3 0F 59 D0 F3 0F 10 44 24 ? F3 0F 59 05 ? ? ? ? F3 0F 58 D0");
    ok = rear && g_patches.Mid(rear, &OnRearRotorDamage, 10) && ok;
    // add ecx,[frame counter]
    const uintptr_t lights = Locate("blinking lights", "03 0D ? ? ? ? F3 0F 10 0D");
    ok = lights && g_patches.Value(lights + 2, FrameClock::LogicalFrameCount()) && ok;
    Report("helicopter rotors and lights", ok);
}

// ---------------------------------------------------------------------------------------------------------------
// Camera shake: every frame adds a random push to the camera's angular speed, so more frames shook it more, and
// a rounding error switched the stronger jolts off above 30 FPS.
// ---------------------------------------------------------------------------------------------------------------

float g_savedShakeSpeed[3]{};
constexpr size_t kShakeSpeedOffset = 0x70;

void __cdecl OnShakeBegin(HookContext* ctx, void*) {
    std::memcpy(g_savedShakeSpeed, reinterpret_cast<const void*>(ctx->ecx + kShakeSpeedOffset), sizeof(g_savedShakeSpeed));
}

// XMM0 = frame length in 1/30 s, about to be cut to a whole number and multiplied with the chance of a jolt.
void __cdecl OnShakeJoltChance(HookContext* ctx, void*) {
    if (ctx->xmm0.f32[0] > 0.0f && ctx->xmm0.f32[0] < 1.0f) ctx->xmm0.f32[0] = 1.0f;
}

// EDI = the shaker; the random pushes are in, the angles not moved yet. Keep the pushes only 30 times a second.
void __cdecl OnShakeIntegrate(HookContext* ctx, void*) {
    if (!FrameClock::StepThisFrame()) {
        std::memcpy(reinterpret_cast<void*>(ctx->edi + kShakeSpeedOffset), g_savedShakeSpeed, sizeof(g_savedShakeSpeed));
    }
}

bool InstallShake() {
    const uintptr_t begin = Locate("camera shake", "55 8B EC 83 E4 ? 83 EC ? 56 57 8B F9 F3 0F 10 05");
    if (!begin) return false;
    // cvttss2si esi,[edi+98] / cvttss2si eax,xmm0 / imul esi,eax
    const uintptr_t chance = Pattern::FindInRange(begin, 0x400, "F3 0F 2C B7 98 00 00 00 F3 0F 2C C0 0F AF F0");
    // movss xmm0,[edi+70] / movss xmm1,[edi+74] / movss xmm3,[esp+28]
    const uintptr_t integrate = Pattern::FindInRange(begin, 0x480, "F3 0F 10 47 70 F3 0F 10 4F 74 F3 0F 10 5C 24");
    if (!chance || !integrate) {
        LOG_WARN("High-FPS fix 'camera shake' skipped: unexpected code.");
        return false;
    }
    return g_patches.Mid(begin, &OnShakeBegin, 6) && g_patches.Mid(chance, &OnShakeJoltChance, 8) &&
           g_patches.Mid(integrate, &OnShakeIntegrate, 5);
}

// ---------------------------------------------------------------------------------------------------------------
// Bonnet camera: a spring that is simulated once per frame. It now runs in steps of 1/30 s, and what is drawn
// moves smoothly from one step to the next.
// ---------------------------------------------------------------------------------------------------------------

float g_springStep = 1.0f / 30.0f; // read by the game's function in place of the real frame time
float g_springRate = 30.0f;

struct SpringState {
    uintptr_t camera = 0;
    uint32_t lastUse = 0;
    float accumulator = 0.0f;
    float previous[3]{};
};
std::array<SpringState, 8> g_springs{};
uint32_t g_springUse = 0;

SpringState& SpringFor(uintptr_t camera) {
    SpringState* oldest = &g_springs[0];
    for (SpringState& s : g_springs) {
        if (s.camera == camera) {
            s.lastUse = ++g_springUse;
            return s;
        }
        if (s.lastUse < oldest->lastUse) oldest = &s;
    }
    *oldest = SpringState{};
    oldest->camera = camera;
    oldest->lastUse = ++g_springUse;
    std::memcpy(oldest->previous, reinterpret_cast<const void*>(camera + 0x2C0), sizeof(oldest->previous));
    return *oldest;
}

void __fastcall HookedSprungMounting(uintptr_t camera, void*, void* vehicle, float* offset, float* position, float amount) {
    using Fn = void(__thiscall*)(uintptr_t, void*, float*, float*, float);
    const auto original = g_hoodCameraHook.Original<Fn>();
    const auto* spring = reinterpret_cast<const float*>(camera + 0x2C0);

    SpringState& s = SpringFor(camera);
    const float dt = *GetGameVars().pTimeStep;
    if (std::isfinite(dt) && dt > 0.0f) s.accumulator = std::min(s.accumulator + dt, 0.5f);
    while (s.accumulator >= g_springStep) {
        s.accumulator -= g_springStep;
        std::memcpy(s.previous, spring, sizeof(s.previous));
        alignas(16) float unused[4]{};
        original(camera, vehicle, offset, unused, 0.0f);
    }

    const float t = s.accumulator * g_springRate;
    for (int i = 0; i < 3; ++i) {
        position[i] += (s.previous[i] + (spring[i] - s.previous[i]) * t) * amount;
    }
}

bool InstallHoodCamera() {
    const auto& gv = GetGameVars();
    const uintptr_t fn = Locate("bonnet camera", "55 8B EC 83 E4 ? 83 EC ? F3 0F 10 05 ? ? ? ? 56 8B 75 ? 57 6A");
    if (!fn) return false;
    const uintptr_t end = Pattern::FindInRange(fn, 0x500, "8B E5 5D C2 10 00");
    if (!end || Pattern::ReadValue<const float*>(fn + 13) != gv.pTimeStep) {
        LOG_WARN("High-FPS fix 'bonnet camera' skipped: unexpected code.");
        return false;
    }
    const size_t size = end - fn;
    if (g_hoodCameraPatches.RepointOperands(fn + 9, size - 9, gv.pTimeStep, &g_springStep) == 1 &&
        g_hoodCameraPatches.RepointOperands(fn + 9, size - 9, gv.pTimeStep + 1, &g_springRate) == 1 &&
        g_hoodCameraHook.Install(fn, reinterpret_cast<void*>(&HookedSprungMounting), 6)) {
        return true;
    }
    g_hoodCameraPatches.RemoveAll(); // half of it would be worse than none
    return false;
}

// Degrees the camera swings per frame during handbrake turns.
double __fastcall HookedHandbrakeSwing(void* self, void*, void* vehicle, int a3) {
    using Fn = float(__thiscall*)(void*, void*, int);
    return static_cast<double>(g_handbrakeHook.Original<Fn>()(self, vehicle, a3)) * FrameClock::Scale();
}

bool InstallHandbrake() {
    const uintptr_t fn = Locate("handbrake camera", "55 8B EC 83 E4 ? 83 EC ? 83 3D ? ? ? ? ? 56 57 89 4C 24 ? C7 44 24");
    return fn && g_handbrakeHook.Install(fn, reinterpret_cast<void*>(&HookedHandbrakeSwing), 6);
}

// ---------------------------------------------------------------------------------------------------------------
// Aiming
// ---------------------------------------------------------------------------------------------------------------

void __cdecl OnAimCrouchRate(HookContext* ctx, void*) {
    const auto& gv = GetGameVars();
    const float* step = gv.pCamTimeStep ? gv.pCamTimeStep : gv.pTimeStep;
    if (std::isfinite(*step) && *step > 0.0f && *step < 0.5f) {
        ctx->xmm2.f32[0] = FrameClock::ScaleValue(ctx->xmm2.f32[0], Mode::Smooth, *step * 30.0f);
    }
}

void InstallAiming() {
    bool ok = ScaleConstant(Locate("aim zoom", "F3 0F 10 15 ? ? ? ? F3 0F 59 CA F3 0F 58 4E"), Mode::Smooth);
    ok = ScaleConstant(Locate("melee zoom", "F3 0F 59 0D ? ? ? ? F3 0F 58 4C 24 ? F3 0F 11 49"), Mode::Smooth) && ok;
    const uintptr_t crouch = Locate("crouch aim",
        "F3 0F 10 80 F4 01 00 00 F3 0F 5C C8 F3 0F 59 CA F3 0F 58 C8 F3 0F 11 4C 24");
    ok = crouch && g_patches.Mid(crouch, &OnAimCrouchRate, 8) && ok;
    Report("aim zoom and crouch aim camera", ok);
}

// ---------------------------------------------------------------------------------------------------------------
// Drunk driving
// ---------------------------------------------------------------------------------------------------------------

// addss xmm1,[edi+1084] follows: the wheel's drift is added every frame.
void __cdecl OnDrunkSteering(HookContext* ctx, void*) {
    ctx->xmm1.f32[0] += *reinterpret_cast<const float*>(ctx->edi + 0x1084) * (FrameClock::Scale() - 1.0f);
}

void InstallDrunkDriving() {
    const uintptr_t car = Locate("drunk car", "F3 0F 58 8F 84 10 00 00 0F 2F C8");
    bool ok = car && g_patches.Mid(car, &OnDrunkSteering, 8);
    ok = ScaleConstant(Locate("drunk bike", "F3 0F 59 15 ? ? ? ? F3 0F 10 05 ? ? ? ? F3 0F 58 96"), Mode::Linear) && ok;
    Report("drunk driving", ok);
}

// ---------------------------------------------------------------------------------------------------------------
// Ladders: turning towards the ladder had to be more exact (0.02) than walking up to it (0.1), and at high FPS
// that order of things made the climb hang.
// ---------------------------------------------------------------------------------------------------------------

const float g_ladderHeading = 0.1f;

void InstallLadders() {
    Report("ladder climbing", Repoint(Locate("ladders",
        "F3 0F 10 05 ? ? ? ? 83 EC ? 8B C8 F3 0F 11 44 24 ? F3 0F 10 44 24 ? C7 44 24 ? ? ? ? ? F3 0F 11 04 24 "
        "E8 ? ? ? ? EB"), &g_ladderHeading));
}

// ---------------------------------------------------------------------------------------------------------------
// SLIDE_OBJECT: scripts move doors, lifts and cranes by a distance per frame.
// ---------------------------------------------------------------------------------------------------------------

using SlideObjectFn = bool(__cdecl*)(int object, float x, float y, float z, float xs, float ys, float zs, bool flag);
SlideObjectFn g_slideObject = nullptr;

bool __cdecl ScaledSlideObject(int object, float x, float y, float z, float xs, float ys, float zs, bool flag) {
    const float f = FrameClock::Scale();
    return g_slideObject(object, x, y, z, xs * f, ys * f, zs * f, flag);
}

void InstallScriptedObjects() {
    // push handler; push hash of SLIDE_OBJECT
    const uintptr_t reg = Locate("SLIDE_OBJECT", "68 ? ? ? ? 68 DF 6E B7 11");
    if (!reg) return;
    const auto handler = Pattern::ReadValue<uintptr_t>(reg + 1);
    const uintptr_t call = Pattern::FindInRange(handler, 0x80, "E8 ? ? ? ? 0F B6 C8");
    if (call) g_slideObject = reinterpret_cast<SlideObjectFn>(Pattern::ResolveRel32(call));
    Report("objects moved by scripts", call && g_patches.Call(call, reinterpret_cast<const void*>(&ScaledSlideObject)));
}

// ---------------------------------------------------------------------------------------------------------------
// Interface
// ---------------------------------------------------------------------------------------------------------------

const float g_loadingClock = 33.3f; // the PC version uses 66.6, which doubles the speed the art was made for
const float g_msPerStep = 1000.0f / 30.0f;
const float g_one = 1.0f;
const float* g_loadingStepY = nullptr;

// addss xmm5,xmm4 follows; XMM4 is a fixed step where the other axis uses one scaled by time.
void __cdecl OnLoadingScreenY(HookContext* ctx, void*) {
    ctx->xmm5.f32[0] += *g_loadingStepY - ctx->xmm4.f32[0];
}

// addss xmm1,[constant] follows; [esp+34] = seconds since the last loading frame.
void __cdecl OnLoadingSparks(HookContext* ctx, void* constant) {
    ctx->xmm1.f32[0] += *static_cast<const float*>(constant) * (ctx->Stack<float>(0x34) * g_msPerStep - 1.0f);
}

void InstallInterface() {
    // mov ecx,[frame counter]
    const uintptr_t spinner = Locate("saving spinner", "8B 0D ? ? ? ? F3 0F 11 44 24 ? 39 0D");
    Report("saving spinner", spinner && g_patches.Value(spinner + 2, FrameClock::LogicalFrameCount()));

    // The radar updates every 30 ms and zooms a fixed amount each time. Update it every frame instead.
    {
        const uintptr_t gate = Locate("radar", "0F 86 ? ? ? ? F3 0F 10 15 ? ? ? ? 0F 2E CA");
        const uintptr_t out = Locate("radar zoom out", "F3 0F 58 15 ? ? ? ? 0F 2F CA EB");
        const uintptr_t in = Locate("radar zoom in", "F3 0F 5C 15 ? ? ? ? 0F 2F D1 76 ? 0F 28 CA");
        Report("radar zoom", gate && out && in && ScaleConstant(out, Mode::Linear) && ScaleConstant(in, Mode::Linear) &&
                                 g_patches.Nop(gate, 6));
    }

    // Loading screen art
    {
        const uintptr_t stepped = Locate("loading art", "F3 0F 58 2D ? ? ? ? F3 0F 11 AC 18");
        const uintptr_t fixedStep = Locate("loading art, other axis", "F3 0F 58 EC F3 0F 11 AC 18");
        const uintptr_t clock1 = Locate("loading art clock", "F3 0F 59 0D ? ? ? ? C7 84 18");
        const uintptr_t clock2 = Locate("loading art clock 2", "F3 0F 59 25 ? ? ? ? C7 84 18");
        bool ok = stepped && fixedStep && clock1 && clock2;
        if (ok) {
            g_loadingStepY = Pattern::ReadValue<const float*>(stepped + 4);
            ok = g_patches.Mid(fixedStep, &OnLoadingScreenY, 13) && Repoint(clock1, &g_loadingClock) &&
                 Repoint(clock2, &g_loadingClock);
        }
        Report("loading screen art", ok);
    }

    // Loading text: "flash" in IV and TLAD, sparks in TBoGT
    {
        const uintptr_t extra = Locate("loading text", "F3 0F 10 05 ? ? ? ? F3 0F 58 C1 F3 0F 11 05 ? ? ? ? EB");
        const uintptr_t flash = Locate("loading text flash",
            "F3 0F 10 44 24 34 F3 0F 59 05 ? ? ? ? F3 0F 59 05 ? ? ? ? F3 0F 59 05 ? ? ? ? F3 0F 58 05");
        const uintptr_t sparks = Locate("loading text sparks", "F3 0F 58 0D ? ? ? ? 0F 5B C0 F3 0F 11 0D");
        const bool ok = extra && flash && sparks && g_patches.Nop(extra, 20) && Repoint(flash + 6, &g_msPerStep) &&
                        Repoint(flash + 14, &g_one) &&
                        g_patches.Mid(sparks, &OnLoadingSparks, 8, Pattern::ReadValue<float*>(sparks + 4));
        Report("loading screen text", ok);
    }
}

} // namespace

void InstallHighFpsExtras() {
    const auto& cfg = Config::Get();
    if (cfg.companion) return;
    if (!FrameClock::IsInstalled()) {
        LOG_WARN("The [HighFPS] fixes need the per-frame clock, which could not be installed; they are off.");
        return;
    }
    if (cfg.fixWater) InstallWater();
    if (cfg.fixHelicopters) InstallHelicopters();
    if (cfg.fixCameraShake) {
        Report("camera shake", InstallShake());
        Report("bonnet camera", InstallHoodCamera());
        Report("handbrake camera swing", InstallHandbrake());
    }
    if (cfg.fixAimZoom) InstallAiming();
    if (cfg.fixDrunkDriving) InstallDrunkDriving();
    if (cfg.fixLadders) InstallLadders();
    if (cfg.fixScriptedObjects) InstallScriptedObjects();
    if (cfg.fixInterface) InstallInterface();
}

void RemoveHighFpsExtras() {
    g_hoodCameraHook.Remove();
    g_handbrakeHook.Remove();
    g_hoodCameraPatches.RemoveAll();
    g_patches.RemoveAll();
    g_springs = {};
    g_springUse = 0;
    g_slideObject = nullptr;
    g_loadingStepY = nullptr;
}

} // namespace ModernUnlock
