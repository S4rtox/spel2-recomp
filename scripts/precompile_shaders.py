#!/usr/bin/env python3
"""Clean-room build-time DXBC shader cache builder for Spelunky 2.

Extracts shaders.hlsl strictly in memory from the read-only Spel2.exe asset
bundle (never writes HLSL source to disk) and pipes it into
`spel2_precompile_dxbc` to produce build/shaders/dxbc_cache.bin.
"""

from __future__ import annotations

import argparse
import pathlib
import struct
import subprocess
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import audit_assets as aa  # noqa: E402


def extract_shaders_hlsl_in_memory(exe_path: pathlib.Path) -> bytes:
    entries: list[tuple[bytes, bool, int, int]] = []
    key = 0
    with exe_path.open("rb") as fh:
        fh.seek(aa.BUNDLE_OFFSET)
        while True:
            hdr = fh.read(8)
            if len(hdr) < 8:
                break
            data_len, fp_len = struct.unpack("<II", hdr)
            if data_len == 0 and fp_len == 0:
                break
            fp_hash = fh.read(fp_len)
            is_enc = fh.read(1)[0] == 1
            asset_off = fh.tell()
            asset_len = data_len - 1
            fh.seek(asset_len, 1)
            key = aa.xnasamx(key, data_len)
            entries.append((fp_hash, is_enc, asset_off, asset_len))

    target_hash = aa.hash_filepath_v2(key, b"shaders.hlsl")
    with exe_path.open("rb") as fh:
        for fp_hash, is_enc, asset_off, asset_len in entries:
            if fp_hash == target_hash or fp_hash.rstrip(b"\0") == target_hash:
                fh.seek(asset_off)
                raw = fh.read(asset_len)
                if is_enc:
                    dec = aa.decrypt_v2(key, b"shaders.hlsl", raw)
                    return aa.zstd_decompress(dec)
                return raw

    raise RuntimeError(f"shaders.hlsl not found in embedded asset bundle of {exe_path}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Precompile Spel2.exe shaders to DXBC cache")
    parser.add_argument("--exe", type=pathlib.Path, default=pathlib.Path("/input/spelunky2/Spel2.exe"))
    parser.add_argument("--tool", type=pathlib.Path, default=pathlib.Path("build/dev/spel2_precompile_dxbc"))
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path("build/shaders/dxbc_cache.bin"))
    parser.add_argument("--force", action="store_true", help="Rebuild cache even if up to date")
    parser.add_argument("--verbose", action="store_true", help="Pass --verbose to spel2_precompile_dxbc")
    args = parser.parse_args()

    if not args.exe.is_file():
        sys.stderr.write(f"[precompile_shaders] ERROR: Spel2.exe not found at {args.exe}\n")
        return 1
    if not args.tool.is_file():
        sys.stderr.write(f"[precompile_shaders] ERROR: precompiler tool not found at {args.tool}\n")
        return 1

    if not args.force and args.out.is_file():
        out_mtime = args.out.stat().st_mtime
        if out_mtime >= args.tool.stat().st_mtime and out_mtime >= args.exe.stat().st_mtime:
            print(f"[precompile_shaders] up to date: {args.out}")
            return 0

    hlsl_bytes = extract_shaders_hlsl_in_memory(args.exe)
    cmd = [str(args.tool), "--out", str(args.out)]
    if args.verbose:
        cmd.append("--verbose")
    subprocess.run(cmd, input=hlsl_bytes, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
