# Current State
- **Milestone:** M0 (Skeleton, Docker, & Guardrails) — COMPLETE
- **Branch:** main
- **Last Checkpoint Tag:** `checkpoint/m0-env-ready`
- **Last Smoke Result:** PASS (SwARc 624/624 targets built, `recomp_lift` usage OK, CTest 57/57 passed in 90.91s)
- **Last Verified Command:** `./scripts/dk dev ./scripts/smoke.sh`

## Active Queue (Next 1–3 Tasks)
1. Begin M1: Build `ghidra` image (`./scripts/dk build ghidra`) and run audit against `/input/spelunky2/Spel2.exe`
2. Record `Spel2.exe` SHA-256, IAT, `.pdata`, FMOD linkage, and asset/shader formats
3. Verify `recomp_lift` completes cleanly into `build/generated/`

## Settled Facts (Do Not Re-Investigate)
- Target binary: 64-bit Windows Steam `Spel2.exe` (DRM-free; no native Linux build exists; 585,350,144 bytes visible read-only at `/input/spelunky2/Spel2.exe`)
- Lifter base: `JTM-rootstorm/SwARc` submodule at `third_party/SwARc` (pinned commit: `9170ecc1ebea55ef48a0a7b9c10882711dd3c213`)
- `core-math` FetchContent note: `gitlab.inria.fr` serves a busy/PoW HTML page to automated clones; `scripts/smoke.sh` fetches SwARc's exact pinned commit `74fcd1094a316164c94481f40f5c9658439bee63` from `Cactus-proj/core-math` via `FETCHCONTENT_SOURCE_DIR_COREMATH`
- Docker images built & verified in M0: `spel2-recomp-dev:local` (Debian sid, Clang 23.1.8, LLVM 23, SDL3 3.4.22, DXVK native, DXC 1.10.2611, lavapipe), `spel2-recomp-android:local` (Debian trixie, NDK 27.2.12479018, Android 35, Gradle 8.11.1); `ghidra` Dockerfile authored, image build deferred to M1
- `Spel2.exe` SHA-256: `<filled in M1>`
- FMOD linkage: `<dynamic/static — filled in M1>`
- Asset & shader formats: `<filled in M1>`
