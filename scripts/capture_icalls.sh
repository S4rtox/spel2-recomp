#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

FRIDA_DIR="$REPO_ROOT/build/icalls"
FRIDA_EXE="$FRIDA_DIR/frida-inject.exe"
JS_SCRIPT="$REPO_ROOT/scripts/frida/capture_icalls.js"
RAW_OUT="$FRIDA_DIR/raw_capture.txt"

usage() {
  cat <<'EOF'
Usage: ./scripts/capture_icalls.sh <command> [options]

Clean-room Frida indirect-call/jump RVA capture helper for Spel2.exe.
Uses official Windows frida-inject.exe under Wine/Proton (zero host Python/Frida installs,
zero modifications to /input/spelunky2).

Commands:
  --fetch-frida [version]   Download frida-inject-<ver>-windows-x86_64.exe into build/icalls/
                            (default version: 16.5.9). Runs inside ./scripts/dk dev.
  --run [--wine <cmd>] [--attach]
                            Launch (or attach to) Spel2.exe under Wine/Proton with
                            scripts/frida/capture_icalls.js, writing RVAs to
                            build/icalls/raw_capture.txt.
  --merge [raw_file...]     Merge raw capture file(s) into metadata/icall_targets.txt
                            and re-lift via ./scripts/dk dev ./scripts/lift.sh.
  --help                    Show this help and recommended capture route.

Recommended interactive capture route across Spel2.exe:
  1. Title screen / main menus
  2. Camp (select character, interact with NPCs/items)
  3. Dwelling (1-1..1-4)
  4. Jungle AND Volcana (liquids: water/lava!)
  5. Tide Pool AND Temple
  6. Ice Caves
  7. Neo Babylon
  8. Journal (all tabs) and Settings (audio/graphics/controls)

Exit Spel2.exe cleanly after covering these areas; raw_capture.txt flushes every 2s.
Then run:
  ./scripts/capture_icalls.sh --merge
EOF
}

read_spelunky2_dir() {
  if [[ -n "${SPELUNKY2_DIR:-}" ]]; then
    echo "$SPELUNKY2_DIR"
    return
  fi
  if [[ ! -f "$REPO_ROOT/.env" ]]; then
    echo "ERROR: .env not found and SPELUNKY2_DIR is unset" >&2
    exit 1
  fi
  python3 - "$REPO_ROOT/.env" <<'PY'
import pathlib, sys
for line in pathlib.Path(sys.argv[1]).read_text(encoding="utf-8").splitlines():
    s = line.strip()
    if s.startswith("SPELUNKY2_DIR="):
        val = s.split("=", 1)[1].strip()
        if (val.startswith('"') and val.endswith('"')) or (val.startswith("'") and val.endswith("'")):
            val = val[1:-1]
        print(val)
        break
PY
}

cmd_fetch_frida() {
  local ver="${1:-16.5.9}"
  local url="https://github.com/frida/frida/releases/download/${ver}/frida-inject-${ver}-windows-x86_64.exe.xz"
  mkdir -p "$FRIDA_DIR"
  echo "[capture_icalls] Fetching $url"
  "$REPO_ROOT/scripts/dk" dev bash -lc "
    set -euo pipefail
    mkdir -p /workspace/build/icalls
    curl -fsSL '$url' -o /workspace/build/icalls/frida-inject.exe.xz
    xz -df /workspace/build/icalls/frida-inject.exe.xz
    ls -lh /workspace/build/icalls/frida-inject.exe
  "
}

cmd_run() {
  local wine_cmd="wine"
  local attach=0
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --wine)
        wine_cmd="$2"
        shift 2
        ;;
      --attach)
        attach=1
        shift
        ;;
      *)
        echo "ERROR: unknown option $1" >&2
        usage
        exit 2
        ;;
    esac
  done

  if [[ ! -f "$FRIDA_EXE" ]]; then
    echo "ERROR: $FRIDA_EXE missing. Run: ./scripts/capture_icalls.sh --fetch-frida" >&2
    exit 1
  fi
  local game_dir
  game_dir="$(read_spelunky2_dir)"
  local exe_path="${game_dir%/}/Spel2.exe"
  if [[ ! -f "$exe_path" ]]; then
    echo "ERROR: Spel2.exe not found at $exe_path" >&2
    exit 1
  fi

  mkdir -p "$FRIDA_DIR"
  local win_js="Z:${JS_SCRIPT//\//\\}"
  local win_out="Z:${RAW_OUT//\//\\}"
  local win_exe="Z:${exe_path//\//\\}"

  echo "[capture_icalls] Output file: $RAW_OUT"
  echo "[capture_icalls] Wine command: $wine_cmd"
  if [[ "$attach" -eq 1 ]]; then
    echo "[capture_icalls] Attaching to running Spel2.exe..."
    SPEL2_ICALL_OUT="$win_out" "$wine_cmd" "$FRIDA_EXE" -n Spel2.exe -s "$win_js"
  else
    echo "[capture_icalls] Spawning $win_exe..."
    SPEL2_ICALL_OUT="$win_out" "$wine_cmd" "$FRIDA_EXE" -f "$win_exe" -s "$win_js"
  fi
}

cmd_merge() {
  local files=("$@")
  if [[ "${#files[@]}" -eq 0 ]]; then
    files=("$RAW_OUT")
  fi
  python3 "$REPO_ROOT/scripts/merge_icalls.py" "${files[@]}"
  "$REPO_ROOT/scripts/dk" dev ./scripts/lift.sh
}

if [[ $# -eq 0 ]]; then
  usage
  exit 0
fi

case "$1" in
  --fetch-frida)
    shift
    cmd_fetch_frida "$@"
    ;;
  --run)
    shift
    cmd_run "$@"
    ;;
  --merge)
    shift
    cmd_merge "$@"
    ;;
  --help|-h)
    usage
    ;;
  *)
    echo "ERROR: unknown command $1" >&2
    usage
    exit 2
    ;;
esac
