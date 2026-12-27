#include "patches/patches.hpp"
#include "core/config.hpp"
#include "core/crash_handler.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"

#include <windows.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace ModernUnlock {

namespace {

using SleepFn = void(WINAPI*)(DWORD);
using CreateWindowExAFn = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using AdjustWindowRectFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL);
using SetWindowLongAFn = LONG(WINAPI*)(HWND, int, LONG);

SleepFn g_origSleep = nullptr;
CreateWindowExAFn g_origCreateWindowExA = nullptr;
AdjustWindowRectFn g_origAdjustWindowRect = nullptr;
SetWindowLongAFn g_origSetWindowLongA = nullptr;

uintptr_t g_sleepPushPatchAddr = 0;
uint8_t g_sleepPushOrigBytes[4]{};

uintptr_t g_cmdWinPatchAddr = 0;
uint8_t g_cmdWinOrigBytes[7]{};

constexpr DWORD kWindowBorderMask =
    WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;

std::wstring GetModulePathWide(HMODULE mod) {
    std::wstring buf(1024, L'\0');
    while (true) {
        DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        if (buf.size() >= 32768) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

void WINAPI HookedSleep(DWORD dwMilliseconds) {
    auto& gv = GetGameVars();
    if (!gv.IsMenuActive() && gv.IsLoadingScreenActive()) {
        g_origSleep(0);
        return;
    }
    g_origSleep(dwMilliseconds);
}

BOOL WINAPI HookedAdjustWindowRect(LPRECT lpRect, DWORD dwStyle, BOOL bMenu) {
    if (Config::Get().forceBorderlessWindowed) {
        dwStyle &= ~kWindowBorderMask;
    }
    return g_origAdjustWindowRect(lpRect, dwStyle, bMenu);
}

LONG WINAPI HookedSetWindowLongA(HWND hWnd, int nIndex, LONG dwNewLong) {
    if (Config::Get().forceBorderlessWindowed &&
        hWnd != nullptr &&
        hWnd == GetGameVars().gameHwnd.load(std::memory_order_acquire) &&
        nIndex == GWL_STYLE) {
        dwNewLong &= ~static_cast<LONG>(kWindowBorderMask);
        dwNewLong |= static_cast<LONG>(WS_POPUP);
    }
    return g_origSetWindowLongA(hWnd, nIndex, dwNewLong);
}

HWND WINAPI HookedCreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName,
                                  DWORD dwStyle, int x, int y, int width, int height,
                                  HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam) {
    const bool isGameWindow = lpWindowName && (std::strstr(lpWindowName, "GTAIV") != nullptr ||
                                               std::strstr(lpWindowName, "Grand Theft Auto") != nullptr);
    if (Config::Get().forceBorderlessWindowed && isGameWindow) {
        dwStyle &= ~kWindowBorderMask;
        dwStyle |= WS_POPUP;

        // Place cleanly on the target monitor to avoid titlebar offset & D3D9 Alt-Tab device loss
        HMONITOR mon = nullptr;
        if (x == CW_USEDEFAULT || y == CW_USEDEFAULT) {
            mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        } else {
            mon = MonitorFromPoint(POINT{ x, y }, MONITOR_DEFAULTTONEAREST);
        }

        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoA(mon, &mi)) {
            int monW = mi.rcMonitor.right - mi.rcMonitor.left;
            int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
            if (width >= monW - 32 && height >= monH - 64) {
                x = mi.rcMonitor.left;
                y = mi.rcMonitor.top;
                width = monW;
                height = monH;
            }
        }
        LOG_INFO("Borderless window applied for '%s' (%dx%d at %d,%d)", lpWindowName, width, height, x, y);
    }

    HWND created = g_origCreateWindowExA(dwExStyle, lpClassName, lpWindowName, dwStyle,
                                         x, y, width, height, hWndParent, hMenu, hInstance, lpParam);
    if (isGameWindow && created != nullptr) {
        GetGameVars().gameHwnd.store(created, std::memory_order_release);
    }
    return created;
}

