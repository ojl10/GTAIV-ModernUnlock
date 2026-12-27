#include "patches/patches.hpp"
#include "patches/timing_utils.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace ModernUnlock {

namespace {

// ============================================================================
// High-Resolution Frame Pacer (WaitableTimerEx + winmm fallback + spin)
// ============================================================================
class HighResFrameLimiter {
public:
    void SetLimit(float fps) {
        if (fps > 0.0f) {
            m_period.store(static_cast<LONGLONG>(static_cast<double>(Frequency()) / static_cast<double>(fps)),
                           std::memory_order_relaxed);
        } else {
            m_period.store(0, std::memory_order_relaxed);
        }
        m_restart.store(true, std::memory_order_relaxed);
    }

    bool IsActive() const {
        return m_period.load(std::memory_order_relaxed) > 0;
    }

    void Sync() {
        const LONGLONG slot = m_period.load(std::memory_order_relaxed);
        if (slot <= 0) return;

        const LONGLONG now = Now();
        if (m_restart.exchange(false, std::memory_order_relaxed) || now >= m_next) {
            m_next = now + slot;
            return;
        }
        WaitUntil(m_next);
        m_next += slot;
    }

    static void ShutdownTimers() {
        std::lock_guard<std::mutex> lock(s_timerMutex);
        if (s_timerPeriodActive && s_timeEndPeriod) {
            s_timeEndPeriod(1);
            s_timerPeriodActive = false;
        }
        s_timeEndPeriod = nullptr;
        if (s_hWinmm) {
            FreeLibrary(s_hWinmm);
            s_hWinmm = nullptr;
        }
        if (s_hTimer) {
            CloseHandle(s_hTimer);
            s_hTimer = nullptr;
        }
        s_timerReady.store(false, std::memory_order_release);
    }

private:
    using TimePeriodFn = UINT(WINAPI*)(UINT);

    static LONGLONG Frequency() {
        static const LONGLONG freq = [] {
            LARGE_INTEGER li{};
            QueryPerformanceFrequency(&li);
            return li.QuadPart;
        }();
        return freq;
    }

    static LONGLONG Now() {
        LARGE_INTEGER li{};
        QueryPerformanceCounter(&li);
        return li.QuadPart;
    }

    static HANDLE GetOrCreateTimer() {
        if (s_timerReady.load(std::memory_order_acquire)) {
            return s_hTimer;
        }

        std::lock_guard<std::mutex> lock(s_timerMutex);
        if (!s_timerReady.load(std::memory_order_relaxed)) {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
            constexpr DWORD kHighResFlag = 0x00000002;
#else
            constexpr DWORD kHighResFlag = CREATE_WAITABLE_TIMER_HIGH_RESOLUTION;
#endif
            s_hTimer = CreateWaitableTimerExW(nullptr, nullptr, kHighResFlag, TIMER_MODIFY_STATE | SYNCHRONIZE);
            if (!s_hTimer) {
                // Fallback for Windows 10 < 1803: standard waitable timer + dynamic 1 ms multimedia timer period
                s_hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
                if (s_hTimer) {
                    s_hWinmm = LoadLibraryW(L"winmm.dll");
                    if (s_hWinmm) {
                        auto beginFn = reinterpret_cast<TimePeriodFn>(
                            reinterpret_cast<void*>(GetProcAddress(s_hWinmm, "timeBeginPeriod")));
                        s_timeEndPeriod = reinterpret_cast<TimePeriodFn>(
                            reinterpret_cast<void*>(GetProcAddress(s_hWinmm, "timeEndPeriod")));
                        if (beginFn && s_timeEndPeriod && beginFn(1) == 0) {
                            s_timerPeriodActive = true;
                        }
                    }
                }
            }
            s_timerReady.store(true, std::memory_order_release);
        }
        return s_hTimer;
    }

