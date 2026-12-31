#pragma once

#include "core/hook.hpp"

#include <cstdint>

namespace ModernUnlock::FrameClock {

// Hooks the end of CTimer::Update. Everything below is refreshed there, once per game frame.
bool Install();
void Remove();
bool IsInstalled();

// Runs the once-per-frame update (the hook's callback; also called by the tests).
void Tick();

// Counts game time in frames of 1/30 s. Code that used the real frame counter to time something reads this one.
uint32_t* LogicalFrameCount();

// Did the count above move in this frame? True in every frame at 30 FPS and below.
bool StepThisFrame();

// This frame's length in units of 1/30 s: 1 at 30 FPS, 0.25 at 120 FPS.
float Scale();

enum class Mode {
    Linear, // constant * Scale(): an amount added per frame
    Smooth  // 1 - (1 - constant)^Scale(): a share of the remaining distance covered per frame
};

// A constant the game applies once per frame, turned into one that depends on the frame's length. Returns the
// address of a variable to read instead of the constant; it equals the constant at 30 FPS.
// Returns null when there is no room left.
const float* PerFrameConstant(const float* original, Mode mode);

float ScaleValue(float constant, Mode mode, float scale);

} // namespace ModernUnlock::FrameClock
