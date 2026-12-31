#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ModernUnlock {

// The engine never lets a frame count as less than 1/300 s, so above 300 FPS the whole game runs too fast.
inline constexpr int32_t kEngineMaxFps = 300;

struct MissionCap {
    std::string pattern; // script name, lower case; '*' and '?' are wildcards
    int32_t fps = 30;

    bool operator==(const MissionCap&) const = default;
};

struct ModConfig {
    // [Boot]
    bool checkDependencies = true;
    bool crashLogger = true;
    bool crashDumps = true;
    bool skipStartupSleep = true;
    bool forceBorderlessWindowed = true;
    bool disableMemRestrictions = true;

    // [VRAM]
    bool fixModernVRAM = true;
    uint32_t overrideVRAM_MB = 0;
    uint32_t minVRAM_MB = 2048;
    uint32_t expandStreamingArenaMB = 400;
    bool adaptiveStreaming = true;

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
    int32_t backgroundFPSLimit = 30;
    uint32_t qteCapHotkey = 0x79; // VK_F10
    int32_t qteCapFPS = 30;

    // [HighFPS]
    bool fixWater = true;
    bool fixHelicopters = true;
    bool fixCameraShake = true;
    bool fixAimZoom = true;
    bool fixDrunkDriving = true;
    bool fixLadders = true;
    bool fixScriptedObjects = true;
    bool fixInterface = true;

    // [MissionCaps]
    std::vector<MissionCap> missionCaps{ { "fin*", 30 } };

    // [Overlay]
    bool showOverlay = false;
    uint32_t overlayHotkey = 0x7A; // VK_F11
    int32_t overlayCorner = 1;
    int32_t overlayScale = 100;
    bool showMessages = true;

    // [FlightRecorder]
    bool recorderEnabled = true;
    int32_t recorderReport = 2; // 0 = never, 1 = after a crash or freeze, 2 = always
    int32_t keepReports = 10;

    // [Compatibility]
    int32_t fusionFixCompanion = -1; // -1 = auto, 0 = off, 1 = on

    // [Logging]
    bool verbose = true;
    int32_t keepLogs = 10;

    // Not in the INI: FusionFix is active, so everything it does itself is switched off above
    bool companion = false;

    // Non-fatal INI parsing/clamping warnings populated during Config::Load
    std::vector<std::string> warnings;
};

class Config {
public:
    // Parses the INI (creating a default one if there is none) and publishes it.
    static void Load(const std::wstring& iniPath);

    // Same for a changed file, but never creates one. False if it cannot be read (e.g. while it is being saved).
    static bool Reload(const std::wstring& iniPath);

    // From the next Load on, leaves everything that FusionFix does to FusionFix.
    static void SetCompanionMode(bool on);

    // The [Compatibility] FusionFixCompanion setting alone: -1 = auto, 0 = off, 1 = on.
    static int32_t ReadCompanionSetting(const std::wstring& iniPath);

    // The current settings. A reload publishes a new object and never changes or frees an old one, so a
    // reference stays valid; call Get() again to see new values.
    static const ModConfig& Get();

    static void WriteDefaultIfMissing(const std::wstring& iniPath);

    // Settings that differ between the two and are only read at start-up (INI key names).
    static std::vector<std::string> RestartOnlyChanges(const ModConfig& before, const ModConfig& after);

    // Case-insensitive match of a script name against a pattern with '*' and '?'.
    static bool WildcardMatch(const char* pattern, const char* text);

    // FPS cap for a script name, or 0.
    static int32_t MissionCapFor(const ModConfig& cfg, const char* scriptName);
};

} // namespace ModernUnlock
