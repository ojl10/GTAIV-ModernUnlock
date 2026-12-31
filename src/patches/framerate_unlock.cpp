#include "patches/patches.hpp"
#include "patches/timing_utils.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/frame_clock.hpp"
#include "game/game_vars.hpp"
#include "game/scripts.hpp"
#include "runtime/frame_loop.hpp"
#include "runtime/pacing.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Code patterns and several of these fixes come from FusionFix (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock {

namespace {

MidHook g_refreshRateHook;
MidHook g_minigameHook;
MidHook g_scriptTimerHook;
MidHook g_followPedAutoCenterHook;
MidHook g_crouchZHook;
std::vector<MidHook> g_clockHooks;
InlineHook g_physicsUpdateHook;
InlineHook g_processStaticCounterHook;
InlineHook g_decreasePinnedDownHook;

uintptr_t g_vanillaLimiterPatchAddr = 0;
uint8_t g_vanillaLimiterOrigBytes[9]{};

uintptr_t g_ingameLoadPatchAddr = 0;
uint8_t g_ingameLoadOrigBytes[5]{};

uintptr_t g_initLoadPatchAddr = 0;
uint8_t g_initLoadOrigBytes[4]{};

uintptr_t g_vehAutoCenter1Addr = 0;
uint8_t g_vehAutoCenter1Orig[2]{};

uintptr_t g_vehAutoCenter2Addr = 0;
uint8_t g_vehAutoCenter2Orig = 0;

uintptr_t g_copBlipPatchAddr = 0;
uint8_t g_copBlipOrigBytes[4]{};

int32_t* g_pDiMouseAxisX = nullptr;
int32_t* g_pDiMouseAxisY = nullptr;
uint32_t g_lastMouseMoveMs = 0;
bool g_hasMouseMoved = false;

// Static constant 0.0f pointed to by patched initial loading screen timer check
alignas(16) float g_zeroFloat = 0.0f;

// Takes the place of the game's own limiter. Frames are paced right before Present; this only steps in when
// Present could not be hooked.
void __cdecl FallbackLimitFrame() {
    if (!FrameLoop::IsHooked()) {
        Pacing::OnFrame();
    }
}

void __cdecl OnSetRefreshRate(HookContext* ctx, void*) {
    Pacing::SetRefreshRate(static_cast<int32_t>(ctx->eax));
}

// Replaces vanilla loading-screen frame-sync compare function to uncap in-game loading screens
// and track loadingRenderActive accurately.
bool __cdecl HookedLoadingScreenCompare(uint32_t* a1, uint32_t* a2) {
    auto& gv = GetGameVars();
    gv.loadingRenderActive.store(false, std::memory_order_relaxed);

    if (!a1[2] && !a2[2]) {
        bool same = (*a1 == *a2) && (*a1 != 0);
        gv.loadingRenderActive.store(same, std::memory_order_relaxed);
        return *a1 == *a2;
    }
    if (a1[2] != a2[2] || a1[0] != a2[0] || a1[1] != a2[1]) {
        return false;
    }

    gv.loadingRenderActive.store(true, std::memory_order_relaxed);
    return true;
}

// SET_MINIGAME_IN_PROGRESS(true), EAX = the calling script thread. The pool, bowling, air hockey, arm wrestling,
// darts and drinking games misbehave at high FPS.
void __cdecl OnSetMinigameInProgress(HookContext* ctx, void* userData) {
    static const char* const kMinigames[] = { "pool", "air_hockey", "arm_wrestling", "bowl", "drinking", "darts" };
    char name[Scripts::kNameSize]{};
    if (!Scripts::ReadName(ctx->eax, name)) return;

    bool matched = false;
    for (const char* minigame : kMinigames) {
        matched = matched || Config::WildcardMatch((std::string("*") + minigame + "*").c_str(), name);
    }
    Pacing::SetMinigame(matched, static_cast<const uint32_t*>(userData));
    LOG_DEBUG("Minigame script '%s' started%s.", name, matched ? "; the minigame FPS cap applies" : "");
}

// ============================================================================
// Fractional Millisecond Clock Carry (Root Fix for Infinite Loading Screens)
// ============================================================================
namespace MillisecondCarry {

constexpr size_t kMaxClocks = 8;
float g_clockRemainders[kMaxClocks]{};
float g_scriptRemainder = 0.0f;
int32_t g_scriptCarry = 0;
uint32_t g_lastScriptFrame = UINT32_MAX;

void Reset() {
    std::memset(g_clockRemainders, 0, sizeof(g_clockRemainders));
    g_scriptRemainder = 0.0f;
    g_scriptCarry = 0;
    g_lastScriptFrame = UINT32_MAX;
}

void __cdecl OnTimerTruncate(HookContext* ctx, void* userData) {
    if (!ctx) return;
    const size_t idx = reinterpret_cast<size_t>(userData);
    if (idx >= kMaxClocks) return;

    int32_t wholeMs = static_cast<int32_t>(ctx->eax);
    int32_t carry = TimingUtils::AccumulateCarry(g_clockRemainders[idx], ctx->xmm0.f32[0], wholeMs);
    ctx->eax = static_cast<uint32_t>(wholeMs + carry);
}

void __cdecl OnScriptTimerTruncate(HookContext* ctx, void*) {
    if (!ctx) return;
    auto& gv = GetGameVars();
    uint32_t frame = gv.pFrameCount ? *gv.pFrameCount : 0;
    if (g_lastScriptFrame != frame) {
        g_lastScriptFrame = frame;
        g_scriptCarry = TimingUtils::AccumulateCarry(g_scriptRemainder, ctx->xmm0.f32[0], static_cast<int32_t>(ctx->eax));
    }
    ctx->eax = static_cast<uint32_t>(static_cast<int32_t>(ctx->eax) + g_scriptCarry);
}

} // namespace MillisecondCarry

// ============================================================================
// High-FPS Physics Sub-Step Clamping (CPhysics::Update)
// ============================================================================
// Mirrors vanilla CPhysics::Update while flooring PreSimUpdate / PostSimUpdate
// slice delta time at 1/150 s (when > 1e-6f) to prevent vehicle/ragdoll overshooting above 120 FPS.
void __stdcall HookedPhysicsUpdate() {
    auto& gv = GetGameVars();
    if (!gv.fnScanForBuildings || !gv.fnUpdateRequestList || !gv.fnResetNumPoolGameCollisions ||
        !gv.fnPreSimUpdate || !gv.fnSimUpdate || !gv.fnIterateOverManifolds || !gv.fnPostSimUpdate ||
        !gv.pProcessControlList || !gv.pNumTimeSlices || !gv.pTimeStep) {
        return;
    }

    gv.fnScanForBuildings();
    gv.fnUpdateRequestList();

    constexpr uintptr_t kMinValidPtr = 0x10000;
    uintptr_t node = static_cast<uintptr_t>(*gv.pProcessControlList);
    while (node >= kMinValidPtr) {
        uint32_t* entity = *reinterpret_cast<uint32_t**>(node);
        node = *reinterpret_cast<uintptr_t*>(node + 4);
        if (reinterpret_cast<uintptr_t>(entity) >= kMinValidPtr) {
            uint32_t flags = (entity[10] >> 6) & 0xF;
            if (flags > 1 && flags < 5) {
                auto vtable = *reinterpret_cast<uintptr_t**>(entity);
                if (reinterpret_cast<uintptr_t>(vtable) >= kMinValidPtr) {
                    using ProcessControlFn = void(__thiscall*)(uint32_t*);
                    auto fn = reinterpret_cast<ProcessControlFn>(vtable[256 / sizeof(uintptr_t)]);
                    if (reinterpret_cast<uintptr_t>(fn) >= kMinValidPtr) {
                        fn(entity);
                    }
                }
            }
        }
    }

    gv.fnResetNumPoolGameCollisions();

    const int slices = *gv.pNumTimeSlices;
    if (slices <= 0) return;

    const float rawSliceDt = (*gv.pTimeStep) * (1.0f / static_cast<float>(slices));
    if (!std::isfinite(rawSliceDt)) return;

    const float clampedPrePostDt = (rawSliceDt > 1e-6f) ? std::max(rawSliceDt, 1.0f / 150.0f) : rawSliceDt;

    for (int i = 0; i < slices; ++i) {
        gv.fnPreSimUpdate(clampedPrePostDt, i);
        gv.fnSimUpdate(rawSliceDt);
        gv.fnIterateOverManifolds();
        gv.fnPostSimUpdate(i, clampedPrePostDt);
    }
}

// ============================================================================
// High-FPS AI Navigation, Traffic & Police Fixes (CPedIntelligence)
// ============================================================================
namespace PedAiFixes {

constexpr size_t kTableSize = 2048; // power of 2
constexpr size_t kMaxProbe = 16;
constexpr uint32_t kStaleFrames = 600;

struct Slot {
    uintptr_t key = 0;
    uint32_t lastFrame = 0;
    float staticAcc = 0.0f;
    float pinnedDecay = 0.0f;
};

Slot g_slots[kTableSize]{};

void Reset() {
    for (auto& s : g_slots) {
        s = Slot{};
    }
}

Slot* FindOrCreateSlot(uintptr_t key, uint32_t curFrame) {
    if (!key) return nullptr;
    size_t idx = ((key >> 4) ^ (key >> 13)) & (kTableSize - 1);
    Slot* recyclable = nullptr;

    for (size_t i = 0; i < kMaxProbe; ++i) {
        Slot& s = g_slots[(idx + i) & (kTableSize - 1)];
        if (s.key == key) {
            s.lastFrame = curFrame;
            return &s;
        }
        if (s.key == 0) {
            s.key = key;
            s.lastFrame = curFrame;
            s.staticAcc = 0.0f;
            s.pinnedDecay = 0.0f;
            return &s;
        }
        if (!recyclable && (curFrame - s.lastFrame) > kStaleFrames) {
            recyclable = &s;
        }
    }

    if (recyclable) {
        recyclable->key = key;
        recyclable->lastFrame = curFrame;
        recyclable->staticAcc = 0.0f;
        recyclable->pinnedDecay = 0.0f;
        return recyclable;
    }
    return nullptr;
}

// Gates CPedIntelligence::ProcessStaticCounter to 30 Hz so AI drivers & NPCs don't hit
// their 30-attempt stuck threshold in ~0.15 s at 200 FPS and abort pathfinding (traffic jams).
void __fastcall HookedProcessStaticCounter(void* _this, void* edx) {
    using OrigFn = void(__fastcall*)(void*, void*);
    auto orig = g_processStaticCounterHook.Original<OrigFn>();
    auto& gv = GetGameVars();
    if (!orig) return;

    const float dt = gv.pTimeStep ? *gv.pTimeStep : 0.0f;
    constexpr float kStep30Hz = 1.0f / 30.0f;
    if (!std::isfinite(dt) || dt <= 0.0f || dt >= kStep30Hz) {
        orig(_this, edx);
        return;
    }

    const uint32_t curFrame = gv.pFrameCount ? *gv.pFrameCount : 0;
    Slot* slot = FindOrCreateSlot(reinterpret_cast<uintptr_t>(_this), curFrame);
    if (!slot) {
        orig(_this, edx);
        return;
    }

    slot->staticAcc = std::min(slot->staticAcc + dt, 0.1f);
    if (slot->staticAcc >= kStep30Hz) {
        slot->staticAcc -= kStep30Hz;
        orig(_this, edx);
    }
}

// Accumulates fractional pinned-down decay above 30 FPS so cops and enemy NPCs don't
// stay permanently pinned in cover when (fTimeStep * 30.0f) truncates to 0.
void __fastcall HookedDecreaseAmountPinnedDown(void* _this, void* edx, float fAmount) {
    using OrigFn = void(__fastcall*)(void*, void*, float);
    auto orig = g_decreasePinnedDownHook.Original<OrigFn>();
    if (!orig) return;

    if (!std::isfinite(fAmount) || fAmount <= 0.0f || fAmount >= 1.0f) {
        orig(_this, edx, fAmount);
        return;
    }

    auto& gv = GetGameVars();
    const uint32_t curFrame = gv.pFrameCount ? *gv.pFrameCount : 0;
    Slot* slot = FindOrCreateSlot(reinterpret_cast<uintptr_t>(_this), curFrame);
    if (!slot) {
        orig(_this, edx, fAmount);
        return;
    }

    slot->pinnedDecay += fAmount;
    const int wholePts = static_cast<int>(slot->pinnedDecay);
    if (wholePts > 0) {
        slot->pinnedDecay -= static_cast<float>(wholePts);
        orig(_this, edx, static_cast<float>(wholePts));
    }
}

} // namespace PedAiFixes

// ============================================================================
// High-FPS Camera Fixes
// ============================================================================
void __cdecl OnFollowPedAutoCenter(HookContext* ctx, void*) {
    if (!ctx) return;
    const int32_t delayMs = Config::Get().cameraAutoCenterDelayMs;
    if (delayMs == 0) return;

    if (delayMs < 0) {
        ctx->xmm1.f32[0] = 0.0f;
        return;
    }

    const int32_t mx = g_pDiMouseAxisX ? *g_pDiMouseAxisX : 0;
    const int32_t my = g_pDiMouseAxisY ? *g_pDiMouseAxisY : 0;
    auto& gv = GetGameVars();
    const uint32_t nowMs = gv.pTimeInMs ? *gv.pTimeInMs : GetTickCount();

    if (mx != 0 || my != 0) {
        g_lastMouseMoveMs = nowMs;
        g_hasMouseMoved = true;
    }

    if (g_hasMouseMoved && (nowMs - g_lastMouseMoveMs) < static_cast<uint32_t>(delayMs)) {
        ctx->xmm1.f32[0] = 0.0f;
    }
}

void __cdecl OnCrouchZRate(HookContext* ctx, void*) {
    if (!ctx) return;
    auto& gv = GetGameVars();
    const float* step = gv.pCamTimeStep ? gv.pCamTimeStep : gv.pTimeStep;
    if (!step) return;
    const float dt = *step;
    float& rate = ctx->xmm2.f32[0];
    if (std::isfinite(dt) && dt > 0.0f && dt < 0.5f && rate > 0.0f && rate < 1.0f) {
        rate = 1.0f - std::pow(1.0f - rate, dt * 30.0f);
    }
}

void InstallAiAndTrafficFixes() {
    // 1. CPedIntelligence::ProcessStaticCounter (prologue: 83 EC 08 56 8B F1 -> 6 bytes)
    {
        size_t hitCount = 0;
        uintptr_t addr = Pattern::FindUnique("83 EC ? 56 8B F1 57 8B 46 ? C7 44 24", 0, &hitCount);
        if (addr) {
            if (g_processStaticCounterHook.Install(addr, reinterpret_cast<void*>(&PedAiFixes::HookedProcessStaticCounter), 6)) {
                LOG_INFO("Hooked CPedIntelligence::ProcessStaticCounter at 0x%08X (30 Hz AI/traffic navigation fix).",
                         static_cast<uint32_t>(addr));
            }
        } else {
            LOG_WARN("CPedIntelligence::ProcessStaticCounter pattern not matched uniquely (hits=%zu).", hitCount);
        }
    }

    // 2. CPedIntelligence::DecreaseAmountPinnedDown (prologue: F3 0F 2C 44 24 04 -> 6 bytes)
    {
        size_t hitCount = 0;
        uintptr_t addr = Pattern::FindUnique("F3 0F 2C 44 24 04 0F BE 91 ? ? ? ? 0F BE C0 2B D0", 0, &hitCount);
        if (addr) {
            if (g_decreasePinnedDownHook.Install(addr, reinterpret_cast<void*>(&PedAiFixes::HookedDecreaseAmountPinnedDown), 6)) {
                LOG_INFO("Hooked CPedIntelligence::DecreaseAmountPinnedDown at 0x%08X (high-FPS police/combat AI fix).",
                         static_cast<uint32_t>(addr));
            }
        } else {
            LOG_WARN("CPedIntelligence::DecreaseAmountPinnedDown pattern not matched uniquely (hits=%zu).", hitCount);
        }
    }

    // 3. Police chase blip: flashes by the frame counter; make it use one that runs at 30 per second
    if (FrameClock::IsInstalled()) {
        size_t hitCount = 0;
        uintptr_t blipSite = Pattern::FindUnique("A1 ? ? ? ? 6B C0 ? 53", 0, &hitCount);
        if (blipSite) {
            std::memcpy(g_copBlipOrigBytes, reinterpret_cast<const void*>(blipSite + 1), sizeof(g_copBlipOrigBytes));
            if (Pattern::WriteValue<uint32_t*>(blipSite + 1, FrameClock::LogicalFrameCount())) {
                g_copBlipPatchAddr = blipSite + 1;
                LOG_INFO("Fixed cop chase radar blip animation speed at 0x%08X.", static_cast<uint32_t>(blipSite));
            }
        } else {
            LOG_WARN("Cop chase radar blip pattern not matched uniquely (hits=%zu).", hitCount);
        }
    }
}

void InstallCameraFixes() {
    // Resolve DirectInput mouse delta globals (for detecting independent mouse turning while running)
    {
        size_t hitCount = 0;
        uintptr_t mousePat = Pattern::FindUnique("74 3D C7 05", 0, &hitCount);
        if (mousePat) {
            g_pDiMouseAxisX = Pattern::ReadValue<int32_t*>(mousePat + 4);
            g_pDiMouseAxisY = Pattern::ReadValue<int32_t*>(mousePat + 14);
            LOG_DEBUG("Resolved DirectInput mouse deltas: X=0x%08X Y=0x%08X.",
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_pDiMouseAxisX)),
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_pDiMouseAxisY)));
        }
    }

    // 1. CCamFollowPed::Process auto-centering suppression while running & turning camera independently
    //    Instruction: F3 0F 11 4C 24 60 (movss [esp+0x60], xmm1 -> 6 bytes)
    if (Config::Get().cameraAutoCenterDelayMs != 0) {
        size_t hitCount = 0;
        uintptr_t acSite = Pattern::FindUnique("F3 0F 11 4C 24 ? 85 DB 74", 0, &hitCount);
        if (acSite) {
            if (g_followPedAutoCenterHook.Install(acSite, &OnFollowPedAutoCenter, 6)) {
                LOG_INFO("Hooked CCamFollowPed auto-centering at 0x%08X (DelayMs=%d).",
                         static_cast<uint32_t>(acSite), Config::Get().cameraAutoCenterDelayMs);
            }
        } else {
            LOG_WARN("CCamFollowPed auto-center pattern not matched uniquely (hits=%zu).", hitCount);
        }
    }

    // 2. CCamFollowVehicle high-FPS auto-centering clamps
    {
        size_t h1 = 0;
        uintptr_t p1 = Pattern::FindUnique("77 ? 0F 28 C2 F3 0F 5C 8F", 0, &h1);
        if (p1) {
            std::memcpy(g_vehAutoCenter1Orig, reinterpret_cast<const void*>(p1), sizeof(g_vehAutoCenter1Orig));
            if (Pattern::WriteNop(p1, 2)) {
                g_vehAutoCenter1Addr = p1;
                LOG_INFO("Fixed CCamFollowVehicle auto-center upper clamp at 0x%08X.", static_cast<uint32_t>(p1));
            }
        }

        size_t h2 = 0;
        uintptr_t p2 = Pattern::FindUnique("76 ? 0F 28 C8 EB ? F3 0F 10 4C 24 ? 80 7C 24", 0, &h2);
        if (p2) {
            g_vehAutoCenter2Orig = Pattern::ReadValue<uint8_t>(p2);
            if (Pattern::WriteValue<uint8_t>(p2, 0xEB)) {
                g_vehAutoCenter2Addr = p2;
                LOG_INFO("Fixed CCamFollowVehicle auto-center lower clamp at 0x%08X.", static_cast<uint32_t>(p2));
            }
        }
    }

    // 3. CCamFollowPed::GetCrouchZOffset 30 FPS timing preservation
    //    Instruction: F3 0F 10 87 C8 02 00 00 (movss xmm0, [edi+0x2C8] -> 8 bytes)
    {
        size_t hitCount = 0;
        uintptr_t crouchSite = Pattern::FindUnique(
            "F3 0F 10 87 C8 02 00 00 F3 0F 5C C8 F3 0F 59 CA F3 0F 58 C8 F3 0F 11 8F C8 02 00 00", 0, &hitCount);
        if (crouchSite && g_crouchZHook.Install(crouchSite, &OnCrouchZRate, 8)) {
            LOG_INFO("Hooked CCamFollowPed crouch camera rate at 0x%08X.", static_cast<uint32_t>(crouchSite));
        }
    }
}

