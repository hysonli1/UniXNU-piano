/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspDriver.h — L3 clean-room ADSP driver C ABI for Xiaomi Pad 8 Pro (SM8750).
 *
 * C11-clean, types.h widths only, zero IOKit, zero heap, zero weak_import.
 * Reuses L1 Qcom (Ipcc, Smem, Smp2p, Glink, Qmp, Mdt, Pas, Scm, Rpmh),
 * L2 Board/PasMap.h, and L2.5 Contracts (AdspContract, BootArgsContract,
 * CrossDriverContract, TimeContract).
 *
 * Stage ladder (FEATURE_SW_ADSP = "piano-adsp", default 0):
 *   0 DRV_STAGE_INERT  : zero MMIO maps, zero reads/writes.
 *   1 DRV_STAGE_SURVEY : read-only survey of APPS-ADSP (0,2) and global SMEM
 *                        partitions, items 443/429/478/479/480/423, SMP2P bits,
 *                        AOSS QMP probe, RSC DRV2 ID, bounded crash reason.
 *   2 DRV_STAGE_INIT   : 20-step bring-up honoring FEATURE_PARAM_ADSP_STOP
 *                        ("piano-adsp-stop=N" halts cleanly before step N),
 *                        PAS 36 (adsp_dtb) + PAS 1 (adsp) verifying
 *                        unmappedBeforeAuth == TRUE, HANDOVER proxy drop,
 *                        GLINK (6 slots), QRTR v1 + ServLoc + 8-slot broker.
 *   3 DRV_STAGE_ACTIVE : Stage 2 + PMIC GLINK AltMode (0x800C) / UCSI (0x800B
 *                        + 0x800A compat) / Charger PD ServReg (0x42/74) +
 *                        fail-closed fatal latch + sleep enter/exit.
 */
#pragma once
#ifndef ADSP_DRIVER_H
#define ADSP_DRIVER_H

#include "types.h"
#include "AdspContract.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "TimeContract.h"
#include "Board/PasMap.h"
#include "QcomSocConfig.h"
#include "ipc/QcomIpcc.h"
#include "ipc/QcomSmem.h"
#include "ipc/QcomSmp2p.h"
#include "ipc/QcomGlink.h"
#include "ipc/QcomQmp.h"
#include "scm/QcomMdt.h"
#include "scm/QcomPas.h"
#include "scm/QcomScm.h"
#include "rpmh/QcomRpmh.h"
#include "AdspQrtr.h"
#include "AdspPmicGlink.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* ---- Verified OS4.0.5.0 hardware constants ---------------------------------------------- */
#define ADSP_SMEM_REMOTE_PID          ((UINT16)2u)
#define ADSP_SMEM_ITEM_SMP2P_IN       ((UINT16)443u)
#define ADSP_SMEM_ITEM_SMP2P_OUT      ((UINT16)429u)
#define ADSP_SMEM_ITEM_GLINK_DESC     ((UINT16)478u)
#define ADSP_SMEM_ITEM_GLINK_TX       ((UINT16)479u)
#define ADSP_SMEM_ITEM_GLINK_RX       ((UINT16)480u)
#define ADSP_SMEM_ITEM_CRASH_REASON   ((UINT16)423u)

#define ADSP_SURVEY_ITEM_IN           BIT(0)
#define ADSP_SURVEY_ITEM_OUT          BIT(1)
#define ADSP_SURVEY_ITEM_GLINK_DESC   BIT(2)
#define ADSP_SURVEY_ITEM_GLINK_TX     BIT(3)
#define ADSP_SURVEY_ITEM_GLINK_RX     BIT(4)
#define ADSP_SURVEY_ITEM_CRASH        BIT(5)
#define ADSP_SURVEY_ITEM_GLOBAL_PART  BIT(9)

#define ADSP_SMP2P_IN_ENTRY           "slave-kernel"
#define ADSP_SMP2P_OUT_ENTRY          "master-kernel"
#define ADSP_SMP2P_BIT_FATAL          BIT(0)
#define ADSP_SMP2P_BIT_READY          BIT(1)
#define ADSP_SMP2P_BIT_HANDOVER       BIT(2)
#define ADSP_SMP2P_BIT_STOP_ACK       BIT(3)
#define ADSP_SMP2P_OUT_BIT_STOP       BIT(0)

#define ADSP_QUIET_FATAL              BIT(2)

#define ADSP_QMP_LOAD_STATE_MSG       "{class: image, res: load_state, name: adsp, val: on}"
#define ADSP_RPMH_RAIL_LCX            "lcx.lvl"
#define ADSP_RPMH_RAIL_LMX            "lmx.lvl"

