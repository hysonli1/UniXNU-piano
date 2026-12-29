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
# Stage 4 pre-builds the ASan/UBSan base archives (out/host-test-san) once, then runs the
# suites in parallel (up to -j jobs) and prints results in deterministic sorted order.
#
# Usage:
#   bash scripts/check-device.sh                     # full gate
#   bash scripts/check-device.sh --list              # list host test suites only
#   bash scripts/check-device.sh --only Touch        # matching Stage 4 suite(s); skips 1-3
#   bash scripts/check-device.sh --only Touch --full # matching suites + stages 1-3
#   bash scripts/check-device.sh -j 8                # cap parallel Stage 4 jobs (1..8, default ncpu)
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

usage() {
    sed -n '2,/^# Exit status/p' "$0" | sed 's/^# \{0,1\}//'
}

LIST_ONLY=0
FULL=0
JOBS=""
ONLY_FILTERS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --list) LIST_ONLY=1 ;;
        --only)
            if [ $# -lt 2 ]; then
                echo "check-device: --only requires a substring" >&2
                exit 2
            fi
            ONLY_FILTERS+=("$2")
            shift
            ;;
        --only=*) ONLY_FILTERS+=("${1#--only=}") ;;
        --full) FULL=1 ;;
        -j|--jobs)
            if [ $# -lt 2 ]; then
                echo "check-device: $1 requires a job count" >&2
                exit 2
            fi
            JOBS="$2"
            shift
            ;;
        -j*) JOBS="${1#-j}" ;;
        --jobs=*) JOBS="${1#--jobs=}" ;;
        -h|--help) usage; exit 0 ;;
        *)
            echo "check-device: unknown argument '$1' (try --help)" >&2
            exit 2
            ;;
    esac
    shift
done
if [ -n "$JOBS" ]; then
    case "$JOBS" in
        ''|*[!0-9]*) echo "check-device: invalid job count '$JOBS'" >&2; exit 2 ;;
    esac
fi
if [ -z "$JOBS" ]; then
    JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
    case "$JOBS" in ''|*[!0-9]*) JOBS=4 ;; esac
fi
[ "$JOBS" -ge 1 ] || JOBS=1
[ "$JOBS" -le 8 ] || JOBS=8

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

# Render the check count of one suite log (empty when the suite reports none):
#   1. TOTAL_CHECKS: <N>                       (shared host-test template, authoritative)
#   2. a line matching ^PASS: <N> checks       (suite-level summary)
#   3. sum of "<N> checks" on PASS lines       (legacy multi-binary suites)
#   4. the last "<N> checks" anywhere          (last resort)
check_count() {
    local log="$1"
    local n="" line="" nums="" total=0 seen=0
    [ -f "$log" ] || return 0
    n="$(grep -Eo 'TOTAL_CHECKS: [0-9]+' "$log" 2>/dev/null | tail -n 1 | grep -Eo '[0-9]+' 2>/dev/null || true)"
    if [ -n "$n" ]; then
        printf '%s checks' "$n"
        return 0
    fi
    n="$(grep -Eo '^PASS: [0-9]+ checks' "$log" 2>/dev/null | tail -n 1 | grep -Eo '[0-9]+' 2>/dev/null || true)"
    if [ -n "$n" ]; then
        printf '%s checks' "$n"
        return 0
    fi
    while IFS= read -r line; do
        case "$line" in
            *PASS*) ;;
            *) continue ;;
        esac
        nums="$(printf '%s\n' "$line" | grep -Eo '[0-9]+ checks?' 2>/dev/null | awk '{print $1}' || true)"
        for n in $nums; do
            total=$((total + n))
            seen=$((seen + 1))
        done
    done < "$log"
    if [ "$seen" -gt 0 ]; then
        printf '%s checks' "$total"
        return 0
    fi
    n="$(grep -Eo '[0-9]+ checks?' "$log" 2>/dev/null | tail -n 1 | grep -Eo '[0-9]+' 2>/dev/null || true)"
    if [ -n "$n" ]; then
        printf '%s checks' "$n"
    fi
    return 0
}

