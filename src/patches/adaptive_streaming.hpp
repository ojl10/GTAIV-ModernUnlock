#pragma once

#include <cstdint>

namespace ModernUnlock::AdaptiveStreaming {

// Hooks the game's "how much may streaming still load" function. Needs the unpacked exe.
bool Install();
void Remove();
bool IsInstalled();

// Service thread: adjusts the budget to the address space that is left.
void Update(uint32_t roomMB, uint32_t largestMB, uint64_t nowMs);

// True while the address space should be measured more often.
bool IsShort();

// Share of the normal budget in use, 60..100.
uint32_t Percent();

} // namespace ModernUnlock::AdaptiveStreaming
