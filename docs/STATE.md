# Current State
- **Milestone:** M1 (Binary Audit & Symbol Pipeline) — COMPLETE
- **Branch:** main
- **Last Checkpoint Tag:** `checkpoint/m1-audit-complete`
- **Last Smoke Result:** PASS (patched SwARc 57/57 CTest in 89.84s; `recomp_lift` 11,237 functions, 1,181,389 insns, 94 files, 0 below `0x1627e7ee0`, 0 warnings in Ghidra/`.pdata` functions, 3,662/3,662 `DIR64` code targets covered)
- **Last Verified Command:** `./scripts/dk dev ./scripts/smoke.sh` + `./scripts/dk dev ./build/swarc/tools/lifter_x86/recomp_lift --exe /input/spelunky2/Spel2.exe --symbols metadata/symbols --manifest metadata/lifter.manifest --out build/generated`

## Active Queue (Next 1–3 Tasks)
1. Begin M2: Capture dynamic indirect `call`/`jmp` target RVAs via Frida under Proton/Wine across menus, Camp, and all biomes
2. Deduplicate RVAs into `metadata/icall_targets.txt` and re-lift
3. Compile & link lifted C++ + stub runtime into a Linux x86-64 binary inside `dev`

## Settled Facts (Do Not Re-Investigate)
- Target binary: 64-bit Windows Steam `Spel2.exe` (DRM-free; 585,350,144 bytes; SHA-256 `15a31692700c3c9471d21a0c4cc5ddf74ff2aac965d7c6fff92ff75fe9636e54`; image base `0x140000000`, entry RVA `0x22d08784`)
- `.text` layout: 317-entry (~579 MiB) embedded `.assets` prefix (`0x400..0x227e72dd`, RVA `0x227e7edd`, 3 bytes `0xCC` padding) + 5.13 MiB real x86-64 code (`0x227e7ee0..0x22d089d7`); `patches/swarc/0001-lifter-manifest-text-lo.patch` clamps `.text` start via `metadata/lifter.manifest`
- Symbols & IAT: 9,797 `.pdata` primary (0 chained); 9,990 Ghidra functions (840 multi-chunk, 111 thunks); 309 resolved jump tables (684 unresolved); 51,521 `DIR64`→code relocs (3,662 unique, 0 unaligned, `.00cfg`: 3, `.tls`: 2 — 100% covered); 365 imports / 30 DLLs; 2 data exports
- FMOD linkage: **Dynamic** (`fmodstudio.dll` 18 imports, `fmod.dll` 3 imports)
- Asset & shader formats: **Zero BCn/DXT textures** (all 196 DDS are uncompressed 32bpp BGRA/RGBA [182] or 8bpp luminance [14] — no Mali BCn transcoding needed); single `shaders.hlsl` (64,353 bytes, 1,596 lines, 2 cbuffers, 10 textures, 8 samplers) compiled at runtime via `D3DCompile`
- Static lib candidates for optional `native` host replacement: `zstd` (`0xFD2FB528`), `xxHash64` (`0x9E3779B185EBCA87`), `ChaCha`/NASAM (`0x9E6C63D0676A9A99`), `CRC32` (`0xEDB88320`)
- Lifter opcodes: only 6 real unimplemented instructions (`4x vpermq`, `2x vpshufd` at `0x162D07B9C` AVX2 routine; remaining 242 undecodable + privileged opcodes are in weak-only data-as-code entries)
- Docker images: `dev` (Debian sid, Clang 23.1.8, SDL3 3.4.22, DXVK native, DXC 1.10.2611), `ghidra` (Debian trixie, Ghidra 12.2, Temurin JDK 25, `zstandard`, `/opt/modlunky2`), `android` (Debian trixie, NDK 27.2.12479018, Android 35, Gradle 8.11.1)
- Lifter base: `JTM-rootstorm/SwARc` submodule at `third_party/SwARc` (`9170ecc1ebea55ef48a0a7b9c10882711dd3c213`); `core-math` pinned commit `74fcd1094a316164c94481f40f5c9658439bee63` fetched from `Cactus-proj/core-math` mirror
