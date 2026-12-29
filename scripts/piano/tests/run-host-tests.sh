#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — offline host checks for scripts/extract-kc-abi.py,
# scripts/build-gop-framebuffer.py, and scripts/piano/tests/test_kc_abi_gop.py.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO="$(cd "$HERE/../../.." && pwd -P)"
UNIXNU_TREE="${UNIXNU_TREE:-$(cd "$REPO/.." && pwd -P)/UniXNU}"
PYTHON="${PYTHON:-python3}"

TOTAL=0

echo "== extract-kc-abi.py --verify-fixtures"
verify_out="$("$PYTHON" "$REPO/scripts/extract-kc-abi.py" --verify-fixtures --device "$REPO" --tree "$UNIXNU_TREE" --json)"
echo "$verify_out"
verify_checks="$("$PYTHON" -c 'import json, sys; d = json.loads(sys.stdin.read()); print(int(d.get("checks", 0)))' <<< "$verify_out")"
if [ "$verify_checks" -le 0 ]; then
    echo "FAIL: extract-kc-abi.py --verify-fixtures reported 0 checks" >&2
    exit 1
fi
TOTAL=$((TOTAL + verify_checks))

echo "== build-gop-framebuffer.py --check-plan"
plan_out="$("$PYTHON" "$REPO/scripts/build-gop-framebuffer.py" --check-plan --device "$REPO" --tree "$UNIXNU_TREE")"
echo "$plan_out"
plan_checks="$("$PYTHON" -c 'import json, sys; d = json.loads(sys.stdin.read()); assert d["status"] == "ok"; print(int(d["verified_discriminators"]) + len(d["required_sources"]) + 5)' <<< "$plan_out")"
TOTAL=$((TOTAL + plan_checks))

echo "== test_kc_abi_gop.py"
unit_out="$("$PYTHON" "$HERE/test_kc_abi_gop.py")"
echo "$unit_out"
unit_checks="$(printf '%s\n' "$unit_out" | grep -Eo 'PASS: [0-9]+ checks' | tail -n 1 | grep -Eo '[0-9]+' || true)"
if [ -z "$unit_checks" ] || [ "$unit_checks" -le 0 ]; then
    echo "FAIL: test_kc_abi_gop.py did not report PASS check count" >&2
    exit 1
fi
TOTAL=$((TOTAL + unit_checks))

echo "TOTAL_CHECKS: $TOTAL"
echo "PASS: $TOTAL checks"
