#!/usr/bin/env bash
# run-host-tests.sh — host tests for L5 userland/piano-top (no repo writes).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
TOP_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$TOP_DIR/../.." && pwd -P)"
COMMON="$REPO/package/core/Common"
CONTRACTS="$REPO/package/core/Contracts"
PYTHON="${PYTHON:-python3}"
CC="${CC:-clang}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-top-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror "${SAN_ARRAY[@]}" \
    -I "$COMMON" -I "$CONTRACTS" \
    "$TOP_DIR/piano-top.c" -o "$WORK/piano-top"

CHECKS=0

echo "== piano-top --self-test"
"$WORK/piano-top" --self-test
CHECKS=$((CHECKS + 1))

# Fixture 1: unknown snapshot
FIX1="board=piano
soc=SM8750
"
printf '%s' "$FIX1" | "$WORK/piano-top" --stdin > "$WORK/f1.txt"
printf '%s' "$FIX1" | "$WORK/piano-top" --stdin --json > "$WORK/f1.json"

# Fixture 2: online contract-only (no measured IBUS)
FIX2="board=piano
soc=SM8750
batt.source_known=1
batt.online=1
batt.pack0_mv=4000
batt.pack0_ma=-1000
batt.pack1_mv=4000
batt.pack1_ma=-500
power.contract_mv=9000
power.contract_ma=3000
"
printf '%s' "$FIX2" | "$WORK/piano-top" --stdin > "$WORK/f2.txt"
printf '%s' "$FIX2" | "$WORK/piano-top" --stdin --json > "$WORK/f2.json"

# Fixture 3: online measured IBUS with dual packs + thermals/GPU
FIX3="board=piano
soc=SM8750
temp.eacc_mc=41000
temp.gpu_mc=39500
freq.gpu_khz=600000
dark_idle.mask=0x3
batt.source_known=1
batt.online=1
batt.pack0_mv=4000
batt.pack0_ma=1000
batt.pack1_mv=4000
batt.pack1_ma=1000
power.input_measured=1
power.input_mv=9000
power.input_ma=2000
"
printf '%s' "$FIX3" | "$WORK/piano-top" --stdin > "$WORK/f3.txt"
printf '%s' "$FIX3" | "$WORK/piano-top" --stdin --json > "$WORK/f3.json"

"$PYTHON" - "$WORK" <<'PY'
import json
import pathlib
import sys

work = pathlib.Path(sys.argv[1])
checks = 0

def expect(cond, msg):
    global checks
    checks += 1
    if not cond:
        raise AssertionError(msg)

j1 = json.loads((work / "f1.json").read_text(encoding="utf-8"))
expect(j1["board"] == "piano" and j1["soc"] == "SM8750", "f1 identity")
expect(j1["primary_source"] == "unknown" and j1["primary_mw"] is None, "f1 unknown primary")
expect(j1["battery_known"] is False and j1["battery_power_mw"] is None, "f1 unknown battery")
expect(j1["show_system_load"] is False and j1["system_load_mw"] is None, "f1 hides load")
expect("primary=unknown" in (work / "f1.txt").read_text(encoding="utf-8"), "f1 text")

j2 = json.loads((work / "f2.json").read_text(encoding="utf-8"))
expect(j2["primary_source"] == "net" and j2["primary_mw"] == -6000, "f2 net primary")
expect(j2["battery_power_mw"] == -6000, "f2 batt power")
expect(j2["show_system_load"] is False and j2["system_load_mw"] is None, "f2 hides load")
expect(j2["show_contract"] is True and j2["contract_mw"] == 27000, "f2 contract separate")
expect(j2["system_power_in_mw"] is None, "f2 does not fake measured input")
expect("contract=27000mW(unmeasured-ibus)" in (work / "f2.txt").read_text(encoding="utf-8"), "f2 text")

j3 = json.loads((work / "f3.json").read_text(encoding="utf-8"))
expect(j3["primary_source"] == "input" and j3["primary_mw"] == 18000, "f3 input primary")
expect(j3["battery_power_mw"] == 8000, "f3 batt power")
expect(j3["system_power_in_mw"] == 18000, "f3 input power")
expect(j3["show_system_load"] is True and j3["system_load_mw"] == 10000, "f3 load")
expect(j3["show_contract"] is False and j3["contract_mw"] is None, "f3 no contract")
expect(j3["temp_eacc_mc"] == 41000 and j3["freq_gpu_khz"] == 600000, "f3 therm/freq")
expect(j3["dark_idle_mask"] == 3, "f3 dark_idle")
expect("load=10000mW" in (work / "f3.txt").read_text(encoding="utf-8"), "f3 text")

print(f"piano-top: PASS: {checks + 1} checks")
PY
