// Checks the patches against the real GTAIV.exe (1.2.0.59) without starting the game:
//   GTAIV.ModernUnlock.ExeTests.exe "<path>\GTAIV.exe"
// Two copies are mapped, one stays as it is, one is patched. Every patched piece of code then runs in both with the
// same input: at 30 FPS the results must be equal, at higher FPS they must add up to the same per second.
// The first megabyte of the exe is encrypted on disk, so the hooks in there cannot be covered here.

#include "exe_image.hpp"

#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/frame_clock.hpp"
#include "game/game_vars.hpp"
#include "game/unpack.hpp"
#include "patches/patches.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

using namespace ModernUnlock;
using ExeTest::Image;
using ExeTest::Regs;

namespace {

int g_passed = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
    ok ? ++g_passed : ++g_failed;
    if (!ok) std::printf("  FAILED: %s\n", what.c_str());
}

bool Near(float a, float b, float tolerance = 1e-4f) {
    return std::fabs(a - b) <= tolerance * std::max({ 1.0f, std::fabs(a), std::fabs(b) });
}

void CheckNear(float a, float b, const std::string& what, float tolerance = 1e-4f) {
    Check(Near(a, b, tolerance), what + ": " + std::to_string(a) + " vs " + std::to_string(b));
}

Image g_original;
Image g_patched;
ExeTest::Runner g_run;

constexpr uintptr_t kTimeStep = 0x11735BC;
constexpr uintptr_t kTimeStepInverse = 0x11735C0;
constexpr uintptr_t kCamTimeStep = 0x11735CC;

void SetFps(float fps) {
    for (const Image* image : { &g_original, &g_patched }) {
        image->Var<float>(kTimeStep) = 1.0f / fps;
        image->Var<float>(kTimeStepInverse) = fps;
        image->Var<float>(kCamTimeStep) = 1.0f / fps;
    }
    FrameClock::Tick();
}

Regs RunIn(const Image& image, uintptr_t start, uintptr_t end, const Regs& in) {
    return g_run.Run(image.At(start), image.At(end), in);
}

// Code whose result is an amount per frame.
void TestAmount(const char* name, uintptr_t start, uintptr_t end, const std::function<Regs(const Image&)>& setup,
                const std::function<float(const Regs&)>& amount) {
    SetFps(30);
    const float want = amount(RunIn(g_original, start, end, setup(g_original)));
    CheckNear(amount(RunIn(g_patched, start, end, setup(g_patched))), want, std::string(name) + " at 30 FPS");
    for (const float fps : { 60.0f, 144.0f, 240.0f }) {
        SetFps(fps);
        const float got = amount(RunIn(g_patched, start, end, setup(g_patched)));
        CheckNear(got * fps, want * 30.0f, std::string(name) + " at " + std::to_string(static_cast<int>(fps)) + " FPS", 2e-3f);
    }
}

Regs WithXmm(std::initializer_list<std::pair<int, float>> values) {
    Regs r;
    for (const auto& [i, v] : values) r.xmm[i][0] = v;
    return r;
}

void TestHelicopters() {
    std::printf("Helicopters\n");
    const auto simple = [](std::initializer_list<std::pair<int, float>> v) {
        const Regs r = WithXmm(v);
        return [r](const Image&) { return r; };
    };
    TestAmount("main rotor damage", 0xB67CFC, 0xB67D04, simple({ { 2, 12.0f } }), [](const Regs& r) { return r.xmm[2][0]; });
    TestAmount("tail damage", 0xB67F41, 0xB67F49, simple({ { 1, 7.0f } }), [](const Regs& r) { return r.xmm[1][0]; });
    TestAmount("main rotor speed", 0xB6A3CA, 0xB6A3D2, simple({ { 0, 3.0f } }), [](const Regs& r) { return r.xmm[0][0]; });
    TestAmount("rear rotor speed", 0xB6A401, 0xB6A409, simple({ { 3, 3.0f } }), [](const Regs& r) { return r.xmm[3][0]; });
    // The second term is [esp+14] * constant; with 0 there, only the per-frame part is left.
    g_run.StackFloat(0x14) = 0.0f;
    TestAmount("rear rotor damage", 0xB67E53, 0xB67E69, simple({ { 0, 2.0f }, { 2, 5.0f } }),
               [](const Regs& r) { return r.xmm[2][0]; });
}

