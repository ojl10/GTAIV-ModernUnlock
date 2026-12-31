#include "runtime/frame_loop.hpp"
#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "game/game_vars.hpp"
#include "patches/adaptive_streaming.hpp"
#include "recorder/recorder.hpp"
#include "runtime/frame_limiter.hpp"
#include "runtime/memory_watch.hpp"
#include "runtime/overlay.hpp"
#include "runtime/pacing.hpp"

#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <vector>

// The code pattern of Present and the idea of waiting right before it come from FusionFix's framelimit.ixx
// (GPL-3.0), Copyright (c) ThirteenAG and contributors.

namespace ModernUnlock::FrameLoop {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
using EndSceneFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*);

constexpr size_t kPresentSlot = 3;
constexpr size_t kEndSceneSlot = 42;

MidHook g_beforeHook;
MidHook g_afterHook;

std::atomic<bool> g_wantDevice{ false };
std::atomic<bool> g_hooked{ false };
uintptr_t g_endSceneSlotAddr = 0;
uintptr_t g_presentSlotAddr = 0;
std::atomic<EndSceneFn> g_origEndScene{ nullptr };
std::atomic<PresentFn> g_origPresent{ nullptr };

// Render thread only
bool g_retry = false; // Present said "still drawing"; the game calls it again for the same frame
int64_t g_presentStart = 0;
int64_t g_lastEnd = 0;
uint32_t g_waitUs = 0;
bool g_graphicsReported = false;

struct Stats {
    std::array<uint32_t, 1024> us{};
    uint32_t written = 0;
    uint32_t presentSum = 0;
    uint32_t presentCount = 0;
    int64_t lastUpdate = 0;
    Overlay::Panel panel;

    void Add(uint32_t frameUs, uint32_t presentUs) {
        us[written++ % us.size()] = frameUs;
        presentSum += presentUs;
        ++presentCount;
    }

    // Numbers that change every frame cannot be read, so they are renewed four times a second.
    void Update() {
        const int64_t now = QpcNow();
        const uint32_t count = std::min<uint32_t>(written, static_cast<uint32_t>(us.size()));
        if (count == 0) return;

        constexpr uint32_t kGraphFrames = 120;
        const uint32_t shown = std::min(count, kGraphFrames);
        panel.graphMs.resize(shown);
        for (uint32_t i = 0; i < shown; ++i) {
            panel.graphMs[i] = static_cast<float>(us[(written - shown + i) % us.size()]) / 1000.0f;
        }
        if (lastUpdate != 0 && now - lastUpdate < QpcFrequency() / 4) return;
        lastUpdate = now;

        // The last second
        uint64_t sum = 0;
        uint32_t frames = 0;
        while (frames < count && sum < 1000000) sum += us[(written - 1 - frames++) % us.size()];
        panel.frameMs = static_cast<float>(sum) / 1000.0f / static_cast<float>(frames);
        panel.fps = sum > 0 ? static_cast<float>(frames) * 1e6f / static_cast<float>(sum) : 0.0f;

        std::vector<uint32_t> sorted(us.begin(), us.begin() + count);
        const uint32_t worst = std::max(1u, count / 100);
        std::partial_sort(sorted.begin(), sorted.begin() + worst, sorted.end(), std::greater<>());
        uint64_t worstSum = 0;
        for (uint32_t i = 0; i < worst; ++i) worstSum += sorted[i];
        panel.low1Fps = worstSum > 0 ? static_cast<float>(worst) * 1e6f / static_cast<float>(worstSum) : 0.0f;
        panel.presentMs = presentCount ? static_cast<float>(presentSum) / 1000.0f / static_cast<float>(presentCount) : 0.0f;
        presentSum = presentCount = 0;

        const VasSnapshot memory = MemoryWatch::Last();
        panel.freeMB = static_cast<uint32_t>(memory.roomMB);
        panel.largestMB = static_cast<uint32_t>(memory.largestFreeBlockMB);
        panel.memoryLow = MemoryWatch::IsLow(panel.freeMB, panel.largestMB);
        panel.streamingPercent = AdaptiveStreaming::IsInstalled() ? AdaptiveStreaming::Percent() : 0;

        const Pacing::Status status = Pacing::GetStatus();
        panel.cap.clear();
        if (status.cap.fps > 0) {
            panel.cap = std::to_string(status.cap.fps) + " FPS (" + CapReasonText(status.cap.reason) + ")";
        } else if (status.autoSuspended) {
            panel.cap = "off, lifted by you";
        }
        panel.script = status.missionScript;
    }
};
Stats g_stats;

