#!/usr/bin/env python3
"""Clean-room embedded asset & shader auditor for Spel2.exe.

Reads /input/spelunky2/Spel2.exe strictly read-only, parses the embedded
asset bundle starting at file offset 0x400, decrypts/decompresses entries
strictly in memory (zero extracted files written), and reports ONLY
aggregate statistics:
  - Exact bundle entry count, encrypted/plain counts, end offset/RVA/VA
  - Asset count by extension
  - Frequency table of DDS pixel formats (detecting BCn/DXT1/3/5/DX10 vs RGBA)
  - Shader entry/profile summary from shaders.hlsl (no source code emitted)

Optionally reads known filepath labels from /opt/modlunky2/crates/ml2_assets/src/files.rs
inside the `ghidra` container.
"""

from __future__ import annotations

import argparse
import collections
import pathlib
import re
import struct
import subprocess
import sys

BUNDLE_OFFSET = 0x400
TEXT_RVA = 0x1000
TEXT_FILE_OFF = 0x400
IMAGE_BASE = 0x140000000
MASK64 = (1 << 64) - 1
MASK32 = (1 << 32) - 1


def rotr64(x: int, n: int) -> int:
    return ((x >> n) | (x << (64 - n))) & MASK64


def rotl32(x: int, n: int) -> int:
    return ((x << n) | (x >> (32 - n))) & MASK32


def xnasamx(constant: int, data: int) -> int:
    data ^= constant
    data ^= rotr64(data, 25) ^ rotr64(data, 47)
    data = (data * 0x9E6C63D0676A9A99) & MASK64
    data ^= (data >> 23) ^ (data >> 51)
    data = (data * 0x9E6D62D06F6A9A9B) & MASK64
    data ^= (data >> 23) ^ (data >> 51)
    data ^= constant
    return data & MASK64


def quarter_round(w: list[int], a: int, b: int, c: int, d: int) -> None:
    w[a] = (w[a] + w[b]) & MASK32
    w[d] ^= w[a]
    w[d] = rotl32(w[d], 16)
    w[c] = (w[c] + w[d]) & MASK32
    w[b] ^= w[c]
    w[b] = rotl32(w[b], 12)
    w[a] = (w[a] + w[b]) & MASK32
    w[d] ^= w[a]
    w[d] = rotl32(w[d], 8)
    w[c] = (w[c] + w[d]) & MASK32
    w[b] ^= w[c]
    w[b] = rotl32(w[b], 7)


def round_pair(w: list[int]) -> None:
    quarter_round(w, 0, 4, 8, 12)
    quarter_round(w, 1, 5, 9, 13)
    quarter_round(w, 2, 6, 10, 14)
    quarter_round(w, 3, 7, 11, 15)
    quarter_round(w, 0, 5, 10, 15)
    quarter_round(w, 1, 6, 11, 12)
    quarter_round(w, 2, 7, 8, 13)
    quarter_round(w, 3, 4, 9, 14)


def chacha_rounds(b: bytes, pairs: int) -> bytes:
    w = list(struct.unpack("<16I", b))
    for _ in range(pairs):
        round_pair(w)
    return struct.pack("<16I", *w)


def add_quads(a: bytes, b: bytes) -> bytes:
    qa = struct.unpack("<8Q", a)
    qb = struct.unpack("<8Q", b)
    return struct.pack("<8Q", *((x + y) & MASK64 for x, y in zip(qa, qb)))


def mix_in(h: bytes, s: bytes) -> bytes:
    out = bytearray(h)
    for idx in range(0, len(s), 64):
        chunk = s[idx : idx + 64]
        for j, byte in enumerate(reversed(chunk)):
            out[j] ^= byte
        out = bytearray(chacha_rounds(bytes(out), 4))
    return bytes(out)


def hash_filepath_v2(key64: int, filepath: bytes) -> bytes:
    init = struct.pack("<8Q", key64, len(filepath), 0, 0, 0, 0, 0, 0)
    h = mix_in(chacha_rounds(init, 2), filepath)
    tmp = bytearray(add_quads(h, chacha_rounds(h, 4)))
    q0 = struct.unpack_from("<Q", tmp, 0)[0] ^ len(filepath)
    struct.pack_into("<Q", tmp, 0, q0)
    key = chacha_rounds(bytes(tmp), 4)
    out = bytearray()
    for idx in range(0, len(filepath), 64):
        chunk = filepath[idx : idx + 64]
        k = key[: len(chunk)][::-1]
        out.extend(a ^ b for a, b in zip(chunk, k))
    return bytes(out)


