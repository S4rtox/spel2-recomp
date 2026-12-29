# `spel2-recomp`

A clean-room, **Bring-Your-Own-Copy** static recompiler and native runtime builder for the DRM-free 64-bit Windows Steam build of *Spelunky 2* (`Spel2.exe`), targeting **desktop Linux** and **Android ARM64**.

> [!IMPORTANT]
> **Builder Only — Zero Game or Proprietary Bytes:** This repository contains **no** game executables, assets, shaders, lifted C++ code, compiled APKs/libraries, or FMOD SDK binaries. You must supply your own legal Steam copy of *Spelunky 2* and download the official FMOD Engine Android ARM64 SDK from `fmod.com`. All lifting, shader precompilation, cross-compilation, and packaging run locally inside Docker.

## Validated Hardware & Performance

Measured with the optimizations documented in [docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md):

| Platform | GPU / Driver | Resolution / Preset | Performance |
| --- | --- | --- | --- |
| Desktop Linux | RTX 4070 Mobile | Native (Camp / Volcana / Dwelling) | **143.9 FPS** (`6.95 ms`) |
| POCO X8 Pro | Dimensity 8500-Ultra / Mali-G720 MC8 (`49.1.0`, Vulkan `1.3.278`) | `1564×720` Low / High | **219 FPS** / **132–134 FPS** (`120 Hz` VSync lock) |
| POCO X8 Pro | Dimensity 8500-Ultra / Mali-G720 MC8 (`49.1.0`, Vulkan `1.3.278`) | Native `2756×1268` Low / High (Volcana) | **120.6 FPS** / **73–82 FPS** (`disc=27`, `submits=2.0`) |
| POCO F3 | Snapdragon 870 / Adreno 650 (stock `512.502.0`, Vulkan `1.1.128`) | `720p` Low / Native Low / Native High | **121 FPS** / **~90 FPS** / **~60 FPS** |

All Mali-specific DXVK overrides (AFBC mutable-format drop, auto `DiscardView`, barrier/float flags, `useRawSsbo`) are strictly vendor-gated to Arm Mali (`vendorID == 0x13B5`) so non-Mali GPUs (such as Qualcomm Adreno) run conformant Vulkan paths without crashes or flickering.

## Prerequisites

- **Docker** (with Docker Compose v2) on Linux. No compilers, NDK, Ghidra, SDL3, or Python analysis packages are installed on the host.
- Your legal Steam copy of 64-bit Windows **`Spel2.exe`** (SHA-256 pinned in [metadata/supported_builds.json](metadata/supported_builds.json)).
- Official **FMOD Engine Android SDK** (`.tar.gz` or extracted directory) from `fmod.com` matching `2.02.xx` (optional if passing `--no-fmod` for a silent build).
- **`adb`** for installing to an Android device (API 29+, `arm64-v8a`).

## Quick Start — Android APK

Build a signed local APK in one command:

```bash
./scripts/build-android.sh \
  --game-dir "/path/to/Spelunky 2" \
  --fmod-sdk "/path/to/fmodstudioapi20236android.tar.gz" \
  --out build/spel2-android.apk
```

Flags:
- `--bundle-exe` embeds `Spel2.exe` directly into APK assets (large APK, skips separate import).
- `--no-fmod` builds without FMOD libraries (silent fallback).
- `--skip-build-images` skips checking/building missing Docker images.
- `--allow-unknown-build` proceeds even if `Spel2.exe` SHA-256 differs from `metadata/supported_builds.json`.

Install and supply `Spel2.exe`:

```bash
adb install --user 0 -r build/spel2-android.apk

# Either import Spel2.exe via the in-app picker, or push via ADB:
adb shell mkdir -p /sdcard/Android/data/com.spel2recomp.app/files
adb push "/path/to/Spelunky 2/Spel2.exe" /sdcard/Android/data/com.spel2recomp.app/files/Spel2.exe

adb shell am start -n com.spel2recomp.app/.LauncherActivity
```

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

Open the native Android settings sheet anytime via the subtle top-right **`⚙`** button, the system **Back** gesture/button, or the **Settings** button in `LauncherActivity`:

- **Touch Overlay:** `Auto (Hide with Controller)` / `Always On` / `Always Off` — hardware-accelerated Android `View` with zero extra GPU draw calls and `View.GONE` when hidden.
  - Controls: virtual 8-way D-pad/thumbstick, `A` (Jump), `X` (Whip), `B` (Bomb), `Y` (Rope), `LB` (Door), `RB` (Run), `JRNL` (Back), `PAUSE` (Start).
  - Live **Opacity** (`15%–100%`), **Scale** (`60%–150%`), **Haptics**, and interactive drag-and-drop **Edit Touch Layout** with **Reset Layout**.
- **Controller:** Live radial **Stick Deadzone** slider (`0%–50%`, smooth rescaling); physical keyboard `Esc` / fallback Back routes directly to SDL as Escape (`CelesteAndroid` fix).
- **Display & VSync:**
  - Fullscreen is **locked** on Android so in-game fullscreen toggles never shrink or churn the surface; resolution switching continues to work normally.
  - Live **VSync** override: `Game Default` / `Force On (FIFO)` / `Force Off (Tear-Free)` (applies next frame, no restart needed).
  - **Display Cutout / Safe Area:** `Edge-to-Edge` or `Safe Area (Avoid Notch)`.
  - **Default Render Resolution:** `720p Native Aspect` (default) or `Full Native Resolution` (applies next launch).
- **Save Data:** SAF **Export Save** / **Import Save** (`savegame.sav`, automatic `.bak` backup on import). Android cloud-backup rules preserve saves while excluding `game/`, `dxbc_cache.bin`, DXVK caches, and crash dumps.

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
