#!/bin/sh
# Host verification suite for package/services/Bootstrap/ (L4 bootstrap glue, piano).
#
# Gates (all -Wall -Wextra -Werror):
#   1. C11 and C++20 header probes on BootstrapService.h (types.h direct include,
#      C-compatible ABI, board nub descriptor limits).
#   2. Production compile of BootstrapService.cpp (no host-test defines) with
#      -Wframe-larger-than=2048 -fno-exceptions -fno-rtti, then archive-gate.sh on
#      libBootstrap.a: zero static constructors + all 7 exported symbols.
#   3. Kernel-adapter + end-to-end host test: compile xnu/BootstrapXnu.cpp against
#      scripts/piano/mock_xnu (-DPIANO_KERNEL_BUILD=1) and link it with the real
#      BootstrapService.cpp, BoardInit.cpp (host-test hooks), Contracts.c, InitTable.cpp,
#      BootLog.cpp, ArchTimer.cpp and DebugUtil.cpp.  DebugUtil is built with
#      -DDEBUGUTIL_HOSTED (host output seam, no weak_import references); the strong
#      debug_bootarg_u64 / debug_console_log_write seams in BootstrapXnu.cpp are still
#      compiled and called directly by the test.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd -P)
SVC=$(cd "$HERE/.." && pwd -P)
PKG=$(cd "$SVC/../.." && pwd -P)
DEVICE=$(cd "$PKG/.." && pwd -P)
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
BOARD="$PKG/core/Board"
MOCK="$DEVICE/scripts/piano/mock_xnu"
OUT=${TMPDIR:-/tmp}/piano-bootstrap-host-tests.$$
rm -rf "$OUT"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

CC=${CC:-clang}
CXX=${CXX:-clang++}
AR=${AR:-ar}
NM=${NM:-nm}
OTOOL=${OTOOL:-otool}

SYSROOT_FLAG=
CODESIGN_FLAG=
if command -v xcrun >/dev/null 2>&1; then
    SDKROOT=$(xcrun --show-sdk-path)
    SYSROOT_FLAG="-isysroot $SDKROOT"
    CODESIGN_FLAG="-Wl,-adhoc_codesign"
fi

COMMON_FLAGS="-O1 -fno-exceptions -fno-rtti"
PROD_STACK_FLAG="-Wframe-larger-than=2048"
SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"

echo "== bootstrap: C11/C++20 header probes"
cat > "$OUT/header_probe.c" <<'PROBE'
#include "types.h"
#include "services/Bootstrap/BootstrapService.h"
_Static_assert(PIANO_BOARD_NUB_MAX_WINDOWS == 16u, "nub max windows");
_Static_assert(PIANO_BOARD_NUB_MAX_PROPS == 4u, "nub max props");
_Static_assert(offsetof(PianoDtPersonality, probeScore) == sizeof(const CHAR8 *) * 4u,
               "PianoDtPersonality layout");

int main(void)
{
    PianoDtPersonality p = { "IOClass", "IOProviderClass", "ioname", "bundle", 1000u };
    PianoBoardNubDesc d = { "piano-touch", "xiaomi,piano-touch", 0u, 0u, {{ 0u, 0u }}, 0u, {{ 0, 0 }} };
    return (p.probeScore == 1000u && d.windowCount == 0u && PIANO_BOARD_NUB_MAX_WINDOWS == 16u) ? 0 : 1;
}
PROBE
cat > "$OUT/header_probe.cpp" <<'PROBE'
#include "types.h"
#include "services/Bootstrap/BootstrapService.h"

static_assert(PIANO_BOARD_NUB_MAX_WINDOWS == 16u, "nub max windows");
static_assert(PIANO_BOARD_NUB_MAX_PROPS == 4u, "nub max props");
static_assert(offsetof(PianoDtPersonality, probeScore) == sizeof(const CHAR8 *) * 4u,
              "PianoDtPersonality layout");
static_assert(PIANO_BOOTLOG_TAG_EARLY_BOOTSTRAP == 0x4542524Cu, "checkpoint tag");

