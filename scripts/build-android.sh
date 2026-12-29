#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: ./scripts/build-android.sh --game-dir <path> [--fmod-sdk <path> | --no-fmod] [options]

Builds a signed local Android ARM64 APK inside Docker from a user-supplied
Steam copy of Spelunky 2 (Spel2.exe) and official FMOD Engine Android SDK.

Required:
  --game-dir <path>        Path to stock Steam Spelunky 2 directory (containing Spel2.exe)
  --fmod-sdk <path>        Path to official FMOD Android SDK (.tar.gz archive or extracted dir)
                           (or pass --no-fmod for a silent-audio build)

Options:
  --out <apk>              Output APK path (default: build/spel2-android.apk)
  --bundle-exe             Embed Spel2.exe inside APK assets (large APK; skips manual import)
  --debug                  Enable default debug logging/profile output on Android (off by default)
  --no-fmod                Build without FMOD audio libraries (silent fallback)
  --skip-build-images      Do not auto-build missing Docker images
  --allow-unknown-build    Proceed even if Spel2.exe SHA-256 is not in metadata/supported_builds.json
  -h, --help               Show this help message
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

GAME_DIR=""
FMOD_SDK=""
OUT_APK="build/spel2-android.apk"
BUNDLE_EXE=0
DEBUG_BUILD=0
NO_FMOD=0
SKIP_BUILD_IMAGES=0
ALLOW_UNKNOWN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --game-dir)
      [[ $# -ge 2 ]] || { echo "Missing value for --game-dir" >&2; exit 2; }
      GAME_DIR="$2"; shift 2 ;;
    --fmod-sdk)
      [[ $# -ge 2 ]] || { echo "Missing value for --fmod-sdk" >&2; exit 2; }
      FMOD_SDK="$2"; shift 2 ;;
    --out)
      [[ $# -ge 2 ]] || { echo "Missing value for --out" >&2; exit 2; }
      OUT_APK="$2"; shift 2 ;;
    --bundle-exe)
      BUNDLE_EXE=1; shift ;;
    --debug)
      DEBUG_BUILD=1; shift ;;
    --no-fmod)
      NO_FMOD=1; shift ;;
    --skip-build-images)
      SKIP_BUILD_IMAGES=1; shift ;;
    --allow-unknown-build)
      ALLOW_UNKNOWN=1; shift ;;
    -h|--help)
      usage; exit 0 ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2 ;;
  esac
done

if [[ -z "$GAME_DIR" ]]; then
  echo "ERROR: --game-dir is required." >&2
  usage >&2
  exit 2
fi
if [[ ! -d "$GAME_DIR" ]]; then
  echo "ERROR: --game-dir does not exist: $GAME_DIR" >&2
  exit 1
fi
GAME_DIR="$(cd "$GAME_DIR" && pwd)"
SPEL2_EXE="$GAME_DIR/Spel2.exe"
if [[ ! -f "$SPEL2_EXE" ]]; then
  echo "ERROR: Spel2.exe not found in $GAME_DIR" >&2
  exit 1
fi

if [[ "$NO_FMOD" -eq 0 ]] && [[ -z "$FMOD_SDK" ]]; then
  echo "ERROR: pass --fmod-sdk <archive-or-dir> or --no-fmod." >&2
  usage >&2
  exit 2
fi

FMOD_MOUNT_DIR=""
FMOD_CONTAINER_ENV=()
if [[ "$NO_FMOD" -eq 0 ]]; then
  if [[ -f "$FMOD_SDK" ]]; then
    FMOD_ABS="$(cd "$(dirname "$FMOD_SDK")" && pwd)/$(basename "$FMOD_SDK")"
    FMOD_MOUNT_DIR="$(dirname "$FMOD_ABS")"
    FMOD_CONTAINER_ENV=(env "FMOD_ANDROID_ARCHIVE=/input/fmod/$(basename "$FMOD_ABS")")
  elif [[ -d "$FMOD_SDK" ]]; then
    FMOD_ABS="$(cd "$FMOD_SDK" && pwd)"
    FMOD_MOUNT_DIR="$FMOD_ABS"
    FMOD_CONTAINER_ENV=(env "FMOD_ANDROID_DIR=/input/fmod")
  else
    echo "ERROR: --fmod-sdk path not found: $FMOD_SDK" >&2
    exit 1
  fi
