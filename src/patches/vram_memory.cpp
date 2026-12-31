#include "patches/patches.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"

#include <windows.h>
#include <d3d9.h>
#include <dxgi.h>
#include <dxgi1_4.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

// The code patterns and the approach of these patches come from FusionFix's memory.ixx
// (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock {

namespace {

InlineHook g_getAvailVramHook;
std::atomic<bool> g_loggedVramOnce{ false };

std::mutex g_vramCacheMutex;
bool g_cachedValid = false;
IDirect3DDevice9* g_cachedDevice = nullptr;
UINT g_cachedOrdinal = 0;
uint32_t g_cachedVramBytes = 0;

uintptr_t g_memRestrictPatchAddr = 0;
uint8_t g_memRestrictOrigBytes[7]{};

uintptr_t g_arenaPatchAddr = 0;
uint8_t g_arenaOrigBytes[4]{};

constexpr uint64_t kMaxSafeVramBytes = 4095ULL * 1024ULL * 1024ULL; // 0xFFF00000 (safe <4 GiB 32-bit cap)

bool IsSoftwareAdapter(const DXGI_ADAPTER_DESC1& desc1) {
    return (desc1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
           (desc1.VendorId == 0x1414 && desc1.DeviceId == 0x008C);
}

uint64_t QueryAdapterVramBytes(IDXGIAdapter1* adapter1, const DXGI_ADAPTER_DESC1& desc1) {
    static constexpr GUID kIID_IDXGIAdapter3 = {
        0x645967a4, 0x1392, 0x4310, { 0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd }
    };

    uint64_t best = static_cast<uint64_t>(desc1.DedicatedVideoMemory);
    IDXGIAdapter3* adapter3 = nullptr;
    if (SUCCEEDED(adapter1->QueryInterface(kIID_IDXGIAdapter3, reinterpret_cast<void**>(&adapter3))) && adapter3) {
        DXGI_QUERY_VIDEO_MEMORY_INFO localInfo{};
        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &localInfo))) {
            best = std::max<uint64_t>(best, localInfo.Budget);
        }
        adapter3->Release();
    }
    return best;
}

