# Milestones — `spel2-recomp`

Fixed M0–M7 phases, machine-verifiable exit gates, and annotated Git checkpoint tags.

## M0: Skeleton, Docker, & Guardrails (`checkpoint/m0-env-ready`)
- Repo layout, `AGENTS.md`, `.agents/rules/*`, `docs/{STATE,MILESTONES,ARCHITECTURE}.md`, `third_party/SwARc` submodule, Dockerfiles + `compose.yaml` + `./scripts/dk`, `scripts/check_clean_room.py` in pre-commit + GitHub Actions, initial `scripts/smoke.sh`.
- **Exit gate:** `python3 scripts/check_clean_room.py` passes; `dev` image builds cleanly; SwARc builds and passes its unit/oracle tests inside `dev` (and `recomp_lift --help` succeeds); `android` image builds cleanly.

## M1: Binary Audit & Symbol Pipeline (`checkpoint/m1-audit-complete`)
- Run `ghidra` container against `/input/spelunky2/Spel2.exe` (`:ro`):
  - Record SHA-256 into `metadata/supported_builds.json`.
  - Dump full IAT (every imported DLL + function), `.pdata` `RUNTIME_FUNCTION` boundaries, and verify whether FMOD is dynamically imported or statically linked.
  - Export Ghidra symbols/jump tables via SwARc's `tools/ghidra` and `tools/pe_symbols.py`.
  - Verify SwARc/Ghidra captures frameless leaf functions and split chunks omitted by MSVC x64 `.pdata`, `DIR64` `.text` relocations, `lea r64, [rip+disp]` callbacks, and `jmp rel32` thunks; catalog statically linked decompression/hashing libraries (e.g., `zlib`/`miniz`/`zstd`) as `metadata/lifter.manifest` native-host candidates (ref: `espi0207/mewdroid-duo`, `sp00nznet/pcrecomp`).
  - Inspect embedded asset formats and `shaders.hlsl` via `modlunky2` to confirm texture formats (checking BCn usage for Mali) and shader compile path (`D3DCompile` vs precompiled DXBC).
- Record settled facts in `docs/STATE.md`.
- **Exit gate:** `recomp_lift --exe /input/spelunky2/Spel2.exe ...` completes into `build/generated/` with 0 fatal decode errors.

## M2: Dynamic Indirect-Call Capture (`checkpoint/m2-icalls-captured`)
- Run stock `Spel2.exe` under Proton/Wine with a Frida instrumentation script logging every unique indirect `call`/`jmp` target RVA inside `Spel2.exe` across menus, Camp, Dwelling, Jungle/Volcana (liquids), Tide Pool/Temple, Ice Caves, Neo Babylon, Journal, and Settings.
- Save deduplicated RVAs to `metadata/icall_targets.txt` and re-lift.
- **Exit gate:** Lifted C++ + stub runtime compiles and links into a Linux x86-64 binary inside `dev`.

## M3: Headless Boot & OS/Memory/Stub HLE (`checkpoint/m3-boots-to-d3d11`)
- Every unimplemented import prints `[UNIMPL] dll!func` and aborts immediately.
- Implement in order:
  1. `src/hle/memory_39bit.cpp`: Clamp high `VirtualAlloc` `lpAddress` hints (> 512 GiB ceiling) so `Spel2.exe`'s 7–8 TiB heap reservations (`0x7017F800000` / mask `0xFE`) resolve safely in low VA space.
  2. `src/hle/win32_fs.cpp`: Intercept `CreateFileW` self-reads of `Spel2.exe` and redirect to the read-only asset payload + case-insensitive path mapping.
  3. UCRT / `MSVCP140` / Win32 gaps extending SwARc's HLE (with `static_assert` ABI checks).
  4. `src/hle/steam_stub.cpp` (offline SteamID, local save path, stubbed leaderboards/achievements) and `src/hle/discord_stub.cpp` (no-op).
- **Exit gate:** `./scripts/dk dev ./scripts/smoke.sh` (headless via `Xvfb` + `lavapipe`) boots `Spel2.exe` past init and reaches `D3D11CreateDevice` without crashing.