def decrypt_v2(key64: int, filepath: bytes, data: bytes) -> bytes:
    init = struct.pack("<8Q", key64, len(filepath), 0, 0, 0, 0, 0, 0)
    h = mix_in(chacha_rounds(init, 2), filepath)
    tmp = bytearray(add_quads(h, chacha_rounds(h, 4)))
    q0 = struct.unpack_from("<Q", tmp, 0)[0] ^ ((key64 + len(data)) & MASK64)
    struct.pack_into("<Q", tmp, 0, q0)
    key = chacha_rounds(bytes(tmp), 4)
    krev = key[::-1]
    n = len(data)
    full = n // 64
    rem = n % 64
    out = bytearray(n)
    if full:
        ks = krev * full
        # Fast int XOR for full blocks.
        d_int = int.from_bytes(data[: full * 64], "big")
        k_int = int.from_bytes(ks, "big")
        out[: full * 64] = (d_int ^ k_int).to_bytes(full * 64, "big")
    if rem:
        kr = key[:rem][::-1]
        off = full * 64
        out[off:] = bytes(a ^ b for a, b in zip(data[off:], kr))
    return bytes(out)


def zstd_decompress(data: bytes) -> bytes:
    try:
        from compression import zstd as stdlib_zstd  # type: ignore[import-not-found]

        return stdlib_zstd.decompress(data)
    except Exception:
        pass
    try:
        import zstandard  # type: ignore[import-not-found]

        return zstandard.ZstdDecompressor().decompress(data)
    except Exception:
        pass
    proc = subprocess.run(
        ["zstd", "-d", "-q", "-c"],
        input=data,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=True,
    )
    return proc.stdout


def load_known_filepaths(files_rs: pathlib.Path) -> list[bytes]:
    text = files_rs.read_text(encoding="utf-8")
    return [m.group(1).encode("ascii") for m in re.finditer(r'b"([^"]+)"', text)]


def classify_dds(data: bytes) -> str:
    if len(data) < 128 or data[:4] != b"DDS ":
        return f"invalid(len={len(data)})"
    dw_size, dw_flags, height, width = struct.unpack_from("<4I", data, 4)
    # DDS_PIXELFORMAT starts at offset 76 (size 32).
    pf_size, pf_flags = struct.unpack_from("<2I", data, 76)
    fourcc = data[84:88]
    rgb_bits, rmask, gmask, bmask, amask = struct.unpack_from("<5I", data, 88)
    mip_count = struct.unpack_from("<I", data, 28)[0]
    if pf_flags & 0x4:  # DDPF_FOURCC
        fc = fourcc.decode("latin1", errors="replace").strip("\0")
        if fc == "DX10" and len(data) >= 148:
            dxgi_fmt = struct.unpack_from("<I", data, 128)[0]
            return f"DX10(dxgiFormat={dxgi_fmt},mips={mip_count})"
        return f"FOURCC({fc},mips={mip_count})"
    if pf_flags & 0x40:  # DDPF_RGB
        return (
            f"UNCOMPRESSED({rgb_bits}bpp,"
            f"R={rmask:#x},G={gmask:#x},B={bmask:#x},A={amask:#x},mips={mip_count})"
        )
    return f"OTHER(pf_flags={pf_flags:#x},bits={rgb_bits},mips={mip_count})"


