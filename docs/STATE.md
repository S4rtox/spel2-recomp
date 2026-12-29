# Current State
- **Milestone:** M6 (Android ARM64 Cross-Compile & POCO X8 Pro Bringup) — COMPLETE
- **Branch:** main
- **Last Checkpoint Tag:** `checkpoint/m6-android-boot`
- **Last Smoke Result:** PASS (`./scripts/dk dev ./scripts/smoke.sh` at M6 gate: 107 entries in `build/shaders/dxbc_cache.bin`, 198/198 DXBC cache hits with `SPEL2_NO_RUNTIME_D3DCOMPILER=1`, 5-frame headless Present, 56/56 SwARc CTests in 90.91s)
- **Last Verified Command:** `./scripts/dk dev ./scripts/smoke.sh` / Android APK tested on POCO X8 Pro (`Mali-G720 MC8`) & POCO F3 (`Adreno 650`)

## Active Queue (Next 1–3 Tasks)
1. M7: Finalize end-user `./scripts/build-android.sh --game-dir <path> --fmod-sdk <path> --out spel2-android.apk` (validate SHA-256 -> lift -> precompile DXBC -> cross-compile -> signed local APK)
2. M7: Add configurable SDL3 touch overlay, aspect-ratio/safe-area handling (`spelunky2-43aspect`), save import/export, and Android cloud-backup exclusions
3. M7: Document optional post-M7 Cranelift/`iced-x86` on-device JIT path and finish clean-room `README.md`

## Settled Facts (Do Not Re-Investigate)
- Target binary: 64-bit Windows Steam `Spel2.exe` (DRM-free; 585,350,144 bytes; SHA-256 `15a31692700c3c9471d21a0c4cc5ddf74ff2aac965d7c6fff92ff75fe9636e54`; image base `0x140000000`, entry RVA `0x22d08784`)
- `.text` layout: 317-entry (~579 MiB) embedded `.assets` prefix (`0x400..0x227e72dd`, RVA `0x227e7edd`, 3 bytes `0xCC` padding) + 5.13 MiB real x86-64 code (`0x227e7ee0..0x22d089d7`); `patches/swarc/0001-lifter-manifest-text-lo.patch` clamps `.text` start via `metadata/lifter.manifest`
- Symbols & IAT: 9,797 `.pdata` primary (0 chained); 9,990 Ghidra functions (840 multi-chunk, 111 thunks); 309 resolved jump tables (684 unresolved); 51,521 `DIR64`→code relocs (3,662 unique, 0 unaligned, `.00cfg`: 3, `.tls`: 2 — 100% covered); 365 imports / 30 DLLs; 2 data exports
- FMOD linkage: **Dynamic** (`fmodstudio.dll` 18 imports, `fmod.dll` 3 imports); `Spel2.exe` requests header `0x20203`, `fmod_bridge.cpp` auto-negotiates FMOD 2.02.36 (`build/fmod_linux/` desktop, user-supplied Android ARM64 `.so`s on phone)
- Asset & shader cache: **Zero BCn/DXT textures**; single `shaders.hlsl` defines 14 `mainv_*` (`vs_4_0`) + 93 `mainp_*` (`ps_4_0`) = **107 unique shaders** in `build/shaders/dxbc_cache.bin` (`SP2DXBC1`, 180,996 bytes on disk, `source_hash=0xad00f8aa5cf5f2d2`), **198/198** startup hits, **4 const `indexable_temp` LUTs promoted to SM4 `ImmConstBuf` UBOs** with modified-MD5 checksums (107/107 valid, 0 remaining `DCL_INDEXABLE_TEMP`)
- Android sysroot & APK (`build/android/`, API 29, `arm64-v8a`): `libSDL3.so` (`release-3.4.22`), `libdxvk_d3d11.so` + `libdxvk_dxgi.so` (`native-1.9.2b` + DXVK patches `0001`–`0002`), `libspel2.so` (`-O3 -flto=thin -march=armv8.2-a+dotprod+rcpc`, `SPEL2_DISABLE_RUNTIME_D3DCOMPILER=1`), Gradle `:game` two-process APK (`CelesteAndroid` + `org.fmod.FMOD.init`), persistent `build/android/debug.keystore`; always install with `adb install --user 0 -r ...`
- Android validated devices & perf (details in [OPTIMIZATIONS.md](OPTIMIZATIONS.md)):
  - **POCO X8 Pro** (`Dimensity 8500-Ultra` / `Mali-G720 MC8`, `0x13B5`, driver `49.1.0`, Vulkan `1.3.278`, `2756×1268` 120 Hz): `219 FPS` (`1564×720` Low), `132–134 FPS` (`1564×720` High, `120 Hz` VSync lock), `120.6 FPS` (native Low), **`73–82 FPS`** (native High Volcana, `rt=42 clr=9 disc=27 submits=2.0`), zero flicker
  - **POCO F3** (`Snapdragon 870` / `Adreno 650`, `0x5143`, stock `512.502.0`, Vulkan `1.1.128`, `2400×1080` 120 Hz): `121 FPS` (`720p` Low), `~90 FPS` (native Low), `~60 FPS` (native High); Mali overrides vendor-gated to `0x13B5` (fixes `VK_ERROR_DEVICE_LOST` & UBWC flicker)
- Desktop Linux validated (`RTX 4070 Mobile`): Camp/Volcana/Dwelling locked **`143.9 FPS`** (`6.95 ms`) with full audio, saves, and controller parity
- Patches: `patches/swarc/` `0001`–`0012` (`0010`–`0011` Android runtime/Bionic, `0012` inline `Dispatch` + `RECOMP_FAST_FP=2` + `__restrict B` + `RECOMP_LIFT_NONCALL_EXCEPTIONS=OFF`); `patches/dxvk/` `0001` (Mali Vulkan 1.1 + SDL3 WSI + `VK_SUBOPTIMAL_KHR`), `0002` (AFBC, flush batching `submits=2.0`, Mali vendor-gating, `dxvk_android_get_queue_submit_count`)
- HLE & shaders: `src/hle/` (`memory_39bit`, `win32_fs`, `win32_gaps`, `user32_gaps`, `ucrt_gaps`, `vcruntime_gaps`, `msvcp140_gaps`, `steam_stub`, `discord_stub`, `fmod_bridge`, `input_sdl3`, `gfx/d3d11_dxvk` w/ lock-free `GuestComHeader`, `SmallUnwrap`, cached `Map`, vendor-gated auto `DiscardView`, `[profile]`); `src/shaders/` (`precompile_dxbc` w/ `PromoteConstIndexableTempsToIcb` + `UpdateDxbcChecksum`, `dxbc_cache`); `d3d11_sdlgpu` retained strictly as fallback
- Docker images: `dev` (Debian sid, Clang 23.1.8, SDL3 3.4.22, DXVK native, DXC 1.10.2611), `ghidra` (Debian trixie, Ghidra 12.2, Temurin JDK 25, `zstandard`, `/opt/modlunky2`), `android` (Debian trixie, NDK 27.2.12479018, Android 35, Gradle 8.11.1, Meson, `glslang-tools` 15.2.0)
- Lifter base: `JTM-rootstorm/SwARc` submodule at `third_party/SwARc` (`9170ecc1ebea55ef48a0a7b9c10882711dd3c213`); `core-math` pinned `74fcd1094a316164c94481f40f5c9658439bee63`
