#include "patches/adaptive_streaming.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "runtime/streaming_control.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <climits>

// Based on FusionFix's memory.ixx (GPL-3.0), Copyright (c) ThirteenAG and contributors. Only the shrinking half
// is used: the budget goes below the game's own value when address space gets short and back up afterwards.

namespace ModernUnlock::AdaptiveStreaming {

namespace {

using FreeMemoryFn = int64_t(__thiscall*)(void* cache, float multiplier);
using TargetMemoryFn = int64_t(__cdecl*)();

InlineHook g_hook;
TargetMemoryFn g_renderTargetMemory = nullptr;
std::atomic<float> g_scale{ 1.0f };
std::atomic<bool> g_short{ false };
int64_t g_budget = 0; // the game's full budget without render targets, as last seen; streaming thread only
StreamingController g_controller{ StreamingController::kD3D9 };
bool g_vulkan = false;
uint32_t g_lastLoggedPercent = 100;

// Bytes in use, kept by the game's texture cache object.
constexpr size_t kUsedOffset = 0x40268;
constexpr size_t kUsedOffset2 = 0x402C8;

// Returns how many bytes streaming may still load, given a share of video memory. Render targets come out of the
// same budget and cannot shrink, so only the rest is scaled.
int64_t __fastcall HookedGetAvailableFreeMemory(void* cache, void*, float mult) {
    const auto original = g_hook.Original<FreeMemoryFn>();
    const float scale = g_scale.load(std::memory_order_relaxed);
    const float targets = g_renderTargetMemory ? static_cast<float>(g_renderTargetMemory()) * mult : 0.0f;

    float share = 0.0f;
    if (targets > 0.0f && static_cast<float>(g_budget) + targets > 0.0f) {
        share = targets / (static_cast<float>(g_budget) + targets);
    }
    const float multiplier = mult * (scale + (1.0f - scale) * share);
    const int64_t credit = original(cache, multiplier);

    if (multiplier > 0.0f) {
        const auto* base = static_cast<const uint8_t*>(cache);
        const int64_t used = std::max(*reinterpret_cast<const int64_t*>(base + kUsedOffset),
                                      *reinterpret_cast<const int64_t*>(base + kUsedOffset2));
        const float full = static_cast<float>(credit + used) * (mult / multiplier) - targets;
        g_budget = std::max<int64_t>(0, static_cast<int64_t>(full));
    }
    // Callers keep only the low 32 bits as a signed number: more than 2 GB would look like "no memory left".
    return std::min<int64_t>(credit, INT32_MAX);
}

} // namespace

bool Install() {
    size_t hits = 0;
    const uintptr_t fn = Pattern::FindUnique("55 8B EC 83 E4 ? F3 0F 10 55 ? 83 EC", 0, &hits);
    if (!fn) {
        LOG_WARN("Streaming budget function not found (hits=%zu); AdaptiveStreaming is off.", hits);
        return false;
    }
    g_renderTargetMemory = reinterpret_cast<TargetMemoryFn>(
        Pattern::FindUnique("83 EC 0C E8 ? ? ? ? 84 C0 74 ? E8 ? ? ? ? 83 F8 01 77 ? A1", 0, &hits));

    if (!g_hook.Install(fn, reinterpret_cast<void*>(&HookedGetAvailableFreeMemory), 6)) {
        LOG_WARN("Could not hook the streaming budget function; AdaptiveStreaming is off.");
        return false;
    }
    LOG_INFO("Hooked the streaming budget at 0x%08X%s.", static_cast<uint32_t>(fn),
             g_renderTargetMemory ? "" : " (render target size unknown)");
    return true;
}

void Remove() {
    g_hook.Remove();
    g_renderTargetMemory = nullptr;
    g_controller.Reset();
    g_scale.store(1.0f);
    g_short.store(false);
    g_budget = 0;
    g_lastLoggedPercent = 100;
}

bool IsInstalled() { return g_hook.IsInstalled(); }

void Update(uint32_t roomMB, uint32_t largestMB, uint64_t nowMs) {
    if (!g_hook.IsInstalled()) return;
    if (!Config::Get().adaptiveStreaming) {
        g_controller.Reset();
        g_scale.store(1.0f, std::memory_order_relaxed);
        g_short.store(false, std::memory_order_relaxed);
        return;
    }
    // DXVK loads Vulkan only when the game creates its device, long after this hook went in.
    if (!g_vulkan && GetModuleHandleW(L"vulkan-1.dll")) {
        g_vulkan = true;
        g_controller = StreamingController(StreamingController::kVulkan);
        LOG_DEBUG("Vulkan in use: streaming budget limits set for DXVK.");
    }
    g_scale.store(g_controller.Update(roomMB, largestMB, nowMs), std::memory_order_relaxed);
    g_short.store(g_controller.IsShort(roomMB, largestMB), std::memory_order_relaxed);

    const uint32_t percent = Percent();
    const uint32_t moved = percent > g_lastLoggedPercent ? percent - g_lastLoggedPercent : g_lastLoggedPercent - percent;
    if (moved >= 10 || (percent != g_lastLoggedPercent && (percent == 100 || percent == 60))) {
        g_lastLoggedPercent = percent;
        LOG_INFO("Streaming budget now %u%% (%u MB of address space left, largest block %u MB).", percent, roomMB, largestMB);
    }
}

bool IsShort() { return g_short.load(std::memory_order_relaxed); }

uint32_t Percent() {
    return static_cast<uint32_t>(g_scale.load(std::memory_order_relaxed) * 100.0f + 0.5f);
}

} // namespace ModernUnlock::AdaptiveStreaming
