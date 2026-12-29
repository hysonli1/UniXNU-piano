/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbDriver.cpp — L3 USB0 controller: stage ladder, read-only survey, Stage 2 device
 * bring-up via L1 QcomUsbHw, and the Stage 3 dual-role / bounded-loan integration.
 *
 * Zero heap, zero static constructors (all state is zero-initialized .bss), zero libc.
 */
#include "types.h"
#include "UsbDriver.h"
#include "UsbDwc3Device.h"
#include "UsbXhciHost.h"
#include "usb/QcomUsbHw.h"
#include "smmu/QcomAppsSmmu.h"
#include "arbiter/QcomBusArbiter.h"
#include "spmi/QcomSpmiV7.h"
#include "clk/QcomClk.h"
#include "TimeContract.h"

using namespace usb;

namespace {

constexpr UINT32 kUsbTimeoutUs = 200000u;   /* 200 ms */
constexpr UINT32 kUsbPollUs = 100u;
constexpr UINT32 kUsbEp0TimeoutUs = 500000u;
constexpr UINT64 kUsbSnapshotMaxAgeUs = 2000000ULL;
constexpr UINT32 kUsbDevEventRingBytes = 0x1000u;

VOID UsbZero(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    while (bytes > 0u) {
        *p++ = 0u;
        --bytes;
    }
}

struct UsbRegCtx {
    const UsbOps *ops;
    UINT32 window;
    UINT32 bias;
};

struct UsbReg {
    QcomRegIo io;
    UsbRegCtx ctx;
};

struct DriverState {
    BOOL initialized;
    const UsbOps *ops;
    DriverStage stage;
    UINT32 mode;
    BOOL handoffAllowed;
    UINT64 nowUs;
    UINT32 pollCount;
    UsbReg regs[USB_WIN_COUNT];
    UsbReg tcsrBiased;
    QcomSpmiIo spmi;
    UsbSurvey survey;
    UsbDwc3Ep0 ep0;
    UsbDwc3Watchdog watchdog;
    UINT64 lastActivityUs;
    UINT64 lastEventUs;
    /* SMMU SID 0x40 guard */
    BOOL smmuChecked;
    BOOL smmuOk;
    BOOL smmuClaimed;
    BOOL smmuOverlap;
    BOOL smmuFirmwareBank;
    UINT32 smmuOverlapSlot;
    UINT32 smmuActiveBank;
    UINT32 smmuNumSmr;
    UINT32 smmuNumCb;
    UINT32 smmuTablePages;
    UINT32 smmuFreeBanks;
    const CHAR8 *smmuError;
    /* Stage 2 device */
    BOOL deviceAttempted;
    BOOL deviceReady;
    BOOL deviceHwRunning;
    BOOL deviceDmaReady;
    const CHAR8 *deviceError;
    UsbIdleTier deviceIdleTier;
    UINT32 deviceIdleMs;
    UINT32 txFifoFifos;
    const CHAR8 *txFifoError;
    /* Stage 3 host */
    BOOL hostAttempted;
    BOOL hostReady;
    BOOL hostFailed;
    const CHAR8 *hostError;
    UsbXhciHost host;
    UsbRoleSwitchResult lastSwitch;
    UsbAppleDmaReadback apple;
    BOOL haveApple;
    XhciPortInfo ports[USB_MAX_PORTS_HOST];
    UINT32 portCount;
    /* loan + L2.5 witnesses */
    UsbLoanMachine loan;
    UsbcRole actualRole;
    BOOL haveSnapshot;
    UsbcConnectorSnapshot snapshot;
    UINT64 snapshotAtUs;
    BOOL havePortEvent;
    UsbcPortEvent portEvent;
    BOOL manualLease;
    BOOL observerLost;
};

const UsbOps *gOps;
BOOL gOpsBound;
DriverState gState;

UINT32 RegRd(VOID *ctx, UINT32 offset)
{
    const UsbRegCtx *r = (const UsbRegCtx *)ctx;
    return r->ops->rd32(r->ops->ctx, r->window, offset + r->bias);
}

VOID RegWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    const UsbRegCtx *r = (const UsbRegCtx *)ctx;
    r->ops->wr32(r->ops->ctx, r->window, offset + r->bias, value);
}

VOID RegDelay(VOID *ctx, UINT32 microseconds)
{
    const UsbRegCtx *r = (const UsbRegCtx *)ctx;
    if (r->ops->udelay != 0) {
        r->ops->udelay(r->ops->ctx, microseconds);
    }
}

VOID SetupRegs(const UsbOps *ops)
{
    UINT32 i;

    for (i = 0u; i < USB_WIN_COUNT; ++i) {
        UsbReg *r = &gState.regs[i];
        UsbZero(r, sizeof(*r));
        r->ctx.ops = ops;
        r->ctx.window = i;
        r->ctx.bias = 0u;
        r->io.ctx = &r->ctx;
        r->io.rd32 = RegRd;
        r->io.wr32 = RegWr;
        r->io.udelay = (ops->udelay != 0) ? RegDelay : 0;
    }
    /* TCSRCC base is +8 inside the page-aligned 0x0F204000 window: the L1 clock helper
     * (offsets 0x2000/0x3000) gets this biased view; raw survey reads use 0x2008/0x3008. */
    UsbZero(&gState.tcsrBiased, sizeof(gState.tcsrBiased));
    gState.tcsrBiased.ctx.ops = ops;
    gState.tcsrBiased.ctx.window = USB_WIN_TCSR;
    gState.tcsrBiased.ctx.bias = USB_TCSRCC_BIAS;
    gState.tcsrBiased.io.ctx = &gState.tcsrBiased.ctx;
    gState.tcsrBiased.io.rd32 = RegRd;
    gState.tcsrBiased.io.wr32 = RegWr;
    gState.tcsrBiased.io.udelay = (ops->udelay != 0) ? RegDelay : 0;

    UsbZero(&gState.spmi, sizeof(gState.spmi));
    gState.spmi.ctx = &gState;
    gState.spmi.rd32 = 0;
    gState.spmi.wr32 = 0;
    gState.spmi.udelay = 0;
}

/* SPMI window bridge: QcomSpmiIo(bus, window) -> UsbOps(window index). */
UINT32 SpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
VOID SpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value);
VOID SpmiDelay(VOID *ctx, UINT32 microseconds);

UINT32 SpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    DriverState *s = (DriverState *)ctx;
    UINT32 win;

    if (bus != 0u || s == 0 || s->regs[0].ctx.ops == 0) {
        return 0u;
    }
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        win = USB_WIN_SPMI_CORE;
        break;
    case QCOM_SPMI_WIN_CNFG:
        win = USB_WIN_SPMI_CNFG;
        break;
    case QCOM_SPMI_WIN_CHNLS:
        win = USB_WIN_SPMI_CHNLS;
        break;
    case QCOM_SPMI_WIN_OBSRVR:
        win = USB_WIN_SPMI_OBS;
        break;
    default:
        return 0u;
    }
    return s->regs[0].ctx.ops->rd32(s->regs[0].ctx.ops->ctx, win, offset);
}

VOID SpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    DriverState *s = (DriverState *)ctx;
    UINT32 win;

    if (bus != 0u || s == 0 || s->regs[0].ctx.ops == 0) {
        return;
    }
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        win = USB_WIN_SPMI_CORE;
        break;
    case QCOM_SPMI_WIN_CNFG:
        win = USB_WIN_SPMI_CNFG;
        break;
    case QCOM_SPMI_WIN_CHNLS:
        win = USB_WIN_SPMI_CHNLS;
        break;
    case QCOM_SPMI_WIN_OBSRVR:
        win = USB_WIN_SPMI_OBS;
        break;
    default:
        return;
    }
    s->regs[0].ctx.ops->wr32(s->regs[0].ctx.ops->ctx, win, offset, value);
}

VOID SpmiDelay(VOID *ctx, UINT32 microseconds)
{
    DriverState *s = (DriverState *)ctx;
    if (s != 0 && s->regs[0].ctx.ops != 0 && s->regs[0].ctx.ops->udelay != 0) {
        s->regs[0].ctx.ops->udelay(s->regs[0].ctx.ops->ctx, microseconds);
    }
}

UINT32 RegRead(const DriverState *s, UINT32 window, UINT32 offset)
{
    return s->regs[window].ctx.ops->rd32(s->regs[window].ctx.ops->ctx, window, offset);
}

