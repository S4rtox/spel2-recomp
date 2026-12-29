#!/usr/bin/env bash
set -euo pipefail

# Cross-compile libspel2.so + SwARc runtime shared libraries for Android
# arm64-v8a (API 29) inside the `android` Docker container.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

if [[ -z "${ANDROID_NDK_HOME:-}" ]] || [[ ! -d "$ANDROID_NDK_HOME" ]]; then
  echo "ERROR: ANDROID_NDK_HOME is not set or missing (run inside ./scripts/dk android)" >&2
  exit 1
fi

ANDROID_API="${ANDROID_API:-29}"
BUILD_JOBS="${BUILD_JOBS:-$(nproc)}"
SYSROOT="$REPO_ROOT/build/android/sysroot"
BUILD_DIR="$REPO_ROOT/build/android/build-spel2"
NDK_BIN="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin"

if [[ ! -f "$SYSROOT/lib/libdxvk_d3d11.so" ]] || [[ ! -f "$SYSROOT/lib/libSDL3.so" ]]; then
  echo "[build_android_native] Missing Android deps in $SYSROOT; running build_android_deps.sh"
  ./scripts/build_android_deps.sh
fi

if [[ ! -f "$REPO_ROOT/build/generated/table.cpp" ]]; then
  echo "ERROR: build/generated/table.cpp not found. Run './scripts/dk dev ./scripts/smoke.sh' first to lift Spel2.exe." >&2
  exit 1
fi

# Ensure CORE-MATH is present at SwARc's exact pinned commit.
COREMATH_COMMIT="74fcd1094a316164c94481f40f5c9658439bee63"
COREMATH_DIR="$REPO_ROOT/build/deps/coremath"
if [[ ! -d "$COREMATH_DIR/.git" ]] || [[ "$(git -C "$COREMATH_DIR" rev-parse HEAD 2>/dev/null || true)" != "$COREMATH_COMMIT" ]]; then
  rm -rf "$COREMATH_DIR"
  mkdir -p "$(dirname "$COREMATH_DIR")"
  git init "$COREMATH_DIR"
  git -C "$COREMATH_DIR" remote add origin https://github.com/Cactus-proj/core-math.git
  git -C "$COREMATH_DIR" fetch --depth 1 origin "$COREMATH_COMMIT"
  git -C "$COREMATH_DIR" checkout --detach FETCH_HEAD
fi

echo "=== [1/3] Prepare patched SwARc source ==="
python3 scripts/prepare_swarc.py

echo "=== [2/3] Configure & build libspel2.so (arm64-v8a, API $ANDROID_API, ThinLTO + Fast-FP) ==="
EXTRA_CMAKE_ARGS=()
if [[ -d "$REPO_ROOT/build/dev/_deps/softfloat-src/source" ]]; then
  EXTRA_CMAKE_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_SOFTFLOAT="$REPO_ROOT/build/dev/_deps/softfloat-src")
fi

cmake -S . -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM="android-$ANDROID_API" \
  -DANDROID_STL=c++_shared \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DCMAKE_PREFIX_PATH="$SYSROOT" \
  -DCMAKE_FIND_ROOT_PATH="$SYSROOT" \
  -DSDL3_DIR="$SYSROOT/lib/cmake/SDL3" \
  -DSPEL2_ANDROID_SYSROOT="$SYSROOT" \
  -DFETCHCONTENT_SOURCE_DIR_COREMATH="$COREMATH_DIR" \
  "${EXTRA_CMAKE_ARGS[@]}"

cmake --build "$BUILD_DIR" --target spel2 -j "$BUILD_JOBS"

echo "=== [3/3] Verify libspel2.so and librecomp_*.so ==="
LIB_SPEL2="$BUILD_DIR/libspel2.so"
if [[ ! -f "$LIB_SPEL2" ]]; then
  echo "ERROR: $LIB_SPEL2 was not produced" >&2
  exit 1
fi

INFO="$(file "$LIB_SPEL2")"
echo "  libspel2.so: $INFO"
if [[ "$INFO" != *"ELF 64-bit"* ]] || [[ "$INFO" != *"ARM aarch64"* ]]; then
  echo "ERROR: $LIB_SPEL2 is not an ARM aarch64 ELF64 binary" >&2
  exit 1
fi

NM_OUT="$("$NDK_BIN/llvm-nm" -D --defined-only "$LIB_SPEL2")"
if ! grep -qE ' T SDL_main[[:space:]]*$' <<<"$NM_OUT"; then
  echo "ERROR: SDL_main is not exported by $LIB_SPEL2" >&2
  grep -i main <<<"$NM_OUT" || true
  exit 1
fi
echo "  SDL_main: exported"

NEEDED="$("$NDK_BIN/llvm-readelf" -d "$LIB_SPEL2" | grep 'NEEDED' || true)"
echo "$NEEDED" | sed 's/^/    /'
if echo "$NEEDED" | grep -qE 'libX11|libwayland|libxcb|libc\.so\.6|libvkd3d'; then
  echo "ERROR: libspel2.so has unexpected desktop or libvkd3d dependency" >&2
  exit 1
fi
for req in libSDL3.so libdxvk_d3d11.so libdxvk_dxgi.so librecomp_win32.so librecomp_ucrt.so libc++_shared.so; do
  if ! echo "$NEEDED" | grep -q "\[$req\]"; then
    echo "ERROR: libspel2.so is missing expected DT_NEEDED entry: $req" >&2
    exit 1
  fi
done

echo "  built SwARc runtime shared libs:"
find "$BUILD_DIR/swarc" -maxdepth 4 -name 'librecomp_*.so' | sort | sed 's/^/    /'

echo "  checking 16 KB ELF LOAD alignment:"
for so in "$LIB_SPEL2" $(find "$BUILD_DIR/swarc" -maxdepth 4 -name 'librecomp_*.so' | sort); do
  bad="$("$NDK_BIN/llvm-readelf" -lW "$so" | awk '$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}')"
  if [[ -n "$bad" ]]; then
    echo "ERROR: $so has LOAD segment alignment < 16 KB ($bad)" >&2
    exit 1
  fi
done
echo "  16 KB ELF alignment: OK (all native libs)"
echo "=== [android-native] PASSED ==="
