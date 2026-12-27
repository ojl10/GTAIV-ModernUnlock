# GTAIV.ModernUnlock

A lightweight, self-contained **32-bit C++20 ASI plugin** (`GTAIV.ModernUnlock.asi`) for **Grand Theft Auto IV: The Complete Edition** (Steam builds `1.2.0.32`, `1.2.0.43`, `1.2.0.59`) designed to resolve modern PC boot issues, VRAM/graphics restrictions, high-FPS engine breakage, and stability across Windows 10 and Windows 11.

All engine hooks are resolved dynamically via **pattern scanning** (no brittle hardcoded offsets) and installed cleanly after Rockstar's DRM stub unpacks `.text`, with zero external runtime DLL dependencies.

---

## Features

- **Cross-Vendor DXGI VRAM & Memory Unlocks**
  - Hooks `grcDevice::GetAvailableVideoMemory` and selects the active hardware GPU via tiered DXGI matching (`IDXGIFactory6` high-performance GPU preference, `IDXGIAdapter3` 64-bit local memory budget, and software-adapter filtering).
  - Prevents 32-bit `>4 GB` VRAM integer overflow/wraparound (safely clamped to `<= 4095 MB`) and fixes hybrid/multi-GPU misdetection and DXVK GPU-spoofing mismatches.
  - Built-in `-nomemrestrict` bypass (`DisableMemRestrictions=1`) and configurable streaming memory arena expansion (`160 MB -> 400 MB`) to reduce texture pop-in within 32-bit VAS limits.
