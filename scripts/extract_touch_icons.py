#!/usr/bin/env python3
"""Clean-room build-time touch icon extractor for Spelunky 2 (BYOC).

Reads the user's read-only Spel2.exe embedded asset bundle strictly in memory,
extracts verified uncompressed 32-bit DDS HUD/item tiles (decoding R/G/B/A from
DDS header masks), crops each sprite tightly with uniform transparent padding,
and writes lossless RGBA PNG files into the gitignored output directory.
"""

from __future__ import annotations

import argparse
import pathlib
import struct
import sys
import zlib

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import audit_assets as aa  # noqa: E402

# (output_name, bundle_path, chunk_size, x0, y0, x1, y1)
# Coordinates verified against modlunky2 sprite definitions and in-memory alpha coverage.
TILE_SPECS: tuple[tuple[str, bytes, int, int, int, int, int], ...] = (
    ("jump", b"Data/Textures/items.DDS", 128, 7, 2, 8, 3),            # spring_shoes
    ("whip", b"Data/Textures/char_yellow.DDS", 128, 10, 12, 11, 13),  # whip_1
    ("bomb", b"Data/Textures/items.DDS", 128, 0, 5, 1, 6),            # bomb
    ("rope", b"Data/Textures/char_yellow.DDS", 128, 12, 9, 13, 10),   # rope_coiled
    ("door", b"Data/Textures/floor_cave.DDS", 128, 8, 6, 10, 8),      # door2
    ("run", b"Data/Textures/items.DDS", 128, 6, 2, 7, 3),             # spike_shoes
    ("journal", b"Data/Textures/hud.DDS", 32, 14, 10, 16, 12),        # hud_note
    ("lt", b"Data/Textures/items.DDS", 128, 3, 2, 4, 3),              # compass
)


def _mask_shift_bits(mask: int) -> tuple[int, int]:
    if mask == 0:
        return 0, 0
    shift = (mask & -mask).bit_length() - 1
    bits = (mask >> shift).bit_length()
    return shift, bits


def _channel_val(pixel: int, mask: int, shift: int, bits: int) -> int:
    if bits == 0:
        return 255
    v = (pixel & mask) >> shift
    if bits == 8:
        return v
    max_v = (1 << bits) - 1
    return (v * 255 + max_v // 2) // max_v


def write_rgba_png(path: pathlib.Path, width: int, height: int, rgba: bytes) -> None:
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    stride = width * 4
    raw = bytearray((stride + 1) * height)
    for y in range(height):
        dst_off = y * (stride + 1)
        raw[dst_off] = 0  # filter type 0 (None)
        src_off = y * stride
        raw[dst_off + 1 : dst_off + 1 + stride] = rgba[src_off : src_off + stride]

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)  # 8-bit RGBA
    png = bytearray(b"\x89PNG\r\n\x1a\n")
    png.extend(chunk(b"IHDR", ihdr))
    png.extend(chunk(b"IDAT", zlib.compress(bytes(raw), level=9)))
    png.extend(chunk(b"IEND", b""))
    path.write_bytes(bytes(png))


