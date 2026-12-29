#!/usr/bin/env bash
set -euo pipefail

# Cross-compile SDL3 (release-3.4.22) and dxvk-native (native-1.9.2b + Mali/SDL3 patch)
# for Android arm64-v8a (API 29) inside the `android` Docker container.
# All downloads, builds, and outputs live strictly under gitignored build/android/.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

if [[ -z "${ANDROID_NDK_HOME:-}" ]] || [[ ! -d "$ANDROID_NDK_HOME" ]]; then
  echo "ERROR: ANDROID_NDK_HOME is not set or missing (run inside ./scripts/dk android)" >&2
  exit 1
fi

SDL_COMMIT="4efb4a0d95e8187a77f2574d197e6843e483c5bf"    # libsdl-org/SDL release-3.4.22
DXVK_COMMIT="c8dc91fabd00cac11d697ccf07426e798393cd40"   # Joshua-Ashton/dxvk-native native-1.9.2b

ANDROID_API="${ANDROID_API:-29}"
BUILD_JOBS="${BUILD_JOBS:-$(nproc)}"
ANDROID_ROOT="$REPO_ROOT/build/android"
SRC_DIR="$ANDROID_ROOT/src"
SYSROOT="$ANDROID_ROOT/sysroot"
SDL_SRC="$SRC_DIR/SDL"
SDL_BUILD="$ANDROID_ROOT/build-sdl3"
DXVK_SRC="$SRC_DIR/dxvk-native"
DXVK_BUILD="$ANDROID_ROOT/build-dxvk"
PATCH_DIR="$REPO_ROOT/patches/dxvk"
NDK_BIN="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin"

mkdir -p "$SRC_DIR" "$SYSROOT/lib" "$SYSROOT/include"

fetch_pinned_repo() {
  local dir="$1"
  local url="$2"
  local commit="$3"
  local tag_hint="${4:-}"
  if [[ -d "$dir/.git" ]] && [[ "$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)" == "$commit" ]]; then
    return 0
  fi
  rm -rf "$dir"
  mkdir -p "$dir"
  git -C "$dir" init -q
  git -C "$dir" remote add origin "$url"
  git -C "$dir" fetch --depth 1 origin "$commit"
  git -C "$dir" checkout --detach -q FETCH_HEAD
  if [[ -n "$tag_hint" ]]; then
    git -C "$dir" tag -f "$tag_hint" HEAD
  fi
}

echo "=== [1/4] Fetch & cross-compile SDL3 release-3.4.22 (arm64-v8a, API $ANDROID_API) ==="
fetch_pinned_repo "$SDL_SRC" "https://github.com/libsdl-org/SDL.git" "$SDL_COMMIT" "release-3.4.22"

cmake -S "$SDL_SRC" -B "$SDL_BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM="android-$ANDROID_API" \
  -DANDROID_STL=c++_shared \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DSDL_SHARED=ON \
  -DSDL_STATIC=OFF \
  -DSDL_TESTS=OFF \
  -DSDL_EXAMPLES=OFF \
  -DSDL_INSTALL=ON \
  -DSDL_VULKAN=ON \
  -DCMAKE_INSTALL_PREFIX="$SYSROOT"

cmake --build "$SDL_BUILD" -j "$BUILD_JOBS"
cmake --install "$SDL_BUILD"

echo "=== [2/4] Fetch & patch dxvk-native native-1.9.2b ==="
fetch_pinned_repo "$DXVK_SRC" "https://github.com/Joshua-Ashton/dxvk-native.git" "$DXVK_COMMIT" "native-1.9.2b"