    static void WaitUntil(LONGLONG target) {
        const HANDLE hTimer = GetOrCreateTimer();

        constexpr double kSpinLeadSeconds = 0.0015;
        const double remaining = static_cast<double>(target - Now()) / static_cast<double>(Frequency());
        if (remaining > kSpinLeadSeconds) {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>((remaining - kSpinLeadSeconds) * 10000000.0);
            if (hTimer && SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(hTimer, INFINITE);
            } else {
                Sleep(static_cast<DWORD>((remaining - kSpinLeadSeconds) * 1000.0));
            }
        }

        while (Now() < target) {
            YieldProcessor();
        }
    }

    static inline std::mutex s_timerMutex;
    static inline std::atomic<bool> s_timerReady{ false };
    static inline HANDLE s_hTimer = nullptr;
    static inline HMODULE s_hWinmm = nullptr;
    static inline TimePeriodFn s_timeEndPeriod = nullptr;
    static inline bool s_timerPeriodActive = false;

    std::atomic<LONGLONG> m_period{ 0 };
    std::atomic<bool> m_restart{ true };
    LONGLONG m_next = 0;
};

HighResFrameLimiter g_mainLimiter;
HighResFrameLimiter g_cutsceneLimiter;
HighResFrameLimiter g_minigameLimiter;
HighResFrameLimiter g_qteLimiter;

std::atomic<bool> g_limitBeforePresent{ false };
std::atomic<bool> g_qteManualCapActive{ false };
std::atomic<bool> g_minigameCapActive{ false };
uint32_t* g_pMinigameCounter = nullptr;
bool g_prevHotkeyDown = false;

bool g_hasLoggedFpsLimit = false;
int32_t g_lastLoggedTarget = 0;
int32_t g_lastLoggedRefresh = 0;
int32_t g_lastLoggedEffective = -1;

MidHook g_refreshRateHook;
MidHook g_beforePresentHook;
MidHook g_minigameHook;
MidHook g_scriptTimerHook;
MidHook g_logicalFrameHook;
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

uint32_t g_logicalFrameCount = 0;
double g_logicalFrameAcc = 0.0;

// Static constant 0.0f pointed to by patched initial loading screen timer check
alignas(16) float g_zeroFloat = 0.0f;

int32_t QueryMonitorRefreshHz() {
    HWND hwnd = GetGameVars().gameHwnd.load(std::memory_order_acquire);
    if (hwnd) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
                return static_cast<int32_t>(dm.dmDisplayFrequency);
            }
        }
    }

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
        return static_cast<int32_t>(dm.dmDisplayFrequency);
    }
    return 0;
}

void UpdateMainLimiterFromRefresh(int32_t refreshHz) {
    const int32_t target = Config::Get().targetFPS;
    float effective = 0.0f;

    if (target > 0) {
        effective = static_cast<float>(target);
    } else if (target < 0) {
        if (refreshHz <= 0) {
            refreshHz = QueryMonitorRefreshHz();
        }
        effective = (refreshHz > 0) ? static_cast<float>(refreshHz + target) : 0.0f;
        if (effective < 30.0f && refreshHz > 0) {
            effective = 30.0f;
        }
    }

    const int32_t effectiveInt = static_cast<int32_t>(effective);
    if (g_hasLoggedFpsLimit &&
        target == g_lastLoggedTarget &&
        refreshHz == g_lastLoggedRefresh &&
        effectiveInt == g_lastLoggedEffective) {
        return;
    }

    g_hasLoggedFpsLimit = true;
    g_lastLoggedTarget = target;
    g_lastLoggedRefresh = refreshHz;
    g_lastLoggedEffective = effectiveInt;

    g_mainLimiter.SetLimit(effective);

    if (target > 0) {
        LOG_INFO("Main gameplay FPS limit set to fixed %d FPS.", target);
    } else if (target < 0) {
        if (refreshHz > 0) {
            LOG_INFO("Main gameplay FPS limit synced to monitor (%d Hz %+d = %.0f FPS).", refreshHz, target, effective);
        } else {
            LOG_INFO("Main gameplay FPS is UNLOCKED (monitor refresh rate unavailable for TargetFPS=%d).", target);
        }
    } else {
        LOG_INFO("Main gameplay FPS is UNLOCKED (TargetFPS=0).");
    }
}

