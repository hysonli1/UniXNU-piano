/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtDriver.h — L3 WCN7860 Bluetooth driver C ABI (QUP2 SE6 / UART14, stage ladder 0..3).
 *
 * C11-clean, types.h widths only, zero libc/STL, zero weak_import, zero heap allocation.
 * Hardware (Xiaomi Pad 8 Pro, SM8750 "sun"):
 *   - QUP2 SE6 = UART14 at 0x00898000 (GIC SPI 461, INTID 493), SMMU stream 0x423;
 *   - TLMM UART pins 24..27; BT_EN = PM8550VE "f" GPIO3 (SPMI SID 5, PPID 0x58A);
 *   - WLAN_EN (TLMM 16) and SW_CTRL (TLMM 18) are strictly read-only here.
 *
 * Stage semantics (FeatureSwitches.def, boot arg "piano-bt"):
 *   0 INERT  : bt_init() returns TRUE with ZERO ops calls / MMIO / maps; XNU probe declines.
 *   1 SURVEY : strictly read-only: GCC vote/branches/RCG/DFS, QUP wrapper version, SE6 fw
 *              revision, TLMM pins, Apps SMMU stream 0x423, SPMI v7 probe + BT_EN observer
 *              reads. Never reads a UART FIFO window. The only bus store is the SPMI
 *              observer read command (CMD register).
 *   2 INIT   : stage 1 + WCN rail acquire (QCOM_WCN_CLIENT_BT refcount, six RPMh rails when
 *              this radio powers the PMU), GCC vote/branch enable, BT_EN, TLMM UART pins,
 *              SE6 clock (RCG table or DFS level), 115200 loopback self-test. UART stopped.
 *   3 ACTIVE : stage 2 + HCI_Reset, QCA version, baud upgrade bounded by
 *              FEATURE_PARAM_BT_BAUD, rampatch/NVM download from the injected runtime
 *              reader ("image/gngbtfw20.mbn", "image/gngbtnv20.*"), address plan, reset,
 *              local version. No firmware is bundled. bt_sleep()/bt_wake() tear the radio
 *              down and climb the ladder again.
 *
 * bt_reset() contract:
 *   - idempotent; orders every teardown (pre-shutdown when a controller is up, BT_EN low,
 *     WCN client release, rails withdrawn when this client was the last owner);
 *   - never clears shared GCC vote bits (the vote word is set-only and shared with Wi-Fi);
 *   - with nothing held and stage 0 it performs ZERO bus accesses;
 *   - returns the driver to INERT and leaves the bound ops and the last survey queryable.
 *
 * The defense-in-depth write gates: bt_spmi_write_allowed() admits ONLY PPID 0x58A PGPIO
 * registers {0x41,0x42,0x40,0x44,0x46} whose APID is owned by EE 0 (AP); bt_gpio_write_allowed()
 * admits ONLY TLMM GPIOs 24..27 (the UART pads). TLMM 16 (WLAN_EN) can never be written.
 * BD_ADDR bytes are never logged, published or copied into any status structure.
 */
#pragma once
#ifndef BLUETOOTH_BT_DRIVER_H
#define BLUETOOTH_BT_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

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

typedef struct BtFirmwareReader {
    VOID *ctx;
    /* TRUE when the file exists and its size was stored; FALSE otherwise. */
    BOOL (*size)(VOID *ctx, const CHAR8 *path, UINT32 *outBytes);
    /* TRUE when `length` bytes at `offset` were copied. */
    BOOL (*read)(VOID *ctx, const CHAR8 *path, UINT32 offset, UINT8 *dst, UINT32 length);
} BtFirmwareReader;

typedef struct BtAddressSource {
    VOID *ctx;
    /* Optional private unit address (HCI order, LSO first). Never logged. */
    BOOL (*getAddress)(VOID *ctx, UINT8 out[6]);
    /* Optional stable chip seed for the locally administered fallback. */
    BOOL (*getSeed)(VOID *ctx, UINT8 *outSeed, UINT32 capacity, UINT32 *outLength);
} BtAddressSource;