STAMP_FILE="$DXVK_SRC/.spel2_patch_stamp"
PATCH_FILES=("$PATCH_DIR"/*.patch)
EXPECTED_STAMP="$(cat "${PATCH_FILES[@]}" | sha256sum | awk '{print $1}')"
CURRENT_STAMP="$(cat "$STAMP_FILE" 2>/dev/null || true)"

if [[ "$CURRENT_STAMP" != "$EXPECTED_STAMP" ]]; then
  git -C "$DXVK_SRC" checkout -- .
  git -C "$DXVK_SRC" clean -fd
  for p in "${PATCH_FILES[@]}"; do
    echo "  applying $(basename "$p")"
    git -C "$DXVK_SRC" apply --ignore-whitespace "$p"
  done
  printf '%s\n' "$EXPECTED_STAMP" > "$STAMP_FILE"
  rm -rf "$DXVK_BUILD"
else
  echo "  dxvk-native patches already applied (stamp ${EXPECTED_STAMP:0:12})"
fi

echo "=== [3/4] Cross-compile dxvk-native 1.9.2b (arm64-v8a, API $ANDROID_API, SDL3 WSI) ==="
CROSS_FILE="$ANDROID_ROOT/dxvk-android-arm64.ini"
cat > "$CROSS_FILE" <<EOF
[binaries]
c = ['${NDK_BIN}/clang', '--target=aarch64-linux-android${ANDROID_API}']
cpp = ['${NDK_BIN}/clang++', '--target=aarch64-linux-android${ANDROID_API}']
ar = '${NDK_BIN}/llvm-ar'
strip = '${NDK_BIN}/llvm-strip'
ranlib = '${NDK_BIN}/llvm-ranlib'

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'

[built-in options]
c_args = ['-I${SYSROOT}/include']
cpp_args = ['-I${SYSROOT}/include']
c_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384']
cpp_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384']
EOF

DXVK_CROSS_STAMP="$ANDROID_ROOT/.dxvk_cross_stamp"
EXPECTED_CROSS_STAMP="$(sha256sum "$CROSS_FILE" | awk '{print $1}')"
CURRENT_CROSS_STAMP="$(cat "$DXVK_CROSS_STAMP" 2>/dev/null || true)"
if [[ "$CURRENT_CROSS_STAMP" != "$EXPECTED_CROSS_STAMP" ]]; then
  rm -rf "$DXVK_BUILD"
  printf '%s\n' "$EXPECTED_CROSS_STAMP" > "$DXVK_CROSS_STAMP"
fi

if [[ ! -f "$DXVK_BUILD/build.ninja" ]]; then
  meson setup "$DXVK_BUILD" "$DXVK_SRC" \
    --cross-file "$CROSS_FILE" \
    --buildtype=release \
    -Ddxvk_native_force=true \
    -Ddxvk_native_wsi=sdl3 \
    -Dsdl3_libdir="$SYSROOT/lib" \
    -Denable_d3d9=false \
    -Denable_d3d10=false \
    -Denable_tests=false
else
  meson setup --reconfigure "$DXVK_BUILD" "$DXVK_SRC" \
    --cross-file "$CROSS_FILE" \
    --buildtype=release \
    -Ddxvk_native_force=true \
    -Ddxvk_native_wsi=sdl3 \
    -Dsdl3_libdir="$SYSROOT/lib" \
    -Denable_d3d9=false \
    -Denable_d3d10=false \
    -Denable_tests=false
fi

ninja -C "$DXVK_BUILD" -j "$BUILD_JOBS"

cp -f "$DXVK_BUILD/src/d3d11/libdxvk_d3d11.so" "$SYSROOT/lib/"
cp -f "$DXVK_BUILD/src/dxgi/libdxvk_dxgi.so" "$SYSROOT/lib/"
mkdir -p "$SYSROOT/include/dxvk"
cp -rf "$DXVK_SRC/include/native/"* "$SYSROOT/include/dxvk/"

echo "=== [4/4] Verify arm64-v8a ELFs, symbol visibility, DT_NEEDED, and header probe ==="
for lib in libSDL3.so libdxvk_d3d11.so libdxvk_dxgi.so; do
  path="$SYSROOT/lib/$lib"
  info="$(file "$path")"
  echo "  $lib: $info"
  if [[ "$info" != *"ELF 64-bit"* ]] || [[ "$info" != *"ARM aarch64"* ]]; then
    echo "ERROR: $path is not an ARM aarch64 ELF64 binary" >&2
    exit 1
  fi
  needed="$("$NDK_BIN/llvm-readelf" -d "$path" | grep 'NEEDED' || true)"
  echo "$needed" | sed 's/^/    /'
  if echo "$needed" | grep -qE 'libX11|libwayland|libxcb|libc\.so\.6'; then
    echo "ERROR: $lib unexpectedly depends on desktop Linux libraries" >&2
    exit 1
  fi
  bad_align="$("$NDK_BIN/llvm-readelf" -lW "$path" | awk '$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}')"
  if [[ -n "$bad_align" ]]; then
    echo "ERROR: $lib has LOAD segment alignment < 16 KB ($bad_align)" >&2
    exit 1
  fi
  echo "    16 KB LOAD alignment: OK"
done

D3D11_EXPORTS="$("$NDK_BIN/llvm-nm" -D --defined-only "$SYSROOT/lib/libdxvk_d3d11.so" | grep ' T ' || true)"
D3D11_COUNT="$(echo "$D3D11_EXPORTS" | sed '/^$/d' | wc -l)"
echo "  libdxvk_d3d11.so defined T exports ($D3D11_COUNT):"
echo "$D3D11_EXPORTS" | sed 's/^/    /'
if ! echo "$D3D11_EXPORTS" | grep -q 'D3D11CreateDevice' || \
   ! echo "$D3D11_EXPORTS" | grep -q 'D3D11CreateDeviceAndSwapChain' || \
   [[ "$D3D11_COUNT" -gt 10 ]]; then
  echo "ERROR: libdxvk_d3d11.so export visibility check failed (count=$D3D11_COUNT)" >&2
  exit 1
fi

DXGI_EXPORTS="$("$NDK_BIN/llvm-nm" -D --defined-only "$SYSROOT/lib/libdxvk_dxgi.so" | grep ' T ' || true)"
DXGI_COUNT="$(echo "$DXGI_EXPORTS" | sed '/^$/d' | wc -l)"
echo "  libdxvk_dxgi.so defined T exports ($DXGI_COUNT):"
echo "$DXGI_EXPORTS" | sed 's/^/    /'
if ! echo "$DXGI_EXPORTS" | grep -q 'CreateDXGIFactory' || [[ "$DXGI_COUNT" -gt 20 ]]; then
  echo "ERROR: libdxvk_dxgi.so export visibility check failed (count=$DXGI_COUNT)" >&2
  exit 1
fi

# Verify d3d11_dxvk.cpp headers compile cleanly against staged Android sysroot.
"$NDK_BIN/aarch64-linux-android${ANDROID_API}-clang++" -std=c++20 -fsyntax-only \
  -DWIN32_LEAN_AND_MEAN \
  -I"$SYSROOT/include" \
  -I"$SYSROOT/include/dxvk" \
  -I"$SYSROOT/include/dxvk/windows" \
  -I"$SYSROOT/include/dxvk/directx" \
  -x c++ - <<'EOF'
#include <d3d11.h>
#include <d3dcommon.h>
#include <dxgi.h>
#include <wsi/native_sdl3.h>
#include <SDL3/SDL.h>

HWND probe_hwnd(SDL_Window* w) {
  return dxvk::wsi::toHwnd(w);
}
EOF
echo "  header probe: OK"
echo "=== [android-deps] PASSED ==="
