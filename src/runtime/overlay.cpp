#include "runtime/overlay.hpp"
#include "core/config.hpp"
#include "core/logger.hpp"

#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace ModernUnlock::Overlay {

namespace {

constexpr uint32_t kWhite = 0xFFF2F2F2;
constexpr uint32_t kMuted = 0xFFB4B8BD;
constexpr uint32_t kWarn = 0xFFFFC04D;
constexpr uint32_t kBad = 0xFFFF6B5E;
constexpr uint32_t kGood = 0xFF7BD88F;
constexpr uint32_t kPanel = 0xB4101418;

constexpr ULONGLONG kMessageMs = 6000;
constexpr int kFirstChar = 32;
constexpr int kCharCount = 95;

struct Vertex {
    float x, y, z, rhw;
    D3DCOLOR color;
    float u, v;
};
constexpr DWORD kVertexFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

struct Font {
    IDirect3DTexture9* texture = nullptr;
    IDirect3DDevice9* device = nullptr;
    int pixelHeight = 0;
    int lineHeight = 0;
    int size = 0; // texture width and height
    float white = 0.0f; // texture coordinate of a solid pixel
    struct Glyph {
        int x, y, width;
    };
    std::array<Glyph, kCharCount> glyphs{};
};
Font g_font;
int g_failedHeight = 0; // do not retry a font that could not be made every frame

struct Message {
    std::string text;
    ULONGLONG until;
};
std::mutex g_messageMutex;
std::deque<Message> g_messages;
std::atomic<size_t> g_messageCount{ 0 };

bool g_toggled = false;
bool g_configWasVisible = false;
bool g_keyWasDown = false;

template <typename T>
void SafeRelease(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

// Draws the characters with GDI and copies their coverage into a texture.
bool BuildFont(IDirect3DDevice9* device, int pixelHeight) {
    SafeRelease(g_font.texture);
    g_font.device = nullptr;

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    HFONT font = CreateFontW(-pixelHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    const HGDIOBJ oldFont = SelectObject(dc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    std::array<int, kCharCount> widths{};
    GetCharWidth32W(dc, kFirstChar, kFirstChar + kCharCount - 1, widths.data());

    // Smallest square power of two that holds all characters, plus one solid cell.
    const int cellHeight = tm.tmHeight + 2;
    int size = 128;
    std::array<Font::Glyph, kCharCount> glyphs{};
    for (; size <= 2048; size *= 2) {
        int x = 6;
        int y = 1;
        bool fits = true;
        for (int i = 0; i < kCharCount && fits; ++i) {
            if (x + widths[i] + 3 > size) {
                x = 1;
                y += cellHeight;
            }
            fits = y + cellHeight <= size;
            glyphs[i] = { x, y, widths[i] };
            x += widths[i] + 3;
        }
        if (fits) break;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = size <= 2048 ? CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;

    bool ok = false;
    if (bitmap && bits) {
        const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        SetTextAlign(dc, TA_LEFT | TA_TOP);
        for (int i = 0; i < kCharCount; ++i) {
            const wchar_t c = static_cast<wchar_t>(kFirstChar + i);
            TextOutW(dc, glyphs[i].x, glyphs[i].y, &c, 1);
        }
        GdiFlush();
        auto* pixels = static_cast<uint32_t*>(bits);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) pixels[y * size + x] = 0xFFFFFF;
        }

        if (SUCCEEDED(device->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_font.texture, nullptr))) {
            D3DLOCKED_RECT rect{};
            if (SUCCEEDED(g_font.texture->LockRect(0, &rect, nullptr, 0))) {
                for (int y = 0; y < size; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(rect.pBits) + y * rect.Pitch);
                    for (int x = 0; x < size; ++x) {
                        row[x] = ((pixels[y * size + x] & 0xFF) << 24) | 0xFFFFFF;
                    }
                }
                g_font.texture->UnlockRect(0);
                ok = true;
            }
        }
        SelectObject(dc, oldBitmap);
    }
    if (bitmap) DeleteObject(bitmap);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);

    if (!ok) {
        SafeRelease(g_font.texture);
        return false;
    }
    g_font.device = device;
    g_font.pixelHeight = pixelHeight;
    g_font.lineHeight = tm.tmHeight;
    g_font.size = size;
    g_font.white = 2.0f / static_cast<float>(size);
    g_font.glyphs = glyphs;
    return true;
}