void TestAiming() {
    std::printf("Aiming\n");
    const float shareStart = 10.0f; // distance left to the target zoom
    const struct { const char* name; uintptr_t start, end; int reg; float input; } sites[] = {
        { "aim zoom", 0xA24151, 0xA24159, 2, 0.0f },
        { "melee zoom", 0xA28CB7, 0xA28CBF, 1, 1.0f },
    };
    for (const auto& s : sites) {
        const auto share = [&](const Image& image) {
            return RunIn(image, s.start, s.end, WithXmm({ { s.reg, s.input } })).xmm[s.reg][0];
        };
        SetFps(30);
        const float want = share(g_original);
        CheckNear(share(g_patched), want, std::string(s.name) + " at 30 FPS");
        SetFps(120);
        float left = shareStart;
        const float each = share(g_patched);
        for (int i = 0; i < 4; ++i) left -= left * each;
        CheckNear(left, shareStart * (1.0f - want), std::string(s.name) + " after four frames at 120 FPS", 1e-3f);
    }
    std::vector<uint8_t> object(0x400);
    const auto crouch = [&](const Image& image) {
        Regs r = WithXmm({ { 2, 0.2f } });
        r.eax = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(object.data()));
        return RunIn(image, 0xA254FB, 0xA25503, r).xmm[2][0];
    };
    SetFps(30);
    CheckNear(crouch(g_patched), crouch(g_original), "crouch aim at 30 FPS");
    SetFps(120);
    CheckNear(std::pow(1.0f - crouch(g_patched), 4.0f), 0.8f, "crouch aim after four frames at 120 FPS", 1e-3f);
}

void TestDriving() {
    std::printf("Drunk driving\n");
    std::vector<uint8_t> car(0x2000);
    *reinterpret_cast<float*>(car.data() + 0x1084) = 0.4f;
    TestAmount("drunk car", 0xC34D22, 0xC34D2A, [&](const Image&) {
        Regs r = WithXmm({ { 1, 0.0f } });
        r.edi = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(car.data()));
        return r;
    }, [](const Regs& r) { return r.xmm[1][0]; });
    TestAmount("drunk bike", 0xCECD4E, 0xCECD56, [](const Image&) { return WithXmm({ { 2, 0.7f } }); },
               [](const Regs& r) { return r.xmm[2][0]; });
}

void TestWater() {
    std::printf("Water\n");
    TestAmount("add water speed", 0xAD4010, 0xAD4017, [](const Image&) { g_run.StackFloat(0x0C) = 1.5f; return Regs{}; },
               [](const Regs&) { return g_run.StackFloat(0x0C); });
    TestAmount("modify water speed", 0xAD7C40, 0xAD7C47, [](const Image&) { g_run.StackFloat(0x10) = 1.5f; return Regs{}; },
               [](const Regs&) { return g_run.StackFloat(0x10); });

    // "Every N frames": count how often the remainder is 0 over one second.
    const auto perSecond = [&](const Image& image, uintptr_t start, uintptr_t end, bool inEdi, int fps) {
        std::vector<uint32_t> frame(16);
        int hits = 0;
        for (int i = 0; i < fps * 4; ++i) {
            Regs r;
            r.eax = static_cast<uint32_t>(i);
            r.ebp = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(frame.data()));
            g_run.Stack()[0x24 / 4] = 0;
            (inEdi ? r.edi : r.ecx) = 5;
            hits += RunIn(image, start, end, r).edx == 0;
        }
        return static_cast<float>(hits) / 4.0f;
    };
    const struct { const char* name; uintptr_t start, end; bool inEdi; } sites[] = {
        { "downwash", 0xC53710, 0xC53716, true },
        { "boat wake", 0xAA33DE, 0xAA33E7, false },
        { "swim ripples", 0xC8AC01, 0xC8AC0B, false },
    };
    for (const auto& s : sites) {
        SetFps(30);
        const float want = perSecond(g_original, s.start, s.end, s.inEdi, 30);
        CheckNear(want, 6.0f, std::string(s.name) + " original rate");
        CheckNear(perSecond(g_patched, s.start, s.end, s.inEdi, 30), want, std::string(s.name) + " at 30 FPS");
        SetFps(120);
        CheckNear(perSecond(g_patched, s.start, s.end, s.inEdi, 120), want, std::string(s.name) + " at 120 FPS");
    }
}

