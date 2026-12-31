#pragma once

#include "core/crash_handler.hpp"
#include "runtime/cap_logic.hpp"

#include <cstdint>
#include <type_traits>

// The flight recorder's file: a fixed-size memory-mapped block. Windows writes it to disk even when the game dies
// without a word, so the last moments are always there. Rings are overwritten from the oldest entry on.

namespace ModernUnlock::Flight {

inline constexpr uint32_t kMagic = 0x3146554D; // "MUF1"
inline constexpr uint32_t kFormat = 1;

enum class ExitKind : uint32_t {
    Running = 0,    // never changed: the game was killed, froze and was closed, or the PC went down
    Clean = 1,
    Crash = 2,
    Terminated = 3, // the game ended itself abruptly
};

enum class EventType : uint16_t {
    None,
    Hitch,          // a = cause, value = frame time in ms, value2 = KB read from disk
    LoadingStart,
    LoadingEnd,     // value = duration in ms
    CutsceneStart,
    CutsceneEnd,
    MissionStart,   // text = script
    MissionEnd,     // text = script
    CapChanged,     // a = CapReason, value = FPS (0 = none)
    FocusLost,
    FocusGained,
    MemoryLow,      // value = room in MB, value2 = largest block in MB
    MemoryOk,
    StreamingScale, // value = percent
    Hang,           // value = seconds without a frame
    HangEnd,        // value = seconds
    GameMessage,    // text = start of a message box the game showed
    SettingsReloaded,
    DeviceError,    // value = HRESULT of Present
};

enum class HitchCause : uint16_t {
    Unknown,        // the game's own work
    Disk,           // it had to load data
    Graphics,       // waiting for the graphics card or its driver
    Memory,         // little address space left
    Transition,     // cutscene, loading screen or alt-tab
    Count
};

enum SampleFlags : uint8_t {
    kLoading = 1,
    kCutscene = 2,
    kMission = 4,
    kBackground = 8,
    kMenu = 16,
    kHitch = 32,
};

struct Sample { // one second, or one minute
    uint32_t second;     // since the start of the session
    uint16_t fps;        // average
    uint16_t worstMs;    // longest frame
    uint16_t freeMB;     // address space
    uint16_t largestMB;
    uint16_t roomMB;
    uint16_t capFps;
    uint8_t capReason;
    uint8_t flags;
    uint8_t streamingPercent;
    uint8_t hitches;
};

struct Frame {
    uint16_t totalMs10;   // in 0.1 ms
    uint16_t waitMs10;    // held back by an FPS cap
    uint16_t presentMs10; // in Present
    uint16_t readKB;      // read from disk
};

struct Event {
    uint32_t ms; // since the start of the session
    EventType type;
    uint16_t a;
    uint32_t value;
    uint32_t value2;
    char text[48];
};

template <typename T, uint32_t N>
struct Ring {
    static constexpr uint32_t kCapacity = N;
    uint32_t written; // total, ever
    T items[N];

    void Push(const T& item) {
        items[written % N] = item;
        ++written;
    }
    uint32_t Count() const { return written < N ? written : N; }
    // i = 0 is the oldest entry that is still there.
    const T& At(uint32_t i) const { return items[(written < N ? i : written + i) % N]; }
};

inline constexpr uint32_t kHistogramBuckets = 400; // 0.25 ms each; the last one takes everything above

struct File {
    uint32_t magic;
    uint32_t format;
    uint32_t size;
    ExitKind exitKind;

    // Session
    char modVersion[16];
    char gameVersion[24];
    char gpu[64];
    uint16_t startYear, startMonth, startDay, startHour, startMinute, startSecond; // local time
    uint32_t systemRamMB;
    uint32_t reportedVramMB;
    uint32_t width, height;
    uint32_t arenaMB;
    uint32_t vulkan;     // 1 = DXVK
    uint32_t companion;  // 1 = FusionFix does the fixing
    int32_t targetFps;

    // Progress
    uint32_t aliveMs;     // last sign of life of the process
    uint32_t lastFrameMs; // last finished frame
    uint32_t frames;
    uint32_t exitMs;
    uint32_t exitCode;
    char lastScript[24];  // mission running now, or empty

    // Totals
    uint32_t playedFrames;  // frames outside loading screens, menus and the background
    uint32_t playedMs;
    uint32_t histogram[kHistogramBuckets]; // of those frames' times
    uint32_t hitchCount[static_cast<size_t>(HitchCause::Count)];
    uint32_t hitchMs[static_cast<size_t>(HitchCause::Count)];
    uint32_t minRoomMB;
    uint32_t minLargestMB;
    uint32_t minStreamingPercent;

    // Crash
    uint32_t crashMs;
    CrashInfo crash;

    Ring<Sample, 900> seconds;   // the last 15 minutes
    Ring<Sample, 1440> minutes;  // the last 24 hours
    Ring<Frame, 4096> lastFrames;
    Ring<Event, 512> events;
};

static_assert(std::is_trivially_copyable_v<File>);
static_assert(sizeof(Sample) == 20 && sizeof(Frame) == 8 && sizeof(Event) == 64);

} // namespace ModernUnlock::Flight
