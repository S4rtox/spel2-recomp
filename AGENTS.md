# AGENTS.md — Spelunky 2 Static Recompiler Builder (`spel2-recomp`)

This repository builds a **clean-room, Bring-Your-Own-Copy static recompiler and native runtime builder** for the DRM-free 64-bit Windows Steam build of *Spelunky 2* (`Spel2.exe`), targeting desktop Linux first (bringup) and Android ARM64 (specifically validated on MediaTek Dimensity 8500-Ultra / Mali-G720 MC8).

Read these project files as needed:
- @docs/STATE.md — Single source of truth for current milestone, active queue, last smoke result, and settled facts.
- @docs/MILESTONES.md — Fixed M0–M7 phases, exit gates, and checkpoint tags.
- @docs/ARCHITECTURE.md — Subsystem boundaries, reused upstream components, and graphics/audio design.

## Non-Negotiable Invariants

1. **Strict Clean-Room Policy (Zero Game or Proprietary Bytes):**
   - NEVER commit, stage, paste into docs, or store in tracked paths any original game binaries (`Spel2.exe`, `.dll`, `.bank`), extracted assets, extracted shaders, lifted C++ code (`build/generated/`), compiled `.apk`/`.so` outputs, or proprietary SDK binaries (such as FMOD `.so`/`.dll` files).
   - Metadata files (`metadata/symbols/`, `metadata/icall_targets.txt`, `metadata/lifter.manifest`, `metadata/supported_builds.json`) may contain **only addresses, hashes, and labels**—never disassembled instruction dumps or extracted byte blobs.
   - Always treat `/input/spelunky2` as strictly read-only.

2. **Docker-Only Toolchain Execution (Zero CachyOS Host Bloat):**
   - NEVER install compilers, SDKs, Ghidra, NDK, SDL3, or Python analysis packages on the host OS.
   - Run ALL build, lift, analysis, test, and Android packaging commands exclusively through `./scripts/dk <dev|ghidra|android> <cmd>`.

3. **Never Hand-Edit Lifted Output:**
   - Everything under `build/generated/` is ephemeral machine output.
   - Every fix MUST go into the lifter config/manifest (`metadata/`), upstream patches (`patches/swarc/`), or the clean-room HLE runtime (`src/hle/`).

4. **Do Not Reinvent Solved Problems:**
   - Use `third_party/SwARc` (`JTM-rootstorm/SwARc`) for PE64 decoding, x86-64/SSE/AVX/SEH lifting, and base Win32/UCRT HLE. Keep local modifications isolated as patches in `patches/swarc/`.
   - Use `dxvk-native` (`DXVK_WSI_DRIVER=SDL3`) for desktop Linux D3D11 bringup (M4) before writing the minimal Android `SDL_GPU` Vulkan backend (M5).
   - Reference community RE (`modlunky2`, `overlunky`, `Playlunky`, `Spelunky2-Android-Patch`, `spelunky2-43aspect`) rather than reverse-engineering solved structs/quirks blind.

5. **Win64 ABI & HLE Safety:**
   - Every Windows struct bridged between lifted guest code and native C++ MUST have `static_assert(sizeof(...))` and `static_assert(offsetof(...))` checks matching the Win64 ABI.
   - Every unimplemented HLE import MUST log `[UNIMPL] <dll>!<func>` and abort immediately so `./scripts/smoke.sh` yields a deterministic worklist.

## Fast Inner Loop (Default Workflow)

1. Orient quickly: read `@docs/STATE.md`, check `git log -n 10 --oneline`, and run `./scripts/dk dev ./scripts/smoke.sh`.
2. Fix **one** missing import, struct mismatch, crash, or subsystem task per commit.
3. Re-run `./scripts/dk dev ./scripts/smoke.sh` (and `./scripts/check_clean_room.py` before committing).
4. Use Conventional Commits (`feat(hle): ...`, `fix(swarc): ...`, `chore(docker): ...`).

## Checkpoint & GitHub Tracking Rules (Zero Busywork)

- Do **not** write narrative session diaries or update docs after every tiny commit.
- Update `docs/STATE.md` (**hard cap: 80 lines**) ONLY when:
  1. A milestone exit gate passes,
  2. You hit a blocker requiring user input, or
  3. The user asks to wrap up / hand off the session.
- When a milestone exit gate in `@docs/MILESTONES.md` passes cleanly:
  1. Run `python3 scripts/check_clean_room.py`.
  2. Update `docs/STATE.md`.
  3. Create an annotated Git tag matching the milestone (`checkpoint/mX-...`).
  4. Stop and report status concisely before starting the next milestone unless instructed otherwise.
- Open GitHub Issues only for cross-session bugs or major subsystems—never for 5-minute stub functions.