void TestInterface() {
    std::printf("Interface\n");
    TestAmount("radar zoom out", 0x5DBF2A, 0x5DBF32, [](const Image&) { return Regs{}; }, [](const Regs& r) { return r.xmm[2][0]; });
    TestAmount("radar zoom in", 0x5DBF37, 0x5DBF3F, [](const Image&) { return Regs{}; }, [](const Regs& r) { return r.xmm[2][0]; });
    Check(std::all_of(reinterpret_cast<uint8_t*>(g_patched.At(0x5DBECE)), reinterpret_cast<uint8_t*>(g_patched.At(0x5DBED4)),
                      [](uint8_t b) { return b == 0x90; }), "radar gate removed");

    // Both axes of the loading art must move by the same, time-scaled step.
    g_patched.Var<float>(0x18B6F30) = 0.25f;
    Regs r = RunIn(g_patched, 0x5CC38D, 0x5CC39A, [] {
        Regs in = WithXmm({ { 4, 9.0f }, { 5, 1.0f } });
        static std::vector<uint8_t> scratch(64);
        in.eax = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(scratch.data()));
        in.ebx = static_cast<uint32_t>(0u - static_cast<uint32_t>(g_patched.At(0x19D3B98)));
        return in;
    }());
    CheckNear(r.xmm[5][0], 1.25f, "loading art, other axis");
    r = RunIn(g_patched, 0x5CC2C5, 0x5CC2CD, WithXmm({ { 1, 2.0f } }));
    CheckNear(r.xmm[1][0], 66.6f, "loading art clock");
    r = RunIn(g_patched, 0x5CC344, 0x5CC34C, WithXmm({ { 4, 2.0f } }));
    CheckNear(r.xmm[4][0], 66.6f, "loading art clock 2");

    g_run.StackFloat(0x34) = 1.0f / 30.0f;
    const float speed = g_patched.Var<float>(0x1032790);
    r = RunIn(g_patched, 0x8D9872, 0x8D9890, Regs{});
    CheckNear(r.xmm[0][0], speed * 1000.0f / 900.0f, "loading text flash");
    const float spark = g_patched.Var<float>(0xE81598);
    r = RunIn(g_patched, 0x8D9C60, 0x8D9C68, WithXmm({ { 1, 2.0f } }));
    CheckNear(r.xmm[1][0], 2.0f + spark * 1000.0f / 900.0f, "loading text sparks");

    r = RunIn(g_patched, 0xCF8CC3, 0xCF8CCB, Regs{});
    CheckNear(r.xmm[0][0], 0.1f, "ladder heading");
}

void TestFrameCounters() {
    std::printf("Frame counters\n");
    const auto spinner = [] { return RunIn(g_patched, 0x8FA482, 0x8FA488, Regs{}).ecx; };
    const auto lights = [] { return RunIn(g_patched, 0xB69DB8, 0xB69DBE, Regs{}).ecx; };
    for (const int fps : { 30, 60, 144, 300 }) {
        const uint32_t before = spinner();
        Check(lights() == before, "lights and spinner read the same counter");
        for (int i = 0; i < fps * 10; ++i) SetFps(static_cast<float>(fps));
        const auto counted = static_cast<int>(spinner() - before);
        Check(std::abs(counted - 300) <= 1, "10 s at " + std::to_string(fps) + " FPS count as 300 frames, got " + std::to_string(counted));
    }
}

// ---- Whole functions, with the parts of the game they call replaced by doubles --------------------------------

uint32_t g_random = 1;
int __cdecl FakeRand() {
    g_random = g_random * 214013u + 2531011u;
    return static_cast<int>((g_random >> 16) & 0x7FFF);
}

float g_angles[3];
void __fastcall FakeFromEulers(void*, void*, const float* angles) { std::memcpy(g_angles, angles, sizeof(g_angles)); }

struct Shaker {
    alignas(16) float f[44]{};
    Shaker() {
        for (int i = 0; i < 3; ++i) {
            f[20 + i] = 1.0f;   // limits
            f[24 + i] = 0.002f; // noise
            f[32 + i] = 0.5f;
        }
        f[36] = 1.0f;
        f[37] = 2.0f;
        f[38] = 3.0f;    // chance of a jolt
        f[39] = 0.0005f; // size of a jolt
    }
};

