#!/usr/bin/env bash
set -euo pipefail

# Stage Android ARM64 native libraries + precompiled DXBC shader cache and
# assemble the debug APK inside the `android` Docker container.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

BUNDLE_EXE=0
DEBUG_BUILD=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --bundle-exe) BUNDLE_EXE=1; shift ;;
    --debug) DEBUG_BUILD=1; shift ;;
    -h|--help)
      echo "Usage: $0 [--bundle-exe] [--debug]"
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 2
      ;;
  esac
done

if [[ -z "${ANDROID_NDK_HOME:-}" ]] || [[ ! -d "$ANDROID_NDK_HOME" ]]; then
  echo "ERROR: ANDROID_NDK_HOME is not set or missing (run inside ./scripts/dk android)" >&2
  exit 1
fi

DXBC_CACHE="$REPO_ROOT/build/shaders/dxbc_cache.bin"
if [[ ! -f "$DXBC_CACHE" ]]; then
  echo "ERROR: $DXBC_CACHE not found. Run './scripts/dk dev ./scripts/smoke.sh' first." >&2
  exit 1
fi

echo "=== [1/4] Prepare FMOD Android & build arm64-v8a native libraries ==="
./scripts/prepare_fmod_android.sh
./scripts/build_android_native.sh

echo "=== [2/4] Stage jniLibs/arm64-v8a and assets ==="
STAGE="$REPO_ROOT/build/android/apk_stage"
JNILIBS="$STAGE/jniLibs/arm64-v8a"
ASSETS="$STAGE/assets"
SYSROOT="$REPO_ROOT/build/android/sysroot"
BUILD_SPEL2="$REPO_ROOT/build/android/build-spel2"
NDK_LIBCXX="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"

rm -rf "$STAGE"
mkdir -p "$JNILIBS" "$ASSETS"

cp -f "$NDK_LIBCXX" "$JNILIBS/"
cp -f "$SYSROOT/lib/libSDL3.so" "$JNILIBS/"
cp -f "$SYSROOT/lib/libdxvk_dxgi.so" "$JNILIBS/"
cp -f "$SYSROOT/lib/libdxvk_d3d11.so" "$JNILIBS/"
if [[ -f "$REPO_ROOT/build/fmod_android/api/core/lib/arm64-v8a/libfmod.so" ]] && \
   [[ -f "$REPO_ROOT/build/fmod_android/api/studio/lib/arm64-v8a/libfmodstudio.so" ]]; then
  cp -f "$REPO_ROOT/build/fmod_android/api/core/lib/arm64-v8a/libfmod.so" "$JNILIBS/"
  cp -f "$REPO_ROOT/build/fmod_android/api/studio/lib/arm64-v8a/libfmodstudio.so" "$JNILIBS/"
else
  echo "  WARNING: FMOD Android .so files not present; APK will use silent fallback"
fi
find "$BUILD_SPEL2/swarc" -maxdepth 4 -name 'librecomp_*.so' -exec cp -f {} "$JNILIBS/" \;
cp -f "$BUILD_SPEL2/libspel2.so" "$JNILIBS/"

echo "  staged jniLibs/arm64-v8a:"
ls -lh "$JNILIBS" | sed 's/^/    /'

