#include "recorder/recorder.hpp"
#include "core/logger.hpp"
#include "core/paths.hpp"
#include "core/version.hpp"
#include "recorder/hitch.hpp"
#include "runtime/memory_watch.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace ModernUnlock::Recorder {

namespace {

using namespace Flight;

File* g_file = nullptr;
HANDLE g_fileHandle = INVALID_HANDLE_VALUE;
HANDLE g_mapping = nullptr;
ULONGLONG g_startTick = 0;
std::mutex g_mutex; // guards the rings and the accumulators below

struct Accumulator {
    uint32_t frames = 0;
    uint32_t totalUs = 0;
    uint32_t worstUs = 0;
    uint32_t hitches = 0;
    uint8_t flags = 0;
};
Accumulator g_second;
struct {
    uint32_t seconds = 0;
    uint32_t frames = 0;
    uint32_t worstMs = 0;
    uint32_t hitches = 0;
    uint32_t freeMB = UINT32_MAX, largestMB = UINT32_MAX, roomMB = UINT32_MAX;
    uint32_t streaming = 100;
    uint8_t flags = 0;
} g_minute;

// Render thread only
float g_averageMs = 0.0f;
float g_averagePresentMs = 0.0f;
uint32_t g_transitionMs = 0; // when loading, cutscene or focus last changed
uint32_t g_loadingSince = 0;
FrameState g_last;
bool g_haveLast = false;
uint64_t g_lastReadBytes = 0;
int32_t g_lastPresentError = 0;

// Service thread only
uint32_t g_lastSecond = 0;
bool g_memoryLow = false;
uint32_t g_lastStreaming = 100;

std::atomic<bool> g_memoryLowFlag{ false };
std::atomic<uint32_t> g_capFps{ 0 };
std::atomic<uint8_t> g_capReason{ 0 };

uint32_t NowMs() {
    return static_cast<uint32_t>(GetTickCount64() - g_startTick);
}

template <typename Int>
Int Clamp(uint64_t v) {
    return static_cast<Int>(std::min<uint64_t>(v, static_cast<Int>(~Int{ 0 })));
}

uint64_t ReadBytes() {
    IO_COUNTERS io{};
    return GetProcessIoCounters(GetCurrentProcess(), &io) ? io.ReadTransferCount : 0;
}

template <size_t N>
void Copy(char (&dst)[N], const char* src) {
    std::snprintf(dst, N, "%s", src ? src : "");
}

void PushEventLocked(EventType type, uint32_t value, uint32_t value2, uint16_t a, const char* text) {
    Event e{};
    e.ms = NowMs();
    e.type = type;
    e.a = a;
    e.value = value;
    e.value2 = value2;
    Copy(e.text, text);
    g_file->events.Push(e);
}

std::unique_ptr<File> ReadPrevious(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    auto file = std::make_unique<File>();
    DWORD got = 0;
    const bool ok = ReadFile(h, file.get(), sizeof(File), &got, nullptr) && got == sizeof(File) &&
                    file->magic == kMagic && file->format == kFormat && file->size == sizeof(File);
    CloseHandle(h);
    return ok ? std::move(file) : nullptr;
}

} // namespace