void LogExecutableInfo() {
    const std::wstring exePath = GetModulePathWide(nullptr);
    const std::string exePathUtf8 = WideToUtf8(exePath);

    DWORD dummy = 0;
    DWORD infoSize = exePath.empty() ? 0 : GetFileVersionInfoSizeW(exePath.c_str(), &dummy);
    if (infoSize > 0) {
        std::vector<uint8_t> buf(infoSize);
        if (GetFileVersionInfoW(exePath.c_str(), 0, infoSize, buf.data())) {
            VS_FIXEDFILEINFO* ffi = nullptr;
            UINT len = 0;
            if (VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) && ffi) {
                LOG_INFO("Host Executable : GTAIV.exe v%u.%u.%u.%u (base 0x%08X)",
                         HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS),
                         HIWORD(ffi->dwFileVersionLS), LOWORD(ffi->dwFileVersionLS),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))));
                if (!exePathUtf8.empty()) {
                    LOG_DEBUG("Host Path       : %s", exePathUtf8.c_str());
                }
                return;
            }
        }
    }
    LOG_INFO("Host Executable : GTAIV.exe (base 0x%08X, version info unavailable)",
             static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))));
    if (!exePathUtf8.empty()) {
        LOG_DEBUG("Host Path       : %s", exePathUtf8.c_str());
    }
}

void LogGpuAdapters() {
    HMODULE hDxgi = LoadLibraryW(L"dxgi.dll");
    if (!hDxgi) {
        LOG_WARN("dxgi.dll could not be loaded during boot diagnostics.");
        return;
    }

    using CreateDXGIFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory1 = reinterpret_cast<CreateDXGIFactoryFn>(
        reinterpret_cast<void*>(GetProcAddress(hDxgi, "CreateDXGIFactory1")));
    auto createFactory = reinterpret_cast<CreateDXGIFactoryFn>(
        reinterpret_cast<void*>(GetProcAddress(hDxgi, "CreateDXGIFactory")));

    // Explicit GUIDs (avoids __uuidof / dxguid.lib dependency on MinGW and MSVC)
    static constexpr GUID kIID_IDXGIFactory1 = {
        0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 }
    };
    static constexpr GUID kIID_IDXGIFactory = {
        0x7b7166ec, 0x21c7, 0x44ae, { 0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69 }
    };

    int gpuCount = 0;

    IDXGIFactory1* factory1 = nullptr;
    if (createFactory1 && SUCCEEDED(createFactory1(kIID_IDXGIFactory1, reinterpret_cast<void**>(&factory1))) && factory1) {
        UINT idx = 0;
        IDXGIAdapter1* adapter1 = nullptr;
        while (SUCCEEDED(factory1->EnumAdapters1(idx, &adapter1)) && adapter1) {
            DXGI_ADAPTER_DESC1 desc1{};
            if (SUCCEEDED(adapter1->GetDesc1(&desc1))) {
                char name[128]{};
                WideCharToMultiByte(CP_UTF8, 0, desc1.Description, -1, name, sizeof(name), nullptr, nullptr);
                const bool isSoftware = (desc1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
                                        (desc1.VendorId == 0x1414 && desc1.DeviceId == 0x008C);
                if (isSoftware) {
                    LOG_DEBUG("DXGI Adapter [%u] (software, ignored) : %s | Vendor=0x%04X Device=0x%04X",
                              idx, name, desc1.VendorId, desc1.DeviceId);
                } else {
                    LOG_INFO("GPU Adapter [%d] : %s | Dedicated VRAM=%llu MB | Vendor=0x%04X Device=0x%04X",
                             gpuCount, name,
                             static_cast<unsigned long long>(desc1.DedicatedVideoMemory / (1024ull * 1024ull)),
                             desc1.VendorId, desc1.DeviceId);
                    ++gpuCount;
                }
            }
            adapter1->Release();
            ++idx;
        }
        factory1->Release();
    } else if (createFactory) {
        IDXGIFactory* factory = nullptr;
        if (SUCCEEDED(createFactory(kIID_IDXGIFactory, reinterpret_cast<void**>(&factory))) && factory) {
            UINT idx = 0;
            IDXGIAdapter* adapter = nullptr;
            while (SUCCEEDED(factory->EnumAdapters(idx, &adapter)) && adapter) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    char name[128]{};
                    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
                    const bool isSoftware = (desc.VendorId == 0x1414 && desc.DeviceId == 0x008C);
                    if (isSoftware) {
                        LOG_DEBUG("DXGI Adapter [%u] (software, ignored) : %s | Vendor=0x%04X Device=0x%04X",
                                  idx, name, desc.VendorId, desc.DeviceId);
                    } else {
                        LOG_INFO("GPU Adapter [%d] : %s | Dedicated VRAM=%llu MB | Vendor=0x%04X Device=0x%04X",
                                 gpuCount, name,
                                 static_cast<unsigned long long>(desc.DedicatedVideoMemory / (1024ull * 1024ull)),
                                 desc.VendorId, desc.DeviceId);
                        ++gpuCount;
                    }
                }
                adapter->Release();
                ++idx;
            }
            factory->Release();
        }
    }

    if (gpuCount > 1) {
        LOG_INFO("Multi-GPU system detected (%d hardware adapters). VRAM hook will match active D3D9 adapter via DXGI.", gpuCount);
    }
    FreeLibrary(hDxgi);
}

