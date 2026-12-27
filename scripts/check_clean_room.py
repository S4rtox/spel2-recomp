#!/usr/bin/env python3
"""Clean-room verifier for spel2-recomp (used by pre-commit hook and CI).

Scans all Git-tracked/staged index entries via `git ls-files --stage -z` and
fails with a non-zero exit code if any file violates the clean-room policy:
  - Exceeds 256 KiB (unless explicitly listed in SIZE_ALLOWLIST)
  - Matches forbidden path patterns
  - Uses forbidden binary/asset/shader extensions
  - Begins with forbidden binary magic bytes (PE, ELF, ZIP/APK, FMOD, DXBC, DDS, SPIR-V)
  - Contains NUL bytes under metadata/
"""

from __future__ import annotations

import pathlib
import re
import subprocess
import sys

MAX_FILE_BYTES = 256 * 1024

# Explicit allowlist for large clean-room symbol/address-only tables.
SIZE_ALLOWLIST: set[str] = {
    "metadata/symbols/functions.tsv",
}

TSV_HEX_ROW_RE = re.compile(r"^[0-9A-Fa-f]+\t")

FORBIDDEN_PATH_PREFIXES = (
    "build/",
    "generated/",
    "extracted/",
    "vendor/",
    "dist/",
    "out/",
    ".empty_input/",
    ".empty_fmod/",
)

FORBIDDEN_PATH_CONTAINS = (
    "/generated/",
    "/extracted/",
    "/vendor/fmod/",
)

FORBIDDEN_EXACT_NAMES = {
    ".env",
}

FORBIDDEN_EXTENSIONS = {
    ".exe",
    ".dll",
    ".so",
    ".apk",
    ".aab",
    ".bank",
    ".wad",
    ".dds",
    ".spv",
    ".dxbc",
    ".hlsl",
    ".pdb",
    ".lib",
    ".obj",
    ".a",
    ".gz",
    ".tgz",
    ".zip",
}

SO_VERSIONED_RE = re.compile(r"\.so\.\d")

FORBIDDEN_MAGIC_PREFIXES: tuple[tuple[bytes, str], ...] = (
    (b"MZ", "PE/MZ executable header"),
    (b"\x7fELF", "ELF binary header"),
    (b"PK\x03\x04", "ZIP/APK/JAR archive header"),
    (b"FSB5", "FMOD Sound Bank (FSB5) header"),
    (b"RIFF", "RIFF/FMOD audio container header"),
    (b"DXBC", "Compiled DirectX bytecode (DXBC) header"),
    (b"DDS ", "DirectDraw Surface (DDS) texture header"),
    (b"\x03\x02\x23\x07", "SPIR-V binary header (little-endian)"),
    (b"\x07\x23\x02\x03", "SPIR-V binary header (big-endian)"),
    (b"\x1f\x8b", "GZIP archive header"),
)


def list_tracked_files() -> list[tuple[str, str]]:
    """Return list of (mode, path) from the Git index."""
    proc = subprocess.run(
        ["git", "ls-files", "--stage", "-z"],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    entries: list[tuple[str, str]] = []
    for raw in proc.stdout.split(b"\x00"):
        if not raw:
            continue
        meta, path_bytes = raw.split(b"\t", 1)
        mode = meta.split(b" ", 1)[0].decode("ascii")
        path = path_bytes.decode("utf-8", errors="surrogateescape")
        entries.append((mode, path))
    return entries


def check_file(path_str: str) -> list[str]:
    errors: list[str] = []
    norm = path_str.replace("\\", "/")
    path_obj = pathlib.Path(path_str)
    name = path_obj.name.lower()
    suffix = path_obj.suffix.lower()

    if norm in FORBIDDEN_EXACT_NAMES or name in FORBIDDEN_EXACT_NAMES:
        errors.append(f"forbidden tracked file: {norm}")

    for prefix in FORBIDDEN_PATH_PREFIXES:
        if norm.startswith(prefix):
            errors.append(f"forbidden path prefix '{prefix}': {norm}")
            break

    for needle in FORBIDDEN_PATH_CONTAINS:
        if needle in norm:
            errors.append(f"forbidden path segment '{needle}': {norm}")
            break

    if suffix in FORBIDDEN_EXTENSIONS or SO_VERSIONED_RE.search(name):
        errors.append(f"forbidden binary/asset extension: {norm}")

    if not path_obj.is_file():
        return errors

    size = path_obj.stat().st_size
    if size > MAX_FILE_BYTES and norm not in SIZE_ALLOWLIST:
        errors.append(
            f"file exceeds {MAX_FILE_BYTES // 1024} KiB limit ({size} bytes): {norm}"
        )

    try:
        with path_obj.open("rb") as fh:
            head = fh.read(16)
            for magic, label in FORBIDDEN_MAGIC_PREFIXES:
                if head.startswith(magic):
                    errors.append(f"forbidden magic bytes ({label}): {norm}")
                    break

            if norm.startswith("metadata/"):
                fh.seek(0)
                raw = fh.read()
                if b"\x00" in raw:
                    errors.append(f"NUL byte detected in metadata file: {norm}")
                elif norm in SIZE_ALLOWLIST and norm.startswith("metadata/symbols/") and norm.endswith(".tsv"):
                    try:
                        text = raw.decode("utf-8")
                    except UnicodeDecodeError:
                        errors.append(f"allowlisted TSV is not valid UTF-8: {norm}")
                    else:
                        lines = [ln for ln in text.splitlines() if ln.strip()]
                        if len(lines) < 2:
                            errors.append(f"allowlisted TSV missing header/rows: {norm}")
                        else:
                            for idx, ln in enumerate(lines[1:], start=2):
                                if not TSV_HEX_ROW_RE.match(ln):
                                    errors.append(
                                        f"allowlisted TSV line {idx} does not start with hex address: {norm}"
                                    )
                                    break
    except OSError as exc:
        errors.append(f"unreadable file ({exc}): {norm}")

    return errors


def main() -> int:
    try:
        entries = list_tracked_files()
    except subprocess.CalledProcessError as exc:
        sys.stderr.write(
            f"[clean-room] ERROR: git ls-files failed: {exc.stderr.decode(errors='replace')}\n"
        )
        return 2

    checked = 0
    all_errors: list[str] = []
    for mode, path_str in entries:
        # Skip git submodule links (mode 160000).
        if mode == "160000":
            continue
        checked += 1
        all_errors.extend(check_file(path_str))

    if all_errors:
        sys.stderr.write("[clean-room] FAILED:\n")
        for err in all_errors:
            sys.stderr.write(f"  - {err}\n")
        return 1

    print(f"[clean-room] OK ({checked} files checked)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