BOOL PollReg(const QcomRegIo *io, UINT32 offset, UINT32 mask, UINT32 want, UINT32 timeoutUs,
             UINT32 pollUs)
{
    UINT32 count;
    UINT32 i;

    if (io == 0 || io->rd32 == 0) {
        return FALSE;
    }
    if (pollUs == 0u) {
        pollUs = 100u;
    }
    count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    for (i = 0u; i < count; ++i) {
        if ((io->rd32(io->ctx, offset) & mask) == want) {
            return TRUE;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return FALSE;
}

/* ============================================================================================
 * Read-only Stage 1 survey
 * ============================================================================================ */

VOID RunSpmiSurvey(DriverState *s, UsbSurvey *v)
{
    QcomBusArbiter *arb = qcomBusArbiterGlobal();
    UsbSpmiSurvey *p = &v->spmi;
    QcomSpmiArbiter info;
    QcomSpmiApid apid;
    UINT32 status = 0u;
    UINT32 pmihPresent = 0u;
    UINT16 bestChargerAddr = 0u;
    UINT8 bestSubtype = 0u;
    BOOL haveCharger = FALSE;
    UINT16 typecPpid = 0u;

    if (arb == 0) {
        return;
    }
    UsbZero(&info, sizeof(info));
    if (qcomSpmiProbe(&s->spmi, 0u, &info) != QCOM_OK) {
        return;
    }
    p->probed = TRUE;
    p->v7 = info.v7;
    p->version = info.version;
    p->apidCount = info.count;

    if (qcomArbiterLockAcquire(&arb->spmiLock, USB_SPMI_OWNER_TAG, 0, 0, 0, 0u, 0u) !=
        QCOM_OK) {
        return; /* someone else owns the bus: fail closed, no observer command */
    }

    UsbZero(&apid, sizeof(apid));
    if (qcomSpmiFindPpid(&s->spmi, 0u, USB_PPID_REPEATER, &apid) == QCOM_OK &&
        apid.found != (BOOL)0) {
        p->repeaterFound = TRUE;
        p->repeaterApid = (UINT16)apid.apid;
        p->repeaterOwner = apid.owner;
        p->repeaterOwnerEe0 = (apid.owner == QCOM_SPMI_EE_AP) ? TRUE : FALSE;
    }

    UsbZero(&apid, sizeof(apid));
    if (qcomSpmiFindPpid(&s->spmi, 0u, USB_PPID_PMIH_REVID, &apid) == QCOM_OK &&
        apid.found != (BOOL)0) {
        UINT8 rev[2] = { 0u, 0u };
        if (qcomSpmiRead(&s->spmi, 0u, apid.apid, 0x04u, rev, 2u, &status) == QCOM_OK &&
            rev[0] == USB_PMIH_TYPE_REVID &&
            (rev[1] == USB_PMIH_MODEL_A || rev[1] == USB_PMIH_MODEL_B)) {
            pmihPresent = 1u;
        }
    }

    if (pmihPresent != 0u) {
        UINT32 i;
        UINT32 n = info.count;
        if (n > QCOM_SPMI_MAX_APIDS) {
            n = QCOM_SPMI_MAX_APIDS;
        }
        for (i = 0u; i < n; ++i) {
            const UINT32 map = RegRead(s, USB_WIN_SPMI_CORE,
                                       QCOM_SPMI_APID_MAP_OFF + 4u * i);
            const UINT16 ppid =
                (UINT16)((map >> QCOM_SPMI_PPID_SHIFT) & QCOM_SPMI_PPID_MASK);
            UINT16 addr;
            UINT8 kind[2];
            BOOL subtypeOk;

            if ((ppid >> 8) != USB_PMIH_SID) {
                continue;
            }
            addr = (UINT16)((ppid & 0xFFu) << 8);
            if (haveCharger != (BOOL)0 && addr >= bestChargerAddr) {
                continue;
            }
            kind[0] = 0u;
            kind[1] = 0u;
            if (qcomSpmiRead(&s->spmi, 0u, i, 0x04u, kind, 2u, &status) != QCOM_OK) {
                continue;
            }
            if (kind[0] != USB_PMIH_TYPE_CHARGER) {
                continue;
            }
            subtypeOk = (kind[1] == 0x7Fu || kind[1] == 0xA8u ||
                         (kind[1] >= 0xBAu && kind[1] <= 0xC4u))
                            ? TRUE
                            : FALSE;
            if (subtypeOk == (BOOL)0) {
                continue;
            }
            bestChargerAddr = addr;
            bestSubtype = kind[1];
            haveCharger = TRUE;
        }
        if (haveCharger != (BOOL)0) {
            UINT16 typecAddr = (UINT16)(bestChargerAddr + USB_PMIH_CHARGER_BLOCK +
                                        ((bestSubtype >= 0xBAu && bestSubtype <= 0xC4u)
                                             ? USB_PMIH_CHARGER_SHIFT_B
                                             : 0u));
            typecPpid = (UINT16)(((UINT16)USB_PMIH_SID << 8) | (typecAddr >> 8));
            v->typec.typecPpid = typecPpid;
            v->typec.pmicPresent = TRUE;
        }
    }
    (VOID)qcomArbiterLockRelease(&arb->spmiLock, USB_SPMI_OWNER_TAG);

    /* Observer (stable) reads through QcomBusArbiter with the USB owner tag. */
    {
        UINT8 value = 0u;
        if (qcomArbiterSpmiReadStable(arb, &s->spmi, 0u, USB_PPID_REPEATER,
                                      USB_REPEATER_REG_STATUS, &value, 1u,
                                      USB_SPMI_RETRIES, &status,
                                      USB_SPMI_OWNER_TAG, 0, 0, 0u, 0u) == QCOM_OK) {
            p->repeaterStatusRead = TRUE;
            p->repeaterStatus = value;
            p->repeaterReady = ((value & USB_REPEATER_READY) != 0u) ? TRUE : FALSE;
            p->observerReads++;
            p->observerArbiterOk = TRUE;
        }
        value = 0u;
        if (qcomArbiterSpmiReadStable(arb, &s->spmi, 0u, USB_PPID_REPEATER,
                                      USB_REPEATER_REG_ENABLE, &value, 1u,
                                      USB_SPMI_RETRIES, &status,
                                      USB_SPMI_OWNER_TAG, 0, 0, 0u, 0u) == QCOM_OK) {
            p->repeaterEnableRead = TRUE;
            p->repeaterEnable = value;
            p->repeaterEnabled = ((value & USB_REPEATER_ENABLED) != 0u) ? TRUE : FALSE;
            p->observerReads++;
            p->observerArbiterOk = TRUE;
        }
    }
    if (typecPpid != 0u) {
        UINT8 tc[USB_TYPEC_STATUS_BYTES] = { 0u };
        if (qcomArbiterSpmiReadStable(arb, &s->spmi, 0u, typecPpid,
                                      USB_TYPEC_REG_STATUS, tc,
                                      USB_TYPEC_STATUS_BYTES, USB_SPMI_RETRIES,
                                      &status, USB_SPMI_OWNER_TAG, 0, 0, 0u,
                                      0u) == QCOM_OK) {
            UsbTypecSurvey *t = &v->typec;
            t->typecValid = TRUE;
            t->snkStatus = tc[0];
            t->srcStatus = tc[2];
            t->smState = tc[3];
            t->smStatus = tc[4];
            t->misc = tc[5];
            t->legacy = tc[5];
            t->attached = ((tc[5] & USB_TYPEC_MISC_ATTACHED) != 0u) ? TRUE : FALSE;
            t->sourceMode = ((tc[5] & USB_TYPEC_MISC_SOURCE) != 0u) ? TRUE : FALSE;
            t->cc2 = ((tc[5] & USB_TYPEC_MISC_CC2) != 0u) ? TRUE : FALSE;
            t->snkSeen = ((tc[0] & 0x0Eu) != 0u) ? TRUE : FALSE;
            t->srcSeen = ((tc[2] & 0x0Cu) != 0u) ? TRUE : FALSE;
            p->observerReads++;
            p->observerArbiterOk = TRUE;
        }
    }
}

VOID ComputeOrientationAndRole(UsbSurvey *v)
{
    BOOL haveWitness = FALSE;
    UsbcOrientation orient = USBC_ORIENT_UNKNOWN;
    BOOL conflict = FALSE;
    const UsbTypecSurvey *t = &v->typec;

    if (t->typecValid != (BOOL)0 && t->attached == (BOOL)0) {
        /* A cable has to be attached before orientation means anything. */
        v->orientation = USBC_ORIENT_UNKNOWN;
        v->orientationKnown = FALSE;
        v->orientationConflict = FALSE;
    } else {
        if (t->typecValid != (BOOL)0 && t->attached != (BOOL)0) {
            orient = (t->cc2 != (BOOL)0) ? USBC_ORIENT_REVERSE : USBC_ORIENT_NORMAL;
            haveWitness = TRUE;
        }
        if (v->orientationGpio.readOk != (BOOL)0) {
            const UsbcOrientation g = (v->orientationGpio.level != (BOOL)0)
                                          ? USBC_ORIENT_REVERSE
                                          : USBC_ORIENT_NORMAL;
            if (haveWitness != (BOOL)0 && g != orient) {
                conflict = TRUE;
            } else if (haveWitness == (BOOL)0) {
                orient = g;
                haveWitness = TRUE;
            }
        }
        v->orientationConflict = conflict;
        v->orientationKnown = (haveWitness != (BOOL)0 && conflict == (BOOL)0) ? TRUE : FALSE;
        v->orientation = (haveWitness != (BOOL)0 && conflict == (BOOL)0)
                             ? orient
                             : USBC_ORIENT_UNKNOWN;
    }

    v->proposedRoleKnown = t->typecValid;
    if (t->typecValid != (BOOL)0) {
        if (t->attached == (BOOL)0) {
            v->proposedRole = USBC_ROLE_NONE;
        } else {
            v->proposedRole = (t->sourceMode != (BOOL)0) ? USBC_ROLE_HOST : USBC_ROLE_DEVICE;
        }
    } else {
        v->proposedRole = USBC_ROLE_NONE;
    }
}

VOID RunSurvey(DriverState *s)
{
    UsbSurvey *v = &s->survey;
    const UINT32 runCount = v->runCount + 1u;
    UsbGccSurvey *g = &v->gcc;
    BOOL capGate;
    BOOL typecGate;

    UsbZero(v, sizeof(*v));
    v->runCount = runCount;

    /* GCC: USB30 GDSC, branch clocks, USB3 PHY GDSC. */
    g->usb30Gdsc = RegRead(s, USB_WIN_GCC, USB_GCC_USB30_GDSC);
    g->usb30GdscOn = usbGdscOn(g->usb30Gdsc);
    g->masterClk = RegRead(s, USB_WIN_GCC, USB_GCC_MASTER_CLK);
    g->masterClkRunning = usbBranchRunning(g->masterClk);
    g->sleepClk = RegRead(s, USB_WIN_GCC, USB_GCC_SLEEP_CLK);
    g->sleepClkRunning = usbBranchRunning(g->sleepClk);
    g->mockUtmiClk = RegRead(s, USB_WIN_GCC, USB_GCC_MOCK_UTMI_CLK);
    g->mockUtmiRunning = usbBranchRunning(g->mockUtmiClk);
    g->phyAuxClk = RegRead(s, USB_WIN_GCC, USB_GCC_PHY_AUX_CLK);
    g->phyAuxRunning = usbBranchRunning(g->phyAuxClk);
    g->phyComAuxClk = RegRead(s, USB_WIN_GCC, USB_GCC_PHY_COM_AUX_CLK);
    g->phyComAuxRunning = usbBranchRunning(g->phyComAuxClk);
    g->phyPipeClk = RegRead(s, USB_WIN_GCC, USB_GCC_PHY_PIPE_CLK);
    g->phyPipeRunning = usbBranchRunning(g->phyPipeClk);
    g->cfgNocAxiClk = RegRead(s, USB_WIN_GCC, USB_GCC_CFG_NOC_AXI_CLK);
    g->cfgNocRunning = usbBranchRunning(g->cfgNocAxiClk);
    g->aggreAxiClk = RegRead(s, USB_WIN_GCC, USB_GCC_AGGRE_AXI_CLK);
    g->aggreAxiRunning = usbBranchRunning(g->aggreAxiClk);
    g->phyGdsc = RegRead(s, USB_WIN_GCC, USB_GCC_PHY_GDSC);
    g->phyGdscOn = usbGdscOn(g->phyGdsc);

    /* TCSR clock references at the page-aligned window's exact offsets (+0x2008/+0x3008). */
    v->tcsr.usb2Clkref = RegRead(s, USB_WIN_TCSR, USB_TCSR_USB2_CLKREF_OFF);
    v->tcsr.usb2ClkrefOn = ((v->tcsr.usb2Clkref & 1u) != 0u) ? TRUE : FALSE;
    v->tcsr.usb3Clkref = RegRead(s, USB_WIN_TCSR, USB_TCSR_USB3_CLKREF_OFF);
    v->tcsr.usb3ClkrefOn = ((v->tcsr.usb3Clkref & 1u) != 0u) ? TRUE : FALSE;

    /* DWC3 core (L1 probe helper reads GSNPSID). */
    {
        UsbCoreSurvey *c = &v->core;
        UINT32 id = 0u;
        BOOL known = FALSE;
        const INT32 rc = qcomUsbDwc3Probe(&s->regs[USB_WIN_DWC3].io, &id, &known);
        c->probeOk = (rc == QCOM_OK) ? TRUE : FALSE;
        c->known = known;
        c->gsnpsid = id;
        c->gctl = RegRead(s, USB_WIN_DWC3, USB_DWC3_GCTL);
        c->gsts = RegRead(s, USB_WIN_DWC3, USB_DWC3_GSTS);
        c->dctl = RegRead(s, USB_WIN_DWC3, USB_DWC3_DCTL);
        c->dsts = RegRead(s, USB_WIN_DWC3, USB_DWC3_DSTS);
        c->gusb2phycfg0 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GUSB2PHYCFG0);
        c->gusb3pipectl0 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GUSB3PIPECTL0);
        c->qscratchGeneral = RegRead(s, USB_WIN_DWC3,
                                     USB_DWC3_QSCRATCH_GENERAL_CFG);
        c->qscratchHs = RegRead(s, USB_WIN_DWC3, USB_DWC3_QSCRATCH_HS_PHY_CTRL);
        c->qscratchSs = RegRead(s, USB_WIN_DWC3, USB_DWC3_QSCRATCH_SS_PHY_CTRL);
        c->ghwarams0 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GHWPARAMS0);
        c->ghwarams1 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GHWPARAMS1);
        c->ghwarams6 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GHWPARAMS6);
        c->ghwarams7 = RegRead(s, USB_WIN_DWC3, USB_DWC3_GHWPARAMS7);
        c->gversion = RegRead(s, USB_WIN_DWC3, USB_DWC3_GVERSION);
        c->prtcapdir = usbDwc3Role(c->gctl);
        s->actualRole = (c->prtcapdir == USB_DWC3_ROLE_HOST ||
                         c->prtcapdir == USB_DWC3_ROLE_OTG)
                            ? USBC_ROLE_HOST
                            : ((c->prtcapdir == USB_DWC3_ROLE_DEVICE) ? USBC_ROLE_DEVICE
                                                                           : USBC_ROLE_NONE);
        c->curmod = c->gsts & USB_DWC3_GSTS_CURMOD_MASK;
        c->linkState = usbDwc3LinkState(c->dsts);
        c->connectSpeed = c->dsts & USB_DWC3_DSTS_CONNECTSPD_MASK;
    }

    /* xHCI capability registers: only when USB30 GDSC PWR_ON and master clock running. */
    capGate = (g->usb30GdscOn != (BOOL)0 && g->masterClkRunning != (BOOL)0) ? TRUE : FALSE;
    if (capGate != (BOOL)0) {
        UsbXhciSurvey *x = &v->xhci;
        x->caplength = RegRead(s, USB_WIN_DWC3, 0x00u) & 0xFFu;
        x->hcsparams1 = RegRead(s, USB_WIN_DWC3, 0x04u);
        x->hcsparams2 = RegRead(s, USB_WIN_DWC3, 0x08u);
        x->hcsparams3 = RegRead(s, USB_WIN_DWC3, 0x0Cu);
        x->hccparams1 = RegRead(s, USB_WIN_DWC3, 0x10u);
        x->dboff = RegRead(s, USB_WIN_DWC3, 0x14u);
        x->rtsoff = RegRead(s, USB_WIN_DWC3, 0x18u);
        x->hccparams2 = RegRead(s, USB_WIN_DWC3, 0x1Cu);
        x->maxPorts = (x->hcsparams1 >> 24) & 0xFFu;
        x->maxSlots = x->hcsparams1 & 0xFFu;
        x->scratchpads = ((x->hcsparams2 >> 27) & 0x1Fu) |
                         (((x->hcsparams2 >> 21) & 0x1Fu) << 5);
        x->capRead = TRUE;
        x->opOffset = x->caplength;
        x->rtOffset = x->rtsoff & ~0x1Fu;
        if (x->caplength >= 0x20u && x->caplength <= 0x100u &&
            (x->caplength & 3u) == 0u && usbDwc3HostOrOtg(v->core.gctl) != (BOOL)0) {
            UINT32 i;
            UINT32 ports = x->maxPorts;
            if (ports > USB_MAX_PORTS_SURVEY) {
                ports = USB_MAX_PORTS_SURVEY;
            }
            x->usbcmd = RegRead(s, USB_WIN_DWC3, x->opOffset + 0x00u);
            x->usbsts = RegRead(s, USB_WIN_DWC3, x->opOffset + 0x04u);
            x->pagesize = RegRead(s, USB_WIN_DWC3, x->opOffset + 0x08u);
            x->config = RegRead(s, USB_WIN_DWC3, x->opOffset + 0x38u);
            for (i = 0u; i < ports; ++i) {
                x->portsc[i] = RegRead(s, USB_WIN_DWC3,
                                       x->opOffset + 0x400u + i * 0x10u);
            }
            x->portCount = ports;
            x->opRead = TRUE;
        }
    }

    /* QMP DP_COM/PCS: only when PHY GDSC PWR_ON and the aux/com-aux clocks are on. */
    typecGate = (g->phyGdscOn != (BOOL)0 && g->phyAuxRunning != (BOOL)0 &&
                 g->phyComAuxRunning != (BOOL)0)
                    ? TRUE
                    : FALSE;
    if (typecGate != (BOOL)0) {
        UsbQmpSurvey *q = &v->qmp;
        q->comMode = RegRead(s, USB_WIN_QMP, USB_QMP_COM_MODE);
        q->comSwReset = RegRead(s, USB_WIN_QMP, USB_QMP_COM_SW_RESET);
        q->comPowerDown = RegRead(s, USB_WIN_QMP, USB_QMP_COM_POWER_DOWN);
        q->comTypec = RegRead(s, USB_WIN_QMP, USB_QMP_COM_TYPEC);
        q->comResetOverride = RegRead(s, USB_WIN_QMP,
                                      USB_QMP_COM_RESET_OVERRIDE);
        q->dpPowerDown = RegRead(s, USB_WIN_QMP, USB_QMP_DP_POWER_DOWN);
        q->dpPhyMode = RegRead(s, USB_WIN_QMP, USB_QMP_DP_PHY_MODE);
        q->pcsStatus1 = RegRead(s, USB_WIN_QMP,
                                USB_QMP_PCS_BASE + USB_QMP_PCS_STATUS1);
        q->pcsStart = RegRead(s, USB_WIN_QMP,
                              USB_QMP_PCS_BASE + USB_QMP_PCS_START);
        q->pcsPowerDown = RegRead(s, USB_WIN_QMP,
                                  USB_QMP_PCS_BASE + USB_QMP_PCS_POWER_DOWN);
        q->pcsPhyStatusBusy = ((q->pcsStatus1 & USB_QMP_PCS_PHYSTATUS) != 0u)
                                  ? TRUE
                                  : FALSE;
        q->read = TRUE;
    }

    /* TLMM GPIO 61 (reserved GPIO guard first). */
    (VOID)usb_read_gpio(USB_ORIENTATION_GPIO, &v->orientationGpio);

    /* PMIC Type-C + PMIH0108 eUSB2 repeater through the SPMI observer. */
    RunSpmiSurvey(s, v);

    ComputeOrientationAndRole(v);

    v->probeOk = v->core.probeOk;
    v->valid = TRUE;
}