typedef struct BtOps {
    VOID *ctx;
    /* 11 BoardNub windows in BtHardware.h Window order; offset is a byte offset. */
    UINT32 (*rd32)(VOID *ctx, UINT32 window, UINT32 offset);
    VOID (*wr32)(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    VOID (*udelay)(VOID *ctx, UINT32 microseconds);
    VOID (*sleepMs)(VOID *ctx, UINT32 milliseconds);    /* optional; udelay fallback */
    const BtFirmwareReader *firmware;                   /* optional injected reader */
    const BtAddressSource *address;                     /* optional private address/seed */
    struct QcomBusArbiter *arbiter;                     /* required for stages 2..3 */
    VOID (*log)(VOID *ctx, UINT32 level, const CHAR8 *text); /* optional, never gets addresses */
} BtOps;

enum BtLogLevel : UINT32 { kLogDebug = 0u, kLogInfo = 1u, kLogWarn = 2u, kLogError = 3u };

/* ---- read-only survey snapshot ---------------------------------------------------------- */

/* Bits in BtSurvey.btEnReadMask (one per PGPIO observer read). */
#define BT_SURVEY_TYPE    0x0001u
#define BT_SURVEY_SUBTYPE 0x0002u
#define BT_SURVEY_STATUS1 0x0004u
#define BT_SURVEY_RTSTS   0x0008u
#define BT_SURVEY_MODE    0x0010u
#define BT_SURVEY_VIN     0x0020u
#define BT_SURVEY_PULL    0x0040u
#define BT_SURVEY_OUTSRC  0x0080u
#define BT_SURVEY_OUTCTL  0x0100u
#define BT_SURVEY_ENABLE  0x0200u

typedef struct BtSurvey {
    UINT32 gccVoteWord;
    UINT32 branchCbcr[5];
    UINT8  branchRunningMask;
    UINT32 rcgCmd;
    UINT32 rcgCfg;
    UINT32 rcgM;
    UINT32 rcgN;
    UINT32 rcgD;
    UINT32 rcgHz;
    UINT32 dfsCmd;
    BOOL   dfsEnabled;
    UINT8  dfsLevel;
    UINT32 qupVersion;
    UINT32 seFwRevision;
    UINT32 pinCfg[6];
    UINT32 pinIo[6];
    UINT32 smmuIdr0;
    UINT32 smmuIdr1;
    UINT32 smmuIdr2;
    UINT32 smmuMatches;
    UINT32 smmuSlot;
    UINT32 smmuS2cr;
    BOOL   smmuStreamFound;
    UINT32 spmiVersion;
    UINT32 spmiApidCount;
    BOOL   spmiV7;
    BOOL   btEnFound;
    UINT32 btEnApid;
    UINT32 btEnOwner;
    UINT8  btEnType;
    UINT8  btEnSubtype;
    UINT8  btEnStatus1;
    UINT8  btEnRtSts;
    UINT8  btEnMode;
    UINT8  btEnVin;
    UINT8  btEnPull;
    UINT8  btEnOutSrc;
    UINT8  btEnOutCtl;
    UINT8  btEnEnable;
    UINT16 btEnReadMask;
    BOOL   valid;
} BtSurvey;

/* ---- runtime status snapshot (never contains BD_ADDR bytes) --------------------------- */

typedef struct BtStatus {
    DriverStage stage;
    BOOL   surveyValid;
    BOOL   sleeping;
    BOOL   railHeld;
    BOOL   railsVoted;
    BOOL   btEnHigh;
    BOOL   clocksRunning;
    BOOL   uartReady;
    BOOL   loopbackOk;
    BOOL   controllerReady;
    BOOL   firmwareReady;
    BOOL   ready;
    UINT32 baud;
    UINT32 serClkHz;
    UINT32 gccVoteReadback;
    UINT32 railPowerOns;
    UINT32 railPowerOffs;
    UINT32 btEnWrites;
    UINT32 blockedWrites;
    UINT32 hciCommands;
    UINT32 hciEvents;
    UINT32 hciTimeouts;
    INT32  qcaStep;
    INT32  qcaError;
    UINT32 rampatchBytes;
    UINT32 nvmBytes;
    UINT16 boardId;
    BOOL   boardIdValid;
    UINT8  addressKind;      /* 0 none, 1 controller default, 2 private, 3 derived local */
    BOOL   addressWritten;
    BOOL   addressVerified;
    UINT32 sleeps;
    UINT32 wakes;
} BtStatus;

/* ---- lifecycle & control C ABI ---------------------------------------------------------- */

BOOL        bt_init(VOID);
VOID        bt_reset(VOID);
VOID        bt_bind_ops(const BtOps *ops);
DriverStage bt_stage(VOID);
BOOL        bt_get_survey(BtSurvey *outSurvey);
BOOL        bt_get_status(BtStatus *outStatus);
BOOL        bt_ready(VOID);

/* Sleep tears the radio down (BT_EN low, WCN client released); wake climbs the ladder
 * again. Both are idempotent and fail closed (FALSE) when nothing can be torn down. */
BOOL bt_sleep(VOID);
BOOL bt_wake(VOID);

/* Pure defense-in-depth gates (also enforced on every internal write path). */
BOOL bt_spmi_write_allowed(UINT16 ppid, UINT8 reg, UINT32 apidOwner);
BOOL bt_gpio_write_allowed(UINT32 gpio);

#ifdef __cplusplus
}
#endif
#endif /* BLUETOOTH_BT_DRIVER_H */
