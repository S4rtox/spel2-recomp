#!/usr/bin/env bash
set -euo pipefail

# Stage user-supplied Android ARM64 FMOD Studio Engine SDK into gitignored
# build/fmod_android/ for packaging libfmod.so, libfmodstudio.so, and fmod.jar
# into the APK. Supports either a .tar.gz archive or an already-extracted SDK
# directory. Never modifies source files.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$REPO_ROOT/build/fmod_android"
STAMP_FILE="$OUT_DIR/.stamp"

has_expected_files() {
  local base="$1"
  [[ -f "$base/api/core/lib/fmod.jar" ]] && \
  [[ -f "$base/api/core/lib/arm64-v8a/libfmod.so" ]] && \
  [[ -f "$base/api/studio/lib/arm64-v8a/libfmodstudio.so" ]]
}

# 1. Explicit or auto-detected extracted SDK directory
SDK_DIR=""
if [[ -n "${FMOD_ANDROID_DIR:-}" ]] && [[ -d "$FMOD_ANDROID_DIR" ]]; then
  SDK_DIR="$FMOD_ANDROID_DIR"
elif [[ -z "${FMOD_ANDROID_ARCHIVE:-}" ]] && has_expected_files "/input/fmod"; then
  SDK_DIR="/input/fmod"
fi

if [[ -n "$SDK_DIR" ]]; then
  if ! has_expected_files "$SDK_DIR"; then
    echo "[prepare_fmod_android] ERROR: $SDK_DIR is missing api/core/lib/fmod.jar or arm64-v8a libfmod*.so" >&2
    exit 1
  fi
  STAMP="dir:$(sha256sum "$SDK_DIR/api/core/lib/arm64-v8a/libfmod.so" "$SDK_DIR/api/studio/lib/arm64-v8a/libfmodstudio.so" | sha256sum | awk '{print $1}')"
  if [[ -f "$STAMP_FILE" ]] && [[ "$(cat "$STAMP_FILE")" == "$STAMP" ]] && has_expected_files "$OUT_DIR"; then
    echo "[prepare_fmod_android] Up to date (dir $SDK_DIR, stamp ${STAMP:4:12})"
    exit 0
  fi
  echo "[prepare_fmod_android] Staging extracted SDK $SDK_DIR -> build/fmod_android/"
  rm -rf "$OUT_DIR"
  mkdir -p "$OUT_DIR/api/core/lib/arm64-v8a" "$OUT_DIR/api/studio/lib/arm64-v8a"
  cp -f "$SDK_DIR/api/core/lib/fmod.jar" "$OUT_DIR/api/core/lib/"
  cp -f "$SDK_DIR/api/core/lib/arm64-v8a/libfmod.so" "$OUT_DIR/api/core/lib/arm64-v8a/"
  cp -f "$SDK_DIR/api/studio/lib/arm64-v8a/libfmodstudio.so" "$OUT_DIR/api/studio/lib/arm64-v8a/"
  if [[ -d "$SDK_DIR/api/core/inc" ]]; then
    mkdir -p "$OUT_DIR/api/core"
    cp -r "$SDK_DIR/api/core/inc" "$OUT_DIR/api/core/"
  fi
  if [[ -d "$SDK_DIR/api/studio/inc" ]]; then
    mkdir -p "$OUT_DIR/api/studio"
    cp -r "$SDK_DIR/api/studio/inc" "$OUT_DIR/api/studio/"
  fi
  echo "$STAMP" > "$STAMP_FILE"
  echo "[prepare_fmod_android] Ready (stamp ${STAMP:4:12})"
  exit 0
fi

# 2. Explicit or auto-detected .tar.gz archive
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
  echo "[prepare_fmod_android] No Android FMOD SDK archive/dir found; APK will use silent null fallback."
  echo "[prepare_fmod_android] Pass --fmod-sdk <archive-or-dir>, place fmodstudioapi*android*.tar.gz in repo root or /input/fmod/, or set FMOD_ANDROID_ARCHIVE."
  exit 0
fi

STAMP="$(sha256sum "$ARCHIVE" | awk '{print $1}')"
if [[ -f "$STAMP_FILE" ]] && [[ "$(cat "$STAMP_FILE")" == "$STAMP" ]] && has_expected_files "$OUT_DIR"; then
  echo "[prepare_fmod_android] Up to date ($ARCHIVE, stamp ${STAMP:0:12})"
  exit 0
fi

echo "[prepare_fmod_android] Extracting $ARCHIVE -> build/fmod_android/"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
tar -xzf "$ARCHIVE" --strip-components=1 -C "$OUT_DIR"

if ! has_expected_files "$OUT_DIR"; then
  echo "[prepare_fmod_android] ERROR: expected fmod.jar and arm64-v8a libfmod*.so after extraction" >&2
  exit 1
fi

echo "$STAMP" > "$STAMP_FILE"
echo "[prepare_fmod_android] Ready (stamp ${STAMP:0:12})"