/* ============================================================================================
 * Stage 2: SMMU SID 0x40 guard + DWC3 device produce
 * ============================================================================================ */

BOOL RunSmmuGuard(DriverState *s)
{
    QcomAppsSmmu smmu;
    const QcomRegIo *io = &s->regs[USB_WIN_SMMU].io;
    UINT32 i;

    if (s->smmuChecked != (BOOL)0) {
        return s->smmuOk;
    }
    s->smmuChecked = TRUE;
    UsbZero(&smmu, sizeof(smmu));
    if (qcomAppsSmmuInit(&smmu, io) != QCOM_OK) {
        s->smmuError = "smmu-init";
        return FALSE;
    }
    s->smmuNumSmr = smmu.info.numSmr;
    s->smmuNumCb = smmu.info.numCb;
    s->smmuTablePages = smmu.info.tablePages;
    if (smmu.info.numSmr == 0u || smmu.info.numCb == 0u ||
        smmu.info.tablePages > QCOM_SMMU_MAX_TABLES_PAGES) {
        s->smmuError = "smmu-geometry";
        return FALSE;
    }

    for (i = 0u; i < smmu.info.numSmr && i < QCOM_SMMU_MAX_SMR; ++i) {
        const UINT32 smr = io->rd32(io->ctx, QCOM_SMMU_REG_SMR_BASE + 4u * i);
        if ((smr & QCOM_SMMU_SMR_VALID) == 0u) {
            continue;
        }
        {
            const UINT32 sid = smr & USB_SMMU_SID_MASK;
            const UINT32 mask =
                (smr >> QCOM_SMMU_SMR_MASK_SHIFT) & USB_SMMU_SID_MASK;
            if (((sid ^ USB_SMMU_SID) & ~mask & USB_SMMU_SID_MASK) == 0u) {
                s->smmuOverlap = TRUE;
                s->smmuOverlapSlot = i;
                s->smmuError = "smmu-overlap";
                return FALSE;
            }
        }
    }

    for (i = 0u; i < smmu.info.numCb && i < QCOM_SMMU_MAX_CB; ++i) {
        const UINT32 off = qcomAppsSmmuCbOffset(&smmu, i);
        const UINT32 sctlr = io->rd32(io->ctx, off + QCOM_SMMU_CB_SCTLR);
        if ((sctlr & 1u) != 0u) {
            s->smmuFirmwareBank = TRUE;
            s->smmuActiveBank = i;
            s->smmuError = "smmu-firmware-bank";
            return FALSE;
        }
        s->smmuFreeBanks++;
    }
    if (s->smmuFreeBanks == 0u) {
        s->smmuError = "smmu-no-free-bank";
        return FALSE;
    }
    s->smmuOk = TRUE;
    s->smmuClaimed = TRUE; /* single initializer for SID 0x40; cleared only by reset */
    return TRUE;
}

