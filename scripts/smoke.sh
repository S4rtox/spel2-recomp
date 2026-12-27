#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

echo "=== [1/5] Clean-room check ==="
python3 scripts/check_clean_room.py

echo "=== [2/5] Prepare & configure SwARc (Ninja + Clang + ccache) ==="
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
echo "Using LLVM_ROOT=$LLVM_ROOT"
cmake -S build/swarc_src -B build/swarc -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DRECOMP_LLVM_ROOT="$LLVM_ROOT" \
  -DFETCHCONTENT_SOURCE_DIR_COREMATH="$REPO_ROOT/$COREMATH_DIR"

echo "=== [3/5] Build SwARc ==="
cmake --build build/swarc -j "$(nproc)"

echo "=== [4/5] Verify recomp_lift executable ==="
RECOMP_LIFT="$(find build/swarc -type f -name recomp_lift -executable | head -n 1)"
if [[ -z "$RECOMP_LIFT" ]]; then
  echo "ERROR: recomp_lift executable not found under build/swarc" >&2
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

echo "=== [5/5] Run SwARc CTest suite (headless Xvfb + dummy audio) ==="
xvfb-run -a env SDL_AUDIODRIVER=dummy \
  ctest --test-dir build/swarc --output-on-failure -j "$(nproc)"

# --- M2+ extension point -----------------------------------------------------
# In M2/M3+, extend this script to launch the recompiled Spel2 binary under:
#   timeout 30s xvfb-run -a env SDL_AUDIODRIVER=dummy \
#     VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
#     ./build/spel2/spel2_recomp ...
# and capture [UNIMPL] <dll>!<func> lines or guest RIP/register dumps on crash.
echo "=== [smoke] M0 PASSED ==="
