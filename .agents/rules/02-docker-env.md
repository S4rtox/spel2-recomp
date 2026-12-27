---
trigger: always_on
description: Enforce Docker-only execution for all build, lift, analysis, test, and Android packaging tasks.
---

# Docker-Only Toolchain Environment

- Never install compilers, SDKs, Ghidra, NDK, SDL3, or Python analysis packages on the CachyOS host OS.
- Run all build, lift, analysis, test, and Android packaging commands exclusively through `./scripts/dk <dev|ghidra|android> <cmd...>`.
- Keep all generated/build outputs under `.gitignore`d `build/` and caches inside Docker named volumes (`ccache`, `gradle-cache`, `build-cache`).
- Ensure container commands run with host UID/GID so root-owned artifacts are not left in `/workspace`.
