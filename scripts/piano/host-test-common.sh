#!/usr/bin/env bash
# host-test-common.sh — shared host-test driver for UniXNU-piano kernel modules.
#
# A module's tests/run-host-tests.sh sources this file and calls piano_run_host_tests
# after setting:
#
#   MOD_DIR                 absolute path of the module directory (containing build.mk)
#   HOST_TEST_C11_PROBE     optional C11 header probe snippet (stdin to clang -x c)
#   HOST_TEST_CXX_PROBE     optional C++20 header probe snippet (stdin to clang++ -x c++)
#   HOST_TEST_EXTRA_INCS    optional array of extra -I directories
#   HOST_TEST_BINS          array of "bin_name:src1.cpp[,src2.cpp][:kernel]" specs.
#                           Sources without '/' resolve under $MOD_DIR/tests/; ':kernel'
#                           compiles the test with -DPIANO_KERNEL_BUILD=1 and -I$MOCK_XNU
#                           and links the module's KERNEL_SRCS (ASan/UBSan objects).
#
# Optional environment knobs:
#   HOST_TEST_SAN_PREBUILT  =1 skips the make+lock build of out/host-test-san (the caller,
#                           e.g. scripts/check-device.sh, already built the 5 base archives)
#   HOST_TEST_JOBS          parallel make jobs for the base archives (default 4)
#   HOST_TEST_ALLOW_WEAK_IMPORT =1 skips the production-source weak_import scan
#   CC / CXX / AR / NM / OTOOL / PYTHON  tool overrides (clang defaults)
#
# What piano_run_host_tests does (call under `set -euo pipefail`):
#   1. parses SRCS / KERNEL_SRCS / EXPORTS from $MOD_DIR/build.mk (Python 3, make syntax);
#   2. C11 and C++20 header probes (-Wall -Wextra -Werror);
#   3. freestanding -O2 production compile of SRCS (-Wframe-larger-than=2048,
#      -mgeneral-regs-only when accepted, -DDEBUGUTIL_HOSTED, zero static ctors) -> archive
#      -> archive-gate.sh EXPORTS; plus the same non-ASan compile/ctor check for KERNEL_SRCS
#      against scripts/piano/mock_xnu (-DPIANO_KERNEL_BUILD=1);
#   4. builds out/host-test-san/lib{Common,OsProfile,Qcom,Contracts,Board}.a with ASan/UBSan
#      via scripts/piano/piano.mk under a mkdir lock (unless HOST_TEST_SAN_PREBUILT=1).
#      ALLOW_CTORS=1 is required for these archives: sanitizer instrumentation emits
#      __mod_init_func registration sections in instrumented C++ TUs.  The non-ASan
#      production archive gate above still enforces zero static constructors for the
#      module itself;
#   5. compiles the module SRCS + KERNEL_SRCS and each HOST_TEST_BINS test with ASan/UBSan,
#      links against the base archives in Board -> Contracts -> Qcom -> OsProfile -> Common
#      order, runs every binary, prints its output, sums "PASS: <N> checks", and finally
#      prints "TOTAL_CHECKS: <N>" and "PASS: <N> checks".
#
# macOS bash 3.2 compatible (no wait -n / associative arrays; empty arrays expanded as
# ${arr[@]+"${arr[@]}"}).

_PIANO_HT_WORK=""
_PIANO_HT_SAN_LOCK=""

_piano_ht_cleanup() {
    if [ -n "${_PIANO_HT_SAN_LOCK:-}" ]; then
        rm -rf "$_PIANO_HT_SAN_LOCK" 2>/dev/null || true
        _PIANO_HT_SAN_LOCK=""
    fi
    if [ -n "${_PIANO_HT_WORK:-}" ]; then
        rm -rf "$_PIANO_HT_WORK" 2>/dev/null || true
        _PIANO_HT_WORK=""
    fi
}