class DrawList {
public:
    void Rect(float x, float y, float w, float h, uint32_t color) {
        Quad(x, y, w, h, g_font.white, g_font.white, g_font.white, g_font.white, color);
    }

    void Text(float x, float y, const std::string& text, uint32_t color) {
        const float s = 1.0f / static_cast<float>(g_font.size);
        const float h = static_cast<float>(g_font.lineHeight);
        for (const char c : text) {
            const auto& g = g_font.glyphs[Index(c)];
            // One pixel more on each side, because slanted strokes reach over the character's width.
            const float w = static_cast<float>(g.width + 2);
            Quad(x - 1.0f, y, w, h, (g.x - 1) * s, g.y * s, (g.x + g.width + 1) * s, (g.y + h) * s, color);
            x += static_cast<float>(g.width);
        }
    }

    static float Width(const std::string& text) {
        int w = 0;
        for (const char c : text) w += g_font.glyphs[Index(c)].width;
        return static_cast<float>(w);
    }

    const std::vector<Vertex>& Vertices() const { return m_vertices; }

private:
    static size_t Index(char c) {
        const int i = static_cast<unsigned char>(c) - kFirstChar;
        return static_cast<size_t>(i >= 0 && i < kCharCount ? i : '?' - kFirstChar);
    }

    void Quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t color) {
        // Direct3D 9 pixel centres are at whole numbers.
        const float l = x - 0.5f, t = y - 0.5f, r = x + w - 0.5f, b = y + h - 0.5f;
        const Vertex v[4] = { { l, t, 0, 1, color, u0, v0 }, { r, t, 0, 1, color, u1, v0 },
                              { l, b, 0, 1, color, u0, v1 }, { r, b, 0, 1, color, u1, v1 } };
        for (const int i : { 0, 1, 2, 2, 1, 3 }) m_vertices.push_back(v[i]);
    }

    std::vector<Vertex> m_vertices;
};

std::vector<std::string> CurrentMessages() {
    std::vector<std::string> out;
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_messageMutex);
    while (!g_messages.empty() && g_messages.front().until <= now) g_messages.pop_front();
    g_messageCount.store(g_messages.size(), std::memory_order_relaxed);
    for (const Message& m : g_messages) out.push_back(m.text);
    return out;
}

void SetDrawingState(IDirect3DDevice9* device) {
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    device->SetFVF(kVertexFormat);
    device->SetTexture(0, g_font.texture);
    const std::pair<D3DRENDERSTATETYPE, DWORD> states[] = {
        { D3DRS_ZENABLE, D3DZB_FALSE },          { D3DRS_ZWRITEENABLE, FALSE },
        { D3DRS_FILLMODE, D3DFILL_SOLID },       { D3DRS_SHADEMODE, D3DSHADE_GOURAUD },
        { D3DRS_CULLMODE, D3DCULL_NONE },        { D3DRS_LIGHTING, FALSE },
        { D3DRS_FOGENABLE, FALSE },              { D3DRS_ALPHATESTENABLE, FALSE },
        { D3DRS_ALPHABLENDENABLE, TRUE },        { D3DRS_BLENDOP, D3DBLENDOP_ADD },
        { D3DRS_SRCBLEND, D3DBLEND_SRCALPHA },   { D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA },
        { D3DRS_SEPARATEALPHABLENDENABLE, FALSE }, { D3DRS_STENCILENABLE, FALSE },
        { D3DRS_SCISSORTESTENABLE, FALSE },      { D3DRS_CLIPPLANEENABLE, 0 },
        { D3DRS_COLORWRITEENABLE, 0xF },         { D3DRS_SRGBWRITEENABLE, FALSE },
        { D3DRS_MULTISAMPLEANTIALIAS, FALSE },   { D3DRS_WRAP0, 0 },
        { D3DRS_SPECULARENABLE, FALSE },
    };
    for (const auto& [state, value] : states) device->SetRenderState(state, value);
    const std::pair<D3DTEXTURESTAGESTATETYPE, DWORD> stages[] = {
        { D3DTSS_COLOROP, D3DTOP_MODULATE },     { D3DTSS_COLORARG1, D3DTA_TEXTURE },
        { D3DTSS_COLORARG2, D3DTA_DIFFUSE },     { D3DTSS_ALPHAOP, D3DTOP_MODULATE },
        { D3DTSS_ALPHAARG1, D3DTA_TEXTURE },     { D3DTSS_ALPHAARG2, D3DTA_DIFFUSE },
        { D3DTSS_TEXCOORDINDEX, 0 },             { D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE },
    };
    for (const auto& [state, value] : stages) device->SetTextureStageState(0, state, value);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    const std::pair<D3DSAMPLERSTATETYPE, DWORD> samplers[] = {
        { D3DSAMP_MINFILTER, D3DTEXF_POINT },    { D3DSAMP_MAGFILTER, D3DTEXF_POINT },
        { D3DSAMP_MIPFILTER, D3DTEXF_NONE },     { D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP },
        { D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP }, { D3DSAMP_SRGBTEXTURE, FALSE },
    };
    for (const auto& [state, value] : samplers) device->SetSamplerState(0, state, value);
}

