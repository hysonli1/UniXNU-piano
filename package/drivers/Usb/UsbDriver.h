/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbDriver.h — L3 USB0 driver C ABI (SM8750 piano: DWC3 + M31 eUSB2 + QMP combo + xHCI).
 *
 * Stage ladder (FeatureSwitches.def, boot arg "piano-usb"):
 *   0 INERT  : zero MMIO maps, zero register reads/writes; probe() declines.
 *   1 SURVEY : read-only survey only.  GCC GDSC/clocks, TCSR clock refs, DWC3 core,
 *              gated xHCI capability/operational reads, gated QMP DP_COM/PCS reads,
 *              TLMM GPIO 61, PMIC Type-C and eUSB2 repeater (SPMI observer).  Zero writes.
 *   2 INIT   : Stage 1 + SMMU SID 0x40 guard, L1 QcomUsbHw clock/PHY/core bring-up,
 *              portable DWC3 device core (EP0, descriptors, event ring, TX FIFO plan,
 *              watchdog, idle tiers).  Device mode only ("safe" stage).
 *   3 ACTIVE : Stage 2 + dual-role host loan: GCTL.PRTCAPDIR/QMP/eUSB2 role switch,
 *              minimal xHCI host, Apple DMA readback gate, bounded loan with strict
 *              ordered teardown and fail-closed pinning.
 *
 * The platform supplies every register access through UsbOps (window index =
 * Bootstrap piano-usb nub windows 0..11).  Zero heap, zero static constructors.
 */
#pragma once
#ifndef USB_DRIVER_H
#define USB_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "AdspContract.h"
#include "UsbHardware.h"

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

typedef struct UsbOps {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 window, UINT32 offset);
    VOID (*wr32)(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    VOID (*udelay)(VOID *ctx, UINT32 microseconds);
    UINT64 (*nowContinuousUs)(VOID *ctx); /* optional monotonic microsecond clock */
    BOOL (*getDmaArena)(VOID *ctx, UsbDmaArena *out); /* optional 16 KiB DMA arena */
} UsbOps;

/* ---- status structs -------------------------------------------------------------------- */

typedef struct UsbDeviceStatus {
    BOOL attempted;
    BOOL ready;
    BOOL hwRunning;
    BOOL dmaReady;
    BOOL smmuChecked;
    BOOL smmuOk;
    BOOL smmuClaimed;
    BOOL smmuOverlap;
    BOOL smmuFirmwareBank;
    UINT32 smmuOverlapSlot;
    UINT32 smmuFirmwareBankIndex;
    UINT32 smmuNumSmr;
    UINT32 smmuNumCb;
    UINT32 smmuTablePages;
    UINT32 smmuFreeBanks;
    const CHAR8 *error;
    UINT32 address;
    UINT32 configuration;
    BOOL configured;
    BOOL portOpen;
    BOOL ep0Active;
    BOOL wedged;
    UINT32 setupCount;
    UINT32 standardRequests;
    UINT32 classRequests;
    UINT32 stallCount;
    UINT32 dataInBytes;
    UINT32 dataOutBytes;
    UINT32 statusCount;
    UINT32 recoveryCount;
    UINT32 wedgeCount;
    UINT32 lineCodingChanges;
    UsbIdleTier idleTier;
    UINT32 idlePeriodMs;
    UINT32 linkState;
    UINT32 txFifoFifos;
    const CHAR8 *txFifoError;
} UsbDeviceStatus;

typedef struct UsbHostStatus {
    BOOL attempted;
    BOOL ready;
    BOOL failed;
    const CHAR8 *error;
    BOOL roleSwitchOk;
    UINT32 roleSwitchStores;
    BOOL glueOk;
    BOOL phyOk;
    BOOL repeaterOk;
    UINT32 caplength;
    UINT32 maxPorts;
    UINT32 maxSlots;
    UINT32 noopCount;
    BOOL noopDone;
    BOOL appleGateOk;
    BOOL crcrZero;
    UINT64 dcbaap;
    UINT64 crcr;
    UINT64 erstba;
    UINT64 erdp;
    UINT32 portCount;
    UINT32 portsc[USB_MAX_PORTS_HOST];
} UsbHostStatus;

typedef struct UsbLoanStatus {
    UINT32 mode;
    BOOL handoffAllowed;
    UsbLoanState state;
    UsbLoanEndReason endReason;
    UsbTeardownStep teardownStep;
    BOOL pinned;
    UINT64 deadlineUs;
    UINT32 budgetMs;
    UINT32 generation;
    UINT32 loansStarted;
    UINT32 loansCompleted;
    UINT32 loansPinned;
    UINT32 teardowns;
    BOOL manualLease;
} UsbLoanStatus;

typedef struct UsbStatus {
    DriverStage stage;
    UINT32 mode;
    BOOL handoffAllowed;
    BOOL probeOk;
    BOOL deviceReady;
    BOOL hostReady;
    BOOL hostFailed;
    UsbLoanState loanState;
    BOOL loanPinned;
    UsbcRole role;
    UsbcRole proposedRole;
    UsbcOrientation orientation;
    BOOL orientationKnown;
    BOOL orientationConflict;
    BOOL haveSnapshot;
    BOOL snapshotValid;
    BOOL snapshotFresh;
    BOOL snapshotConnected;
    UsbcRole snapshotRole;
    UINT32 snapshotGeneration;
    BOOL observerLost;
    UINT32 surveyRuns;
    UINT32 pollCount;
} UsbStatus;

/* ---- controller handoff request (CROSS_PFN_USB_HANDOFF) -------------------------------- */

#define USB_HANDOFF_VERSION  ((UINT32)1u)
#define USB_HANDOFF_QUERY    ((UINT32)0u)
#define USB_HANDOFF_ACQUIRE  ((UINT32)1u)
#define USB_HANDOFF_RELEASE  ((UINT32)2u)

typedef struct UsbHandoffRequest {
    UINT32 version;
    UINT32 action;
    UINT32 budgetMs;
    UINT32 reserved;
} UsbHandoffRequest;

/* ---- lifecycle & control C ABI --------------------------------------------------------- */

BOOL        usb_init(VOID);
VOID        usb_reset(VOID);
VOID        usb_bind_ops(const UsbOps *ops);
DriverStage usb_stage(VOID);
BOOL        usb_poll(VOID);

BOOL usb_get_survey(UsbSurvey *out);
BOOL usb_get_status(UsbStatus *out);
BOOL usb_get_device(UsbDeviceStatus *out);
BOOL usb_get_host(UsbHostStatus *out);
BOOL usb_get_loan(UsbLoanStatus *out);

/* TLMM read with the boardGpioIsReserved() guard enforced before ANY MMIO read. */
BOOL usb_read_gpio(UINT32 gpio, UsbGpioSurvey *out);

/* L2.5 AdspContract witnesses (CROSS_PFN_USBC_SNAPSHOT / CROSS_PFN_ADSP_PORT_EVENT). */
BOOL usb_adsp_snapshot(const UsbcConnectorSnapshot *snapshot);
BOOL usb_adsp_port_event(const UsbcPortEvent *event);

/* Manual bounded loan (CROSS_PFN_USB_HANDOFF ACQUIRE/RELEASE). */
BOOL usb_handoff_acquire(UINT32 budgetMs);
BOOL usb_handoff_release(VOID);

#ifdef __cplusplus
}
#endif
#endif /* USB_DRIVER_H */