NDK_READELF="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
for so in "$JNILIBS"/*.so; do
  bad_align="$("$NDK_READELF" -lW "$so" | awk '$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}')"
  if [[ -n "$bad_align" ]]; then
    echo "ERROR: $(basename "$so") has LOAD segment alignment < 16 KB ($bad_align)" >&2
    exit 1
  fi
done
echo "  16 KB ELF LOAD alignment: OK (all staged .so files)"

cp -f "$DXBC_CACHE" "$ASSETS/dxbc_cache.bin"
TOUCH_ICONS_DIR="$REPO_ROOT/build/android/touch_icons"
if [[ -d "$TOUCH_ICONS_DIR" ]] && compgen -G "$TOUCH_ICONS_DIR/*.png" >/dev/null; then
  mkdir -p "$ASSETS/spel2_icons"
  cp -f "$TOUCH_ICONS_DIR"/*.png "$ASSETS/spel2_icons/"
  echo "  staged $(ls -1 "$ASSETS/spel2_icons"/*.png | wc -l) Spelunky 2 touch icons into assets/spel2_icons/"
fi
LAUNCHER_ICON_FG="$REPO_ROOT/build/android/launcher_icon/ic_launcher_fg.png"
if [[ -f "$LAUNCHER_ICON_FG" ]]; then
  mkdir -p "$STAGE/res/drawable-xxxhdpi"
  cp -f "$LAUNCHER_ICON_FG" "$STAGE/res/drawable-xxxhdpi/ic_launcher_fg.png"
  echo "  staged Au ghost_stun adaptive launcher icon foreground"
else
  mkdir -p "$STAGE/res/drawable"
  cp -f "$REPO_ROOT/android/app/src/main/res/drawable/ic_launcher_fg_fallback.xml" "$STAGE/res/drawable/ic_launcher_fg.xml"
  echo "  staged clean-room fallback launcher icon foreground"
fi
if [[ "$BUNDLE_EXE" -eq 1 ]]; then
  SPEL2_EXE="${SPEL2_EXE:-/input/spelunky2/Spel2.exe}"
  if [[ ! -f "$SPEL2_EXE" ]]; then
    echo "ERROR: --bundle-exe requested but $SPEL2_EXE not found" >&2
    exit 1
  fi
  echo "  bundling Spel2.exe into assets/"
  cp -f "$SPEL2_EXE" "$ASSETS/Spel2.exe"
fi

DEBUG_KEYSTORE="$REPO_ROOT/build/android/debug.keystore"
if [[ ! -f "$DEBUG_KEYSTORE" ]]; then
  echo "  generating persistent debug keystore at $DEBUG_KEYSTORE"
  keytool -genkeypair -v \
    -keystore "$DEBUG_KEYSTORE" \
    -storepass android \
    -alias androiddebugkey \
    -keypass android \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US"
fi

OUT_APK="$REPO_ROOT/build/android/spel2-android-built.apk"
if [[ "$DEBUG_BUILD" -eq 1 ]]; then
  echo "=== [3/4] Assemble debug APK with Gradle (spel2Debug=true) ==="
  gradle --no-daemon -p "$REPO_ROOT/android" -Pspel2Debug=true assembleDebug
  cp -f "$REPO_ROOT/android/app/build/outputs/apk/debug/app-debug.apk" "$OUT_APK"
else
  echo "=== [3/4] Assemble release APK with Gradle (spel2Debug=false, non-debuggable) ==="
  gradle --no-daemon -p "$REPO_ROOT/android" -Pspel2Debug=false assembleRelease
  cp -f "$REPO_ROOT/android/app/build/outputs/apk/release/app-release.apk" "$OUT_APK"
fi

echo "=== [4/4] Verify APK contents, 16 KB alignment & debuggable flag ==="
APK_LIST="$(unzip -l "$OUT_APK")"
for req in \
  'lib/arm64-v8a/libc++_shared.so' \
  'lib/arm64-v8a/libSDL3.so' \
  'lib/arm64-v8a/libdxvk_dxgi.so' \
  'lib/arm64-v8a/libdxvk_d3d11.so' \
  'lib/arm64-v8a/libspel2.so' \
  'assets/dxbc_cache.bin' \
  'classes.dex'; do
  if ! echo "$APK_LIST" | grep -q "$req"; then
    echo "ERROR: APK missing required entry: $req" >&2
    exit 1
  fi
done
if [[ -f "$JNILIBS/libfmodstudio.so" ]]; then
  for req in 'lib/arm64-v8a/libfmod.so' 'lib/arm64-v8a/libfmodstudio.so'; do
    if ! echo "$APK_LIST" | grep -q "$req"; then
      echo "ERROR: APK missing required FMOD entry: $req" >&2
      exit 1
    fi
  done
fi

BUILD_TOOLS_DIR="${ANDROID_SDK_ROOT:-/opt/android-sdk}/build-tools/35.0.0"
if [[ -x "$BUILD_TOOLS_DIR/zipalign" ]]; then
  "$BUILD_TOOLS_DIR/zipalign" -c -P 16 4 "$OUT_APK"
  echo "  zipalign -P 16: OK"
fi
if [[ "$DEBUG_BUILD" -eq 0 ]] && [[ -x "$BUILD_TOOLS_DIR/aapt2" ]]; then
  if "$BUILD_TOOLS_DIR/aapt2" dump badging "$OUT_APK" | grep -q 'application-debuggable'; then
    echo "ERROR: release APK unexpectedly has application-debuggable set" >&2
    exit 1
  fi
  echo "  debuggable flag: false (release)"
fi
echo "  APK verified: $OUT_APK ($(du -h "$OUT_APK" | awk '{print $1}'))"
echo "=== [android-apk] PASSED ==="