fi

if ! command -v docker >/dev/null 2>&1; then
  echo "ERROR: docker is required to run spel2-recomp builds." >&2
  exit 1
fi

echo "=== [1/5] Verify Spel2.exe SHA-256 ==="
ACTUAL_SHA="$(sha256sum "$SPEL2_EXE" | awk '{print $1}')"
SUPPORTED="$(python3 - "$REPO_ROOT/metadata/supported_builds.json" "$ACTUAL_SHA" <<'PY'
import json, pathlib, sys
meta = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
want = sys.argv[2].lower()
for b in meta.get("builds", []):
    if b.get("sha256", "").lower() == want:
        print(b.get("name", "supported"))
        sys.exit(0)
sys.exit(1)
PY
)" || true

if [[ -n "$SUPPORTED" ]]; then
  echo "  OK: $SUPPORTED ($ACTUAL_SHA)"
elif [[ "$ALLOW_UNKNOWN" -eq 1 ]]; then
  echo "  WARNING: unknown SHA-256 ($ACTUAL_SHA); continuing due to --allow-unknown-build"
else
  echo "ERROR: unsupported Spel2.exe SHA-256: $ACTUAL_SHA" >&2
  echo "  Expected a build listed in metadata/supported_builds.json." >&2
  echo "  Pass --allow-unknown-build to force continuing anyway." >&2
  exit 1
fi

