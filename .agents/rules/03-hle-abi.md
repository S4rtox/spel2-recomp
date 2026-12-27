---
trigger: always_on
description: Enforce Win64 ABI static assertions, immediate unimplemented import traps, and isolated SwARc patches.
---

# Win64 ABI & HLE Safety

- Every Windows struct bridged between lifted guest code and native C++ must include `static_assert(sizeof(...))` and `static_assert(offsetof(...))` checks matching the Win64 ABI.
- Every unimplemented HLE import must log `[UNIMPL] <dll>!<func>` and abort immediately so `./scripts/smoke.sh` yields a deterministic worklist.
- Never hand-edit lifted output under `build/generated/`; every fix belongs in `metadata/`, `patches/swarc/`, or `src/hle/`.
- Keep all modifications to `third_party/SwARc` isolated as patch files in `patches/swarc/`.
