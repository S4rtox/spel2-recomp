#!/usr/bin/env bash
set -euo pipefail

# Interactive desktop Linux launcher for spel2_recomp inside the dev Docker
# container (zero host installs). Forwards display (X11/XWayland or Wayland),
# PulseAudio/PipeWire-Pulse, gamepads, and hardware Vulkan (with Lavapipe
# software fallback).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

usage() {
  cat <<'EOF'
Usage: ./scripts/run-linux.sh [options] [-- <extra spel2_recomp args>]

Options:
  --sw                  Force Mesa Lavapipe software Vulkan
  --x11                 Force SDL X11/XWayland backend (default if DISPLAY is set)
  --wayland             Force SDL Wayland backend
  --manifest <path>     Write clean-room D3D11 JSON manifest for M5
  --manifest-frame <N>  Frame number to capture for --manifest/--dump-bmp (default: 30)
  --dump-bmp <path>     Dump backbuffer BMP for visual inspection
  --max-frames <N>      Exit cleanly after presenting N frames
  --single-pad          Cap XInput to 1 gamepad (duplicate-player guard)
  --force-audio         Override muted/0.0 startup FMOD mixer buses
  --profile             Print 60-frame timing breakdown (sim vs bridge vs present)
  --verbose-shaders     Print per-shader D3DCompile/vkd3d diagnostics at startup
  -h, --help            Show this help message
EOF
}

FORCE_SW=0
VIDEO_DRV=""
MANIFEST_PATH=""
MANIFEST_FRAME=""
DUMP_BMP=""
MAX_FRAMES=""
SINGLE_PAD=0
FORCE_AUDIO=0
PROFILE=0
VERBOSE_SHADERS=0
EXTRA_ARGS=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --sw) FORCE_SW=1; shift ;;
    --x11) VIDEO_DRV="x11"; shift ;;
    --wayland) VIDEO_DRV="wayland"; shift ;;
    --manifest) MANIFEST_PATH="$2"; shift 2 ;;
    --manifest-frame) MANIFEST_FRAME="$2"; shift 2 ;;
    --dump-bmp) DUMP_BMP="$2"; shift 2 ;;
    --max-frames) MAX_FRAMES="$2"; shift 2 ;;
    --single-pad) SINGLE_PAD=1; shift ;;
    --force-audio) FORCE_AUDIO=1; shift ;;
    --profile) PROFILE=1; shift ;;
    --verbose-shaders) VERBOSE_SHADERS=1; shift ;;
    -h|--help) usage; exit 0 ;;
    --) shift; EXTRA_ARGS+=("$@"); break ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

