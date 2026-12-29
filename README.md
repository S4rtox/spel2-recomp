# `spel2-recomp`

A clean-room, native, 1:1 **Bring-Your-Own-Legal-Copy** static recompiler and native runtime builder for the Windows Steam build of *Spelunky 2* (`Spel2.exe`), targeting **desktop Linux** and **Android ARM64**.

> [!NOTE]
> **DISCLAIMER**
> 
> This is a fully AI Slop project(as per the disclaimer below)(wouldnt be surprised if most arent). It does run well in my devices, and doesnt seem to be too expensive to run, but I cannot say that I made or even fully understand how the code functions, I did guide it through with some references from other ports, made the overall plan of implementation, and tested and went through the whole cycle of the trial and error in my phone, but thats as much as I did, not proud of it but it functions, is performant, and I just wanted to play spelunky in my non-snapdragon device without going to the hurdle of researching for emulators that dont blow up my phone given the lack of good drivers, but havent really tried them either.
> 
> I wasnt planning on making it public but a friend convinced me to it. Also yeah some parts of the readme are AI assisted(I aint writing all that explanation). Probably will go through the roadmap I decided IF I actually plan to use the features added (like modding).

> [!IMPORTANT]
> **Builder Only — Zero Game or Proprietary Bytes:** This repository contains **no** game executables, assets, shaders, lifted C++ code, compiled APKs/libraries, or FMOD SDK binaries. You must supply your own legal Steam copy of *Spelunky 2* and download the official FMOD Engine Android ARM64 SDK from `fmod.com`. All lifting, shader precompilation, cross-compilation, and packaging run locally inside Docker.

## Screenshots / Images

| Title Screen | Character Select |
| :---: | :---: |
| ![Title Screen](images/Title%20Screen.jpg) | ![Character Select](images/Character%20Select.jpg) |

| Camp | Gameplay |
| :---: | :---: |
| ![Camp](images/Camp.jpg) | ![Gameplay](images/Gameplay.jpg) |

| Death Screen | Touch Layout Editor |
| :---: | :---: |
| ![Death Screen](images/DeathScreen.jpg) | ![Touch Layout Editor](images/Layout%20Editor.jpg) |

## Performance

> [!NOTE]
> **Why high resolution & High Visual Effects are heavy on mobile(AI explanations):** *Spelunky 2* renders through a multi-pass D3D11 lighting, glow, bloom, and liquid pipeline. Raising **Visual Effects** from **Low** to **High** in heavy biomes (such as Volcana or Tide Pool) jumps the per-frame render-target count from `~11–16` passes (`5` clears) up to **`42` render-target switches (`9` clears)** per frame. At full native phone resolutions (e.g., `2756×1268`, ~3.5 MP), pixel fillrate and tile-memory bandwidth scale quadratically across all of those passes — even with AFBC, `ImmConstBuf` UBO promotion, flush batching, and automatic `DiscardView`. Because of this, **Low Visual Effects** (`<vfx>0</vfx>`) and **720p Native Aspect** are set as the Android first-launch defaults for smooth high-FPS play out of the box.

> [!WARNING]
> **Hardware Testing Disclaimer:** These benchmarks were measured **only on the hardware currently owned by me** (POCO X8 Pro, POCO F3, and an RTX 4070 Mobile Linux laptop). No other phones have been tested yet, so performance, thermals, and Vulkan driver behavior on other SoCs/GPUs may vary.

Measured with the optimizations documented(AI MADE) in [docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md):

| Platform | GPU / Driver | Resolution / Preset | Performance |
| --- | --- | --- | --- |
| Desktop Linux | RTX 4070 Mobile | Native (Camp / Volcana / Dwelling) | **143.9 FPS** (`6.95 ms`) |
| POCO X8 Pro | Dimensity 8500-Ultra / Mali-G720 MC8 (`49.1.0`, Vulkan `1.3.278`) | `1564×720` Low / High | **219 FPS** / **132–134 FPS** (`120 Hz` VSync lock) |
| POCO X8 Pro | Dimensity 8500-Ultra / Mali-G720 MC8 (`49.1.0`, Vulkan `1.3.278`) | Native `2756×1268` Low / High (Volcana) | **120.6 FPS** / **73–82 FPS** (`disc=27`, `submits=2.0`) |
| POCO F3 | Snapdragon 870 / Adreno 650 (stock `512.502.0`, Vulkan `1.1.128`) | `720p` Low / Native Low / Native High | **121 FPS** / **~90 FPS** / **~60 FPS** |