def analyze_shader_stats(hlsl_bytes: bytes) -> dict[str, object]:
    text = hlsl_bytes.decode("utf-8", errors="replace")
    # Extract only entry-point-like function names and keyword statistics (no source).
    entries = re.findall(
        r"\b(?:struct\s+\w+|float4\s+(\w+)\s*\(|void\s+(\w+)\s*\()", text
    )
    fn_names = sorted({a or b for a, b in entries if (a or b)})
    cbuffers = len(re.findall(r"\bcbuffer\b", text))
    textures = len(re.findall(r"\bTexture2D\b|\bTextureCube\b|\bTexture3D\b", text))
    samplers = len(re.findall(r"\bSamplerState\b", text))
    return {
        "bytes": len(hlsl_bytes),
        "lines": text.count("\n") + 1,
        "cbuffers": cbuffers,
        "textures": textures,
        "samplers": samplers,
        "function_names": fn_names,
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe", type=pathlib.Path)
    parser.add_argument(
        "--files-rs",
        type=pathlib.Path,
        default=pathlib.Path("/opt/modlunky2/crates/ml2_assets/src/files.rs"),
    )
    parser.add_argument(
        "--report",
        type=pathlib.Path,
        default=pathlib.Path("build/audit/assets_report.txt"),
    )
    args = parser.parse_args()

    entries: list[tuple[int, int, bytes, bool, int, int]] = []
    key = 0
    with args.exe.open("rb") as fh:
        fh.seek(BUNDLE_OFFSET)
        while True:
            hdr = fh.read(8)
            if len(hdr) < 8:
                break
            data_len, fp_len = struct.unpack("<II", hdr)
            if data_len == 0 and fp_len == 0:
                end_off = fh.tell()
                break
            fp_hash = fh.read(fp_len)
            is_enc = fh.read(1)[0] == 1
            asset_off = fh.tell()
            asset_len = data_len - 1
            fh.seek(asset_len, 1)
            key = xnasamx(key, data_len)
            entries.append((data_len, fp_len, fp_hash, is_enc, asset_off, asset_len))

    end_rva = TEXT_RVA + (end_off - TEXT_FILE_OFF)
    end_va = IMAGE_BASE + end_rva
    enc_count = sum(1 for e in entries if e[3])
    plain_count = len(entries) - enc_count

    lines = [
        f"Bundle offset: 0x{BUNDLE_OFFSET:x}..0x{end_off:x}",
        f"Bundle end RVA: 0x{end_rva:x} (VA: 0x{end_va:x})",
        f"Total entries: {len(entries)} (encrypted+zstd: {enc_count}, plain: {plain_count})",
    ]

    if not args.files_rs.is_file():
        lines.append(f"NOTE: known filepath table not found at {args.files_rs}")
        report = "\n".join(lines) + "\n"
        print(report, end="")
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(report, encoding="utf-8")
        return 0

    known = load_known_filepaths(args.files_rs)
    registry: dict[bytes, bytes] = {}
    for fp in known:
        registry[hash_filepath_v2(key, fp)] = fp

    ext_counts: collections.Counter[str] = collections.Counter()
    dds_formats: collections.Counter[str] = collections.Counter()
    resolved = 0
    unresolved = 0
    shader_stats: dict[str, object] | None = None
    decompress_errors = 0

    with args.exe.open("rb") as fh:
        for data_len, fp_len, fp_hash, is_enc, asset_off, asset_len in entries:
            fp = registry.get(fp_hash)
            if fp is None:
                stripped = fp_hash.rstrip(b"\0")
                fp = registry.get(stripped)
            if fp is None:
                unresolved += 1
                continue
            resolved += 1
            fp_str = fp.decode("ascii", errors="replace")
            ext = pathlib.PurePosixPath(fp_str).suffix.lower() or "(none)"
            ext_counts[ext] += 1

            need_payload = ext == ".dds" or fp_str.lower() == "shaders.hlsl"
            if not need_payload:
                continue

            fh.seek(asset_off)
            raw = fh.read(asset_len)
            if is_enc:
                dec = decrypt_v2(key, fp, raw)
                try:
                    payload = zstd_decompress(dec)
                except Exception as exc:
                    decompress_errors += 1
                    if ext == ".dds":
                        dds_formats[f"zstd_error({type(exc).__name__})"] += 1
                    continue
            else:
                payload = raw

            if ext == ".dds":
                dds_formats[classify_dds(payload)] += 1
            elif fp_str.lower() == "shaders.hlsl":
                shader_stats = analyze_shader_stats(payload)

    lines.append(f"Resolved filepaths: {resolved} (unresolved: {unresolved})")
    lines.append("Counts by extension:")
    for ext, cnt in sorted(ext_counts.items()):
        lines.append(f"  {ext}: {cnt}")
    lines.append("DDS pixel formats:")
    for fmt, cnt in dds_formats.most_common():
        lines.append(f"  {fmt}: {cnt}")
    if decompress_errors:
        lines.append(f"Decompression errors: {decompress_errors}")
    if shader_stats:
        lines.append(
            "shaders.hlsl: "
            f"{shader_stats['bytes']} bytes, {shader_stats['lines']} lines, "
            f"{shader_stats['cbuffers']} cbuffers, "
            f"{shader_stats['textures']} textures, "
            f"{shader_stats['samplers']} samplers"
        )
        lines.append(
            "shaders.hlsl functions: "
            + ", ".join(shader_stats["function_names"])  # type: ignore[arg-type]
        )
    else:
        lines.append("shaders.hlsl: not resolved/found")

    report = "\n".join(lines) + "\n"
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(report, encoding="utf-8")
    print(report, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
