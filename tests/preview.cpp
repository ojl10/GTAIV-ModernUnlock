// Draws the overlay with a real Direct3D 9 device and writes sample reports, to look at them without the game:
//   GTAIV.ModernUnlock.Preview.exe <folder>
// Also checks that the frame hook works through a device, and that drawing leaves the device as it was.

#include "core/config.hpp"
#include "core/hook.hpp"
#include "game/game_vars.hpp"
#include "recorder/analysis.hpp"
#include "recorder/recorder.hpp"
#include "recorder/report.hpp"
#include "runtime/frame_loop.hpp"
#include "runtime/overlay.hpp"

#include <windows.h>
#include <d3d9.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

using namespace ModernUnlock;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok    " : "FAILED", what);
    if (!ok) ++g_failed;
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

bool SaveBmp(IDirect3DDevice9* device, IDirect3DSurface9* source, const std::filesystem::path& path) {
    D3DSURFACE_DESC desc{};
    source->GetDesc(&desc);
    IDirect3DSurface9* copy = nullptr;
    if (FAILED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr))) return false;
    D3DLOCKED_RECT lock{};
    bool ok = SUCCEEDED(device->GetRenderTargetData(source, copy)) && SUCCEEDED(copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
    if (ok) {
        BITMAPINFOHEADER info{ sizeof(info), static_cast<LONG>(desc.Width), -static_cast<LONG>(desc.Height), 1, 32, BI_RGB, 0, 0, 0, 0, 0 };
        BITMAPFILEHEADER head{ 0x4D42, static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + sizeof(info) + desc.Width * desc.Height * 4), 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(info) };
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<char*>(&head), sizeof(head));
        out.write(reinterpret_cast<char*>(&info), sizeof(info));
        for (UINT y = 0; y < desc.Height; ++y) out.write(static_cast<char*>(lock.pBits) + y * lock.Pitch, desc.Width * 4);
        copy->UnlockRect();
    }
    copy->Release();
    return ok;
}

void DrawOverlay(const std::filesystem::path& folder) {
    const HWND window = CreateWindowW(L"STATIC", L"preview", WS_POPUP, 0, 0, 1280, 720, nullptr, nullptr, nullptr, nullptr);
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = 1280;
    pp.BackBufferHeight = 720;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9* device = nullptr;
    if (!d3d || FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device))) {
        Check(false, "Direct3D 9 device");
        return;
    }

    IDirect3DSurface9* back = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
    device->SetFVF(D3DFVF_XYZ);
    // Bright on the left, dark on the right: the text must be readable on both.
    device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF203040, 1.0f, 0);
    const D3DRECT bright{ 0, 0, 640, 720 };
    device->Clear(1, &bright, D3DCLEAR_TARGET, 0xFFE8E4D8, 1.0f, 0);

    Overlay::Panel panel;
    panel.fps = 143.6f;
    panel.frameMs = 6.96f;
    panel.low1Fps = 97.2f;
    panel.presentMs = 1.4f;
    panel.freeMB = 212;
    panel.largestMB = 41;
    panel.memoryLow = true;
    panel.streamingPercent = 85;
    panel.cap = "30 FPS (mission)";
    panel.script = "finale1a";
    for (int i = 0; i < 120; ++i) panel.graphMs.push_back(7.0f + std::sin(i * 0.3f) + (i == 80 ? 45.0f : 0.0f));
    Overlay::ShowMessage("Settings reloaded. Restart the game for: MinVRAM_MB");

    D3DVIEWPORT9 before{}, after{};
    device->GetViewport(&before);
    Overlay::Draw(device, back, panel);
    device->GetViewport(&after);
    DWORD blend = 1, cull = 0, fvf = 0;
    device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
    device->GetRenderState(D3DRS_CULLMODE, &cull);
    device->GetFVF(&fvf);
    Check(blend == FALSE && cull == D3DCULL_CW && fvf == D3DFVF_XYZ && std::memcmp(&before, &after, sizeof(before)) == 0,
          "device state is unchanged after drawing");
    Check(SaveBmp(device, back, folder / "overlay.bmp"), "overlay.bmp written");
    back->Release();

    // The way in when FusionFix owns the game's Present call
    GetGameVars().pD3DDevice = reinterpret_cast<decltype(GetGameVars().pD3DDevice)>(&device);
    Recorder::Start(folder.wstring() + L"\\", {});
    FrameLoop::Install(true);
    FrameLoop::PollDevice();
    IDirect3DSwapChain9* chain = nullptr;
    device->GetSwapChain(0, &chain);
    for (int i = 0; i < 20; ++i) {
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
        device->EndScene();
        chain->Present(nullptr, nullptr, nullptr, nullptr, 0);
    }
    Check(FrameLoop::IsHooked(), "frame hook through the device");
    const Flight::File* f = Recorder::Current();
    Check(f && f->frames >= 18, "frames reach the recorder");
    Check(f && f->width == 1280 && f->gpu[0] != 0, "graphics card is recorded");
    void** table = *reinterpret_cast<void***>(chain);
    void* hooked = table[3];
    FrameLoop::Remove();
    Check(table[3] != hooked, "swap chain is restored");
    Recorder::Stop();
    std::filesystem::remove(folder / "flight.bin");
    Overlay::Reset();
    chain->Release();
    Check(device->Release() == 0, "nothing keeps the device alive");
    d3d->Release();
    DestroyWindow(window);
}

