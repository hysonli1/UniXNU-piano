#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/UfsStorage (L3).
#
# Gates:
#   1. C11 header probe on UfsStorageDriver.h (8 exported ABI functions);
#   2. C++20 header probes on UfsStorageDriver.h / UfsAsyncEngine.h / UfsDualBootGuard.h /
#      UfsHwAdapter.h;
#   3. production compile of UfsStorageDriver.cpp + UfsHwAdapter.cpp with
#      -Wframe-larger-than=2048 (and -mgeneral-regs-only when the host compiler accepts it),
#      zero static constructors, and archive-gate.sh on libUfsStorage.a (exact EXPORTS);
#   4. host test binary (UfsStorageDriver.cpp + UfsHwAdapter.cpp + QcomUfsHc.cpp +
#      QcomBusArbiter.cpp + QcomRpmh.cpp + QcomSpmiV7.cpp + QcomClk.cpp + Contracts.c +
#      tests/ufs_storage_test.cpp) built with ASan/UBSan when available;
#   5. XNU IOService wrapper test (xnu/UfsStorageXnu.cpp + tests/ufs_xnu_test.cpp) compiled
#      against scripts/piano/mock_xnu with -DPIANO_KERNEL_BUILD=1 and the same strict flags.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
UFS="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$UFS/../.." && pwd -P)"
DEVICE="$(cd "$PKG/.." && pwd -P)"
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
BOARD="$PKG/core/Board"
QCOM="$PKG/soc/Qcom"
MOCK_XNU="$DEVICE/scripts/piano/mock_xnu"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"

INCS=(-I "$PKG" -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM" -I "$UFS")

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-ufsstorage-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

echo "== UfsStorage C11 header probe"
"$CC" -std=c11 -Wall -Wextra -Werror "${INCS[@]}" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "UfsStorageDriver.h"
_Static_assert(PIANO_UFS_GIC_INTID == 297u, "UFS GIC INTID 297");
_Static_assert(PIANO_UFS_GIC_SPI == 265u, "SPI 265 = 297 - 32");
_Static_assert(PIANO_DRV_STAGE_INERT == 0 && PIANO_DRV_STAGE_ACTIVE == 3, "stage ladder");
_Static_assert(PIANO_STORAGE_RAM_VOLATILE == 0 && PIANO_STORAGE_SINGLE_APFS_CONTAINER == 2,
               "publish modes");
_Static_assert(sizeof(UfsPlatformOps) > 0, "UfsPlatformOps is defined");
BOOL (*const probe_init)(VOID) = piano_ufs_storage_init;
VOID (*const probe_start)(VOID) = piano_ufs_storage_start;
VOID (*const probe_reset)(VOID) = piano_ufs_storage_reset;
VOID (*const probe_bind)(const UfsPlatformOps *) = piano_ufs_storage_bind_ops;
PianoDriverStage (*const probe_stage)(VOID) = piano_ufs_storage_stage;
PianoStoragePublishMode (*const probe_mode)(VOID) = piano_ufs_storage_publish_mode;
BOOL (*const probe_write_enabled)(VOID) = piano_ufs_storage_write_enabled;
BOOL (*const probe_check_write)(UINT32, UINT64, UINT32) = piano_ufs_storage_check_write;
int ufs_storage_c11_probe(void) {
    (void)probe_init; (void)probe_start; (void)probe_reset; (void)probe_bind;
    (void)probe_stage; (void)probe_mode; (void)probe_write_enabled; (void)probe_check_write;
    return 0;
}
PROBE

echo "== UfsStorage C++20 header probes"
"$CXX" -std=c++20 -Wall -Wextra -Werror "${INCS[@]}" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
#include "UfsHwAdapter.h"
static_assert(piano::ufs::kMaxPrds == 256u, "256 PRDT entries");
static_assert(piano::ufs::kUcdStride == 8192u, "UCD stride");
static_assert(piano::ufs::kDataOffset == 12288u, "data offset");
static_assert(piano::ufs::kPrdtOffset + piano::ufs::kMaxPrds * piano::ufs::kPrdEntrySize <=
              piano::ufs::kUcdStride, "PRDT fits the UCD stride");
static_assert(piano::ufs::kUcdStride % 4096u == 0u && piano::ufs::kDataOffset % 4096u == 0u,
              "4 KiB alignment");
static_assert(piano::ufs::kPrdtOffset % 16u == 0u && piano::ufs::kUtrdSize % 32u == 0u,
              "descriptor alignment");
static_assert(piano::ufs::ufsBatchChunkBlocks(256u) == 256u, "<=1 MiB single slot");
static_assert(piano::ufs::ufsBatchChunkBlocks(257u) == 128u, "1..4 MiB 512 KiB chunks");
static_assert(piano::ufs::ufsBatchChunkBlocks(1024u) == 128u, "4 MiB boundary");
static_assert(piano::ufs::ufsBatchChunkBlocks(1025u) == 256u, ">4 MiB 1 MiB chunks");
static_assert(piano::ufs::ufsBatchChunkBlocks(2048u) == 256u, "4..8 MiB 1 MiB chunks");
static_assert(piano::ufs::kUfsGptScratchBytes == 16384u, "GPT scratch is caller-owned 16 KiB");
static_assert(QCOM_SOC_UFS_MEM_SIZE == 0x3000u, "UFSHCI register window is 0x3000");
static_assert(QCOM_SOC_UFS_MEM_BASE == 0x01D84000ULL, "UFSHCI register window base");
static_assert(sizeof(piano::ufs::UfsHwAdapter) > 0, "UfsHwAdapter is defined");
int ufs_storage_cxx_probe() {
    UfsPlatformOps ops = {};
    (void)ops;
    return (int)(piano::ufs::ufsAutoHibern8Error(0x60u, true, false) ? 1 : 0);
}
PROBE

echo "== UfsStorage production compile (-Wframe-larger-than=2048)"
GEN_FLAGS=()
if printf 'int probe(void){return 0;}\n' | "$CXX" -std=c++20 -mgeneral-regs-only \
        -x c++ -fsyntax-only - >/dev/null 2>&1; then
    GEN_FLAGS+=(-mgeneral-regs-only)
fi

PROD_FLAGS=(-std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror \
    -Wframe-larger-than=2048 "${GEN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}")

for src in UfsStorageDriver UfsHwAdapter; do
    "$CXX" "${PROD_FLAGS[@]}" -c "$UFS/$src.cpp" -o "$WORK/prod_$src.o"
    if nm -a "$WORK/prod_$src.o" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
        echo "FAIL: $src.o has a static constructor (__GLOBAL__sub_I_)" >&2
        exit 1
    fi
    if otool -l "$WORK/prod_$src.o" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
        echo "FAIL: $src.o has a static initializer section" >&2
        exit 1
    fi
done

AR="${AR:-ar}"
"$AR" rcs "$WORK/libUfsStorage.a" "$WORK/prod_UfsStorageDriver.o" "$WORK/prod_UfsHwAdapter.o"

EXPORTS=(piano_ufs_storage_init piano_ufs_storage_start piano_ufs_storage_reset \
    piano_ufs_storage_bind_ops piano_ufs_storage_stage piano_ufs_storage_publish_mode \
    piano_ufs_storage_write_enabled piano_ufs_storage_check_write)

if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libUfsStorage.a" "${NM:-nm}" "${OTOOL:-otool}" \
        "${EXPORTS[@]}"
    echo "   ok libUfsStorage.a: zero static constructors, ${#EXPORTS[@]} exported C symbols (archive-gate.sh)"
else
    for sym in "${EXPORTS[@]}"; do
        if ! "${NM:-nm}" -g "$WORK/libUfsStorage.a" 2>/dev/null | grep -v ' U ' \
                | grep -Eq "(^|[[:space:]])_?${sym}\$"; then
            echo "FAIL: libUfsStorage.a missing exported C symbol ${sym}" >&2
            exit 1
        fi
    done
    echo "   ok ${#EXPORTS[@]} exported extern \"C\" symbols, zero static constructors (archive-gate.sh not present)"
fi

SAN_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer)
if ! printf 'int probe(void){return 0;}\n' | "$CXX" -std=c++20 "${SAN_FLAGS[@]}" \
        -x c++ -fsyntax-only - >/dev/null 2>&1; then
    echo "   -- ASan/UBSan unavailable; falling back to an unsanitized host binary"
    SAN_FLAGS=()