def decode_dds_tile_to_rgba(
    dds: bytes,
    x0: int,
    y0: int,
    x1: int,
    y1: int,
) -> tuple[int, int, bytearray]:
    if len(dds) < 128 or dds[:4] != b"DDS ":
        raise ValueError("Invalid DDS header")
    height, width = struct.unpack_from("<II", dds, 12)
    pf_flags, fourcc, bpp = struct.unpack_from("<I4sI", dds, 80)
    if fourcc != b"\x00\x00\x00\x00" or bpp != 32 or not (pf_flags & 0x40):
        raise ValueError(f"Unsupported DDS format (flags={pf_flags:#x}, fourcc={fourcc!r}, bpp={bpp})")
    rmask, gmask, bmask, amask = struct.unpack_from("<4I", dds, 92)
    rs, rb = _mask_shift_bits(rmask)
    gs, gb = _mask_shift_bits(gmask)
    bs, bb = _mask_shift_bits(bmask)
    as_, ab = _mask_shift_bits(amask)

    if x0 < 0 or y0 < 0 or x1 > width or y1 > height or x1 <= x0 or y1 <= y0:
        raise ValueError(f"Tile ({x0},{y0})-({x1},{y1}) out of bounds for {width}x{height} DDS")

    tw = x1 - x0
    th = y1 - y0
    out = bytearray(tw * th * 4)
    pix_data = memoryview(dds)[128:]
    for ty in range(th):
        src_row_off = ((y0 + ty) * width + x0) * 4
        dst_row_off = ty * tw * 4
        # Fast path for standard BGRA8 (matches Spelunky 2 stock textures)
        if (
            rmask == 0x00FF0000
            and gmask == 0x0000FF00
            and bmask == 0x000000FF
            and amask == 0xFF000000
        ):
            row = pix_data[src_row_off : src_row_off + tw * 4]
            out[dst_row_off : dst_row_off + tw * 4 : 4] = row[2::4]
            out[dst_row_off + 1 : dst_row_off + tw * 4 : 4] = row[1::4]
            out[dst_row_off + 2 : dst_row_off + tw * 4 : 4] = row[0::4]
            out[dst_row_off + 3 : dst_row_off + tw * 4 : 4] = row[3::4]
        else:
            for tx in range(tw):
                px = struct.unpack_from("<I", pix_data, src_row_off + tx * 4)[0]
                di = dst_row_off + tx * 4
                out[di] = _channel_val(px, rmask, rs, rb)
                out[di + 1] = _channel_val(px, gmask, gs, gb)
                out[di + 2] = _channel_val(px, bmask, bs, bb)
                out[di + 3] = _channel_val(px, amask, as_, ab)
    return tw, th, out


def crop_and_pad_square(
    width: int,
    height: int,
    rgba: bytearray,
    alpha_thresh: int = 16,
    pad_fraction: float = 0.10,
) -> tuple[int, int, bytes]:
    min_x, min_y = width, height
    max_x, max_y = -1, -1
    for y in range(height):
        row_off = y * width * 4
        for x in range(width):
            if rgba[row_off + x * 4 + 3] > alpha_thresh:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y

    if max_x < min_x or max_y < min_y:
        raise ValueError("Extracted tile has zero visible pixels above alpha threshold")

    crop_w = max_x - min_x + 1
    crop_h = max_y - min_y + 1
    max_dim = max(crop_w, crop_h)
    # Place tight crop inside a square canvas with ~pad_fraction transparent margin per side
    side = max(1, int(round(max_dim / max(0.2, 1.0 - 2.0 * pad_fraction))))
    off_x = (side - crop_w) // 2
    off_y = (side - crop_h) // 2

    canvas = bytearray(side * side * 4)
    for y in range(crop_h):
        src_off = ((min_y + y) * width + min_x) * 4
        dst_off = ((off_y + y) * side + off_x) * 4
        canvas[dst_off : dst_off + crop_w * 4] = rgba[src_off : src_off + crop_w * 4]
    return side, side, bytes(canvas)


def index_bundle(exe_path: pathlib.Path) -> tuple[int, list[tuple[bytes, bool, int, int]]]:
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
    return key, entries


LAUNCHER_ICON_SPEC: tuple[bytes, int, int, int, int, int] = (
    b"Data/Textures/char_gold.DDS", 128, 10, 11, 11, 12  # Au ghost_stun
)


