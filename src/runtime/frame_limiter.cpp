#include "runtime/frame_limiter.hpp"

#include <windows.h>
#include <algorithm>
#include <mutex>

// WaitUntil and FrameLimiter::Sync closely follow the frame limiter in FusionFix's framelimit.ixx
// (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock {

namespace {

using TimePeriodFn = UINT(WINAPI*)(UINT);

std::mutex g_timerMutex;
bool g_timerReady = false;
HANDLE g_timer = nullptr;
HMODULE g_winmm = nullptr;
TimePeriodFn g_endPeriod = nullptr;

HANDLE GetTimer() {
    std::lock_guard<std::mutex> lock(g_timerMutex);
    if (g_timerReady) return g_timer;
    g_timerReady = true;

    constexpr DWORD kHighResolution = 0x00000002; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, kHighResolution, TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (g_timer) return g_timer;

    // Before Windows 10 1803: a normal timer, with the system tick raised to 1 ms.
    g_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (g_timer && (g_winmm = LoadLibraryExW(L"winmm.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) != nullptr) {
        const auto begin = reinterpret_cast<TimePeriodFn>(reinterpret_cast<void*>(GetProcAddress(g_winmm, "timeBeginPeriod")));
        const auto end = reinterpret_cast<TimePeriodFn>(reinterpret_cast<void*>(GetProcAddress(g_winmm, "timeEndPeriod")));
        if (begin && end && begin(1) == 0) g_endPeriod = end;
    }
    return g_timer;
}

void WaitUntil(int64_t target) {
    const int64_t freq = QpcFrequency();
    const int64_t spinLead = freq * 3 / 2000; // the last 1.5 ms are spent spinning
    const int64_t remaining = target - QpcNow();
    if (remaining > spinLead) {
        const int64_t wait100ns = (remaining - spinLead) * 10000000 / freq;
        const HANDLE timer = GetTimer();
        LARGE_INTEGER due{};
        due.QuadPart = -wait100ns;
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, 1000);
        } else {
            Sleep(static_cast<DWORD>(wait100ns / 10000));
        }
    }
    while (QpcNow() < target) {
        YieldProcessor();
    }
}

} // namespace

int64_t QpcNow() {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return li.QuadPart;
}

int64_t QpcFrequency() {
    static const int64_t freq = [] {
        LARGE_INTEGER li{};
        QueryPerformanceFrequency(&li);
        return li.QuadPart > 0 ? li.QuadPart : 1;
    }();
    return freq;
}

uint32_t QpcToMicros(int64_t ticks) {
    if (ticks <= 0) return 0;
    const int64_t freq = QpcFrequency();
    if (ticks / freq >= 4000) return 0xFFFFFFFFu;
    return static_cast<uint32_t>(ticks * 1000000 / freq);
}

uint32_t FrameLimiter::Sync(int32_t fps) {
    if (fps <= 0) {
        m_fps = 0;
        return 0;
    }
    const int64_t slot = QpcFrequency() / fps;
    const int64_t now = QpcNow();
    if (fps != m_fps) {
        m_fps = fps;
        m_next = 0;
    }
    if (now >= m_next || m_next - now > 2 * slot) {
        m_next = now + slot;
        return 0;
    }
    WaitUntil(m_next);
    m_next += slot;
    return QpcToMicros(QpcNow() - now);
}

void FrameLimiter::ShutdownTimers() {
    std::lock_guard<std::mutex> lock(g_timerMutex);
    if (g_endPeriod) g_endPeriod(1);
    g_endPeriod = nullptr;
    if (g_winmm) FreeLibrary(g_winmm);
    g_winmm = nullptr;
    if (g_timer) CloseHandle(g_timer);
    g_timer = nullptr;
    g_timerReady = false;
}

} // namespace ModernUnlock