# Acquire a mkdir lock, breaking it when the recorded owner PID is dead.
_piano_ht_acquire_lock() {
    local lock="$1"
    local waited=0
    local owner=""
    mkdir -p "${lock%/*}" || return 1
    while ! mkdir "$lock" 2>/dev/null; do
        owner=""
        if [ -f "$lock/pid" ]; then
            owner="$(cat "$lock/pid" 2>/dev/null || true)"
        fi
        if [ -n "$owner" ] && kill -0 "$owner" 2>/dev/null; then
            if [ "$waited" -ge 600 ]; then
                echo "host-test-common: timed out waiting for $lock (held by pid $owner)" >&2
                return 1
            fi
            sleep 1
            waited=$((waited + 1))
            continue
        fi
        if [ -z "$owner" ]; then
            # A concurrent builder may have created the lock but not yet written its PID.
            sleep 1
            if [ -f "$lock/pid" ]; then
                owner="$(cat "$lock/pid" 2>/dev/null || true)"
            fi
            if [ -n "$owner" ] && kill -0 "$owner" 2>/dev/null; then
                continue
            fi
        fi
        # Stale lock (owner PID is dead or never recorded): break it and retry.
        rm -rf "$lock" 2>/dev/null || true
    done
    printf '%s\n' "$$" > "$lock/pid"
    return 0
}

# Resolve a module source path (relative to $MOD_DIR unless absolute).
_piano_ht_mod_src() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        *)  printf '%s\n' "$MOD_DIR/$1" ;;
    esac
}

# Resolve a test source: bare names live under $MOD_DIR/tests/.
_piano_ht_test_src() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        */*)
            if [ -f "$MOD_DIR/tests/$1" ]; then
                printf '%s\n' "$MOD_DIR/tests/$1"
            elif [ -f "$MOD_DIR/$1" ]; then
                printf '%s\n' "$MOD_DIR/$1"
            else
                printf '%s\n' "$MOD_DIR/tests/$1"
            fi
            ;;
        *) printf '%s\n' "$MOD_DIR/tests/$1" ;;
    esac
}

# Stable, collision-free object stem for a source path.
_piano_ht_obj_base() {
    local src="$1" rel="$1"
    case "$src" in
        "$MOD_DIR"/*) rel="${src#"$MOD_DIR"/}" ;;
        *) rel="${src##*/}" ;;
    esac
    printf '%s' "$rel" | sed 's/[^A-Za-z0-9_.-]/_/g'
}