void PollQteHotkey() {
    const uint32_t vk = Config::Get().qteCapHotkey;
    if (vk == 0) return;

    HWND fg = GetForegroundWindow();
    if (!fg) {
        g_prevHotkeyDown = false;
        return;
    }
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid != GetCurrentProcessId()) {
        g_prevHotkeyDown = false;
        return;
    }

    bool down = (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
    if (down && !g_prevHotkeyDown) {
        bool nowActive = !g_qteManualCapActive.load(std::memory_order_relaxed);
        g_qteManualCapActive.store(nowActive, std::memory_order_relaxed);
        MessageBeep(nowActive ? MB_ICONASTERISK : MB_OK);
        LOG_INFO("QTE FPS Cap toggled %s (%d FPS).", nowActive ? "ON" : "OFF", Config::Get().qteCapFPS);
    }
    g_prevHotkeyDown = down;
}

void ApplyFramePacing() {
    PollQteHotkey();

    auto& gv = GetGameVars();
    const auto& cfg = Config::Get();

    // Never cap loading screens when UnlockLoadingFPS is enabled
    if (cfg.unlockLoadingFPS && gv.IsLoadingScreenActive()) {
        return;
    }

    // Priority 1: Manual QTE cap (e.g. "Out of Commission" helicopter climb)
    if (g_qteManualCapActive.load(std::memory_order_relaxed)) {
        g_qteLimiter.Sync();
        return;
    }

    // Priority 2: Framerate-sensitive minigames (auto-disables when engine counter returns to 0)
    if (cfg.minigameFPSLimit > 0 &&
        g_minigameCapActive.load(std::memory_order_relaxed) &&
        g_pMinigameCounter && *g_pMinigameCounter > 0) {
        g_minigameLimiter.Sync();
        return;
    }

    // Priority 3: Cutscene cap (eliminates >60 FPS cutscene zoom/camera bugs)
    if (cfg.cutsceneFPSLimit > 0 && gv.IsCutsceneRunning()) {
        g_cutsceneLimiter.Sync();
        return;
    }

    // Priority 4: Main gameplay cap (no-op if TargetFPS == 0 / unlocked)
    if (g_mainLimiter.IsActive()) {
        g_mainLimiter.Sync();
    }
}

void __cdecl FallbackLimitFrame() {
    if (!g_limitBeforePresent.load(std::memory_order_relaxed)) {
        ApplyFramePacing();
    }
}

void __cdecl OnBeforePresent(HookContext*, void*) {
    ApplyFramePacing();
}