/* Core soft reset + QSCRATCH UTMI/PIPE defaults, then select the device role and wait for
 * GSTS.CURMOD to confirm it.  The L1 qcomUsbDwc3Init() owns the GCTL/GSTS/QSCRATCH
 * programming at the Synopsys offsets (GCTL 0xC110, GSTS 0xC118, GSNPSID 0xC120); its
 * failure is authoritative, so the caller fails closed with "core-reset". */
BOOL ResetDeviceCore(DriverState *s)
{
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;
    UINT32 gctl;

    if (qcomUsbDwc3Init(io, kUsbTimeoutUs, kUsbPollUs) != QCOM_OK) {
        return FALSE;
    }
    gctl = io->rd32(io->ctx, USB_DWC3_GCTL);
    io->wr32(io->ctx, USB_DWC3_GCTL,
             (gctl & ~USB_DWC3_GCTL_PRTCAP_MASK) |
             USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_DEVICE));
    return PollReg(io, USB_DWC3_GSTS, USB_DWC3_GSTS_CURMOD_MASK,
                   USB_DWC3_GSTS_CURMOD_DEVICE, kUsbTimeoutUs, kUsbPollUs);
}

VOID PrepareDeviceCore(DriverState *s)
{
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;
    UsbDmaArena arena;
    UINT32 v;

    /* SM8750 PHY quirks: disable USB2 suspend/LPM and USB3 suspend. */
    v = io->rd32(io->ctx, USB_DWC3_GUSB2PHYCFG0);
    io->wr32(io->ctx, USB_DWC3_GUSB2PHYCFG0,
             v & ~(USB_DWC3_GUSB2PHYCFG_SUSPHY |
                   USB_DWC3_GUSB2PHYCFG_ENBLSLPM));
    v = io->rd32(io->ctx, USB_DWC3_GUSB3PIPECTL0);
    io->wr32(io->ctx, USB_DWC3_GUSB3PIPECTL0,
             v & ~USB_DWC3_GUSB3PIPECTL_SUSPHY);

    /* Register the TX FIFO plan (diagnostic + future endpoint programming). */
    {
        UINT32 gsnps = io->rd32(io->ctx, USB_DWC3_GSNPSID);
        const UINT32 hw0 = io->rd32(io->ctx, USB_DWC3_GHWPARAMS0);
        const UINT32 hw1 = io->rd32(io->ctx, USB_DWC3_GHWPARAMS1);
        const UINT32 hw6 = io->rd32(io->ctx, USB_DWC3_GHWPARAMS6);
        const UINT32 hw7 = io->rd32(io->ctx, USB_DWC3_GHWPARAMS7);
        const BOOL dwc32 = (USB_DWC3_GSNPSID_IP(gsnps) == USB_DWC3_IP_DWC32)
                               ? TRUE
                               : FALSE;
        const BOOL dwc31 = (USB_DWC3_GSNPSID_IP(gsnps) == USB_DWC3_IP_DWC31)
                               ? TRUE
                               : FALSE;
        const UINT32 wordBytes = usbTxFifoWordBytes(hw0, hw6, dwc32);
        const UINT32 ram = usbTxFifoRamWords(hw1, hw6, hw7);
        const UINT32 fifo0 = io->rd32(io->ctx, USB_DWC3_GTXFIFOSIZ0);
        UINT8 packets[5] = { 0u, 1u, 8u, 1u, 8u }; /* notify p0, bulk p0, notify p1, bulk p1 */
        const UsbTxFifoPlan plan =
            usbPlanTxFifos(packets, 5u, fifo0, ram, wordBytes, dwc31);
        s->txFifoFifos = plan.fifos;
        s->txFifoError = plan.error;
    }

    /* Device mode DCFG (high speed, address 0): NUMP = 16 receive endpoints. */
    io->wr32(io->ctx, USB_DWC3_DCFG, (16u << 17));
    io->wr32(io->ctx, USB_DWC3_DEVTEN, 0u); /* polled; the SPI line stays quiet */

    /* Event ring + DCTL.RUN_STOP only when a DMA arena is bound. */
    if (s->ops != 0 && s->ops->getDmaArena != 0 &&
        s->ops->getDmaArena(s->ops->ctx, &arena) != (BOOL)0 && arena.cpu != 0 &&
        arena.bytes >= kUsbDevEventRingBytes && arena.phys != 0u) {
        UsbZero(arena.cpu, kUsbDevEventRingBytes);
        __sync_synchronize();
        io->wr32(io->ctx, USB_DWC3_GEVNTADRLO, (UINT32)(arena.phys & 0xFFFFFFFFULL));
        io->wr32(io->ctx, USB_DWC3_GEVNTADRHI, (UINT32)(arena.phys >> 32));
        io->wr32(io->ctx, USB_DWC3_GEVNTSIZ,
                 kUsbDevEventRingBytes | USB_DWC3_GEVNTSIZ_INTMASK);
        io->wr32(io->ctx, USB_DWC3_GEVNTCOUNT, 0u);
        s->deviceDmaReady = TRUE;
        v = io->rd32(io->ctx, USB_DWC3_DCTL);
        io->wr32(io->ctx, USB_DWC3_DCTL, (v & ~USB_DWC3_DCTL_CSFTRST) |
                                                  USB_DWC3_DCTL_RUNSTOP);
        if (PollReg(io, USB_DWC3_DSTS, USB_DWC3_DSTS_DEVCTRLHLT, 0u,
                    kUsbTimeoutUs, kUsbPollUs) != (BOOL)0) {
            s->deviceHwRunning = TRUE;
        }
    }
}