- **High-FPS Engine & Frame-Pacing Fixes**
  - Pre-`Present` high-resolution frame pacer (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` on Windows 10 1803+, with `winmm` 1 ms timer fallback on older builds) supporting unlocked FPS (`0`), fixed caps (`120`, `144`), or refresh-relative caps (`-2` for FreeSync/G-Sync).
  - Fractional millisecond clock carry in `CTimer::Update` and `rage::scrThread::Update` to eliminate >100 FPS infinite loading screens and screen-fade stalls.
  - Unlocked loading screen FPS for faster initial boot and save loads.
  - Automatic cutscene FPS cap (`60` FPS) and minigame FPS cap (`30` FPS via `SET_MINIGAME_IN_PROGRESS`), plus an on-the-fly **QTE cap hotkey (`F10`)** for scripted QTEs (such as the final mission helicopter climb in *Out of Commission*).
  - `CPhysics::Update` timestep floor stabilization to reduce vehicle and ragdoll overshooting above 120 FPS.
- **Boot Diagnostics, Borderless Windowed & Crash Logging**
  - Startup environment diagnostics (game version, DXGI adapters, 32-bit VAS headroom, `d3dx9_43.dll` / DXVK / conflicting DLL checks).
  - Loading screen `Sleep()` stall removal.
  - Borderless windowed mode enforcement (`CreateWindowExA`, `AdjustWindowRect`, `SetWindowLongA`, and internal windowed flag) to prevent Alt-Tab `D3DERR_DEVICELOST` crashes.
  - Non-blocking unhandled exception handler logging exception details, faulting module + RVA, registers, stack backtrace, and 32-bit VAS headroom.

---

## Requirements

- **Game**: Grand Theft Auto IV: The Complete Edition (Steam `1.2.0.32`, `1.2.0.43`, or `1.2.0.59`).
- **OS**: Windows 10 or Windows 11.
- **ASI Loader**: **32-bit (Win32 / x86)** [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases) (`dinput8.dll`).
- **Recommended**: **32-bit** [DXVK](https://github.com/doitsujin/dxvk/releases) (`x32\d3d9.dll`) to translate DirectX 9 calls to Vulkan and eliminate D3D9 draw-call stutter.
- **Native D3D9 Fallback**: If not using DXVK, ensure the DirectX End-User Runtime (`d3dx9_43.dll`) is installed (Steam usually installs this on first launch).

---

## Installation

### Option A: One-Click Installer (Recommended)
1. Extract `GTAIV.ModernUnlock-win32.zip` to any temporary folder.
2. Double-click **`Install.bat`**.
3. The installer will automatically:
   - Detect your Steam GTA IV installation (or let you enter the folder path).
   - Check for conflicting mods (e.g., FusionFix) or stale legacy wrappers (`dsound.dll` / `xlive.dll`).
   - Copy `GTAIV.ModernUnlock.asi` and `GTAIV.ModernUnlock.ini` into `plugins\` (preserving any existing `.ini` settings).
   - Offer to download and install official **32-bit Ultimate ASI Loader** (`dinput8.dll`) and **32-bit DXVK** (`x32\d3d9.dll` + `dxvk.conf`) directly from GitHub if not already present.
4. Launch GTA IV from Steam. *(To remove later, double-click **`Uninstall.bat`**.)*

---

### Option B: Manual Installation

#### Step 1: Install 32-bit Ultimate ASI Loader (`dinput8.dll`)
`GTAIV.exe` is a **32-bit** executable, so you **must** use the 32-bit (Win32/x86) ASI Loader:
1. Download the **Win32 (x86)** release (`Ultimate-ASI-Loader.zip` — **not** the `x64` version) from [ThirteenAG/Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases).
2. Open your GTA IV installation folder where `GTAIV.exe` is located (typically `...\SteamLibrary\steamapps\common\Grand Theft Auto IV\GTAIV\`).
3. Extract `dinput8.dll` directly next to `GTAIV.exe`.
4. Create a `plugins` folder next to `GTAIV.exe` if one does not already exist.

#### Step 2: Install 32-bit DXVK (`x32/d3d9.dll`) *(Strongly Recommended)*
1. Download the latest release from [doitsujin/dxvk](https://github.com/doitsujin/dxvk/releases).
2. Open the archive and navigate into the **`x32`** folder (do **not** use `x64`).
3. Copy `d3d9.dll` into your GTA IV folder next to `GTAIV.exe`.
4. *(Optional)* Create a `dxvk.conf` file next to `GTAIV.exe` for extra tuning:
   ```ini
   # Reduce input latency by limiting queued frames
   d3d9.maxFrameLatency = 1
   # Optional: force VSync off if managing FPS via GTAIV.ModernUnlock.ini
   # d3d9.presentInterval = 0
   ```
   > **Note on DXVK's built-in GTA IV profile**: DXVK automatically sets `d3d9.hideNvidiaGpu = True` and `d3d9.deviceLossOnFocusLoss = True` for `GTAIV.exe`. `GTAIV.ModernUnlock` is built to work cleanly alongside both settings (via tiered DXGI GPU detection and `ForceBorderlessWindowed=1`).

#### Step 3: Install `GTAIV.ModernUnlock`
1. Extract `GTAIV.ModernUnlock-win32.zip` and copy the `plugins\` folder (`GTAIV.ModernUnlock.asi` and `GTAIV.ModernUnlock.ini`) into `...\Grand Theft Auto IV\GTAIV\`.
   *(If building from source, you can run `.\scripts\install.ps1` to auto-detect Steam and copy both files into `plugins\` without overwriting an existing `.ini`.)*
2. Launch GTA IV from Steam and inspect `plugins\GTAIV.ModernUnlock.log` to verify all symbols resolved and hooks attached cleanly.

---

## AMD, NVIDIA, Intel & Multi-GPU Compatibility

- **AMD Radeon dGPUs & APUs**: Works reliably with both DXVK and native DirectX 9. On Ryzen APUs with small BIOS UMA carve-outs (e.g., 512 MB), `MinVRAM_MB=2048` ensures graphics settings remain unlocked without needing `commandline.txt`.
- **NVIDIA GPUs (with or without DXVK)**: Even when DXVK spoofs an AMD vendor/device ID in D3D9 (`d3d9.hideNvidiaGpu = True`), the plugin falls back through `IDXGIFactory6` high-performance GPU preference and `IDXGIAdapter3` 64-bit local memory budget rather than trusting the spoofed D3D9 adapter ID alone.
- **Intel Arc / UHD / Iris & Hybrid Laptops (iGPU + dGPU)**: Filters out `Microsoft Basic Render Driver` (`0x1414:0x008C`) and prefers the high-performance rendering adapter so hybrid laptops do not misreport integrated display memory as game VRAM.
- **Multi-Monitor Setups**: Borderless window placement and refresh-rate detection (`TargetFPS < 0`) query the monitor currently hosting the GTA IV window rather than assuming the primary monitor.

---

## Configuration Reference (`GTAIV.ModernUnlock.ini`)

Place `GTAIV.ModernUnlock.ini` in the same folder as `GTAIV.ModernUnlock.asi`.

### `[Boot]`
| Key | Default | Description |
| :--- | :--- | :--- |
| `CheckDependencies` | `1` | Log startup diagnostics (GPU adapters, DX9 runtime, conflicting DLLs, 32-bit VAS). |
| `CrashLogger` | `1` | Write exception, stack backtrace, register, and VAS dump to `GTAIV.ModernUnlock.log` on crash. |
| `SkipStartupSleep` | `1` | Remove unnecessary startup and loading screen `Sleep()` stalls. |
| `ForceBorderlessWindowed` | `1` | Force borderless windowed mode (prevents Alt-Tab `D3DERR_DEVICELOST` crashes). |
| `DisableMemRestrictions` | `1` | Bypass GTA IV's legacy hardware restriction checks (`-nomemrestrict` equivalent). |

### `[VRAM]`
| Key | Default | Description |
| :--- | :--- | :--- |
| `FixModernVRAM` | `1` | Fix >2 GB / >4 GB VRAM misdetection and dual-GPU/DXVK reporting via DXGI (clamped to `<= 4095 MB` for 32-bit safety). |
| `OverrideVRAM_MB` | `0` | Manual VRAM override in MB (`0` = auto-detect via DXGI; valid non-zero range: `512..4095`). |
| `MinVRAM_MB` | `2048` | Minimum VRAM floor in MB reported to the engine (valid range: `512..4095`). |
| `ExpandStreamingArenaMB` | `400` | Expand streaming memory arena from vanilla 160 MB (valid range: `0..512`; `0` = off). |

### `[Framerate]`
| Key | Default | Description |
| :--- | :--- | :--- |
| `UnlockLoadingFPS` | `1` | Uncap loading screen FPS for faster initial and save loads. |
| `FixMillisecondClocks` | `1` | Carry fractional milliseconds in `CTimer` and script timers (fixes infinite loading screens at high FPS). |
| `FixHighFPSPhysics` | `1` | Clamp physics sub-step floor to reduce high-FPS vehicle and ragdoll overshooting. |
| `FixAiAndTrafficHighFPS` | `1` | Gate NPC/traffic pathfinding stuck counters (`CPedIntelligence::ProcessStaticCounter`) to 30 Hz, fix police/enemy pinned-down decay, and fix cop radar blip speed. |
| `FixCameraHighFPS` | `1` | Fix high-FPS on-foot/vehicle camera auto-centering fighting mouse turns while running and fix crouch camera timing. |
| `CameraAutoCenterDelayMs` | `2500` | Milliseconds to suppress on-foot camera auto-centering after mouse movement (`-1` = always disabled on foot, `0` = vanilla). |
| `TargetFPS` | `0` | Main gameplay FPS limit: `0` = unlocked, `>=15` = fixed limit (`120` is a great high-FPS sweet spot for vanilla AI/traffic pacing), `<0` = active monitor refresh rate + offset (e.g. `-2` for FreeSync/G-Sync). |
| `CutsceneFPSLimit` | `60` | Automatic cutscene FPS cap (`0` = unlocked, `>=15` = cap; `60` recommended to avoid camera zoom/jitter bugs). |
| `MinigameFPSLimit` | `30` | Automatic FPS cap during framerate-sensitive minigames such as pool/bowling (`0` = unlocked, `>=15` = cap). |
| `QTECapHotkey` | `0x79` | Virtual-Key hex code to toggle a temporary QTE FPS cap while the game window is focused (`0x79` = `F10`, `0` = disabled). |
| `QTECapFPS` | `30` | FPS cap applied while the QTE hotkey toggle is active (valid range: `15..60`). |

### `[Logging]`
| Key | Default | Description |
| :--- | :--- | :--- |
| `Verbose` | `1` | `1` = log detailed hook addresses, adapter diagnostics, and state transitions; `0` = summary only. |

---

## Building from Source (32-bit x86 Required)

`GTAIV.exe` is a 32-bit executable, so `GTAIV.ModernUnlock.asi` **must** be compiled for 32-bit (`Win32` / `i686`).

### Using the PowerShell Scripts (Recommended)
`scripts\build.ps1` automatically detects either **Visual Studio / MSVC (Win32)** or **WinLibs MinGW-w64 i686** (`PATH` or WinGet installation):
```powershell
# 32-bit Release build -> build-x86\Release\GTAIV.ModernUnlock.asi
.\scripts\build.ps1 -Config Release

# Build and run offline 32-bit unit tests
.\scripts\build.ps1 -Config Release -WithTests

# Install into Steam GTA IV plugins\ folder
.\scripts\install.ps1

# Build, audit static PE imports (objdump), and create dist\GTAIV.ModernUnlock-win32.zip
.\scripts\package.ps1 -Config Release
```
*(If Windows PowerShell blocks local `.ps1` scripts under a restricted `ExecutionPolicy`, run them with `powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Config Release`.)*

### Using CMake Directly
**MinGW-w64 i686 + Ninja (with offline unit tests):**
```powershell
cmake -S . -B build-x86-mingw -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ `
  -DBUILD_TESTS=ON
cmake --build build-x86-mingw
ctest --test-dir build-x86-mingw --output-on-failure
```

**Visual Studio / MSVC Win32:**
```powershell
cmake -S . -B build-x86 -A Win32
cmake --build build-x86 --config Release
```

---

## Troubleshooting

- **Where is `GTAIV.ModernUnlock.log`?**
  - Primary location: `<GTAIV>\plugins\GTAIV.ModernUnlock.log` (alongside `GTAIV.ModernUnlock.asi`).
  - Read-only directory fallback: If GTA IV is installed in a protected folder (e.g., `Program Files (x86)`) without write permission, the logger automatically falls back to:
    1. `%LOCALAPPDATA%\GTAIV.ModernUnlock\GTAIV.ModernUnlock.log`
    2. `%TEMP%\GTAIV.ModernUnlock.log`
- **No log file is created at all**:
  - Verify `dinput8.dll` (32-bit Ultimate ASI Loader) is in the same folder as `GTAIV.exe`, not inside `plugins\`.
  - Make sure you downloaded the **Win32 (x86)** ASI loader, not the 64-bit (`x64`) version.
- **Game fails to launch or crashes immediately after adding DXVK**:
  - Confirm you copied **`x32\d3d9.dll`** from the DXVK archive, not `x64\d3d9.dll`.
  - Ensure your GPU drivers support Vulkan 1.3 (or remove `d3d9.dll` to test native DirectX 9).
- **Cannot complete scripted QTEs at high FPS (e.g., *Out of Commission* helicopter climb)**:
  - Press **`F10`** while GTA IV is focused to toggle the 30 FPS cap (`QTECapFPS=30`), complete the QTE, and press **`F10`** again to restore your normal FPS limit.
- **Traffic jams, dense crowds, or aggressive police spawns at very high FPS**:
  - In **Options → Graphics**, keep **Vehicle Density** around **`33`–`50`** (setting it to `100` spawns ~3× console traffic and naturally gridlocks Liberty City's intersections).
  - If running uncapped at 200+ FPS still causes aggressive world-tick/dispatch pacing, try setting `TargetFPS=120` (or `TargetFPS=60`) in `GTAIV.ModernUnlock.ini`.
- **Compatibility with other ASI mods (e.g., FusionFix)**:
  - Do not run two mods that hook the exact same engine sites simultaneously (`GetAvailableVideoMemory`, `CPhysics::Update`, `Present`, `CTimer::Update`). Disable overlapping features in `GTAIV.ModernUnlock.ini` if combining plugins.

---

## Credits & Acknowledgements

- Engine reverse-engineering insights and Complete Edition pattern research draw on the broader GTA IV modding community, including [ThirteenAG's GTAIV.EFLC.FusionFix](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix).
- ASI loading via [ThirteenAG's Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).
- DirectX 9 → Vulkan translation via [doitsujin's DXVK](https://github.com/doitsujin/dxvk).

---

## License

Released under the [MIT License](LICENSE).