void RunDependencyChecks() {
    LogExecutableInfo();

    // Check 32-bit VAS headroom at startup
    VasSnapshot vas = QueryProcessVas();
    LOG_INFO("Initial 32-bit VAS : Free=%llu MB | LargestBlock=%llu MB",
             static_cast<unsigned long long>(vas.totalFreeMB),
             static_cast<unsigned long long>(vas.largestFreeBlockMB));

    // Check DirectX 9 runtime (common silent boot failure on clean Windows 10/11)
    HMODULE hD3dx = LoadLibraryW(L"d3dx9_43.dll");
    if (!hD3dx) {
        LOG_WARN("d3dx9_43.dll is MISSING! Install Microsoft DirectX End-User Runtimes (June 2010) if the game fails to boot.");
    } else {
        LOG_INFO("DirectX 9 Runtime  : d3dx9_43.dll present");
        FreeLibrary(hD3dx);
    }

    // Check for conflicting legacy ASI loaders / wrappers in game folder
    std::wstring exeDir = GetModulePathWide(nullptr);
    size_t slash = exeDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        exeDir.resize(slash + 1);
    } else {
        exeDir.clear();
    }

    auto localExists = [&](const wchar_t* name) {
        if (exeDir.empty()) return false;
        std::wstring full = exeDir + name;
        return GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES;
    };

    if (localExists(L"dsound.dll")) {
        LOG_WARN("Local dsound.dll found in GTAIV directory. Legacy dsound.dll ASI loaders often cause boot crashes on Complete Edition; prefer Ultimate ASI Loader as dinput8.dll.");
    }
    if (localExists(L"xlive.dll")) {
        LOG_WARN("Local xlive.dll found in GTAIV directory. Complete Edition removed GFWL; stale xlive.dll wrappers may break startup.");
    }
    if (localExists(L"d3d9.dll")) {
        LOG_INFO("Local d3d9.dll detected (likely DXVK Vulkan translation layer — recommended for modern GPUs!).");
    } else {
        LOG_INFO("No local d3d9.dll detected (running native D3D9). Pairing this mod with 32-bit DXVK is strongly recommended for draw-call stutter reduction.");
    }

    LogGpuAdapters();
}

} // namespace

