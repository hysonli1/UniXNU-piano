/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiDriver.h — L3 WCN7860 Wi-Fi driver C ABI (SM8750 piano, PCIee0 17cb:110e).
 *
 * Stage ladder (FeatureSwitches.def, boot arg "piano-wifi", default 0):
 *   0 INERT  : zero ops, zero MMIO maps, zero register accesses; probe() declines.
 *   1 SURVEY : strictly read-only loads only (GCC/PARF/PHY/DBI gated on the power-domain
 *              and clock state, TLMM pins, SMMU entries, PMIC rails through the SPMI
 *              observer channel, cmd-db lookup).  The only stores are the observer
 *              channel's read commands.
 *   2 INIT   : Stage 1 + WCN7860 rail acquire (QCOM_WCN_CLIENT_WIFI refcount), six PMU
 *              RPMh rail votes (ldof1/ldog3 are never written), PERST#/CLKREQ#/WLAN_EN
 *              sequence, PCIe0 GCC GDSCs/RCGs/branch votes/TCSR refclk/BCRs, PARF set-up,
 *              QMP v7 PCS via L1 QcomPcieRc, LTSSM to L0, BDF-to-SID table, root port,
 *              iATU config + memory windows, endpoint 17cb:110e, BAR0 sizing, and the
 *              apps-SMMU bypass context bank for stream 0x1401.
 *   3 ACTIVE : Stage 2 + MHI/BHI/BHIe firmware boot from the runtime image
 *              image/peach/amss20.bin (SHA-256 verified) and the QMI/CE/WMI passive scan
 *              + association state machine (WifiLinkModel).  No firmware blob is stored
 *              in this repository.
 *
 * wifi_reset() is a PURE SOFTWARE reset: it drops all driver state, performs no MMIO and
 * does NOT release rails or change any pin.  Hardware teardown is wifi_teardown(): it
 * asserts PERST#, drives WLAN_EN low, asserts the PCIe0/PHY block resets, collapses the
 * PCIe0 GDSCs, and releases the QCOM_WCN_CLIENT_WIFI refcount (disabling the six PMU
 * rails it enabled when the last client leaves; never touching the two shared PHY LDOs).
 * It is idempotent and is a no-op before the driver has written any hardware register.
 */
#pragma once
#ifndef WIFI_DRIVER_H
#define WIFI_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "WifiHardware.h"
#include "WifiLinkModel.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- platform binding ------------------------------------------------------------------ */

typedef struct WifiOps {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 window, UINT32 offset);
    VOID (*wr32)(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    VOID (*udelay)(VOID *ctx, UINT32 microseconds);
    VOID (*msleep)(VOID *ctx, UINT32 milliseconds);
    UINT64 (*nowUs)(VOID *ctx); /* optional monotonic microsecond clock */
    /* Direct byte view of a mapped window (cmd-db image); optional. */
    const UINT8 *(*windowMemory)(VOID *ctx, UINT32 window, UINT32 *outBytes);
    /* Optional contiguous DMA arena for the MHI context arrays / firmware segments. */
    BOOL (*getDmaArena)(VOID *ctx, WifiDmaArena *out);
    /* Optional runtime firmware reader and expected SHA-256 digest (both required for
     * stage 3).  Left null, stage 3 fails closed after the link is up. */
    const WifiFirmwareIo *(*firmware)(VOID *ctx);
    const UINT8 *(*firmwareDigest)(VOID *ctx);
} WifiOps;

/* ---- status structs -------------------------------------------------------------------- */

typedef struct WifiGpioSurvey {
    UINT32 gpio;
    UINT32 cfg;
    UINT32 io;
    BOOL   reserved;
    BOOL   readOk;
    BOOL   level;
} WifiGpioSurvey;