VOID RunDeviceInit(DriverState *s)
{
    QcomRegIo *dwc3 = &s->regs[USB_WIN_DWC3].io;
    UINT32 id = 0u;
    BOOL known = FALSE;

    if (s->deviceAttempted != (BOOL)0) {
        return;
    }
    s->deviceAttempted = TRUE;
    if (s->stage < DRV_STAGE_INIT) {
        return;
    }

    if (RunSmmuGuard(s) == (BOOL)0) {
        s->deviceError = s->smmuError;
        return;
    }
    /* L1 clock/PHY bring-up: USB30 GDSC first, then TCSR refs + PHY GDSC + branches. */
    if (qcomClkGdscSet(&s->regs[USB_WIN_GCC].io, USB_GCC_USB30_GDSC, TRUE,
                       kUsbTimeoutUs, kUsbPollUs, 0) == (BOOL)0 ||
        qcomUsbPhyClockInit(&s->regs[USB_WIN_GCC].io, &s->tcsrBiased.io,
                            kUsbTimeoutUs, kUsbPollUs) != QCOM_OK) {
        s->deviceError = "phy-clock";
        return;
    }
    if (qcomUsbM31Init(&s->regs[USB_WIN_EUSB2].io) != QCOM_OK) {
        s->deviceError = "m31-init";
        return;
    }
    if (qcomUsbDwc3Probe(dwc3, &id, &known) != QCOM_OK || known == (BOOL)0) {
        s->deviceError = "core-id";
        return;
    }
    if (ResetDeviceCore(s) == (BOOL)0) {
        s->deviceError = "core-reset";
        return;
    }
    usbEp0Reset(&s->ep0);
    usbDwc3WatchdogReset(&s->watchdog, s->nowUs);
    PrepareDeviceCore(s);
    s->deviceReady = TRUE;
    s->lastActivityUs = s->nowUs;
    s->lastEventUs = s->nowUs;
}

VOID PollDevice(DriverState *s)
{
    const UINT32 linkState = usbDwc3LinkState(RegRead(s, USB_WIN_DWC3,
                                                      USB_DWC3_DSTS));
    const BOOL active = usbEp0IsActive(&s->ep0);
    UsbLinkActivity a;

    if (s->deviceReady == (BOOL)0) {
        return;
    }
    if (active != (BOOL)0 && s->watchdog.active == (BOOL)0) {
        usbDwc3WatchdogArm(&s->watchdog, s->nowUs);
    } else if (active == (BOOL)0 && s->watchdog.active != (BOOL)0 &&
               s->watchdog.consecutiveTimeouts == 0u) {
        usbDwc3WatchdogDisarm(&s->watchdog);
    }
    {
        const UsbRecoveryAction action =
            usbDwc3WatchdogStep(&s->ep0, &s->watchdog, s->nowUs, kUsbEp0TimeoutUs);
        if (action == USB_RECOVERY_SOFT_RESET) {
            (VOID)ResetDeviceCore(s); /* wedged core: soft reset; only a later full wedge stops */
            usbDwc3WatchdogRecovered(&s->watchdog, s->nowUs);
        } else if (action == USB_RECOVERY_WEDGED) {
            s->deviceError = "ep0-wedged";
        }
    }

    UsbZero(&a, sizeof(a));
    a.ep0Active = active;
    a.txPending = FALSE;
    a.configured = usbEp0IsConfigured(&s->ep0);
    a.portOpen = usbEp0PortOpen(&s->ep0);
    a.sinceActivityMs = (s->nowUs >= s->lastActivityUs) ? (s->nowUs - s->lastActivityUs) / 1000ULL
                                                       : 0ULL;
    a.sinceEventMs = (s->nowUs >= s->lastEventUs) ? (s->nowUs - s->lastEventUs) / 1000ULL : 0ULL;
    a.linkState = linkState;
    s->deviceIdleTier = usbIdleTierOf(&a);
    s->deviceIdleMs = usbIdlePeriodMs(s->deviceIdleTier);
}

/* ============================================================================================
 * Stage 3: host switch hooks, xHCI bring-up, ordered teardown, bounded loan
 * ============================================================================================ */

BOOL HookGlueClocked(VOID *ctx)
{
    DriverState *s = (DriverState *)ctx;
    const UINT32 gdsc = RegRead(s, USB_WIN_GCC, USB_GCC_USB30_GDSC);
    if (usbGdscOn(gdsc) == (BOOL)0) {
        return FALSE;
    }
    if (usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_MASTER_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_SLEEP_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_MOCK_UTMI_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_CFG_NOC_AXI_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_AGGRE_AXI_CLK)) == (BOOL)0) {
        return FALSE;
    }
    return TRUE;
}

BOOL HookPhyReady(VOID *ctx)
{
    DriverState *s = (DriverState *)ctx;
    if (usbGdscOn(RegRead(s, USB_WIN_GCC, USB_GCC_PHY_GDSC)) == (BOOL)0) {
        return FALSE;
    }
    if (usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_PHY_AUX_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_PHY_COM_AUX_CLK)) == (BOOL)0 ||
        usbBranchRunning(RegRead(s, USB_WIN_GCC, USB_GCC_PHY_PIPE_CLK)) == (BOOL)0) {
        return FALSE;
    }
    return TRUE;
}

/* EE0-gated eUSB2 repeater 19.2 MHz force (FORCE_EN_5 0xE8 / FORCE_VAL_5 0xED bit 6).
 * Any failure (lock busy, no PPID, owner != EE0, readback mismatch) returns FALSE with
 * zero fallback: the role switch then fails closed before GCTL is touched. */
BOOL HookForceRepeater(VOID *ctx, BOOL force)
{
    DriverState *s = (DriverState *)ctx;
    QcomBusArbiter *arb = qcomBusArbiterGlobal();
    QcomSpmiApid apid;
    UINT32 status = 0u;
    UINT8 en = 0u;
    UINT8 val = 0u;
    UINT8 chk = 0u;
    BOOL ok = FALSE;

    if (arb == 0) {
        return FALSE;
    }
    if (qcomArbiterLockAcquire(&arb->spmiLock, USB_SPMI_OWNER_TAG, 0, 0, 0, 0u, 0u) !=
        QCOM_OK) {
        return FALSE;
    }
    UsbZero(&apid, sizeof(apid));
    if (qcomSpmiFindPpid(&s->spmi, 0u, USB_PPID_REPEATER, &apid) == QCOM_OK &&
        apid.found != (BOOL)0 && apid.owner == QCOM_SPMI_EE_AP) {
        if (qcomSpmiRead(&s->spmi, 0u, apid.apid, USB_REPEATER_REG_FORCE_EN5, &en, 1u,
                         &status) == QCOM_OK &&
            qcomSpmiRead(&s->spmi, 0u, apid.apid, USB_REPEATER_REG_FORCE_VAL5, &val, 1u,
                         &status) == QCOM_OK) {
            const UINT8 newEn = (force != (BOOL)0)
                                    ? (UINT8)(en | USB_REPEATER_FORCE_19P2)
                                    : (UINT8)(en & ~USB_REPEATER_FORCE_19P2);
            const UINT8 newVal = (force != (BOOL)0)
                                     ? (UINT8)(val | USB_REPEATER_FORCE_19P2)
                                     : (UINT8)(val & ~USB_REPEATER_FORCE_19P2);
            if (qcomSpmiWrite8(&s->spmi, 0u, apid.apid, USB_REPEATER_REG_FORCE_EN5,
                               newEn, &status) == QCOM_OK &&
                qcomSpmiWrite8(&s->spmi, 0u, apid.apid, USB_REPEATER_REG_FORCE_VAL5,
                               newVal, &status) == QCOM_OK &&
                qcomSpmiRead(&s->spmi, 0u, apid.apid, USB_REPEATER_REG_FORCE_EN5,
                             &chk, 1u, &status) == QCOM_OK &&
                ((chk & USB_REPEATER_FORCE_19P2) != 0u) ==
                    (force != (BOOL)0)) {
                ok = TRUE;
            }
        }
    }
    (VOID)qcomArbiterLockRelease(&arb->spmiLock, USB_SPMI_OWNER_TAG);
    return ok;
}