void __cdecl OnSetRefreshRate(HookContext* ctx, void*) {
    if (!ctx) return;
    int32_t hz = static_cast<int32_t>(ctx->eax);
    UpdateMainLimiterFromRefresh(hz);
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

// Track minigame scripts that break at high FPS (pool, bowling, air hockey, arm wrestling, drinking)
void __cdecl OnSetMinigameInProgress(HookContext* ctx, void*) {
    if (!ctx || !ctx->eax) return;

    const auto* threadPtr = reinterpret_cast<const uint8_t*>(ctx->eax);
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(threadPtr, &mbi, sizeof(mbi)) == sizeof(mbi) &&
        mbi.State == MEM_COMMIT &&
        (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
        !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        const uintptr_t threadAddr = reinterpret_cast<uintptr_t>(threadPtr);
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regionEnd = baseAddr + mbi.RegionSize;
        if (threadAddr < baseAddr || threadAddr >= regionEnd) {
            return;
        }

        // Check known GTA IV minigame script names strictly within the remaining committed region
        static const char* kMinigames[] = {
            "pool_game", "air_hockey", "arm_wrestling", "tenpinbowl", "drinking", "darts"
        };
        const char* scan = reinterpret_cast<const char*>(threadPtr);
        const size_t maxScan = std::min<size_t>(256, static_cast<size_t>(regionEnd - threadAddr));
        bool matched = false;
        for (const char* name : kMinigames) {
            const size_t len = std::strlen(name);
            for (size_t off = 0; off + len <= maxScan; ++off) {
                if (_strnicmp(scan + off, name, len) == 0) {
                    matched = true;
                    break;
                }
            }
            if (matched) break;
        }
        g_minigameCapActive.store(matched, std::memory_order_relaxed);
        if (matched) {
            LOG_DEBUG("Detected framerate-sensitive minigame script; applying %d FPS cap.", Config::Get().minigameFPSLimit);
        }
    }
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
// 30 Hz Logical Frame Counter & High-FPS Camera Turning Fixes
// ============================================================================
void __cdecl OnUpdateLogicalFrame(HookContext*, void*) {
    auto& gv = GetGameVars();
    if (!gv.pTimeStep) return;
    const float dt = *gv.pTimeStep;
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.5f) return;

    g_logicalFrameAcc += static_cast<double>(dt);
    constexpr double kStep30Hz = 1.0 / 30.0;
    while (g_logicalFrameAcc >= kStep30Hz) {
        g_logicalFrameAcc -= kStep30Hz;
        ++g_logicalFrameCount;
    }
}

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
    if (!gv.pTimeStep) return;
    const float dt = *gv.pTimeStep;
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

    // 3. 30 Hz logical frame counter in CTimer::Update + cop chase radar blip speed
    {
        size_t hitCount = 0;
        uintptr_t logicalSite = Pattern::FindUnique("A1 ? ? ? ? F3 0F 11 05 ? ? ? ? FF 35", 0, &hitCount);
        if (logicalSite && g_logicalFrameHook.Install(logicalSite, &OnUpdateLogicalFrame, 5)) {
            LOG_DEBUG("Installed 30 Hz logical frame counter hook at 0x%08X.", static_cast<uint32_t>(logicalSite));

            size_t blipHits = 0;
            uintptr_t blipSite = Pattern::FindUnique("A1 ? ? ? ? 6B C0 ? 53", 0, &blipHits);
            if (blipSite) {
                std::memcpy(g_copBlipOrigBytes, reinterpret_cast<const void*>(blipSite + 1), sizeof(g_copBlipOrigBytes));
                uint32_t* pLogical = &g_logicalFrameCount;
                if (Pattern::WriteValue<uint32_t*>(blipSite + 1, pLogical)) {
                    g_copBlipPatchAddr = blipSite + 1;
                    LOG_INFO("Fixed cop chase radar blip animation speed at 0x%08X.", static_cast<uint32_t>(blipSite));
                }
            }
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
    auto& gv = GetGameVars();

    g_cutsceneLimiter.SetLimit(static_cast<float>(cfg.cutsceneFPSLimit));
    g_minigameLimiter.SetLimit(static_cast<float>(cfg.minigameFPSLimit));
    g_qteLimiter.SetLimit(static_cast<float>(cfg.qteCapFPS));
    UpdateMainLimiterFromRefresh(gv.pActiveRefreshRate ? *gv.pActiveRefreshRate : 0);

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

    // 3. Hook right before SwapChain::Present for jitter-free frame pacing & cutscene/QTE limiting
    //    Instruction at +0: `A1 xx xx xx xx` (mov eax, [imm32] -> 5 bytes)
    {
        size_t hitCount = 0;
        uintptr_t presentSite = Pattern::FindUnique(
            "A1 ? ? ? ? 6A 01 8B 08 6A 00 6A 00 6A 00 6A 00 50 FF 51 0C 3D 1C 02 76 88 75", 0, &hitCount);
        if (presentSite) {
            if (g_beforePresentHook.Install(presentSite, &OnBeforePresent, 5)) {
                g_limitBeforePresent.store(true, std::memory_order_relaxed);
                LOG_INFO("Installed pre-Present high-resolution frame pacer at 0x%08X.",
                         static_cast<uint32_t>(presentSite));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Pre-Present hook pattern matched %zu locations; using fallback limiter site.", hitCount);
        } else {
            LOG_WARN("Pre-Present hook pattern not found; using fallback limiter site.");
        }
    }

    // 4. Unlock loading screen FPS caps (initial boot load + in-game save loads)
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

    // 5. Hook SET_MINIGAME_IN_PROGRESS to auto-cap high-FPS-broken minigames
    //    Instruction at +7: `FF 05 xx xx xx xx` (inc dword ptr [g_minigameCounter] -> 6 bytes)
    if (cfg.minigameFPSLimit > 0) {
        size_t hitCount = 0;
        uintptr_t minigameSite = Pattern::FindUnique("C6 80 ? ? ? ? 00 FF 05 ? ? ? ? C3", 7, &hitCount);
        if (minigameSite) {
            g_pMinigameCounter = Pattern::ReadValue<uint32_t*>(minigameSite + 2);
            if (g_minigameHook.Install(minigameSite, &OnSetMinigameInProgress, 6)) {
                LOG_INFO("Hooked SET_MINIGAME_IN_PROGRESS at 0x%08X (counter=0x%08X).",
                         static_cast<uint32_t>(minigameSite),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_pMinigameCounter)));
            }
        } else if (hitCount > 1) {
            LOG_WARN("SET_MINIGAME_IN_PROGRESS matched %zu locations; skipping hook.", hitCount);
        } else {
            LOG_WARN("SET_MINIGAME_IN_PROGRESS pattern not found.");
        }
    }

    // 6. Fractional millisecond clock carry (fixes infinite loading screens at unlocked FPS)
    if (cfg.fixMillisecondClocks) {
        InstallMillisecondClockFixes();
    }

    // 7. High-FPS physics sub-step stabilization
    if (cfg.fixHighFPSPhysics) {
        InstallPhysicsFix();
    }

    // 8. High-FPS AI navigation (traffic jams), police pinned-down decay & cop radar blip fixes
    if (cfg.fixAiAndTrafficHighFPS) {
        InstallAiAndTrafficFixes();
    }

    // 9. High-FPS on-foot running camera auto-center & vehicle camera fixes
    if (cfg.fixCameraHighFPS) {
        InstallCameraFixes();
    }
}

void RemoveFramerateUnlockPatches() {
    g_crouchZHook.Remove();
    g_followPedAutoCenterHook.Remove();
    g_logicalFrameHook.Remove();
    g_decreasePinnedDownHook.Remove();
    g_processStaticCounterHook.Remove();
    g_physicsUpdateHook.Remove();
    g_scriptTimerHook.Remove();
    for (auto& h : g_clockHooks) {
        h.Remove();
    }
    g_clockHooks.clear();
    g_minigameHook.Remove();
    g_beforePresentHook.Remove();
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

    g_limitBeforePresent.store(false, std::memory_order_relaxed);
    g_qteManualCapActive.store(false, std::memory_order_relaxed);
    g_minigameCapActive.store(false, std::memory_order_relaxed);
    g_pMinigameCounter = nullptr;
    g_prevHotkeyDown = false;
    g_pDiMouseAxisX = nullptr;
    g_pDiMouseAxisY = nullptr;
    g_lastMouseMoveMs = 0;
    g_hasMouseMoved = false;
    g_logicalFrameCount = 0;
    g_logicalFrameAcc = 0.0;

    g_hasLoggedFpsLimit = false;
    g_lastLoggedTarget = 0;
    g_lastLoggedRefresh = 0;
    g_lastLoggedEffective = -1;

    PedAiFixes::Reset();
    MillisecondCarry::Reset();
    HighResFrameLimiter::ShutdownTimers();
}

} // namespace ModernUnlock
