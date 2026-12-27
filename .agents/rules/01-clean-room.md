---
trigger: always_on
description: Enforce strict clean-room policy (zero game bytes, lifted output, or proprietary SDK binaries in Git).
---

# Clean-Room Policy

- Never commit, stage, paste into docs, or store in tracked paths any original game binaries (`Spel2.exe`, `.dll`, `.bank`), extracted assets, extracted shaders, lifted C++ code (`build/generated/`), compiled `.apk`/`.so` outputs, or proprietary SDK binaries (such as FMOD `.so`/`.dll` files).
- Metadata files (`metadata/symbols/`, `metadata/icall_targets.txt`, `metadata/lifter.manifest`, `metadata/supported_builds.json`) may contain **only addresses, hashes, and labels**—never disassembled instruction dumps or extracted byte blobs.
- Always treat `/input/spelunky2` and `/input/fmod` as strictly read-only.
- Run `python3 scripts/check_clean_room.py` before every commit.
