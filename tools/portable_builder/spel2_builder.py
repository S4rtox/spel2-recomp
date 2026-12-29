#!/usr/bin/env python3
"""Clean-room, zero-dependency Android APK builder for spel2-recomp.

Runs identically on Linux and Windows using ONLY the portable bundle's
embedded Python 3.14 stdlib, standalone recomp_lift, spel2_precompile_dxbc,
trimmed NDK r27 clang++/lld, zipalign, d8.jar, apksigner.jar, and minimal JRE.

Contains ZERO game bytes, lifted code, extracted assets, or FMOD binaries.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

IMAGE_BASE = 0x140000000
MIN_CODE_VA = 0x1627E7EE0
IS_WIN = sys.platform == "win32"
EXE_EXT = ".exe" if IS_WIN else ""

# Zip entry prefixes/suffixes stripped from apk_template.apk before re-signing.
SIGNATURE_META_RE = re.compile(r"^META-INF/.*\.(SF|RSA|DSA|EC)$", re.IGNORECASE)


def find_bundle_root() -> pathlib.Path:
    # spel2_builder.py lives at <bundle>/builder/spel2_builder.py
    return pathlib.Path(__file__).resolve().parent.parent


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(4 * 1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def windows_pick_file(title: str, file_filter: str) -> str:
    if not IS_WIN:
        return ""
    ps = (
        "Add-Type -AssemblyName System.Windows.Forms; "
        "$d = New-Object System.Windows.Forms.OpenFileDialog; "
        f"$d.Title = '{title}'; "
        f"$d.Filter = '{file_filter}'; "
        "if ($d.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) { Write-Output $d.FileName }"
    )
    try:
        proc = subprocess.run(
            ["powershell", "-NoProfile", "-STA", "-Command", ps],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=120,
        )
        return proc.stdout.strip()
    except Exception:
        return ""


def prompt_path(label: str, win_filter: str = "All files (*.*)|*.*", optional: bool = False) -> pathlib.Path | None:
    picked = windows_pick_file(label, win_filter)
    if picked:
        print(f"  Selected: {picked}")
        return pathlib.Path(picked)
    while True:
        raw = input(f"{label}: ").strip().strip('"').strip("'")
        if not raw and optional:
            return None
        if raw:
            p = pathlib.Path(raw).expanduser()
            if p.exists():
                return p
            print(f"  Path not found: {p}")


def run_checked(cmd: list[str], *, env: dict[str, str] | None = None, input_bytes: bytes | None = None, desc: str = "") -> subprocess.CompletedProcess:
    proc = subprocess.run(
        cmd,
        env=env,
        input=input_bytes,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if proc.returncode != 0:
        label = desc or cmd[0]
        sys.stderr.write(f"\nERROR: {label} failed (exit {proc.returncode})\n")
        if proc.stdout:
            sys.stderr.write(proc.stdout.decode("utf-8", errors="replace")[-4000:] + "\n")
        if proc.stderr:
            sys.stderr.write(proc.stderr.decode("utf-8", errors="replace")[-4000:] + "\n")
        raise RuntimeError(f"{label} failed (exit {proc.returncode})")
    return proc


def check_spel2_sha(bundle: pathlib.Path, exe_path: pathlib.Path, allow_unknown: bool) -> None:
    actual = sha256_file(exe_path)
    meta_path = bundle / "metadata" / "supported_builds.json"
    supported_name: str | None = None
    if meta_path.is_file():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        for b in meta.get("builds", []):
            if str(b.get("sha256", "")).lower() == actual:
                supported_name = str(b.get("name", "supported"))
                break
    if supported_name:
        print(f"  OK: {supported_name} ({actual})")
    elif allow_unknown:
        print(f"  WARNING: unknown SHA-256 ({actual}); continuing (--allow-unknown-build)")
    else:
        raise RuntimeError(
            f"Unsupported Spel2.exe SHA-256: {actual}\n"
            "Expected a build listed in metadata/supported_builds.json.\n"
            "Pass --allow-unknown-build to force continuing anyway."
        )


def build_merged_manifest(bundle: pathlib.Path, out_path: pathlib.Path) -> int:
    base_manifest = bundle / "metadata" / "lifter.manifest"
    icalls_file = bundle / "metadata" / "icall_targets.txt"
    lines = [base_manifest.read_text(encoding="utf-8"), "", "# Auto-appended from icall_targets.txt"]
    added = 0
    if icalls_file.is_file():
        for raw_line in icalls_file.read_text(encoding="utf-8").splitlines():
            clean = raw_line.split("#", 1)[0].strip()
            if not clean:
                continue
            tok = clean.split()[0]
            if tok.lower().startswith("0x"):
                tok = tok[2:]
            val = int(tok, 16)
            va = val if val >= IMAGE_BASE else (IMAGE_BASE + val)
            lines.append(f"entry {va:X}")
            added += 1
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return added


def verify_lifted_table(table_cpp: pathlib.Path) -> None:
    text = table_cpp.read_text(encoding="utf-8", errors="replace")
    pat = re.compile(r"\{0x([0-9A-Fa-f]+)u,\s*&gen::f_")
    below = [int(m.group(1), 16) for m in pat.finditer(text) if int(m.group(1), 16) < MIN_CODE_VA]
    if below:
        sample = ", ".join(f"0x{va:X}" for va in below[:10])
        raise RuntimeError(f"{len(below)} lifted function(s) below 0x{MIN_CODE_VA:X}: {sample}")


def compile_and_link_libspel2(
    bundle: pathlib.Path,
    gen_dir: pathlib.Path,
    work_dir: pathlib.Path,
    jobs: int,
) -> pathlib.Path:
    clangxx = bundle / "ndk" / "bin" / f"clang++{EXE_EXT}"
    sysroot = bundle / "ndk" / "sysroot"
    swarc_inc = bundle / "swarc_include"
    android_libs = bundle / "android_libs"
    runtime_objs_dir = bundle / "runtime_objs"
    obj_dir = work_dir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    cpp_files = sorted(gen_dir.glob("gen_*.cpp"))
    table_cpp = gen_dir / "table.cpp"
    if not cpp_files or not table_cpp.is_file():
        raise RuntimeError(f"Lifted sources missing in {gen_dir}")
    cpp_files.append(table_cpp)

    base_flags = [
        "--target=aarch64-linux-android29",
        f"--sysroot={sysroot}",
        "-DANDROID",
        "-fdata-sections",
        "-ffunction-sections",
        "-funwind-tables",
        "-no-canonical-prefixes",
        "-D__BIONIC_NO_PAGE_SIZE_MACRO",
        "-D_FORTIFY_SOURCE=2",
        "-DNDEBUG",
        "-DRECOMP_FAST_FP=2",
        "-DRECOMP_INLINE_DISPATCH=1",
        "-std=gnu++20",
        "-fPIC",
        "-O3",
        "-g0",
        "-fno-strict-aliasing",
        "-ffp-contract=off",
        "-fno-fast-math",
        "-fno-stack-protector",
        "-march=armv8.2-a+dotprod+rcpc",
        "-flto=thin",
        f"-I{swarc_inc}",
    ]

    total = len(cpp_files)
    print(f"  Compiling {total} lifted C++ files ({jobs} threads, ARMv8.2 ThinLTO)...")
    t0 = time.monotonic()
    objs: list[pathlib.Path] = []
    done = 0

    def compile_one(src: pathlib.Path) -> pathlib.Path:
        out = obj_dir / f"{src.stem}.o"
        cmd = [str(clangxx), *base_flags, "-c", str(src), "-o", str(out)]
        run_checked(cmd, desc=f"compile {src.name}")
        return out

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futures = {pool.submit(compile_one, src): src for src in cpp_files}
        for fut in concurrent.futures.as_completed(futures):
            objs.append(fut.result())
            done += 1
            if done % 15 == 0 or done == total:
                elapsed = time.monotonic() - t0
                print(f"    [{done}/{total}] ({elapsed:.1f}s)")

    objs.sort(key=lambda p: p.name)
    runtime_objs = sorted(runtime_objs_dir.glob("*.o"))
    if not runtime_objs:
        raise RuntimeError(f"Precompiled runtime objects missing in {runtime_objs_dir}")

    # Use @response file to avoid Windows 32 KB CreateProcess command-line limit.
    def rsp_quote(p: str) -> str:
        s = p.replace("\\", "/")
        if " " in s or '"' in s:
            return '"' + s.replace('"', '\\"') + '"'
        return s

    rsp_lines: list[str] = []
    for o in objs:
        rsp_lines.append(rsp_quote(str(o)))
    for o in runtime_objs:
        rsp_lines.append(rsp_quote(str(o)))

    # Link clean-room SwARc runtime + DXVK + SDL3 shared libraries in exact order.
    ordered_libs = [
        "librecomp_ucrt.so",
        "libdxvk_d3d11.so",
        "libdxvk_dxgi.so",
        "librecomp_win32.so",
        "librecomp_x86.so",
        "librecomp_x87.so",
        "librecomp_pe.so",
        "librecomp_base.so",
        "libSDL3.so",
        "librecomp_log.so",
    ]
    for name in ordered_libs:
        lib_p = android_libs / name
        if not lib_p.is_file():
            raise RuntimeError(f"Missing bundled Android library: {lib_p}")
        rsp_lines.append(rsp_quote(str(lib_p)))

    rsp_path = work_dir / "link.rsp"
    rsp_path.write_text("\n".join(rsp_lines) + "\n", encoding="utf-8")

    out_so = work_dir / "libspel2.so"
    thinlto_jobs = max(1, min(4, jobs))
    link_cmd = [
        str(clangxx),
        "--target=aarch64-linux-android29",
        f"--sysroot={sysroot}",
        "-shared",
        "-fuse-ld=lld",
        "-flto=thin",
        f"-Wl,--thinlto-jobs={thinlto_jobs}",
        "-Wl,-z,max-page-size=16384",
        "-Wl,-z,common-page-size=16384",
        "-Wl,--build-id=sha1",
        "-Wl,--no-rosegment",
        "-Wl,--no-undefined-version",
        "-Wl,--fatal-warnings",
        "-Wl,--no-undefined",
        "-Wl,--gc-sections",
        "-Wl,--no-as-needed",
        f"@{rsp_path}",
        "-llog",
        "-landroid",
        "-ldl",
        "-latomic",
        "-lm",
        "-pthread",
        f"-Wl,-rpath-link,{android_libs}",
        "-o",
        str(out_so),
    ]
    print(f"  ThinLTO-linking libspel2.so (jobs={thinlto_jobs})...")
    t_link = time.monotonic()
    run_checked(link_cmd, desc="ThinLTO link libspel2.so")
    size_mb = out_so.stat().st_size / (1024 * 1024)
    print(f"  Built libspel2.so ({size_mb:.1f} MB) in {time.monotonic() - t_link:.1f}s")
    return out_so


def stage_fmod(fmod_sdk: pathlib.Path, work_dir: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path]:
    fmod_dir = work_dir / "fmod"
    fmod_dir.mkdir(parents=True, exist_ok=True)
    out_jar = fmod_dir / "fmod.jar"
    out_core = fmod_dir / "libfmod.so"
    out_studio = fmod_dir / "libfmodstudio.so"

    wanted = {
        "api/core/lib/fmod.jar": out_jar,
        "api/core/lib/arm64-v8a/libfmod.so": out_core,
        "api/studio/lib/arm64-v8a/libfmodstudio.so": out_studio,
    }

    if fmod_sdk.is_dir():
        for rel, dst in wanted.items():
            src = fmod_sdk / rel
            if not src.is_file():
                raise RuntimeError(f"Missing {rel} inside FMOD directory: {fmod_sdk}")
            shutil.copy2(src, dst)
    elif fmod_sdk.is_file():
        found = set()
        with tarfile.open(fmod_sdk, "r:*") as tf:
            for member in tf.getmembers():
                if not member.isfile():
                    continue
                norm = member.name.replace("\\", "/").lstrip("./")
                for rel, dst in wanted.items():
                    if norm.endswith("/" + rel) or norm == rel:
                        src_fh = tf.extractfile(member)
                        if src_fh is None:
                            continue
                        with src_fh, dst.open("wb") as out_fh:
                            shutil.copyfileobj(src_fh, out_fh)
                        found.add(rel)
        missing = set(wanted.keys()) - found
        if missing:
            raise RuntimeError(
                f"FMOD archive {fmod_sdk} is missing expected file(s): {', '.join(sorted(missing))}"
            )
    else:
        raise RuntimeError(f"FMOD SDK path not found: {fmod_sdk}")

    return out_jar, out_core, out_studio


def ensure_keystore(jre_bin: pathlib.Path, keystore: pathlib.Path) -> None:
    if keystore.is_file():
        return
    keystore.parent.mkdir(parents=True, exist_ok=True)
    keytool = jre_bin / f"keytool{EXE_EXT}"
    print(f"  Generating persistent local signing keystore: {keystore}")
    run_checked(
        [
            str(keytool),
            "-genkeypair",
            "-keystore",
            str(keystore),
            "-storepass",
            "android",
            "-alias",
            "androiddebugkey",
            "-keypass",
            "android",
            "-keyalg",
            "RSA",
            "-keysize",
            "2048",
            "-validity",
            "10000",
            "-dname",
            "CN=Spel2 Local Build,O=Local,C=US",
        ],
        desc="keytool -genkeypair",
    )


def repack_align_sign_apk(
    bundle: pathlib.Path,
    work_dir: pathlib.Path,
    libspel2: pathlib.Path,
    dxbc_cache: pathlib.Path,
    touch_icons_dir: pathlib.Path,
    launcher_icon_fg: pathlib.Path,
    fmod_files: tuple[pathlib.Path, pathlib.Path, pathlib.Path] | None,
    bundle_exe_path: pathlib.Path | None,
    keystore: pathlib.Path,
    out_apk: pathlib.Path,
) -> None:
    template_apk = bundle / "apk_template.apk"
    manifest = json.loads((bundle / "manifest.json").read_text(encoding="utf-8"))
    launcher_icon_zip_path = str(manifest["launcher_icon_zip_path"])

    jre_bin = bundle / "jre" / "bin"
    java = jre_bin / f"java{EXE_EXT}"
    d8_jar = bundle / "tools" / "d8.jar"
    apksigner_jar = bundle / "tools" / "apksigner.jar"
    zipalign = bundle / "bin" / f"zipalign{EXE_EXT}"

    fmod_dex: pathlib.Path | None = None
    if fmod_files is not None:
        fmod_jar, _, _ = fmod_files
        dex_dir = work_dir / "dex"
        dex_dir.mkdir(parents=True, exist_ok=True)
        print("  Dexing user fmod.jar -> classes2.dex...")
        run_checked(
            [
                str(java),
                "-cp",
                str(d8_jar),
                "com.android.tools.r8.D8",
                "--min-api",
                "29",
                "--output",
                str(dex_dir),
                str(fmod_jar),
            ],
            desc="d8 fmod.jar",
        )
        fmod_dex = dex_dir / "classes.dex"
        if not fmod_dex.is_file():
            raise RuntimeError("d8 did not produce classes.dex from fmod.jar")

    unsigned_apk = work_dir / "unsigned.apk"
    aligned_apk = work_dir / "aligned.apk"
    print("  Assembling unsigned APK...")

    replaced_icon = False
    with zipfile.ZipFile(template_apk, "r") as zin, zipfile.ZipFile(
        unsigned_apk, "w", allowZip64=True
    ) as zout:
        for info in zin.infolist():
            name = info.filename
            if name == "META-INF/MANIFEST.MF" or SIGNATURE_META_RE.match(name):
                continue
            new_info = zipfile.ZipInfo(filename=name, date_time=(1981, 1, 1, 1, 1, 0))
            new_info.compress_type = info.compress_type
            new_info.external_attr = info.external_attr
            if name == launcher_icon_zip_path and launcher_icon_fg.is_file():
                zout.writestr(new_info, launcher_icon_fg.read_bytes())
                replaced_icon = True
            else:
                zout.writestr(new_info, zin.read(name))

        def add_file(arcname: str, src: pathlib.Path, compress: int) -> None:
            zi = zipfile.ZipInfo(filename=arcname, date_time=(1981, 1, 1, 1, 1, 0))
            zi.compress_type = compress
            with src.open("rb") as fh, zout.open(zi, "w") as out_fh:
                shutil.copyfileobj(fh, out_fh, length=4 * 1024 * 1024)

        add_file("lib/arm64-v8a/libspel2.so", libspel2, zipfile.ZIP_STORED)
        if fmod_files is not None and fmod_dex is not None:
            _, fmod_core, fmod_studio = fmod_files
            add_file("lib/arm64-v8a/libfmod.so", fmod_core, zipfile.ZIP_STORED)
            add_file("lib/arm64-v8a/libfmodstudio.so", fmod_studio, zipfile.ZIP_STORED)
            add_file("classes2.dex", fmod_dex, zipfile.ZIP_DEFLATED)

        add_file("assets/dxbc_cache.bin", dxbc_cache, zipfile.ZIP_STORED)
        for png in sorted(touch_icons_dir.glob("*.png")):
            add_file(f"assets/spel2_icons/{png.name}", png, zipfile.ZIP_DEFLATED)

        if bundle_exe_path is not None:
            print("  Bundling Spel2.exe into assets/Spel2.exe...")
            add_file("assets/Spel2.exe", bundle_exe_path, zipfile.ZIP_STORED)

    if not replaced_icon:
        print(f"  WARNING: launcher icon slot '{launcher_icon_zip_path}' not found in template")

    print("  16 KB zip-aligning APK...")
    run_checked([str(zipalign), "-f", "-P", "16", "4", str(unsigned_apk), str(aligned_apk)], desc="zipalign")

    ensure_keystore(jre_bin, keystore)
    out_apk.parent.mkdir(parents=True, exist_ok=True)
    print(f"  Signing APK -> {out_apk}...")
    run_checked(
        [
            str(java),
            "-jar",
            str(apksigner_jar),
            "sign",
            "--ks",
            str(keystore),
            "--ks-pass",
            "pass:android",
            "--key-pass",
            "pass:android",
            "--ks-key-alias",
            "androiddebugkey",
            "--out",
            str(out_apk),
            str(aligned_apk),
        ],
        desc="apksigner sign",
    )

    run_checked([str(zipalign), "-c", "-P", "16", "4", str(out_apk)], desc="zipalign -c -P 16")
    run_checked([str(java), "-jar", str(apksigner_jar), "verify", str(out_apk)], desc="apksigner verify")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Zero-dependency local Android APK builder for spel2-recomp (BYOC)."
    )
    parser.add_argument("--exe", type=pathlib.Path, help="Path to your legal Windows Steam Spel2.exe")
    parser.add_argument("--game-dir", type=pathlib.Path, help="Directory containing Spel2.exe")
    parser.add_argument("--fmod-sdk", type=pathlib.Path, help="Path to official FMOD Android SDK (.tar.gz or dir)")
    parser.add_argument("--no-fmod", action="store_true", help="Build without FMOD audio (silent fallback)")
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path("spel2-android.apk"), help="Output APK path")
    parser.add_argument("--bundle-exe", action="store_true", help="Embed Spel2.exe inside the APK (~620 MB)")
    parser.add_argument("--allow-unknown-build", action="store_true", help="Skip strict SHA-256 check")
    parser.add_argument("--jobs", type=int, default=max(1, os.cpu_count() or 4), help="Parallel compile threads")
    parser.add_argument("--keystore", type=pathlib.Path, help="Custom signing keystore path")
    parser.add_argument("--keep-work", action="store_true", help="Keep temporary work directory")
    args = parser.parse_args()

    bundle = find_bundle_root()
    sys.path.insert(0, str(bundle / "builder"))
    import precompile_shaders as ps  # noqa: E402

    interactive = args.exe is None and args.game_dir is None
    exe_path: pathlib.Path | None = None
    if args.exe is not None:
        exe_path = args.exe.expanduser().resolve()
    elif args.game_dir is not None:
        exe_path = (args.game_dir.expanduser() / "Spel2.exe").resolve()
    else:
        print("=== spel2-recomp Portable Android APK Builder ===")
        exe_path = prompt_path(
            "Select your Steam Spel2.exe",
            "Spel2.exe|Spel2.exe|Executables (*.exe)|*.exe",
        )

    if exe_path is None or not exe_path.is_file():
        sys.stderr.write(f"ERROR: Spel2.exe not found at {exe_path}\n")
        return 1

    fmod_path: pathlib.Path | None = None
    if not args.no_fmod:
        if args.fmod_sdk is not None:
            fmod_path = args.fmod_sdk.expanduser().resolve()
        elif interactive:
            fmod_path = prompt_path(
                "Select FMOD Engine Android SDK (.tar.gz) — press Enter/Cancel for silent audio",
                "FMOD Archive (*.tar.gz;*.tgz)|*.tar.gz;*.tgz|All files (*.*)|*.*",
                optional=True,
            )
        else:
            sys.stderr.write("ERROR: pass --fmod-sdk <path> or --no-fmod.\n")
            return 2

    bundle_exe = args.bundle_exe
    if interactive and not bundle_exe:
        ans = input(
            "Bundle Spel2.exe inside the APK (~620 MB all-in-one, skips in-app import)? [y/N]: "
        ).strip().lower()
        bundle_exe = ans in ("y", "yes")

    out_apk = args.out.expanduser().resolve()
    keystore = (args.keystore.expanduser().resolve() if args.keystore else (bundle / "spel2-local.keystore"))
    recomp_lift = bundle / "bin" / f"recomp_lift{EXE_EXT}"
    precompiler = bundle / "bin" / f"spel2_precompile_dxbc{EXE_EXT}"

    t_start = time.monotonic()
    work_root = pathlib.Path(tempfile.mkdtemp(prefix="spel2_build_"))
    try:
        print("[1/6] Verify Spel2.exe SHA-256")
        check_spel2_sha(bundle, exe_path, args.allow_unknown_build)

        print("[2/6] Lift x86-64 code -> C++")
        gen_dir = work_root / "generated"
        gen_dir.mkdir(parents=True, exist_ok=True)
        merged_manifest = work_root / "lifter.merged.manifest"
        added_icalls = build_merged_manifest(bundle, merged_manifest)
        print(f"  Appended {added_icalls} indirect-call target(s)")
        run_checked(
            [
                str(recomp_lift),
                "--exe",
                str(exe_path),
                "--symbols",
                str(bundle / "metadata" / "symbols"),
                "--manifest",
                str(merged_manifest),
                "--out",
                str(gen_dir),
            ],
            desc="recomp_lift",
        )
        verify_lifted_table(gen_dir / "table.cpp")

        print("[3/6] Precompile shaders -> DXBC cache")
        dxbc_cache = work_root / "dxbc_cache.bin"
        hlsl_bytes = ps.extract_shaders_hlsl_in_memory(exe_path)
        precomp_cmd = [str(precompiler), "--out", str(dxbc_cache)]
        if IS_WIN:
            game_d3d = exe_path.parent / "d3dcompiler_47.dll"
            if game_d3d.is_file():
                precomp_cmd.extend(["--d3dcompiler", str(game_d3d)])
        run_checked(precomp_cmd, input_bytes=hlsl_bytes, desc="spel2_precompile_dxbc")

        print("[4/6] Extract touch icons & launcher icon (in-memory BYOC)")
        icons_dir = work_root / "touch_icons"
        launcher_icon_fg = work_root / "ic_launcher_fg.png"
        run_checked(
            [
                sys.executable,
                str(bundle / "builder" / "extract_touch_icons.py"),
                "--exe",
                str(exe_path),
                "--out",
                str(icons_dir),
                "--launcher-icon-out",
                str(launcher_icon_fg),
            ],
            desc="extract_touch_icons",
        )

        print("[5/6] Compile & ThinLTO-link libspel2.so (arm64-v8a, 16 KB aligned)")
        libspel2 = compile_and_link_libspel2(bundle, gen_dir, work_root, max(1, args.jobs))

        print("[6/6] Package, 16 KB align, and sign release APK")
        fmod_files = stage_fmod(fmod_path, work_root) if fmod_path is not None else None
        repack_align_sign_apk(
            bundle=bundle,
            work_dir=work_root,
            libspel2=libspel2,
            dxbc_cache=dxbc_cache,
            touch_icons_dir=icons_dir,
            launcher_icon_fg=launcher_icon_fg,
            fmod_files=fmod_files,
            bundle_exe_path=(exe_path if bundle_exe else None),
            keystore=keystore,
            out_apk=out_apk,
        )

        size_mb = out_apk.stat().st_size / (1024 * 1024)
        total_s = time.monotonic() - t_start
        print(f"\nDONE in {total_s:.1f}s -> {out_apk} ({size_mb:.1f} MB)")
        print("  16 KB zipalign: OK | apksigner verify: OK | debuggable: false")
        print(f"  Install: adb install --user 0 -r \"{out_apk}\"")
        if not bundle_exe:
            print("  Then open the app and tap 'Import Spel2.exe' (or push via adb).")
        return 0
    finally:
        if args.keep_work:
            print(f"  (kept work dir: {work_root})")
        else:
            shutil.rmtree(work_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
