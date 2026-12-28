#!/usr/bin/env bash
set -euo pipefail

# Extract user-supplied Android ARM64 FMOD Studio Engine SDK into gitignored
# build/fmod_android/ for packaging libfmod.so, libfmodstudio.so, and fmod.jar
# into the APK. Never modifies source archives.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$REPO_ROOT/build/fmod_android"
STAMP_FILE="$OUT_DIR/.stamp"

ARCHIVE=""
if [[ -n "${FMOD_ANDROID_ARCHIVE:-}" ]]; then
  ARCHIVE="$FMOD_ANDROID_ARCHIVE"
else
  for candidate in \
    /input/fmod/fmodstudioapi*android*.tar.gz \
    "$REPO_ROOT"/fmodstudioapi*android*.tar.gz; do
    if [[ -f "$candidate" ]]; then
      ARCHIVE="$candidate"
      break
    fi
  done
fi

if [[ -z "$ARCHIVE" ]] || [[ ! -f "$ARCHIVE" ]]; then
  echo "[prepare_fmod_android] No Android FMOD SDK archive found; APK will use silent null fallback."
  echo "[prepare_fmod_android] Place fmodstudioapi*android*.tar.gz in repo root or /input/fmod/, or set FMOD_ANDROID_ARCHIVE."
  exit 0
fi

STAMP="$(sha256sum "$ARCHIVE" | awk '{print $1}')"
if [[ -f "$STAMP_FILE" ]] && [[ "$(cat "$STAMP_FILE")" == "$STAMP" ]] && \
   [[ -f "$OUT_DIR/api/core/lib/fmod.jar" ]] && \
   [[ -f "$OUT_DIR/api/core/lib/arm64-v8a/libfmod.so" ]] && \
   [[ -f "$OUT_DIR/api/studio/lib/arm64-v8a/libfmodstudio.so" ]]; then
  echo "[prepare_fmod_android] Up to date ($ARCHIVE, stamp ${STAMP:0:12})"
  exit 0
fi

echo "[prepare_fmod_android] Extracting $ARCHIVE -> build/fmod_android/"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
tar -xzf "$ARCHIVE" --strip-components=1 -C "$OUT_DIR"

if [[ ! -f "$OUT_DIR/api/core/lib/fmod.jar" ]] || \
   [[ ! -f "$OUT_DIR/api/core/lib/arm64-v8a/libfmod.so" ]] || \
   [[ ! -f "$OUT_DIR/api/studio/lib/arm64-v8a/libfmodstudio.so" ]]; then
  echo "[prepare_fmod_android] ERROR: expected fmod.jar and arm64-v8a libfmod*.so after extraction" >&2
  exit 1
fi

echo "$STAMP" > "$STAMP_FILE"
echo "[prepare_fmod_android] Ready (stamp ${STAMP:0:12})"
