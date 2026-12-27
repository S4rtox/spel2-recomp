#!/usr/bin/env bash
set -euo pipefail

# Extract user-supplied Linux x86-64 FMOD Studio Engine SDK into gitignored
# build/fmod_linux/ so src/hle/fmod_bridge.cpp can dlopen libfmod.so and
# libfmodstudio.so at runtime. Never modifies source archives.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$REPO_ROOT/build/fmod_linux"
STAMP_FILE="$OUT_DIR/.stamp"

ARCHIVE=""
if [[ -n "${FMOD_LINUX_ARCHIVE:-}" ]]; then
  ARCHIVE="$FMOD_LINUX_ARCHIVE"
else
  for candidate in \
    /input/fmod/fmodstudioapi*linux*.tar.gz \
    "$REPO_ROOT"/fmodstudioapi*linux*.tar.gz; do
    if [[ -f "$candidate" ]]; then
      ARCHIVE="$candidate"
      break
    fi
  done
fi

if [[ -z "$ARCHIVE" ]] || [[ ! -f "$ARCHIVE" ]]; then
  echo "[prepare_fmod] No Linux FMOD SDK archive found; fmod_bridge will use silent null fallback."
  echo "[prepare_fmod] Place fmodstudioapi*linux*.tar.gz in repo root or /input/fmod/, or set FMOD_LINUX_ARCHIVE."
  exit 0
fi

STAMP="$(sha256sum "$ARCHIVE" | awk '{print $1}')"
if [[ -f "$STAMP_FILE" ]] && [[ "$(cat "$STAMP_FILE")" == "$STAMP" ]] && \
   [[ -f "$OUT_DIR/api/core/lib/x86_64/libfmod.so" ]] && \
   [[ -f "$OUT_DIR/api/studio/lib/x86_64/libfmodstudio.so" ]]; then
  echo "[prepare_fmod] Up to date ($ARCHIVE, stamp ${STAMP:0:12})"
  exit 0
fi

echo "[prepare_fmod] Extracting $ARCHIVE -> build/fmod_linux/"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
tar -xzf "$ARCHIVE" --strip-components=1 -C "$OUT_DIR"

if [[ ! -f "$OUT_DIR/api/core/lib/x86_64/libfmod.so" ]] || \
   [[ ! -f "$OUT_DIR/api/studio/lib/x86_64/libfmodstudio.so" ]]; then
  echo "[prepare_fmod] ERROR: expected api/{core,studio}/lib/x86_64/libfmod*.so after extraction" >&2
  exit 1
fi

echo "$STAMP" > "$STAMP_FILE"
echo "[prepare_fmod] Ready (stamp ${STAMP:0:12})"
