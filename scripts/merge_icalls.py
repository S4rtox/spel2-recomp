#!/usr/bin/env python3
"""Merge and validate dynamically captured indirect-call target RVAs.

Clean-room policy: processes and writes hex RVAs and counts/comments only.
Never stores disassembled instructions or game bytes.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

IMAGE_BASE = 0x140000000
CODE_RVA_LO = 0x227E7EE0
CODE_RVA_HI = 0x22D089D7

HEX_TOKEN_RE = re.compile(r"^(?:0[xX])?([0-9A-Fa-f]+)$")

HEADER_LINES = [
    "# Dynamically captured indirect branch target RVAs inside Spel2.exe.",
    "# Clean-room policy: hex RVAs and optional comments/labels only.",
    f"# Valid code RVA range: 0x{CODE_RVA_LO:08X}..0x{CODE_RVA_HI:08X} (image base 0x{IMAGE_BASE:X}).",
]


def parse_rva_file(path: pathlib.Path, *, strict: bool, label: str) -> tuple[set[int], int]:
    """Return (valid_rvas, skipped_count) from a text file containing hex RVAs/VAs."""
    rvas: set[int] = set()
    skipped = 0
    if not path.is_file():
        return rvas, skipped

    for lineno, raw_line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), start=1):
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        token = line.split()[0]
        # Allow optional trailing comma or colon from ad-hoc logs.
        token = token.rstrip(",:")
        match = HEX_TOKEN_RE.match(token)
        if not match:
            if strict:
                raise ValueError(f"{label}:{lineno}: invalid hex token {token!r}")
            skipped += 1
            continue
        val = int(match.group(1), 16)
        if val >= IMAGE_BASE:
            val -= IMAGE_BASE
        if not (CODE_RVA_LO <= val < CODE_RVA_HI):
            if strict:
                raise ValueError(
                    f"{label}:{lineno}: RVA 0x{val:08X} outside "
                    f"[0x{CODE_RVA_LO:08X}, 0x{CODE_RVA_HI:08X})"
                )
            skipped += 1
            continue
        rvas.add(val)
    return rvas, skipped


def load_known_rvas_from_functions_tsv(path: pathlib.Path) -> set[int]:
    known: set[int] = set()
    if not path.is_file():
        return known
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    for line in lines[1:]:
        if not line.strip():
            continue
        first = line.split("\t", 1)[0].strip()
        try:
            va = int(first, 16)
        except ValueError:
            continue
        rva = va - IMAGE_BASE if va >= IMAGE_BASE else va
        known.add(rva)
    return known


def load_known_rvas_from_table_cpp(path: pathlib.Path) -> set[int]:
    known: set[int] = set()
    if not path.is_file():
        return known
    pat = re.compile(r"\{0x([0-9A-Fa-f]+)u,\s*&gen::f_")
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = pat.search(line)
        if not m:
            continue
        va = int(m.group(1), 16)
        known.add(va - IMAGE_BASE if va >= IMAGE_BASE else va)
    return known


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "raw_files",
        nargs="*",
        type=pathlib.Path,
        help="Raw capture files containing hex RVAs or VAs (one per line).",
    )
    parser.add_argument(
        "--icalls",
        type=pathlib.Path,
        default=pathlib.Path("metadata/icall_targets.txt"),
        help="Target deduplicated RVA file (default: metadata/icall_targets.txt).",
    )
    parser.add_argument(
        "--functions-tsv",
        type=pathlib.Path,
        default=pathlib.Path("metadata/symbols/functions.tsv"),
        help="Ghidra functions.tsv for overlap reporting.",
    )
    parser.add_argument(
        "--table-cpp",
        type=pathlib.Path,
        default=pathlib.Path("build/generated/table.cpp"),
        help="Generated table.cpp for overlap reporting.",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Validate and report without modifying --icalls.",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Fail on out-of-range or non-hex lines instead of skipping them.",
    )
    args = parser.parse_args()

    try:
        merged, skipped_existing = parse_rva_file(
            args.icalls, strict=True, label=str(args.icalls)
        )
        total_skipped = skipped_existing
        raw_count = 0
        for raw in args.raw_files:
            if not raw.is_file():
                sys.stderr.write(f"[merge_icalls] ERROR: missing input file: {raw}\n")
                return 2
            got, skipped = parse_rva_file(raw, strict=args.strict, label=str(raw))
            raw_count += len(got)
            total_skipped += skipped
            if skipped:
                sys.stderr.write(
                    f"[merge_icalls] WARN: skipped {skipped} non-code/invalid line(s) in {raw}\n"
                )
            merged.update(got)
    except ValueError as exc:
        sys.stderr.write(f"[merge_icalls] ERROR: {exc}\n")
        return 1

    sorted_rvas = sorted(merged)
    fn_rvas = load_known_rvas_from_functions_tsv(args.functions_tsv)
    table_rvas = load_known_rvas_from_table_cpp(args.table_cpp)

    if fn_rvas:
        in_fn = len(merged & fn_rvas)
        new_vs_fn = len(merged - fn_rvas)
    else:
        in_fn = 0
        new_vs_fn = len(merged)

    if table_rvas:
        in_table = len(merged & table_rvas)
        new_vs_table = len(merged - table_rvas)
    else:
        in_table = 0
        new_vs_table = len(merged)

    print(
        f"[merge_icalls] total={len(sorted_rvas)} "
        f"(raw_inputs={len(args.raw_files)}, raw_valid_sum={raw_count}, skipped={total_skipped})"
    )
    if fn_rvas:
        print(
            f"[merge_icalls] vs functions.tsv ({len(fn_rvas)}): "
            f"already_known={in_fn}, new={new_vs_fn}"
        )
    if table_rvas:
        print(
            f"[merge_icalls] vs table.cpp ({len(table_rvas)}): "
            f"already_known={in_table}, genuinely_new={new_vs_table}"
        )

    if args.check:
        print("[merge_icalls] --check: validation OK (no file written)")
        return 0

    args.icalls.parent.mkdir(parents=True, exist_ok=True)
    lines = list(HEADER_LINES)
    if sorted_rvas:
        lines.extend(f"0x{rva:08X}" for rva in sorted_rvas)
    content = "\n".join(lines) + "\n"
    args.icalls.write_text(content, encoding="utf-8")
    print(f"[merge_icalls] wrote {len(sorted_rvas)} RVA(s) to {args.icalls}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