void InstallMillisecondClockFixes() {
    auto& gv = GetGameVars();
    if (!gv.pTimeInMs) {
        LOG_WARN("CTimer::m_snTimeInMilliseconds unresolved; skipping CTimer fractional clock hooks.");
    } else {
        const uint32_t msAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(gv.pTimeInMs));
        char patBuf[64]{};
        std::snprintf(patBuf, sizeof(patBuf), "F3 0F 5E C1 01 05 %02X %02X %02X %02X",
                      msAddr & 0xFF, (msAddr >> 8) & 0xFF, (msAddr >> 16) & 0xFF, (msAddr >> 24) & 0xFF);

        size_t hitCount = 0;
        uintptr_t anchor = Pattern::FindUnique(patBuf, 0, &hitCount);
        if (anchor) {
            const auto* pBase = reinterpret_cast<const uint8_t*>(anchor + 4);
            size_t hookedCount = 0;
            for (const uint8_t* p = pBase - 0x40;
                 p < pBase + 0x300 && hookedCount < MillisecondCarry::kMaxClocks; ++p) {
                // Match `cvttss2si eax, xmm0` (F3 0F 2C C0) followed by:
                //   - `movss xmm0, [imm32]` (F3 0F 10 05 -> 8 bytes), OR
                //   - `add [imm32], eax`    (01 05       -> 6 bytes)
                if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x2C && p[3] == 0xC0) {
                    size_t stolen = 0;
                    if (p[4] == 0xF3 && p[5] == 0x0F && p[6] == 0x10 && p[7] == 0x05) {
                        stolen = 8;
                    } else if (p[4] == 0x01 && p[5] == 0x05) {
                        stolen = 6;
                    }
                    if (stolen >= 5) {
                        MidHook h;
                        uintptr_t site = reinterpret_cast<uintptr_t>(p + 4);
                        if (h.Install(site, &MillisecondCarry::OnTimerTruncate, stolen,
                                      reinterpret_cast<void*>(hookedCount))) {
                            g_clockHooks.push_back(std::move(h));
                            ++hookedCount;
                        }
                    }
                }
            }
            LOG_INFO("Installed %zu CTimer fractional-millisecond carry hooks (infinite loading fix).", hookedCount);
        } else if (hitCount > 1) {
            LOG_WARN("CTimer::Update millisecond clock anchor matched %zu locations; skipping hooks.", hitCount);
        } else {
            LOG_WARN("CTimer::Update millisecond clock anchor not found.");
        }
    }

    // Hook rage::scrThread::Update timer addition:
    //   F3 0F 2C C0       cvttss2si eax, xmm0
    //   01 41 1C          add [ecx+1Ch], eax   (3 bytes)
    //   01 41 20          add [ecx+20h], eax   (3 bytes)  -> 6 stolen bytes at +4
    //   01 41 24          add [ecx+24h], eax
    size_t hitCount = 0;
    uintptr_t scrTimer = Pattern::FindUnique("F3 0F 2C C0 01 41 1C 01 41 20 01 41 24", 0, &hitCount);
    if (scrTimer) {
        if (g_scriptTimerHook.Install(scrTimer + 4, &MillisecondCarry::OnScriptTimerTruncate, 6)) {
            LOG_INFO("Installed rage::scrThread::Update fractional timer carry hook at 0x%08X.",
                     static_cast<uint32_t>(scrTimer + 4));
        }
    } else if (hitCount > 1) {
        LOG_WARN("rage::scrThread::Update timer pattern matched %zu locations; skipping hook.", hitCount);
    } else {
        LOG_WARN("rage::scrThread::Update timer pattern not found.");
    }
}

