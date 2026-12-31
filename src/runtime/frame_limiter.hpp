#pragma once

#include <cstdint>

namespace ModernUnlock {

// Holds the calling thread so that frames start at an even distance: a high-resolution waitable timer for most
// of the wait, then a short spin. Used by one thread only.
class FrameLimiter {
public:
    // Waits for the next slot at `fps` frames per second. Returns how long it waited, in microseconds.
    uint32_t Sync(int32_t fps);

    // The next frame starts a new rhythm instead of catching up.
    void Restart() { m_next = 0; }

    static void ShutdownTimers();

private:
    int32_t m_fps = 0;
    int64_t m_next = 0;
};

int64_t QpcNow();
int64_t QpcFrequency();
uint32_t QpcToMicros(int64_t ticks); // clamped to 0 .. 0xFFFFFFFF

} // namespace ModernUnlock