if [ "$LIST_ONLY" -eq 1 ]; then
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
SKIP_MAIN_STAGES=0
if [ "${#ONLY_FILTERS[@]}" -gt 0 ] && [ "$FULL" -eq 0 ]; then
    SKIP_MAIN_STAGES=1
fi

echo "check-device: repo $REPO"
echo "check-device: python $("$PYTHON" -c 'import sys; print(sys.version.split()[0])')"
echo "check-device: jobs $JOBS"
if [ "$SKIP_MAIN_STAGES" -eq 1 ]; then
    echo "check-device: --only given without --full; stages 1-3 skipped"
fi

if [ "$SKIP_MAIN_STAGES" -eq 0 ]; then
    # ---- stage 1: structural gate -----------------------------------------------------
    echo
    echo "== 1/4 check-modules"
    if "$PYTHON" "$SCRIPT_DIR/piano/check-modules.py" --device "$REPO" 2>&1 | tee "$LOGS/check-modules.log"; then
        echo "   PASS check-modules"
    else
        status=${PIPESTATUS[0]}
        echo "   FAIL check-modules (exit $status)"
        FAILURES=$((FAILURES + 1))
    fi

    # ---- stage 2: ../UniXNU working tree must be untouched ----------------------------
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

    # ---- stage 3: mainline kernel archive plan & builder unit tests -------------------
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
fi

# ---- stage 4: host test suites --------------------------------------------------------
echo
echo "== 4/4 host test suites (package/** + userland/** + scripts/**/tests/run-host-tests.sh)"

ONLY_DESC=""
for filter in ${ONLY_FILTERS[@]+"${ONLY_FILTERS[@]}"}; do
    ONLY_DESC="${ONLY_DESC:+$ONLY_DESC, }'$filter'"
done

SUITES=()
while IFS= read -r suite_script; do
    [ -n "$suite_script" ] || continue
    suite_rel="${suite_script#"$REPO"/}"
    if [ "${#ONLY_FILTERS[@]}" -gt 0 ]; then
        match=0
        for filter in "${ONLY_FILTERS[@]}"; do
            case "$suite_rel" in
                *"$filter"*) match=1; break ;;
            esac
        done
        [ "$match" -eq 1 ] || continue
    fi
    SUITES+=("$suite_script")
done < <(discover_suites)

SUITE_TOTAL="${#SUITES[@]}"
SUITE_FAILED=0
if [ "$SUITE_TOTAL" -eq 0 ]; then
    if [ "${#ONLY_FILTERS[@]}" -gt 0 ]; then
        echo "   FAIL no host test suites match --only ${ONLY_DESC}"
    else
        echo "   FAIL no package/** or userland/**/tests/run-host-tests.sh found"
    fi
    FAILURES=$((FAILURES + 1))
