#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/UfsStorage (L3).
# Probes, production/archive gate, and ASan/UBSan binaries (portable driver + XNU
# IOService wrapper against scripts/piano/mock_xnu) run via host-test-common.sh.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "UfsStorageDriver.h"
_Static_assert(UFS_GIC_INTID == 297u && UFS_GIC_SPI == 265u, "UFS GIC INTID 297 / SPI 265");
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder");
_Static_assert(STORAGE_MODE_RAM_VOLATILE == 0 && STORAGE_MODE_SINGLE_APFS_CONTAINER == 2, "publish modes");
_Static_assert(sizeof(UfsPlatformOps) > 0, "UfsPlatformOps is defined");
BOOL (*const p_init)(VOID) = ufs_storage_init; VOID (*const p_start)(VOID) = board_ufs_storage_start;
VOID (*const p_reset)(VOID) = ufs_storage_reset; VOID (*const p_bind)(const UfsPlatformOps *) = ufs_storage_bind_ops;
DriverStage (*const p_stage)(VOID) = ufs_storage_stage; StoragePublishMode (*const p_mode)(VOID) = ufs_storage_publish_mode;
BOOL (*const p_write)(VOID) = ufs_storage_write_enabled; BOOL (*const p_check)(UINT32, UINT64, UINT32) = ufs_storage_check_write;
int ufs_storage_c11_probe(void) { (void)p_init; (void)p_start; (void)p_reset; (void)p_bind; (void)p_stage; (void)p_mode; (void)p_write; (void)p_check; return 0; }
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
#include "UfsHwAdapter.h"
static_assert(ufsstorage::ufs::kMaxPrds == 256u && ufsstorage::ufs::kUcdStride == 8192u && ufsstorage::ufs::kDataOffset == 12288u, "PRDT/UCD geometry");
static_assert(ufsstorage::ufs::kPrdtOffset + ufsstorage::ufs::kMaxPrds * ufsstorage::ufs::kPrdEntrySize <= ufsstorage::ufs::kUcdStride, "PRDT fits the UCD stride");
static_assert(ufsstorage::ufs::kUcdStride % 4096u == 0u && ufsstorage::ufs::kDataOffset % 4096u == 0u, "4 KiB alignment");
static_assert(ufsstorage::ufs::kPrdtOffset % 16u == 0u && ufsstorage::ufs::kUtrdSize % 32u == 0u, "descriptor alignment");
static_assert(ufsstorage::ufs::ufsBatchChunkBlocks(256u) == 256u && ufsstorage::ufs::ufsBatchChunkBlocks(257u) == 128u, "<=1 MiB single slot; 1..4 MiB 512 KiB chunks");
static_assert(ufsstorage::ufs::ufsBatchChunkBlocks(1024u) == 128u && ufsstorage::ufs::ufsBatchChunkBlocks(1025u) == 256u, "4 MiB boundary; >4 MiB 1 MiB chunks");
static_assert(ufsstorage::ufs::ufsBatchChunkBlocks(2048u) == 256u, "4..8 MiB 1 MiB chunks");
static_assert(ufsstorage::ufs::kUfsGptScratchBytes == 16384u, "GPT scratch is caller-owned 16 KiB");
static_assert(QCOM_SOC_UFS_MEM_SIZE == 0x3000u && QCOM_SOC_UFS_MEM_BASE == 0x01D84000ULL, "UFSHCI register window 0x3000 @ 0x01D84000");
static_assert(sizeof(ufsstorage::ufs::UfsHwAdapter) > 0, "UfsHwAdapter is defined");
int ufs_storage_cxx_probe() { UfsPlatformOps ops = {}; (void)ops; return (int)(ufsstorage::ufs::ufsAutoHibern8Error(0x60u, true, false) ? 1 : 0); }
PROBE
HOST_TEST_BINS=(
    "ufs_storage_test:ufs_storage_test.cpp"
    "ufs_xnu_test:ufs_xnu_test.cpp:kernel"
)
piano_run_host_tests
