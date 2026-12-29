/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageDriver.cpp — L3 UfsStorage driver (Android + macOS dual-boot, SM8750 UFS 4.0).
 *
 * Integrates:
 *   - Plan A switches: piano-ufs (SW_UFS), piano-ufs-mode (PARAM_UFS_MODE),
 *     piano-ufs-write (PARAM_UFS_WRITE).
 *   - L1 UFSHCI register layer (QcomUfsHc.h) through injectable UfsPlatformOps.
 *   - The 31+1 slot async engine (UfsAsyncEngine.h) and the strict LUN 0 GPT write
 *     guard (UfsDualBootGuard.h).
 *
 * Stage ladder:
 *   0 INERT  : return immediately; zero MMIO, zero platform callbacks.
 *
 * ufs_storage_init() is the unified lifecycle entry (TRUE at stage 0 and whenever
 * the stage >= 1 probe succeeded); ufs_storage_start() is a thin wrapper around it.
 *   1 SURVEY : read-only probe + read-only LUN 0 GPT scan; zero controller writes.
 *   2 INIT   : probe, controller enable, list-base programming, GIC SPI INTID 297
 *              metadata, 31+1 slot pool init.
 *   3 ACTIVE : full queue + publication mode + GPT window registration + write guard
 *              gated by piano-ufs-write=1.
 *
 * Zero heap, zero static constructors, no libc/STL headers. All state lives in the
 * zero-initialized .bss UfsDriverState below; every function frame stays below 2048 B.
 */
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsStorageInternal.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
#include "ufs/QcomUfsHc.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

