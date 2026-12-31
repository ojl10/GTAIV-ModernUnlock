#pragma once

#include "recorder/flight_format.hpp"

#include <cstdint>

namespace ModernUnlock::Flight {

struct FrameFacts {
    float totalMs = 0.0f;
    float waitMs = 0.0f;    // spent waiting for an FPS cap
    float presentMs = 0.0f;
    uint32_t readKB = 0;
    float averageMs = 0.0f; // recent average of (total - wait)
    float averagePresentMs = 0.0f;
    bool memoryLow = false;
    bool transition = false; // loading screen, cutscene or focus changed within the last moments

    float WorkMs() const { return totalMs - waitMs > 0.0f ? totalMs - waitMs : 0.0f; }
};

// A frame the player feels: clearly longer than its neighbours, and long in itself.
inline bool IsHitch(const FrameFacts& f) {
    const float work = f.WorkMs();
    return f.averageMs > 0.0f && work >= 25.0f && work > f.averageMs * 2.5f && work > f.averageMs + 12.0f;
}

inline HitchCause ClassifyHitch(const FrameFacts& f) {
    if (f.transition) return HitchCause::Transition;
    const float excess = f.WorkMs() - f.averageMs;
    if (f.presentMs - f.averagePresentMs > excess * 0.6f) return HitchCause::Graphics;
    if (f.readKB >= 256) return HitchCause::Disk;
    if (f.memoryLow) return HitchCause::Memory;
    return HitchCause::Unknown;
}

} // namespace ModernUnlock::Flight
