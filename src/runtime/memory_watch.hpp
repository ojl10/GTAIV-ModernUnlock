#pragma once

#include "core/crash_handler.hpp"

#include <cstdint>

namespace ModernUnlock::MemoryWatch {

// Walks the address space and publishes the result. Takes a few milliseconds; service thread only.
VasSnapshot Refresh();

// The last result, for any thread (zeros before the first one).
VasSnapshot Last();

// Is the game close to running out of its 32-bit address space?
inline bool IsLow(uint32_t roomMB, uint32_t largestMB) {
    return roomMB < 256 || largestMB < 48;
}

} // namespace ModernUnlock::MemoryWatch
