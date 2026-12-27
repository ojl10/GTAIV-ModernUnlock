#include "core/config.hpp"
#include "core/crash_handler.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"
#include "patches/patches.hpp"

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

std::wstring GetModuleBasePathNoExt(HMODULE mod) {
    std::wstring buf(512, L'\0');
    DWORD len = 0;
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1 && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            break;
        }
        if (buf.size() >= 32768) {
            break;
        }
        buf.resize(buf.size() * 2);
    }
    buf.resize(len);

    const size_t slash = buf.find_last_of(L"\\/");
    const size_t dot = buf.find_last_of(L'.');
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        buf.resize(dot);
    }
    return buf;
}

// On Steam Complete Edition (1.2.0.59), .text 0x00401000..0x00501000 is encrypted on disk
// by Rockstar's .rkstr stub and decrypted in memory before CRT startup enters WinMain.
// Checking for known signatures inside that range ensures we never scan encrypted pages.
bool IsExecutableDecrypted() {
    return ModernUnlock::Pattern::Find("8B 0D ? ? ? ? 83 EC ? 33 C0") != 0 ||
           ModernUnlock::Pattern::Find("F3 0F 10 44 24 ? F3 0F 59 05 ? ? ? ? EB ? E8") != 0;
}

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
        ModernUnlock::GetGameVars().ResolveAll();
        ModernUnlock::InstallBootDiagnosticsAndFixes();
        ModernUnlock::InstallVramAndMemoryPatches();
        ModernUnlock::InstallFramerateUnlockPatches();

        g_patchesApplied.store(true, std::memory_order_release);
        LOG_INFO("GTAIV.ModernUnlock initialization complete.");
    });
}

void WINAPI BootstrapGetStartupInfoW(LPSTARTUPINFOW lpStartupInfo) {
    if (!g_patchesApplied.load(std::memory_order_acquire) && IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetStartupInfoW; running deferred initialization.");
        ApplyAllPatches();
    }
    if (g_origGetStartupInfoW) {
        g_origGetStartupInfoW(lpStartupInfo);
    }
}

void WINAPI BootstrapGetStartupInfoA(LPSTARTUPINFOA lpStartupInfo) {
    if (!g_patchesApplied.load(std::memory_order_acquire) && IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetStartupInfoA; running deferred initialization.");
        ApplyAllPatches();
    }
    if (g_origGetStartupInfoA) {
        g_origGetStartupInfoA(lpStartupInfo);
    }
}

LPSTR WINAPI BootstrapGetCommandLineA() {
    if (!g_patchesApplied.load(std::memory_order_acquire) && IsExecutableDecrypted()) {
        LOG_INFO("DRM unpack detected at GetCommandLineA; running deferred initialization.");
        ApplyAllPatches();
    }
    return g_origGetCommandLineA ? g_origGetCommandLineA() : nullptr;
}

void BootstrapMod() {
    std::call_once(g_bootOnce, []() {
        const std::wstring basePath = GetModuleBasePathNoExt(g_selfModule);
        const std::wstring iniPath = basePath + L".ini";
        const std::wstring logPath = basePath + L".log";

        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ModernUnlock::Logger::Init(logPath, cfg.verbose);
        LOG_INFO("GTAIV.ModernUnlock v0.1.0 loaded.");
        for (const auto& warning : cfg.warnings) {
            LOG_WARN("Config: %s", warning.c_str());
        }
        LOG_INFO("Config: TargetFPS=%d | CutsceneFPS=%d | MinigameFPS=%d | QTECapFPS=%d (VK=0x%X)",
                 cfg.targetFPS, cfg.cutsceneFPSLimit, cfg.minigameFPSLimit, cfg.qteCapFPS, cfg.qteCapHotkey);
        LOG_INFO("Config: FixModernVRAM=%d (Override=%u MB, Min=%u MB) | StreamingArena=%u MB | Borderless=%d",
                 cfg.fixModernVRAM ? 1 : 0, cfg.overrideVRAM_MB, cfg.minVRAM_MB,
                 cfg.expandStreamingArenaMB, cfg.forceBorderlessWindowed ? 1 : 0);

        if (cfg.crashLogger) {
            ModernUnlock::InstallCrashHandler();
        }

        if (IsExecutableDecrypted()) {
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
            if (g_patchesApplied.load(std::memory_order_acquire)) {
                ModernUnlock::RemoveAllPatches();
            } else {
                RestoreBootstrapHooks();
            }
            ModernUnlock::RemoveCrashHandler();
            ModernUnlock::Logger::Shutdown(false);
        } else {
            ModernUnlock::Logger::Shutdown(true);
        }
    }
    return TRUE;
}