# Load local .env (SPELUNKY2_DIR, FMOD_SDK_DIR) safely without word-splitting spaces.
if [[ -f "$REPO_ROOT/.env" ]]; then
  while IFS= read -r line || [[ -n "$line" ]]; do
    line="${line%$'\r'}"
    [[ -z "$line" || "$line" == \#* || "$line" != *=* ]] && continue
    key="${line%%=*}"
    val="${line#*=}"
    val="${val#\"}"; val="${val%\"}"
    val="${val#\'}"; val="${val%\'}"
    export "$key=$val"
  done < "$REPO_ROOT/.env"
fi

mkdir -p "$REPO_ROOT/.empty_input" "$REPO_ROOT/.empty_fmod" "$REPO_ROOT/build/saves"

# Ensure FMOD Linux SDK is extracted (auto-discovers fmodstudioapi*linux*.tar.gz).
if [[ ! -f "$REPO_ROOT/build/fmod_linux/api/studio/lib/x86_64/libfmodstudio.so" ]]; then
  "$REPO_ROOT/scripts/dk" dev ./scripts/prepare_fmod.sh
fi

# Ensure spel2_recomp and precompiled DXBC shader cache are built.
if [[ ! -x "$REPO_ROOT/build/dev/spel2_recomp" ]]; then
  "$REPO_ROOT/scripts/dk" dev cmake --build build/dev --target spel2_precompile_dxbc spel2_recomp -j "$(nproc)"
fi
if [[ ! -f "$REPO_ROOT/build/shaders/dxbc_cache.bin" ]]; then
  if [[ ! -x "$REPO_ROOT/build/dev/spel2_precompile_dxbc" ]]; then
    "$REPO_ROOT/scripts/dk" dev cmake --build build/dev --target spel2_precompile_dxbc -j "$(nproc)"
  fi
  "$REPO_ROOT/scripts/dk" dev python3 scripts/precompile_shaders.py \
    --exe /input/spelunky2/Spel2.exe \
    --tool build/dev/spel2_precompile_dxbc \
    --out build/shaders/dxbc_cache.bin
fi

HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
GAME_DIR="${SPELUNKY2_DIR:-$REPO_ROOT/.empty_input}"
FMOD_DIR="${FMOD_SDK_DIR:-$REPO_ROOT/.empty_fmod}"

DOCKER_ARGS=(
  run --rm --ipc=host
  --user "${HOST_UID}:${HOST_GID}"
  -e "HOME=/cache/home"
  -e "XDG_CACHE_HOME=/cache/xdg"
  -e "DXVK_WSI_DRIVER=SDL3"
  -e "DXVK_LOG_PATH=none"
  -e "SPEL2_DXBC_CACHE=build/shaders/dxbc_cache.bin"
  -v "$REPO_ROOT:/workspace"
  -v "$GAME_DIR:/input/spelunky2:ro"
  -v "$FMOD_DIR:/input/fmod:ro"
  -v "$REPO_ROOT/build/saves:/cache/home/.local/share/spel2"
  -w /workspace
)

if [[ -t 0 ]]; then
  DOCKER_ARGS+=(-it)
fi

# Display passthrough
if [[ -z "$VIDEO_DRV" ]]; then
  if [[ -n "${DISPLAY:-}" ]]; then
    VIDEO_DRV="x11"
  elif [[ -n "${WAYLAND_DISPLAY:-}" ]]; then
    VIDEO_DRV="wayland"
  else
    VIDEO_DRV="x11"
  fi
fi
DOCKER_ARGS+=(-e "SDL_VIDEODRIVER=$VIDEO_DRV")

if [[ -d /tmp/.X11-unix ]]; then
  DOCKER_ARGS+=(-v "/tmp/.X11-unix:/tmp/.X11-unix:ro")
fi
if [[ -n "${DISPLAY:-}" ]]; then
  DOCKER_ARGS+=(-e "DISPLAY=$DISPLAY")
fi
if [[ -n "${XAUTHORITY:-}" ]] && [[ -f "$XAUTHORITY" ]]; then
  DOCKER_ARGS+=(-v "$XAUTHORITY:/tmp/.Xauthority:ro" -e "XAUTHORITY=/tmp/.Xauthority")
fi
if [[ -n "${WAYLAND_DISPLAY:-}" ]] && [[ -n "${XDG_RUNTIME_DIR:-}" ]] && \
   [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]]; then
  DOCKER_ARGS+=(-v "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY:/tmp/xdg/$WAYLAND_DISPLAY"
                -e "WAYLAND_DISPLAY=$WAYLAND_DISPLAY"
                -e "XDG_RUNTIME_DIR=/tmp/xdg")
fi

# Audio passthrough (PulseAudio / PipeWire-Pulse)
if [[ -n "${XDG_RUNTIME_DIR:-}" ]] && [[ -S "$XDG_RUNTIME_DIR/pulse/native" ]]; then
  DOCKER_ARGS+=(-v "$XDG_RUNTIME_DIR/pulse/native:/tmp/pulse-native"
                -e "PULSE_SERVER=unix:/tmp/pulse-native"
                -e "SDL_AUDIODRIVER=pulseaudio")
else
  DOCKER_ARGS+=(-e "SDL_AUDIODRIVER=dummy")
fi

# Gamepad / HID input passthrough
if [[ -d /dev/input ]]; then
  DOCKER_ARGS+=(--device /dev/input:/dev/input)
fi
for hid in /dev/hidraw*; do
  if [[ -e "$hid" ]] && [[ -r "$hid" ]]; then
    DOCKER_ARGS+=(--device "$hid:$hid")
  fi
done
for grp in video render input audio; do
  if gid="$(getent group "$grp" 2>/dev/null | cut -d: -f3)" && [[ -n "$gid" ]]; then
    DOCKER_ARGS+=(--group-add "$gid")
  fi
done

# GPU / Vulkan passthrough
USE_HW_GPU=0
if [[ "$FORCE_SW" -eq 0 ]]; then
  if docker info --format '{{json .Runtimes}}' 2>/dev/null | grep -q '"nvidia"'; then
    echo "[run-linux] Using NVIDIA Container Toolkit hardware Vulkan"
    DOCKER_ARGS+=(
      --gpus all
      -e "NVIDIA_DRIVER_CAPABILITIES=graphics,utility,display"
    )
    USE_HW_GPU=1
  elif [[ -d /dev/dri ]] && [[ ! -e /dev/nvidia0 ]]; then
    echo "[run-linux] Using host Mesa DRM hardware Vulkan"
    DOCKER_ARGS+=(--device /dev/dri:/dev/dri)
    USE_HW_GPU=1
  fi
fi

if [[ "$USE_HW_GPU" -eq 0 ]]; then
  if [[ "$FORCE_SW" -eq 0 ]] && [[ -e /dev/nvidia0 ]]; then
    echo "[run-linux] Using Mesa Lavapipe software Vulkan (install nvidia-container-toolkit for GPU Vulkan in Docker)"
  else
    echo "[run-linux] Using Mesa Lavapipe software Vulkan"
  fi
  DOCKER_ARGS+=(-e "VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json")
fi

[[ -n "$MANIFEST_PATH" ]] && DOCKER_ARGS+=(-e "SPEL2_D3D11_MANIFEST=$MANIFEST_PATH")
[[ -n "$MANIFEST_FRAME" ]] && DOCKER_ARGS+=(-e "SPEL2_D3D11_MANIFEST_FRAME=$MANIFEST_FRAME")
[[ -n "$DUMP_BMP" ]] && DOCKER_ARGS+=(-e "SPEL2_DUMP_FRAME_BMP=$DUMP_BMP")
[[ -n "$MAX_FRAMES" ]] && DOCKER_ARGS+=(-e "SPEL2_MAX_FRAMES=$MAX_FRAMES")
[[ "$SINGLE_PAD" -eq 1 ]] && DOCKER_ARGS+=(-e "SPEL2_SINGLE_PAD=1")
[[ "$FORCE_AUDIO" -eq 1 ]] && DOCKER_ARGS+=(-e "SPEL2_FORCE_AUDIO=1")
if [[ "$PROFILE" -eq 1 ]]; then
  DOCKER_ARGS+=(-e "SPEL2_PROFILE=1")
elif [[ -n "${SPEL2_PROFILE:-}" ]]; then
  DOCKER_ARGS+=(-e "SPEL2_PROFILE=$SPEL2_PROFILE")
fi
if [[ "$VERBOSE_SHADERS" -eq 1 ]] || [[ "${SPEL2_VERBOSE_SHADERS:-0}" != "0" ]]; then
  DOCKER_ARGS+=(-e "SPEL2_VERBOSE_SHADERS=1")
else
  DOCKER_ARGS+=(-e "VKD3D_SHADER_DEBUG=none")
fi
[[ -n "${DXVK_HUD:-}" ]] && DOCKER_ARGS+=(-e "DXVK_HUD=$DXVK_HUD")

exec docker "${DOCKER_ARGS[@]}" spel2-recomp-dev:local \
  ./build/dev/spel2_recomp --game-dir /input/spelunky2 "${EXTRA_ARGS[@]}"