fi

TEST_FLAGS=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}")

echo "== UfsStorage host test binary"
"$CXX" "${TEST_FLAGS[@]}" -c "$UFS/UfsStorageDriver.cpp" -o "$WORK/UfsStorageDriver.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$UFS/UfsHwAdapter.cpp" -o "$WORK/UfsHwAdapter.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$QCOM/ufs/QcomUfsHc.cpp" -o "$WORK/QcomUfsHc.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$QCOM/arbiter/QcomBusArbiter.cpp" -o "$WORK/QcomBusArbiter.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$QCOM/rpmh/QcomRpmh.cpp" -o "$WORK/QcomRpmh.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$QCOM/spmi/QcomSpmiV7.cpp" -o "$WORK/QcomSpmiV7.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$QCOM/clk/QcomClk.cpp" -o "$WORK/QcomClk.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror "${SAN_FLAGS[@]}" "${INCS[@]}" \
    -c "$CONTRACTS/Contracts.c" -o "$WORK/Contracts.o"
"$CXX" "${TEST_FLAGS[@]}" -c "$HERE/ufs_storage_test.cpp" -o "$WORK/ufs_storage_test.o"
"$CXX" -O1 -g "${SAN_FLAGS[@]}" \
    "$WORK/ufs_storage_test.o" "$WORK/UfsStorageDriver.o" "$WORK/UfsHwAdapter.o" \
    "$WORK/QcomUfsHc.o" "$WORK/QcomBusArbiter.o" "$WORK/QcomRpmh.o" \
    "$WORK/QcomSpmiV7.o" "$WORK/QcomClk.o" "$WORK/Contracts.o" \
    -o "$WORK/ufs_storage_test"
"$WORK/ufs_storage_test"

echo "== UfsStorage XNU wrapper host test (mock_xnu, ASan/UBSan)"
XNU_FLAGS=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_FLAGS[@]}" -DPIANO_KERNEL_BUILD=1 \
    -I "$MOCK_XNU" "${INCS[@]}")
"$CXX" "${XNU_FLAGS[@]}" -c "$UFS/xnu/UfsStorageXnu.cpp" -o "$WORK/UfsStorageXnu.o"
"$CXX" "${XNU_FLAGS[@]}" -c "$HERE/ufs_xnu_test.cpp" -o "$WORK/ufs_xnu_test.o"
"$CXX" -O1 -g "${SAN_FLAGS[@]}" \
    "$WORK/ufs_xnu_test.o" "$WORK/UfsStorageXnu.o" "$WORK/UfsStorageDriver.o" \
    "$WORK/UfsHwAdapter.o" "$WORK/QcomUfsHc.o" "$WORK/QcomBusArbiter.o" \
    "$WORK/QcomRpmh.o" "$WORK/QcomSpmiV7.o" "$WORK/QcomClk.o" "$WORK/Contracts.o" \
    -o "$WORK/ufs_xnu_test"
"$WORK/ufs_xnu_test"
