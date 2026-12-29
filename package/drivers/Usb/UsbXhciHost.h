/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbXhciHost.h — Stage 3 portable pieces: DWC3 host-role switch, minimal xHCI host
 * bring-up, the Apple DMA readback gate and the bounded controller-loan state machine.
 *
 * Everything here is hardware-agnostic over QcomRegIo (32-bit MMIO callbacks), a
 * caller-supplied 16 KiB DMA arena and a few driver hooks.  No IOKit, no heap, no static
 * constructors.
 *
 * xHCI 1.2 behaviour implemented:
 *   - halt, HCRST and CNR polling;
 *   - 64-bit register setup written low dword first, then high dword (the order this
 *     driver is specified to use for DCBAAP, CRCR, ERSTBA and ERDP);
 *   - DCBAA, one-segment command ring (Link TRB at the end), one-segment event ring and
 *     its ERST; a No-Op command TRB rung through doorbell 0 and its Command Completion
 *     Event verified (type, pointer, completion code);
 *   - PORTSC link/speed inspection and a port reset that never writes PED (W1C);
 *   - the DMA readback gate: DCBAAP / ERSTBA / ERDP must lie inside the identity DMA
 *     window and match what was programmed.  CRCR is STATUS ONLY: xHCI 1.2 section 5.4.5
 *     Table 5-24 says CRCR[63:6] always reads as zero, so CRCR == 0 is never a failure.
 *
 * Loan rules: the mode/handoff parameters decide whether a host loan may start; an
 * explicit observer snapshot plus a port event generation are trusted; unplug, role
 * loss, observer loss and deadline expiry all start the strict ordered teardown
 * (device halt -> host stop -> xHCI reset -> device role -> gadget reclaim).  A step that
 * cannot be confirmed pins the controller fail-closed for the rest of the boot.
 */
#pragma once
#ifndef USB_XHCI_HOST_H
#define USB_XHCI_HOST_H

#include "types.h"
#include "UsbHardware.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

