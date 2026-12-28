# Current State
- **Milestone:** M4 (Desktop Linux Playable Build via `dxvk-native`) — COMPLETE
- **Branch:** main
- **Last Checkpoint Tag:** `checkpoint/m4-playable-linux`
- **Last Smoke Result:** PASS (`./scripts/dk dev ./scripts/smoke.sh`: 5-frame headless D3D11 Present + 56/56 SwARc CTests in 89.24s; desktop RTX 4070 interactive playtest via `./scripts/run-linux.sh --profile` locked at 143.9 FPS across Menus, Camp, Dwelling, Volcana, Olmec, Tide Pool, Ice Caves with `sim ~2.3ms`, `d3d_bridge ~1.1–1.5ms`, real FMOD 2.02.36 audio, keyboard/controller input, and isolated saves)
- **Last Verified Command:** `./scripts/run-linux.sh --profile` (interactive) / `./scripts/dk dev ./scripts/smoke.sh` (headless)

## Active Queue (Next 1–3 Tasks)
1. M5: Build-time DXBC shader precompilation (`src/shaders/`) for all 198 `shaders.hlsl` permutations + hash lookup in `D3DCompile` (instant startup, no runtime `libvkd3d-shader` on Android)
2. M5: Cross-compile `dxvk-native` 1.9.2b (Vulkan 1.1 + Android `ANativeWindow` WSI, ref: `pizza-tower-android`, `dxvk-mali-android`) for `arm64-v8a` inside `android` container
3. M6: Cross-compile `libspel2.so` (`arm64-v8a`) + `CelesteAndroid` SDL3/FMOD/`:game` Gradle glue + POCO X8 Pro bringup (`d3d11_sdlgpu` kept strictly as fallback)

## Settled Facts (Do Not Re-Investigate)
- Target binary: 64-bit Windows Steam `Spel2.exe` (DRM-free; 585,350,144 bytes; SHA-256 `15a31692700c3c9471d21a0c4cc5ddf74ff2aac965d7c6fff92ff75fe9636e54`; image base `0x140000000`, entry RVA `0x22d08784`)
- `.text` layout: 317-entry (~579 MiB) embedded `.assets` prefix (`0x400..0x227e72dd`, RVA `0x227e7edd`, 3 bytes `0xCC` padding) + 5.13 MiB real x86-64 code (`0x227e7ee0..0x22d089d7`); `patches/swarc/0001-lifter-manifest-text-lo.patch` clamps `.text` start via `metadata/lifter.manifest`
- Symbols & IAT: 9,797 `.pdata` primary (0 chained); 9,990 Ghidra functions (840 multi-chunk, 111 thunks); 309 resolved jump tables (684 unresolved); 51,521 `DIR64`→code relocs (3,662 unique, 0 unaligned, `.00cfg`: 3, `.tls`: 2 — 100% covered); 365 imports / 30 DLLs; 2 data exports
- FMOD linkage: **Dynamic** (`fmodstudio.dll` 18 imports, `fmod.dll` 3 imports); `Spel2.exe` requests header `0x20203`, `fmod_bridge.cpp` auto-negotiates FMOD 2.02.36 (`build/fmod_linux/`, extracted from user-supplied archive) with `FMOD_OUTPUTTYPE_NOSOUND` under dummy audio
- Asset & shader formats: **Zero BCn/DXT textures** (all 196 DDS uncompressed; frame 60 manifest confirmed 8 uncompressed DXGI formats `{10, 28, 29, 45, 49, 54, 61, 91}`, 7 single-source blend combos); single `shaders.hlsl` compiles 198 `vs_4_0`/`ps_4_0` permutations via `libvkd3d-shader` 2.1 (`D3DCompile`)
- Static lib candidates for optional `native` host replacement: `zstd` (`0xFD2FB528`), `xxHash64` (`0x9E3779B185EBCA87`), `ChaCha`/NASAM (`0x9E6C63D0676A9A99`), `CRC32` (`0xEDB88320`)
- Lifter opcodes: only 6 real unimplemented instructions (`4x vpermq`, `2x vpshufd` at `0x162D07B9C` AVX2 routine; remaining 242 undecodable + privileged opcodes are in weak-only data-as-code entries)
- Observed boot order (M3/M4): static TLS callbacks (`0x162d07710`, `0x162d07778`) → CRT `_initterm` → `WinMain` (`0x162CE02CA`) → `_set_se_translator` → `msvcp140` filebuf/locale (`std::locale::_Ptr` at `+0x08`) → `steam_api64` (AppID `418530`) → `dxgi!CreateDXGIFactory` → `d3d11!D3D11CreateDeviceAndSwapChain` (`fl=0xB000`) → `D3DCompile` (198 stages) → FMOD 2.02.36 (`Master_SUM`/`SFX`/`BGM` at `1.000`, unmuted) → `Present`
- HLE modules (`src/hle/`): `memory_39bit.{h,cpp}`, `win32_fs.cpp`, `win32_gaps.cpp`, `user32_gaps.cpp`, `ucrt_gaps.cpp`, `vcruntime_gaps.cpp` (Win64 `setjmp`/`longjmp`), `msvcp140_gaps.cpp`, `steam_stub.cpp`, `discord_stub.cpp`, `fmod_bridge.cpp`, `input_sdl3.cpp` (`XInput` + `DirectInput8` + `single_pad`), `gfx/d3d11_dxvk.cpp` (48B `GuestComHeader` lock-free unwrap, stack bind arrays, cached `Map` sizes + `shadow0`, `SPEL2_PROFILE=1`)
- SwARc patches (`patches/swarc/`): `0001` (`text_lo`), `0002` (`Dispatch` trim + `[UNIMPL]`), `0003` (static TLS callbacks), `0004` (`virtual_alloc_hint` + x64 file mapping), `0005` (`kernel32` HLE64), `0006` (`ucrt_stdio` + `ucrt_time`), `0007` (`user32`/`gdi32`/`ole32`/`dbghelp` HLE64), `0008` (`srand`), `0009` (inline `CheckAligned`/`Cvtsi2sd` + `RECOMP_FAST_FP` native SSE fast path)
- Build & launcher: `CMakeLists.txt` enables `SPEL2_FAST_FP=ON` and `SPEL2_THIN_LTO=ON` (`-O3 -flto=thin` + `ld.lld`); `./scripts/run-linux.sh` launches interactively with NVIDIA Container Toolkit / Mesa DRM / Lavapipe fallback, PulseAudio, X11/Wayland, gamepads, and isolated saves (`build/saves/`)
- Docker images: `dev` (Debian sid, Clang 23.1.8, SDL3 3.4.22, DXVK native, DXC 1.10.2611), `ghidra` (Debian trixie, Ghidra 12.2, Temurin JDK 25, `zstandard`, `/opt/modlunky2`), `android` (Debian trixie, NDK 27.2.12479018, Android 35, Gradle 8.11.1)
- Lifter base: `JTM-rootstorm/SwARc` submodule at `third_party/SwARc` (`9170ecc1ebea55ef48a0a7b9c10882711dd3c213`); `core-math` pinned commit `74fcd1094a316164c94481f40f5c9658439bee63` fetched from `Cactus-proj/core-math` mirror