uint64_t QueryDxgiVramBytes(const D3DADAPTER_IDENTIFIER9* d3dId) {
    HMODULE hDxgi = LoadLibraryW(L"dxgi.dll");
    if (!hDxgi) {
        return 0;
    }

    static constexpr GUID kIID_IDXGIFactory = {
        0x7b7166ec, 0x21c7, 0x44ae, { 0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69 }
    };
    static constexpr GUID kIID_IDXGIFactory1 = {
        0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 }
    };
    static constexpr GUID kIID_IDXGIFactory6 = {
        0xc1b6694f, 0xff09, 0x44a9, { 0xb0, 0x3c, 0x77, 0x90, 0x0a, 0x0a, 0x1d, 0x17 }
    };
    static constexpr GUID kIID_IDXGIAdapter1 = {
        0x29038f61, 0x3839, 0x4626, { 0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05 }
    };

    using CreateDXGIFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory1 = reinterpret_cast<CreateDXGIFactoryFn>(
        reinterpret_cast<void*>(GetProcAddress(hDxgi, "CreateDXGIFactory1")));
    auto createFactory = reinterpret_cast<CreateDXGIFactoryFn>(
        reinterpret_cast<void*>(GetProcAddress(hDxgi, "CreateDXGIFactory")));

    uint64_t detectedBytes = 0;

    IDXGIFactory1* factory1 = nullptr;
    if (createFactory1 && SUCCEEDED(createFactory1(kIID_IDXGIFactory1, reinterpret_cast<void**>(&factory1))) && factory1) {
        bool foundTier1 = false;
        bool foundTier2 = false;
        uint64_t tier1Bytes = 0;
        uint64_t tier2Bytes = 0;
        uint64_t maxHwBytes = 0;

        UINT idx = 0;
        IDXGIAdapter1* adapter1 = nullptr;
        while (SUCCEEDED(factory1->EnumAdapters1(idx, &adapter1)) && adapter1) {
            DXGI_ADAPTER_DESC1 desc1{};
            if (SUCCEEDED(adapter1->GetDesc1(&desc1)) && !IsSoftwareAdapter(desc1)) {
                const uint64_t vram = QueryAdapterVramBytes(adapter1, desc1);
                maxHwBytes = std::max(maxHwBytes, vram);

                if (d3dId) {
                    if (!foundTier1 &&
                        desc1.VendorId == d3dId->VendorId &&
                        desc1.DeviceId == d3dId->DeviceId &&
                        desc1.SubSysId == d3dId->SubSysId &&
                        desc1.Revision == d3dId->Revision) {
                        tier1Bytes = vram;
                        foundTier1 = true;
                    }
                    if (!foundTier2 &&
                        desc1.VendorId == d3dId->VendorId &&
                        desc1.DeviceId == d3dId->DeviceId) {
                        tier2Bytes = vram;
                        foundTier2 = true;
                    }
                }
            }
            adapter1->Release();
            ++idx;
        }

        if (foundTier1) {
            detectedBytes = tier1Bytes;
        } else if (foundTier2) {
            detectedBytes = tier2Bytes;
        } else {
            // Tier 3: High-performance GPU preference (Win10 1803+; handles DXVK hideNvidiaGpu spoofing & hybrid GPUs)
            IDXGIFactory6* factory6 = nullptr;
            if (SUCCEEDED(factory1->QueryInterface(kIID_IDXGIFactory6, reinterpret_cast<void**>(&factory6))) && factory6) {
                UINT prefIdx = 0;
                IDXGIAdapter1* prefAdapter = nullptr;
                while (SUCCEEDED(factory6->EnumAdapterByGpuPreference(
                           prefIdx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                           kIID_IDXGIAdapter1, reinterpret_cast<void**>(&prefAdapter))) && prefAdapter) {
                    DXGI_ADAPTER_DESC1 desc1{};
                    if (SUCCEEDED(prefAdapter->GetDesc1(&desc1)) && !IsSoftwareAdapter(desc1)) {
                        detectedBytes = QueryAdapterVramBytes(prefAdapter, desc1);
                        prefAdapter->Release();
                        break;
                    }
                    prefAdapter->Release();
                    ++prefIdx;
                }
                factory6->Release();
            }

            // Tier 4: Highest-VRAM hardware adapter
            if (detectedBytes == 0) {
                detectedBytes = maxHwBytes;
            }
        }

        factory1->Release();
    } else if (createFactory) {
        IDXGIFactory* factory = nullptr;
        if (SUCCEEDED(createFactory(kIID_IDXGIFactory, reinterpret_cast<void**>(&factory))) && factory) {
            bool foundTier1 = false;
            bool foundTier2 = false;
            uint64_t tier1Bytes = 0;
            uint64_t tier2Bytes = 0;
            uint64_t maxHwBytes = 0;

            UINT idx = 0;
            IDXGIAdapter* adapter = nullptr;
            while (SUCCEEDED(factory->EnumAdapters(idx, &adapter)) && adapter) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc)) &&
                    !(desc.VendorId == 0x1414 && desc.DeviceId == 0x008C)) {
                    const uint64_t vram = static_cast<uint64_t>(desc.DedicatedVideoMemory);
                    maxHwBytes = std::max(maxHwBytes, vram);

                    if (d3dId) {
                        if (!foundTier1 &&
                            desc.VendorId == d3dId->VendorId &&
                            desc.DeviceId == d3dId->DeviceId &&
                            desc.SubSysId == d3dId->SubSysId &&
                            desc.Revision == d3dId->Revision) {
                            tier1Bytes = vram;
                            foundTier1 = true;
                        }
                        if (!foundTier2 &&
                            desc.VendorId == d3dId->VendorId &&
                            desc.DeviceId == d3dId->DeviceId) {
                            tier2Bytes = vram;
                            foundTier2 = true;
                        }
                    }
                }
                adapter->Release();
                ++idx;
            }

            if (foundTier1) {
                detectedBytes = tier1Bytes;
            } else if (foundTier2) {
                detectedBytes = tier2Bytes;
            } else {
                detectedBytes = maxHwBytes;
            }
            factory->Release();
        }
    }

    FreeLibrary(hDxgi);
    return detectedBytes;
}