namespace usb {

/* ============================================================================================
 * xHCI register offsets (relative to the DWC3 window; capability regs start at 0)
 * ============================================================================================ */

constexpr UINT32 kXhciCapLength        = 0x00u;
constexpr UINT32 kXhciHcsParams1       = 0x04u;
constexpr UINT32 kXhciHcsParams2       = 0x08u;
constexpr UINT32 kXhciHcsParams3       = 0x0Cu;
constexpr UINT32 kXhciHccParams1       = 0x10u;
constexpr UINT32 kXhciDbOff            = 0x14u;
constexpr UINT32 kXhciRtsOff           = 0x18u;
constexpr UINT32 kXhciHccParams2       = 0x1Cu;

constexpr UINT32 kXhciOpUsbCmd         = 0x00u;
constexpr UINT32 kXhciOpUsbSts         = 0x04u;
constexpr UINT32 kXhciOpPageSize       = 0x08u;
constexpr UINT32 kXhciOpDnCtrl         = 0x14u;
constexpr UINT32 kXhciOpCrcr           = 0x18u;
constexpr UINT32 kXhciOpDcbaap         = 0x30u;
constexpr UINT32 kXhciOpConfig         = 0x38u;
constexpr UINT32 kXhciOpPortBase       = 0x400u;
constexpr UINT32 kXhciOpPortStride     = 0x10u;

constexpr UINT32 kXhciCmdRun           = BIT(0);
constexpr UINT32 kXhciCmdHcrst         = BIT(1);
constexpr UINT32 kXhciCmdInte          = BIT(2);
constexpr UINT32 kXhciCmdHsee          = BIT(3);

constexpr UINT32 kXhciStsHalted        = BIT(0);
constexpr UINT32 kXhciStsHse           = BIT(2);
constexpr UINT32 kXhciStsEint          = BIT(3);
constexpr UINT32 kXhciStsPcd           = BIT(4);
constexpr UINT32 kXhciStsCnr           = BIT(11);
constexpr UINT32 kXhciStsHce           = BIT(12);

constexpr UINT32 kXhciPortCcs          = BIT(0);
constexpr UINT32 kXhciPortPed          = BIT(1);
constexpr UINT32 kXhciPortOca          = BIT(3);
constexpr UINT32 kXhciPortPr           = BIT(4);
constexpr UINT32 kXhciPortPlsShift     = 5u;
constexpr UINT32 kXhciPortPlsMask      = ((UINT32)0xFu << 5);
constexpr UINT32 kXhciPortPp           = BIT(9);
constexpr UINT32 kXhciPortSpeedShift   = 10u;
constexpr UINT32 kXhciPortSpeedMask    = ((UINT32)0xFu << 10);
constexpr UINT32 kXhciPortPicMask      = ((UINT32)0x3u << 14);
constexpr UINT32 kXhciPortLws          = BIT(16);
constexpr UINT32 kXhciPortCsc          = BIT(17);
constexpr UINT32 kXhciPortPec          = BIT(18);
constexpr UINT32 kXhciPortWrc          = BIT(19);
constexpr UINT32 kXhciPortOcc          = BIT(20);
constexpr UINT32 kXhciPortPrc          = BIT(21);
constexpr UINT32 kXhciPortPlc          = BIT(22);
constexpr UINT32 kXhciPortCec          = BIT(23);
constexpr UINT32 kXhciPortCas          = BIT(24);
constexpr UINT32 kXhciPortWce          = BIT(25);
constexpr UINT32 kXhciPortWde          = BIT(26);
constexpr UINT32 kXhciPortWoe          = BIT(27);
constexpr UINT32 kXhciPortDr           = BIT(30);
constexpr UINT32 kXhciPortWpr          = BIT(31);
constexpr UINT32 kXhciPortChangeBits   = kXhciPortCsc | kXhciPortPec | kXhciPortWrc |
                                         kXhciPortOcc | kXhciPortPrc | kXhciPortPlc |
                                         kXhciPortCec;
constexpr UINT32 kXhciPortNeutral      = kXhciPortCcs | kXhciPortOca | kXhciPortPlsMask |
                                         kXhciPortPp | kXhciPortSpeedMask | kXhciPortPicMask |
                                         kXhciPortWce | kXhciPortWde | kXhciPortWoe |
                                         kXhciPortDr;

constexpr UINT32 kXhciRtInterrupter0   = 0x20u;
constexpr UINT32 kXhciIrIman           = 0x00u;
constexpr UINT32 kXhciIrImod           = 0x04u;
constexpr UINT32 kXhciIrErstsz         = 0x08u;
constexpr UINT32 kXhciIrErstba         = 0x10u;
constexpr UINT32 kXhciIrErdp           = 0x18u;
constexpr UINT32 kXhciImanIp           = BIT(0);
constexpr UINT32 kXhciImanIe           = BIT(1);
constexpr UINT32 kXhciErdpEhb          = BIT(3);

constexpr UINT32 kXhciTrbNormal        = 1u;
constexpr UINT32 kXhciTrbLink          = 6u;
constexpr UINT32 kXhciTrbNoopCmd       = 23u;
constexpr UINT32 kXhciTrbTransferEvent = 32u;
constexpr UINT32 kXhciTrbCmdCompletion = 33u;
constexpr UINT32 kXhciTrbPortStatus    = 34u;
constexpr UINT32 kXhciTrbHostEvent     = 37u;
constexpr UINT32 kXhciTrbCycle         = BIT(0);
constexpr UINT32 kXhciTrbToggle        = BIT(1);
constexpr UINT32 kXhciTrbIoc           = BIT(5);
constexpr UINT32 kXhciTrbTypeShift     = 10u;

constexpr UINT32 kXhciCcSuccess        = 1u;
constexpr UINT32 kXhciCcTrbError       = 5u;

constexpr UINT32 kXhciCrcrRcs          = BIT(0);
constexpr UINT32 kXhciCrcrCrr          = BIT(3);

/* DMA arena layout (16 KiB, page aligned). */
constexpr UINT32 kXhciArenaBytes       = 0x4000u;
constexpr UINT32 kXhciDcbaaOff          = 0x0000u;
constexpr UINT32 kXhciDcbaaBytes        = 0x1000u;
constexpr UINT32 kXhciCmdRingOff        = 0x1000u;
constexpr UINT32 kXhciCmdRingBytes      = 0x0400u; /* 64 TRBs, last one is the Link TRB */
constexpr UINT32 kXhciCmdTrbs           = 64u;
constexpr UINT32 kXhciEventRingOff      = 0x2000u;
constexpr UINT32 kXhciEventRingBytes    = 0x1000u; /* 256 events */
constexpr UINT32 kXhciEventTrbs         = 256u;
constexpr UINT32 kXhciErstOff           = 0x3000u;
constexpr UINT32 kXhciErstBytes         = 16u;
constexpr UINT32 kXhciMaxSlotsUsable    = 64u; /* DCBAA page holds up to 512 entries */

struct XhciPortInfo {
    UINT32 portsc;
    BOOL ccs;
    BOOL ped;
    BOOL pp;
    UINT32 pls;
    UINT32 speed;
};

struct UsbXhciHost {
    QcomRegIo io;
    UsbDmaArena dma;
    BOOL bound;
    BOOL capsValid;
    BOOL halted;
    BOOL running;
    BOOL resetDone;
    BOOL ringsReady;
    BOOL noopDone;
    UINT32 caplength;
    UINT32 dboff;
    UINT32 rtsoff;
    UINT32 opBase;
    UINT32 dbBase;
    UINT32 rtBase;
    UINT32 maxPorts;     /* as reported (clamped storage to USB_MAX_PORTS_HOST) */
    UINT32 maxSlots;     /* capped at kXhciMaxSlotsUsable */
    UINT32 maxSlotsReported;
    UINT32 scratchpads;
    UINT32 erstMax;
    BOOL   ac64;
    UINT32 cmdIndex;
    UINT32 cmdCycle;
    UINT32 eventIndex;
    UINT32 eventCycle;
    UINT32 noopCount;
    UINT32 eventCount;
    UINT32 portMargin;
};

/* Fill `h` from the 16 KiB arena + DWC3 window.  Validates the arena lies in the identity
 * window and is page aligned. */
BOOL usbXhciBind(UsbXhciHost *h, const QcomRegIo *io, const UsbDmaArena *arena,
                 const CHAR8 **outError);
BOOL usbXhciReadCapabilities(UsbXhciHost *h, const CHAR8 **outError);
BOOL usbXhciHalt(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError);
BOOL usbXhciResetController(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError);
BOOL usbXhciSetupRings(UsbXhciHost *h, const CHAR8 **outError);
BOOL usbXhciStart(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError);
BOOL usbXhciNoop(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError);
BOOL usbXhciInspectPorts(UsbXhciHost *h, XhciPortInfo *ports, UINT32 maxPorts, UINT32 *outCount,
                         const CHAR8 **outError);
BOOL usbXhciResetPort(UsbXhciHost *h, UINT32 portIndex, UINT32 timeoutUs, XhciPortInfo *outPort,
                      const CHAR8 **outError);
BOOL usbXhciStop(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError);

/* Apple DMA readback gate.  CRCR is recorded for diagnostics and is NEVER a failure. */
struct UsbAppleDmaReadback {
    UINT64 dcbaap;
    UINT64 crcr;
    UINT64 erstba;
    UINT64 erdp;
    BOOL dcbaapOk;
    BOOL erstbaOk;
    BOOL erdpOk;
    BOOL crcrZero;
    BOOL crcrStatusOnly;
    BOOL ok;
    const CHAR8 *error;
};

BOOL usbXhciAppleDmaReadback(UsbXhciHost *h, UsbAppleDmaReadback *out, const CHAR8 **outError);

/* ============================================================================================
 * DWC3 -> xHCI host role switch
 * ============================================================================================ */

struct UsbHostSwitchHooks {
    VOID *ctx;
    /* Re-read USB30 GDSC + master/sleep/mock-UTMI/AXI branches; TRUE only when all are on. */
    BOOL (*glueClocked)(VOID *ctx);
    /* PHY GDSC + phy aux / com aux / pipe clocks on. */
    BOOL (*phyReady)(VOID *ctx);
    /* EE0-gated SPMI write of FORCE_EN_5/FORCE_VAL_5 bit 6; FALSE when the owner is not EE0. */
    BOOL (*forceRepeater19m2)(VOID *ctx, BOOL force);
    /* Device halt: DCTL.RUN_STOP=0 and DSTS.DEVCTRLHLT observed. */
    BOOL (*gadgetQuiesce)(VOID *ctx);
};

struct UsbRoleSwitchResult {
    BOOL ok;
    const CHAR8 *error;
    BOOL glueChecked;
    BOOL glueOk;
    BOOL phyOk;
    BOOL qmpOk;
    BOOL repeaterOk;
    BOOL quiesced;
    BOOL muxOk;
    BOOL gctlOk;
    BOOL curmodOk;
    UINT32 gctlBefore;
    UINT32 gctlAfter;
    UINT32 gstsAfter;
    UINT32 stores;
};

/* GCTL.PRTCAPDIR/QSCRATCH mux to host, QMP combo PHY orientation, eUSB2 19.2 MHz force.
 * Every store is gated on the glue clocks being on; a refused repeater write fails closed
 * before GCTL is touched. */
BOOL usbRoleSwitchToHost(QcomRegIo *dwc3, QcomRegIo *qmp, const UsbHostSwitchHooks *hooks,
                         UsbcOrientation orientation, UINT32 timeoutUs, UINT32 pollUs,
                         UsbRoleSwitchResult *out);
/* GCTL.PRTCAPDIR back to device (QSCRATCH mux restored, repeater 19.2 MHz force released).
 * Returns FALSE when any confirmation (role poll or repeater write) fails. */
BOOL usbRoleSwitchToDevice(QcomRegIo *dwc3, const UsbHostSwitchHooks *hooks, UINT32 timeoutUs,
                           UINT32 pollUs, UsbRoleSwitchResult *out);

/* ============================================================================================
 * Bounded controller loan
 * ============================================================================================ */

struct UsbLoanInputs {
    BOOL observerFresh;      /* an observer snapshot is present and fresh */
    BOOL connected;
    UsbcRole role;           /* role this tablet should take (HOST eligible for a loan) */
    BOOL altModeActive;      /* DisplayPort alt mode: controller is not ours */
    UINT32 snapshotGeneration;
    BOOL portEventRoleLost;  /* a newer port event dropped the host role / mux */
    UINT64 nowUs;
};

struct UsbLoanMachine {
    UINT32 mode;             /* FEATURE_PARAM_USB_MODE: 0 device, 1 host, 2 drd */
    BOOL handoffAllowed;     /* FEATURE_PARAM_USB_HANDOFF */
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
};

#define USB_LOAN_DEFAULT_BUDGET_MS ((UINT32)60000u)
#define USB_LOAN_MAX_BUDGET_MS     ((UINT32)3600000u)

VOID usbLoanReset(UsbLoanMachine *m, UINT32 mode, BOOL handoffAllowed);
BOOL usbLoanCanBeginHost(const UsbLoanMachine *m, const UsbLoanInputs *in);
VOID usbLoanBeginHost(UsbLoanMachine *m, UINT64 nowUs, UINT32 budgetMs); /* only from DEVICE */
/* Give a loan back without pinning: only for a host attempt that never quiesced or
 * switched the controller (nothing to confirm). */
VOID usbLoanAbortHost(UsbLoanMachine *m);
VOID usbLoanStartTeardown(UsbLoanMachine *m, UsbLoanEndReason reason);
UsbLoanEndReason usbLoanEvaluate(UsbLoanMachine *m, const UsbLoanInputs *in);
UsbTeardownStep usbLoanTeardownNext(const UsbLoanMachine *m);
BOOL usbLoanTeardownStepDone(UsbLoanMachine *m, UsbTeardownStep step, BOOL confirmed);
BOOL usbLoanHostActive(const UsbLoanMachine *m);
BOOL usbLoanIsPinned(const UsbLoanMachine *m);
const CHAR8 *usbLoanStateName(UsbLoanState state);
const CHAR8 *usbLoanEndReasonName(UsbLoanEndReason reason);
const CHAR8 *usbTeardownStepName(UsbTeardownStep step);

} /* namespace usb */

#endif /* USB_XHCI_HOST_H */
