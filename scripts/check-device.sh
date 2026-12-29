#!/usr/bin/env bash
# check-device.sh — UniXNU-piano offline pre-commit gate.
#
# Runs four stages from any working directory (double-quoted throughout for path safety):
#   1. python3 scripts/piano/check-modules.py --device <repo>
#      module layout, layer DAG, types.h discipline, retired-marker scan, TOML syntax,
#      piano.mk registration;
#   2. ../UniXNU tracked/untracked working-tree check (skipped when ../UniXNU is absent);
#   3. build-piano-core.py --check-plan, test-build-piano-core.py, and test-check-modules.py;
#   4. every package/**/tests/run-host-tests.sh and userland/**/tests/run-host-tests.sh suite.
#
# Usage:
#   bash scripts/check-device.sh            # full gate
#   bash scripts/check-device.sh --list     # list host test suites only
#   PYTHON=python3.12 bash scripts/check-device.sh
#
# Exit status: 0 = all stages and suites passed, 1 = at least one failure, 2 = environment/repo.
if [ -z "${BASH_VERSION:-}" ] || shopt -qo posix 2>/dev/null; then
    exec bash "$0" "$@"
fi
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd -P)"
PYTHON="${PYTHON:-python3}"

if [ ! -f "$REPO/board.toml" ]; then
    echo "check-device: $REPO does not look like the UniXNU-piano repo" >&2
    exit 2
fi
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "check-device: $PYTHON not found" >&2
    exit 2
fi

discover_suites() {
    for root in "$REPO/package" "$REPO/userland" "$REPO/scripts"; do
        if [ -d "$root" ]; then
            find "$root" -type f -name run-host-tests.sh 2>/dev/null
        fi
    done | LC_ALL=C sort
}

if [ "${1:-}" = "--list" ]; then
    discover_suites
    exit 0
fi

cd "$REPO" || exit 2

LOGS="$(mktemp -d "${TMPDIR:-/tmp}/piano-check-device.XXXXXX")" || exit 2
KEEP_LOGS=0
cleanup() {
    if [ "$KEEP_LOGS" -eq 0 ]; then
        rm -rf "$LOGS"
    else
        echo "logs kept: $LOGS"
    fi
}
trap cleanup EXIT INT TERM

FAILURES=0

echo "check-device: repo $REPO"
echo "check-device: python $("$PYTHON" -c 'import sys; print(sys.version.split()[0])')"

# ---- stage 1: structural gate ---------------------------------------------------------
echo
echo "== 1/4 check-modules"
if "$PYTHON" "$SCRIPT_DIR/piano/check-modules.py" --device "$REPO" 2>&1 | tee "$LOGS/check-modules.log"; then
    echo "   PASS check-modules"
else
    status=${PIPESTATUS[0]}
    echo "   FAIL check-modules (exit $status)"
    FAILURES=$((FAILURES + 1))
fi

# ---- stage 2: ../UniXNU working tree must be untouched --------------------------------
echo
echo "== 2/4 ../UniXNU working tree"
UPSTREAM="$(cd "$REPO/.." && pwd -P)/UniXNU"
if [ ! -d "$UPSTREAM/.git" ]; then
    echo "   -- ../UniXNU is not a git checkout; skipped"
else
    if ! git -C "$UPSTREAM" status --porcelain >"$LOGS/unixnu-status.log" 2>&1; then
        echo "   FAIL git status failed in $UPSTREAM"
        sed 's/^/   | /' "$LOGS/unixnu-status.log" | tail -n 20
        FAILURES=$((FAILURES + 1))
    elif [ -s "$LOGS/unixnu-status.log" ]; then
        echo "   FAIL ../UniXNU has modified/untracked files (must stay zero-modification):"
        sed 's/^/   | /' "$LOGS/unixnu-status.log" | head -n 40
        FAILURES=$((FAILURES + 1))
    else
        echo "   PASS ../UniXNU working tree is clean"
    fi
fi

# ---- stage 3: mainline kernel archive plan & builder unit tests -----------------------
echo
echo "== 3/4 build-piano-core plan & unit tests"
if "$PYTHON" "$SCRIPT_DIR/build-piano-core.py" --device "$REPO" --check-plan >"$LOGS/build-piano-core-plan.log" 2>&1; then
    echo "   PASS build-piano-core --check-plan"
else
    status=$?
    echo "   FAIL build-piano-core --check-plan (exit $status)"
    sed 's/^/   | /' "$LOGS/build-piano-core-plan.log" | tail -n 30
    FAILURES=$((FAILURES + 1))
fi
if "$PYTHON" "$SCRIPT_DIR/piano/test-build-piano-core.py" >"$LOGS/test-build-piano-core.log" 2>&1; then
    echo "   PASS test-build-piano-core.py"
else
    status=$?
    echo "   FAIL test-build-piano-core.py (exit $status)"
    sed 's/^/   | /' "$LOGS/test-build-piano-core.log" | tail -n 30
    FAILURES=$((FAILURES + 1))
fi
if "$PYTHON" "$SCRIPT_DIR/piano/test-check-modules.py" >"$LOGS/test-check-modules.log" 2>&1; then
    echo "   PASS test-check-modules.py"
else
    status=$?
    echo "   FAIL test-check-modules.py (exit $status)"
    sed 's/^/   | /' "$LOGS/test-check-modules.log" | tail -n 30
    FAILURES=$((FAILURES + 1))
fi

# ---- stage 4: host test suites --------------------------------------------------------
echo
echo "== 4/4 host test suites (package/** + userland/** + scripts/**/tests/run-host-tests.sh)"
SUITE_TOTAL=0
SUITE_FAILED=0
while IFS= read -r suite_script; do
    [ -n "$suite_script" ] || continue
    SUITE_TOTAL=$((SUITE_TOTAL + 1))
    suite_rel="${suite_script#"$REPO"/}"
    log_name="$(printf '%s' "$suite_rel" | tr '/ ' '__')"
    suite_log="$LOGS/$log_name.log"
    start=$SECONDS
    if ( cd "$REPO" && bash "$suite_script" ) >"$suite_log" 2>&1; then
        elapsed=$((SECONDS - start))
        count="$(grep -Eo '[0-9]+ checks?' "$suite_log" 2>/dev/null | tail -n 1)"
        printf '   PASS %-52s %3ss  %s\n' "$suite_rel" "$elapsed" "${count:-}"
    else
        status=$?
        elapsed=$((SECONDS - start))
        SUITE_FAILED=$((SUITE_FAILED + 1))
        printf '   FAIL %-52s %3ss  (exit %s)\n' "$suite_rel" "$elapsed" "$status"
        sed 's/^/   | /' "$suite_log" | tail -n 30
    fi
done < <(discover_suites)

if [ "$SUITE_TOTAL" -eq 0 ]; then
    echo "   FAIL no package/** or userland/**/tests/run-host-tests.sh found"
    FAILURES=$((FAILURES + 1))
else
    echo "   suites: $((SUITE_TOTAL - SUITE_FAILED)) PASS / $SUITE_FAILED FAIL / $SUITE_TOTAL TOTAL"
    if [ "$SUITE_FAILED" -ne 0 ]; then
        FAILURES=$((FAILURES + 1))
    fi
fi

echo
if [ "$FAILURES" -ne 0 ]; then
    echo "check-device: FAIL ($FAILURES failing stage(s))"
    KEEP_LOGS=1
    exit 1
fi
echo "check-device: PASS"
exit 0