#define ADSP_GLINK_CH_IPCRTR          "IPCRTR"
#define ADSP_GLINK_CH_PMIC            "PMIC_RTR_ADSP_APPS"
#define ADSP_GLINK_DEFAULT_TX_FIFO    ((UINT32)16384u)
#define ADSP_CHANNEL_TX_QUEUE_DEPTH   ((UINT32)16u)
#define ADSP_META_BUF_CAPACITY        ((UINT32)16384u)

/* Minimum accepted mapped window sizes matching BootstrapDevices.def [0..5]. */
#define ADSP_MIN_SMEM_SIZE            ((UINT32)0x2000u)
#define ADSP_MIN_TCSR_SIZE            ((UINT32)(QCOM_SOC_TCSR_SMEM_MUTEX + 1u) * QCOM_SOC_TCSR_MUTEX_STRIDE)
#define ADSP_MIN_IPCC_SIZE            QCOM_SOC_IPCC_SIZE
#define ADSP_MIN_AOSS_QMP_SIZE        QCOM_SOC_AOSS_QMP_SIZE
#define ADSP_MIN_RSC_DRV2_SIZE        (QCOM_SOC_APPS_RSC_TCS_OFFSET + QCOM_SOC_APPS_RSC_ACTIVE_TCS * QCOM_SOC_APPS_RSC_TCS_DISTANCE)
#define ADSP_MIN_CMD_DB_SIZE          ((UINT32)QCOM_RPMH_CMD_DB_HEADER)

/* IORegistry property keys published by AdspService (OSNumber, 32-bit). */
#define PROP_ADSP_STAGE         "PianoAdspStage"
#define PROP_ADSP_UP            "PianoAdspUp"
#define PROP_ADSP_FATAL         "PianoAdspFatal"
#define PROP_ADSP_FATAL_REPORTS "PianoAdspFatalReports"
#define PROP_ADSP_CHARGER_PD    "PianoAdspChargerPd"
#define PROP_ADSP_LINK_GEN      "PianoAdspLinkGen"
#define PROP_ADSP_QUIET_MASK    "PianoAdspQuietMask"

/* ---- 20-step bring-up state machine ----------------------------------------------------- */
typedef enum AdspBringupStep {
    ADSP_STEP_NONE       = 0,
    ADSP_STEP_MAPPED     = 1,
    ADSP_STEP_SURVEYED   = 2,
    ADSP_STEP_FIRMWARE   = 3,
    ADSP_STEP_SMP2P      = 4,
    ADSP_STEP_DOORBELLS  = 5,
    ADSP_STEP_LOAD_STATE = 6,
    ADSP_STEP_RAILS      = 7,
    ADSP_STEP_DTB_META   = 8,
    ADSP_STEP_DTB_INIT   = 9,
    ADSP_STEP_DTB_SETUP  = 10,
    ADSP_STEP_DTB_LOAD   = 11,
    ADSP_STEP_DTB_AUTH   = 12,
    ADSP_STEP_META       = 13,
    ADSP_STEP_INIT       = 14,
    ADSP_STEP_SETUP      = 15,
    ADSP_STEP_LOAD       = 16,
    ADSP_STEP_AUTH       = 17,
    ADSP_STEP_READY      = 18,
    ADSP_STEP_GLINK      = 19,
    ADSP_STEP_CHANNEL_UP = 20,
} AdspBringupStep;

/* ---- Survey & PAS result structs -------------------------------------------------------- */
typedef struct AdspSurvey {
    BOOL             valid;
    INT32            smemPartRc;
    BOOL             globalPartFound;
    UINT32           itemMask;
    BOOL             slaveFound;
    UINT32           slaveBits;
    INT32            qmpProbeRc;
    QcomQmpProbe     qmp;
    INT32            rscProbeRc;
    QcomRpmhRscInfo  rsc;
    CHAR8            crashReason[ADSP_HEALTH_CRASH_MAX];
    UINT32           blockedWrites;
} AdspSurvey;

typedef struct AdspPasSummary {
    BOOL          dtbLoaded;
    QcomPasResult dtbResult;
    BOOL          adspLoaded;
    QcomPasResult adspResult;
    BOOL          proxyVotesHeld;
    BOOL          handoverDropped;
    UINT32        proxyDropCount;
} AdspPasSummary;

