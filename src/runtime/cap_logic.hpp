#pragma once

#include <cstdint>

namespace ModernUnlock {

enum class CapReason : uint8_t {
    None,
    EngineCeiling, // 300 FPS, the engine's own limit
    Target,        // TargetFPS
    Cutscene,
    Minigame,
    Mission,
    Manual,        // switched on with the hotkey
    Background,
    Count
};

struct Cap {
    CapReason reason = CapReason::None;
    int32_t fps = 0; // 0 = none

    bool operator==(const Cap&) const = default;
};

struct CapInputs {
    bool uncappedLoading = false; // a loading screen is up and may run as fast as it can
    Cap main;                     // Target or EngineCeiling
    int32_t cutscene = 0;         // each: FPS if it applies right now, else 0
    int32_t minigame = 0;
    int32_t mission = 0;
    int32_t manual = 0;
    int32_t background = 0;
};

// The lowest cap that applies wins.
inline Cap DecideCap(const CapInputs& in) {
    if (in.uncappedLoading) return {};
    Cap best = in.main;
    const auto consider = [&best](CapReason reason, int32_t fps) {
        if (fps > 0 && (best.fps <= 0 || fps < best.fps)) best = { reason, fps };
    };
    consider(CapReason::Manual, in.manual);
    consider(CapReason::Mission, in.mission);
    consider(CapReason::Minigame, in.minigame);
    consider(CapReason::Cutscene, in.cutscene);
    consider(CapReason::Background, in.background);
    return best.fps > 0 ? best : Cap{};
}

struct CapSwitch {
    bool manual = false;        // the player asked for a cap
    bool autoSuspended = false; // the player lifted the automatic mission/minigame cap

    bool operator==(const CapSwitch&) const = default;
};

// One key does what the player expects: lift whatever holds the frame rate down, or put a cap on.
inline CapSwitch PressCapKey(CapSwitch s, bool autoCapAvailable) {
    const bool capped = s.manual || (autoCapAvailable && !s.autoSuspended);
    if (capped) return { false, autoCapAvailable };
    return autoCapAvailable ? CapSwitch{ false, false } : CapSwitch{ true, false };
}

// Main limit for a TargetFPS setting; refreshHz 0 = unknown.
inline Cap MainCap(int32_t targetFps, int32_t refreshHz, int32_t ceiling) {
    if (targetFps > 0) return { CapReason::Target, targetFps < ceiling ? targetFps : ceiling };
    if (targetFps < 0 && refreshHz > 0) {
        int32_t fps = refreshHz + targetFps;
        if (fps < 30) fps = 30;
        return { CapReason::Target, fps < ceiling ? fps : ceiling };
    }
    return { CapReason::EngineCeiling, ceiling };
}

inline const char* CapReasonText(CapReason reason) {
    switch (reason) {
    case CapReason::EngineCeiling: return "engine maximum";
    case CapReason::Target:        return "your limit";
    case CapReason::Cutscene:      return "cutscene";
    case CapReason::Minigame:      return "minigame";
    case CapReason::Mission:       return "mission";
    case CapReason::Manual:        return "switched on by you";
    case CapReason::Background:    return "game in background";
    default:                       return "none";
    }
}

} // namespace ModernUnlock