using ShakeFn = void(__thiscall*)(float*, float);

// Mean absolute angular speed over a minute, as a measure of how hard the camera shakes.
float ShakeStrength(const Image& image, float fps, int seconds) {
    Shaker s;
    g_random = 1;
    double sum = 0.0;
    const int frames = static_cast<int>(fps) * seconds;
    for (int i = 0; i < frames; ++i) {
        SetFps(fps);
        reinterpret_cast<ShakeFn>(image.At(0x8D7280))(s.f, 1.0f);
        sum += std::fabs(s.f[28]) + std::fabs(s.f[29]) + std::fabs(s.f[30]);
    }
    return static_cast<float>(sum / frames);
}

void TestShake() {
    std::printf("Camera shake\n");
    for (const Image* image : { &g_original, &g_patched }) {
        image->Redirect(0xDFC099, reinterpret_cast<const void*>(&FakeRand));
        image->Redirect(0x466050, reinterpret_cast<const void*>(&FakeFromEulers));
    }
    // Identical, bit for bit, at 30 FPS
    Shaker a, b;
    bool same = true;
    for (int i = 0; i < 600; ++i) {
        SetFps(30);
        const uint32_t seed = g_random;
        reinterpret_cast<ShakeFn>(g_original.At(0x8D7280))(a.f, 1.0f);
        g_random = seed;
        reinterpret_cast<ShakeFn>(g_patched.At(0x8D7280))(b.f, 1.0f);
        same = same && std::memcmp(a.f, b.f, sizeof(a.f)) == 0;
    }
    Check(same, "600 frames at 30 FPS match the original exactly");

    const float base = ShakeStrength(g_original, 30, 120);
    const float before = ShakeStrength(g_original, 240, 120);
    const float after = ShakeStrength(g_patched, 240, 120);
    std::printf("  strength: 30 FPS %.4f, original at 240 FPS %.4f, fixed at 240 FPS %.4f\n",
                static_cast<double>(base), static_cast<double>(before), static_cast<double>(after));
    Check(std::fabs(after / base - 1.0f) < 0.15f, "shake at 240 FPS is as strong as at 30 FPS");
}

// A vehicle that accelerates and brakes.
float g_vehicleSpeed[4];
float* __fastcall FakeLocalSpeed(void*, void*, float* out, const float*, int, int) {
    std::memcpy(out, g_vehicleSpeed, sizeof(g_vehicleSpeed));
    return out;
}
float* __fastcall FakeTurnSpeed(void*, void*, float* out) {
    std::memset(out, 0, 16);
    return out;
}
float* __fastcall FakeVelocity(void*, void*, float* out) {
    std::memcpy(out, g_vehicleSpeed, sizeof(g_vehicleSpeed));
    return out;
}

// Position of the bonnet camera over time.
std::vector<float> HoodCamera(const Image& image, int fps, int seconds) {
    static void* vtable[100]{};
    vtable[0xEC / 4] = reinterpret_cast<void*>(&FakeVelocity);
    alignas(16) float matrix[16]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    std::vector<uint32_t> vehicle(64);
    vehicle[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vtable));
    vehicle[8] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(matrix));
    alignas(16) static uint8_t camera[8][0x400];
    static int next = 0;
    uint8_t* cam = camera[next++ % 8];
    std::memset(cam, 0, 0x400);

    using Fn = void(__thiscall*)(void*, void*, float*, float*, float);
    std::vector<float> out;
    std::memset(g_vehicleSpeed, 0, sizeof(g_vehicleSpeed));
    for (int i = 0; i < fps * seconds; ++i) {
        SetFps(static_cast<float>(fps));
        const float t = static_cast<float>(i) / static_cast<float>(fps);
        g_vehicleSpeed[1] = 10.0f * std::sin(t * 2.0f);
        alignas(16) float offset[4]{ 0, 1, 1, 0 };
        alignas(16) float position[4]{};
        reinterpret_cast<Fn>(image.At(0xA19FE0))(cam, vehicle.data(), offset, position, 1.0f);
        out.push_back(position[0] + position[1]);
    }
    return out;
}

