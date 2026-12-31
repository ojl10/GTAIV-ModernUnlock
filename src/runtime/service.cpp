#include "runtime/service.hpp"
#include "core/config.hpp"
#include "core/crash_handler.hpp"
#include "core/logger.hpp"
#include "game/game_vars.hpp"
#include "game/scripts.hpp"
#include "patches/adaptive_streaming.hpp"
#include "recorder/recorder.hpp"
#include "runtime/frame_loop.hpp"
#include "runtime/memory_watch.hpp"
#include "runtime/overlay.hpp"
#include "runtime/pacing.hpp"

#include <windows.h>
#include <cstring>
#include <vector>

namespace ModernUnlock::Service {

namespace {

HANDLE g_stopEvent = nullptr;
HANDLE g_thread = nullptr;
std::wstring g_iniPath;

class SettingsWatcher {
public:
    void Check() {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(g_iniPath.c_str(), GetFileExInfoStandard, &info)) return;
        const uint64_t stamp = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                               info.ftLastWriteTime.dwLowDateTime;
        if (m_loaded == 0) {
            m_loaded = m_seen = stamp;
            return;
        }
        // Wait until the file has not changed for one round, so that a half-saved file is not read.
        const bool settled = stamp == m_seen;
        m_seen = stamp;
        if (stamp == m_loaded || !settled) return;

        const ModConfig& before = Config::Get();
        if (!Config::Reload(g_iniPath)) return;
        m_loaded = stamp;
        const ModConfig& after = Config::Get();

        Logger::SetVerbose(after.verbose);
        LOG_INFO("Settings reloaded.");
        for (const std::string& warning : after.warnings) LOG_WARN("Config: %s", warning.c_str());
        std::string restart;
        for (const std::string& key : Config::RestartOnlyChanges(before, after)) {
            restart += (restart.empty() ? "" : ", ") + key;
        }
        if (!restart.empty()) LOG_INFO("Changes that need a restart of the game: %s", restart.c_str());
        Overlay::ShowMessage(restart.empty() ? "Settings reloaded" : "Settings reloaded. Restart the game for: " + restart);
        Recorder::AddEvent(Flight::EventType::SettingsReloaded);
    }

private:
    uint64_t m_loaded = 0;
    uint64_t m_seen = 0;
};

class ScriptWatcher {
public:
    void Check() {
        const ModConfig& cfg = Config::Get();
        const size_t count = Scripts::Snapshot(m_scripts);
        int32_t fps = 0;
        const Scripts::Script* capped = nullptr;
        const Scripts::Script* mission = nullptr;
        for (size_t i = 0; i < count; ++i) {
            const Scripts::Script& s = m_scripts[i];
            const int32_t cap = Config::MissionCapFor(cfg, s.name);
            if (cap > 0 && (fps == 0 || cap < fps)) {
                fps = cap;
                capped = &s;
            }
            // The newest mission thread is the one the player is in.
            if (s.onMission && (!mission || s.threadId > mission->threadId)) mission = &s;
        }
        const Scripts::Script* shown = capped ? capped : mission;
        const char* name = shown ? shown->name : "";
        if (std::strncmp(name, m_current, sizeof(m_current)) != 0 || fps != m_fps) {
            if (shown) {
                LOG_INFO("Mission script '%s' is running%s.", name, fps > 0 ? "; its FPS cap applies" : "");
            } else {
                LOG_DEBUG("No mission script is running.");
            }
            std::memcpy(m_current, shown ? shown->name : Scripts::Script{}.name, sizeof(m_current));
            m_fps = fps;
        }
        Pacing::SetMissionCap(fps, name);
        Recorder::SetMission(name);
    }

private:
    Scripts::List m_scripts{};
    char m_current[Scripts::kNameSize]{};
    int32_t m_fps = 0;
};

class FreezeWatcher {
public:
    void Check() {
        const uint32_t silentMs = Recorder::MsSinceLastFrame();
        const GameVars& gv = GetGameVars();
        if (silentMs < 1000) {
            if (m_hangMs > 0) {
                LOG_WARN("The game responds again after %u s.", m_hangMs / 1000);
                Recorder::AddEvent(Flight::EventType::HangEnd, m_hangMs / 1000);
            }
            m_hangMs = 0;
            m_dumped = false;
            return;
        }
        // Loading can take long without a picture. A minimised or covered game may stop drawing on purpose, so in
        // the background only Windows' own judgement counts.
        const uint32_t limitMs = gv.IsLoadingScreenActive() ? 30000 : 6000;
        if (silentMs < limitMs) return;
        const HWND window = gv.gameHwnd.load(std::memory_order_acquire);
        DWORD pid = 0;
        if (const HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
        if (m_hangMs == 0 && pid != GetCurrentProcessId() && !(window && IsHungAppWindow(window))) return;

        if (m_hangMs == 0) {
            LOG_WARN("No new frame for %u s.", silentMs / 1000);
            Recorder::AddEvent(Flight::EventType::Hang, silentMs / 1000);
        }
        m_hangMs = silentMs;
        if (!m_dumped && silentMs >= limitMs + 9000) {
            m_dumped = true;
            WriteHangDump();
        }
    }

private:
    uint32_t m_hangMs = 0;
    bool m_dumped = false;
};

DWORD WINAPI ThreadMain(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    SettingsWatcher settings;
    static ScriptWatcher scripts; // too large for a stack
    FreezeWatcher freezes;
    ULONGLONG nextMemory = 0;
    ULONGLONG nextSettings = 0;
    ULONGLONG nextFilter = 0;

    while (WaitForSingleObject(g_stopEvent, 250) == WAIT_TIMEOUT) {
        const ULONGLONG now = GetTickCount64();
        FrameLoop::PollDevice();
        scripts.Check();
        if (now >= nextMemory) {
            const VasSnapshot snap = MemoryWatch::Refresh();
            AdaptiveStreaming::Update(static_cast<uint32_t>(snap.roomMB), static_cast<uint32_t>(snap.largestFreeBlockMB), now);
            nextMemory = now + (AdaptiveStreaming::IsShort() ? 500 : 2000);
        }
        Recorder::Tick(MemoryWatch::Last(), AdaptiveStreaming::IsInstalled() ? AdaptiveStreaming::Percent() : 100);
        freezes.Check();
        if (now >= nextSettings) {
            settings.Check();
            nextSettings = now + 750;
        }
        if (now >= nextFilter) {
            ReassertCrashHandler();
            nextFilter = now + 5000;
        }
    }
    return 0;
}

} // namespace

void Start(const std::wstring& iniPath) {
    if (g_thread) return;
    g_iniPath = iniPath;
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_stopEvent) g_thread = CreateThread(nullptr, 0, &ThreadMain, nullptr, 0, nullptr);
    if (!g_thread) LOG_ERROR("The background thread could not be started; mission caps, live settings and freeze detection are off.");
}

void Stop() {
    if (g_thread) {
        SetEvent(g_stopEvent);
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    if (g_stopEvent) CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;
}

} // namespace ModernUnlock::Service
