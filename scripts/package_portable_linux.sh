#!/usr/bin/env bash
set -euo pipefail

# Packages clean-room, zero-dependency Portable Android APK Builder artifacts:
#   - build/portable/android_common.tar.gz          (OS-independent clean-room template & libs)
#   - build/portable/spel2-builder-linux-x64.tar.gz (ready-to-run Linux x86-64 bundle)
#
# Works with ZERO Spel2.exe / ZERO FMOD SDK present (safe for GitHub Actions CI).
# Strict clean-room invariant: fails loudly if ANY Spel2.exe, libspel2.so,
# dxbc_cache.bin, libfmod*.so, fmod.jar, spel2_icons, or classes2.dex is present.

HOST_BIN_DIR=""
HOST_VKD3D_LIB=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --host-bin-dir)
      [[ $# -ge 2 ]] || { echo "Missing value for --host-bin-dir" >&2; exit 2; }
      HOST_BIN_DIR="$2"; shift 2 ;;
    --host-vkd3d-lib)
      [[ $# -ge 2 ]] || { echo "Missing value for --host-vkd3d-lib" >&2; exit 2; }
      HOST_VKD3D_LIB="$2"; shift 2 ;;
    -h|--help)
      echo "Usage: $0 [--host-bin-dir <dir>] [--host-vkd3d-lib <libvkd3d-shader.so.1>]"
      exit 0 ;;
    *)
      echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

PORTABLE_ROOT="$REPO_ROOT/build/portable"
COMMON_STAGE="$PORTABLE_ROOT/common_stage"
LINUX_STAGE="$PORTABLE_ROOT/spel2-builder-linux-x64"
TEMPLATE_STAGE="$PORTABLE_ROOT/template_stage"
RUNTIME_BUILD="$PORTABLE_ROOT/runtime_android"
DEPS_DIR="$PORTABLE_ROOT/deps"

PY_VER_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.14.11%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz"
PY_ARCHIVE="$DEPS_DIR/python-3.14-linux-x64.tar.gz"

mkdir -p "$PORTABLE_ROOT" "$DEPS_DIR"

if [[ -z "$HOST_BIN_DIR" ]]; then
  echo "=== [1/6] Build standalone host tools (dev container) ==="
  ./scripts/dk dev bash -euo pipefail -c '
    python3 scripts/prepare_swarc.py
    EXTRA=()
    if [[ -d /workspace/build/dev/_deps/zydis-src ]]; then
      EXTRA+=(-DFETCHCONTENT_SOURCE_DIR_ZYDIS=/workspace/build/dev/_deps/zydis-src)
    fi
    cmake -S tools/portable_host -B build/portable/host_linux -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=clang \
      -DCMAKE_CXX_COMPILER=clang++ \
      "${EXTRA[@]}"
    cmake --build build/portable/host_linux -j "$(nproc)"
  '
  HOST_BIN_DIR="$PORTABLE_ROOT/host_linux"
else
  echo "=== [1/6] Using pre-built host tools from $HOST_BIN_DIR ==="
  HOST_BIN_DIR="$(cd "$HOST_BIN_DIR" && pwd)"
fi

echo "=== [2/6] Build clean-room Android deps & runtime objs (ZERO Spel2.exe needed) ==="
./scripts/dk android bash -euo pipefail -c '
  SYSROOT="build/android/sysroot"
  if [[ ! -f "$SYSROOT/lib/libdxvk_d3d11.so" ]] || [[ ! -f "$SYSROOT/lib/libSDL3.so" ]]; then
    ./scripts/build_android_deps.sh
  fi
  python3 scripts/prepare_swarc.py

  COREMATH_COMMIT="74fcd1094a316164c94481f40f5c9658439bee63"
  COREMATH_DIR="build/deps/coremath"
  if [[ ! -d "$COREMATH_DIR/.git" ]] || [[ "$(git -C "$COREMATH_DIR" rev-parse HEAD 2>/dev/null || true)" != "$COREMATH_COMMIT" ]]; then
    rm -rf "$COREMATH_DIR"
    mkdir -p "$(dirname "$COREMATH_DIR")"
    git init "$COREMATH_DIR"
    git -C "$COREMATH_DIR" remote add origin https://github.com/Cactus-proj/core-math.git
    git -C "$COREMATH_DIR" fetch --depth 1 origin "$COREMATH_COMMIT"
    git -C "$COREMATH_DIR" checkout --detach FETCH_HEAD
  fi

  EXTRA=()
  if [[ -d build/dev/_deps/softfloat-src/source ]]; then
    EXTRA+=(-DFETCHCONTENT_SOURCE_DIR_SOFTFLOAT="/workspace/build/dev/_deps/softfloat-src")
  fi

  cmake -S . -B build/portable/runtime_android -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-29 \
    -DANDROID_STL=c++_shared \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache \
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DCMAKE_PREFIX_PATH="/workspace/$SYSROOT" \
    -DCMAKE_FIND_ROOT_PATH="/workspace/$SYSROOT" \
    -DSDL3_DIR="/workspace/$SYSROOT/lib/cmake/SDL3" \
    -DSPEL2_ANDROID_SYSROOT="/workspace/$SYSROOT" \
    -DSPEL2_GENERATED_DIR=/tmp/spel2_no_generated \
    -DFETCHCONTENT_SOURCE_DIR_COREMATH="/workspace/$COREMATH_DIR" \
    "${EXTRA[@]}"

  cmake --build build/portable/runtime_android \
    --target spel2_runtime_objs spel2_lifted_table_obj recomp_win32 recomp_ucrt recomp_gfx \
    -j "$(nproc)"
'

echo "=== [3/6] Build clean-room apk_template.apk (android container, ZERO game/FMOD bytes) ==="
./scripts/dk android bash -euo pipefail -c '
  STAGE="build/portable/template_stage"
  SYSROOT="build/android/sysroot"
  RUNTIME_BUILD="build/portable/runtime_android"
  NDK_LIBCXX="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"

  rm -rf "$STAGE"
  mkdir -p "$STAGE/jniLibs/arm64-v8a" "$STAGE/assets" "$STAGE/res/drawable-xxxhdpi"

  cp -f "$NDK_LIBCXX" "$STAGE/jniLibs/arm64-v8a/"
  cp -f "$SYSROOT/lib/libSDL3.so" "$STAGE/jniLibs/arm64-v8a/"
  cp -f "$SYSROOT/lib/libdxvk_dxgi.so" "$STAGE/jniLibs/arm64-v8a/"
  cp -f "$SYSROOT/lib/libdxvk_d3d11.so" "$STAGE/jniLibs/arm64-v8a/"
  find "$RUNTIME_BUILD/swarc" -maxdepth 4 -name "librecomp_*.so" -exec cp -f {} "$STAGE/jniLibs/arm64-v8a/" \;

  # Verify 16 KB ELF LOAD alignment on every template .so
  READELF="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
  for so in "$STAGE/jniLibs/arm64-v8a/"*.so; do
    bad="$("$READELF" -lW "$so" | awk '\''$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}'\'')"
    if [[ -n "$bad" ]]; then
      echo "ERROR: $so is not 16 KB aligned ($bad)" >&2
      exit 1
    fi
  done

  # Procedurally generate a 432x432 clean-room placeholder launcher icon PNG
  # so the resource slot exists for replacement with the user BYOC sprite.
  python3 - "$STAGE/res/drawable-xxxhdpi/ic_launcher_fg.png" <<'\''PY'\''
import pathlib, struct, sys, zlib
w = h = 432
row = bytearray(1 + w * 4)
row[0] = 0
for x in range(w):
    off = 1 + x * 4
    if 140 <= x < 292:
        row[off:off+4] = bytes([0xE6, 0xB8, 0x5C, 0xFF])
    else:
        row[off:off+4] = bytes([0x00, 0x00, 0x00, 0x00])
raw = bytearray()
for y in range(h):
    if 140 <= y < 292:
        raw.extend(row)
    else:
        raw.append(0)
        raw.extend(b"\x00" * (w * 4))
def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
pathlib.Path(sys.argv[1]).write_bytes(png)
PY

  gradle --no-daemon -p android -Pspel2TemplateOnly=true -Pspel2Debug=false assembleRelease
  cp -f android/app/build/outputs/apk/release/app-release.apk build/portable/apk_template.apk

  # Record the obfuscated zip entry name chosen by aapt2 for ic_launcher_fg.png
  python3 - build/portable/apk_template.apk "$ANDROID_SDK_ROOT/build-tools/35.0.0/aapt2" build/portable/manifest.json <<'\''PY'\''
import json, pathlib, re, subprocess, sys, zipfile
apk_path, aapt2_bin, out_json = sys.argv[1:]
found = None
proc = subprocess.run([aapt2_bin, "dump", "resources", apk_path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
if proc.returncode == 0:
    lines = proc.stdout.splitlines()
    for i, line in enumerate(lines):
        if "drawable/ic_launcher_fg" in line:
            for nxt in lines[i+1:i+6]:
                m = re.search(r"file\)\s+(res/[^\s]+\.png)", nxt)
                if m:
                    found = m.group(1)
                    break
            if found:
                break
if not found:
    with zipfile.ZipFile(apk_path, "r") as zf:
        pngs = [n for n in zf.namelist() if n.startswith("res/") and n.endswith(".png")]
        if len(pngs) == 1:
            found = pngs[0]
if not found:
    raise RuntimeError("Could not locate ic_launcher_fg.png placeholder inside apk_template.apk")
pathlib.Path(out_json).write_text(json.dumps({
    "format": 1,
    "launcher_icon_zip_path": found,
}, indent=2) + "\n", encoding="utf-8")
print(f"  template launcher_icon_zip_path: {found}")
PY
'

echo "=== [4/6] Stage OS-independent android_common.tar.gz ==="
rm -rf "$COMMON_STAGE"
mkdir -p "$COMMON_STAGE/android_libs" "$COMMON_STAGE/runtime_objs" "$COMMON_STAGE/swarc_include" "$COMMON_STAGE/metadata" "$COMMON_STAGE/builder"

cp -f "$PORTABLE_ROOT/apk_template.apk" "$COMMON_STAGE/apk_template.apk"
cp -f "$PORTABLE_ROOT/manifest.json" "$COMMON_STAGE/manifest.json"
cp -f "$TEMPLATE_STAGE/jniLibs/arm64-v8a/"*.so "$COMMON_STAGE/android_libs/"

# Copy precompiled clean-room runtime objects (ZERO generated/ objects!)
cp -f "$RUNTIME_BUILD/CMakeFiles/spel2_runtime_objs.dir/src/"*.o "$COMMON_STAGE/runtime_objs/"
cp -f "$RUNTIME_BUILD/CMakeFiles/spel2_runtime_objs.dir/src/hle/"*.o "$COMMON_STAGE/runtime_objs/"
cp -f "$RUNTIME_BUILD/CMakeFiles/spel2_runtime_objs.dir/src/hle/gfx/"*.o "$COMMON_STAGE/runtime_objs/"
cp -f "$RUNTIME_BUILD/CMakeFiles/spel2_runtime_objs.dir/src/shaders/"*.o "$COMMON_STAGE/runtime_objs/"
cp -f "$RUNTIME_BUILD/CMakeFiles/spel2_lifted_table_obj.dir/build/swarc_src/src/x86/lifted_table.cpp.o" "$COMMON_STAGE/runtime_objs/"

# Copy SwARc headers needed to compile lifted C++ files
cp -a "$REPO_ROOT/build/swarc_src/src/runtime" "$COMMON_STAGE/swarc_include/"
cp -a "$REPO_ROOT/build/swarc_src/src/x86" "$COMMON_STAGE/swarc_include/"
find "$COMMON_STAGE/swarc_include" -type f ! \( -name '*.h' -o -name '*.hpp' -o -name '*.inc' \) -delete

# Copy clean-room metadata (addresses, hashes, labels ONLY)
cp -a "$REPO_ROOT/metadata/"* "$COMMON_STAGE/metadata/"

# Copy pure-Python builder scripts and end-user README.txt
cp -f "$REPO_ROOT/tools/portable_builder/spel2_builder.py" "$COMMON_STAGE/builder/"
cp -f "$REPO_ROOT/scripts/audit_assets.py" "$COMMON_STAGE/builder/"
cp -f "$REPO_ROOT/scripts/precompile_shaders.py" "$COMMON_STAGE/builder/"
cp -f "$REPO_ROOT/scripts/extract_touch_icons.py" "$COMMON_STAGE/builder/"
cp -f "$REPO_ROOT/tools/portable_builder/README.txt" "$COMMON_STAGE/README.txt"

tar -C "$COMMON_STAGE" -czf "$PORTABLE_ROOT/android_common.tar.gz" .
echo "  android_common.tar.gz: $(du -h "$PORTABLE_ROOT/android_common.tar.gz" | awk '{print $1}')"

echo "=== [5/6] Assemble spel2-builder-linux-x64 ==="
if [[ ! -f "$PY_ARCHIVE" ]]; then
  echo "  Downloading standalone Python 3.14 (linux-x64)..."
  curl -fsSL "$PY_VER_URL" -o "$PY_ARCHIVE"
fi

rm -rf "$LINUX_STAGE"
mkdir -p "$LINUX_STAGE/bin" "$LINUX_STAGE/lib" "$LINUX_STAGE/tools" "$LINUX_STAGE/ndk/bin" "$LINUX_STAGE/ndk/lib/clang/18/lib/linux/aarch64" "$LINUX_STAGE/ndk/sysroot/usr/lib/aarch64-linux-android"

cp -a "$COMMON_STAGE/"* "$LINUX_STAGE/"
cp -f "$HOST_BIN_DIR/recomp_lift" "$LINUX_STAGE/bin/"
cp -f "$HOST_BIN_DIR/spel2_precompile_dxbc" "$LINUX_STAGE/bin/"
cp -f "$REPO_ROOT/tools/portable_builder/build-apk.sh" "$LINUX_STAGE/build-apk.sh"
chmod +x "$LINUX_STAGE/build-apk.sh" "$LINUX_STAGE/bin/"*

# Extract standalone Python 3.14
tar -xzf "$PY_ARCHIVE" -C "$LINUX_STAGE"

# Copy host libvkd3d-shader.so.1 (matching host tools) & Android build-tools/JRE/trimmed NDK
if [[ -n "$HOST_VKD3D_LIB" ]]; then
  cp -L "$HOST_VKD3D_LIB" "$LINUX_STAGE/lib/libvkd3d-shader.so.1"
else
  ./scripts/dk dev bash -euo pipefail -c '
    cp -L /usr/lib/x86_64-linux-gnu/libvkd3d-shader.so.1 build/portable/spel2-builder-linux-x64/lib/
  '
fi
./scripts/dk android bash -euo pipefail -c '
  OUT="build/portable/spel2-builder-linux-x64"
  LLVM="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64"
  BT="$ANDROID_SDK_ROOT/build-tools/35.0.0"

  # zipalign + its libc++.so + d8.jar + apksigner.jar
  cp -f "$BT/zipalign" "$OUT/bin/zipalign"
  cp -L "$BT/lib64/libc++.so" "$OUT/lib/libc++.so"
  cp -f "$BT/lib/d8.jar" "$OUT/tools/d8.jar"
  cp -f "$BT/lib/apksigner.jar" "$OUT/tools/apksigner.jar"

  # Minimal jlink JRE (only what d8, apksigner, and keytool need)
  rm -rf "$OUT/jre"
  jlink --add-modules java.base,java.logging,jdk.crypto.ec,jdk.zipfs \
    --strip-debug --no-man-pages --no-header-files --compress=zip-6 \
    --output "$OUT/jre"

  # Trimmed NDK r27 (clang++, lld, libxml2, headers, API 29 aarch64 libs)
  cp -f "$LLVM/bin/clang-18" "$OUT/ndk/bin/clang-18"
  ln -sf clang-18 "$OUT/ndk/bin/clang"
  ln -sf clang-18 "$OUT/ndk/bin/clang++"
  cp -f "$LLVM/bin/lld" "$OUT/ndk/bin/lld"
  ln -sf lld "$OUT/ndk/bin/ld.lld"
  cp -L "$LLVM/lib/libxml2.so.2" "$OUT/ndk/lib/libxml2.so.2"

  cp -a "$LLVM/lib/clang/18/include" "$OUT/ndk/lib/clang/18/include"
  cp -f "$LLVM/lib/clang/18/lib/linux/libclang_rt.builtins-aarch64-android.a" "$OUT/ndk/lib/clang/18/lib/linux/"
  cp -f "$LLVM/lib/clang/18/lib/linux/aarch64/libunwind.a" "$OUT/ndk/lib/clang/18/lib/linux/aarch64/"
  cp -f "$LLVM/lib/clang/18/lib/linux/aarch64/libatomic.a" "$OUT/ndk/lib/clang/18/lib/linux/aarch64/"

  cp -a "$LLVM/sysroot/usr/include" "$OUT/ndk/sysroot/usr/include"
  cp -a "$LLVM/sysroot/usr/lib/aarch64-linux-android/29" "$OUT/ndk/sysroot/usr/lib/aarch64-linux-android/29"
  for f in libc++_shared.so libc++_static.a libc++abi.a libc.a libm.a libdl.a libcompiler_rt-extras.a; do
    cp -f "$LLVM/sysroot/usr/lib/aarch64-linux-android/$f" "$OUT/ndk/sysroot/usr/lib/aarch64-linux-android/"
  done
  chmod -R a+rX "$OUT/ndk" "$OUT/jre" "$OUT/tools" "$OUT/lib" "$OUT/bin"
'

echo "=== [6/6] Clean-room audit & archive ==="
python3 - "$LINUX_STAGE" <<'PY'
import pathlib, sys, zipfile
root = pathlib.Path(sys.argv[1])
forbidden_names = {
    "spel2.exe", "libspel2.so", "dxbc_cache.bin",
    "libfmod.so", "libfmodstudio.so", "fmod.jar", "classes2.dex",
}
bad = []
for p in root.rglob("*"):
    low = p.name.lower()
    if low in forbidden_names or low == "spel2_icons":
        bad.append(str(p.relative_to(root)))
    if p.suffix.lower() == ".apk" and p.is_file():
        with zipfile.ZipFile(p, "r") as zf:
            for name in zf.namelist():
                base = name.rsplit("/", 1)[-1].lower()
                if base in forbidden_names or "spel2_icons/" in name.lower():
                    bad.append(f"{p.name}!{name}")
if bad:
    sys.stderr.write("CLEAN-ROOM AUDIT FAILED:\n  " + "\n  ".join(bad) + "\n")
    sys.exit(1)
print("  clean-room bundle audit: OK (0 game/FMOD bytes)")
PY

tar -C "$PORTABLE_ROOT" -czf "$PORTABLE_ROOT/spel2-builder-linux-x64.tar.gz" "spel2-builder-linux-x64"
echo "  Built: $PORTABLE_ROOT/spel2-builder-linux-x64.tar.gz ($(du -h "$PORTABLE_ROOT/spel2-builder-linux-x64.tar.gz" | awk '{print $1}'))"
echo "=== [portable-linux] PASSED ==="