void ReportGraphics(IDirect3DDevice9* device, const D3DSURFACE_DESC& desc) {
    D3DADAPTER_IDENTIFIER9 id{};
    IDirect3D9* d3d = nullptr;
    D3DDEVICE_CREATION_PARAMETERS params{};
    if (SUCCEEDED(device->GetDirect3D(&d3d)) && d3d) {
        if (SUCCEEDED(device->GetCreationParameters(&params))) d3d->GetAdapterIdentifier(params.AdapterOrdinal, 0, &id);
        d3d->Release();
    }
    const bool vulkan = GetModuleHandleW(L"vulkan-1.dll") != nullptr;
    Recorder::SetGraphics(id.Description, desc.Width, desc.Height, vulkan, device->GetAvailableTextureMem() >> 20);
    LOG_INFO("First frame: %ux%u on %s (%s).", desc.Width, desc.Height, id.Description, vulkan ? "DXVK" : "Direct3D 9");
}

void BeforePresent(IDirect3DSwapChain9* chain) {
    if (g_retry) return;
    g_hooked.store(true, std::memory_order_relaxed);

    Overlay::PollHotkey(Pacing::GetStatus().focused);
    if (Overlay::IsPanelVisible()) g_stats.Update();
    if (chain && (!g_graphicsReported || Overlay::WantsToDraw())) {
        IDirect3DDevice9* device = nullptr;
        IDirect3DSurface9* backBuffer = nullptr;
        if (SUCCEEDED(chain->GetDevice(&device)) && device &&
            SUCCEEDED(chain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &backBuffer)) && backBuffer) {
            if (!g_graphicsReported) {
                D3DSURFACE_DESC desc{};
                backBuffer->GetDesc(&desc);
                ReportGraphics(device, desc);
                g_graphicsReported = true;
            }
            Overlay::Draw(device, backBuffer, g_stats.panel);
        }
        if (backBuffer) backBuffer->Release();
        if (device) device->Release();
    }

    g_waitUs = Pacing::OnFrame();
    g_presentStart = QpcNow();
}

void AfterPresent(HRESULT hr) {
    if (hr == D3DERR_WASSTILLDRAWING) {
        g_retry = true;
        return;
    }
    g_retry = false;
    const int64_t end = QpcNow();
    if (g_lastEnd != 0) {
        const uint32_t totalUs = QpcToMicros(end - g_lastEnd);
        const uint32_t presentUs = QpcToMicros(end - g_presentStart);
        g_stats.Add(totalUs, presentUs);

        const GameVars& gv = GetGameVars();
        const Pacing::Status status = Pacing::GetStatus();
        Recorder::FrameState state;
        state.loading = gv.IsLoadingScreenActive();
        state.cutscene = gv.IsCutsceneRunning();
        state.menu = gv.IsMenuActive();
        state.focused = status.focused;
        state.cap = status.cap;
        Recorder::OnFrame(totalUs, g_waitUs, presentUs, state);
    }
    g_lastEnd = end;
    if (FAILED(hr)) Recorder::OnPresentError(hr);
}

// At `mov eax,[swap chain]`, before the arguments are pushed.
void __cdecl OnBeforePresent(HookContext*, void* swapChainVar) {
    BeforePresent(*static_cast<IDirect3DSwapChain9**>(swapChainVar));
}

// Right after the call; EAX = result.
void __cdecl OnAfterPresent(HookContext* ctx, void*) {
    AfterPresent(static_cast<HRESULT>(ctx->eax));
}