piano_run_host_tests() {
    if [ -z "${MOD_DIR:-}" ] || [ ! -d "$MOD_DIR" ]; then
        echo "host-test-common: MOD_DIR must be an absolute module directory (got '${MOD_DIR:-}')" >&2
        return 2
    fi
    if [ ! -f "$MOD_DIR/build.mk" ]; then
        echo "host-test-common: missing $MOD_DIR/build.mk" >&2
        return 2
    fi

    local MOD_NAME
    MOD_NAME="$(basename "$MOD_DIR")"

    # Locate the device repository root (the directory holding board.toml).
    local DEVICE="" d="$MOD_DIR"
    while [ -n "$d" ] && [ "$d" != "/" ]; do
        if [ -f "$d/board.toml" ]; then
            DEVICE="$d"
            break
        fi
        d="$(dirname "$d")"
    done
    if [ -z "$DEVICE" ]; then
        echo "host-test-common: cannot find board.toml above $MOD_DIR" >&2
        return 2
    fi

    local PKG="$DEVICE/package"
    local COMMON="$PKG/core/Common"
    local CONTRACTS="$PKG/core/Contracts"
    local BOARD="$PKG/core/Board"
    local QCOM="$PKG/soc/Qcom"
    local MOCK_XNU="$DEVICE/scripts/piano/mock_xnu"
    local SAN_DIR="$DEVICE/out/host-test-san"
    local ARCHIVE_GATE="$DEVICE/scripts/piano/archive-gate.sh"
    local PIANO_MK="scripts/piano/piano.mk"
    local PY="${PYTHON:-python3}"
    local CC="${CC:-clang}"
    local CXX="${CXX:-clang++}"
    local AR="${AR:-ar}"
    local NM="${NM:-nm}"
    local OTOOL="${OTOOL:-otool}"
    local SAN_PREBUILT="${HOST_TEST_SAN_PREBUILT:-0}"
    local JOBS="${HOST_TEST_JOBS:-4}"

    # ---- parse build.mk: SRCS / KERNEL_SRCS / EXPORTS ---------------------------------
    local parsed=""
    parsed="$("$PY" - "$MOD_DIR/build.mk" <<'PYEOF'
import re
import sys

with open(sys.argv[1], encoding="utf-8") as fh:
    text = fh.read()

# GNU make line continuations join the physical lines before parsing.
text = re.sub(r"\\\r?\n", " ", text)

values = {}

def expand(value, depth=0):
    if depth > 16:
        return value

    def repl(match):
        name = match.group(1) or match.group(2)
        return expand(values.get(name, ""), depth + 1)

    return re.sub(r"\$\(([A-Za-z_][A-Za-z0-9_]*)\)|\$\{([A-Za-z_][A-Za-z0-9_]*)\}", repl, value)

for raw in text.splitlines():
    line = raw.split("#", 1)[0].strip()
    if not line:
        continue
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*(:=|\+=|\?=|=)\s*(.*)$", line)
    if not m:
        continue
    name, op, val = m.group(1), m.group(2), m.group(3).strip()
    if op in (":=", "="):
        values[name] = val
    elif op == "?=":
        if name not in values:
            values[name] = val
    elif op == "+=":
        values[name] = (values.get(name, "") + " " + val).strip()

def emit(name):
    words = expand(values.get(name, "")).split()
    quoted = ["'" + w.replace("'", "'\\''") + "'" for w in words]
    sys.stdout.write(name + "=(" + " ".join(quoted) + ")\n")

emit("SRCS")
emit("KERNEL_SRCS")
emit("EXPORTS")
PYEOF
)" || {
        echo "host-test-common: failed to parse $MOD_DIR/build.mk with $PY" >&2
        return 2
    }

    local -a SRCS=()
    local -a KERNEL_SRCS=()
    local -a EXPORTS=()
    if ! eval "$parsed"; then
        echo "host-test-common: failed to evaluate parsed build.mk variables" >&2
        return 2
    fi
    if [ "${#SRCS[@]}" -eq 0 ]; then
        echo "host-test-common: $MOD_DIR/build.mk defines no SRCS" >&2
        return 2
    fi

    # ---- include paths -----------------------------------------------------------------
    local -a INCS=(
        -I "$PKG" -I "$PKG/core" -I "$PKG/soc"
        -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM"
        -I "$MOD_DIR"
    )
    local extra_inc=""
    for extra_inc in ${HOST_TEST_EXTRA_INCS[@]+"${HOST_TEST_EXTRA_INCS[@]}"}; do
        INCS+=(-I "$extra_inc")
    done

    # ---- scratch workspace -------------------------------------------------------------
    local WORK=""
    WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-${MOD_NAME}-host-tests.XXXXXX")" || {
        echo "host-test-common: mktemp failed" >&2
        return 2
    }
    _PIANO_HT_WORK="$WORK"
    _PIANO_HT_SAN_LOCK=""
    trap '_piano_ht_cleanup' EXIT
    trap '_piano_ht_cleanup; exit 130' INT TERM

    # ---- (a) header probes -------------------------------------------------------------
    if [ -n "${HOST_TEST_C11_PROBE:-}" ]; then
        echo "== $MOD_NAME C11 header probe"
        printf '%s\n' "$HOST_TEST_C11_PROBE" | "$CC" -std=c11 -Wall -Wextra -Werror \
            "${INCS[@]}" -x c -fsyntax-only - || {
            echo "host-test-common: C11 header probe failed for $MOD_NAME" >&2
            return 1
        }
    fi
    if [ -n "${HOST_TEST_CXX_PROBE:-}" ]; then
        echo "== $MOD_NAME C++20 header probe"
        printf '%s\n' "$HOST_TEST_CXX_PROBE" | "$CXX" -std=c++20 -Wall -Wextra -Werror \
            "${INCS[@]}" -x c++ -fsyntax-only - || {
            echo "host-test-common: C++20 header probe failed for $MOD_NAME" >&2
            return 1
        }
    fi

    # ---- (b) freestanding production compile + archive gate ----------------------------
    echo "== $MOD_NAME production compile (-Wframe-larger-than=2048, freestanding C++20)"
    local -a GEN_FLAGS=()
    if printf 'int piano_genregs_probe;\n' | "$CXX" -std=c++20 -mgeneral-regs-only \
            -x c++ -fsyntax-only - >/dev/null 2>&1; then
        GEN_FLAGS=(-mgeneral-regs-only)
        echo "   ok -mgeneral-regs-only supported by host clang"
    else
        echo "   note -mgeneral-regs-only not supported by host clang; skipped"
    fi

    local -a PROD_CXX=(
        -std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror
        -Wframe-larger-than=2048 -DDEBUGUTIL_HOSTED "${GEN_FLAGS[@]}" "${INCS[@]}"
    )
    local -a PROD_C=(
        -std=c11 -O2 -fno-common -Wall -Wextra -Werror
        -Wframe-larger-than=2048 -DDEBUGUTIL_HOSTED "${GEN_FLAGS[@]}" "${INCS[@]}"
    )

    local -a PROD_OBJS=()
    local src="" base="" obj=""
    for src in "${SRCS[@]}"; do
        src="$(_piano_ht_mod_src "$src")"
        if [ ! -f "$src" ]; then
            echo "host-test-common: missing module source '$src'" >&2
            return 2
        fi
        base="$(_piano_ht_obj_base "$src")"
        obj="$WORK/prod_${base%.*}.o"
        case "$src" in
            *.c) "$CC" "${PROD_C[@]}" -c "$src" -o "$obj" ;;
            *)   "$CXX" "${PROD_CXX[@]}" -c "$src" -o "$obj" ;;
        esac
        if "$NM" -a "$obj" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
            echo "FAIL: ${base} has a static constructor (__GLOBAL__sub_I_)" >&2
            return 1
        fi
        if "$OTOOL" -l "$obj" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
            echo "FAIL: ${base} has a static initializer section" >&2
            return 1
        fi
        PROD_OBJS+=("$obj")
    done

    # Production sources/headers must not declare weak_import (Backlight's documented gate).
    if [ "${HOST_TEST_ALLOW_WEAK_IMPORT:-0}" != "1" ]; then
        local -a WEAK_FILES=()
        local wf=""
        for wf in "$MOD_DIR"/*.c "$MOD_DIR"/*.cpp "$MOD_DIR"/*.h "$MOD_DIR"/*.hpp; do
            [ -f "$wf" ] || continue
            WEAK_FILES+=("$wf")
        done
        if [ "${#WEAK_FILES[@]}" -gt 0 ] && \
                grep -nE '__attribute__[[:space:]]*\(\([^)]*weak_import' \
                    ${WEAK_FILES[@]+"${WEAK_FILES[@]}"} >/dev/null 2>&1; then
            echo "FAIL: weak_import found in $MOD_NAME production sources" >&2
            grep -nE '__attribute__[[:space:]]*\(\([^)]*weak_import' \
                ${WEAK_FILES[@]+"${WEAK_FILES[@]}"} >&2 || true
            return 1
        fi
    fi

    local archive="$WORK/lib${MOD_NAME}.a"
    rm -f "$archive"
    "$AR" rcs "$archive" "${PROD_OBJS[@]}"
    if [ -x "$ARCHIVE_GATE" ]; then
        "$ARCHIVE_GATE" "$archive" "$NM" "$OTOOL" ${EXPORTS[@]+"${EXPORTS[@]}"}
        echo "   ok lib${MOD_NAME}.a: zero static constructors, ${#EXPORTS[@]} exported C symbols (archive-gate.sh)"
    else
        local sym="" missing=0
        for sym in ${EXPORTS[@]+"${EXPORTS[@]}"}; do
            if ! "$NM" -g "$archive" 2>/dev/null | grep -v ' U ' \
                    | grep -Eq "(^|[[:space:]])_?${sym}\$"; then
                echo "FAIL: lib${MOD_NAME}.a missing exported C symbol ${sym}" >&2
                missing=1
            fi
        done
        [ "$missing" -eq 0 ] || return 1
        echo "   ok lib${MOD_NAME}.a: zero static constructors, ${#EXPORTS[@]} exported C symbols (fallback check)"
    fi

    if [ "${#KERNEL_SRCS[@]}" -gt 0 ]; then
        echo "== $MOD_NAME kernel wrapper production compile (-Wframe-larger-than=2048, -DPIANO_KERNEL_BUILD=1)"
        local -a KPROD_CXX=(
            -std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror
            -Wframe-larger-than=2048 -DDEBUGUTIL_HOSTED -DPIANO_KERNEL_BUILD=1
            -I "$MOCK_XNU" "${GEN_FLAGS[@]}" "${INCS[@]}"
        )
        local -a KPROD_C=(
            -std=c11 -O2 -fno-common -Wall -Wextra -Werror
            -Wframe-larger-than=2048 -DDEBUGUTIL_HOSTED -DPIANO_KERNEL_BUILD=1
            -I "$MOCK_XNU" "${GEN_FLAGS[@]}" "${INCS[@]}"
        )
        for src in "${KERNEL_SRCS[@]}"; do
            src="$(_piano_ht_mod_src "$src")"
            if [ ! -f "$src" ]; then
                echo "host-test-common: missing kernel source '$src'" >&2
                return 2
            fi
            base="$(_piano_ht_obj_base "$src")"
            obj="$WORK/kprod_${base%.*}.o"
            case "$src" in
                *.c) "$CC" "${KPROD_C[@]}" -c "$src" -o "$obj" ;;
                *)   "$CXX" "${KPROD_CXX[@]}" -c "$src" -o "$obj" ;;
            esac
            if "$NM" -a "$obj" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
                echo "FAIL: ${base} (kernel) has a static constructor (__GLOBAL__sub_I_)" >&2
                return 1
            fi
            if "$OTOOL" -l "$obj" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
                echo "FAIL: ${base} (kernel) has a static initializer section" >&2
                return 1
            fi
        done
        echo "   ok ${#KERNEL_SRCS[@]} kernel source(s) compiled with zero static constructors"
    fi

    # ---- (c) ASan/UBSan base archives (cached under out/host-test-san) -----------------
    if [ "$SAN_PREBUILT" != "1" ]; then
        echo "== $MOD_NAME ASan/UBSan base archives (make -j$JOBS, out/host-test-san)"
        if ! _piano_ht_acquire_lock "$SAN_DIR/.lock"; then
            return 1
        fi
        _PIANO_HT_SAN_LOCK="$SAN_DIR/.lock"
        local make_ok=1
        # ALLOW_CTORS=1: ASan/UBSan instrumentation emits __mod_init_func registration
        # sections in instrumented C++ archives; the module's own production gate above
        # already enforces zero static constructors without sanitizer instrumentation.
        if ! make -C "$DEVICE" -f "$PIANO_MK" -j"$JOBS" \
                OUT_DIR="$SAN_DIR" OBJ_ROOT="$SAN_DIR/obj" \
                PIANO_CFLAGS="-O1 -g -fno-common -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
                ALLOW_CTORS=1 Common OsProfile Qcom Contracts Board >/dev/null; then
            make_ok=0
        fi
        rm -rf "$SAN_DIR/.lock" 2>/dev/null || true
        _PIANO_HT_SAN_LOCK=""
        if [ "$make_ok" -ne 1 ]; then
            echo "host-test-common: failed to build ASan/UBSan base archives in $SAN_DIR" >&2
            return 1
        fi
    fi
    local archive_name=""
    for archive_name in Board Contracts Qcom OsProfile Common; do
        if [ ! -f "$SAN_DIR/lib$archive_name.a" ]; then
            echo "host-test-common: missing $SAN_DIR/lib$archive_name.a (HOST_TEST_SAN_PREBUILT=1 requires pre-built archives)" >&2
            return 1
        fi
    done

    # ---- (d) ASan/UBSan module + kernel objects ---------------------------------------
    echo "== $MOD_NAME host tests (ASan/UBSan)"
    local -a SAN_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    local -a SAN_CXX=(
        -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
        -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}"
    )
    local -a SAN_C=(
        -std=c11 -O1 -g -fno-common -Wall -Wextra -Werror
        -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}"
    )
    local -a SAN_KERNEL_CXX=(
        -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
        -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED
        -DPIANO_KERNEL_BUILD=1 -I "$MOCK_XNU" "${INCS[@]}"
    )
    local -a SAN_KERNEL_C=(
        -std=c11 -O1 -g -fno-common -Wall -Wextra -Werror
        -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED
        -DPIANO_KERNEL_BUILD=1 -I "$MOCK_XNU" "${INCS[@]}"
    )

    local -a MOD_SAN_OBJS=()
    for src in "${SRCS[@]}"; do
        src="$(_piano_ht_mod_src "$src")"
        base="$(_piano_ht_obj_base "$src")"
        obj="$WORK/san_${base%.*}.o"
        case "$src" in
            *.c) "$CC" "${SAN_C[@]}" -c "$src" -o "$obj" ;;
            *)   "$CXX" "${SAN_CXX[@]}" -c "$src" -o "$obj" ;;
        esac
        MOD_SAN_OBJS+=("$obj")
    done

    local -a KERNEL_SAN_OBJS=()
    for src in ${KERNEL_SRCS[@]+"${KERNEL_SRCS[@]}"}; do
        src="$(_piano_ht_mod_src "$src")"
        base="$(_piano_ht_obj_base "$src")"
        obj="$WORK/ksan_${base%.*}.o"
        case "$src" in
            *.c) "$CC" "${SAN_KERNEL_C[@]}" -c "$src" -o "$obj" ;;
            *)   "$CXX" "${SAN_KERNEL_CXX[@]}" -c "$src" -o "$obj" ;;
        esac
        KERNEL_SAN_OBJS+=("$obj")
    done

    # ---- (e) test binaries -------------------------------------------------------------
    if [ -z "${HOST_TEST_BINS[@]+x}" ]; then
        echo "host-test-common: HOST_TEST_BINS is empty; nothing to run" >&2
        return 2
    fi
    local -a TEST_CXX=(
        -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
        "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}"
    )
    local -a TEST_KERNEL_CXX=(
        -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
        "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED -DPIANO_KERNEL_BUILD=1 -I "$MOCK_XNU" "${INCS[@]}"
    )

    local TOTAL=0
    local spec="" bin_name="" rest="" kernel="" tsrc="" tobj="" out="" count="" old_ifs=""
    local -a TEST_SRCS=()
    local -a TEST_OBJS=()
    local -a LINK_OBJS=()
    for spec in "${HOST_TEST_BINS[@]}"; do
        bin_name="${spec%%:*}"
        rest="${spec#*:}"
        kernel=0
        case "$rest" in
            *:kernel)
                kernel=1
                rest="${rest%:kernel}"
                ;;
        esac
        if [ -z "$bin_name" ] || [ -z "$rest" ]; then
            echo "host-test-common: bad HOST_TEST_BINS entry '$spec' (expected bin:src[,src][:kernel])" >&2
            return 2
        fi
        TEST_SRCS=()
        TEST_OBJS=()
        old_ifs="$IFS"
        IFS=','
        for tsrc in $rest; do
            TEST_SRCS+=("$tsrc")
        done
        IFS="$old_ifs"
        for tsrc in "${TEST_SRCS[@]}"; do
            tsrc="$(_piano_ht_test_src "$tsrc")"
            if [ ! -f "$tsrc" ]; then
                echo "host-test-common: missing test source '$tsrc' for $bin_name" >&2
                return 2
            fi
            tobj="$WORK/test_${bin_name}_$(_piano_ht_obj_base "$tsrc").o"
            if [ "$kernel" -eq 1 ]; then
                "$CXX" "${TEST_KERNEL_CXX[@]}" -c "$tsrc" -o "$tobj"
            else
                "$CXX" "${TEST_CXX[@]}" -c "$tsrc" -o "$tobj"
            fi
            TEST_OBJS+=("$tobj")
        done

        LINK_OBJS=("${TEST_OBJS[@]}" "${MOD_SAN_OBJS[@]}")
        if [ "$kernel" -eq 1 ]; then
            LINK_OBJS+=(${KERNEL_SAN_OBJS[@]+"${KERNEL_SAN_OBJS[@]}"})
        fi
        "$CXX" -O1 -g "${SAN_FLAGS[@]}" "${LINK_OBJS[@]}" \
            "$SAN_DIR/libBoard.a" "$SAN_DIR/libContracts.a" "$SAN_DIR/libQcom.a" \
            "$SAN_DIR/libOsProfile.a" "$SAN_DIR/libCommon.a" \
            -o "$WORK/$bin_name"

        out="$WORK/$bin_name.out"
        if ! "$WORK/$bin_name" > "$out" 2>&1; then
            cat "$out"
            echo "host-test-common: test binary '$bin_name' failed" >&2
            return 1
        fi
        cat "$out"
        count="$(grep -Eo 'PASS: [0-9]+ checks' "$out" 2>/dev/null | tail -n 1 | grep -Eo '[0-9]+' 2>/dev/null || true)"
        if [ -z "$count" ]; then
            count="$(grep -Eo '[0-9]+ checks' "$out" 2>/dev/null | tail -n 1 | grep -Eo '[0-9]+' 2>/dev/null || true)"
        fi
        if [ -z "$count" ]; then
            echo "host-test-common: test binary '$bin_name' did not report a PASS check count" >&2
            return 1
        fi
        TOTAL=$((TOTAL + count))
    done

    echo "TOTAL_CHECKS: $TOTAL"
    echo "PASS: $TOTAL checks"

    _piano_ht_cleanup
    trap - EXIT INT TERM
    return 0
}
