#include "game/frame_clock.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>

// The code pattern and the idea of counting game time in 1/30 s frames come from FusionFix's
// frameratevigilante.ixx (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock::FrameClock {

namespace {

struct Constant {
    float value = 0.0f; // read by the game's code
    const float* original = nullptr;
    Mode mode = Mode::Linear;
};

std::array<Constant, 32> g_constants{};
std::atomic<size_t> g_constantCount{ 0 };

uint32_t g_logicalFrameCount = 0;
double g_accumulator = 0.0;
float g_scale = 1.0f;
bool g_stepped = true;
MidHook g_hook;

constexpr double kStep = 1.0 / 30.0;

void __cdecl OnTimerUpdated(HookContext*, void*) {
    Tick();
}

} // namespace

float ScaleValue(float constant, Mode mode, float scale) {
    if (mode == Mode::Linear) return constant * scale;
    if (!(constant > 0.0f && constant < 1.0f)) return constant;
    return 1.0f - std::pow(1.0f - constant, scale);
}

void Tick() {
    const auto& gv = GetGameVars();
    if (!gv.pTimeStep) return;
    const float dt = *gv.pTimeStep;
    if (!std::isfinite(dt) || dt < 0.0f || dt > 0.5f) return;

    g_scale = dt * 30.0f;
    g_accumulator += static_cast<double>(dt);
    g_stepped = g_scale >= 1.0f;
    while (g_accumulator >= kStep) {
        g_accumulator -= kStep;
        ++g_logicalFrameCount;
        g_stepped = true;
    }

    const size_t count = g_constantCount.load(std::memory_order_acquire);
    for (size_t i = 0; i < count; ++i) {
        Constant& c = g_constants[i];
        c.value = ScaleValue(*c.original, c.mode, g_scale);
    }
}

bool Install() {
    if (g_hook.IsInstalled()) return true;
    // CTimer::Update, after all clocks are set: mov eax, [m_frameCount] (5 bytes)
    size_t hits = 0;
    const uintptr_t site = Pattern::FindUnique("A1 ? ? ? ? F3 0F 11 05 ? ? ? ? FF 35", 0, &hits);
    if (!site || !g_hook.Install(site, &OnTimerUpdated, 5)) {
        LOG_WARN("CTimer::Update end not found (hits=%zu); fixes that need a per-frame clock are off.", hits);
        return false;
    }
    LOG_DEBUG("Installed per-frame clock at 0x%08X.", static_cast<uint32_t>(site));
    return true;
}

void Remove() {
    g_hook.Remove();
    g_constantCount.store(0);
    g_constants = {};
    g_logicalFrameCount = 0;
    g_accumulator = 0.0;
    g_scale = 1.0f;
    g_stepped = true;
}

bool IsInstalled() { return g_hook.IsInstalled(); }
uint32_t* LogicalFrameCount() { return &g_logicalFrameCount; }
bool StepThisFrame() { return g_stepped; }
float Scale() { return g_scale; }

const float* PerFrameConstant(const float* original, Mode mode) {
    const size_t i = g_constantCount.load(std::memory_order_relaxed);
    if (!original || i >= g_constants.size()) return nullptr;
    g_constants[i].original = original;
    g_constants[i].mode = mode;
    g_constants[i].value = ScaleValue(*original, mode, g_scale);
    g_constantCount.store(i + 1, std::memory_order_release);
    return &g_constants[i].value;
}

} // namespace ModernUnlock::FrameClock
