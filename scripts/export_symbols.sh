#!/usr/bin/env bash
set -euo pipefail

# Export functions and jump tables from Spel2.exe using headless Ghidra.
# Runs inside the `ghidra` Docker container:
#   ./scripts/dk ghidra ./scripts/export_symbols.sh [code_start_va_hex]
#
# Defaults to 0x1627e7ee0 (image_base 0x140000000 + min .pdata begin RVA 0x227e7ee0).
# Pass an explicit VA if scripts/audit_assets.py confirms an earlier code start.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

CODE_START_VA="${1:-0x1627e7ee0}"
EXE_PATH="/input/spelunky2/Spel2.exe"
PROJ_DIR="$REPO_ROOT/build/ghidra_proj"
OUT_DIR="$REPO_ROOT/metadata/symbols"

if [[ ! -f "$EXE_PATH" ]]; then
  echo "ERROR: $EXE_PATH not found (is SPELUNKY2_DIR set in .env?)" >&2
  exit 1
fi

mkdir -p "$PROJ_DIR" "$OUT_DIR"

echo "=== [ghidra] Analyzing $EXE_PATH (code start VA: $CODE_START_VA) ==="
env MAXMEM=6G analyzeHeadless \
  "$PROJ_DIR" spel2_audit \
  -import "$EXE_PATH" \
  -overwrite \
  -scriptPath "$REPO_ROOT/scripts/ghidra;$REPO_ROOT/third_party/SwARc/tools/ghidra" \
  -preScript PrepareSpel2Code.java "$CODE_START_VA" \
  -postScript ExportFunctions.java "$OUT_DIR/functions.tsv" \
  -postScript ExportJumpTables.java "$OUT_DIR/jumptables.tsv"

echo "=== [ghidra] Verifying exported TSVs ==="
python3 - "$CODE_START_VA" "$OUT_DIR/functions.tsv" "$OUT_DIR/jumptables.tsv" <<'PY'
import sys

code_start = int(sys.argv[1], 16)
for path in sys.argv[2:]:
    with open(path, "r", encoding="utf-8") as fh:
        lines = [ln.rstrip("\r\n") for ln in fh if ln.strip()]
    if len(lines) < 2:
        print(f"ERROR: {path} has only {len(lines)} line(s)", file=sys.stderr)
        sys.exit(1)
    below = 0
    for ln in lines[1:]:
        addr = int(ln.split("\t", 1)[0], 16)
        if addr < code_start:
            below += 1
    print(f"  {path}: {len(lines) - 1} rows (below {code_start:#x}: {below})")
    if below:
        print(f"WARNING: {path} contains {below} rows below code_start_va {code_start:#x}", file=sys.stderr)
PY
echo "=== [ghidra] Export complete ==="