// Queries DXGI for the dedicated/budget video memory of the active GPU.
// Supports NVIDIA, AMD, Intel, hybrid/multi-GPU, DXVK (including hideNvidiaGpu spoofing),
// early calls before D3D9 device creation, and caps at 4095 MB because parts of the game keep only the low 32 bits.
uint32_t DetectActiveGpuVramBytes() {
    const auto& cfg = Config::Get();
    const uint64_t minBytes = static_cast<uint64_t>(cfg.minVRAM_MB) * 1024ULL * 1024ULL;

    if (cfg.overrideVRAM_MB > 0) {
        const uint64_t ovr = static_cast<uint64_t>(cfg.overrideVRAM_MB) * 1024ULL * 1024ULL;
        return static_cast<uint32_t>(std::min(ovr, kMaxSafeVramBytes));
    }

    IDirect3DDevice9* device = GetGameVars().GetD3DDevice();
    D3DDEVICE_CREATION_PARAMETERS params{};
    bool haveParams = false;

    if (device && SUCCEEDED(device->GetCreationParameters(&params))) {
        haveParams = true;
        std::lock_guard<std::mutex> lock(g_vramCacheMutex);
        if (g_cachedValid && g_cachedDevice == device && g_cachedOrdinal == params.AdapterOrdinal) {
            return g_cachedVramBytes;
        }
    }

    D3DADAPTER_IDENTIFIER9 d3dId{};
    bool haveD3dId = false;
    if (device && haveParams) {
        IDirect3D9* d3d9 = nullptr;
        if (SUCCEEDED(device->GetDirect3D(&d3d9)) && d3d9) {
            haveD3dId = SUCCEEDED(d3d9->GetAdapterIdentifier(params.AdapterOrdinal, 0, &d3dId));
            d3d9->Release();
        }
    }

    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(memStatus);
    GlobalMemoryStatusEx(&memStatus);
    const uint64_t halfSystemRam = memStatus.ullTotalPhys / 2;

    const uint64_t detectedBytes = QueryDxgiVramBytes(haveD3dId ? &d3dId : nullptr);
    const uint64_t d3d9TexMem = device ? static_cast<uint64_t>(device->GetAvailableTextureMem()) : 0ULL;

    uint64_t result = std::max({ detectedBytes, d3d9TexMem, minBytes });
    if (halfSystemRam > minBytes) {
        result = std::min(result, halfSystemRam);
    }
    result = std::min(result, kMaxSafeVramBytes);

    const uint32_t finalBytes = static_cast<uint32_t>(result);

    if (device && haveParams) {
        {
            std::lock_guard<std::mutex> lock(g_vramCacheMutex);
            g_cachedDevice = device;
            g_cachedOrdinal = params.AdapterOrdinal;
            g_cachedVramBytes = finalBytes;
            g_cachedValid = true;
        }

        if (!g_loggedVramOnce.exchange(true)) {
            LOG_INFO("VRAM Detection     : DXGI=%llu MB | D3D9=%llu MB | Reported=%u MB",
                     static_cast<unsigned long long>(detectedBytes / (1024ULL * 1024ULL)),
                     static_cast<unsigned long long>(d3d9TexMem / (1024ULL * 1024ULL)),
                     static_cast<unsigned>(finalBytes / (1024U * 1024U)));
        }
    }

    return finalBytes;
}

// The game's function returns 64 bits (EDX:EAX) and callers do 64-bit maths with it, so EDX must be right too.
uint64_t __cdecl HookedGetAvailableVideoMemory() {
    return DetectActiveGpuVramBytes();
}

} // namespace

