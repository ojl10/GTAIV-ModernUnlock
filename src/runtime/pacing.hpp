#pragma once

#include "runtime/cap_logic.hpp"

#include <cstdint>
#include <string>

namespace ModernUnlock::Pacing {

struct Status {
    Cap cap;
    char missionScript[24]{}; // the script behind the mission cap, or empty
    bool autoSuspended = false;
    bool focused = true;
};

// Called once per frame on the render thread, right before Present. Polls the hotkey, picks the cap and waits.
// Returns the microseconds spent waiting.
uint32_t OnFrame();

// What applied in the last frame. Any thread.
Status GetStatus();

// Mission cap found by the script watcher; fps 0 = none.
void SetMissionCap(int32_t fps, const char* scriptName);

// SET_MINIGAME_IN_PROGRESS: true while a minigame that breaks at high FPS runs. `counter` is the game's count of
// running minigames; the cap ends when it is back to 0.
void SetMinigame(bool active, const uint32_t* counter);

// New refresh rate reported by the game (0 = ask Windows).
void SetRefreshRate(int32_t hz);

void Reset();

// "F10", "Insert", ...
std::string KeyName(uint32_t vk);

} // namespace ModernUnlock::Pacing
