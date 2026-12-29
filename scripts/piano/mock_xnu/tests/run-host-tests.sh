#!/usr/bin/env bash
# run-host-tests.sh — host tests for scripts/piano/mock_xnu (header-only mock XNU/IOKit shim).
#
# Gates (all -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti):
#   1. C11 probe on <IOKit/IOLocks.h> + <IOKit/IOLib.h> (compiled and run as C11).
#   2. Multi-TU C++20 compile/link of mock_xnu_test.cpp + mock_xnu_second_tu.cpp with
#      -DPIANO_KERNEL_BUILD=1, ASan/UBSan enabled.
#   3. Zero-static-constructor gate: nm -a on the non-sanitised objects must show no
#      __GLOBAL__sub_I / _GLOBAL__I_ / ___cxx_global_var_init symbols, and otool must show
#      no __mod_init_func / __init_offsets section.
#   4. Run the C++ and C11 test binaries; report the summed PASS check count.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOCK="$(cd "$HERE/.." && pwd -P)"
DEVICE="$(cd "$MOCK/../../.." && pwd -P)"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
NM="${NM:-nm}"
OTOOL="${OTOOL:-otool}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-mock-xnu-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

STRICT_CXX=(-std=c++20 -O2 -g -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -fno-exceptions -fno-rtti -DPIANO_KERNEL_BUILD=1 -I "$MOCK")
STRICT_C=(-std=c11 -O2 -g -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -I "$MOCK")

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

echo "== mock_xnu C11 probe (<IOKit/IOLocks.h> + <IOKit/IOLib.h>)"
"$CC" "${STRICT_C[@]}" -c "$HERE/mock_xnu_c11_probe.c" -o "$WORK/mock_xnu_c11_probe_gate.o"
"$CC" "${STRICT_C[@]}" "${SAN_ARRAY[@]}" -c "$HERE/mock_xnu_c11_probe.c" -o "$WORK/mock_xnu_c11_probe.o"
"$CC" "${SAN_ARRAY[@]}" -o "$WORK/mock_xnu_c11_probe" "$WORK/mock_xnu_c11_probe.o"
"$WORK/mock_xnu_c11_probe" | tee "$WORK/c11.out"

echo "== mock_xnu multi-TU C++20 compile (strict flags + ASan/UBSan)"
"$CXX" "${STRICT_CXX[@]}" -c "$HERE/mock_xnu_test.cpp" -o "$WORK/mock_xnu_test_gate.o"
"$CXX" "${STRICT_CXX[@]}" -c "$HERE/mock_xnu_second_tu.cpp" -o "$WORK/mock_xnu_second_tu_gate.o"
"$CXX" "${STRICT_CXX[@]}" "${SAN_ARRAY[@]}" -c "$HERE/mock_xnu_test.cpp" -o "$WORK/mock_xnu_test.o"
"$CXX" "${STRICT_CXX[@]}" "${SAN_ARRAY[@]}" -c "$HERE/mock_xnu_second_tu.cpp" -o "$WORK/mock_xnu_second_tu.o"
"$CXX" "${SAN_ARRAY[@]}" -o "$WORK/mock_xnu_test" "$WORK/mock_xnu_test.o" "$WORK/mock_xnu_second_tu.o"
echo "   ok 2 translation units linked"

echo "== mock_xnu zero-static-constructor gate (nm -a)"
for obj in "$WORK/mock_xnu_test_gate.o" "$WORK/mock_xnu_second_tu_gate.o" "$WORK/mock_xnu_c11_probe_gate.o"; do
    if "$NM" -a "$obj" 2>/dev/null | grep -Eq '__GLOBAL__sub_I|_GLOBAL__I_|___cxx_global_var_init'; then
        echo "  GATE FAIL: $(basename "$obj") has a static constructor" >&2
        "$NM" -a "$obj" 2>/dev/null | grep -E '__GLOBAL__sub_I|_GLOBAL__I_|___cxx_global_var_init' >&2 || true
        exit 1
    fi
    if "$OTOOL" -l "$obj" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
        echo "  GATE FAIL: $(basename "$obj") has a static initializer section" >&2
        exit 1
    fi
done
echo "   ok 0 static constructors / initializer sections"

echo "== mock_xnu host tests (ASan/UBSan)"
"$WORK/mock_xnu_test" | tee "$WORK/test.out"

cxx_count="$(grep -Eo '[0-9]+ checks' "$WORK/test.out" | tail -n 1 | awk '{print $1}')"
c_count="$(grep -Eo '[0-9]+ checks' "$WORK/c11.out" | tail -n 1 | awk '{print $1}')"
[ -n "$cxx_count" ] || { echo "run-host-tests: could not read the C++ check count" >&2; exit 1; }
[ -n "$c_count" ] || { echo "run-host-tests: could not read the C11 check count" >&2; exit 1; }
total=$((cxx_count + c_count))
echo "PASS: ${total} checks (cxx ${cxx_count}, c11 ${c_count})"