BOOL HookGadgetQuiesce(VOID *ctx)
{
    DriverState *s = (DriverState *)ctx;
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;
    UINT32 dsts = io->rd32(io->ctx, USB_DWC3_DSTS);
    UINT32 dctl;

    if ((dsts & USB_DWC3_DSTS_DEVCTRLHLT) != 0u) {
        s->deviceHwRunning = FALSE;
        return TRUE;
    }
    dctl = io->rd32(io->ctx, USB_DWC3_DCTL);
    io->wr32(io->ctx, USB_DWC3_DCTL, dctl & ~USB_DWC3_DCTL_RUNSTOP);
    if (PollReg(io, USB_DWC3_DSTS, USB_DWC3_DSTS_DEVCTRLHLT,
                USB_DWC3_DSTS_DEVCTRLHLT, kUsbTimeoutUs, kUsbPollUs) == (BOOL)0) {
        return FALSE;
    }
    s->deviceHwRunning = FALSE;
    return TRUE;
}

UsbHostSwitchHooks MakeSwitchHooks(DriverState *s)
{
    UsbHostSwitchHooks h;

    UsbZero(&h, sizeof(h));
    h.ctx = s;
    h.glueClocked = HookGlueClocked;
    h.phyReady = HookPhyReady;
    h.forceRepeater19m2 = HookForceRepeater;
    h.gadgetQuiesce = HookGadgetQuiesce;
    return h;
}

UINT32 RawXhciOpBase(DriverState *s)
{
    const UINT32 caplength = RegRead(s, USB_WIN_DWC3, 0x00u) & 0xFFu;
    if (caplength < 0x20u || caplength > 0x100u || (caplength & 3u) != 0u) {
        return 0u;
    }
    return caplength;
}

BOOL HostStopConfirmed(DriverState *s)
{
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;
    UINT32 op;
    UINT32 sts;
    UINT32 cmd;

    if (s->host.capsValid != (BOOL)0) {
        const CHAR8 *err = 0;
        return usbXhciStop(&s->host, kUsbTimeoutUs, &err);
    }
    if (usbDwc3HostOrOtg(io->rd32(io->ctx, USB_DWC3_GCTL)) == (BOOL)0) {
        return TRUE; /* the xHCI never became the active controller */
    }
    op = RawXhciOpBase(s);
    if (op == 0u) {
        return FALSE; /* cannot even find USBCMD: unconfirmed */
    }
    sts = io->rd32(io->ctx, op + 0x04u);
    if ((sts & 0x1u) != 0u) {
        return TRUE;
    }
    cmd = io->rd32(io->ctx, op);
    io->wr32(io->ctx, op, cmd & ~(0x1u | 0x4u));
    return PollReg(io, op + 0x04u, 0x1u, 0x1u, kUsbTimeoutUs, kUsbPollUs);
}

BOOL HostResetConfirmed(DriverState *s)
{
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;
    UINT32 op;
    UINT32 sts;
    UINT32 cmd;

    if (usbDwc3HostOrOtg(io->rd32(io->ctx, USB_DWC3_GCTL)) == (BOOL)0) {
        return TRUE; /* no xHCI role: nothing to reset */
    }
    if (s->host.capsValid != (BOOL)0) {
        const CHAR8 *err = 0;
        return usbXhciResetController(&s->host, kUsbTimeoutUs, &err);
    }
    op = RawXhciOpBase(s);
    if (op == 0u) {
        return FALSE;
    }
    sts = io->rd32(io->ctx, op + 0x04u);
    if ((sts & 0x1u) == 0u) {
        return FALSE;
    }
    cmd = io->rd32(io->ctx, op);
    io->wr32(io->ctx, op, (cmd & ~(0x1u | 0x4u)) | 0x2u);
    if (PollReg(io, op, 0x2u, 0u, kUsbTimeoutUs, kUsbPollUs) == (BOOL)0) {
        return FALSE;
    }
    return PollReg(io, op + 0x04u, 0x800u, 0u, kUsbTimeoutUs, kUsbPollUs);
}

BOOL GadgetReclaim(DriverState *s)
{
    QcomRegIo *io = &s->regs[USB_WIN_DWC3].io;

    if (usbDwc3Role(io->rd32(io->ctx, USB_DWC3_GCTL)) != USB_DWC3_ROLE_DEVICE) {
        return FALSE;
    }
    usbEp0BusReset(&s->ep0);
    if (s->deviceDmaReady != (BOOL)0) {
        if ((io->rd32(io->ctx, USB_DWC3_DSTS) &
             USB_DWC3_DSTS_DEVCTRLHLT) != 0u) {
            const UINT32 dctl = io->rd32(io->ctx, USB_DWC3_DCTL);
            io->wr32(io->ctx, USB_DWC3_DCTL,
                     (dctl & ~USB_DWC3_DCTL_CSFTRST) | USB_DWC3_DCTL_RUNSTOP);
            if (PollReg(io, USB_DWC3_DSTS, USB_DWC3_DSTS_DEVCTRLHLT, 0u,
                        kUsbTimeoutUs, kUsbPollUs) == (BOOL)0) {
                return FALSE;
            }
        }
        s->deviceHwRunning = TRUE;
    }
    return TRUE;
}

BOOL BringUpHost(DriverState *s)
{
    const CHAR8 *err = 0;
    UsbDmaArena arena;
    UsbXhciHost *h = &s->host;

    if (s->ops == 0 || s->ops->getDmaArena == 0 ||
        s->ops->getDmaArena(s->ops->ctx, &arena) == (BOOL)0) {
        s->hostError = "no-dma-arena";
        return FALSE;
    }
    UsbZero(h, sizeof(*h));
    if (usbXhciBind(h, &s->regs[USB_WIN_DWC3].io, &arena, &err) == (BOOL)0) {
        s->hostError = err;
        return FALSE;
    }
    if (usbXhciReadCapabilities(h, &err) == (BOOL)0) {
        s->hostError = err;
        return FALSE;
    }
    if (usbXhciHalt(h, kUsbTimeoutUs, &err) == (BOOL)0 ||
        usbXhciResetController(h, kUsbTimeoutUs, &err) == (BOOL)0 ||
        usbXhciSetupRings(h, &err) == (BOOL)0 ||
        usbXhciStart(h, kUsbTimeoutUs, &err) == (BOOL)0 ||
        usbXhciNoop(h, kUsbTimeoutUs, &err) == (BOOL)0) {
        s->hostError = err;
        return FALSE;
    }
    s->haveApple = usbXhciAppleDmaReadback(h, &s->apple, &err);
    if (s->haveApple == (BOOL)0) {
        s->hostError = err;
        return FALSE;
    }
    s->portCount = 0u;
    if (usbXhciInspectPorts(h, s->ports, USB_MAX_PORTS_HOST, &s->portCount, &err) ==
        (BOOL)0) {
        s->hostError = err;
        return FALSE;
    }
    return TRUE;
}

BOOL StartHostLoan(DriverState *s, UINT32 budgetMs)
{
    UsbHostSwitchHooks hooks;

    if (s->loan.state != USB_LOAN_DEVICE || s->loan.pinned != (BOOL)0) {
        return FALSE;
    }
    usbLoanBeginHost(&s->loan, s->nowUs, budgetMs);
    s->hostAttempted = TRUE;
    hooks = MakeSwitchHooks(s);
    UsbZero(&s->lastSwitch, sizeof(s->lastSwitch));
    if (usbRoleSwitchToHost(&s->regs[USB_WIN_DWC3].io, &s->regs[USB_WIN_QMP].io,
                            &hooks, s->survey.orientation, kUsbTimeoutUs, kUsbPollUs,
                            &s->lastSwitch) == (BOOL)0) {
        s->hostFailed = TRUE;
        s->hostError = (s->lastSwitch.error != 0) ? s->lastSwitch.error : "role-switch";
        if (s->lastSwitch.quiesced != (BOOL)0 || s->lastSwitch.repeaterOk != (BOOL)0) {
            /* Something was already applied (repeater force and/or device halt): run the
             * ordered teardown so the repeater force is released and the halt confirmed. */
            usbLoanStartTeardown(&s->loan, USB_LOAN_END_HOST_FAILURE);
        } else {
            usbLoanAbortHost(&s->loan); /* nothing was quiesced or forced: safe to drop */
            s->hostAttempted = FALSE;
        }
        return FALSE;
    }
    if (BringUpHost(s) == (BOOL)0) {
        s->hostFailed = TRUE;
        usbLoanStartTeardown(&s->loan, USB_LOAN_END_HOST_FAILURE);
        return FALSE;
    }
    s->hostReady = TRUE;
    s->hostFailed = FALSE;
    s->hostError = 0;
    s->actualRole = USBC_ROLE_HOST;
    return TRUE;
}