def scale_rgba_bilinear(
    src_w: int,
    src_h: int,
    src: bytes,
    dst_w: int,
    dst_h: int,
) -> bytearray:
    out = bytearray(dst_w * dst_h * 4)
    if src_w <= 0 or src_h <= 0 or dst_w <= 0 or dst_h <= 0:
        return out
    x_scale = src_w / dst_w
    y_scale = src_h / dst_h
    for dy in range(dst_h):
        sy = (dy + 0.5) * y_scale - 0.5
        y0 = max(0, min(src_h - 1, int(sy)))
        y1 = min(src_h - 1, y0 + 1)
        fy = max(0.0, min(1.0, sy - y0))
        inv_fy = 1.0 - fy
        for dx in range(dst_w):
            sx = (dx + 0.5) * x_scale - 0.5
            x0 = max(0, min(src_w - 1, int(sx)))
            x1 = min(src_w - 1, x0 + 1)
            fx = max(0.0, min(1.0, sx - x0))
            inv_fx = 1.0 - fx

            i00 = (y0 * src_w + x0) * 4
            i10 = (y0 * src_w + x1) * 4
            i01 = (y1 * src_w + x0) * 4
            i11 = (y1 * src_w + x1) * 4

            w00 = inv_fx * inv_fy
            w10 = fx * inv_fy
            w01 = inv_fx * fy
            w11 = fx * fy

            a00, a10, a01, a11 = src[i00 + 3], src[i10 + 3], src[i01 + 3], src[i11 + 3]
            a_sum = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11
            di = (dy * dst_w + dx) * 4
            if a_sum <= 0.5:
                continue
            # Premultiplied-alpha filtering prevents dark fringes around sprite edges.
            for ch in range(3):
                c_num = (
                    src[i00 + ch] * a00 * w00
                    + src[i10 + ch] * a10 * w10
                    + src[i01 + ch] * a01 * w01
                    + src[i11 + ch] * a11 * w11
                )
                out[di + ch] = max(0, min(255, int(round(c_num / a_sum))))
            out[di + 3] = max(0, min(255, int(round(a_sum))))
    return out