**All test run with VSync ON - So Max fps was locked at 120(without vsync reached 220fps on dweling). Was stable in all tests (No fps drops)**. First run might have small stutters to shader precomp, doesnt happen afterward.

All Mali-specific DXVK overrides and optimization (AFBC mutable-format drop, auto `DiscardView`, barrier/float flags, `useRawSsbo`) are strictly vendor-gated to Arm Mali (`vendorID == 0x13B5`) so non-Mali GPUs (such as Qualcomm Adreno) run conformant Vulkan paths without crashes or flickering.

## Recommended Settings(based on my own runs)

### In-Game Settings
- **Visual Effects:** **`Low`** (default on Android first launch) for locked 120 FPS across most devices. **`Normal`** or **`High`** runs smoothly at `720p` on flagship SoCs (e.g., 132–134 FPS on POCO X8 Pro) or at native resolution on high-end GPUs (`73–82 FPS` in Volcana High on POCO X8 Pro).
- **VSync:** **`On`** for steady refresh lock and lower thermals/battery draw, or **`Off`** for minimum latency / uncapped benchmarking.
- **Bright Flashes / Screen Shake:** User preference.

### Android Settings (`⚙` button or Back gesture)
- **Default Render Resolution:** **`720p Native Aspect`** (default — crisp full-width scaling with maximum GPU headroom) or **`Full Native Resolution`** for sharper UI on high-end devices.
- **VSync Override:** **`Game Default`** (lets the in-game toggle control FIFO vs. tear-free Mailbox), `Force On (FIFO)`, or `Force Off (Tear-Free)`.
- **Touch Controls:** **`Auto (Hide with Controller)`** with **`Floating`** joystick mode.
- **Performance Overlay:** **`Off`** during normal play; **`Basic FPS`** or **`Verbose Stats`** when profiling.
- **Debug Logging:** **`Off`** by default (zero background logcat/pipe overhead unless built with `--debug` or enabled for bug reports).

## Prerequisites (What You Need)

You don't need to know how to code — everything runs inside Docker containers so you don't install compilers, Android Studio, or SDKs on your PC. Here is the full checklist:

