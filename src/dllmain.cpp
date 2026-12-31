#include "core/config.hpp"
#include "core/crash_handler.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/paths.hpp"
#include "core/pattern.hpp"
#include "core/version.hpp"
#include "game/game_vars.hpp"
#include "game/unpack.hpp"
#include "patches/adaptive_streaming.hpp"
#include "patches/companion.hpp"
#include "patches/patches.hpp"
#include "recorder/recorder.hpp"
#include "recorder/report.hpp"
#include "runtime/exit_watch.hpp"
#include "runtime/frame_loop.hpp"
#include "runtime/overlay.hpp"
#include "runtime/service.hpp"

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>

namespace {

HMODULE g_selfModule = nullptr;
std::once_flag g_bootOnce;
std::once_flag g_patchOnce;
std::atomic<bool> g_patchesApplied{ false };
std::atomic<bool> g_bootstrapHooksRestored{ false };

using GetStartupInfoWFn = void(WINAPI*)(LPSTARTUPINFOW);
using GetStartupInfoAFn = void(WINAPI*)(LPSTARTUPINFOA);
using GetCommandLineAFn = LPSTR(WINAPI*)();

GetStartupInfoWFn g_origGetStartupInfoW = nullptr;
GetStartupInfoAFn g_origGetStartupInfoA = nullptr;
GetCommandLineAFn g_origGetCommandLineA = nullptr;

void RestoreBootstrapHooks() {
    if (g_bootstrapHooksRestored.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (g_origGetStartupInfoW) {
        ModernUnlock::HookIAT("kernel32.dll", "GetStartupInfoW", reinterpret_cast<void*>(g_origGetStartupInfoW));
    }
    if (g_origGetStartupInfoA) {
        ModernUnlock::HookIAT("kernel32.dll", "GetStartupInfoA", reinterpret_cast<void*>(g_origGetStartupInfoA));
    }
    if (g_origGetCommandLineA) {
        ModernUnlock::HookIAT("kernel32.dll", "GetCommandLineA", reinterpret_cast<void*>(g_origGetCommandLineA));
    }
}

void ApplyAllPatches() {
    std::call_once(g_patchOnce, []() {
        RestoreBootstrapHooks();

        LOG_INFO("Executable code verified unpacked; resolving symbols and installing patches...");
        ModernUnlock::ReassertCrashHandler();
        ModernUnlock::GetGameVars().ResolveAll();
        ModernUnlock::InstallBootDiagnosticsAndFixes();
        ModernUnlock::InstallVramAndMemoryPatches();
        ModernUnlock::InstallFramerateUnlockPatches();
        ModernUnlock::InstallHighFpsExtras();
        if (ModernUnlock::Config::Get().adaptiveStreaming) ModernUnlock::AdaptiveStreaming::Install();
        ModernUnlock::FrameLoop::Install(ModernUnlock::Config::Get().companion);
        ModernUnlock::Service::Start(ModernUnlock::Paths::PluginBase() + L".ini");

        g_patchesApplied.store(true, std::memory_order_release);
        LOG_INFO("GTAIV.ModernUnlock initialization complete.");
    });
}

void WINAPI BootstrapGetStartupInfoW(LPSTARTUPINFOW lpStartupInfo) {
    if (!g_patchesApplied.load(std::memory_order_acquire) && ModernUnlock::IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetStartupInfoW; running deferred initialization.");
        ApplyAllPatches();
    }
    if (g_origGetStartupInfoW) {
        g_origGetStartupInfoW(lpStartupInfo);
    }
}

void WINAPI BootstrapGetStartupInfoA(LPSTARTUPINFOA lpStartupInfo) {
    if (!g_patchesApplied.load(std::memory_order_acquire) && ModernUnlock::IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetStartupInfoA; running deferred initialization.");
        ApplyAllPatches();
    }
    if (g_origGetStartupInfoA) {
        g_origGetStartupInfoA(lpStartupInfo);
    }
}

LPSTR WINAPI BootstrapGetCommandLineA() {
    if (!g_patchesApplied.load(std::memory_order_acquire) && ModernUnlock::IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetCommandLineA; running deferred initialization.");
        ApplyAllPatches();
    }
    return g_origGetCommandLineA ? g_origGetCommandLineA() : nullptr;
}

std::string GameVersion() {
    const std::wstring path = ModernUnlock::Paths::ModulePath(nullptr);
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    std::string data(size, '\0');
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!size || !GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info) {
        return {};
    }
    return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
           std::to_string(HIWORD(info->dwFileVersionLS)) + "." + std::to_string(LOWORD(info->dwFileVersionLS));
}

// Starts a new recording and turns the last one into a report.
void StartRecorder() {
    using namespace ModernUnlock;
    const ModConfig& cfg = Config::Get();
    const std::wstring& folder = Paths::DataFolder();

    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatusEx(&memory);
    Recorder::SessionInfo info;
    info.gameVersion = GameVersion();
    info.systemRamMB = static_cast<uint32_t>(memory.ullTotalPhys >> 20);
    info.arenaMB = cfg.expandStreamingArenaMB;
    info.companion = cfg.companion;
    info.targetFps = cfg.targetFPS;
    const auto previous = Recorder::Start(folder, info);

    if (!previous || cfg.recorderReport == 0 || !Flight::IsWorthReporting(*previous)) return;
    const Flight::Analysis analysis = Flight::Analyze(*previous);
    LOG_INFO("Last session: %s %s", analysis.headline.c_str(), analysis.summary.c_str());
    const bool clean = analysis.verdict == Flight::Verdict::Clean;
    if (clean && cfg.recorderReport < 2) return;
    if (Flight::WriteReport(*previous, analysis, folder, static_cast<size_t>(cfg.keepReports)).empty()) {
        LOG_WARN("The report of the last session could not be written.");
    } else if (!clean) {
        Overlay::ShowMessage(analysis.headline + " See Last session report.html in the mod's folder.");
    }
}

void BootstrapMod() {
    std::call_once(g_bootOnce, []() {
        using namespace ModernUnlock;
        Paths::Init(g_selfModule);
        const std::wstring iniPath = Paths::PluginBase() + L".ini";

        const int32_t companion = Config::ReadCompanionSetting(iniPath);
        const bool fusionFix = IsFusionFixPresent();
        Config::SetCompanionMode(companion == 1 || (companion < 0 && fusionFix));
        Config::Load(iniPath);
        const auto& cfg = Config::Get();

        Logger::Init(Paths::PluginBase() + L".log", cfg.verbose, Paths::DataFolder() + L"logs\\",
                     static_cast<size_t>(cfg.keepLogs));
        LOG_INFO("GTAIV.ModernUnlock v" MODERNUNLOCK_VERSION " loaded.");
        for (const auto& warning : cfg.warnings) {
            LOG_WARN("Config: %s", warning.c_str());
        }
        if (cfg.companion) {
            LOG_INFO("Companion mode: FusionFix does the game fixes; this mod adds the flight recorder, crash reports, "
                     "overlay and smart FPS caps.");
        } else if (fusionFix) {
            LOG_WARN("FusionFix is installed too, but FusionFixCompanion=0. Both mods patch the same code; expect crashes.");
        }
        LOG_INFO("Config: TargetFPS=%d | CutsceneFPS=%d | MinigameFPS=%d | BackgroundFPS=%d | QTECapFPS=%d (VK=0x%X)",
                 cfg.targetFPS, cfg.cutsceneFPSLimit, cfg.minigameFPSLimit, cfg.backgroundFPSLimit, cfg.qteCapFPS,
                 cfg.qteCapHotkey);
        LOG_INFO("Config: FixModernVRAM=%d (Override=%u MB, Min=%u MB) | StreamingArena=%u MB | AdaptiveStreaming=%d | Borderless=%d",
                 cfg.fixModernVRAM ? 1 : 0, cfg.overrideVRAM_MB, cfg.minVRAM_MB,
                 cfg.expandStreamingArenaMB, cfg.adaptiveStreaming ? 1 : 0, cfg.forceBorderlessWindowed ? 1 : 0);

        if (cfg.recorderEnabled) {
            StartRecorder();
            ExitWatch::Install();
        }
        if (cfg.crashLogger) {
            CrashHandlerOptions options;
            if (cfg.crashDumps) options.dumpFolder = Paths::DataFolder() + L"crashes\\";
            options.keepDumps = static_cast<size_t>(cfg.keepLogs);
            options.onCrash = &Recorder::OnCrash;
            options.onDumpWritten = &Recorder::OnDumpWritten;
            InstallCrashHandler(options);
        }

        if (ModernUnlock::IsExecutableDecrypted()) {
            ApplyAllPatches();
        } else {
            LOG_INFO("GTAIV.exe encrypted pages (0x00401000..0x00501000) not yet unpacked; installing CRT startup bootstrap hooks.");
            g_origGetStartupInfoW = reinterpret_cast<GetStartupInfoWFn>(
                ModernUnlock::HookIAT("kernel32.dll", "GetStartupInfoW", reinterpret_cast<void*>(&BootstrapGetStartupInfoW)));
            g_origGetStartupInfoA = reinterpret_cast<GetStartupInfoAFn>(
                ModernUnlock::HookIAT("kernel32.dll", "GetStartupInfoA", reinterpret_cast<void*>(&BootstrapGetStartupInfoA)));
            g_origGetCommandLineA = reinterpret_cast<GetCommandLineAFn>(
                ModernUnlock::HookIAT("kernel32.dll", "GetCommandLineA", reinterpret_cast<void*>(&BootstrapGetCommandLineA)));

            if (!g_origGetStartupInfoW && !g_origGetStartupInfoA && !g_origGetCommandLineA) {
                LOG_ERROR("Failed to install any CRT startup bootstrap IAT hooks (GetStartupInfoW/GetStartupInfoA/GetCommandLineA); deferred patching will not run.");
            } else {
                LOG_DEBUG("Bootstrap IAT hooks: GetStartupInfoW=%p GetStartupInfoA=%p GetCommandLineA=%p",
                          reinterpret_cast<void*>(g_origGetStartupInfoW),
                          reinterpret_cast<void*>(g_origGetStartupInfoA),
                          reinterpret_cast<void*>(g_origGetCommandLineA));
            }
        }
    });
}

} // namespace

// Standard Ultimate ASI Loader entry point (invoked outside DllMain loader lock)
extern "C" __declspec(dllexport) void InitializeASI() {
    BootstrapMod();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (lpReserved == nullptr) {
            ModernUnlock::Service::Stop();
            ModernUnlock::FrameLoop::Remove();
            ModernUnlock::AdaptiveStreaming::Remove();
            if (g_patchesApplied.load(std::memory_order_acquire)) {
                ModernUnlock::RemoveAllPatches();
            } else {
                RestoreBootstrapHooks();
            }
            ModernUnlock::RemoveCrashHandler();
            ModernUnlock::ExitWatch::Remove();
            ModernUnlock::Overlay::Reset();
            ModernUnlock::Recorder::Stop();
            ModernUnlock::Logger::Shutdown(false);
        } else {
            // The process is ending and all other threads are gone.
            ModernUnlock::Recorder::MarkExit(ModernUnlock::Flight::ExitKind::Clean, 0);
            ModernUnlock::Logger::Shutdown(true);
        }
    }
    return TRUE;
}