VOID ExecuteTeardown(DriverState *s)
{
    UINT32 guard = 0u;

    while (s->loan.state == USB_LOAN_RETURNING && guard < 8u) {
        const UsbTeardownStep step = usbLoanTeardownNext(&s->loan);
        BOOL confirmed = FALSE;
        UsbHostSwitchHooks hooks;

        guard++;
        switch (step) {
        case USB_TEARDOWN_DEVICE_HALT:
            confirmed = HookGadgetQuiesce(s);
            break;
        case USB_TEARDOWN_HOST_STOP:
            confirmed = HostStopConfirmed(s);
            if (confirmed != (BOOL)0) {
                s->hostReady = FALSE; /* the host session is down even if a later step fails */
            }
            break;
        case USB_TEARDOWN_XHCI_RESET:
            confirmed = HostResetConfirmed(s);
            break;
        case USB_TEARDOWN_DEVICE_ROLE:
            hooks = MakeSwitchHooks(s);
            UsbZero(&s->lastSwitch, sizeof(s->lastSwitch));
            confirmed = usbRoleSwitchToDevice(&s->regs[USB_WIN_DWC3].io, &hooks,
                                              kUsbTimeoutUs, kUsbPollUs, &s->lastSwitch);
            if (confirmed != (BOOL)0) {
                s->hostReady = FALSE;
                s->hostFailed = FALSE;
                s->hostError = 0;
                s->manualLease = FALSE;
                s->actualRole = USBC_ROLE_DEVICE;
            }
            break;
        case USB_TEARDOWN_GADGET_RECLAIM:
            confirmed = GadgetReclaim(s);
            break;
        case USB_TEARDOWN_DONE:
        default:
            confirmed = FALSE;
            break;
        }
        if (usbLoanTeardownStepDone(&s->loan, step, confirmed) == (BOOL)0) {
            break; /* unconfirmed: the loan machine is now pinned fail-closed */
        }
    }
}

VOID UpdateLoan(DriverState *s)
{
    UsbLoanInputs in;
    BOOL snapshotFresh = FALSE;
    BOOL hasValidSnapshot = (s->haveSnapshot != (BOOL)0 && s->snapshot.valid != (BOOL)0)
                                ? TRUE
                                : FALSE;

    UsbZero(&in, sizeof(in));
    if (hasValidSnapshot != (BOOL)0) {
        const UINT64 stamp = (s->snapshot.updatedContinuousUs != 0u)
                                 ? s->snapshot.updatedContinuousUs
                                 : s->snapshotAtUs;
        snapshotFresh = timeContractIsFresh(stamp, s->nowUs, kUsbSnapshotMaxAgeUs);
    }
    s->observerLost = (s->haveSnapshot != (BOOL)0 && snapshotFresh == (BOOL)0) ? TRUE : FALSE;

    in.observerFresh = snapshotFresh;
    in.connected = (hasValidSnapshot != (BOOL)0 && s->snapshot.connected != (BOOL)0) ? TRUE
                                                                                  : FALSE;
    in.role = (hasValidSnapshot != (BOOL)0) ? s->snapshot.role : USBC_ROLE_NONE;
    in.altModeActive = FALSE;
    in.portEventRoleLost = FALSE;
    in.snapshotGeneration = (s->haveSnapshot != (BOOL)0) ? s->snapshot.generation : 0u;
    in.nowUs = s->nowUs;
    if (s->havePortEvent != (BOOL)0 &&
        s->portEvent.generation >= in.snapshotGeneration) {
        if (s->portEvent.altModeActive != (BOOL)0) {
            in.altModeActive = TRUE;
        }
        if (s->portEvent.muxMode != USBC_MUX_USB_ONLY) {
            in.portEventRoleLost = TRUE;
        }
    }
    if (s->manualLease != (BOOL)0) {
        /* CROSS_PFN_USB_HANDOFF ACQUIRE is an explicit L4 witness: the bounded lease holds
         * until RELEASE or the deadline, independent of a snapshot. */
        in.observerFresh = TRUE;
        in.connected = TRUE;
        in.role = USBC_ROLE_HOST;
    }

    if (s->loan.state == USB_LOAN_DEVICE) {
        if (usbLoanCanBeginHost(&s->loan, &in) != (BOOL)0) {
            (void)StartHostLoan(s, 0u);
        }
    }
    if (s->loan.state == USB_LOAN_HOST) {
        (VOID)usbLoanEvaluate(&s->loan, &in);
    }
    if (s->loan.state == USB_LOAN_RETURNING) {
        ExecuteTeardown(s);
    }
}

VOID RefreshClock(DriverState *s)
{
    if (gOps != 0 && gOps->nowContinuousUs != 0) {
        s->nowUs = gOps->nowContinuousUs(gOps->ctx);
    } else {
        s->pollCount++;
        s->nowUs += 1000ULL; /* nominal 1 ms per poll when no clock is bound */
    }
}

} /* namespace */

/* ============================================================================================
 * C ABI
 * ============================================================================================ */

