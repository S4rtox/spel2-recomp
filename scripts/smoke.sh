#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

BUILD_DIR="${BUILD_DIR:-build/dev}"
BUILD_JOBS="${BUILD_JOBS:-$(nproc)}"
SPEL2_EXE="${SPEL2_EXE:-/input/spelunky2/Spel2.exe}"

echo "=== [1/6] Clean-room check ==="
python3 scripts/check_clean_room.py

echo "=== [2/6] Prepare & configure spel2_recomp + SwARc (Ninja + Clang + ccache) ==="
python3 scripts/prepare_swarc.py

# Fetch CORE-MATH at SwARc's exact pinned commit from the GitHub mirror when
# gitlab.inria.fr serves its busy/PoW HTML page to automated git clones.
COREMATH_COMMIT="74fcd1094a316164c94481f40f5c9658439bee63"
COREMATH_DIR="${COREMATH_DIR:-build/deps/coremath}"
if [[ ! -d "$COREMATH_DIR/.git" ]] || [[ "$(git -C "$COREMATH_DIR" rev-parse HEAD 2>/dev/null || true)" != "$COREMATH_COMMIT" ]]; then
  rm -rf "$COREMATH_DIR"
  mkdir -p "$(dirname "$COREMATH_DIR")"
  git init "$COREMATH_DIR"
  git -C "$COREMATH_DIR" remote add origin https://github.com/Cactus-proj/core-math.git
  git -C "$COREMATH_DIR" fetch --depth 1 origin "$COREMATH_COMMIT"
  git -C "$COREMATH_DIR" checkout --detach FETCH_HEAD
fi

LLVM_ROOT="$(llvm-config --prefix)"
echo "Using LLVM_ROOT=$LLVM_ROOT (BUILD_DIR=$BUILD_DIR, JOBS=$BUILD_JOBS)"
cmake -S . -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DRECOMP_LLVM_ROOT="$LLVM_ROOT" \
  -DFETCHCONTENT_SOURCE_DIR_COREMATH="$REPO_ROOT/$COREMATH_DIR"

echo "=== [3/6] Build & verify recomp_lift ==="
cmake --build "$BUILD_DIR" --target recomp_lift -j "$BUILD_JOBS"
RECOMP_LIFT="$(find "$BUILD_DIR" -type f -name recomp_lift -executable | head -n 1)"
if [[ -z "$RECOMP_LIFT" ]]; then
  echo "ERROR: recomp_lift executable not found under $BUILD_DIR" >&2
  exit 1
fi
echo "Found $RECOMP_LIFT"
# recomp_lift prints its usage line and exits 2 when invoked with no arguments.
LIFT_USAGE="$("$RECOMP_LIFT" 2>&1 || true)"
echo "$LIFT_USAGE"
if [[ "$LIFT_USAGE" != usage:\ recomp_lift* ]]; then
  echo "ERROR: unexpected recomp_lift output" >&2
  exit 1
fi

echo "=== [4/6] Lift & build spel2_recomp (when Spel2.exe is mounted) ==="
if [[ -f "$SPEL2_EXE" ]]; then
  SPEL2_EXE="$SPEL2_EXE" RECOMP_LIFT="$RECOMP_LIFT" ./scripts/lift.sh
  # Re-configure if spel2_recomp wasn't yet in the build graph (first run on empty build/generated).
  if ! cmake --build "$BUILD_DIR" --target help 2>/dev/null | grep -q '^spel2_recomp:'; then
    cmake -S . -B "$BUILD_DIR" -G Ninja \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_COMPILER=clang \
      -DCMAKE_CXX_COMPILER=clang++ \
      -DCMAKE_C_COMPILER_LAUNCHER=ccache \
      -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
      -DRECOMP_LLVM_ROOT="$LLVM_ROOT" \
      -DFETCHCONTENT_SOURCE_DIR_COREMATH="$REPO_ROOT/$COREMATH_DIR"
  fi
  cmake --build "$BUILD_DIR" --target spel2_precompile_dxbc spel2_recomp -j "$BUILD_JOBS"
  SPEL2_BIN="$BUILD_DIR/spel2_recomp"
  DXBC_TOOL="$BUILD_DIR/spel2_precompile_dxbc"
  DXBC_CACHE="build/shaders/dxbc_cache.bin"
  if [[ ! -x "$SPEL2_BIN" ]]; then
    echo "ERROR: $SPEL2_BIN not built or not executable" >&2
    exit 1
  fi
  if [[ ! -x "$DXBC_TOOL" ]]; then
    echo "ERROR: $DXBC_TOOL not built or not executable" >&2
    exit 1
  fi
  echo "Precompiling DXBC shader cache (in-memory HLSL -> $DXBC_CACHE):"
  python3 scripts/precompile_shaders.py --exe "$SPEL2_EXE" --tool "$DXBC_TOOL" --out "$DXBC_CACHE"
  echo "Binary check:"
  FILE_INFO="$(file "$SPEL2_BIN")"
  echo "  $FILE_INFO"
  if [[ "$FILE_INFO" != *"ELF 64-bit"* ]] || [[ "$FILE_INFO" != *"x86-64"* ]]; then
    echo "ERROR: unexpected binary format for $SPEL2_BIN" >&2
    exit 1
  fi
  LDD_OUT="$(ldd "$SPEL2_BIN")"
  if echo "$LDD_OUT" | grep -q "not found"; then
    echo "ERROR: missing shared library dependencies for $SPEL2_BIN:" >&2
    echo "$LDD_OUT" >&2
    exit 1
  fi
  echo "  ldd: all shared libraries resolved"

  echo "Headless boot check (must present 5 frames via dxvk-native + Lavapipe using DXBC cache only):"
  BOOT_LOG="$(timeout 90s xvfb-run -a env DXVK_LOG_PATH=none SPEL2_DXBC_CACHE="$DXBC_CACHE" SPEL2_NO_RUNTIME_D3DCOMPILER=1 SPEL2_MAX_FRAMES=5 DXVK_WSI_DRIVER=SDL3 VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy SPEL2_BACKGROUND=1 "$SPEL2_BIN" --game-dir "$(dirname "$SPEL2_EXE")" 2>&1)"
  echo "$BOOT_LOG" | grep -E '^\[|^warning:|^FATAL:' | tail -n 40 || true
  if ! echo "$BOOT_LOG" | grep -q '\[d3dcompiler\] shader cache summary: 198 hits, 0 misses'; then
    echo "ERROR: headless boot did not achieve 198/198 DXBC shader cache hits" >&2
    echo "$BOOT_LOG" | tail -n 80 >&2
    exit 1
  fi
  if ! echo "$BOOT_LOG" | grep -q '\[dxgi\] Present frame 5'; then
    echo "ERROR: headless boot did not present 5 frames" >&2
    echo "$BOOT_LOG" | tail -n 80 >&2
    exit 1
  fi
  echo "  headless boot: 198/198 DXBC cache hits & presented 5 frames cleanly via dxvk-native"
else
  echo "SKIP: $SPEL2_EXE not mounted (CI / no-game mode)"
fi

echo "=== [5/6] Build all targets ==="
cmake --build "$BUILD_DIR" -j "$BUILD_JOBS"

echo "=== [6/6] Run SwARc CTest suite (headless Xvfb + dummy audio) ==="
timeout 240s xvfb-run -a env SDL_AUDIODRIVER=dummy \
  ctest --test-dir "$BUILD_DIR" --output-on-failure --repeat until-pass:2 -j "$BUILD_JOBS"

echo "=== [smoke] PASSED ==="