void InstallVramAndMemoryPatches() {
    const auto& cfg = Config::Get();

    if (cfg.fixModernVRAM) {
        // grcDevice::GetAvailableVideoMemory (1.2.0.32 / 1.2.0.43 / 1.2.0.59)
        // Prologue: 8B 0D xx xx xx xx  (mov ecx, [imm32] -> 6 bytes, exact instruction boundary)
        size_t hitCount = 0;
        uintptr_t vramFn = Pattern::FindUnique("8B 0D ? ? ? ? 83 EC ? 33 C0", 0, &hitCount);
        if (vramFn) {
            if (g_getAvailVramHook.Install(vramFn, reinterpret_cast<void*>(&HookedGetAvailableVideoMemory), 6)) {
                LOG_INFO("Hooked grcDevice::GetAvailableVideoMemory at 0x%08X (DXGI modern VRAM fix).",
                         static_cast<uint32_t>(vramFn));
            } else {
                LOG_ERROR("Failed to install InlineHook on grcDevice::GetAvailableVideoMemory!");
            }
        } else if (hitCount > 1) {
            LOG_WARN("grcDevice::GetAvailableVideoMemory matched %zu locations; skipping hook.", hitCount);
        } else {
            LOG_WARN("grcDevice::GetAvailableVideoMemory pattern not found.");
        }
    }

    if (cfg.disableMemRestrictions) {
        // Force -nomemrestrict branch so high graphics settings are unlocked without commandline.txt
        // Pattern: 83 3D xx xx xx xx xx (7 bytes) | 0F 85 rel32 (6 bytes) | A1 ...
        size_t hitCount = 0;
        uintptr_t memRestrict = Pattern::FindUnique("83 3D ? ? ? ? ? 0F 85 ? ? ? ? A1 ? ? ? ? 85 C0 74", 0, &hitCount);
        if (memRestrict) {
            std::memcpy(g_memRestrictOrigBytes, reinterpret_cast<const void*>(memRestrict), sizeof(g_memRestrictOrigBytes));
            uintptr_t skipTarget = Pattern::ResolveJccRel32(memRestrict + 7);
            if (Pattern::WriteJmp(memRestrict, skipTarget, 7)) {
                g_memRestrictPatchAddr = memRestrict;
                LOG_INFO("Forced -nomemrestrict bypass at 0x%08X -> 0x%08X.",
                         static_cast<uint32_t>(memRestrict), static_cast<uint32_t>(skipTarget));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Memory restriction check pattern matched %zu locations; skipping patch.", hitCount);
        } else {
            LOG_WARN("Memory restriction check pattern not found.");
        }
    }

    if (cfg.expandStreamingArenaMB > 0) {
        // Expand streaming allocator arena from vanilla 160 MB (0x28000 KB -> `BF 00 80 02 00` = mov edi, 163840)
        // Helps prevent disappearing buildings/roads & pop-in on modern systems while keeping 32-bit VAS safe.
        size_t hitCount = 0;
        uintptr_t arenaMov = Pattern::FindUnique("BF 00 80 02 00", 0, &hitCount);
        if (arenaMov) {
            std::memcpy(g_arenaOrigBytes, reinterpret_cast<const void*>(arenaMov + 1), sizeof(g_arenaOrigBytes));
            uint32_t newArenaKB = cfg.expandStreamingArenaMB * 1024u;
            if (Pattern::WriteValue<uint32_t>(arenaMov + 1, newArenaKB)) {
                g_arenaPatchAddr = arenaMov + 1;
                LOG_INFO("Expanded streaming memory arena from 160 MB to %u MB at 0x%08X.",
                         cfg.expandStreamingArenaMB, static_cast<uint32_t>(arenaMov));
            }
        } else if (hitCount > 1) {
            LOG_WARN("Streaming memory arena constant matched %zu locations; skipping patch.", hitCount);
        } else {
            LOG_WARN("Streaming memory arena constant pattern not found.");
        }
    }
}

void RemoveVramAndMemoryPatches() {
    g_getAvailVramHook.Remove();

    if (g_arenaPatchAddr) {
        Pattern::WriteBytes(g_arenaPatchAddr, g_arenaOrigBytes, sizeof(g_arenaOrigBytes));
        g_arenaPatchAddr = 0;
    }
    if (g_memRestrictPatchAddr) {
        Pattern::WriteBytes(g_memRestrictPatchAddr, g_memRestrictOrigBytes, sizeof(g_memRestrictOrigBytes));
        g_memRestrictPatchAddr = 0;
    }

    {
        std::lock_guard<std::mutex> lock(g_vramCacheMutex);
        g_cachedValid = false;
        g_cachedDevice = nullptr;
        g_cachedOrdinal = 0;
        g_cachedVramBytes = 0;
    }
    g_loggedVramOnce.store(false, std::memory_order_relaxed);
}

} // namespace ModernUnlock
