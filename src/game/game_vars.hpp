#pragma once

#include <windows.h>
#include <d3d9.h>
#include <atomic>
#include <cstdint>

namespace ModernUnlock {

// Resolved GTA IV: The Complete Edition (Steam 1.2.0.32 / 1.2.0.43 / 1.2.0.59) globals & routines.
struct GameVars {
    // Rendering / Window
    IDirect3DDevice9** pD3DDevice = nullptr;
    int32_t* pActiveRefreshRate = nullptr;
    bool* pWindowed = nullptr;
    std::atomic<HWND> gameHwnd{ nullptr };

    // Timing
    float* pTimeStep = nullptr;        // seconds; the reciprocal is stored right behind it
    float* pCamTimeStep = nullptr;     // the cameras' own step
    uint32_t* pTimeInMs = nullptr;
    uint32_t* pFrameCount = nullptr;

    // UI / Loading / Cutscene State
    bool* pMenuActive = nullptr;
    uint8_t* pLoadscreenShown = nullptr;
    uint32_t* pCutsceneState = nullptr;

    // rage::scrThread::sm_Threads: pointer to the thread pointers, then their number (uint16)
    uint32_t* pScriptThreads = nullptr;

    // Physics
    int32_t* pNumTimeSlices = nullptr;
    int32_t* pProcessControlList = nullptr;
    void(__stdcall* fnScanForBuildings)() = nullptr;
    void(__cdecl* fnUpdateRequestList)() = nullptr;
    void(__cdecl* fnResetNumPoolGameCollisions)() = nullptr;
    void(__cdecl* fnPreSimUpdate)(float timeStep, int slice) = nullptr;
    void(__cdecl* fnSimUpdate)(float timeStep) = nullptr;
    void(__stdcall* fnIterateOverManifolds)() = nullptr;
    void(__cdecl* fnPostSimUpdate)(int slice, float timeStep) = nullptr;

    // Runtime state updated by hooks
    std::atomic<bool> loadingRenderActive{ false };

    IDirect3DDevice9* GetD3DDevice() const {
        return pD3DDevice ? *pD3DDevice : nullptr;
    }

    bool IsMenuActive() const {
        return pMenuActive && *pMenuActive;
    }

    bool IsLoadingScreenActive() const {
        return (pLoadscreenShown && *pLoadscreenShown != 0) || loadingRenderActive.load(std::memory_order_relaxed);
    }

    bool IsCutsceneRunning() const {
        // CCutsceneManager::ms_State is non-zero while a cutscene is loading/playing/ending
        return pCutsceneState && *pCutsceneState != 0;
    }

    bool ResolveAll();
};

GameVars& GetGameVars();

} // namespace ModernUnlock
