/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageDriver.h — L3 UfsStorage public C ABI (C11 and C++20 clean).
 *
 * The driver owns the LUN 0 GPT write guard and the 31+1 async slot engine. It is
 * stage-gated by the Plan A switch piano-ufs (PIANO_SW_UFS) and defaults to
 * PIANO_DRV_STAGE_INERT, where no MMIO or platform callback is touched at all.
 *
 * Platform access is injected through UfsPlatformOps; there is no weak_import and no
 * direct mapping primitive here. Every callback receives ops->userCtx (the UFS HC
 * register callbacks receive hcIo.ctx).
 */
#pragma once
#ifndef PIANO_UFS_STORAGE_DRIVER_H
#define PIANO_UFS_STORAGE_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* UFS host-controller GIC SPI: INTID 297 = SPI 265 + 32 (GICv3 SPI base). */
#define PIANO_UFS_GIC_INTID             297u
#define PIANO_UFS_GIC_SPI               265u

/* Defaults used when UfsPlatformOps leaves timeoutUs / pollUs zero. */
#define PIANO_UFS_DEFAULT_TIMEOUT_US    1000000u
#define PIANO_UFS_DEFAULT_POLL_US       1000u

/* Default LUN 0 GPT partition registered as the macOS write window at ACTIVE stage. */
#define PIANO_UFS_DEFAULT_WINDOW_NAME   "macos_apfs"

/* Injectable platform operations (zero weak_import). */
typedef struct UfsPlatformOps {
    /* UFSHCI register window (CAP/VER/HCS/HCE/IS/IE/UTRL and UTMRL). Read-only at stage 1. */
    QcomRegIo hcIo;

    /* Optional 4 KiB-block reader for the read-only LUN 0 GPT scan. */
    BOOL (*read4k)(VOID *ctx, UINT32 lun, UINT64 lba, UINT32 blocks, UINT8 *buf);

    /* Optional list-base programming hook. When NULL, qcomUfsSetListBase() is used on hcIo. */
    BOOL (*setListBase)(VOID *ctx, UINT64 utrBasePa, UINT64 utmrBasePa);

    /* Optional platform IRQ hook; receives PIANO_UFS_GIC_INTID (297) at stage >= INIT. */
    BOOL (*enableIrq)(VOID *ctx, UINT32 intid);

    UINT64 utrBasePa; /* UTP transfer request list base (0 = do not program) */
    UINT64 utmrBasePa; /* UTP task management request list base (0 = do not program) */
    UINT32 timeoutUs; /* 0 = PIANO_UFS_DEFAULT_TIMEOUT_US */
    UINT32 pollUs;    /* 0 = PIANO_UFS_DEFAULT_POLL_US */

    VOID *userCtx; /* passed to read4k / setListBase / enableIrq */

    /* macOS write window selection (LUN 0, 4 KiB LBAs, inclusive). */
    const CHAR8 *macosWindowName; /* NULL/empty = PIANO_UFS_DEFAULT_WINDOW_NAME */
    UINT64 macosWindowFirstLba;   /* both 0 = use the whole GPT partition named above */
    UINT64 macosWindowLastLba;
} UfsPlatformOps;

/* ---------------------------------------------------------------------------------------
 * Exported C ABI (all extern "C", matching BoardInit.cpp's weak hook).
 * --------------------------------------------------------------------------------------- */
/* Unified lifecycle entry: TRUE at stage 0 (INERT, zero MMIO/callbacks); at stages 1..3
 * runs the stage machine and returns TRUE when the controller probe succeeded. */
BOOL piano_ufs_storage_init(VOID);
VOID piano_ufs_storage_start(VOID);
VOID piano_ufs_storage_reset(VOID);
VOID piano_ufs_storage_bind_ops(const UfsPlatformOps *ops);
PianoDriverStage piano_ufs_storage_stage(VOID);
PianoStoragePublishMode piano_ufs_storage_publish_mode(VOID);
BOOL piano_ufs_storage_write_enabled(VOID);
BOOL piano_ufs_storage_check_write(UINT32 lun, UINT64 lba, UINT32 blocks);

#ifdef __cplusplus
} /* extern "C" */

/* C++-only inspection hook for host tests (not part of the C ABI; defined in the .cpp). */
namespace piano {
namespace ufs {
struct UfsDriverState;
UfsDriverState *ufsStorageStateForTest();
} /* namespace ufs */
} /* namespace piano */
#endif

#endif /* PIANO_UFS_STORAGE_DRIVER_H */