int main()
{
    PianoDtPersonality p = { "IOClass", "IOProviderClass", "ioname", "bundle", 1000u };
    PianoBoardNubDesc d = { "piano-touch", "xiaomi,piano-touch", 0u, 0u, {}, 0u, {} };
    return (p.probeScore == 1000u && d.propCount == 0u) ? 0 : 1;
}
PROBE
# shellcheck disable=SC2086
$CC $SYSROOT_FLAG -std=c11 -O1 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    "$OUT/header_probe.c" -o "$OUT/header-probe-c"
"$OUT/header-probe-c"
# shellcheck disable=SC2086
$CXX $SYSROOT_FLAG -std=c++20 -O1 -fno-exceptions -fno-rtti -Wall -Wextra -Werror $CODESIGN_FLAG \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    "$OUT/header_probe.cpp" -o "$OUT/header-probe-cxx"
"$OUT/header-probe-cxx"
echo "   header probes: PASS"

echo "== bootstrap: production compile + archive gate (0 ctors, 7 exports)"
# shellcheck disable=SC2086
$CXX $SYSROOT_FLAG $COMMON_FLAGS $PROD_STACK_FLAG -std=c++20 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" -I"$BOARD" -I"$PKG/soc/Qcom" \
    -c "$SVC/BootstrapService.cpp" -o "$OUT/BootstrapService.o"
"$AR" rcs "$OUT/libBootstrap.a" "$OUT/BootstrapService.o"

GATE="$DEVICE/scripts/piano/archive-gate.sh"
if [ -x "$GATE" ]; then
    "$GATE" "$OUT/libBootstrap.a" "$NM" "$OTOOL" \
        piano_bootstrap_personalities piano_bootstrap_board_nubs \
        piano_bootstrap_run piano_bootstrap_run_late \
        piano_bootstrap_reset piano_bootstrap_is_done piano_bootstrap_is_late_done
else
    if "$NM" -a "$OUT/libBootstrap.a" 2>/dev/null | grep -Eq '__GLOBAL__sub_I|_GLOBAL__I_'; then
        echo "services/Bootstrap: production TU defines a static constructor; it must not" >&2
        exit 1
    fi
fi
echo "   production gate: PASS"

echo "== bootstrap: kernel adapter + end-to-end start (C++20 + ASan/UBSan)"
# shellcheck disable=SC2086
$CC $SYSROOT_FLAG -std=c11 -O1 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    -c "$CONTRACTS/Contracts.c" -o "$OUT/Contracts.o"

# DEBUGUTIL_HOSTED keeps DebugUtil's host output/lookup seams; the strong kernel seams in
# BootstrapXnu.cpp are compiled anyway and exercised directly by the test.
# shellcheck disable=SC2086
$CXX $SYSROOT_FLAG -O1 -fno-exceptions -fno-rtti -std=c++20 -Wall -Wextra -Werror \
    $PROD_STACK_FLAG \
    -DPIANO_KERNEL_BUILD=1 -DBOARD_INIT_HOST_TEST=1 -DDEBUGUTIL_HOSTED=1 \
    -I"$MOCK" -I"$PKG" -I"$COMMON" -I"$CONTRACTS" -I"$BOARD" -I"$PKG/soc/Qcom" -I"$SVC" \
    $SAN_FLAGS \
    "$HERE/bootstrap_test.cpp" \
    "$SVC/BootstrapService.cpp" \
    "$SVC/xnu/BootstrapXnu.cpp" \
    "$BOARD/BoardInit.cpp" \
    "$COMMON/init/InitTable.cpp" \
    "$COMMON/bootlog/BootLog.cpp" \
    "$COMMON/time/ArchTimer.cpp" \
    "$COMMON/debug/DebugUtil.cpp" \
    "$OUT/Contracts.o" \
    -o "$OUT/bootstrap-host-tests"

if ! "$OUT/bootstrap-host-tests" > "$OUT/suite.log" 2>&1; then
    cat "$OUT/suite.log"
    echo "services/Bootstrap: $OUT/bootstrap-host-tests FAILED" >&2
    exit 1
fi
cat "$OUT/suite.log"
CHECKS=$(grep -o '[0-9][0-9]* checks' "$OUT/suite.log" | tail -n 1 | cut -d' ' -f1)
if [ -z "$CHECKS" ]; then
    echo "services/Bootstrap: bootstrap_test printed no check count" >&2
    exit 1
fi

echo "TOTAL_CHECKS: $CHECKS"
echo "PASS: $CHECKS checks"
echo "== services/Bootstrap: all host suites PASS ($CHECKS checks)"