/* ---- Platform injection (MMIO windows, firmware, PAS, timers) --------------------------- */
typedef struct AdspMmioWindows {
    volatile UINT8 *smemBase;
    UINT32          smemSize;
    volatile UINT8 *tcsrMutexBase;
    UINT32          tcsrMutexSize;
    volatile UINT8 *ipccBase;
    UINT32          ipccSize;
    volatile UINT8 *aossQmpBase;
    UINT32          aossQmpSize;
    volatile UINT8 *rscDrv2Base;
    UINT32          rscDrv2Size;
    const UINT8    *cmdDbBase;
    UINT32          cmdDbSize;

    /* Optional callback overrides for host tests (write traps / fake controllers). */
    QcomRegIo       ipccIoOverride;
    QcomRegIo       rscIoOverride;
    VOID          (*delayUs)(VOID *ctx, UINT32 us);
    VOID          (*sleepMs)(VOID *ctx, UINT32 ms);
    UINT64        (*nowContinuousUs)(VOID *ctx);
    VOID           *timeCtx;
} AdspMmioWindows;

typedef struct AdspFirmwareImageDesc {
    VOID         *handle;
    UINT64        fileSize;
    QcomMdtReadFn mdtRead;
    VOID         *mdtCtx;
    const VOID   *mdtBuffer;
    UINT64        mdtBufferSize;
} AdspFirmwareImageDesc;

typedef struct AdspPlatformOps {
    AdspMmioWindows mmio;
    VOID           *fwCtx;
    INT32         (*openFirmware)(VOID *ctx, BOOL isDtb, AdspFirmwareImageDesc *out);
    VOID          (*closeFirmware)(VOID *ctx, VOID *handle);
    QcomPasOps      pasOps;
    VOID           *metadataVa;
    UINT64          metadataPa;
    UINT64          metadataCapacity;
    UINT32          qmpTimeoutMs;
    UINT32          rpmhTimeoutUs;
    UINT32          readyTimeoutMs;
    UINT32          glinkTxFifoBytes;
    VOID          (*pollHook)(VOID *ctx, INT32 currentStep);
    VOID           *pollHookCtx;
} AdspPlatformOps;

typedef struct AdspChannelCallbacks {
    VOID (*onState)(VOID *ctx, BOOL up);
    VOID (*onReceive)(VOID *ctx, const UINT8 *data, UINT32 length);
} AdspChannelCallbacks;

typedef struct AdspChannelHandle AdspChannelHandle;

/* ---- Exported C ABI (24 symbols, matching build.mk EXPORTS) ----------------------------- */
BOOL               adsp_init(VOID);
VOID               adsp_reset(VOID);
VOID               adsp_bind_ops(const AdspPlatformOps *ops);
BOOL               adsp_bind_mmio_windows(const AdspMmioWindows *windows);

DriverStage        adsp_stage(VOID);
INT32              adsp_bringup_step(VOID);
const CHAR8       *adsp_stage_name(INT32 step);

BOOL               adsp_survey(AdspSurvey *out);
BOOL               adsp_poll(VOID);
BOOL               adsp_get_health(AdspHealthSnapshot *out);
BOOL               adsp_get_usbc_snapshot(UsbcConnectorSnapshot *out);
BOOL               adsp_get_last_port_event(UsbcPortEvent *out);
VOID               adsp_register_port_callback(AdspPortEventCb cb, VOID *ctx);
VOID               adsp_port_done(VOID);

AdspChannelHandle *adsp_register_channel(const CHAR8 *name, UINT32 intentSize,
                                               UINT32 intentCount, UINT8 *intentStorage,
                                               BOOL initiator,
                                               const AdspChannelCallbacks *cb, VOID *ctx);
INT32              adsp_channel_send(AdspChannelHandle *ch, const VOID *data,
                                           UINT32 length);

INT32              adsp_qrtr_open(UINT32 service, UINT32 instance,
                                        const AdspQrtrClientCallbacks *cb, VOID *ctx);
INT32              adsp_qrtr_server(UINT32 localPort, QrtrServerInfo *out);
INT32              adsp_qrtr_send(UINT32 localPort, UINT32 dstNode, UINT32 dstPort,
                                        const VOID *data, UINT32 length);
VOID               adsp_qrtr_close(UINT32 localPort);

INT32              adsp_sleep_enter(UINT32 timeoutMs);
VOID               adsp_sleep_exit(VOID);
VOID               adsp_quiet_set(UINT32 bits, BOOL on);
BOOL               adsp_get_pas_results(AdspPasSummary *out);

#ifdef __cplusplus
}
#endif
#endif /* ADSP_DRIVER_H */
