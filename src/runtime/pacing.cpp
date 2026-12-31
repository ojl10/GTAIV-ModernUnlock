#include "runtime/pacing.hpp"
#include "core/config.hpp"
#include "core/logger.hpp"
#include "game/game_vars.hpp"
#include "runtime/frame_limiter.hpp"
#include "runtime/overlay.hpp"

#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace ModernUnlock::Pacing {

namespace {

FrameLimiter g_limiter;    // render thread only
CapSwitch g_switch;        // render thread only
bool g_keyWasDown = false; // render thread only
Cap g_lastMain;            // render thread only
bool g_autoWasAvailable = false;

std::atomic<int32_t> g_refreshHz{ 0 };
std::atomic<bool> g_minigame{ false };
std::atomic<const uint32_t*> g_minigameCounter{ nullptr };

std::mutex g_mutex; // guards the two below
Status g_status;
struct {
    int32_t fps = 0;
    char script[24]{};
} g_mission;

int32_t QueryMonitorRefreshHz() {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (HWND hwnd = GetGameVars().gameHwnd.load(std::memory_order_acquire)) {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (mon && GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) &&
            dm.dmDisplayFrequency > 1) {
            return static_cast<int32_t>(dm.dmDisplayFrequency);
        }
    }
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
        return static_cast<int32_t>(dm.dmDisplayFrequency);
    }
    return 0;
}

Cap CurrentMainCap(const ModConfig& cfg) {
    if (cfg.companion) return {}; // FusionFix has its own limiter

    int32_t hz = 0;
    if (cfg.targetFPS < 0) {
        hz = g_refreshHz.load(std::memory_order_relaxed);
        if (hz <= 0) {
            hz = QueryMonitorRefreshHz();
            g_refreshHz.store(hz > 0 ? hz : 60, std::memory_order_relaxed);
        }
    }
    const Cap cap = MainCap(cfg.targetFPS, hz, kEngineMaxFps);
    if (!(cap == g_lastMain)) {
        g_lastMain = cap;
        if (cfg.targetFPS < 0) {
            LOG_INFO("Main FPS limit: %d FPS (monitor %d Hz %+d).", cap.fps, hz, cfg.targetFPS);
        } else {
            LOG_INFO("Main FPS limit: %d FPS (%s).", cap.fps, CapReasonText(cap.reason));
        }
    }
    return cap;
}

bool IsFocused() {
    const HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void PollKey(const ModConfig& cfg, bool focused, bool autoAvailable, int32_t autoFps) {
    if (cfg.qteCapHotkey == 0) {
        g_switch.manual = false;
        return;
    }
    const bool down = focused && (GetAsyncKeyState(static_cast<int>(cfg.qteCapHotkey)) & 0x8000) != 0;
    if (down && !g_keyWasDown) {
        g_switch = PressCapKey(g_switch, autoAvailable);
        const bool on = g_switch.manual || (autoAvailable && !g_switch.autoSuspended);
        char text[64];
        if (on) {
            std::snprintf(text, sizeof(text), "FPS cap on: %d", g_switch.manual ? cfg.qteCapFPS : autoFps);
        } else {
            std::snprintf(text, sizeof(text), "FPS cap off");
        }
        Overlay::ShowMessage(text);
        if (!cfg.showMessages) MessageBeep(on ? MB_ICONASTERISK : MB_OK);
        LOG_INFO("%s (hotkey).", text);
    }
    g_keyWasDown = down;
}

} // namespace

uint32_t OnFrame() {
    const ModConfig& cfg = Config::Get();
    const GameVars& gv = GetGameVars();

    int32_t missionFps = 0;
    char script[24]{};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        missionFps = g_mission.fps;
        std::memcpy(script, g_mission.script, sizeof(script));
    }
    const uint32_t* counter = g_minigameCounter.load(std::memory_order_relaxed);
    const int32_t minigameFps = g_minigame.load(std::memory_order_relaxed) && counter && *counter > 0
                                    ? cfg.minigameFPSLimit : 0;

    const bool autoAvailable = missionFps > 0 || minigameFps > 0;
    const int32_t autoFps = missionFps > 0 && (minigameFps <= 0 || missionFps < minigameFps) ? missionFps : minigameFps;
    if (!autoAvailable) g_switch.autoSuspended = false; // the next mission starts with its cap on again

    const bool focused = IsFocused();
    PollKey(cfg, focused, autoAvailable, autoFps);
    if (autoAvailable && !g_autoWasAvailable) {
        char text[96];
        std::snprintf(text, sizeof(text), "%d FPS cap for this %s (%s switches it off)", autoFps,
                      autoFps == missionFps ? "mission" : "minigame", KeyName(cfg.qteCapHotkey).c_str());
        Overlay::ShowMessage(text);
    }
    g_autoWasAvailable = autoAvailable;

    CapInputs in;
    in.uncappedLoading = cfg.unlockLoadingFPS && gv.IsLoadingScreenActive();
    in.main = CurrentMainCap(cfg);
    in.cutscene = gv.IsCutsceneRunning() ? cfg.cutsceneFPSLimit : 0;
    in.minigame = g_switch.autoSuspended ? 0 : minigameFps;
    in.mission = g_switch.autoSuspended ? 0 : missionFps;
    in.manual = g_switch.manual ? cfg.qteCapFPS : 0;
    in.background = focused ? 0 : cfg.backgroundFPSLimit;
    const Cap cap = DecideCap(in);

    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_status.cap = cap;
        g_status.autoSuspended = g_switch.autoSuspended;
        g_status.focused = focused;
        std::memcpy(g_status.missionScript, script, sizeof(script));
    }
    return g_limiter.Sync(cap.fps);
}

Status GetStatus() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_status;
}

void SetMissionCap(int32_t fps, const char* scriptName) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_mission.fps = fps;
    std::snprintf(g_mission.script, sizeof(g_mission.script), "%s", scriptName ? scriptName : "");
}

void SetMinigame(bool active, const uint32_t* counter) {
    g_minigameCounter.store(counter, std::memory_order_relaxed);
    g_minigame.store(active, std::memory_order_relaxed);
}

void SetRefreshRate(int32_t hz) {
    g_refreshHz.store(hz > 1 ? hz : 0, std::memory_order_relaxed);
}

void Reset() {
    g_limiter.Restart();
    g_switch = {};
    g_keyWasDown = false;
    g_autoWasAvailable = false;
    g_lastMain = {};
    g_refreshHz.store(0);
    SetMinigame(false, nullptr);
    SetMissionCap(0, "");
    FrameLimiter::ShutdownTimers();
}

std::string KeyName(uint32_t vk) {
    char buf[32]{};
    if (vk >= VK_F1 && vk <= VK_F24) {
        std::snprintf(buf, sizeof(buf), "F%u", vk - VK_F1 + 1);
        return buf;
    }
    LONG scan = static_cast<LONG>(MapVirtualKeyA(vk, MAPVK_VK_TO_VSC)) << 16;
    if ((vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE) scan |= 1 << 24; // extended keys
    if (scan != 0 && GetKeyNameTextA(scan, buf, sizeof(buf)) > 0) return buf;
    std::snprintf(buf, sizeof(buf), "key 0x%02X", vk);
    return buf;
}

} // namespace ModernUnlock::Pacing