if [[ "$SKIP_BUILD_IMAGES" -eq 0 ]]; then
  MISSING_IMAGES=()
  docker image inspect spel2-recomp-dev:local >/dev/null 2>&1 || MISSING_IMAGES+=(dev)
  docker image inspect spel2-recomp-android:local >/dev/null 2>&1 || MISSING_IMAGES+=(android)
  if [[ ${#MISSING_IMAGES[@]} -gt 0 ]]; then
    echo "=== [2/5] Build missing Docker image(s): ${MISSING_IMAGES[*]} ==="
    ./scripts/dk build "${MISSING_IMAGES[@]}"
  else
    echo "=== [2/5] Docker images ready (dev, android) ==="
  fi
else
  echo "=== [2/5] Skipping Docker image check (--skip-build-images) ==="
fi

echo "=== [3/5] Lift Spel2.exe & precompile DXBC shader cache (dev container) ==="
SPELUNKY2_DIR="$GAME_DIR" ./scripts/dk dev bash -euo pipefail -c '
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
  python3 scripts/prepare_swarc.py
  LLVM_ROOT="$(llvm-config --prefix)"
  cmake -S . -B build/dev -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache \
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DRECOMP_LLVM_ROOT="$LLVM_ROOT" \
    -DFETCHCONTENT_SOURCE_DIR_COREMATH="/workspace/$COREMATH_DIR"
  cmake --build build/dev --target recomp_lift spel2_precompile_dxbc -j "$(nproc)"
  ./scripts/lift.sh
  python3 scripts/precompile_shaders.py --exe /input/spelunky2/Spel2.exe --tool build/dev/spel2_precompile_dxbc --out build/shaders/dxbc_cache.bin
  python3 scripts/extract_touch_icons.py --exe /input/spelunky2/Spel2.exe --out build/android/touch_icons --launcher-icon-out build/android/launcher_icon/ic_launcher_fg.png
'

echo "=== [4/5] Cross-compile arm64-v8a & assemble APK (android container) ==="
APK_ARGS=()
if [[ "$BUNDLE_EXE" -eq 1 ]]; then
  APK_ARGS+=(--bundle-exe)
fi
if [[ "$DEBUG_BUILD" -eq 1 ]]; then
  APK_ARGS+=(--debug)
fi

EXPECTED_DXVK_STAMP="$(cat "$REPO_ROOT"/patches/dxvk/*.patch | sha256sum | awk '{print $1}')"
CURRENT_DXVK_STAMP="$(cat "$REPO_ROOT/build/android/src/dxvk-native/.spel2_patch_stamp" 2>/dev/null || true)"

if [[ "$NO_FMOD" -eq 1 ]]; then
  SPELUNKY2_DIR="$GAME_DIR" ./scripts/dk android env "EXPECTED_DXVK_STAMP=$EXPECTED_DXVK_STAMP" "CURRENT_DXVK_STAMP=$CURRENT_DXVK_STAMP" bash -euo pipefail -c '
    READELF="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
    NEED_DEPS=0
    if [[ ! -f build/android/sysroot/lib/libdxvk_d3d11.so ]] || [[ ! -f build/android/sysroot/lib/libSDL3.so ]] || [[ "$CURRENT_DXVK_STAMP" != "$EXPECTED_DXVK_STAMP" ]]; then
      NEED_DEPS=1
    else
      for so in build/android/sysroot/lib/libSDL3.so build/android/sysroot/lib/libdxvk_d3d11.so build/android/sysroot/lib/libdxvk_dxgi.so; do
        if [[ -n "$("$READELF" -lW "$so" | awk '\''$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}'\'')" ]]; then
          NEED_DEPS=1
          break
        fi
      done
    fi
    if [[ "$NEED_DEPS" -eq 1 ]]; then
      ./scripts/build_android_deps.sh
    fi
    ./scripts/build_android_apk.sh "$@"
  ' _ "${APK_ARGS[@]}"
else
  SPELUNKY2_DIR="$GAME_DIR" FMOD_SDK_DIR="$FMOD_MOUNT_DIR" ./scripts/dk android \
    "${FMOD_CONTAINER_ENV[@]}" env "EXPECTED_DXVK_STAMP=$EXPECTED_DXVK_STAMP" "CURRENT_DXVK_STAMP=$CURRENT_DXVK_STAMP" bash -euo pipefail -c '
      READELF="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
      NEED_DEPS=0
      if [[ ! -f build/android/sysroot/lib/libdxvk_d3d11.so ]] || [[ ! -f build/android/sysroot/lib/libSDL3.so ]] || [[ "$CURRENT_DXVK_STAMP" != "$EXPECTED_DXVK_STAMP" ]]; then
        NEED_DEPS=1
      else
        for so in build/android/sysroot/lib/libSDL3.so build/android/sysroot/lib/libdxvk_d3d11.so build/android/sysroot/lib/libdxvk_dxgi.so; do
          if [[ -n "$("$READELF" -lW "$so" | awk '\''$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}'\'')" ]]; then
            NEED_DEPS=1
            break
          fi
        done
      fi
      if [[ "$NEED_DEPS" -eq 1 ]]; then
        ./scripts/build_android_deps.sh
      fi
      ./scripts/build_android_apk.sh "$@"
    ' _ "${APK_ARGS[@]}"
fi

echo "=== [5/5] Copy output APK ==="
BUILT_APK="$REPO_ROOT/build/android/spel2-android-built.apk"
if [[ ! -f "$BUILT_APK" ]]; then
  echo "ERROR: expected APK not found at $BUILT_APK" >&2
  exit 1
fi
mkdir -p "$(dirname "$OUT_APK")"
cp -f "$BUILT_APK" "$OUT_APK"
echo "  Built: $OUT_APK ($(du -h "$OUT_APK" | awk '{print $1}'))"
echo ""
echo "Next steps:"
echo "  adb install --user 0 -r \"$OUT_APK\""
if [[ "$BUNDLE_EXE" -eq 0 ]]; then
  echo "  # Then either import Spel2.exe inside the app UI, or push via ADB:"
  echo "  adb shell mkdir -p /sdcard/Android/data/com.spel2recomp.app/files"
  echo "  adb push \"$SPEL2_EXE\" /sdcard/Android/data/com.spel2recomp.app/files/Spel2.exe"
fi
echo "  adb shell am start -n com.spel2recomp.app/.LauncherActivity"
