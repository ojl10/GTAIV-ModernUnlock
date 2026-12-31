#include "game/game_vars.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"

#include <type_traits>

// The code patterns that find these engine variables and functions come from FusionFix's comvars.ixx
// (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock {

namespace {
GameVars g_vars;
}

GameVars& GetGameVars() {
    return g_vars;
}

bool GameVars::ResolveAll() {
    LOG_INFO("Scanning GTAIV.exe for Complete Edition engine globals...");
    int resolved = 0;
    int wanted = 0;

    auto resolvePtr = [&](const char* name, const char* pat, intptr_t dispOffset, auto*& outPtr) {
        ++wanted;
        size_t hitCount = 0;
        uintptr_t addr = Pattern::FindUnique(pat, 0, &hitCount);
        if (addr) {
            outPtr = Pattern::ReadValue<std::remove_reference_t<decltype(outPtr)>>(addr + dispOffset);
            LOG_DEBUG("  [OK] %-32s -> 0x%08X (from 0x%08X)",
                      name, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(outPtr)), static_cast<uint32_t>(addr));
            ++resolved;
        } else if (hitCount > 1) {
            LOG_WARN("  [AMBIGUOUS] %-25s (%zu hits; skipping for safety)", name, hitCount);
        } else {
            LOG_WARN("  [MISS] %-30s (pattern not found)", name);
        }
    };

    auto resolveCall = [&](const char* name, const char* pat, intptr_t callOffset, auto*& outFn) {
        ++wanted;
        size_t hitCount = 0;
        uintptr_t addr = Pattern::FindUnique(pat, 0, &hitCount);
        if (addr) {
            uintptr_t dst = Pattern::ResolveRel32(addr + callOffset, 1);
            outFn = reinterpret_cast<std::remove_reference_t<decltype(outFn)>>(dst);
            LOG_DEBUG("  [OK] %-32s -> 0x%08X", name, static_cast<uint32_t>(dst));
            ++resolved;
        } else if (hitCount > 1) {
            LOG_WARN("  [AMBIGUOUS] %-25s (%zu hits; skipping for safety)", name, hitCount);
        } else {
            LOG_WARN("  [MISS] %-30s (pattern not found)", name);
        }
    };

    // Core rendering & window pointers (1.2.0.32 / 1.2.0.43 / 1.2.0.59)
    resolvePtr("grcDevice::ms_pD3DDevice",
               "83 3D ? ? ? ? ? 74 17 8B 4D 14", 2, pD3DDevice);
    resolvePtr("grcWindow::ms_nActiveRefreshrate",
               "C7 05 ? ? ? ? ? ? ? ? A1 ? ? ? ? 85 C0 74 ? 80 38 ? 74 ? 6A ? 6A ? 50 E8 ? ? ? ? 83 C4 ? A3",
               2, pActiveRefreshRate);
    resolvePtr("grcWindow::ms_bWindowed",
               "80 3D ? ? ? ? ? 74 0E 68 ? ? ? ? 53", 2, pWindowed);

    // Timing pointers
    resolvePtr("CTimer::fTimeStep",
               "F3 0F 10 05 ? ? ? ? F3 0F 59 05 ? ? ? ? 8B 43 20 53", 4, pTimeStep);
    resolvePtr("CTimer::fCamTimeStep",
               "F3 0F 11 0D ? ? ? ? 74 ? 80 3D", 4, pCamTimeStep);
    resolvePtr("CTimer::m_snTimeInMilliseconds",
               "A1 ? ? ? ? A3 ? ? ? ? EB 3A", 1, pTimeInMs);
    resolvePtr("CTimer::m_frameCount",
               "FF 05 ? ? ? ? F3 0F 2C C0 F3 0F 10 05", 2, pFrameCount);

    // UI / Loading / Cutscene pointers
    resolvePtr("CMenuManager::m_MenuActive",
               "80 3D ? ? ? ? ? 74 4B E8 ? ? ? ? 84 C0", 2, pMenuActive);
    resolvePtr("CMenuManager::bLoadscreenShown",
               "80 3D ? ? ? ? ? 53 56 8A FA", 2, pLoadscreenShown);
    resolvePtr("CCutsceneManager::ms_State",
               "83 3D ? ? ? ? ? 75 ? 83 F8 ? 75 ? F3 0F 10 05 ? ? ? ? EB", 2, pCutsceneState);

    // Script threads
    resolvePtr("rage::scrThread::sm_Threads",
               "8B 15 ? ? ? ? 5E 85 D2 74 ? 8B 03", 2, pScriptThreads);

    // Physics pointers & calls
    resolvePtr("CWorld::ms_listProcessControlPtrs",
               "8B 35 ? ? ? ? 85 F6 74 ? 8B 0E", 2, pProcessControlList);
    resolvePtr("CPhysics::ms_NumTimeSlices",
               "A1 ? ? ? ? F3 0F 10 0D ? ? ? ? 66 0F 6E C0 0F 5B C0", 1, pNumTimeSlices);
    resolveCall("CPhysics::ScanForBuildings",
                "E8 ? ? ? ? E8 ? ? ? ? 8B 35 ? ? ? ? 85 F6 74 ? 8B 0E", 0, fnScanForBuildings);
    resolveCall("CPhysics::UpdateRequestList",
                "E8 ? ? ? ? 8B 35 ? ? ? ? 85 F6 74 ? 8B 0E", 0, fnUpdateRequestList);
    resolveCall("CPhysics::ResetNumPoolGameCollisions",
                "E8 ? ? ? ? A1 ? ? ? ? F3 0F 10 0D ? ? ? ? 66 0F 6E C0 0F 5B C0", 0, fnResetNumPoolGameCollisions);
    resolveCall("CPhysics::PreSimUpdate",
                "E8 ? ? ? ? F3 0F 10 05 ? ? ? ? F3 0F 59 44 24 ? 83 C4 ? F3 0F 11 04 24 E8", 0, fnPreSimUpdate);
    resolveCall("CPhysics::SimUpdate",
                "E8 ? ? ? ? E8 ? ? ? ? F3 0F 10 05 ? ? ? ? F3 0F 59 44 24", 0, fnSimUpdate);
    resolveCall("CPhysics::IterateOverManifolds",
                "E8 ? ? ? ? F3 0F 10 05 ? ? ? ? F3 0F 59 44 24 ? F3 0F 11 04 24", 0, fnIterateOverManifolds);
    resolveCall("CPhysics::PostSimUpdate",
                "E8 ? ? ? ? F3 0F 10 4C 24 ? 46", 0, fnPostSimUpdate);

    LOG_INFO("Resolved %d/%d engine symbols.", resolved, wanted);
    return resolved > 0;
}

} // namespace ModernUnlock