- **A Linux or Windows 10/11 PC** with **~15 GB free disk space** (the build runs once on your PC, then you install the APK on your phone).
- **Git** — used to download this repo properly. *(Important: use `git clone --recursive`, **do not** use GitHub's "Download ZIP" button, because the ZIP skips the required `third_party/SwARc` submodule.)*
- **Docker** (on Linux) or **Docker Desktop** (on Windows, with WSL 2 enabled) — includes Docker Compose v2 and handles all build tools automatically.
- **Your legal Steam copy of *Spelunky 2*** (`Spel2.exe`). To find it in Steam: *Right-click **Spelunky 2** → **Manage** → **Browse local files***. (The SHA-256 is checked against [metadata/supported_builds.json](metadata/supported_builds.json).)
- **FMOD Engine Android SDK (`2.02.xx`, `.tar.gz`)** — free download for sound/music. Create a free account at [fmod.com/download](https://www.fmod.com/download) → **FMOD Engine** → pick a **`2.02.xx`** version → download the **Android** `.tar.gz` archive (e.g., `fmodstudioapi20236android.tar.gz`). *(Optional: you can skip this and build silently with `--no-fmod` / `-NoFmod`.)*
- **An Android phone:** Android 10+ (API 29+), 64-bit `arm64-v8a`, Vulkan 1.1+. Built APKs are **non-debuggable release builds** with full **16 KB page-size support** for Android 15/16.
- **`adb`** *(optional)* — only needed if you prefer installing over USB from a terminal instead of copying the APK file directly to your phone.

## Quick Start — Android APK

### Linux (Step by Step)

1. **Install Git & Docker** (with Docker Compose v2) using your distro's package manager, and make sure Docker is running (`docker info` should succeed without permission errors).
2. **Find your files:**
   - Note your *Spelunky 2* Steam folder (usually `~/.local/share/Steam/steamapps/common/Spelunky 2`).
   - Download the **FMOD Engine Android `2.02.xx` `.tar.gz`** from [fmod.com/download](https://www.fmod.com/download) (for example into `~/Downloads/`).
3. **Download this repo (including submodules)** in a terminal:
   ```bash
   git clone --recursive https://github.com/S4rtox/spel2-recomp.git
   cd spel2-recomp
   ```
4. **Build the APK** (replace the two paths below if yours are different; the **first build takes ~15–25 minutes** while Docker downloads and compiles the toolchain, later builds are much faster):
   ```bash
   ./scripts/build-android.sh \
     --game-dir "$HOME/.local/share/Steam/steamapps/common/Spelunky 2" \
     --fmod-sdk "$HOME/Downloads/fmodstudioapi20236android.tar.gz" \
     --out build/spel2-android.apk
   ```
   > [!TIP]
   > Add `--bundle-exe` if you want `Spel2.exe` embedded directly inside the APK (~620 MB all-in-one, no separate import step on your phone).

5. **Install on your phone:**
   - **Option A — Easiest (no ADB required):**
     1. Connect your phone by USB and copy `build/spel2-android.apk` to your phone (and also copy `Spel2.exe` if you did *not* pass `--bundle-exe`).
     2. Open your phone's **Files** app and tap `spel2-android.apk` to install (allow "Install unknown apps" if prompted).
     3. Open **Spelunky 2 (Recomp)** and tap **Import Spel2.exe** to pick your copy *(skipped automatically if you used `--bundle-exe`)*.
   - **Option B — Using ADB:**
     ```bash
     adb install --user 0 -r build/spel2-android.apk

     # Only if you did NOT use --bundle-exe (you can also use the in-app picker instead):
     adb shell mkdir -p /sdcard/Android/data/com.spel2recomp.app/files
     adb push "$HOME/.local/share/Steam/steamapps/common/Spelunky 2/Spel2.exe" /sdcard/Android/data/com.spel2recomp.app/files/Spel2.exe

     adb shell am start -n com.spel2recomp.app/.LauncherActivity
     ```

**Available Linux flags:**
- `--bundle-exe` embeds `Spel2.exe` directly into APK assets (large APK, skips separate import).
- `--debug` builds a debuggable APK with default logging and `[profile]` output to `adb logcat` (off by default).
- `--no-fmod` builds without FMOD libraries (silent fallback).
- `--skip-build-images` skips checking/building missing Docker images.
- `--allow-unknown-build` proceeds even if `Spel2.exe` SHA-256 differs from `metadata/supported_builds.json`.

---

### Windows (PowerShell / CMD — Step by Step)
> [!NOTE]
> I built it in linux, idk if this fully works, should work tho

1. **Install the two tools:**
   - **Git for Windows** ([git-scm.com/download/win](https://git-scm.com/download/win)) — default installer options are fine.
   - **Docker Desktop for Windows** ([docker.com/products/docker-desktop](https://www.docker.com/products/docker-desktop/)) — keep **Use WSL 2** checked. After installing, **open Docker Desktop and wait until it says "Engine running"**.
2. **Find your files:**
   - In Steam: *Right-click **Spelunky 2** → **Manage** → **Browse local files*** and note the folder path (usually `C:\Program Files (x86)\Steam\steamapps\common\Spelunky 2`).
   - Download the **FMOD Engine Android `2.02.xx` `.tar.gz`** from [fmod.com/download](https://www.fmod.com/download) (usually saves to your `Downloads` folder).
3. **Open PowerShell** (press the Windows key, type `PowerShell`, hit Enter) and download the repo with submodules:
   ```powershell
   git clone --recursive https://github.com/S4rtox/spel2-recomp.git
   cd spel2-recomp
   ```
4. **Build the APK** (replace the two paths below if yours are different; **first build takes ~15–25 minutes**):
   ```powershell
   .\scripts\build-android.cmd `
     -GameDir "C:\Program Files (x86)\Steam\steamapps\common\Spelunky 2" `
     -FmodSdk "$env:USERPROFILE\Downloads\fmodstudioapi20236android.tar.gz" `
     -Out "build\spel2-android.apk"
   ```
   *(Works in both PowerShell and Command Prompt without changing execution policy. You can also run `.\scripts\build-android.ps1` directly.)*
   > [!TIP]
   > Add `-BundleExe` to embed `Spel2.exe` directly inside the APK (~620 MB all-in-one, no separate import step on your phone).

5. **Install on your phone:**
   - **Option A — Easiest (no ADB required):**
     1. Connect your phone by USB and copy `build\spel2-android.apk` to your phone (plus `Spel2.exe` if you did *not* pass `-BundleExe`).
     2. Open your phone's **Files** app and tap `spel2-android.apk` to install (allow "Install unknown apps" if prompted).
     3. Open **Spelunky 2 (Recomp)** and tap **Import Spel2.exe** *(skipped automatically if you used `-BundleExe`)*.
   - **Option B — Using ADB:**
     ```powershell
     adb install --user 0 -r build\spel2-android.apk

     # Only if you did NOT use -BundleExe:
     adb shell mkdir -p /sdcard/Android/data/com.spel2recomp.app/files
     adb push "C:\Program Files (x86)\Steam\steamapps\common\Spelunky 2\Spel2.exe" /sdcard/Android/data/com.spel2recomp.app/files/Spel2.exe

     adb shell am start -n com.spel2recomp.app/.LauncherActivity
     ```

**Available Windows flags:** `-BundleExe`, `-DebugBuild`, `-NoFmod`, `-SkipBuildImages`, `-AllowUnknownBuild`. For direct container commands on Windows, use `.\scripts\dk.ps1 <dev|ghidra|android> <cmd...>`. A `.gitattributes` file keeps LF line endings for all scripts, patches, and sources executed inside the Linux Docker containers.

## Quick Start — Desktop Linux

Place `fmodstudioapi20236linux.tar.gz` in the repo root (optional for silent smoke checks), then:

```bash
./scripts/run-linux.sh
```

To run the clean-room smoke test suite (lifts, precompiles `dxbc_cache.bin`, boots 5 headless frames via `dxvk-native` + Lavapipe with `198/198` cache hits, runs 56 SwARc CTests):

```bash
./scripts/dk dev ./scripts/smoke.sh
```

## Android Controls & Native Settings

Open the native Android settings sheet anytime via the top-right carved-stone **`⚙`** medallion, the system **Back** gesture/button, or the **Settings** button in `LauncherActivity`:

- **Touch Overlay:** `Auto (Hide with Controller)` / `Always On` / `Always Off` — hardware-accelerated Android `View` with zero extra GPU draw calls and `View.GONE` when hidden.
  - Default controls: **Floating** (or Fixed) virtual joystick, `A` (Jump), `X` (Whip), `B` (Bomb), `Y` (Rope), `LB` (Run), `RB` (Door), `Journal` (Back), `Pause` (Start), plus optional `LT`, `RT`, and D-Pad buttons available in the editor.
  - Live **Opacity** (`15%–100%`), **Scale** (`60%–150%`), **Icon Theme**, **Joystick Mode**, and **Haptics**.
  - **Independent per-button layout editor:** drag any control separately, resize via toolbar `−`/`+` or two-finger pinch, **Dup**licate buttons, **+ Add** extra controls, **Toggle** hold/latch mode, **Del**ete, or **Reset Layout**.
- **Controller:** Automatic physical-controller detection (filters phantom Android sensor/touch joysticks), live radial **Stick Deadzone** slider (`0%–50%`), and physical keyboard `Esc` / fallback Back routing directly to SDL as Escape (`CelesteAndroid` fix).
- **Display & VSync:**
  - Fullscreen is **locked** on Android so in-game fullscreen toggles never shrink or churn the surface; resolution switching works normally.
  - Live **VSync** override: `Game Default` / `Force On (FIFO)` / `Force Off (Tear-Free)` (applies next frame, no restart needed).
  - **Display Cutout / Safe Area:** `Edge-to-Edge` or `Safe Area (Avoid Notch)`.
  - **Default Render Resolution:** `720p Native Aspect` (default) or `Full Native Resolution` (applies next launch).
  - First-launch Android `local.cfg` is seeded with **Low Visual Effects** (`<vfx>0</vfx>`) without overwriting existing user configs.
- **Performance & Diagnostics:** Live **Performance Overlay** (`Off` / `Basic FPS` / `Verbose Stats`) rendered at 2 Hz in the top-left corner, and **Debug Logging** toggle (next launch; off unless built with `--debug`).
- **Launcher Icon:** Clean-room build-time adaptive launcher icon extracted from your own `Spel2.exe` during APK assembly.
- **Save Data:** SAF **Export Save** / **Import Save** (`savegame.sav`, automatic `.bak` backup on import). Android cloud-backup rules preserve saves while excluding `game/`, `dxbc_cache.bin`, DXVK caches, and crash dumps.

## Custom Touch Control Textures

Choose the overlay icon style under `⚙` → **Icon Theme**:
- **Game Sprites (BYOC):** Thematic carved-stone & brushed-gold medallions using icons extracted locally at build time from your own `Spel2.exe`.
- **Temple Gold Vector:** Built-in vector glyphs only.
- **Custom Skin Folder:** Loads your own transparent PNG icons and optional button/joystick textures.

### How to Install a Custom Skin

1. **In-app folder picker:** Open `⚙` → **Import Skin Folder** (Android SAF picker), select the folder containing your `.png` files, and set **Icon Theme** to **Custom Skin Folder**. Use **Clear Imported Skin** to remove internally imported PNGs.
2. **Direct drop-in (ADB / file manager):** Copy `.png` files directly to:
   ```text
   /sdcard/Android/data/com.spel2recomp.app/files/touch_skin/
   ```
   Files in this external folder take precedence over internally imported skins.

### Supported PNG Filenames

All filenames are **case-insensitive** transparent RGBA `.png` files (max **4 MiB** each; recommended **`128×128`** or **`256×256`** square). Partial skins are supported: any missing file falls back cleanly to **Game Sprites (BYOC)** → **Temple Gold Vector**.

| Role | Primary Filename | Accepted Alias |
| --- | --- | --- |
| Jump (`A`) | `jump.png` | `a.png` |
| Whip (`X`) | `whip.png` | `x.png` |
| Bomb (`B`) | `bomb.png` | `b.png` |
| Rope (`Y`) | `rope.png` | `y.png` |
| Run (`LB`) | `run.png` | `lb.png` |
| Door (`RB`) | `door.png` | `rb.png` |
| Journal (`Back`) | `journal.png` | `back.png` |
| Pause (`Start`) | `pause.png` | `start.png` |
| Left / Right Trigger | `lt.png`, `rt.png` | — |
| D-Pad directions | `up.png`, `down.png`, `left.png`, `right.png` | `dpad_up.png`, `dpad_down.png`, `dpad_left.png`, `dpad_right.png` |
| Settings gear | `settings.png` | `gear.png` |
| Optional button frame | `bg_normal.png`, `bg_pressed.png` | `frame.png`, `frame_pressed.png` |
| Optional joystick art | `stick_base.png`, `stick_knob.png` | — |

## Limitations

- **No online functionality:** `steam_api64.dll` and `discord_game_sdk.dll` are clean-room offline stubs — there is no online co-op/Arena, no Daily Challenge submission, no Steam leaderboards/achievements, and no Steam Cloud save sync. *(Offline local multiplayer with up to 4 physical controllers is supported; note that virtual touch controls share slot 0 / Player 1.)*
- **Pinned Windows Steam build:** Tested and pinned against the DRM-free 64-bit Windows Steam `Spel2.exe` listed in [metadata/supported_builds.json](metadata/supported_builds.json). `--allow-unknown-build` bypasses the SHA-256 check, though other versions may differ in addresses or indirect-call targets.
- **No mod loader runtime yet:** Stock `Spel2.exe` data only (Modlunky/Playlunky DLL and asset mods are not yet supported; custom touch skins work independently).
- **Build & device requirements:** Building requires a Linux or Windows host with Docker (Docker Desktop on Windows); Android requires `arm64-v8a`, Android 10+ (API 29+), and Vulkan 1.1+. First visit to new biomes/effects may briefly compile Vulkan pipelines until DXVK's on-device shader cache warms up.
- **Local saves only:** Saves remain on-device. Use the built-in **Export Save** / **Import Save** controls to back up or transfer `savegame.sav`.

## Roadmap

### Planned / Exploring
- Native in-game settings integration for the control overlay and port options
- Modlunky / mod support
- Steam save sync support
- Daily Challenge online support & score submission *(uncertain / may not be feasible)*

### Less Likely / Stretch
- iOS build
- Online multiplayer support

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Subsystem boundaries, reused upstream projects, dual graphics backend strategy, and optional post-M7 JIT path.
- [docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md) — Full catalog of general, ARM64, and Mali/Adreno optimizations and runtime environment toggles.
- [docs/MILESTONES.md](docs/MILESTONES.md) — M0–M7 phases, exit gates, and checkpoint tags.
- [docs/STATE.md](docs/STATE.md) — Current milestone status and settled facts.

## Repository Checks

```bash
python3 scripts/check_clean_room.py
```

All tracked files are scanned to enforce zero game bytes, lifted outputs, or proprietary SDK artifacts.

## Attributions

### Core Engines, Libraries & Tooling
- [`JTM-rootstorm/SwARc`](https://github.com/JTM-rootstorm/SwARc) (**MIT**) — PE64 x86-64 static lifter, runtime, and base Win32/UCRT HLE (incorporating Zydis [**MIT**], Berkeley SoftFloat [**BSD-3-Clause**], and CORE-MATH [**MIT**]).
- [`doitsujin/dxvk`](https://github.com/doitsujin/dxvk) (`dxvk-native` 1.9.2b, **zlib/libpng**) — Direct3D 11 to Vulkan translation layer.
- [`libsdl-org/SDL`](https://github.com/libsdl-org/SDL) (SDL3, **zlib**) — Windowing, input, and Android `SDLActivity` glue.
- [`vkd3d-shader`](https://gitlab.winehq.org/wine/vkd3d) (**LGPL-2.1**, dynamically linked host build-time tool only) — Offline HLSL → DXBC shader precompilation.
- [Ghidra](https://github.com/NationalSecurityAgency/ghidra) (**Apache-2.0**) and [Frida](https://frida.re/) — Clean-room M1 symbol audit and M2 indirect-call target discovery.
- [FMOD Engine](https://www.fmod.com/) (Firelight Technologies, **proprietary**) — User-supplied BYOC audio runtime loaded dynamically via `dlopen`.

### Community RE & Porting References
- [`spelunky-fyi/modlunky2`](https://github.com/spelunky-fyi/modlunky2), [`spelunky-fyi/overlunky`](https://github.com/spelunky-fyi/overlunky), [`spelunky-fyi/Playlunky`](https://github.com/spelunky-fyi/Playlunky) — *Spelunky 2* container, shader, and struct community research.
- [`GabrielGabriel197/Spelunky2-Android-Patch`](https://github.com/GabrielGabriel197/Spelunky2-Android-Patch) & [`jevonlipsey/spelunky2-43aspect`](https://github.com/jevonlipsey/spelunky2-43aspect) — Android 39-bit VA, FMOD bus, duplicate pad, and aspect-ratio research.
- [`BelmanteGu/CelesteAndroid`](https://github.com/BelmanteGu/CelesteAndroid) — SDL3 NDK r27 cross-compile, `org.fmod.FMOD.init`, two-process `:game` lifecycle, landscape/Esc fixes, and touch/save UX patterns.
- [`zwaetschge/pizza-tower-android`](https://github.com/zwaetschge/pizza-tower-android) & [`brayan6264/dxvk-mali-android`](https://github.com/brayan6264/dxvk-mali-android) — Android `dxvk-native` 1.9.2b and Arm Mali Vulkan workarounds.
- [`espi0207/mewdroid-duo`](https://github.com/espi0207/mewdroid-duo) & [`sp00nznet/pcrecomp`](https://github.com/sp00nznet/pcrecomp) — MSVC x64 symbol discovery, clean-room Docker/NDK packaging, and optional JIT reference.
- [`paulstraw/mina4mac`](https://github.com/paulstraw/mina4mac) & [`zhouwuqi/noitadroid`](https://github.com/zhouwuqi/noitadroid) — BYOC clean-room architecture and SHA-256 pinning inspiration.

### Original Game
- *Spelunky 2* is created and owned by **Mossmouth** and **BlitWorks** (Derek Yu, Eirik Suhrke, Andy Hull, and team).

## AI Disclosure

This project's clean-room builder scripts, HLE runtime, lifter and DXVK patches, Android overlay/settings UI, and documentation were developed with substantial assistance from AI coding agents, directed, profiled, debugged, and verified on real desktop Linux and Android hardware by me.

## Legality & Clean-Room Policy

- `spel2-recomp` is an unofficial community preservation and porting builder. It is not affiliated with, sponsored by, or endorsed by Mossmouth, BlitWorks, Valve, or Firelight Technologies.
- No game executables, extracted assets, shaders, lifted C++ code, compiled APKs, or FMOD SDK binaries are hosted or redistributed in this repository (enforced automatically by `scripts/check_clean_room.py` in pre-commit and CI).
- Users must supply their own legally purchased DRM-free Steam copy of *Spelunky 2* and download the FMOD Engine SDK directly from `fmod.com` under Firelight Technologies' terms.
- Any APK or native build you generate containing user-supplied game data or FMOD libraries is strictly for personal use on your own devices and must not be redistributed.

## License

The clean-room source code in this repository is licensed under the **MIT License** — see [LICENSE](LICENSE) for full terms.

Third-party open-source dependencies remain under their respective licenses (MIT, BSD-3-Clause, zlib/libpng, Apache-2.0; host build-time `libvkd3d-shader` is LGPL-2.1 dynamically linked and is not bundled into Android APKs). Proprietary third-party inputs (*Spelunky 2* and FMOD Engine) are **not** covered by this license.