std::unique_ptr<File> Start(const std::wstring& folder, const SessionInfo& info) {
    if (g_file) return nullptr;
    const std::wstring path = folder + L"flight.bin";
    auto previous = ReadPrevious(path);

    g_fileHandle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_fileHandle != INVALID_HANDLE_VALUE) {
        g_mapping = CreateFileMappingW(g_fileHandle, nullptr, PAGE_READWRITE, 0, sizeof(File), nullptr);
        if (g_mapping) g_file = static_cast<File*>(MapViewOfFile(g_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(File)));
    }
    if (!g_file) {
        LOG_WARN("Flight recorder could not create its file (error %lu); it is off for this session.", GetLastError());
        if (g_mapping) CloseHandle(g_mapping);
        if (g_fileHandle != INVALID_HANDLE_VALUE) CloseHandle(g_fileHandle);
        g_mapping = nullptr;
        g_fileHandle = INVALID_HANDLE_VALUE;
        return previous;
    }

    g_startTick = GetTickCount64();
    File& f = *g_file; // a new mapping is all zeros
    f.format = kFormat;
    f.size = sizeof(File);
    f.exitKind = ExitKind::Running;
    Copy(f.modVersion, MODERNUNLOCK_VERSION);
    Copy(f.gameVersion, info.gameVersion.c_str());
    SYSTEMTIME st{};
    GetLocalTime(&st);
    f.startYear = st.wYear;
    f.startMonth = st.wMonth;
    f.startDay = st.wDay;
    f.startHour = st.wHour;
    f.startMinute = st.wMinute;
    f.startSecond = st.wSecond;
    f.systemRamMB = info.systemRamMB;
    f.arenaMB = info.arenaMB;
    f.companion = info.companion;
    f.targetFps = info.targetFps;
    f.minRoomMB = f.minLargestMB = UINT32_MAX;
    f.minStreamingPercent = 100;
    f.magic = kMagic;
    g_lastReadBytes = ReadBytes();
    return previous;
}

bool IsRunning() { return g_file != nullptr; }
const File* Current() { return g_file; }

void Stop() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) UnmapViewOfFile(g_file);
    if (g_mapping) CloseHandle(g_mapping);
    if (g_fileHandle != INVALID_HANDLE_VALUE) CloseHandle(g_fileHandle);
    g_file = nullptr;
    g_mapping = nullptr;
    g_fileHandle = INVALID_HANDLE_VALUE;
    g_second = {};
    g_minute = {};
    g_averageMs = g_averagePresentMs = 0.0f;
    g_transitionMs = g_loadingSince = 0;
    g_haveLast = false;
    g_lastSecond = 0;
    g_memoryLow = false;
    g_memoryLowFlag.store(false);
    g_lastStreaming = 100;
    g_lastPresentError = 0;
}

void AddEvent(EventType type, uint32_t value, uint32_t value2, uint16_t a, const char* text) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) PushEventLocked(type, value, value2, a, text);
}