## M4: Desktop Linux Playable Build via `dxvk-native` (`checkpoint/m4-playable-linux`)
- Wire `src/hle/gfx/d3d11_dxvk.cpp` to `libdxvk-native` (`DXVK_WSI_DRIVER=SDL3`).
- Wire `src/hle/fmod_bridge.cpp` (dynamic FMOD SDK or WASAPI->SDL3 Audio if static) and verify startup mixer bus volumes against `local.cfg`.
- Wire `src/hle/input_sdl3.cpp` (SDL3 controller/keyboard -> XInput/RawInput + `single_pad` duplicate-player guard).
- **Exit gate:** Title screen, Camp, and 1-1 play smoothly with audio and saves on desktop Linux; capture a full RenderDoc frame dump of gameplay (including liquids, lighting, and color-grading LUT).

## M5: Minimal D3D11 -> `SDL_GPU` Backend + Build-Time Shaders (`checkpoint/m5-sdlgpu-parity`)
- Parse the M4 RenderDoc capture into an exact manifest of every `ID3D11Device`, `ID3D11DeviceContext`, `IDXGISwapChain` method, blend state, render target, and texture format used.
- Implement `src/hle/gfx/d3d11_sdlgpu.cpp` over SDL3 `SDL_GPU` (Vulkan) strictly for that recorded subset.
- Implement `src/shaders/` build-time shader translation (HLSL/DXBC -> SPIR-V via `dxc`/`spirv-cross`) bound by hash in `CreateVertexShader`/`CreatePixelShader`.
- If M1 found BCn textures that glitch on Mali, add build-time transcoding (ASTC or RGBA8) to the asset packager (build-time BCn/DXT decoding for Mali-G720 validated by `mewdroid-duo`/`pcrecomp`).
- **Exit gate:** Visual parity on Linux between `d3d11_sdlgpu` and `d3d11_dxvk` reference frames (Y-axis orientation, alpha blending, liquids, lighting, LUT colors).

## M6: Android ARM64 Cross-Compile & POCO X8 Pro Bringup (`checkpoint/m6-android-boot`)
- Cross-compile `libspel2.so` (`arm64-v8a`) inside `android` (`aarch64-linux-android29-clang++`, `lld`, `-O2`, ThinLTO), referencing `BelmanteGu/CelesteAndroid` for SDL3 (`SDL_GPU` Vulkan + GLES fallback) NDK r27 cross-compile setup, `SDLActivity` + `org.fmod.FMOD.init` Java glue, and two-process (`:game`) Android lifecycle isolation.
- Link SDL3 Android + user-supplied FMOD Android ARM64 `.so`s; package Gradle APK with precompiled SPIR-V shaders and user asset payload (ref: `mewdroid-duo` clean-room Docker/NDK packaging + in-app game-data import flow).
- Deploy via `adb install` to POCO X8 Pro (Dimensity 8500-Ultra / Mali-G720 MC8) and validate via `adb logcat`: 39-bit VA allocations, Mali-G720 Vulkan/`SDL_GPU` pipeline creation, and FMOD bus volumes.
- **Exit gate:** Boots, renders cleanly, plays audio, and runs stably on POCO X8 Pro with a controller.

## M7: End-User Builder CLI & Touch Controls (`checkpoint/m7-builder-release`)
- Finalize `./scripts/build-android.sh --game-dir <path> --fmod-sdk <path> --out spel2-android.apk` running inside `android` (validates SHA-256 -> lifts -> compiles shaders -> cross-compiles -> builds signed local APK).
- Add configurable SDL3 touch overlay + aspect-ratio/safe-area handling (referencing `jevonlipsey/spelunky2-43aspect`), plus `CelesteAndroid` SDL3 Android landscape/Esc lifecycle fixes and save import/export + Android cloud-backup exclusions.
- Document optional post-M7 Cranelift/`iced-x86` on-device JIT path (ref: `mewdroid-duo`/`pcrecomp`).
- Complete clean-room `README.md`.
- **Exit gate:** Fresh clone + `./scripts/build-android.sh` builds a working APK from a stock Steam install with zero manual steps.