std::unique_ptr<Flight::File> Sample(bool crash) {
    using namespace Flight;
    auto f = std::make_unique<File>();
    std::memset(static_cast<void*>(f.get()), 0, sizeof(File));
    std::strcpy(f->modVersion, "0.2.0");
    std::strcpy(f->gameVersion, "1.2.0.59");
    std::strcpy(f->gpu, "Sample graphics card");
    f->startYear = 2026; f->startMonth = 1; f->startDay = 2; f->startHour = 20; f->startMinute = 15;
    f->width = 3840; f->height = 2160; f->vulkan = 1; f->arenaMB = 400;
    const uint32_t seconds = crash ? 2730 : 1500;
    f->minStreamingPercent = 100;
    f->minRoomMB = 5000;
    uint32_t seed = 7;
    const auto rnd = [&seed](uint32_t n) { seed = seed * 214013 + 2531011; return (seed >> 16) % n; };
    ModernUnlock::Flight::Sample minute{};
    for (uint32_t s = 1; s <= seconds; ++s) {
        ModernUnlock::Flight::Sample x{};
        const bool loading = s < 25 || (s > 1200 && s < 1215);
        const bool cutscene = s > 2100 && s < 2190;
        const double falling = crash ? 1500.0 - s * 0.5 : 1400.0 - 250.0 * std::sin(s / 200.0);
        x.second = s;
        x.fps = static_cast<uint16_t>(loading ? 20 + rnd(10) : cutscene ? 60 : 118 + 14 * std::sin(s / 40.0) + rnd(9));
        x.roomMB = static_cast<uint16_t>(std::max(90.0, falling + rnd(40)));
        x.largestMB = static_cast<uint16_t>(x.roomMB / 3);
        x.streamingPercent = x.roomMB < 600 ? 75 : 100;
        x.flags = static_cast<uint8_t>((loading ? kLoading : 0) | (cutscene ? kCutscene : 0));
        x.worstMs = static_cast<uint16_t>(9 + rnd(6));
        if (!loading && rnd(crash ? 20 : 90) == 0) {
            const auto cause = static_cast<HitchCause>(rnd(4));
            Event e{};
            e.ms = s * 1000;
            e.type = EventType::Hitch;
            e.a = static_cast<uint16_t>(cause);
            e.value = 40 + rnd(120);
            f->events.Push(e);
            ++f->hitchCount[static_cast<size_t>(cause)];
            f->hitchMs[static_cast<size_t>(cause)] += e.value;
            x.worstMs = static_cast<uint16_t>(e.value);
            x.hitches = 1;
        }
        f->minRoomMB = std::min<uint32_t>(f->minRoomMB, x.roomMB);
        f->minStreamingPercent = std::min<uint32_t>(f->minStreamingPercent, x.streamingPercent);
        f->seconds.Push(x);
        f->frames += x.fps;
        if (!loading) {
            f->playedFrames += x.fps;
            f->playedMs += 1000;
            f->histogram[std::min(399u, 4000u / x.fps)] += x.fps - 1;
            ++f->histogram[std::min(399u, x.worstMs * 4u)];
        }
        if (s % 60 == 1 || x.roomMB < minute.roomMB) minute = x;
        if (s % 60 == 0) { minute.second = s; f->minutes.Push(minute); }
    }
    f->minLargestMB = f->minRoomMB / 3;
    f->aliveMs = f->lastFrameMs = seconds * 1000;
    if (crash) {
        Event e{};
        e.ms = 2710000;
        e.type = EventType::MemoryLow;
        e.value = 240;
        e.value2 = 44;
        f->events.Push(e);
        f->exitKind = ExitKind::Crash;
        f->crashMs = seconds * 1000;
        std::strcpy(f->lastScript, "finale1a");
        f->crash.code = 0xC0000005;
        f->crash.rva = 0x5F21A3;
        std::strcpy(f->crash.module, "GTAIV.exe");
        f->crash.access = AccessKind::Write;
        f->crash.freeMB = 118;
        f->crash.largestMB = 19;
        std::strcpy(f->crash.dumpFile, "crash-20260102-210030.dmp");
        f->crash.frameCount = 3;
        for (int i = 0; i < 3; ++i) { std::strcpy(f->crash.frames[i].module, "GTAIV.exe"); f->crash.frames[i].rva = 0x5F0000u + 77u * static_cast<unsigned>(i); }
    } else {
        f->exitKind = ExitKind::Clean;
        f->exitMs = seconds * 1000;
    }
    return f;
}

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path folder = std::filesystem::absolute(argc > 1 ? argv[1] : ".");
    std::filesystem::create_directories(folder);
    WriteText(folder / "preview.ini", "[Overlay]\nShowOverlay=1\nOverlayCorner=1\n[Framerate]\nBackgroundFPSLimit=0\n");
    Config::Load((folder / "preview.ini").wstring());
    for (const bool crash : { false, true }) {
        const auto f = Sample(crash);
        WriteText(folder / (crash ? "crash.html" : "normal.html"), Flight::BuildHtml(*f, Flight::Analyze(*f)));
    }
    DrawOverlay(folder);
    return g_failed == 0 ? 0 : 1;
}