void OnFrame(uint32_t totalUs, uint32_t waitUs, uint32_t presentUs, const FrameState& state) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file) return;
    File& f = *g_file;
    const uint32_t now = NowMs();

    const uint64_t readBytes = ReadBytes();
    const uint32_t readKB = Clamp<uint32_t>((readBytes - g_lastReadBytes) / 1024);
    g_lastReadBytes = readBytes;

    if (g_haveLast) {
        if (state.loading != g_last.loading) {
            if (state.loading) g_loadingSince = now;
            PushEventLocked(state.loading ? EventType::LoadingStart : EventType::LoadingEnd,
                            state.loading ? 0 : now - g_loadingSince, 0, 0, nullptr);
            g_transitionMs = now;
        }
        if (state.cutscene != g_last.cutscene) {
            PushEventLocked(state.cutscene ? EventType::CutsceneStart : EventType::CutsceneEnd, 0, 0, 0, nullptr);
            g_transitionMs = now;
        }
        if (state.focused != g_last.focused) {
            PushEventLocked(state.focused ? EventType::FocusGained : EventType::FocusLost, 0, 0, 0, nullptr);
            g_transitionMs = now;
        }
        if (!(state.cap == g_last.cap) && !state.loading && !g_last.loading) {
            PushEventLocked(EventType::CapChanged, static_cast<uint32_t>(state.cap.fps), 0,
                            static_cast<uint16_t>(state.cap.reason), nullptr);
        }
    } else if (state.loading) {
        g_loadingSince = now;
    }
    g_last = state;
    g_haveLast = true;
    g_capFps.store(static_cast<uint32_t>(state.cap.fps), std::memory_order_relaxed);
    g_capReason.store(static_cast<uint8_t>(state.cap.reason), std::memory_order_relaxed);

    const bool playing = !state.loading && !state.menu && state.focused;
    FrameFacts facts;
    facts.totalMs = static_cast<float>(totalUs) / 1000.0f;
    facts.waitMs = static_cast<float>(waitUs) / 1000.0f;
    facts.presentMs = static_cast<float>(presentUs) / 1000.0f;
    facts.readKB = readKB;
    facts.averageMs = g_averageMs;
    facts.averagePresentMs = g_averagePresentMs;
    facts.memoryLow = g_memoryLowFlag.load(std::memory_order_relaxed);
    facts.transition = g_transitionMs != 0 && now - g_transitionMs < 1500;

    const bool hitch = playing && f.frames > 120 && IsHitch(facts);
    if (hitch) {
        const HitchCause cause = ClassifyHitch(facts);
        PushEventLocked(EventType::Hitch, static_cast<uint32_t>(facts.WorkMs() + 0.5f), readKB,
                        static_cast<uint16_t>(cause), nullptr);
        ++f.hitchCount[static_cast<size_t>(cause)];
        f.hitchMs[static_cast<size_t>(cause)] += static_cast<uint32_t>(facts.WorkMs() - facts.averageMs);
        ++g_second.hitches;
    }
    // A hitch must not drag the average up, or the next one would go unnoticed.
    const float weight = g_averageMs <= 0.0f ? 1.0f : 0.05f;
    if (!hitch) {
        g_averageMs += (std::min(facts.WorkMs(), 200.0f) - g_averageMs) * weight;
        g_averagePresentMs += (std::min(facts.presentMs, 200.0f) - g_averagePresentMs) * weight;
    }

    f.lastFrames.Push({ Clamp<uint16_t>(totalUs / 100), Clamp<uint16_t>(waitUs / 100), Clamp<uint16_t>(presentUs / 100),
                        Clamp<uint16_t>(readKB) });
    ++f.frames;
    f.lastFrameMs = now;
    if (playing) {
        ++f.playedFrames;
        f.playedMs = static_cast<uint32_t>(f.playedMs + (totalUs + 500) / 1000);
        ++f.histogram[std::min(totalUs / 250, kHistogramBuckets - 1)];
    }

    ++g_second.frames;
    g_second.totalUs += std::min(totalUs, 10000000u);
    g_second.worstUs = std::max(g_second.worstUs, totalUs);
    g_second.flags |= static_cast<uint8_t>((state.loading ? kLoading : 0) | (state.cutscene ? kCutscene : 0) |
                                           (state.menu ? kMenu : 0) | (state.focused ? 0 : kBackground) |
                                           (hitch ? kHitch : 0));
}

void OnPresentError(int32_t hresult) {
    if (hresult == g_lastPresentError) return; // report changes only, a lost device fails every frame
    g_lastPresentError = hresult;
    if (hresult < 0) AddEvent(EventType::DeviceError, static_cast<uint32_t>(hresult));
}