extern "C" BOOL usb_init(VOID)
{
    DriverStage target;

    UsbZero(&gState, sizeof(gState));
    gState.stage = DRV_STAGE_INERT;
    target = featureGetStage(FEATURE_SW_USB);
    if (target == DRV_STAGE_INERT) {
        gState.initialized = TRUE;
        return TRUE; /* stage 0: zero MMIO, zero register access */
    }
    if (gOpsBound == (BOOL)0 || gOps == 0) {
        return FALSE;
    }
    if (target != DRV_STAGE_SURVEY && target != DRV_STAGE_INIT && target != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    gState.stage = target;
    gState.ops = gOps;
    gState.mode = featureGetParam(FEATURE_PARAM_USB_MODE);
    gState.handoffAllowed =
        (featureGetParam(FEATURE_PARAM_USB_HANDOFF) != 0u) ? TRUE : FALSE;
    SetupRegs(gOps);
    gState.spmi.ctx = &gState;
    gState.spmi.rd32 = SpmiRd;
    gState.spmi.wr32 = SpmiWr;
    gState.spmi.udelay = (gOps->udelay != 0) ? SpmiDelay : 0;
    usbLoanReset(&gState.loan, gState.mode, gState.handoffAllowed);
    usbEp0Reset(&gState.ep0);
    usbDwc3WatchdogReset(&gState.watchdog, 0u);
    gState.initialized = TRUE;

    RunSurvey(&gState);
    if (target >= DRV_STAGE_INIT) {
        RunDeviceInit(&gState);
    }
    if (target == DRV_STAGE_ACTIVE) {
        UpdateLoan(&gState);
    }
    return TRUE;
}

extern "C" VOID usb_reset(VOID)
{
    const BOOL bound = gOpsBound;
    const UsbOps *ops = gOps;

    UsbZero(&gState, sizeof(gState));
    gState.stage = DRV_STAGE_INERT;
    gOps = ops;
    gOpsBound = bound;
}

extern "C" VOID usb_bind_ops(const UsbOps *ops)
{
    usb_reset();
    gOps = ops;
    gOpsBound = (ops != 0 && ops->rd32 != 0 && ops->wr32 != 0) ? TRUE : FALSE;
}

extern "C" DriverStage usb_stage(VOID)
{
    return gState.stage;
}

extern "C" BOOL usb_poll(VOID)
{
    if (gState.initialized == (BOOL)0 || gState.stage == DRV_STAGE_INERT) {
        return FALSE;
    }
    RefreshClock(&gState);
    if (gState.stage == DRV_STAGE_SURVEY) {
        RunSurvey(&gState);
        return gState.survey.valid;
    }
    RunSurvey(&gState);
    if (gState.deviceAttempted == (BOOL)0) {
        RunDeviceInit(&gState);
    }
    PollDevice(&gState);
    if (gState.stage == DRV_STAGE_ACTIVE) {
        UpdateLoan(&gState);
    }
    return gState.deviceReady;
}

extern "C" BOOL usb_get_survey(UsbSurvey *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    *out = gState.survey;
    return gState.survey.valid;
}

extern "C" BOOL usb_get_status(UsbStatus *out)
{
    BOOL fresh = FALSE;

    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    UsbZero(out, sizeof(*out));
    out->stage = gState.stage;
    out->mode = gState.mode;
    out->handoffAllowed = gState.handoffAllowed;
    out->probeOk = gState.survey.probeOk;
    out->deviceReady = gState.deviceReady;
    out->hostReady = gState.hostReady;
    out->hostFailed = gState.hostFailed;
    out->loanState = gState.loan.state;
    out->loanPinned = gState.loan.pinned;
    out->proposedRole = gState.survey.proposedRole;
    out->orientation = gState.survey.orientation;
    out->orientationKnown = gState.survey.orientationKnown;
    out->orientationConflict = gState.survey.orientationConflict;
    out->haveSnapshot = gState.haveSnapshot;
    out->snapshotValid =
        (gState.haveSnapshot != (BOOL)0 && gState.snapshot.valid != (BOOL)0) ? TRUE : FALSE;
    if (out->snapshotValid != (BOOL)0) {
        const UINT64 stamp = (gState.snapshot.updatedContinuousUs != 0u)
                                 ? gState.snapshot.updatedContinuousUs
                                 : gState.snapshotAtUs;
        fresh = timeContractIsFresh(stamp, gState.nowUs, kUsbSnapshotMaxAgeUs);
    }
    out->snapshotFresh = fresh;
    out->snapshotConnected = gState.snapshot.connected;
    out->snapshotRole = gState.snapshot.role;
    out->snapshotGeneration = gState.snapshot.generation;
    out->observerLost = gState.observerLost;
    out->surveyRuns = gState.survey.runCount;
    out->pollCount = gState.pollCount;
    out->role = (gState.stage >= DRV_STAGE_INIT) ? gState.actualRole : USBC_ROLE_NONE;
    return TRUE;
}

extern "C" BOOL usb_get_device(UsbDeviceStatus *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    UsbZero(out, sizeof(*out));
    out->attempted = gState.deviceAttempted;
    out->ready = gState.deviceReady;
    out->hwRunning = gState.deviceHwRunning;
    out->dmaReady = gState.deviceDmaReady;
    out->smmuChecked = gState.smmuChecked;
    out->smmuOk = gState.smmuOk;
    out->smmuClaimed = gState.smmuClaimed;
    out->smmuOverlap = gState.smmuOverlap;
    out->smmuFirmwareBank = gState.smmuFirmwareBank;
    out->smmuOverlapSlot = gState.smmuOverlapSlot;
    out->smmuFirmwareBankIndex = gState.smmuActiveBank;
    out->smmuNumSmr = gState.smmuNumSmr;
    out->smmuNumCb = gState.smmuNumCb;
    out->smmuTablePages = gState.smmuTablePages;
    out->smmuFreeBanks = gState.smmuFreeBanks;
    out->error = (gState.deviceError != 0) ? gState.deviceError : gState.smmuError;
    out->address = gState.ep0.address;
    out->configuration = gState.ep0.configuration;
    out->configured = usbEp0IsConfigured(&gState.ep0);
    out->portOpen = usbEp0PortOpen(&gState.ep0);
    out->ep0Active = usbEp0IsActive(&gState.ep0);
    out->wedged = gState.watchdog.wedged;
    out->setupCount = gState.ep0.setupCount;
    out->standardRequests = gState.ep0.standardRequests;
    out->classRequests = gState.ep0.classRequests;
    out->stallCount = gState.ep0.stallCount;
    out->dataInBytes = gState.ep0.dataInBytes;
    out->dataOutBytes = gState.ep0.dataOutBytes;
    out->statusCount = gState.ep0.statusCount;
    out->recoveryCount = gState.watchdog.recoveries;
    out->wedgeCount = gState.watchdog.wedges;
    out->lineCodingChanges = gState.ep0.ports[0].lineCodingChanges +
                             gState.ep0.ports[1].lineCodingChanges;
    out->idleTier = gState.deviceIdleTier;
    out->idlePeriodMs = gState.deviceIdleMs;
    out->linkState = gState.survey.core.linkState;
    out->txFifoFifos = gState.txFifoFifos;
    out->txFifoError = gState.txFifoError;
    return TRUE;
}

extern "C" BOOL usb_get_host(UsbHostStatus *out)
{
    UINT32 i;

    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    UsbZero(out, sizeof(*out));
    out->attempted = gState.hostAttempted;
    out->ready = gState.hostReady;
    out->failed = gState.hostFailed;
    out->error = gState.hostError;
    out->roleSwitchOk = gState.lastSwitch.ok;
    out->roleSwitchStores = gState.lastSwitch.stores;
    out->glueOk = gState.lastSwitch.glueOk;
    out->phyOk = gState.lastSwitch.phyOk;
    out->repeaterOk = gState.lastSwitch.repeaterOk;
    out->caplength = gState.host.caplength;
    out->maxPorts = gState.host.maxPorts;
    out->maxSlots = gState.host.maxSlots;
    out->noopCount = gState.host.noopCount;
    out->noopDone = gState.host.noopDone;
    out->appleGateOk = gState.apple.ok;
    out->crcrZero = gState.apple.crcrZero;
    out->dcbaap = gState.apple.dcbaap;
    out->crcr = gState.apple.crcr;
    out->erstba = gState.apple.erstba;
    out->erdp = gState.apple.erdp;
    out->portCount = gState.portCount;
    for (i = 0u; i < USB_MAX_PORTS_HOST; ++i) {
        out->portsc[i] = gState.ports[i].portsc;
    }
    return TRUE;
}

extern "C" BOOL usb_get_loan(UsbLoanStatus *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    UsbZero(out, sizeof(*out));
    out->mode = gState.loan.mode;
    out->handoffAllowed = gState.loan.handoffAllowed;
    out->state = gState.loan.state;
    out->endReason = gState.loan.endReason;
    out->teardownStep = gState.loan.teardownStep;
    out->pinned = gState.loan.pinned;
    out->deadlineUs = gState.loan.deadlineUs;
    out->budgetMs = gState.loan.budgetMs;
    out->generation = gState.loan.generation;
    out->loansStarted = gState.loan.loansStarted;
    out->loansCompleted = gState.loan.loansCompleted;
    out->loansPinned = gState.loan.loansPinned;
    out->teardowns = gState.loan.teardowns;
    out->manualLease = gState.manualLease;
    return TRUE;
}

extern "C" BOOL usb_read_gpio(UINT32 gpio, UsbGpioSurvey *out)
{
    if (out == 0) {
        return FALSE;
    }
    UsbZero(out, sizeof(*out));
    out->gpio = gpio;
    if (gOpsBound == (BOOL)0 || gOps == 0) {
        return FALSE;
    }
    if (usbGpioReadAllowed(gpio) == (BOOL)0) {
        out->reserved = boardGpioIsReserved(gpio);
        return FALSE; /* zero MMIO for the firmware-reserved range */
    }
    out->cfg = gOps->rd32(gOps->ctx, USB_WIN_TLMM, usbGpioCfgOffset(gpio));
    out->io = gOps->rd32(gOps->ctx, USB_WIN_TLMM, usbGpioIoOffset(gpio));
    out->readOk = TRUE;
    out->level = ((out->io & USB_TLMM_GPIO_IO_IN) != 0u) ? TRUE : FALSE;
    return TRUE;
}

extern "C" BOOL usb_adsp_snapshot(const UsbcConnectorSnapshot *snapshot)
{
    if (gState.initialized == (BOOL)0 || snapshot == 0) {
        return FALSE;
    }
    gState.haveSnapshot = TRUE;
    gState.snapshot = *snapshot;
    gState.snapshotAtUs = gState.nowUs;
    if (snapshot->valid == (BOOL)0) {
        gState.observerLost = TRUE;
    }
    return TRUE;
}

extern "C" BOOL usb_adsp_port_event(const UsbcPortEvent *event)
{
    if (gState.initialized == (BOOL)0 || event == 0) {
        return FALSE;
    }
    gState.havePortEvent = TRUE;
    gState.portEvent = *event;
    return TRUE;
}

extern "C" BOOL usb_handoff_acquire(UINT32 budgetMs)
{
    BOOL snapshotOk = TRUE;

    if (gState.initialized == (BOOL)0 || gState.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    if (gState.loan.pinned != (BOOL)0 || gState.loan.handoffAllowed == (BOOL)0 ||
        gState.loan.mode == 0u) {
        return FALSE;
    }
    if (gState.loan.state != USB_LOAN_DEVICE) {
        return FALSE;
    }
    /* A fresh observer snapshot that explicitly says "not host / unplugged" vetoes a manual
     * acquire; with no snapshot the PFN is the explicit witness. */
    if (gState.haveSnapshot != (BOOL)0 && gState.snapshot.valid != (BOOL)0) {
        const UINT64 stamp = (gState.snapshot.updatedContinuousUs != 0u)
                                 ? gState.snapshot.updatedContinuousUs
                                 : gState.snapshotAtUs;
        if (timeContractIsFresh(stamp, gState.nowUs, kUsbSnapshotMaxAgeUs) != (BOOL)0) {
            if (gState.snapshot.connected == (BOOL)0 ||
                gState.snapshot.role != USBC_ROLE_HOST) {
                snapshotOk = FALSE;
            }
        }
    }
    if (snapshotOk == (BOOL)0) {
        return FALSE;
    }
    gState.manualLease = TRUE;
    if (StartHostLoan(&gState, budgetMs) == (BOOL)0) {
        if (gState.loan.state == USB_LOAN_LOCKED ||
            gState.loan.state == USB_LOAN_DEVICE) {
            gState.manualLease = FALSE;
        }
        return FALSE;
    }
    return TRUE;
}

extern "C" BOOL usb_handoff_release(VOID)
{
    if (gState.initialized == (BOOL)0 || gState.stage == DRV_STAGE_INERT) {
        return FALSE;
    }
    if (gState.loan.state == USB_LOAN_HOST) {
        usbLoanStartTeardown(&gState.loan, USB_LOAN_END_RELEASE);
    }
    if (gState.loan.state == USB_LOAN_RETURNING) {
        ExecuteTeardown(&gState);
    }
    gState.manualLease = FALSE;
    return TRUE;
}