HRESULT STDMETHODCALLTYPE HookedPresent(IDirect3DSwapChain9* chain, const RECT* src, const RECT* dst, HWND window,
                                        const RGNDATA* dirty, DWORD flags) {
    BeforePresent(chain);
    const HRESULT hr = g_origPresent.load(std::memory_order_acquire)(chain, src, dst, window, dirty, flags);
    AfterPresent(hr);
    return hr;
}

template <typename Fn>
bool ReplaceSlot(void* object, size_t slot, Fn hook, std::atomic<Fn>& original, uintptr_t& slotAddr) {
    auto** table = *reinterpret_cast<void***>(object);
    const Fn current = reinterpret_cast<Fn>(table[slot]);
    if (current == hook) return true;
    original.store(current, std::memory_order_release);
    slotAddr = reinterpret_cast<uintptr_t>(&table[slot]);
    return Pattern::WriteValue(slotAddr, hook);
}

template <typename Fn>
void RestoreSlot(uintptr_t& slotAddr, Fn hook, const std::atomic<Fn>& original) {
    // If someone hooked after this mod, their pointer stays.
    if (slotAddr && Pattern::ReadValue<Fn>(slotAddr) == hook) Pattern::WriteValue(slotAddr, original.load());
    slotAddr = 0;
}

// Runs once on the render thread, where it is safe to ask the device for its swap chain.
HRESULT STDMETHODCALLTYPE HookedEndScene(IDirect3DDevice9* device) {
    const EndSceneFn original = g_origEndScene.load(std::memory_order_acquire);
    if (g_presentSlotAddr == 0) {
        IDirect3DSwapChain9* chain = nullptr;
        if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain) {
            if (ReplaceSlot<PresentFn>(chain, kPresentSlot, &HookedPresent, g_origPresent, g_presentSlotAddr)) {
                LOG_INFO("Frame hook installed on the swap chain.");
            }
            chain->Release();
        }
        RestoreSlot<EndSceneFn>(g_endSceneSlotAddr, &HookedEndScene, g_origEndScene);
    }
    return original(device);
}

} // namespace

bool Install(bool viaDevice) {
    if (!viaDevice) {
        // mov eax,[swap chain]; push 1; mov ecx,[eax]; push 0 x4; push eax; call [ecx+0C]; cmp eax,8876021C; jne
        size_t hits = 0;
        const uintptr_t site = Pattern::FindUnique(
            "A1 ? ? ? ? 6A 01 8B 08 6A 00 6A 00 6A 00 6A 00 50 FF 51 0C 3D 1C 02 76 88 75", 0, &hits);
        if (site && g_beforeHook.Install(site, &OnBeforePresent, 5, Pattern::ReadValue<void*>(site + 1)) &&
            g_afterHook.Install(site + 21, &OnAfterPresent, 5)) {
            g_hooked.store(true);
            LOG_INFO("Installed frame hook around Present at 0x%08X.", static_cast<uint32_t>(site));
            return true;
        }
        g_beforeHook.Remove();
        g_afterHook.Remove();
        LOG_WARN("The game's Present call was not found (hits=%zu); using the swap chain instead.", hits);
    }
    g_wantDevice.store(true);
    return false;
}

void PollDevice() {
    if (!g_wantDevice.load(std::memory_order_relaxed)) return;
    IDirect3DDevice9* device = GetGameVars().GetD3DDevice();
    if (!device) return;
    g_wantDevice.store(false);
    ReplaceSlot<EndSceneFn>(device, kEndSceneSlot, &HookedEndScene, g_origEndScene, g_endSceneSlotAddr);
}

bool IsHooked() { return g_hooked.load(std::memory_order_relaxed); }

void Remove() {
    g_wantDevice.store(false);
    g_beforeHook.Remove();
    g_afterHook.Remove();
    RestoreSlot<EndSceneFn>(g_endSceneSlotAddr, &HookedEndScene, g_origEndScene);
    RestoreSlot<PresentFn>(g_presentSlotAddr, &HookedPresent, g_origPresent);
    g_hooked.store(false);
    g_retry = false;
    g_lastEnd = 0;
    g_graphicsReported = false;
    g_stats = {};
}

} // namespace ModernUnlock::FrameLoop
