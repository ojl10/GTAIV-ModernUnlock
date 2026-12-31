#pragma once

#include "core/crash_handler.hpp"
#include "recorder/flight_format.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace ModernUnlock::Recorder {

struct SessionInfo {
    std::string gameVersion;
    uint32_t systemRamMB = 0;
    uint32_t arenaMB = 0;
    bool companion = false;
    int32_t targetFps = 0;
};

// What the game was doing during a frame.
struct FrameState {
    bool loading = false;
    bool cutscene = false;
    bool menu = false;
    bool focused = true;
    Cap cap;
};

// Starts a new recording in `folder`. Returns the previous one, if there is a readable one.
std::unique_ptr<Flight::File> Start(const std::wstring& folder, const SessionInfo& info);
void Stop();
bool IsRunning();

// Render thread, once per frame.
void OnFrame(uint32_t totalUs, uint32_t waitUs, uint32_t presentUs, const FrameState& state);
void OnPresentError(int32_t hresult);

// Service thread, a few times per second.
void Tick(const VasSnapshot& memory, uint32_t streamingPercent);

// Service thread. `script` = running mission script or empty.
void SetMission(const char* script);

// Graphics details, once they are known.
void SetGraphics(const char* gpu, uint32_t width, uint32_t height, bool vulkan, uint32_t reportedVramMB);

void AddEvent(Flight::EventType type, uint32_t value = 0, uint32_t value2 = 0, uint16_t a = 0, const char* text = nullptr);

// Milliseconds since the last finished frame; 0 before the first one.
uint32_t MsSinceLastFrame();

// These only touch the mapped memory and are safe while the process is dying.
void OnCrash(const CrashInfo& info);
void OnDumpWritten(const char* fileName);
void MarkExit(Flight::ExitKind kind, uint32_t exitCode);

const Flight::File* Current();

} // namespace ModernUnlock::Recorder
