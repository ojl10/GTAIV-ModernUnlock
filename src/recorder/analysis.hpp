#pragma once

#include "recorder/flight_format.hpp"

#include <string>
#include <vector>

namespace ModernUnlock::Flight {

enum class Level { Good, Info, Warning, Bad };

enum class Verdict { Clean, SelfTerminated, Crash, Froze, Vanished };

enum class ModuleKind { Game, ThisMod, OtherMod, Graphics, OverlayTool, Audio, Windows, Unknown };

struct Finding {
    Level level;
    std::string title;
    std::string text;
};

struct Analysis {
    Verdict verdict = Verdict::Clean;
    Level level = Level::Good;
    std::string headline;             // one short sentence
    std::string summary;              // what most likely happened
    std::vector<Finding> findings;    // most important first
    std::vector<std::string> advice;  // what to try, best first
    float averageFps = 0.0f;
    float low1Fps = 0.0f;             // average of the slowest 1% of frames
    uint32_t hitches = 0;             // without loading screens and other transitions
};

Analysis Analyze(const File& f);

ModuleKind KindOf(const std::string& moduleName);

// The module most likely to blame: the one that crashed, or the first one behind it that is not part of Windows.
std::string Culprit(const CrashInfo& crash);

// "3:07", "1:02:45"
std::string Clock(uint32_t ms);

// "Low frame rate cap ended", for the timeline. Empty for entries that mean nothing to a reader.
std::string Describe(const Event& e);

// Only printable ASCII is left.
std::string CleanText(const char* text, size_t size);

} // namespace ModernUnlock::Flight
