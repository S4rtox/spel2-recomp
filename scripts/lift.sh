#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

SPEL2_EXE="${SPEL2_EXE:-/input/spelunky2/Spel2.exe}"
RECOMP_LIFT="${RECOMP_LIFT:-build/dev/swarc/tools/lifter_x86/recomp_lift}"
OUT_DIR="${OUT_DIR:-build/generated}"
BASE_MANIFEST="metadata/lifter.manifest"
ICALLS_FILE="metadata/icall_targets.txt"
MERGED_MANIFEST="build/lifter.merged.manifest"
IMAGE_BASE=$((0x140000000))
MIN_CODE_VA=$((0x1627e7ee0))

if [[ ! -f "$SPEL2_EXE" ]]; then
  echo "ERROR: Spel2.exe not found at $SPEL2_EXE" >&2
  exit 1
fi
if [[ ! -x "$RECOMP_LIFT" ]]; then
  echo "ERROR: recomp_lift executable not found at $RECOMP_LIFT" >&2
  exit 1
fi

mkdir -p "$(dirname "$MERGED_MANIFEST")" "$OUT_DIR"

cp "$BASE_MANIFEST" "$MERGED_MANIFEST"
{
  echo ""
  echo "# Auto-appended from $ICALLS_FILE by scripts/lift.sh"
} >> "$MERGED_MANIFEST"

ADDED_ICALLS=0
if [[ -f "$ICALLS_FILE" ]]; then
  while IFS= read -r raw_line || [[ -n "$raw_line" ]]; do
    line="${raw_line%%#*}"
    line="$(echo "$line" | xargs || true)"
    [[ -z "$line" ]] && continue
    tok="${line%% *}"
    tok="${tok#0x}"
    tok="${tok#0X}"
    if [[ ! "$tok" =~ ^[0-9A-Fa-f]+$ ]]; then
      echo "ERROR: invalid hex RVA in $ICALLS_FILE: '$raw_line'" >&2
      exit 1
    fi
    val=$((16#$tok))
    if (( val >= IMAGE_BASE )); then
      va=$val
    else
      va=$((IMAGE_BASE + val))
    fi
    printf 'entry %X\n' "$va" >> "$MERGED_MANIFEST"
    ADDED_ICALLS=$((ADDED_ICALLS + 1))
  done < "$ICALLS_FILE"
fi

echo "[lift] Using $RECOMP_LIFT"
echo "[lift] Manifest entries appended from $ICALLS_FILE: $ADDED_ICALLS"
"$RECOMP_LIFT" \
  --exe "$SPEL2_EXE" \
  --symbols metadata/symbols \
  --manifest "$MERGED_MANIFEST" \
  --out "$OUT_DIR"

TABLE_CPP="$OUT_DIR/table.cpp"
if [[ ! -f "$TABLE_CPP" ]]; then
  echo "ERROR: $TABLE_CPP not generated" >&2
  exit 1
fi

BELOW_COUNT="$(python3 - "$TABLE_CPP" "$MIN_CODE_VA" <<'PY'
import pathlib, re, sys
table = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8", errors="replace")
min_va = int(sys.argv[2])
pat = re.compile(r"\{0x([0-9A-Fa-f]+)u,\s*&gen::f_")
below = [int(m.group(1), 16) for m in pat.finditer(table) if int(m.group(1), 16) < min_va]
if below:
    for va in below[:10]:
        print(f"0x{va:X}", file=sys.stderr)
print(len(below))
PY
)"
if [[ "$BELOW_COUNT" != "0" ]]; then
  echo "ERROR: $BELOW_COUNT lifted function(s) found below 0x1627E7EE0 in $TABLE_CPP" >&2
  exit 1
fi

echo "[lift] Verified 0 entries below 0x1627E7EE0 in $TABLE_CPP"
if [[ -f "$OUT_DIR/lift_report.txt" ]]; then
  echo "[lift] Summary ($OUT_DIR/lift_report.txt):"
  head -n 25 "$OUT_DIR/lift_report.txt"
fi