void Layout(DrawList& list, const Panel& panel, const std::vector<std::string>& messages, float width, float height) {
    const auto& cfg = Config::Get();
    const float line = static_cast<float>(g_font.lineHeight);
    const float pad = std::floor(line * 0.45f);
    const float margin = std::floor(height * 0.015f);
    const bool right = (cfg.overlayCorner & 1) != 0;
    const bool bottom = (cfg.overlayCorner & 2) != 0;

    float y = bottom ? height - margin : margin; // grows away from the corner
    const auto place = [&](float w, float h) {
        const float x = right ? width - margin - w : margin;
        const float top = bottom ? y - h : y;
        y = bottom ? top - pad : top + h + pad;
        return std::pair{ std::floor(x), std::floor(top) };
    };

    if (IsPanelVisible()) {
        const std::vector<Line> lines = BuildLines(panel);
        const float graphHeight = panel.graphMs.empty() ? 0.0f : line * 2.0f;
        float w = line * 11.0f;
        for (const Line& l : lines) w = std::max(w, DrawList::Width(l.text));
        const float h = line * static_cast<float>(lines.size()) + graphHeight + pad * (graphHeight > 0 ? 3.0f : 2.0f);
        const auto [x, top] = place(w + pad * 2.0f, h);
        list.Rect(x, top, w + pad * 2.0f, h, kPanel);

        float ty = top + pad;
        for (const Line& l : lines) {
            list.Text(x + pad, ty, l.text, l.color);
            ty += line;
        }
        if (graphHeight > 0.0f) {
            // Frame times: full height is 50 ms (20 FPS), the line marks 16.7 ms (60 FPS).
            ty += pad;
            constexpr float kFullMs = 50.0f;
            const float barWidth = w / static_cast<float>(panel.graphMs.size());
            for (size_t i = 0; i < panel.graphMs.size(); ++i) {
                const float ms = panel.graphMs[i];
                const float bar = std::max(1.0f, std::min(ms / kFullMs, 1.0f) * graphHeight);
                list.Rect(x + pad + barWidth * static_cast<float>(i), ty + graphHeight - bar, std::max(1.0f, barWidth), bar,
                          ms >= 50.0f ? kBad : ms >= 25.0f ? kWarn : kGood);
            }
            list.Rect(x + pad, ty + graphHeight * (1.0f - 16.7f / kFullMs), w, 1.0f, 0x80FFFFFF);
        }
    }
    for (const std::string& text : messages) {
        const float w = DrawList::Width(text) + pad * 2.0f;
        const auto [x, top] = place(w, line + pad);
        list.Rect(x, top, w, line + pad, kPanel);
        list.Text(x + pad, top + std::floor(pad * 0.5f), text, kWhite);
    }
}

} // namespace

std::vector<Line> BuildLines(const Panel& p) {
    std::vector<Line> lines;
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%.0f FPS   %.1f ms", static_cast<double>(p.fps), static_cast<double>(p.frameMs));
    lines.push_back({ buf, kWhite });
    std::snprintf(buf, sizeof(buf), "1%% low %.0f   graphics %.1f ms", static_cast<double>(p.low1Fps),
                  static_cast<double>(p.presentMs));
    lines.push_back({ buf, kMuted });
    if (p.freeMB > 0) {
        std::snprintf(buf, sizeof(buf), "Memory left %u MB (block %u)", p.freeMB, p.largestMB);
        lines.push_back({ buf, p.memoryLow ? kBad : kMuted });
    }
    if (p.streamingPercent > 0 && p.streamingPercent < 100) {
        std::snprintf(buf, sizeof(buf), "Streaming held at %u%%", p.streamingPercent);
        lines.push_back({ buf, kWarn });
    }
    if (!p.cap.empty()) lines.push_back({ "Cap " + p.cap, kMuted });
    if (!p.script.empty()) lines.push_back({ "Mission " + p.script, kMuted });
    return lines;
}