void InstallPhysicsFix() {
    auto& gv = GetGameVars();
    const bool ready = gv.pTimeStep && gv.pNumTimeSlices && gv.pProcessControlList &&
                       gv.fnScanForBuildings && gv.fnUpdateRequestList &&
                       gv.fnResetNumPoolGameCollisions && gv.fnPreSimUpdate &&
                       gv.fnSimUpdate && gv.fnIterateOverManifolds && gv.fnPostSimUpdate;
    if (!ready) {
        LOG_WARN("One or more CPhysics symbols missing; skipping high-FPS CPhysics::Update stabilization.");
        return;
    }

    // CPhysics::Update prologue: 51 (push ecx), 56 (push esi), E8 rel32 (call ScanForBuildings) -> 7 bytes
    size_t hitCount = 0;
    uintptr_t physUpdate = Pattern::FindUnique(
        "51 56 E8 ? ? ? ? E8 ? ? ? ? 8B 35 ? ? ? ? 85 F6 74 ? 8B 0E", 0, &hitCount);
    if (physUpdate) {
        if (g_physicsUpdateHook.Install(physUpdate, reinterpret_cast<void*>(&HookedPhysicsUpdate), 7)) {
            LOG_INFO("Hooked CPhysics::Update at 0x%08X (high-FPS physics sub-step stabilization).",
                     static_cast<uint32_t>(physUpdate));
        }
    } else if (hitCount > 1) {
        LOG_WARN("CPhysics::Update pattern matched %zu locations; skipping hook.", hitCount);
    } else {
        LOG_WARN("CPhysics::Update pattern not found.");
    }
}

} // namespace