void TestHoodCamera() {
    std::printf("Bonnet camera\n");
    for (const Image* image : { &g_original, &g_patched }) {
        image->Redirect(0xB24F30, reinterpret_cast<const void*>(&FakeLocalSpeed));
        image->Redirect(0xB251E0, reinterpret_cast<const void*>(&FakeTurnSpeed));
    }
    const auto range = [](const std::vector<float>& v) {
        return *std::max_element(v.begin() + static_cast<ptrdiff_t>(v.size() / 2), v.end());
    };
    const std::vector<float> base = HoodCamera(g_original, 30, 20);
    const std::vector<float> slow = HoodCamera(g_patched, 30, 20);
    const float before = range(HoodCamera(g_original, 240, 20));
    const std::vector<float> fast = HoodCamera(g_patched, 240, 20);
    std::printf("  swing: 30 FPS %.4f, original at 240 FPS %.4f, fixed at 240 FPS %.4f\n", static_cast<double>(range(base)),
                static_cast<double>(before), static_cast<double>(range(fast)));
    CheckNear(range(slow), range(base), "same swing at 30 FPS", 0.02f);
    Check(std::fabs(range(fast) / range(base) - 1.0f) < 0.05f, "swing at 240 FPS is as wide as at 30 FPS");
    float jump = 0.0f;
    for (size_t i = fast.size() / 2; i + 1 < fast.size(); ++i) jump = std::max(jump, std::fabs(fast[i + 1] - fast[i]));
    float jump30 = 0.0f;
    for (size_t i = base.size() / 2; i + 1 < base.size(); ++i) jump30 = std::max(jump30, std::fabs(base[i + 1] - base[i]));
    Check(jump < jump30 / 6.0f, "moves smoothly between the steps");
}

float g_slide[3];
bool __cdecl FakeSlide(int, float, float, float, float xs, float ys, float zs, bool) {
    g_slide[0] = xs; g_slide[1] = ys; g_slide[2] = zs;
    return true;
}

void TestSlideObject() {
    std::printf("Objects moved by scripts\n");
    const uintptr_t call = g_patched.At(0xA021B0 + 0x5B);
    Check(Pattern::ResolveRel32(call) != g_patched.At(0xA07440), "call is redirected");
    g_patched.Redirect(0xA07440, reinterpret_cast<const void*>(&FakeSlide));
    using Fn = bool(__cdecl*)(int, float, float, float, float, float, float, bool);
    SetFps(120);
    const bool moved = reinterpret_cast<Fn>(Pattern::ResolveRel32(call))(1, 1, 2, 3, 4.0f, 8.0f, 12.0f, true);
    Check(moved, "result is passed on");
    CheckNear(g_slide[0], 1.0f, "x step at 120 FPS");
    CheckNear(g_slide[2], 3.0f, "z step at 120 FPS");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("Usage: %s <path to GTAIV.exe>\n", argv[0]);
        return 2;
    }
    if (!g_original.Load(argv[1]) || !g_patched.Load(argv[1])) {
        std::printf("Could not map %s\n", argv[1]);
        return 2;
    }
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    Logger::Init(std::wstring(temp) + L"modernunlock-exetests.log", true);

    Pattern::SetImageBaseForTesting(g_patched.Base());
    Check(!IsExecutableDecrypted(), "the encrypted file on disk is not taken for an unpacked game");
    GetGameVars().ResolveAll();
    InstallFramerateUnlockPatches();
    InstallHighFpsExtras();
    Check(FrameClock::IsInstalled(), "per-frame clock installed");

    if (FrameClock::IsInstalled()) {
        TestHelicopters();
        TestAiming();
        TestDriving();
        TestWater();
        TestInterface();
        TestFrameCounters();
        TestShake();
        TestHoodCamera();
        TestSlideObject();
    }

    // Everything must come off again.
    RemoveHighFpsExtras();
    RemoveFramerateUnlockPatches();
    for (const uintptr_t va : { 0x5DBECEu, 0x8D7280u, 0xA19FE0u, 0xA18510u, 0xB67E53u, 0xC53710u, 0xAD4010u, 0x8D1106u }) {
        const auto* p = reinterpret_cast<const uint8_t*>(g_patched.At(va));
        const auto* q = reinterpret_cast<const uint8_t*>(g_original.At(va));
        // Absolute addresses differ between the copies, so compare opcodes only.
        Check(p[0] == q[0] && p[1] == q[1], "original code restored at " + std::to_string(va));
    }
    Logger::Shutdown(false);
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