void ShowMessage(const std::string& text) {
    if (!Config::Get().showMessages) return;
    std::lock_guard<std::mutex> lock(g_messageMutex);
    while (g_messages.size() >= 4) g_messages.pop_front();
    g_messages.push_back({ text.substr(0, 120), GetTickCount64() + kMessageMs });
    g_messageCount.store(g_messages.size(), std::memory_order_relaxed);
}

void PollHotkey(bool focused) {
    const auto& cfg = Config::Get();
    if (cfg.showOverlay != g_configWasVisible) { // the INI changed: it wins
        g_configWasVisible = cfg.showOverlay;
        g_toggled = false;
    }
    const bool down = focused && cfg.overlayHotkey != 0 &&
                      (GetAsyncKeyState(static_cast<int>(cfg.overlayHotkey)) & 0x8000) != 0;
    if (down && !g_keyWasDown) g_toggled = !g_toggled;
    g_keyWasDown = down;
}

bool IsPanelVisible() {
    return Config::Get().showOverlay != g_toggled;
}

bool WantsToDraw() {
    return IsPanelVisible() || g_messageCount.load(std::memory_order_relaxed) > 0;
}

void Draw(IDirect3DDevice9* device, IDirect3DSurface9* backBuffer, const Panel& panel) {
    D3DSURFACE_DESC desc{};
    if (!device || !backBuffer || FAILED(backBuffer->GetDesc(&desc)) || FAILED(device->TestCooperativeLevel())) return;

    const std::vector<std::string> messages = CurrentMessages();
    if (!IsPanelVisible() && messages.empty()) return;

    const int wanted = std::clamp(static_cast<int>(desc.Height) * Config::Get().overlayScale / 5500, 10, 96);
    if (g_font.device != device || g_font.pixelHeight != wanted) {
        if (g_failedHeight == wanted) return;
        if (!BuildFont(device, wanted)) {
            g_failedHeight = wanted;
            LOG_WARN("Overlay font could not be created; the overlay stays hidden.");
            return;
        }
        g_failedHeight = 0;
    }

    DrawList list;
    Layout(list, panel, messages, static_cast<float>(desc.Width), static_cast<float>(desc.Height));
    if (list.Vertices().empty()) return;

    // Save everything this touches. A state block does not cover the render targets.
    IDirect3DStateBlock9* saved = nullptr;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &saved)) || !saved) return;
    IDirect3DSurface9* targets[4]{};
    IDirect3DSurface9* depth = nullptr;
    for (DWORD i = 0; i < 4; ++i) device->GetRenderTarget(i, &targets[i]);
    device->GetDepthStencilSurface(&depth);

    for (DWORD i = 1; i < 4; ++i) {
        if (targets[i]) device->SetRenderTarget(i, nullptr);
    }
    device->SetDepthStencilSurface(nullptr);
    if (SUCCEEDED(device->SetRenderTarget(0, backBuffer))) {
        const D3DVIEWPORT9 viewport{ 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
        device->SetViewport(&viewport);
        SetDrawingState(device);
        const bool scene = SUCCEEDED(device->BeginScene());
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(list.Vertices().size() / 3), list.Vertices().data(),
                                sizeof(Vertex));
        if (scene) device->EndScene();
    }

    if (targets[0]) device->SetRenderTarget(0, targets[0]);
    for (DWORD i = 1; i < 4; ++i) {
        if (targets[i]) device->SetRenderTarget(i, targets[i]);
    }
    device->SetDepthStencilSurface(depth);
    saved->Apply(); // last: setting a render target changes the viewport
    saved->Release();
    SafeRelease(depth);
    for (auto*& t : targets) SafeRelease(t);
}

void Reset() {
    SafeRelease(g_font.texture);
    g_font.device = nullptr;
    g_failedHeight = 0;
    g_toggled = false;
    g_configWasVisible = false;
    g_keyWasDown = false;
    std::lock_guard<std::mutex> lock(g_messageMutex);
    g_messages.clear();
    g_messageCount.store(0);
}

} // namespace ModernUnlock::Overlay