typedef struct WifiSurvey {
    BOOL   valid;
    UINT32 runs;
    BOOL   pciePowered;
    UINT32 gccCollapse;
    UINT32 gccPcie0Gdsc;
    UINT32 gccPcie0GdscCfg;
    UINT32 gccPcie0PhyGdsc;
    UINT32 gccPcie0PhyGdscCfg;
    UINT32 gccVote8;
    UINT32 gccVote0;
    UINT32 tcsrClkRef;
    UINT32 pinCfg[WIFI_PIN_COUNT];
    UINT32 pinIo[WIFI_PIN_COUNT];
    UINT32 parfDeviceType;
    UINT32 parfLtssm;
    UINT32 parfStatus;
    UINT32 parfBdfSidCfg;
    UINT32 dbiId;
    UINT32 dbiCommand;
    UINT32 dbiPortDebug1;
    UINT32 pcsStatus1;
    BOOL   linkUp;
    UINT32 smmuIdr0;
    UINT32 smmuIdr1;
    UINT32 smmuIdr2;
    BOOL   smmuRootFound;
    BOOL   smmuEndpointFound;
    UINT32 smmuRootS2cr;
    UINT32 smmuEndpointS2cr;
    BOOL   spmiV7;
    UINT32 spmiVersion;
    UINT32 spmiApidCount;
    UINT32 railReadMask;
    UINT32 railType[WIFI_RAIL_COUNT];
    UINT32 railStatus[WIFI_RAIL_COUNT];
    UINT32 railEnable[WIFI_RAIL_COUNT];
    UINT32 railMode[WIFI_RAIL_COUNT];
    UINT32 railMv[WIFI_RAIL_COUNT];
    UINT32 cmdDbFoundMask;
    UINT32 cmdDbAddress[WIFI_RAIL_COUNT];
} WifiSurvey;

typedef struct WifiRailStatus {
    const CHAR8 *supply;
    const CHAR8 *cmdDb;
    BOOL   voted;
    BOOL   readBefore;
    BOOL   readAfter;
    BOOL   enabledByUs;
    UINT32 address;
    UINT32 typeBefore;
    UINT32 statusBefore;
    UINT32 enableBefore;
    UINT32 modeBefore;
    UINT32 mvBefore;
    UINT32 statusAfter;
    UINT32 enableAfter;
    UINT32 mvAfter;
    UINT32 voteRc;
} WifiRailStatus;

typedef struct WifiStatus {
    DriverStage stage;
    BOOL   initialized;
    BOOL   opsBound;
    UINT32 gen;               /* FEATURE_PARAM_WIFI_GEN (1..3), default 2 */
    BOOL   bringupAttempted;
    BOOL   bringupOk;
    const CHAR8 *error;
    BOOL   hwOwned;
    BOOL   railsAcquired;
    BOOL   railsVoted;
    UINT32 railsEnabled;
    BOOL   smmuInitOk;
    BOOL   smmuBypassOk;
    UINT32 smmuBypassSlot;
    UINT32 smmuBypassBank;
    BOOL   endpointOk;
    UINT32 endpointId;
    UINT32 barAddress;
    UINT32 barBytes;
    UINT32 perstLowMs;
    BOOL   mhiAttempted;
    UINT32 mhiPhase;
    UINT32 mhiError;
    BOOL   linkAttempted;
    UINT32 linkPhase;
    UINT32 linkError;
    UINT32 scanCount;
    BOOL   associated;
    UINT32 pollCount;
    UINT32 teardowns;
    UINT32 surveyRuns;
} WifiStatus;

typedef struct WifiLinkStatus {
    UINT32 phase;
    UINT32 error;
    BOOL   associated;
    UINT32 aid;
    UINT32 channel;
    UINT32 band;
    UINT32 scanCount;
    UINT32 scanSeq;
    UINT32 assocSeq;
    UINT32 scansRequested;
    UINT32 scansCompleted;
    UINT32 assocsRequested;
    UINT32 assocsCompleted;
    UINT32 disconnects;
    UINT32 qmiReady;
    UINT32 events;
    UINT32 mhiPhase;
    UINT32 mhiError;
    UINT32 txRingPending;
    UINT32 rxRingPending;
} WifiLinkStatus;

/* ---- lifecycle & control C ABI --------------------------------------------------------- */

BOOL        wifi_init(VOID);
VOID        wifi_reset(VOID);            /* pure software reset; see the contract above */
VOID        wifi_bind_ops(const WifiOps *ops);
DriverStage wifi_stage(VOID);
BOOL        wifi_poll(VOID);
BOOL        wifi_teardown(VOID);         /* fail-closed hardware teardown + rail release */

BOOL wifi_get_survey(WifiSurvey *out);
BOOL wifi_get_status(WifiStatus *out);
BOOL wifi_get_link(WifiLinkStatus *out);
BOOL wifi_get_rail(UINT32 index, WifiRailStatus *out);
BOOL wifi_read_gpio(UINT32 gpio, WifiGpioSurvey *out);

/* Link-model control (stage 3, after MHI mission mode + QMI ready). */
BOOL wifi_link_scan(UINT32 bandMask);
BOOL wifi_link_associate(UINT32 entryIndex);
BOOL wifi_link_disconnect(VOID);
BOOL wifi_link_feed(const UINT8 *msg, UINT32 len); /* QMI/WMI event envelope */

#ifdef __cplusplus
}
#endif
#endif /* WIFI_DRIVER_H */