namespace ufsstorage {
namespace ufs {

namespace {

/* Zero-initialized .bss driver state; no static constructor. */
UfsDriverState gUfsStorageState;

VOID ZeroBytes(VOID *ptr, UINT32 bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    for (UINT32 i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

/* Clear runtime state while keeping the injected platform ops binding. */
VOID ResetRuntime(UfsDriverState *s)
{
    s->stage = DRV_STAGE_INERT;
    s->mode = STORAGE_MODE_RAM_VOLATILE;
    s->writeSwitch = FALSE;
    s->writeEnabled = FALSE;
    s->probeOk = FALSE;
    s->gptOk = FALSE;
    s->windowOk = FALSE;
    s->gicIntid = UFS_GIC_INTID;
    s->gicSpi = UFS_GIC_SPI;
    s->nutrs = 0u;
    s->engine.init(kMaxSlots);
    ufsWriteGuardInit(&s->guard);
    ZeroBytes(s->gptScratch, (UINT32)sizeof(s->gptScratch));
    ZeroBytes(&s->stats, (UINT32)sizeof(s->stats));
}

StoragePublishMode DecodePublishMode(UINT32 raw)
{
    if (raw == 1u) {
        return STORAGE_MODE_OFFICIAL_MULTI_WINDOW;
    }
    if (raw == 2u) {
        return STORAGE_MODE_SINGLE_APFS_CONTAINER;
    }
    return STORAGE_MODE_RAM_VOLATILE;
}

} /* namespace */

} /* namespace ufs */
} /* namespace ufsstorage */

/* ==========================================================================================
 * Exported C ABI (extern "C"; matches BoardInit.cpp's weak hook).
 * ========================================================================================== */
extern "C" {

VOID ufs_storage_bind_ops(const UfsPlatformOps *ops)
{
    ufsstorage::ufs::UfsDriverState *s = &ufsstorage::ufs::gUfsStorageState;
    if (ops == 0) {
        ufsstorage::ufs::ZeroBytes(&s->ops, (UINT32)sizeof(s->ops));
        s->opsBound = FALSE;
        return;
    }
    s->ops = *ops;
    s->opsBound = TRUE;
}

VOID ufs_storage_reset(VOID)
{
    ufsstorage::ufs::UfsDriverState *s = &ufsstorage::ufs::gUfsStorageState;
    /* Software reset only: never touches MMIO or platform callbacks. Keeps the ops binding. */
    ufsstorage::ufs::ResetRuntime(s);
}

BOOL ufs_storage_init(VOID)
{
    using namespace ufsstorage::ufs;

    UfsDriverState *s = &gUfsStorageState;

    /* Stage 0 (default): INERT. Zero MMIO reads/writes, zero platform callbacks. */
    const DriverStage requested = featureGetStage(FEATURE_SW_UFS);
    if (requested == DRV_STAGE_INERT) {
        s->stage = DRV_STAGE_INERT;
        s->mode = STORAGE_MODE_RAM_VOLATILE;
        s->writeSwitch = FALSE;
        s->writeEnabled = FALSE;
        s->probeOk = FALSE;
        s->gptOk = FALSE;
        s->windowOk = FALSE;
        ufsWriteGuardSetGates(&s->guard, DRV_STAGE_INERT, FALSE);
        return (BOOL)1;
    }

    /* Fresh runtime state for this start; the ops binding survives. */
    ResetRuntime(s);
    s->stage = requested;

    s->mode = DecodePublishMode(featureGetParam(FEATURE_PARAM_UFS_MODE));
    s->writeSwitch = (featureGetParam(FEATURE_PARAM_UFS_WRITE) == 1u) ? (BOOL)1 : (BOOL)0;
    s->gicIntid = UFS_GIC_INTID;
    s->gicSpi = UFS_GIC_SPI;

    const UfsPlatformOps *ops = &s->ops;
    QcomUfsInfo info;
    ZeroBytes(&info, (UINT32)sizeof(info));
    BOOL probeOk = FALSE;

    /* Stage >= 1: read-only controller probe. */
    ++s->stats.probeAttempts;
    if (qcomRegIoValid(&ops->hcIo) != (BOOL)0 &&
        qcomUfsProbe(&ops->hcIo, &info) == QCOM_OK &&
        info.ver != 0u && info.ver != 0xFFFFFFFFu) {
        probeOk = TRUE;
        s->probeOk = TRUE;
    } else {
        ++s->stats.probeFailures;
    }

    /* Stage >= 1: read-only LUN 0 GPT scan when a 4 KiB reader is bound. */
    if (ops->read4k != 0) {
        ++s->stats.gptScans;
        if (ufsGptParse(ops->read4k, ops->userCtx, s->gptScratch, &s->guard.gpt) != (BOOL)0) {
            s->gptOk = TRUE;
        } else {
            ++s->stats.gptFailures;
        }
    }

    if (requested >= DRV_STAGE_INIT) {
        /* Controller enable: HCE = 1 and wait for UTRDY|UTMRDY|UCRDY. */
        if (qcomRegIoValid(&ops->hcIo) != (BOOL)0) {
            const UINT32 timeoutUs = (ops->timeoutUs != 0u) ? ops->timeoutUs
                                                            : (UINT32)UFS_DEFAULT_TIMEOUT_US;
            const UINT32 pollUs = (ops->pollUs != 0u) ? ops->pollUs
                                                      : (UINT32)UFS_DEFAULT_POLL_US;
            ++s->stats.enableAttempts;
            if (qcomUfsEnable(&ops->hcIo, timeoutUs, pollUs) != QCOM_OK) {
                ++s->stats.enableFailures;
            }
        }

        /* List-base programming only when a base is set. */
        if (ops->utrBasePa != 0u || ops->utmrBasePa != 0u) {
            BOOL programmed = FALSE;
            if (ops->setListBase != 0) {
                programmed = ops->setListBase(ops->userCtx, ops->utrBasePa, ops->utmrBasePa);
            } else if (qcomRegIoValid(&ops->hcIo) != (BOOL)0) {
                programmed = (qcomUfsSetListBase(&ops->hcIo, ops->utrBasePa, ops->utmrBasePa) ==
                              QCOM_OK) ? (BOOL)1 : (BOOL)0;
            }
            if (programmed != (BOOL)0) {
                ++s->stats.listBasePrograms;
            }
        }

        /* GIC SPI INTID 297 metadata; optional platform IRQ hook. */
        s->gicIntid = UFS_GIC_INTID;
        s->gicSpi = UFS_GIC_SPI;
        if (ops->enableIrq != 0) {
            if (ops->enableIrq(ops->userCtx, UFS_GIC_INTID) != (BOOL)0) {
                ++s->stats.irqEnables;
            }
        }

        /* 31+1 async slot pool: CAP.NUTRS + 1 slots from the probe, default 32. */
        const UINT32 slots = (probeOk && info.nutrs >= 1u && info.nutrs <= kMaxSlots)
                                 ? info.nutrs
                                 : kMaxSlots;
        s->nutrs = slots;
        s->engine.init(slots);
    }

    if (requested >= DRV_STAGE_ACTIVE) {
        /* Publication mode is recorded above; the write window comes from the GPT. */
        if (s->gptOk != (BOOL)0) {
            const CHAR8 *name = (ops->macosWindowName != 0 && ops->macosWindowName[0] != 0)
                                    ? ops->macosWindowName
                                    : UFS_DEFAULT_WINDOW_NAME;
            BOOL registered = FALSE;
            if (ops->macosWindowFirstLba != 0u || ops->macosWindowLastLba != 0u) {
                if (ops->macosWindowFirstLba != 0u &&
                    ops->macosWindowLastLba >= ops->macosWindowFirstLba) {
                    registered = ufsWriteGuardRegisterWindowRange(
                        &s->guard, name, ops->macosWindowFirstLba, ops->macosWindowLastLba);
                }
            } else {
                registered = ufsWriteGuardRegisterWindowByName(&s->guard, name);
            }
            if (registered != (BOOL)0) {
                s->windowOk = TRUE;
                ++s->stats.windowRegistrations;
            } else {
                ++s->stats.windowFailures;
            }
        }
        s->writeEnabled = (s->writeSwitch != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    } else {
        s->writeEnabled = FALSE;
    }

    /* Guard gates: ACTIVE stage AND piano-ufs-write=1 are both required. */
    ufsWriteGuardSetGates(&s->guard, s->stage,
                          (s->writeEnabled != (BOOL)0) ? (BOOL)1 : (BOOL)0);
    return s->probeOk;
}

VOID board_ufs_storage_start(VOID)
{
    (VOID)ufs_storage_init();
}

DriverStage ufs_storage_stage(VOID)
{
    return ufsstorage::ufs::gUfsStorageState.stage;
}

StoragePublishMode ufs_storage_publish_mode(VOID)
{
    return ufsstorage::ufs::gUfsStorageState.mode;
}

BOOL ufs_storage_write_enabled(VOID)
{
    return ufsstorage::ufs::gUfsStorageState.writeEnabled;
}

BOOL ufs_storage_check_write(UINT32 lun, UINT64 lba, UINT32 blocks)
{
    const ufsstorage::ufs::UfsDriverState *s = &ufsstorage::ufs::gUfsStorageState;
    if (s->stage != DRV_STAGE_ACTIVE) {
        return (BOOL)0;
    }
    return ufsstorage::ufs::ufsWriteGuardCheck(&s->guard, lun, lba, blocks);
}

} /* extern "C" */

/* C++-only inspection hook for the host tests (mangled; not part of the C ABI). */
namespace ufsstorage {
namespace ufs {

UfsDriverState *ufsStorageStateForTest()
{
    return &gUfsStorageState;
}

} /* namespace ufs */
} /* namespace ufsstorage */
