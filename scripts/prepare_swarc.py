#!/usr/bin/env python3
"""Prepare a patched copy of third_party/SwARc in build/swarc_src.

Never modifies third_party/SwARc in place. Uses a SHA-256 stamp over the
submodule HEAD commit and sorted contents of patches/swarc/*.patch so file
mtimes are preserved across incremental Ninja/ccache rebuilds.
"""

from __future__ import annotations

import hashlib
import pathlib
import shutil
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
SWARC_SRC = REPO_ROOT / "third_party" / "SwARc"
PATCH_DIR = REPO_ROOT / "patches" / "swarc"
OUT_DIR = REPO_ROOT / "build" / "swarc_src"
STAMP_FILE = OUT_DIR / ".patch_stamp"


def compute_stamp(patches: list[pathlib.Path]) -> str:
    head = subprocess.run(
        ["git", "-C", str(SWARC_SRC), "rev-parse", "HEAD"],
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    ).stdout.strip()
    h = hashlib.sha256()
    h.update(f"swarc-head:{head}\n".encode("utf-8"))
    for p in patches:
        h.update(f"patch:{p.name}\n".encode("utf-8"))
        h.update(p.read_bytes())
    return h.hexdigest()


def main() -> int:
    patches = sorted(PATCH_DIR.glob("*.patch")) if PATCH_DIR.is_dir() else []
    stamp = compute_stamp(patches)

    if STAMP_FILE.is_file() and STAMP_FILE.read_text(encoding="utf-8").strip() == stamp:
        print(f"[prepare_swarc] Up to date ({len(patches)} patch(es), stamp {stamp[:12]})")
        return 0

    print(f"[prepare_swarc] Syncing third_party/SwARc -> build/swarc_src ({len(patches)} patch(es))")
    if OUT_DIR.exists():
        shutil.rmtree(OUT_DIR)
    OUT_DIR.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(
        SWARC_SRC,
        OUT_DIR,
        symlinks=True,
        ignore=shutil.ignore_patterns(".git"),
    )

    for p in patches:
        print(f"[prepare_swarc] Applying {p.name}")
        proc = subprocess.run(
            ["git", "apply", "--directory=build/swarc_src", "--whitespace=nowarn", str(p)],
            cwd=REPO_ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if proc.returncode != 0:
            sys.stderr.write(f"[prepare_swarc] ERROR applying {p.name}:\n{proc.stderr}\n")
            return proc.returncode

    STAMP_FILE.write_text(stamp + "\n", encoding="utf-8")
    print(f"[prepare_swarc] Ready (stamp {stamp[:12]})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
