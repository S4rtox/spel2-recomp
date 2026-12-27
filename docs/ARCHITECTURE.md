# Architecture — `spel2-recomp`

`spel2-recomp` is a clean-room, Bring-Your-Own-Copy static recompiler and Android ARM64 APK builder for the 64-bit Windows Steam build of *Spelunky 2* (`Spel2.exe`).

## Premise & Target Hardware Facts

- **No native Linux Steam build exists:** Steam distributes only a 64-bit Windows PE depot (`Spel2.exe`, VC 2019 Redist, DirectX Jun 2010 Redist; DirectX 11 renderer only). This project statically lifts **64-bit Windows `Spel2.exe`**, not a Linux ELF.
- **Steam copy is DRM-free:** `Spel2.exe` launches without Steam running and has no Denuvo or SteamStub wrapper, so no dynamic unpacker is required. We still provide clean-room offline stubs for imported `steam_api64.dll` and `discord_game_sdk.dll`.
- **Legal / Clean-Room Boundary:** This repository is a **builder only**. Users must supply their own legal Steam copy of *Spelunky 2* and download the official Android ARM64 FMOD Engine SDK from `fmod.com` themselves (per FMOD's redistribution license). Zero game bytes, zero lifted C++ output, and zero proprietary SDK binaries may ever be committed.
- **Primary Android Target:** POCO X8 Pro — MediaTek Dimensity 8500-Ultra (ARM64, **39-bit / 512 GiB virtual address space**) with **ARM Mali-G720 MC8** GPU (proprietary Mali Vulkan driver; no Mesa Turnip; lacks native BCn hardware texture decoding). Pre-translating shaders and handling textures at PC build time directly avoids Mali runtime stalls and FEX/DXVK overhead.

## Do Not Reinvent Solved Problems

| Problem | Do NOT Build From Scratch | Reuse This Instead | Rationale |
| :--- | :--- | :--- | :--- |
| **x86-64 lifting, Win64 ABI, SSE/AVX, SEH, base Win32/UCRT HLE** | Do NOT fork `noitadroid` or `mina4mac` (32-bit x86 Python lifters) | **`JTM-rootstorm/SwARc`** (MIT, C++) pinned at `third_party/SwARc` + `patches/swarc/` | Decodes PE64 via Zydis, lifts x64 + SSE3–4.2/AVX with Berkeley SoftFloat NaN/rounding accuracy, supports x64 SEH unwinding, and includes POSIX + SDL3 Win32/UCRT/XInput HLE. |
| **Linux host D3D11 bringup** | Do NOT write a custom Vulkan/SDL_GPU D3D11 backend on Day 1 | **`dxvk-native`** (`doitsujin/dxvk`) with `DXVK_WSI_DRIVER=SDL3` | Decouples CPU/OS/audio bringup from graphics bringup and provides a pixel-accurate visual reference oracle on desktop Linux. |
| **Android / Mali D3D11 rendering** | Do NOT implement full Direct3D 11 | Thin COM vtable shim over **SDL3 `SDL_GPU` (Vulkan)** + build-time shader compilation (`dxc`/`glslang`/`spirv-cross`) | Implement only the narrow 2D sprite/lighting/liquid/LUT subset recorded in a RenderDoc frame capture; pre-compile shaders (and transcode textures if BCn) on PC at build time. |
| **Spelunky 2 internals, assets, & shaders** | Do NOT reverse-engineer structs or pack formats blind | **`spelunky-fyi/modlunky2`**, **`spelunky-fyi/overlunky`**, **`spelunky-fyi/Playlunky`** | Open-source community RE documenting `Spel2.exe`'s embedded asset container, `shaders.hlsl`, internal structs, signatures, and FMOD hooks. |
| **Android 39-bit VA & runtime quirks** | Do NOT rediscover known Android failures | **`GabrielGabriel197/Spelunky2-Android-Patch`** & **`jevonlipsey/spelunky2-43aspect`** | Documents `Spel2.exe`'s 7–8 TiB heap reservation hints (`0x7017F800000` / mask `0xFE`) breaking Android's 39-bit (512 GiB) VA limit, muted FMOD SFX/music buses on startup (`force_audio` / `local.cfg`), duplicate controller registration (`single_pad`), and UI aspect-ratio math. |
| **FMOD audio on Android** | Do NOT reimplement FMOD Studio | User-supplied official **FMOD Engine Android ARM64 `.so`** binaries from `fmod.com` | Respects FMOD licensing while matching original audio behavior. |
| **Symbol extraction & icall tracing** | Do NOT write a custom PE disassembler | SwARc's `tools/ghidra` + `tools/pe_symbols.py`, plus **Frida** for dynamic indirect-call logging | Automates `.pdata` `RUNTIME_FUNCTION` extraction and C++ vtable/callback RVA capture. |
| **Android SDL3 / FMOD / lifecycle & touch UX** | Do NOT hand-roll Android Activity/FMOD/lifecycle plumbing from scratch | **`BelmanteGu/CelesteAndroid`** | M6: SDL3 (`SDL_GPU` Vulkan + GLES fallback) Android NDK r27 cross-compile setup, `SDLActivity` + `org.fmod.FMOD.init` Java glue, and two-process (`:game`) Android lifecycle isolation. M7: touch overlay, SDL3 Android landscape/Esc lifecycle fixes, and save import/export + Android cloud-backup exclusions. |
| **MSVC x64 symbol discovery, Mali packaging, & JIT reference** | Do NOT assume `.pdata` covers every function or ignore static helper libraries | **`espi0207/mewdroid-duo`** & **`sp00nznet/pcrecomp`** | M1: MSVC x64 `.pdata` omits frameless leaf functions and splits chunks—verify SwARc/Ghidra captures `DIR64` `.text` relocations, `lea r64, [rip+disp]` callbacks, and `jmp rel32` thunks, and catalog statically linked decompression/hashing libraries (e.g., `zstd`/xxHash64/ChaCha/CRC32) for native host replacement in `metadata/lifter.manifest`. M5/M6/M7: validates build-time BCn/DXT texture decoding for Mali-G720, clean-room Docker/NDK packaging + in-app game-data import flow, and documents an optional post-M7 Cranelift/`iced-x86` on-device JIT path. |

### Architectural Reference Note

Treat `paulstraw/mina4mac` and `zhouwuqi/noitadroid` strictly as **architectural references** (SHA-256 binary pinning, clean-room repo layout, BYO FMOD SDK workflow)—**not** as codebases, since Noita is 32-bit x86 OpenGL/SDL2 and *Spelunky 2* is 64-bit x86-64 DirectX 11. Unlike `noitadroid`, **never compile lifted C++ on the phone**; all lifting, shader translation, cross-compilation, and APK assembly run on the user's PC inside Docker.

## Subsystem Boundaries

```text
third_party/SwARc/   Upstream PE64 lifter (Zydis), x64/SSE/AVX/SEH runtime, base Win32/UCRT HLE
patches/swarc/       Isolated local patches applied on top of pinned SwARc
metadata/            Clean-room addresses, hashes, labels ONLY (supported_builds, manifest, icalls, symbols)
src/hle/             Spelunky 2-specific Win64 HLE (memory_39bit, win32_fs, steam_stub, discord_stub, fmod_bridge, input_sdl3)
src/hle/gfx/         Dual D3D11 shims: d3d11_dxvk (M4 Linux oracle) and d3d11_sdlgpu (M5/M6 Mali Vulkan)
src/shaders/         Build-time HLSL/DXBC -> SPIR-V translation pipeline (dxc / glslang / spirv-cross)
android/             Gradle project, SDL3 Android glue, asset/SPIR-V packaging, touch overlay
build/               Ephemeral machine outputs (ignored by Git; includes build/generated/ lifted C++)
```

## Dual Graphics Backend Strategy

1. **M4 Reference Oracle (`src/hle/gfx/d3d11_dxvk.cpp`):** Links `libdxvk-native` with `DXVK_WSI_DRIVER=SDL3` on desktop Linux so OS, CPU, input, audio, and save bringup stay decoupled from renderer bringup.
2. **M5/M6 Mali Target (`src/hle/gfx/d3d11_sdlgpu.cpp`):** Thin COM vtable shim implementing only the `ID3D11Device`, `ID3D11DeviceContext`, and `IDXGISwapChain` methods, states, and formats observed in the M4 RenderDoc frame capture over SDL3 `SDL_GPU` (Vulkan). Shaders are pre-compiled to SPIR-V at PC build time and matched by hash; any BCn textures flagged in M1 are transcoded at PC build time (ASTC or RGBA8) for Mali-G720 MC8 compatibility.

## Runtime Mitigations (Audio & 39-bit VA)

- **39-bit VA Clamping (`src/hle/memory_39bit.cpp`):** Clamp high `VirtualAlloc` `lpAddress` hints (> 512 GiB ceiling) so `Spel2.exe`'s 7–8 TiB heap reservation hints resolve safely inside Android ARM64's 39-bit VA space.
- **Audio (`src/hle/fmod_bridge.cpp`):** Link user-supplied FMOD Engine ARM64 `.so` binaries (or WASAPI → SDL3 Audio if M1 shows static linkage) and guard against muted startup SFX/music mixer buses against `local.cfg`.
- **Input (`src/hle/input_sdl3.cpp`):** Map SDL3 gamepad/keyboard input to XInput/RawInput with a `single_pad` guard against duplicate controller registration.