void InstallFramerateUnlockPatches() {
    const auto& cfg = Config::Get();
    if (cfg.companion) return; // FusionFix patches the same code

    Pacing::SetRefreshRate(GetGameVars().pActiveRefreshRate ? *GetGameVars().pActiveRefreshRate : 0);
    FrameClock::Install();

    // 1. Track display refresh rate changes (for negative refresh-relative TargetFPS values)
    //    Instruction at +0: `A3 xx xx xx xx` (mov [imm32], eax -> 5 bytes)
    {
        size_t hitCount = 0;
        uintptr_t refreshSite = Pattern::FindUnique("A3 ? ? ? ? E8 ? ? ? ? A1 ? ? ? ? 50 8B 08", 0, &hitCount);
        if (refreshSite) {
            if (g_refreshRateHook.Install(refreshSite, &OnSetRefreshRate, 5)) {
                LOG_DEBUG("Hooked refresh rate update at 0x%08X.", static_cast<uint32_t>(refreshSite));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Refresh rate update pattern matched %zu locations; skipping hook.", hitCount);
        }
    }

    // 2. Replace vanilla coarse frame limiter in render loop with our high-precision fallback
    {
        size_t hitCount = 0;
        uintptr_t vanillaLimiter = Pattern::FindUnique("8B 35 ? ? ? ? 8B 0D ? ? ? ? 8B 15 ? ? ? ? A1", 0, &hitCount);
        if (vanillaLimiter) {
            std::memcpy(g_vanillaLimiterOrigBytes, reinterpret_cast<const void*>(vanillaLimiter),
                        sizeof(g_vanillaLimiterOrigBytes));
            // `add esp, 1Ch; nop` (83 C4 1C 90) + `jmp FallbackLimitFrame`
            const uint32_t patchWord = 0x901CC483u;
            if (Pattern::WriteValue<uint32_t>(vanillaLimiter, patchWord) &&
                Pattern::WriteJmp(vanillaLimiter + 4, reinterpret_cast<uintptr_t>(&FallbackLimitFrame))) {
                g_vanillaLimiterPatchAddr = vanillaLimiter;
                LOG_INFO("Bypassed vanilla coarse frame limiter at 0x%08X.", static_cast<uint32_t>(vanillaLimiter));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Vanilla frame limiter pattern matched %zu locations; skipping patch.", hitCount);
        } else {
            LOG_WARN("Vanilla frame limiter pattern not found.");
        }
    }

    // 3. Unlock loading screen FPS caps (initial boot load + in-game save loads)
    if (cfg.unlockLoadingFPS) {
        size_t hitCount = 0;
        uintptr_t ingameLoadCmp = Pattern::FindUnique("8B 4C 24 04 8B 54 24 08 8B 41 08", 0, &hitCount);
        if (ingameLoadCmp) {
            std::memcpy(g_ingameLoadOrigBytes, reinterpret_cast<const void*>(ingameLoadCmp),
                        sizeof(g_ingameLoadOrigBytes));
            if (Pattern::WriteJmp(ingameLoadCmp, reinterpret_cast<uintptr_t>(&HookedLoadingScreenCompare))) {
                g_ingameLoadPatchAddr = ingameLoadCmp;
                LOG_INFO("Unlocked in-game loading screen FPS at 0x%08X.", static_cast<uint32_t>(ingameLoadCmp));
            }
        } else if (hitCount > 1) {
            LOG_WARN("In-game loading screen compare matched %zu locations; skipping patch.", hitCount);
        }

        hitCount = 0;
        uintptr_t initLoadCap = Pattern::FindUnique(
            "F3 0F 10 05 ? ? ? ? 2B C1 1B D6 89 44 24 18 89 54 24 1C DF 6C 24 18 D9 5C 24 18 "
            "F3 0F 10 4C 24 ? F3 0F 59 0D ? ? ? ? 0F 2F C1", 0, &hitCount);
        if (initLoadCap) {
            std::memcpy(g_initLoadOrigBytes, reinterpret_cast<const void*>(initLoadCap + 4),
                        sizeof(g_initLoadOrigBytes));
            float* pZero = &g_zeroFloat;
            if (Pattern::WriteValue<float*>(initLoadCap + 4, pZero)) {
                g_initLoadPatchAddr = initLoadCap + 4;
                LOG_INFO("Unlocked initial loading screen FPS at 0x%08X.", static_cast<uint32_t>(initLoadCap));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Initial loading screen cap matched %zu locations; skipping patch.", hitCount);
        }
    }

    // 4. Hook SET_MINIGAME_IN_PROGRESS to auto-cap high-FPS-broken minigames
    //    Instruction at +7: `FF 05 xx xx xx xx` (inc dword ptr [g_minigameCounter] -> 6 bytes)
    {
        size_t hitCount = 0;
        uintptr_t minigameSite = Pattern::FindUnique("C6 80 ? ? ? ? 00 FF 05 ? ? ? ? C3", 7, &hitCount);
        if (minigameSite) {
            auto* counter = Pattern::ReadValue<uint32_t*>(minigameSite + 2);
            if (g_minigameHook.Install(minigameSite, &OnSetMinigameInProgress, 6, counter)) {
                LOG_INFO("Hooked SET_MINIGAME_IN_PROGRESS at 0x%08X (counter=0x%08X).",
                         static_cast<uint32_t>(minigameSite),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(counter)));
            }
        } else if (hitCount > 1) {
            LOG_WARN("SET_MINIGAME_IN_PROGRESS matched %zu locations; skipping hook.", hitCount);
        } else {
            LOG_WARN("SET_MINIGAME_IN_PROGRESS pattern not found.");
        }
    }

    // 5. Fractional millisecond clock carry (fixes infinite loading screens at unlocked FPS)
    if (cfg.fixMillisecondClocks) {
        InstallMillisecondClockFixes();
    }

    // 6. High-FPS physics sub-step stabilization
    if (cfg.fixHighFPSPhysics) {
        InstallPhysicsFix();
    }

    // 7. High-FPS AI navigation (traffic jams), police pinned-down decay & cop radar blip fixes
    if (cfg.fixAiAndTrafficHighFPS) {
        InstallAiAndTrafficFixes();
    }

    // 8. High-FPS on-foot running camera auto-center & vehicle camera fixes
    if (cfg.fixCameraHighFPS) {
        InstallCameraFixes();
    }
}

void RemoveFramerateUnlockPatches() {
    g_crouchZHook.Remove();
    g_followPedAutoCenterHook.Remove();
    g_decreasePinnedDownHook.Remove();
    g_processStaticCounterHook.Remove();
    g_physicsUpdateHook.Remove();
    g_scriptTimerHook.Remove();
    for (auto& h : g_clockHooks) {
        h.Remove();
    }
    g_clockHooks.clear();
    g_minigameHook.Remove();
    g_refreshRateHook.Remove();

    if (g_copBlipPatchAddr) {
        Pattern::WriteBytes(g_copBlipPatchAddr, g_copBlipOrigBytes, sizeof(g_copBlipOrigBytes));
        g_copBlipPatchAddr = 0;
    }
    if (g_vehAutoCenter2Addr) {
        Pattern::WriteValue<uint8_t>(g_vehAutoCenter2Addr, g_vehAutoCenter2Orig);
        g_vehAutoCenter2Addr = 0;
    }
    if (g_vehAutoCenter1Addr) {
        Pattern::WriteBytes(g_vehAutoCenter1Addr, g_vehAutoCenter1Orig, sizeof(g_vehAutoCenter1Orig));
        g_vehAutoCenter1Addr = 0;
    }
    if (g_initLoadPatchAddr) {
        Pattern::WriteBytes(g_initLoadPatchAddr, g_initLoadOrigBytes, sizeof(g_initLoadOrigBytes));
        g_initLoadPatchAddr = 0;
    }
    if (g_ingameLoadPatchAddr) {
        Pattern::WriteBytes(g_ingameLoadPatchAddr, g_ingameLoadOrigBytes, sizeof(g_ingameLoadOrigBytes));
        g_ingameLoadPatchAddr = 0;
    }
    if (g_vanillaLimiterPatchAddr) {
        Pattern::WriteBytes(g_vanillaLimiterPatchAddr, g_vanillaLimiterOrigBytes, sizeof(g_vanillaLimiterOrigBytes));
        g_vanillaLimiterPatchAddr = 0;
    }

    g_pDiMouseAxisX = nullptr;
    g_pDiMouseAxisY = nullptr;
    g_lastMouseMoveMs = 0;
    g_hasMouseMoved = false;

    PedAiFixes::Reset();
    MillisecondCarry::Reset();
    FrameClock::Remove();
    Pacing::Reset();
}

} // namespace ModernUnlock