def compose_adaptive_foreground(
    src_w: int,
    src_h: int,
    src_rgba: bytes,
    canvas_size: int = 432,
    icon_size: int = 264,
) -> bytes:
    scaled = scale_rgba_bilinear(src_w, src_h, src_rgba, icon_size, icon_size)
    canvas = bytearray(canvas_size * canvas_size * 4)
    ox = (canvas_size - icon_size) // 2
    oy = (canvas_size - icon_size) // 2
    shadow_dy = max(2, canvas_size // 54)

    # Pass 1: subtle soft dark drop shadow behind sprite
    for y in range(icon_size):
        cy = oy + y + shadow_dy
        if not (0 <= cy < canvas_size):
            continue
        for x in range(icon_size):
            sa = scaled[(y * icon_size + x) * 4 + 3]
            if sa == 0:
                continue
            cx = ox + x
            di = (cy * canvas_size + cx) * 4
            canvas[di + 3] = min(255, max(canvas[di + 3], (sa * 125) // 255))

    # Pass 2: alpha-over golden sprite on top of shadow
    for y in range(icon_size):
        cy = oy + y
        for x in range(icon_size):
            si = (y * icon_size + x) * 4
            sa = scaled[si + 3]
            if sa == 0:
                continue
            di = (cy * canvas_size + ox + x) * 4
            src_a = sa / 255.0
            dst_a = canvas[di + 3] / 255.0
            out_a = src_a + dst_a * (1.0 - src_a)
            if out_a <= 0.0:
                continue
            for ch in range(3):
                c = (scaled[si + ch] * src_a + canvas[di + ch] * dst_a * (1.0 - src_a)) / out_a
                canvas[di + ch] = max(0, min(255, int(round(c))))
            canvas[di + 3] = max(0, min(255, int(round(out_a * 255.0))))
    return bytes(canvas)


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract Spelunky 2 touch icons from Spel2.exe in memory")
    parser.add_argument("--exe", type=pathlib.Path, default=pathlib.Path("/input/spelunky2/Spel2.exe"))
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path("build/android/touch_icons"))
    parser.add_argument(
        "--launcher-icon-out",
        type=pathlib.Path,
        default=pathlib.Path("build/android/launcher_icon/ic_launcher_fg.png"),
        help="Optional output path for the 432x432 Android adaptive launcher icon foreground PNG",
    )
    parser.add_argument("--force", action="store_true", help="Re-extract even if outputs are up to date")
    args = parser.parse_args()

    if not args.exe.is_file():
        sys.stderr.write(f"[extract_touch_icons] ERROR: Spel2.exe not found at {args.exe}\n")
        return 1

    self_mtime = pathlib.Path(__file__).stat().st_mtime
    exe_mtime = args.exe.stat().st_mtime
    expected = [args.out / f"{spec[0]}.png" for spec in TILE_SPECS]
    if args.launcher_icon_out is not None:
        expected.append(args.launcher_icon_out)
    if not args.force and all(
        p.is_file() and p.stat().st_size > 0 and p.stat().st_mtime >= exe_mtime and p.stat().st_mtime >= self_mtime
        for p in expected
    ):
        print(f"[extract_touch_icons] up to date: {args.out} ({len(TILE_SPECS)} icons + launcher icon)")
        return 0

    args.out.mkdir(parents=True, exist_ok=True)
    key, entries = index_bundle(args.exe)

    # Cache decrypted DDS sheets in memory so sheets referenced multiple times are decoded once.
    sheet_cache: dict[bytes, bytes] = {}
    with args.exe.open("rb") as fh:
        def load_sheet(bundle_path: bytes) -> bytes | None:
            if bundle_path in sheet_cache:
                return sheet_cache[bundle_path]
            target_hash = aa.hash_filepath_v2(key, bundle_path)
            found: bytes | None = None
            for fp_hash, is_enc, asset_off, asset_len in entries:
                if fp_hash == target_hash or fp_hash.rstrip(b"\0") == target_hash:
                    fh.seek(asset_off)
                    raw = fh.read(asset_len)
                    found = aa.zstd_decompress(aa.decrypt_v2(key, bundle_path, raw)) if is_enc else raw
                    break
            if found is not None:
                sheet_cache[bundle_path] = found
            return found

        for name, bundle_path, chunk_sz, c0, r0, c1, r1 in TILE_SPECS:
            dds = load_sheet(bundle_path)
            if dds is None:
                sys.stderr.write(
                    f"[extract_touch_icons] ERROR: {bundle_path.decode('ascii', 'replace')} not found in {args.exe}\n"
                )
                return 1
            tw, th, rgba = decode_dds_tile_to_rgba(
                dds, c0 * chunk_sz, r0 * chunk_sz, c1 * chunk_sz, r1 * chunk_sz
            )
            sw, sh, sq_rgba = crop_and_pad_square(tw, th, rgba)
            out_path = args.out / f"{name}.png"
            write_rgba_png(out_path, sw, sh, sq_rgba)
            print(f"[extract_touch_icons] wrote {out_path} ({sw}x{sh}, {out_path.stat().st_size} bytes)")

        if args.launcher_icon_out is not None:
            l_path, l_chunk, lc0, lr0, lc1, lr1 = LAUNCHER_ICON_SPEC
            dds = load_sheet(l_path)
            if dds is None:
                sys.stderr.write(
                    f"[extract_touch_icons] ERROR: {l_path.decode('ascii', 'replace')} not found in {args.exe}\n"
                )
                return 1
            tw, th, rgba = decode_dds_tile_to_rgba(
                dds, lc0 * l_chunk, lr0 * l_chunk, lc1 * l_chunk, lr1 * l_chunk
            )
            sw, sh, sq_rgba = crop_and_pad_square(tw, th, rgba, alpha_thresh=16, pad_fraction=0.04)
            fg_rgba = compose_adaptive_foreground(sw, sh, sq_rgba, canvas_size=432, icon_size=264)
            args.launcher_icon_out.parent.mkdir(parents=True, exist_ok=True)
            write_rgba_png(args.launcher_icon_out, 432, 432, fg_rgba)
            print(
                f"[extract_touch_icons] wrote launcher icon {args.launcher_icon_out} "
                f"(432x432, {args.launcher_icon_out.stat().st_size} bytes)"
            )

    print(f"[extract_touch_icons] OK ({len(TILE_SPECS)} icons extracted to {args.out})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
