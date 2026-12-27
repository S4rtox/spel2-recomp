# Current State
- **Milestone:** M2 (Dynamic Indirect-Call Capture) — COMPILE/LINK GATE VERIFIED; AWAITING INTERACTIVE FRIDA CAPTURE OR TAG APPROVAL
- **Branch:** main
- **Last Checkpoint Tag:** `checkpoint/m1-audit-complete`
- **Last Smoke Result:** PASS (`build/dev/spel2_recomp` 33 MiB x86-64 ELF compiled & linked from 94 lifted files / 11,237 funcs; `ldd` resolved; 56/56 SwARc CTests in 90.26s)
- **Last Verified Command:** `./scripts/dk dev ./scripts/smoke.sh`

## Active Queue (Next 1–3 Tasks)
1. Optional interactive M2 Frida pass (`./scripts/capture_icalls.sh --fetch-frida`, `--run`, `--merge`) across menus, Camp, and all biomes, OR approve tagging `checkpoint/m2-icalls-captured` as-is
2. M3: Support `Spel2.exe`'s 2 static TLS callbacks (`0x162d07710`, `0x162d07778`) in SwARc (`patches/swarc/`), then resolve `[UNIMPL] <dll>!<func>` traps one by one
3. M3: Add `src/hle/memory_39bit.cpp`, `src/hle/win32_fs.cpp` (`CreateFileA`/`CreateFileMappingA` self-reads), `src/hle/steam_stub.cpp`, `src/hle/discord_stub.cpp`

## Settled Facts (Do Not Re-Investigate)
- Target binary: 64-bit Windows Steam `Spel2.exe` (DRM-free; 585,350,144 bytes; SHA-256 `15a31692700c3c9471d21a0c4cc5ddf74ff2aac965d7c6fff92ff75fe9636e54`; image base `0x140000000`, entry RVA `0x22d08784`)
- `.text` layout: 317-entry (~579 MiB) embedded `.assets` prefix (`0x400..0x227e72dd`, RVA `0x227e7edd`, 3 bytes `0xCC` padding) + 5.13 MiB real x86-64 code (`0x227e7ee0..0x22d089d7`); `patches/swarc/0001-lifter-manifest-text-lo.patch` clamps `.text` start via `metadata/lifter.manifest`
- Symbols & IAT: 9,797 `.pdata` primary (0 chained); 9,990 Ghidra functions (840 multi-chunk, 111 thunks); 309 resolved jump tables (684 unresolved); 51,521 `DIR64`→code relocs (3,662 unique, 0 unaligned, `.00cfg`: 3, `.tls`: 2 — 100% covered); 365 imports / 30 DLLs; 2 data exports
- FMOD linkage: **Dynamic** (`fmodstudio.dll` 18 imports, `fmod.dll` 3 imports)
- Asset & shader formats: **Zero BCn/DXT textures** (all 196 DDS are uncompressed 32bpp BGRA/RGBA [182] or 8bpp luminance [14] — no Mali BCn transcoding needed); single `shaders.hlsl` (64,353 bytes, 1,596 lines, 2 cbuffers, 10 textures, 8 samplers) compiled at runtime via `D3DCompile`
- Static lib candidates for optional `native` host replacement: `zstd` (`0xFD2FB528`), `xxHash64` (`0x9E3779B185EBCA87`), `ChaCha`/NASAM (`0x9E6C63D0676A9A99`), `CRC32` (`0xEDB88320`)
- Lifter opcodes: only 6 real unimplemented instructions (`4x vpermq`, `2x vpshufd` at `0x162D07B9C` AVX2 routine; remaining 242 undecodable + privileged opcodes are in weak-only data-as-code entries)
- First runtime trap (M2 diagnostic probe): `FATAL: Spel2.exe has TLS callbacks: not supported` (callbacks at `0x162d07710`, `0x162d07778`; table at `0x162d8f348`)
- SwARc patches: `0001-lifter-manifest-text-lo.patch` (`text_lo` manifest directive), `0002-runtime-dispatch-trim-and-unimpl.patch` (trims `Dispatch` table `r.lo` to first lifted VA avoiding ~4.67 GiB allocation; emits `[UNIMPL] <dll>!<func>`)
- Docker images: `dev` (Debian sid, Clang 23.1.8, SDL3 3.4.22, DXVK native, DXC 1.10.2611), `ghidra` (Debian trixie, Ghidra 12.2, Temurin JDK 25, `zstandard`, `/opt/modlunky2`), `android` (Debian trixie, NDK 27.2.12479018, Android 35, Gradle 8.11.1)
- Lifter base: `JTM-rootstorm/SwARc` submodule at `third_party/SwARc` (`9170ecc1ebea55ef48a0a7b9c10882711dd3c213`); `core-math` pinned commit `74fcd1094a316164c94481f40f5c9658439bee63` fetched from `Cactus-proj/core-math` mirror