void InstallBootDiagnosticsAndFixes() {
    const auto& cfg = Config::Get();

    if (cfg.checkDependencies) {
        RunDependencyChecks();
    }

    if (cfg.skipStartupSleep) {
        // Patch hardcoded loading-screen Sleep(ms) argument to 0
        size_t hitCount = 0;
        uintptr_t sleepPush = Pattern::FindUnique(
            "68 ? ? ? ? FF 15 ? ? ? ? 83 3D ? ? ? ? ? 75 ? E8 ? ? ? ? 8D 0C 24", 0, &hitCount);
        if (sleepPush) {
            std::memcpy(g_sleepPushOrigBytes, reinterpret_cast<const void*>(sleepPush + 1), sizeof(g_sleepPushOrigBytes));
            uint32_t zero = 0;
            if (Pattern::WriteValue<uint32_t>(sleepPush + 1, zero)) {
                g_sleepPushPatchAddr = sleepPush + 1;
                LOG_INFO("Patched startup/loading Sleep delay immediate to 0 at 0x%08X", static_cast<uint32_t>(sleepPush));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Startup Sleep delay pattern matched %zu locations; skipping immediate patch.", hitCount);
        } else {
            LOG_WARN("Startup Sleep delay pattern not found; skipping immediate patch.");
        }

        // Hook IAT kernel32!Sleep to turn loading-screen sleeps into Sleep(0)
        g_origSleep = reinterpret_cast<SleepFn>(HookIAT("kernel32.dll", "Sleep", reinterpret_cast<void*>(&HookedSleep)));
        if (g_origSleep) {
            LOG_INFO("Hooked IAT kernel32.dll!Sleep for faster loading transitions.");
        } else {
            LOG_WARN("Could not hook IAT kernel32.dll!Sleep.");
        }
    }

    // Always capture gameHwnd via CreateWindowExA so multi-monitor refresh queries also work when Borderless=0
    g_origCreateWindowExA = reinterpret_cast<CreateWindowExAFn>(
        HookIAT("user32.dll", "CreateWindowExA", reinterpret_cast<void*>(&HookedCreateWindowExA)));

    if (cfg.forceBorderlessWindowed) {
        g_origAdjustWindowRect = reinterpret_cast<AdjustWindowRectFn>(
            HookIAT("user32.dll", "AdjustWindowRect", reinterpret_cast<void*>(&HookedAdjustWindowRect)));
        g_origSetWindowLongA = reinterpret_cast<SetWindowLongAFn>(
            HookIAT("user32.dll", "SetWindowLongA", reinterpret_cast<void*>(&HookedSetWindowLongA)));

        if (g_origCreateWindowExA && g_origAdjustWindowRect && g_origSetWindowLongA) {
            LOG_INFO("Installed borderless windowed IAT hooks (CreateWindowExA, AdjustWindowRect & SetWindowLongA).");
        } else {
            LOG_WARN("Borderless windowed IAT hooks partially installed (CreateWindowExA=%p, AdjustWindowRect=%p, SetWindowLongA=%p).",
                     reinterpret_cast<void*>(g_origCreateWindowExA),
                     reinterpret_cast<void*>(g_origAdjustWindowRect),
                     reinterpret_cast<void*>(g_origSetWindowLongA));
        }

        // Force the internal windowed flag when borderless mode is requested
        size_t hitCount = 0;
        uintptr_t cmdWinPat = Pattern::FindUnique("33 FF 85 C0 0F 45 F8 A1 ? ? ? ? 89", 0, &hitCount);
        if (cmdWinPat) {
            std::memcpy(g_cmdWinOrigBytes, reinterpret_cast<const void*>(cmdWinPat), sizeof(g_cmdWinOrigBytes));
            // `xor edi, edi; test eax, eax; cmovnz edi, eax` -> `mov edi, 1; test eax, eax`
            // Forces edi = 1 while preserving EFLAGS from `test eax, eax` (exact 7-byte replacement).
            const uint8_t forceWin[] = { 0xBF, 0x01, 0x00, 0x00, 0x00, 0x85, 0xC0 };
            if (Pattern::WriteBytes(cmdWinPat, forceWin, sizeof(forceWin))) {
                g_cmdWinPatchAddr = cmdWinPat;
                LOG_INFO("Forced windowed presentation mode at 0x%08X for borderless stability.",
                         static_cast<uint32_t>(cmdWinPat));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Windowed presentation pattern matched %zu locations; skipping immediate patch.", hitCount);
        } else {
            LOG_WARN("Windowed presentation pattern not found; skipping immediate patch.");
        }
    }
}

void RemoveBootDiagnosticsAndFixes() {
    if (g_cmdWinPatchAddr) {
        Pattern::WriteBytes(g_cmdWinPatchAddr, g_cmdWinOrigBytes, sizeof(g_cmdWinOrigBytes));
        g_cmdWinPatchAddr = 0;
    }
    if (g_sleepPushPatchAddr) {
        Pattern::WriteBytes(g_sleepPushPatchAddr, g_sleepPushOrigBytes, sizeof(g_sleepPushOrigBytes));
        g_sleepPushPatchAddr = 0;
    }

    if (g_origSetWindowLongA) {
        HookIAT("user32.dll", "SetWindowLongA", reinterpret_cast<void*>(g_origSetWindowLongA));
        g_origSetWindowLongA = nullptr;
    }
    if (g_origAdjustWindowRect) {
        HookIAT("user32.dll", "AdjustWindowRect", reinterpret_cast<void*>(g_origAdjustWindowRect));
        g_origAdjustWindowRect = nullptr;
    }
    if (g_origCreateWindowExA) {
        HookIAT("user32.dll", "CreateWindowExA", reinterpret_cast<void*>(g_origCreateWindowExA));
        g_origCreateWindowExA = nullptr;
    }
    if (g_origSleep) {
        HookIAT("kernel32.dll", "Sleep", reinterpret_cast<void*>(g_origSleep));
        g_origSleep = nullptr;
    }

    GetGameVars().gameHwnd.store(nullptr, std::memory_order_release);
}

} // namespace ModernUnlock