void Tick(const VasSnapshot& memory, uint32_t streamingPercent) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file) return;
    File& f = *g_file;
    const uint32_t now = NowMs();
    f.aliveMs = now;

    const auto room = static_cast<uint32_t>(memory.roomMB);
    const auto largest = static_cast<uint32_t>(memory.largestFreeBlockMB);
    if (room > 0) {
        f.minRoomMB = std::min(f.minRoomMB, room);
        f.minLargestMB = std::min(f.minLargestMB, largest);
        const bool low = g_memoryLow ? room < 320 || largest < 64 : MemoryWatch::IsLow(room, largest);
        if (low != g_memoryLow) {
            g_memoryLow = low;
            g_memoryLowFlag.store(low, std::memory_order_relaxed);
            PushEventLocked(low ? EventType::MemoryLow : EventType::MemoryOk, room, largest, 0, nullptr);
        }
    }
    f.minStreamingPercent = std::min(f.minStreamingPercent, streamingPercent);
    if (streamingPercent != g_lastStreaming &&
        (streamingPercent == 100 || streamingPercent + 10 <= g_lastStreaming || streamingPercent >= g_lastStreaming + 10)) {
        g_lastStreaming = streamingPercent;
        PushEventLocked(EventType::StreamingScale, streamingPercent, 0, 0, nullptr);
    }

    const uint32_t second = now / 1000;
    if (second == g_lastSecond) return;
    const uint32_t elapsed = second - g_lastSecond;
    g_lastSecond = second;

    Sample s{};
    s.second = second;
    s.fps = Clamp<uint16_t>(g_second.frames / elapsed);
    s.worstMs = Clamp<uint16_t>(g_second.worstUs / 1000);
    s.freeMB = Clamp<uint16_t>(memory.totalFreeMB);
    s.largestMB = Clamp<uint16_t>(largest);
    s.roomMB = Clamp<uint16_t>(room);
    s.capFps = Clamp<uint16_t>(g_capFps.load(std::memory_order_relaxed));
    s.capReason = g_capReason.load(std::memory_order_relaxed);
    s.flags = static_cast<uint8_t>(g_second.flags | (f.lastScript[0] ? kMission : 0));
    s.streamingPercent = Clamp<uint8_t>(streamingPercent);
    s.hitches = Clamp<uint8_t>(g_second.hitches);
    f.seconds.Push(s);

    g_minute.seconds += elapsed;
    g_minute.frames += g_second.frames;
    g_minute.worstMs = std::max(g_minute.worstMs, g_second.worstUs / 1000);
    g_minute.hitches += g_second.hitches;
    g_minute.freeMB = std::min<uint32_t>(g_minute.freeMB, s.freeMB);
    g_minute.largestMB = std::min<uint32_t>(g_minute.largestMB, s.largestMB);
    g_minute.roomMB = std::min<uint32_t>(g_minute.roomMB, s.roomMB);
    g_minute.streaming = std::min(g_minute.streaming, streamingPercent);
    g_minute.flags |= s.flags;
    g_second = {};
    if (g_minute.seconds >= 60) {
        Sample m = s;
        m.fps = Clamp<uint16_t>(g_minute.frames / g_minute.seconds);
        m.worstMs = Clamp<uint16_t>(g_minute.worstMs);
        m.freeMB = Clamp<uint16_t>(g_minute.freeMB);
        m.largestMB = Clamp<uint16_t>(g_minute.largestMB);
        m.roomMB = Clamp<uint16_t>(g_minute.roomMB);
        m.streamingPercent = Clamp<uint8_t>(g_minute.streaming);
        m.hitches = Clamp<uint8_t>(g_minute.hitches);
        m.flags = g_minute.flags;
        f.minutes.Push(m);
        g_minute = {};
    }
}

void SetMission(const char* script) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file || std::strncmp(g_file->lastScript, script, sizeof(g_file->lastScript)) == 0) return;
    if (g_file->lastScript[0]) PushEventLocked(EventType::MissionEnd, 0, 0, 0, g_file->lastScript);
    if (script[0]) PushEventLocked(EventType::MissionStart, 0, 0, 0, script);
    Copy(g_file->lastScript, script);
}

void SetGraphics(const char* gpu, uint32_t width, uint32_t height, bool vulkan, uint32_t reportedVramMB) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file) return;
    Copy(g_file->gpu, gpu);
    g_file->width = width;
    g_file->height = height;
    g_file->vulkan = vulkan;
    g_file->reportedVramMB = reportedVramMB;
}

uint32_t MsSinceLastFrame() {
    if (!g_file || g_file->frames == 0) return 0;
    const uint32_t last = g_file->lastFrameMs; // read first: a frame may finish at any moment
    const uint32_t now = NowMs();
    return now > last ? now - last : 0;
}

void OnCrash(const CrashInfo& info) {
    if (!g_file) return;
    g_file->crash = info;
    g_file->crashMs = NowMs();
    g_file->aliveMs = g_file->crashMs;
    g_file->exitKind = ExitKind::Crash;
}

void OnDumpWritten(const char* fileName) {
    if (g_file) Copy(g_file->crash.dumpFile, fileName);
}

void MarkExit(ExitKind kind, uint32_t exitCode) {
    if (!g_file || g_file->exitKind != ExitKind::Running) return; // the first reason counts
    g_file->exitKind = kind;
    g_file->exitCode = exitCode;
    g_file->exitMs = NowMs();
    g_file->aliveMs = g_file->exitMs;
}

} // namespace ModernUnlock::Recorder
