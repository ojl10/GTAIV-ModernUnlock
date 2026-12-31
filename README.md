# GTAIV.ModernUnlock

A mod for **Grand Theft Auto IV: The Complete Edition** (Steam 1.2.0.59) that makes the game run properly at high frame rates on modern PCs, and that **tells you in plain language why it crashed or stuttered**.

It is a single 32-bit ASI plugin without extra files to install. Everything can be switched off in one settings file.

## What it does

### The flight recorder
Like the black box of a plane, it keeps the last minutes of play on disk: frame times, stutters, free memory, loading screens and the running mission. The recording survives crashes and freezes. The next time you start the game, it becomes a report:

`plugins\GTAIV.ModernUnlock\Last session report.html`

The report says what most likely happened ("The game crashed because it ran out of memory", "…inside the mod SomeTrainer.asi"), what to try, and what caused the stutters: disk, graphics card, memory or the game itself. Everything stays on your PC.

### Smart FPS caps
- **Missions**: some missions break at high FPS. The mod reads which mission script is running and caps the frame rate only then. The final missions are set up already, and you can add others by name.
- **Cutscenes, minigames and background**: separate caps for each, or none.
- **F10** lifts an automatic cap, or puts a 30 FPS cap on when there is none.

### High-FPS fixes
Much of the game is tied to 30 FPS. These parts run at the right speed at any frame rate, up to the engine's own ceiling of 300 FPS:
- Endless loading screens, script timers and traffic jams, police and cover behaviour
- Physics steps, on-foot camera, camera shake, bonnet camera, aim and melee zoom
- Helicopter rotors and damage, boats and water, drunk driving
- Ladders, objects moved by missions, radar zoom and loading screen animations

### Memory and stability
- Reports modern graphics cards correctly to the game, including cards with more than 4 GB and laptops with two graphics chips.
- Watches the 4 GB the game can use and streams less data before it runs out, then more again when there is room.
- Borderless window, so Alt-Tab does not crash the game.
- Crash details in the log, plus a small `.dmp` file for developers. Earlier logs are kept.

### Overlay and live settings
**F11** shows FPS, the slowest 1%, frame time graph, memory left and the active cap. Most settings take effect a second or two after you save the settings file, while the game is running.

### Works next to FusionFix
If [FusionFix](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix) is installed, the mod switches to **companion mode**: FusionFix does all the game fixes, and this mod adds only the flight recorder, crash reports, overlay and smart caps.

## Installation

You need Windows 10 or 11 and the Steam Complete Edition. The mod looks for code patterns rather than fixed addresses, so 1.2.0.32 and 1.2.0.43 may work too, but only 1.2.0.59 is checked.

1. Extract `GTAIV.ModernUnlock-win32.zip` to any folder.
2. Double-click **`Install.bat`**. It finds the game, copies the mod and keeps your settings when you update.
3. It offers to download two things from GitHub if they are missing. Versions are fixed and each file's SHA-256 is checked before it is installed:
   - [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) 10.1.4 (needed; loads the mod)
   - [DXVK](https://github.com/doitsujin/dxvk) 3.2.1 (recommended; runs the game on Vulkan)
4. Start the game from Steam. In Options → Graphics, turn VSync off.

To remove it, double-click **`Uninstall.bat`**.

<details>
<summary>Installing by hand</summary>

1. Put the **32-bit** `dinput8.dll` of Ultimate ASI Loader next to `GTAIV.exe`.
2. Optional: put `x32\d3d9.dll` from DXVK next to `GTAIV.exe`.
3. Copy the `plugins` folder from the zip next to `GTAIV.exe`.

`GTAIV.exe` is a 32-bit program, so the x64 versions of these files do not work.
</details>

## Settings

All settings are in `plugins\GTAIV.ModernUnlock.ini`, each with an explanation. The ones people change most:

| Setting | Default | Meaning |
| :--- | :--- | :--- |
| `TargetFPS` | `0` | FPS limit. `0` = up to 300, `120` = fixed, `-3` = refresh rate minus 3 (for G-Sync/FreeSync) |
| `CutsceneFPSLimit` | `60` | FPS cap in cutscenes, `0` = none |
| `[MissionCaps]` | `fin* = 30` | FPS caps by mission script name. The overlay and the log show the names |
| `ExpandStreamingArenaMB` | `400` | Streaming pool. Bigger means less pop-in but **leaves less of the game's 4 GB for everything else**, whatever RAM you have. Try `256` with big texture mods or if reports mention memory |
| `AdaptiveStreaming` | `1` | Stream less when memory gets short |
| `ShowOverlay` | `0` | Show the overlay from the start |
| `Report` | `2` | When to write a session report: `0` never, `1` after a crash or freeze, `2` always |
| `FusionFixCompanion` | `auto` | Companion mode: `auto`, `0` = off, `1` = on |

## Troubleshooting

- **No log file at all**: `dinput8.dll` must be the 32-bit version and lie next to `GTAIV.exe`, not in `plugins`.
- **No start after adding DXVK**: use `x32\d3d9.dll`. DXVK needs a driver with Vulkan 1.3; delete `d3d9.dll` to go back to DirectX 9.
- **Where are my files?** Next to the mod in `plugins`. If that folder is write-protected, they are in `%LOCALAPPDATA%\GTAIV.ModernUnlock\`.
- **Something behaves oddly at high FPS**: press F10 to cap at 30 FPS. If that helps, note the mission name from the overlay and add it to `[MissionCaps]`.
- **Traffic still jams**: set Vehicle Density to 33–50. At 100 there is about three times the traffic of the console version.

## What is not certain

- Causes in the report are judged from the recording. They are likely, not proven.
- The cap for the final missions uses the name pattern `fin*`, which is inferred: the game's scripts are encrypted. Check the name in the overlay if the cap does not come on.
- Physics (`FixHighFPSPhysics`) is an approximation. Above about 75 FPS the game's smallest physics step is limited, so some vehicle handling still differs slightly from 30 FPS.

## Building

The game is 32-bit, so the mod must be too. `scripts\build.ps1` finds Visual Studio or a 32-bit MinGW-w64 ([WinLibs](https://winlibs.com/)). Releases are built and tested with MinGW-w64.

```powershell
.\scripts\build.ps1 -WithTests                               # build and run the tests
.\scripts\build.ps1 -WithTests -GameExe "<path>\GTAIV.exe"   # also check the patches against the real game code
.\scripts\package.ps1                                        # build the release zip in dist\
```

The tests never start the game. `ExeTests` maps `GTAIV.exe` twice, patches one copy and runs each patched piece of code in both: at 30 FPS the results must be equal, and at higher rates they must add up to the same per second. `GTAIV.ModernUnlock.Preview.exe <folder>` draws the overlay and writes sample reports.

## Credits and licence

**Licence: [GPL-3.0](LICENSE).** If you pass on the mod or a changed version, you must offer the source code under the same licence. Source code: https://github.com/ojl10/GTAIV-ModernUnlock

Large parts build on **[GTAIV.EFLC.FusionFix](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix)** by ThirteenAG and its contributors (GPL-3.0). Code patterns, engine structures and the approach of these features come from there: video memory and streaming budget, frame limiter and clock fixes, and most high-FPS fixes. Versions of this mod before 0.2.0 were wrongly labelled as MIT.

Also used, but not included: [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) by ThirteenAG and [DXVK](https://github.com/doitsujin/dxvk) by Philip Rebohle and contributors.

This is a fan project and is not affiliated with Rockstar Games or Take-Two.
