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
  cmake --build "$BUILD_DIR" --target spel2_recomp -j "$BUILD_JOBS"
  SPEL2_BIN="$BUILD_DIR/spel2_recomp"
  if [[ ! -x "$SPEL2_BIN" ]]; then
    echo "ERROR: $SPEL2_BIN not built or not executable" >&2
    exit 1
  fi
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

  echo "Headless boot check (must reach D3D11CreateDevice*):"
  BOOT_LOG="$(timeout 30s xvfb-run -a env LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy SPEL2_BACKGROUND=1 "$SPEL2_BIN" 2>&1 || true)"
  echo "$BOOT_LOG" | grep -E '^\[|^warning:|^FATAL:' || true
  if ! echo "$BOOT_LOG" | grep -qE '\[UNIMPL\] d3d11\.dll!D3D11CreateDevice(AndSwapChain)?'; then
    echo "ERROR: headless boot did not reach d3d11.dll!D3D11CreateDevice*" >&2
    echo "$BOOT_LOG" >&2
    exit 1
  fi
  echo "  headless boot: reached d3d11.dll!D3D11CreateDevice*"
else
  echo "SKIP: $SPEL2_EXE not mounted (CI / no-game mode)"
fi

echo "=== [5/6] Build all targets ==="
cmake --build "$BUILD_DIR" -j "$BUILD_JOBS"

echo "=== [6/6] Run SwARc CTest suite (headless Xvfb + dummy audio) ==="
timeout 240s xvfb-run -a env SDL_AUDIODRIVER=dummy \
  ctest --test-dir "$BUILD_DIR" --output-on-failure --repeat until-pass:2 -j "$BUILD_JOBS"

echo "=== [smoke] PASSED ==="
