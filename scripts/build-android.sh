#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: ./scripts/build-android.sh --game-dir <path> --fmod-sdk <path> [--out <apk>]

Builds an Android ARM64 APK locally from a user-supplied Spelunky 2 Steam install
and official FMOD Engine Android ARM64 SDK inside the `android` Docker container.

Options:
  --game-dir <path>   Path to stock Steam Spelunky 2 directory (containing Spel2.exe)
  --fmod-sdk <path>   Path to extracted official FMOD Engine Android SDK from fmod.com
  --out <apk>         Output APK path (default: build/spel2-android.apk)
  -h, --help          Show this help message

NOTE: Full end-to-end APK assembly is implemented in M6/M7.
EOF
}

GAME_DIR=""
FMOD_SDK=""
OUT_APK="build/spel2-android.apk"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --game-dir)
      [[ $# -ge 2 ]] || { echo "Missing value for --game-dir" >&2; exit 2; }
      GAME_DIR="$2"
      shift 2
      ;;
    --fmod-sdk)
      [[ $# -ge 2 ]] || { echo "Missing value for --fmod-sdk" >&2; exit 2; }
      FMOD_SDK="$2"
      shift 2
      ;;
    --out)
      [[ $# -ge 2 ]] || { echo "Missing value for --out" >&2; exit 2; }
      OUT_APK="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

echo "[build-android] Stub CLI (M0). Full APK build pipeline arrives in M6/M7." >&2
echo "[build-android] Parsed: --game-dir='${GAME_DIR}' --fmod-sdk='${FMOD_SDK}' --out='${OUT_APK}'" >&2
exit 1
