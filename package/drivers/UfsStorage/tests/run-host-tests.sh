#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/UfsStorage (L3).
#
# Gates:
#   1. C11 header probe on UfsStorageDriver.h;
#   2. C++20 header probes on UfsStorageDriver.h / UfsAsyncEngine.h / UfsDualBootGuard.h;
#   3. production compile of UfsStorageDriver.cpp with -Wframe-larger-than=2048
#      (and -mgeneral-regs-only when the host compiler accepts it), plus static-ctor
#      and exported-symbol checks on the object;
#   4. host test binary (UfsStorageDriver.cpp + QcomUfsHc.cpp + PianoContracts.c +
#      tests/ufs_storage_test.cpp) built with ASan/UBSan when available.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
UFS="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$UFS/../.." && pwd -P)"
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
QCOM="$PKG/soc/Qcom"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"

INCS=(-I "$PKG" -I "$COMMON" -I "$CONTRACTS" -I "$QCOM" -I "$UFS")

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
VOID (*const probe_start)(VOID) = piano_ufs_storage_start;
VOID (*const probe_reset)(VOID) = piano_ufs_storage_reset;
VOID (*const probe_bind)(const UfsPlatformOps *) = piano_ufs_storage_bind_ops;
PianoDriverStage (*const probe_stage)(VOID) = piano_ufs_storage_stage;
PianoStoragePublishMode (*const probe_mode)(VOID) = piano_ufs_storage_publish_mode;
BOOL (*const probe_write_enabled)(VOID) = piano_ufs_storage_write_enabled;
BOOL (*const probe_check_write)(UINT32, UINT64, UINT32) = piano_ufs_storage_check_write;
int ufs_storage_c11_probe(void) {
    (void)probe_start; (void)probe_reset; (void)probe_bind; (void)probe_stage;
    (void)probe_mode; (void)probe_write_enabled; (void)probe_check_write;
    return 0;
}
PROBE

echo "== UfsStorage C++20 header probes"
"$CXX" -std=c++20 -Wall -Wextra -Werror "${INCS[@]}" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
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
"$CXX" -std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror \
    -Wframe-larger-than=2048 "${GEN_FLAGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}" \
    -c "$UFS/UfsStorageDriver.cpp" -o "$WORK/prod_UfsStorageDriver.o"
if nm -a "$WORK/prod_UfsStorageDriver.o" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
    echo "FAIL: UfsStorageDriver.o has a static constructor (__GLOBAL__sub_I_)" >&2
    exit 1
fi
if otool -l "$WORK/prod_UfsStorageDriver.o" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
    echo "FAIL: UfsStorageDriver.o has a static initializer section" >&2
    exit 1
fi
for sym in piano_ufs_storage_start piano_ufs_storage_reset piano_ufs_storage_bind_ops \
           piano_ufs_storage_stage piano_ufs_storage_publish_mode \
           piano_ufs_storage_write_enabled piano_ufs_storage_check_write; do
    if ! nm -g "$WORK/prod_UfsStorageDriver.o" 2>/dev/null | grep -v ' U ' | grep -Eq "(^|[[:space:]])_?${sym}\$"; then
        echo "FAIL: UfsStorageDriver.o missing exported C symbol ${sym}" >&2
        exit 1
    fi
done
echo "   ok 7 exported extern \"C\" symbols, zero static constructors"

SAN_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer)
if ! printf 'int probe(void){return 0;}\n' | "$CXX" -std=c++20 "${SAN_FLAGS[@]}" \
        -x c++ -fsyntax-only - >/dev/null 2>&1; then
    echo "   -- ASan/UBSan unavailable; falling back to an unsanitized host binary"
    SAN_FLAGS=()
fi

echo "== UfsStorage host test binary"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti "${SAN_FLAGS[@]}" \
    -DDEBUGUTIL_HOSTED "${INCS[@]}" -c "$UFS/UfsStorageDriver.cpp" -o "$WORK/UfsStorageDriver.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti "${SAN_FLAGS[@]}" \
    -DDEBUGUTIL_HOSTED "${INCS[@]}" -c "$QCOM/ufs/QcomUfsHc.cpp" -o "$WORK/QcomUfsHc.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror "${SAN_FLAGS[@]}" "${INCS[@]}" \
    -c "$CONTRACTS/PianoContracts.c" -o "$WORK/PianoContracts.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti "${SAN_FLAGS[@]}" \
    "${INCS[@]}" -c "$HERE/ufs_storage_test.cpp" -o "$WORK/ufs_storage_test.o"
"$CXX" -O1 -g "${SAN_FLAGS[@]}" \
    "$WORK/ufs_storage_test.o" "$WORK/UfsStorageDriver.o" "$WORK/QcomUfsHc.o" \
    "$WORK/PianoContracts.o" -o "$WORK/ufs_storage_test"
"$WORK/ufs_storage_test"
