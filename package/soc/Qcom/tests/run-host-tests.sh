#!/bin/sh
# run-host-tests.sh — compile every Qcom L1 source + qcom_soc_test.cpp with the macOS host
# toolchain under -Wall -Wextra -Werror and run the unit tests.
#
# Gates enforced here (in addition to compilation):
#   - every .c/.cpp/.h under package/soc/Qcom (tests included) directly includes "types.h";
#   - no raw fixed-width type names (uint8_t/.../int64_t);
#   - no retired-board identifiers anywhere in the module (pattern built below);
#   - no __mod_init_func section (static constructor) in any compiled object.
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
QCOM="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$QCOM/../../.." && pwd)"
COMMON="$REPO/package/core/Common"

OUT="$(mktemp -d "${TMPDIR:-/tmp}/qcom-host-test.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

# ---- static gates -------------------------------------------------------------------------
find "$QCOM" -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.h' \) -print > "$OUT/inc.list"
while IFS= read -r f; do
    if ! grep -q '^#include "types.h"' "$f"; then
        fail "missing direct #include \"types.h\": $f"
    fi
done < "$OUT/inc.list"
if grep -rnE '\b(uint8_t|uint16_t|uint32_t|uint64_t|int8_t|int16_t|int32_t|int64_t)\b' \
        "$QCOM" --include='*.c' --include='*.cpp' --include='*.h'; then
    fail "raw fixed-width type name found"
fi
LEGACY="da""gu|ko""na|sm""8250"
if grep -rniE "$LEGACY" "$QCOM" --include='*.c' --include='*.cpp' --include='*.h' --include='*.md' --include='*.mk' --include='*.sh'; then
    fail "retired board identifier found"
fi
if grep -rnE '__attribute__\s*\(\(\s*constructor|__attribute__\s*\(\(\s*init_priority' "$QCOM"; then
    fail "static constructor attribute found"
fi

# ---- compile ------------------------------------------------------------------------------
OBJS=""
COUNT=0
find "$QCOM" -type f \( -name '*.c' -o -name '*.cpp' \) -not -path "$HERE/*" -print | sort > "$OUT/src.list"
while IFS= read -r f; do
    obj="$OUT/$(printf '%04d_%s' "$COUNT" "$(basename "$f").o")"
    case "$f" in
    *.c)   clang   -std=c11   -Wall -Wextra -Werror -fno-common -O2 -I"$COMMON" -I"$QCOM" -c "$f" -o "$obj" ;;
    *.cpp) clang++ -std=c++20 -Wall -Wextra -Werror -fno-common -O2 -I"$COMMON" -I"$QCOM" -c "$f" -o "$obj" ;;
    esac
    if otool -l "$obj" 2>/dev/null | grep -q '__mod_init_func'; then
        fail "static constructor (__mod_init_func) in $f"
    fi
    OBJS="$OBJS $obj"
    COUNT=$((COUNT + 1))
done < "$OUT/src.list"
[ "$COUNT" -ge 27 ] || fail "expected at least 27 IP sources, compiled $COUNT"

TEST_OBJ="$OUT/qcom_soc_test.o"
clang++ -std=c++20 -Wall -Wextra -Werror -O2 -I"$COMMON" -I"$QCOM" -c "$HERE/qcom_soc_test.cpp" -o "$TEST_OBJ"

# shellcheck disable=SC2086
clang++ -O2 -o "$OUT/qcom_soc_test" "$TEST_OBJ" $OBJS
"$OUT/qcom_soc_test"