else
    # Pre-build the shared ASan/UBSan base archives once for all package/ suites.
    NEED_SAN=0
    for suite_script in "${SUITES[@]}"; do
        case "${suite_script#"$REPO"/}" in
            package/*) NEED_SAN=1 ;;
        esac
    done
    if [ "$NEED_SAN" -eq 1 ]; then
        echo
        echo "== pre-build ASan/UBSan base archives (out/host-test-san, -j$JOBS)"
        pre_start=$SECONDS
        # ALLOW_CTORS=1: ASan/UBSan instrumentation emits __mod_init_func registration
        # sections in instrumented C++ TUs, so archive-gate's zero-ctor check cannot apply
        # to these cached archives; the non-ASan module archive gate still enforces it.
        if make -C "$REPO" -f scripts/piano/piano.mk -j"$JOBS" \
                OUT_DIR="$REPO/out/host-test-san" OBJ_ROOT="$REPO/out/host-test-san/obj" \
                PIANO_CFLAGS="-O1 -g -fno-common -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
                ALLOW_CTORS=1 Common OsProfile Qcom Contracts Board >"$LOGS/host-test-san-build.log" 2>&1; then
            echo "   PASS base archives ($((SECONDS - pre_start))s)"
            export HOST_TEST_SAN_PREBUILT=1
            export HOST_TEST_JOBS="$JOBS"
        else
            status=$?
            echo "   FAIL base archive pre-build (exit $status)"
            sed 's/^/   | /' "$LOGS/host-test-san-build.log" | tail -n 30
            FAILURES=$((FAILURES + 1))
        fi
    fi

    SUITE_LOGS="$LOGS/suites"
    mkdir -p "$SUITE_LOGS"
    run_suite() {
        local idx="$1"
        local script="$2"
        local log="$SUITE_LOGS/$idx.log"
        local started=$SECONDS
        ( cd "$REPO" && bash "$script" ) >"$log" 2>&1
        local status=$?
        local elapsed=$((SECONDS - started))
        printf '%s\n' "$status" > "$SUITE_LOGS/$idx.status.tmp"
        printf '%s\n' "$elapsed" > "$SUITE_LOGS/$idx.time"
        mv "$SUITE_LOGS/$idx.status.tmp" "$SUITE_LOGS/$idx.status"
        return 0
    }

    # Run up to $JOBS suites at once.  bash 3.2 has no `wait -n`, so poll the per-suite
    # status files (written atomically) and reap finished PIDs with `wait <pid>`.
    ACTIVE_PIDS=()
    ACTIVE_IDX=()
    NEXT=0
    while [ "$NEXT" -lt "$SUITE_TOTAL" ] || [ "${#ACTIVE_PIDS[@]}" -gt 0 ]; do
        while [ "$NEXT" -lt "$SUITE_TOTAL" ] && [ "${#ACTIVE_PIDS[@]}" -lt "$JOBS" ]; do
            run_suite "$NEXT" "${SUITES[$NEXT]}" &
            ACTIVE_PIDS+=("$!")
            ACTIVE_IDX+=("$NEXT")
            NEXT=$((NEXT + 1))
        done
        STILL_PIDS=()
        STILL_IDX=()
        i=0
        while [ "$i" -lt "${#ACTIVE_PIDS[@]}" ]; do
            pid="${ACTIVE_PIDS[$i]}"
            idx="${ACTIVE_IDX[$i]}"
            if [ -f "$SUITE_LOGS/$idx.status" ]; then
                wait "$pid" 2>/dev/null || true
            else
                STILL_PIDS+=("$pid")
                STILL_IDX+=("$idx")
            fi
            i=$((i + 1))
        done
        ACTIVE_PIDS=(${STILL_PIDS[@]+"${STILL_PIDS[@]}"})
        ACTIVE_IDX=(${STILL_IDX[@]+"${STILL_IDX[@]}"})
        if [ "${#ACTIVE_PIDS[@]}" -gt 0 ]; then
            sleep 0.1
        fi
    done

    SUITE_PASSED=0
    i=0
    while [ "$i" -lt "$SUITE_TOTAL" ]; do
        suite_rel="${SUITES[$i]#"$REPO"/}"
        status="$(cat "$SUITE_LOGS/$i.status" 2>/dev/null || true)"
        elapsed="$(cat "$SUITE_LOGS/$i.time" 2>/dev/null || true)"
        [ -n "$status" ] || status=1
        [ -n "$elapsed" ] || elapsed=0
        log="$SUITE_LOGS/$i.log"
        if [ "$status" -eq 0 ]; then
            SUITE_PASSED=$((SUITE_PASSED + 1))
            count="$(check_count "$log")"
            printf '   PASS %-52s %3ss  %s\n' "$suite_rel" "$elapsed" "$count"
        else
            SUITE_FAILED=$((SUITE_FAILED + 1))
            printf '   FAIL %-52s %3ss  (exit %s)\n' "$suite_rel" "$elapsed" "$status"
            sed 's/^/   | /' "$log" | tail -n 30
        fi
        i=$((i + 1))
    done

    echo "   suites: $SUITE_PASSED PASS / $SUITE_FAILED FAIL / $SUITE_TOTAL TOTAL"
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
