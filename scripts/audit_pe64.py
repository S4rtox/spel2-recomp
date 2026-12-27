#!/usr/bin/env python3
"""Clean-room PE64 auditor for Spel2.exe.

Reads a PE32+ (AMD64) image strictly read-only and emits ONLY addresses,
hashes, sizes, and symbol labels (never instruction bytes or extracted data):
  - metadata/supported_builds.json (upserted by SHA-256)
  - metadata/symbols/imports.tsv   (iat_va<TAB>dll<TAB>name_or_ordinal)
  - metadata/symbols/exports.tsv   (va<TAB>kind<TAB>mangled<TAB>demangled)

Usage:
  python3 scripts/audit_pe64.py /input/spelunky2/Spel2.exe [--code-start-rva 0x227e7ee0]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import shutil
import struct
import subprocess
import sys
from collections import OrderedDict


def u16(d: bytes, o: int) -> int:
    return struct.unpack_from("<H", d, o)[0]


def u32(d: bytes, o: int) -> int:
    return struct.unpack_from("<I", d, o)[0]


def u64(d: bytes, o: int) -> int:
    return struct.unpack_from("<Q", d, o)[0]


class PE64:
    def __init__(self, path: pathlib.Path) -> None:
        self.path = path
        self.file_size = path.stat().st_size
        h = hashlib.sha256()
        with path.open("rb") as fh:
            for chunk in iter(lambda: fh.read(4 * 1024 * 1024), b""):
                h.update(chunk)
        self.sha256 = h.hexdigest()

        self.fh = path.open("rb")
        hdr = self.fh.read(8192)
        if hdr[:2] != b"MZ":
            raise ValueError("missing MZ header")
        e_lfanew = u32(hdr, 0x3C)
        if hdr[e_lfanew : e_lfanew + 4] != b"PE\0\0":
            raise ValueError("missing PE signature")
        fh_off = e_lfanew + 4
        self.machine = u16(hdr, fh_off)
        if self.machine != 0x8664:
            raise ValueError(f"expected AMD64 (0x8664), got {self.machine:#x}")
        self.nsec = u16(hdr, fh_off + 2)
        self.timestamp = u32(hdr, fh_off + 4)
        opt_size = u16(hdr, fh_off + 16)
        oh = fh_off + 20
        magic = u16(hdr, oh)
        if magic != 0x20B:
            raise ValueError(f"expected PE32+ (0x20B), got {magic:#x}")
        self.entry_rva = u32(hdr, oh + 16)
        self.image_base = u64(hdr, oh + 24)
        self.image_size = u32(hdr, oh + 56)
        self.headers_size = u32(hdr, oh + 60)
        ndirs = u32(hdr, oh + 108)
        self.dirs = [
            (u32(hdr, oh + 112 + i * 8), u32(hdr, oh + 116 + i * 8))
            for i in range(min(ndirs, 16))
        ]
        self.sections: list[tuple[str, int, int, int, int, int]] = []
        sh = oh + opt_size
        for i in range(self.nsec):
            o = sh + i * 40
            name = hdr[o : o + 8].rstrip(b"\0").decode("latin1")
            vsize, va, rsize, rptr = struct.unpack_from("<IIII", hdr, o + 8)
            chars = u32(hdr, o + 36)
            self.sections.append((name, va, vsize, rptr, rsize, chars))

    def close(self) -> None:
        self.fh.close()

    def rva_to_off(self, rva: int) -> int:
        for _, va, vsize, rptr, rsize, _ in self.sections:
            if va <= rva < va + max(vsize, rsize):
                return rptr + (rva - va)
        if rva < self.headers_size:
            return rva
        raise ValueError(f"RVA {rva:#x} not mapped in file")

    def read_at_rva(self, rva: int, size: int) -> bytes:
        self.fh.seek(self.rva_to_off(rva))
        return self.fh.read(size)

    def read_cstr(self, rva: int, limit: int = 1024) -> str:
        data = self.read_at_rva(rva, limit)
        nul = data.find(b"\0")
        if nul != -1:
            data = data[:nul]
        return data.decode("latin1")

    def imports(self) -> list[tuple[int, str, str]]:
        rva, size = self.dirs[1]
        if not size:
            return []
        desc_data = self.read_at_rva(rva, size)
        out: list[tuple[int, str, str]] = []
        for off in range(0, len(desc_data) - 19, 20):
            ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", desc_data, off)
            if not name_rva:
                break
            dll = self.read_cstr(name_rva)
            tbl_rva = ilt or iat
            slot_rva = iat
            self.fh.seek(self.rva_to_off(tbl_rva))
            while True:
                raw = self.fh.read(8)
                if len(raw) < 8:
                    break
                val = struct.unpack("<Q", raw)[0]
                if not val:
                    break
                if val & (1 << 63):
                    sym = f"#{val & 0xFFFF}"
                else:
                    sym = self.read_cstr((val & 0xFFFFFFFF) + 2)
                out.append((self.image_base + slot_rva, dll, sym))
                slot_rva += 8
                # Restore file pointer for next ILT entry (read_cstr seeks).
                tbl_rva += 8
                self.fh.seek(self.rva_to_off(tbl_rva))
        return out

    def exports(self) -> list[tuple[int, int, str | None]]:
        rva, size = self.dirs[0]
        if not size:
            return []
        d = self.read_at_rva(rva, 40)
        base = u32(d, 16)
        nfuncs = u32(d, 20)
        nnames = u32(d, 24)
        funcs_rva = u32(d, 28)
        names_rva = u32(d, 32)
        ords_rva = u32(d, 36)

        funcs_raw = self.read_at_rva(funcs_rva, nfuncs * 4)
        names_raw = self.read_at_rva(names_rva, nnames * 4)
        ords_raw = self.read_at_rva(ords_rva, nnames * 2)

        by_idx: dict[int, str] = {}
        for i in range(nnames):
            name_rva = u32(names_raw, i * 4)
            ord_idx = u16(ords_raw, i * 2)
            by_idx[ord_idx] = self.read_cstr(name_rva)

        out: list[tuple[int, int, str | None]] = []
        for i in range(nfuncs):
            frva = u32(funcs_raw, i * 4)
            if frva:
                # Skip forwarded exports inside the export directory itself.
                if rva <= frva < rva + size:
                    continue
                out.append((frva, base + i, by_idx.get(i)))
        return out

    def pdata_stats(self) -> tuple[int, int, int, int, int]:
        """Return (total, primary, chained, min_begin_rva, max_end_rva)."""
        rva, size = self.dirs[3]
        if not size:
            return (0, 0, 0, 0, 0)
        raw = self.read_at_rva(rva, size)
        total = 0
        primary = 0
        chained = 0
        min_b = 0xFFFFFFFF
        max_e = 0
        for off in range(0, len(raw) - 11, 12):
            b, e, u = struct.unpack_from("<III", raw, off)
            if not b and not e:
                continue
            total += 1
            if b < min_b:
                min_b = b
            if e > max_e:
                max_e = e
            if u & 1:
                chained += 1
            else:
                try:
                    info_byte = self.read_at_rva(u, 1)[0]
                    flags = info_byte >> 3
                    if flags & 4:  # UNW_FLAG_CHAININFO
                        chained += 1
                    else:
                        primary += 1
                except ValueError:
                    primary += 1
        return (total, primary, chained, 0 if total == 0 else min_b, max_e)

    def section_of_rva(self, rva: int) -> str | None:
        for name, va, vsize, _rptr, rsize, _chars in self.sections:
            if va <= rva < va + max(vsize, rsize):
                return name
        return None

    def dir64_code_relocs(
        self, code_start_rva: int, text_end_rva: int
    ) -> tuple[dict[str, int], int, set[int], dict[str, list[int]]]:
        """Return (counts_by_src_section, unaligned_count, unique_code_vas, special_vas_by_sec)."""
        rel_rva, rel_size = self.dirs[5]
        if not rel_size:
            return ({}, 0, set(), {})
        rel = self.read_at_rva(rel_rva, rel_size)
        code_lo = self.image_base + code_start_rva
        code_hi = self.image_base + text_end_rva
        counts: dict[str, int] = {}
        unaligned = 0
        targets: set[int] = set()
        special: dict[str, list[int]] = {}
        pos = 0
        while pos + 8 <= len(rel):
            page_rva, blk_sz = struct.unpack_from("<II", rel, pos)
            if blk_sz == 0:
                break
            n = (blk_sz - 8) // 2
            for i in range(n):
                ent = u16(rel, pos + 8 + i * 2)
                if (ent >> 12) != 10:  # IMAGE_REL_BASED_DIR64
                    continue
                loc_rva = page_rva + (ent & 0xFFF)
                sname = self.section_of_rva(loc_rva)
                if sname is None:
                    continue
                raw = self.read_at_rva(loc_rva, 8)
                if len(raw) < 8:
                    continue
                target = struct.unpack("<Q", raw)[0]
                if code_lo <= target < code_hi:
                    counts[sname] = counts.get(sname, 0) + 1
                    if loc_rva % 8 != 0:
                        unaligned += 1
                    targets.add(target)
                    if sname in (".tls", ".00cfg"):
                        special.setdefault(sname, []).append(target)
            pos += blk_sz
        for sname in special:
            special[sname] = sorted(set(special[sname]))
        return (counts, unaligned, targets, special)

    def scan_static_lib_indicators(
        self, code_start_rva: int, text_end_rva: int
    ) -> list[tuple[str, int, int]]:
        """Scan real .text code region and .rdata for static compression/hash constants."""
        code_bytes = self.read_at_rva(code_start_rva, text_end_rva - code_start_rva)
        rdata_sec = next((s for s in self.sections if s[0] == ".rdata"), None)
        rdata_bytes = self.read_at_rva(rdata_sec[1], rdata_sec[4]) if rdata_sec else b""
        checks: tuple[tuple[str, bytes], ...] = (
            ("zstd frame magic 0xFD2FB528", struct.pack("<I", 0xFD2FB528)),
            ("zstd dict magic 0xEC30A437", struct.pack("<I", 0xEC30A437)),
            ("xxHash64 prime 0x9E3779B185EBCA87", struct.pack("<Q", 0x9E3779B185EBCA87)),
            ("NASAM mult 0x9E6C63D0676A9A99", struct.pack("<Q", 0x9E6C63D0676A9A99)),
            ("ChaCha constant", b"expand 32-byte k"),
            ("CRC32 poly 0xEDB88320", struct.pack("<I", 0xEDB88320)),
            ("SHA-256 IV 0x6A09E667", struct.pack("<I", 0x6A09E667)),
            ("LZ4 frame magic 0x184D2204", struct.pack("<I", 0x184D2204)),
            ("zlib inflate string", b"incorrect data check"),
            ("zlib distance string", b"invalid distance too far back"),
        )
        found: list[tuple[str, int, int]] = []
        for label, pat in checks:
            c_code = code_bytes.count(pat)
            c_rdata = rdata_bytes.count(pat)
            if c_code or c_rdata:
                found.append((label, c_code, c_rdata))
        return found


def demangle_msvc(names: list[str]) -> dict[str, str]:
    result: dict[str, str] = {}
    tool = shutil.which("llvm-undname")
    if not tool or not names:
        return result
    # Check if any names are MSVC-mangled.
    mangled = [n for n in names if n.startswith("?")]
    if not mangled:
        return result
    proc = subprocess.run(
        [tool, "--no-calling-convention"],
        input="\n".join(mangled) + "\n",
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    lines = proc.stdout.splitlines()
    if len(lines) == len(mangled):
        for orig, dem in zip(mangled, lines):
            result[orig] = dem.strip()
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe", type=pathlib.Path)
    parser.add_argument("--symbols-dir", type=pathlib.Path, default=pathlib.Path("metadata/symbols"))
    parser.add_argument("--builds-json", type=pathlib.Path, default=pathlib.Path("metadata/supported_builds.json"))
    parser.add_argument("--code-start-rva", type=lambda s: int(s, 0), default=None)
    args = parser.parse_args()

    pe = PE64(args.exe)
    try:
        imports = pe.imports()
        exports = pe.exports()
        pdata_total, pdata_primary, pdata_chained, min_b, max_e = pe.pdata_stats()
        code_start_rva = args.code_start_rva if args.code_start_rva is not None else min_b
        text_sec = next((s for s in pe.sections if s[0] == ".text"), None)
        text_end_rva = (text_sec[1] + text_sec[2]) if text_sec else 0
        dir64_counts, dir64_unaligned, dir64_targets, dir64_special = pe.dir64_code_relocs(
            code_start_rva, text_end_rva
        )
        static_indicators = pe.scan_static_lib_indicators(code_start_rva, text_end_rva)
    finally:
        pe.close()

    # Group imports by DLL preserving order.
    by_dll: OrderedDict[str, list[str]] = OrderedDict()
    for _, dll, sym in imports:
        by_dll.setdefault(dll, []).append(sym)

    args.symbols_dir.mkdir(parents=True, exist_ok=True)
    imp_path = args.symbols_dir / "imports.tsv"
    with imp_path.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write("iat_va\tdll\tname_or_ordinal\n")
        for iat_va, dll, sym in imports:
            fh.write(f"{iat_va:08X}\t{dll}\t{sym}\n")

    exp_names = [n for _, _, n in exports if n]
    demangled = demangle_msvc(exp_names)
    exp_path = args.symbols_dir / "exports.tsv"
    text_sec = next((s for s in pe.sections if s[0] == ".text"), None)
    text_end_rva = (text_sec[1] + text_sec[2]) if text_sec else 0
    with exp_path.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write("va\tkind\tmangled\tdemangled\n")
        for frva, ordinal, name in exports:
            va = pe.image_base + frva
            kind = "func" if code_start_rva <= frva < text_end_rva else "data"
            mangled = name if name else f"ord_{ordinal}"
            dem = demangled.get(mangled, mangled)
            fh.write(f"{va:08X}\t{kind}\t{mangled}\t{dem}\n")

    # Update supported_builds.json (upsert by SHA-256).
    if args.builds_json.is_file():
        builds_doc = json.loads(args.builds_json.read_text(encoding="utf-8"))
    else:
        builds_doc = {"schema_version": 1, "builds": []}

    entry = {
        "name": "Spelunky 2 (Steam Win64)",
        "sha256": pe.sha256,
        "file_size": pe.file_size,
        "timestamp": pe.timestamp,
        "image_base": f"0x{pe.image_base:x}",
        "image_size": f"0x{pe.image_size:x}",
        "entry_rva": f"0x{pe.entry_rva:x}",
        "text_code_start_rva": f"0x{code_start_rva:x}",
        "pdata_min_rva": f"0x{min_b:x}",
        "pdata_max_end_rva": f"0x{max_e:x}",
        "pdata_count": pdata_total,
        "pdata_primary": pdata_primary,
        "pdata_chained": pdata_chained,
        "import_dll_count": len(by_dll),
        "import_count": len(imports),
        "export_count": len(exports),
    }

    builds = [b for b in builds_doc.get("builds", []) if b.get("sha256") != pe.sha256]
    builds.append(entry)
    builds_doc["builds"] = builds
    args.builds_json.write_text(json.dumps(builds_doc, indent=2) + "\n", encoding="utf-8")

    print(f"SHA-256: {pe.sha256}")
    print(f"File size: {pe.file_size} bytes")
    print(f"Image base: 0x{pe.image_base:x}, size: 0x{pe.image_size:x}, entry RVA: 0x{pe.entry_rva:x}")
    print(
        f".pdata: {pdata_total} entries ({pdata_primary} primary, {pdata_chained} chained), "
        f"RVA 0x{min_b:x}..0x{max_e:x} ({(max_e - min_b) / (1024 * 1024):.2f} MiB)"
    )
    print(f"Imports: {len(imports)} across {len(by_dll)} DLLs -> {imp_path}")
    print(f"Exports: {len(exports)} -> {exp_path}")
    print("Key DLLs:")
    for dll in (
        "fmodstudio.dll",
        "fmod.dll",
        "d3d11.dll",
        "dxgi.dll",
        "D3DCOMPILER_47.dll",
        "steam_api64.dll",
        "discord_game_sdk.dll",
        "XINPUT9_1_0.dll",
        "DINPUT8.dll",
    ):
        if dll in by_dll:
            print(f"  {dll}: {len(by_dll[dll])} imports")
    fmod_status = "dynamic" if ("fmodstudio.dll" in by_dll or "fmod.dll" in by_dll) else "static/absent"
    print(f"FMOD linkage: {fmod_status}")
    print(
        f"DIR64->code relocs: {sum(dir64_counts.values())} total "
        f"({len(dir64_targets)} unique targets, unaligned: {dir64_unaligned}) "
        f"by section: {dict(sorted(dir64_counts.items()))}"
    )
    for sname in sorted(dir64_special):
        vas_str = ", ".join(f"0x{v:x}" for v in dir64_special[sname])
        print(f"  {sname} code targets ({len(dir64_special[sname])}): {vas_str}")
    print("Static compression/hash library indicators (.text code / .rdata):")
    for label, c_code, c_rdata in static_indicators:
        print(f"  {label}: code={c_code}, rdata={c_rdata}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
