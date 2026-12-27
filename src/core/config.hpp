#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ModernUnlock {

struct ModConfig {
    // [Boot]
    bool checkDependencies = true;
    bool crashLogger = true;
    bool skipStartupSleep = true;
    bool forceBorderlessWindowed = true;
    bool disableMemRestrictions = true;

    // [VRAM]
    bool fixModernVRAM = true;
    uint32_t overrideVRAM_MB = 0;
    uint32_t minVRAM_MB = 2048;
    uint32_t expandStreamingArenaMB = 400;

    // [Framerate]
    bool unlockLoadingFPS = true;
    bool fixMillisecondClocks = true;
    bool fixHighFPSPhysics = true;
    bool fixAiAndTrafficHighFPS = true;
    bool fixCameraHighFPS = true;
    int32_t cameraAutoCenterDelayMs = 2500;
    int32_t targetFPS = 0;
    int32_t cutsceneFPSLimit = 60;
    int32_t minigameFPSLimit = 30;
    uint32_t qteCapHotkey = 0x79; // VK_F10
    int32_t qteCapFPS = 30;

    // [Logging]
    bool verbose = true;

    // Non-fatal INI parsing/clamping warnings populated during Config::Load
    std::vector<std::string> warnings;
};

class Config {
public:
    static void Load(const std::wstring& iniPath);
    static const ModConfig& Get();
    static void WriteDefaultIfMissing(const std::wstring& iniPath);

private:
    static ModConfig s_config;
};

} // namespace ModernUnlock
