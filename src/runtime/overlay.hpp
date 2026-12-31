#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct IDirect3DDevice9;
struct IDirect3DSurface9;

namespace ModernUnlock::Overlay {

// Everything the panel shows, collected by the caller.
struct Panel {
    float fps = 0.0f;
    float frameMs = 0.0f;
    float low1Fps = 0.0f;    // average of the slowest 1% of recent frames
    float presentMs = 0.0f;  // time in Present: waiting for the graphics card, or for VSync
    uint32_t freeMB = 0;
    uint32_t largestMB = 0;
    bool memoryLow = false;
    uint32_t streamingPercent = 0; // 0 = not managed
    std::string cap;         // "30 FPS (mission)", or empty
    std::string script;      // running mission script, or empty
    std::vector<float> graphMs; // recent frame times, oldest first
};

struct Line {
    std::string text;
    uint32_t color; // ARGB
};

// The panel's text. Kept apart from drawing so that it can be tested.
std::vector<Line> BuildLines(const Panel& panel);

// Shows a short message for a few seconds, also while the panel is hidden. Any thread.
void ShowMessage(const std::string& text);

// Flips the panel until the setting in the INI changes. Render thread.
void PollHotkey(bool focused);
bool IsPanelVisible();

// True if there is anything to draw this frame.
bool WantsToDraw();

// Draws into `backBuffer` and leaves the device as it was. Render thread, right before Present.
void Draw(IDirect3DDevice9* device, IDirect3DSurface9* backBuffer, const Panel& panel);

// Releases the font texture.
void Reset();

} // namespace ModernUnlock::Overlay
