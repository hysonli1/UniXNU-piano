/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbXhciHost.cpp — portable DWC3 host-role switch, minimal xHCI host, DMA readback gate
 * and the bounded controller-loan state machine (see UsbXhciHost.h). */
#include "types.h"
#include "UsbXhciHost.h"
#include "clk/QcomClk.h"
#include "usb/QcomUsbHw.h"

namespace usb {

namespace {

VOID XZero(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    while (bytes > 0u) {
        *p++ = 0u;
        --bytes;
    }
}

VOID SetError(const CHAR8 **outError, const CHAR8 *text)
{
    if (outError != 0) {
        *outError = text;
    }
}

BOOL XPoll(QcomRegIo *io, UINT32 off, UINT32 mask, UINT32 want, UINT32 timeoutUs, UINT32 pollUs)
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
        if ((io->rd32(io->ctx, off) & mask) == want) {
            return TRUE;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return FALSE;
}

/* 64-bit register write, low dword first then high dword (driver contract). */
VOID XWrite64(QcomRegIo *io, UINT32 off, UINT64 value)
{
    io->wr32(io->ctx, off, (UINT32)(value & 0xFFFFFFFFULL));
    io->wr32(io->ctx, off + 4u, (UINT32)(value >> 32));
}

UINT64 XRead64(QcomRegIo *io, UINT32 off)
{
    const UINT32 lo = io->rd32(io->ctx, off);
    const UINT32 hi = io->rd32(io->ctx, off + 4u);
    return (UINT64)lo | ((UINT64)hi << 32);
}

BOOL XCover(const UsbDmaArena *a, UINT64 addr, UINT32 len)
{
    if (a == 0) {
        return FALSE;
    }
    if (a->windowBytes < (UINT64)len) {
        return FALSE;
    }
    if (addr < a->windowBase) {
        return FALSE;
    }
    return ((addr - a->windowBase) <= (a->windowBytes - (UINT64)len)) ? TRUE : FALSE;
}

VOID XhciFillPort(UINT32 portsc, XhciPortInfo *out)
{
    out->portsc = portsc;
    out->ccs = ((portsc & kXhciPortCcs) != 0u) ? TRUE : FALSE;
    out->ped = ((portsc & kXhciPortPed) != 0u) ? TRUE : FALSE;
    out->pp = ((portsc & kXhciPortPp) != 0u) ? TRUE : FALSE;
    out->pls = (portsc & kXhciPortPlsMask) >> kXhciPortPlsShift;
    out->speed = (portsc & kXhciPortSpeedMask) >> kXhciPortSpeedShift;
}

VOID DwcWriteGated(QcomRegIo *dwc3, const UsbHostSwitchHooks *hooks, UINT32 off, UINT32 value,
                   UINT32 *stores)
{
    if (hooks->glueClocked != 0 && hooks->glueClocked(hooks->ctx) != (BOOL)0) {
        dwc3->wr32(dwc3->ctx, off, value);
        if (stores != 0) {
            (*stores)++;
        }
    }
}

} /* namespace */

BOOL usbXhciBind(UsbXhciHost *h, const QcomRegIo *io, const UsbDmaArena *arena,
                 const CHAR8 **outError)
{
    SetError(outError, 0);
    if (h == 0 || io == 0 || arena == 0) {
        SetError(outError, "bad-argument");
        return FALSE;
    }
    XZero(h, sizeof(*h));
    h->io = *io;
    h->dma = *arena;
    if (qcomRegIoValid(&h->io) == (BOOL)0) {
        SetError(outError, "bad-io");
        return FALSE;
    }
    if (arena->cpu == 0 || arena->bytes < kXhciArenaBytes) {
        SetError(outError, "dma-arena-small");
        return FALSE;
    }
    if ((((UINTPTR)arena->cpu) & 0xFFFu) != 0u || (arena->phys & 0xFFFu) != 0u) {
        SetError(outError, "dma-align");
        return FALSE;
    }
    if (arena->phys == 0u) {
        SetError(outError, "dma-phys-zero");
        return FALSE;
    }
    if (XCover(arena, arena->phys, kXhciArenaBytes) == (BOOL)0) {
        SetError(outError, "dma-window");
        return FALSE;
    }
    h->bound = TRUE;
    return TRUE;
}

BOOL usbXhciReadCapabilities(UsbXhciHost *h, const CHAR8 **outError)
{
    UINT32 caplength;
    UINT32 hcs1;
    UINT32 hcs2;
    UINT32 hcc1;
    UINT32 dboff;
    UINT32 rtsoff;
    UINT32 pagesize;
    UINT32 scratchpads;
    UINT32 maxPorts;
    UINT32 maxSlots;

    SetError(outError, 0);
    if (h == 0 || h->bound == (BOOL)0) {
        SetError(outError, "not-bound");
        return FALSE;
    }
    caplength = h->io.rd32(h->io.ctx, kXhciCapLength) & 0xFFu;
    if (caplength < 0x20u || caplength > 0x100u || (caplength & 3u) != 0u) {
        SetError(outError, "bad-caplength");
        return FALSE;
    }
    hcs1 = h->io.rd32(h->io.ctx, kXhciHcsParams1);
    maxPorts = (hcs1 >> 24) & 0xFFu;
    maxSlots = hcs1 & 0xFFu;
    if (maxPorts == 0u || maxSlots == 0u) {
        SetError(outError, "bad-hcs1");
        return FALSE;
    }
    hcs2 = h->io.rd32(h->io.ctx, kXhciHcsParams2);
    scratchpads = ((hcs2 >> 27) & 0x1Fu) | (((hcs2 >> 21) & 0x1Fu) << 5);
    dboff = h->io.rd32(h->io.ctx, kXhciDbOff) & ~3u;
    rtsoff = h->io.rd32(h->io.ctx, kXhciRtsOff) & ~0x1Fu;
    if (dboff < caplength || dboff + 4u > 0x8000u) {
        SetError(outError, "bad-dboff");
        return FALSE;
    }
    if (rtsoff < caplength || rtsoff + kXhciRtInterrupter0 + 0x20u > 0x8000u) {
        SetError(outError, "bad-rtsoff");
        return FALSE;
    }
    hcc1 = h->io.rd32(h->io.ctx, kXhciHccParams1);
    h->ac64 = ((hcc1 & 1u) != 0u) ? TRUE : FALSE;
    pagesize = h->io.rd32(h->io.ctx, caplength + kXhciOpPageSize);
    if ((pagesize & 1u) == 0u) {
        SetError(outError, "pagesize-no-4k");
        return FALSE;
    }
    h->caplength = caplength;
    h->opBase = caplength;
    h->dboff = dboff;
    h->dbBase = dboff;
    h->rtsoff = rtsoff;
    h->rtBase = rtsoff;
    h->maxPorts = maxPorts;
    h->maxSlotsReported = maxSlots;
    h->maxSlots = (maxSlots > kXhciMaxSlotsUsable) ? kXhciMaxSlotsUsable : maxSlots;
    h->scratchpads = scratchpads;
    h->erstMax = 1u << ((hcs2 >> 4) & 0x0Fu);
    if (scratchpads != 0u) {
        /* This host owns no scratchpad pages: fail closed rather than run with a broken
         * DCBAA[0]. */
        SetError(outError, "scratchpads-unsupported");
        return FALSE;
    }
    if (h->ac64 == (BOOL)0 && (h->dma.phys >> 32) != 0u) {
        SetError(outError, "below-4g-required");
        return FALSE;
    }
    h->capsValid = TRUE;
    return TRUE;
}

BOOL usbXhciHalt(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError)
{
    UINT32 sts;
    UINT32 cmd;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    sts = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbSts);
    if ((sts & kXhciStsHalted) != 0u) {
        h->halted = TRUE;
        h->running = FALSE;
        return TRUE;
    }
    cmd = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbCmd);
    cmd &= ~(kXhciCmdRun | kXhciCmdInte | kXhciCmdHcrst);
    h->io.wr32(h->io.ctx, h->opBase + kXhciOpUsbCmd, cmd);
    if (XPoll(&h->io, h->opBase + kXhciOpUsbSts, kXhciStsHalted, kXhciStsHalted, timeoutUs,
              100u) == (BOOL)0) {
        SetError(outError, "halt-timeout");
        return FALSE;
    }
    h->halted = TRUE;
    h->running = FALSE;
    return TRUE;
}

BOOL usbXhciResetController(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError)
{
    UINT32 sts;
    UINT32 cmd;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    sts = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbSts);
    if ((sts & kXhciStsHalted) == 0u) {
        SetError(outError, "not-halted");
        return FALSE;
    }
    cmd = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbCmd);
    cmd &= ~(kXhciCmdRun | kXhciCmdInte);
    cmd |= kXhciCmdHcrst;
    h->io.wr32(h->io.ctx, h->opBase + kXhciOpUsbCmd, cmd);
    if (XPoll(&h->io, h->opBase + kXhciOpUsbCmd, kXhciCmdHcrst, 0u, timeoutUs, 100u) ==
        (BOOL)0) {
        SetError(outError, "hcrst-timeout");
        return FALSE;
    }
    if (XPoll(&h->io, h->opBase + kXhciOpUsbSts, kXhciStsCnr, 0u, timeoutUs, 100u) == (BOOL)0) {
        SetError(outError, "cnr-timeout");
        return FALSE;
    }
    h->resetDone = TRUE;
    h->halted = TRUE;
    h->running = FALSE;
    h->ringsReady = FALSE;
    h->noopDone = FALSE;
    return TRUE;
}

BOOL usbXhciSetupRings(UsbXhciHost *h, const CHAR8 **outError)
{
    UINT64 dcbaaPhys;
    UINT64 cmdRingPhys;
    UINT64 eventRingPhys;
    UINT64 erstPhys;
    UINT32 sts;
    UINT32 *link;
    UINT32 *erst;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || h->bound == (BOOL)0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    sts = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbSts);
    if ((sts & kXhciStsHalted) == 0u) {
        SetError(outError, "not-halted");
        return FALSE;
    }

    dcbaaPhys = h->dma.phys + (UINT64)kXhciDcbaaOff;
    cmdRingPhys = h->dma.phys + (UINT64)kXhciCmdRingOff;
    eventRingPhys = h->dma.phys + (UINT64)kXhciEventRingOff;
    erstPhys = h->dma.phys + (UINT64)kXhciErstOff;

    XZero(h->dma.cpu + kXhciDcbaaOff, kXhciDcbaaBytes);
    XZero(h->dma.cpu + kXhciCmdRingOff, kXhciCmdRingBytes);
    XZero(h->dma.cpu + kXhciEventRingOff, kXhciEventRingBytes);
    XZero(h->dma.cpu + kXhciErstOff, kXhciErstBytes);

    link = (UINT32 *)(VOID *)(h->dma.cpu + kXhciCmdRingOff +
                              (kXhciCmdTrbs - 1u) * 16u);
    link[0] = (UINT32)(cmdRingPhys & 0xFFFFFFFFULL);
    link[1] = (UINT32)(cmdRingPhys >> 32);
    link[2] = 0u;
    link[3] = (kXhciTrbLink << kXhciTrbTypeShift) | kXhciTrbToggle | kXhciTrbCycle;

    erst = (UINT32 *)(VOID *)(h->dma.cpu + kXhciErstOff);
    erst[0] = (UINT32)(eventRingPhys & 0xFFFFFFFFULL);
    erst[1] = (UINT32)(eventRingPhys >> 32);
    erst[2] = 0u;
    erst[3] = kXhciEventTrbs;

    __sync_synchronize();

    /* 64-bit registers: low dword first, high dword second (driver contract). */
    XWrite64(&h->io, h->opBase + kXhciOpDcbaap, dcbaaPhys);
    h->io.wr32(h->io.ctx, h->opBase + kXhciOpConfig, h->maxSlots);
    XWrite64(&h->io, h->opBase + kXhciOpCrcr, cmdRingPhys | (UINT64)kXhciCrcrRcs);

    /* xHCI requires ERSTSZ to be initialized before ERSTBA. */
    h->io.wr32(h->io.ctx, h->rtBase + kXhciRtInterrupter0 + kXhciIrErstsz, 1u);
    XWrite64(&h->io, h->rtBase + kXhciRtInterrupter0 + kXhciIrErstba, erstPhys);
    XWrite64(&h->io, h->rtBase + kXhciRtInterrupter0 + kXhciIrErdp, eventRingPhys);
    h->io.wr32(h->io.ctx, h->rtBase + kXhciRtInterrupter0 + kXhciIrIman, 0u);
    h->io.wr32(h->io.ctx, h->rtBase + kXhciRtInterrupter0 + kXhciIrImod, 0u);

    h->cmdIndex = 0u;
    h->cmdCycle = 1u;
    h->eventIndex = 0u;
    h->eventCycle = 1u;
    h->ringsReady = TRUE;
    return TRUE;
}

BOOL usbXhciStart(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError)
{
    UINT32 sts;
    UINT32 cmd;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || h->ringsReady == (BOOL)0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    sts = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbSts);
    if ((sts & kXhciStsHce) != 0u) {
        SetError(outError, "host-controller-error");
        return FALSE;
    }
    cmd = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbCmd);
    cmd &= ~(kXhciCmdHcrst | kXhciCmdInte);
    cmd |= kXhciCmdRun;
    h->io.wr32(h->io.ctx, h->opBase + kXhciOpUsbCmd, cmd);
    if (XPoll(&h->io, h->opBase + kXhciOpUsbSts, kXhciStsHalted | kXhciStsHce, 0u, timeoutUs,
              100u) == (BOOL)0) {
        SetError(outError, "start-timeout");
        return FALSE;
    }
    h->running = TRUE;
    h->halted = FALSE;
    return TRUE;
}

BOOL usbXhciNoop(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError)
{
    volatile UINT32 *trb;
    UINT64 expectedPhys;
    UINT32 iterations;
    UINT32 i;
    UINT32 pollUs = 100u;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || h->running == (BOOL)0 ||
        h->ringsReady == (BOOL)0) {
        SetError(outError, "not-running");
        return FALSE;
    }
    if (h->cmdIndex >= kXhciCmdTrbs - 1u) {
        /* Wrap: publish the Link TRB's cycle, ring the doorbell and toggle the cycle. */
        volatile UINT32 *link = (volatile UINT32 *)(VOID *)(h->dma.cpu + kXhciCmdRingOff +
                                                           (kXhciCmdTrbs - 1u) * 16u);
        link[3] = (kXhciTrbLink << kXhciTrbTypeShift) | kXhciTrbToggle |
                  (h->cmdCycle & kXhciTrbCycle);
        __sync_synchronize();
        h->io.wr32(h->io.ctx, h->dbBase, 0u);
        h->cmdIndex = 0u;
        h->cmdCycle ^= 1u;
    }
    trb = (volatile UINT32 *)(VOID *)(h->dma.cpu + kXhciCmdRingOff + h->cmdIndex * 16u);
    expectedPhys = h->dma.phys + (UINT64)kXhciCmdRingOff + (UINT64)h->cmdIndex * 16u;
    trb[0] = 0u;
    trb[1] = 0u;
    trb[2] = 0u;
    trb[3] = (kXhciTrbNoopCmd << kXhciTrbTypeShift) | kXhciTrbIoc |
             (h->cmdCycle & kXhciTrbCycle);
    __sync_synchronize();
    h->io.wr32(h->io.ctx, h->dbBase, 0u);
    h->cmdIndex++;

    if (pollUs == 0u) {
        pollUs = 100u;
    }
    iterations = timeoutUs / pollUs + 1u;
    if (iterations > 1000000u) {
        iterations = 1000000u;
    }
    for (i = 0u; i < iterations; ++i) {
        volatile UINT32 *ev = (volatile UINT32 *)(VOID *)(h->dma.cpu + kXhciEventRingOff +
                                                         h->eventIndex * 16u);
        const UINT32 dw3 = ev[3];
        if ((dw3 & kXhciTrbCycle) == (h->eventCycle & kXhciTrbCycle)) {
            const UINT32 type = (dw3 >> kXhciTrbTypeShift) & 0x3Fu;
            const UINT32 code = (ev[2] >> 24) & 0xFFu;
            const UINT64 pointer = (UINT64)ev[0] | ((UINT64)ev[1] << 32);

            h->eventIndex++;
            if (h->eventIndex >= kXhciEventTrbs) {
                h->eventIndex = 0u;
                h->eventCycle ^= 1u;
            }
            h->eventCount++;
            XWrite64(&h->io, h->rtBase + kXhciRtInterrupter0 + kXhciIrErdp,
                     h->dma.phys + (UINT64)kXhciEventRingOff + (UINT64)h->eventIndex * 16u |
                         (UINT64)kXhciErdpEhb);
            if (type == kXhciTrbCmdCompletion &&
                (pointer & ~0x3FULL) == (expectedPhys & ~0x3FULL)) {
                if (code != kXhciCcSuccess) {
                    SetError(outError, "noop-failed");
                    return FALSE;
                }
                h->noopDone = TRUE;
                h->noopCount++;
                return TRUE;
            }
            continue;
        }
        if (h->io.udelay != 0 && i + 1u < iterations) {
            h->io.udelay(h->io.ctx, pollUs);
        }
    }
    SetError(outError, "noop-timeout");
    return FALSE;
}

BOOL usbXhciInspectPorts(UsbXhciHost *h, XhciPortInfo *ports, UINT32 maxPorts, UINT32 *outCount,
                         const CHAR8 **outError)
{
    UINT32 count;
    UINT32 i;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || ports == 0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    count = h->maxPorts;
    if (count > maxPorts) {
        count = maxPorts;
    }
    if (count > USB_MAX_PORTS_HOST) {
        count = USB_MAX_PORTS_HOST;
    }
    for (i = 0u; i < count; ++i) {
        const UINT32 portsc = h->io.rd32(
            h->io.ctx, h->opBase + kXhciOpPortBase + i * kXhciOpPortStride);
        XhciFillPort(portsc, &ports[i]);
    }
    if (outCount != 0) {
        *outCount = count;
    }
    return TRUE;
}

BOOL usbXhciResetPort(UsbXhciHost *h, UINT32 portIndex, UINT32 timeoutUs, XhciPortInfo *outPort,
                      const CHAR8 **outError)
{
    UINT32 off;
    UINT32 p;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || outPort == 0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    if (portIndex >= h->maxPorts || portIndex >= USB_MAX_PORTS_HOST) {
        SetError(outError, "port-index");
        return FALSE;
    }
    off = h->opBase + kXhciOpPortBase + portIndex * kXhciOpPortStride;
    p = h->io.rd32(h->io.ctx, off);
    if ((p & kXhciPortCcs) == 0u) {
        XhciFillPort(p, outPort);
        return TRUE; /* nothing attached: no reset issued */
    }
    h->io.wr32(h->io.ctx, off, (p & kXhciPortNeutral) | kXhciPortPr); /* never PED */
    if (XPoll(&h->io, off, kXhciPortPr, 0u, timeoutUs, 1000u) == (BOOL)0) {
        SetError(outError, "port-reset-timeout");
        return FALSE;
    }
    p = h->io.rd32(h->io.ctx, off);
    h->io.wr32(h->io.ctx, off, (p & kXhciPortNeutral) | (p & kXhciPortChangeBits));
    p = h->io.rd32(h->io.ctx, off);
    XhciFillPort(p, outPort);
    return TRUE;
}

BOOL usbXhciStop(UsbXhciHost *h, UINT32 timeoutUs, const CHAR8 **outError)
{
    UINT32 sts;
    UINT32 cmd;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    sts = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbSts);
    if ((sts & kXhciStsHalted) != 0u) {
        h->running = FALSE;
        h->halted = TRUE;
        return TRUE;
    }
    cmd = h->io.rd32(h->io.ctx, h->opBase + kXhciOpUsbCmd);
    cmd &= ~(kXhciCmdRun | kXhciCmdInte);
    h->io.wr32(h->io.ctx, h->opBase + kXhciOpUsbCmd, cmd);
    if (XPoll(&h->io, h->opBase + kXhciOpUsbSts, kXhciStsHalted, kXhciStsHalted, timeoutUs,
              100u) == (BOOL)0) {
        SetError(outError, "stop-timeout");
        return FALSE;
    }
    h->running = FALSE;
    h->halted = TRUE;
    return TRUE;
}

BOOL usbXhciAppleDmaReadback(UsbXhciHost *h, UsbAppleDmaReadback *out, const CHAR8 **outError)
{
    UINT64 dcbaaBase;
    UINT64 erstBase;
    UINT64 erdpBase;
    UINT64 eventRingPhys;

    SetError(outError, 0);
    if (h == 0 || h->capsValid == (BOOL)0 || out == 0) {
        SetError(outError, "not-ready");
        return FALSE;
    }
    XZero(out, sizeof(*out));
    out->dcbaap = XRead64(&h->io, h->opBase + kXhciOpDcbaap);
    out->crcr = XRead64(&h->io, h->opBase + kXhciOpCrcr);
    out->erstba = XRead64(&h->io, h->rtBase + kXhciRtInterrupter0 + kXhciIrErstba);
    out->erdp = XRead64(&h->io, h->rtBase + kXhciRtInterrupter0 + kXhciIrErdp);
    out->crcrZero = (out->crcr == 0u) ? TRUE : FALSE;
    out->crcrStatusOnly = TRUE; /* CRCR == 0 is never a failure (xHCI 1.2 Table 5-24) */

    dcbaaBase = out->dcbaap & ~0x3FULL;
    out->dcbaapOk = ((dcbaaBase == (h->dma.phys & ~0x3FULL)) &&
                     XCover(&h->dma, dcbaaBase, 64u) != (BOOL)0 &&
                     out->dcbaap != 0u)
                        ? TRUE
                        : FALSE;

    erstBase = out->erstba & ~0x3FULL;
    out->erstbaOk = ((erstBase == ((h->dma.phys + (UINT64)kXhciErstOff) & ~0x3FULL)) &&
                     XCover(&h->dma, erstBase, 16u) != (BOOL)0)
                        ? TRUE
                        : FALSE;

    erdpBase = out->erdp & ~0xFULL;
    eventRingPhys = h->dma.phys + (UINT64)kXhciEventRingOff;
    out->erdpOk = ((erdpBase >= eventRingPhys) &&
                   ((erdpBase - eventRingPhys) + 16u <= (UINT64)kXhciEventRingBytes) &&
                   XCover(&h->dma, erdpBase, 16u) != (BOOL)0)
                      ? TRUE
                      : FALSE;

    out->ok = (out->dcbaapOk && out->erstbaOk && out->erdpOk) ? TRUE : FALSE;
    if (out->ok != (BOOL)0) {
        out->error = 0;
    } else if (out->dcbaapOk == (BOOL)0) {
        out->error = "apple-dma-dcbaap";
    } else if (out->erstbaOk == (BOOL)0) {
        out->error = "apple-dma-erstba";
    } else {
        out->error = "apple-dma-erdp";
    }
    SetError(outError, out->error);
    return out->ok;
}

/* ============================================================================================
 * Role switch
 * ============================================================================================ */

BOOL usbRoleSwitchToHost(QcomRegIo *dwc3, QcomRegIo *qmp, const UsbHostSwitchHooks *hooks,
                         UsbcOrientation orientation, UINT32 timeoutUs, UINT32 pollUs,
                         UsbRoleSwitchResult *out)
{
    UINT32 gctl;
    UINT32 general;
    UINT32 check;
    UINT32 gsnpsid;
    UINT32 gversion;
    UINT32 next;
    BOOL reverse;

    if (out == 0) {
        return FALSE;
    }
    XZero(out, sizeof(*out));
    if (dwc3 == 0 || qcomRegIoValid(dwc3) == (BOOL)0 || hooks == 0) {
        out->error = "bad-argument";
        return FALSE;
    }
    gctl = dwc3->rd32(dwc3->ctx, USB_DWC3_GCTL);
    out->gctlBefore = gctl;
    out->glueChecked = TRUE;
    if (hooks->glueClocked == 0 || hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off";
        return FALSE;
    }
    out->glueOk = TRUE;
    if (hooks->phyReady == 0 || hooks->phyReady(hooks->ctx) == (BOOL)0) {
        out->error = "phy-off";
        return FALSE;
    }
    out->phyOk = TRUE;

    reverse = (orientation == USBC_ORIENT_REVERSE) ? TRUE : FALSE;
    if (qmp != 0) {
        if (qcomRegIoValid(qmp) == (BOOL)0) {
            out->error = "qmp-io";
            return FALSE;
        }
        if (hooks->glueClocked(hooks->ctx) == (BOOL)0) {
            out->error = "glue-off-before-qmp";
            return FALSE;
        }
        if (qcomUsbQmpComboInit(qmp, (BOOL)0, reverse, timeoutUs, pollUs) != QCOM_OK) {
            out->error = "qmp-init";
            return FALSE;
        }
        out->qmpOk = TRUE;
        out->stores++;
    }

    /* The repeater force is an EE0-gated SPMI write: when the gate refuses, NOTHING else on
     * the role path is touched. */
    if (hooks->forceRepeater19m2 == 0 ||
        hooks->forceRepeater19m2(hooks->ctx, TRUE) == (BOOL)0) {
        out->error = "repeater-refused";
        return FALSE;
    }
    out->repeaterOk = TRUE;

    if (hooks->gadgetQuiesce == 0 || hooks->gadgetQuiesce(hooks->ctx) == (BOOL)0) {
        out->error = "gadget-halt";
        return FALSE;
    }
    out->quiesced = TRUE;

    /* QSCRATCH: select the UTMI clock path as the PIPE clock.  Every store is preceded by a
     * fresh glue-clock read; if the clocks dropped the switch stops. */
    general = dwc3->rd32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG);
    general &= ~USB_DWC3_QS_GCFG_UTMI_MUX_CLEAR;
    if (hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off-mux";
        return FALSE;
    }
    dwc3->wr32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG,
               general | USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS);
    out->stores++;
    if (hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off-mux";
        return FALSE;
    }
    general |= USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS;
    general |= USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
               USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW;
    dwc3->wr32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG, general);
    out->stores++;
    if (hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off-mux";
        return FALSE;
    }
    general &= ~USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS;
    dwc3->wr32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG, general);
    out->stores++;
    check = dwc3->rd32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG);
    out->muxOk = ((check & (USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
                            USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW |
                            USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS |
                            USB_DWC3_QS_GCFG_UTMI_MUX_CLEAR)) ==
                  (USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
                   USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW))
                     ? TRUE
                     : FALSE;
    if (out->muxOk == (BOOL)0) {
        out->error = "qscratch-mux";
        return FALSE;
    }

    gsnpsid = dwc3->rd32(dwc3->ctx, USB_DWC3_GSNPSID);
    gversion = dwc3->rd32(dwc3->ctx, USB_DWC3_GVERSION);
    next = (gctl & ~USB_DWC3_GCTL_PRTCAP_MASK) |
           USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_HOST);
    if (USB_DWC3_GSNPSID_IP(gsnpsid) == USB_DWC3_IP_DWC31 &&
        gversion == USB_DWC3_VERSION_200A) {
        next |= USB_DWC3_GCTL_DSBLCLKGTNG; /* DWC31 2.00a host clock-gating erratum */
    }
    if (hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off-gctl";
        return FALSE;
    }
    dwc3->wr32(dwc3->ctx, USB_DWC3_GCTL, next);
    out->stores++;
    out->gctlAfter = dwc3->rd32(dwc3->ctx, USB_DWC3_GCTL);
    out->gctlOk = (usbDwc3Role(out->gctlAfter) == USB_DWC3_ROLE_HOST) ? TRUE : FALSE;
    if (out->gctlOk == (BOOL)0) {
        out->error = "gctl-role";
        return FALSE;
    }
    out->curmodOk = (XPoll(dwc3, USB_DWC3_GSTS, USB_DWC3_GSTS_CURMOD_MASK,
                           USB_DWC3_GSTS_CURMOD_HOST, timeoutUs, pollUs) != (BOOL)0)
                        ? TRUE
                        : FALSE;
    out->gstsAfter = dwc3->rd32(dwc3->ctx, USB_DWC3_GSTS);
    if (out->curmodOk == (BOOL)0) {
        out->error = "curmod-host";
        return FALSE;
    }
    out->ok = TRUE;
    return TRUE;
}

BOOL usbRoleSwitchToDevice(QcomRegIo *dwc3, const UsbHostSwitchHooks *hooks, UINT32 timeoutUs,
                           UINT32 pollUs, UsbRoleSwitchResult *out)
{
    UINT32 gctl;
    UINT32 next;
    UINT32 general;
    UINT32 check;

    if (out == 0) {
        return FALSE;
    }
    XZero(out, sizeof(*out));
    if (dwc3 == 0 || qcomRegIoValid(dwc3) == (BOOL)0 || hooks == 0) {
        out->error = "bad-argument";
        return FALSE;
    }
    gctl = dwc3->rd32(dwc3->ctx, USB_DWC3_GCTL);
    out->gctlBefore = gctl;
    out->glueChecked = TRUE;
    if (hooks->glueClocked == 0 || hooks->glueClocked(hooks->ctx) == (BOOL)0) {
        out->error = "glue-off";
        return FALSE;
    }
    out->glueOk = TRUE;

    next = (gctl & ~USB_DWC3_GCTL_PRTCAP_MASK) |
           USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_DEVICE);
    next &= ~USB_DWC3_GCTL_DSBLCLKGTNG;
    dwc3->wr32(dwc3->ctx, USB_DWC3_GCTL, next);
    out->stores++;
    out->gctlAfter = dwc3->rd32(dwc3->ctx, USB_DWC3_GCTL);
    out->gctlOk = (usbDwc3Role(out->gctlAfter) == USB_DWC3_ROLE_DEVICE) ? TRUE : FALSE;
    if (out->gctlOk == (BOOL)0) {
        out->error = "gctl-role";
        return FALSE;
    }
    out->curmodOk = (XPoll(dwc3, USB_DWC3_GSTS, USB_DWC3_GSTS_CURMOD_MASK,
                           USB_DWC3_GSTS_CURMOD_DEVICE, timeoutUs, pollUs) != (BOOL)0)
                        ? TRUE
                        : FALSE;
    out->gstsAfter = dwc3->rd32(dwc3->ctx, USB_DWC3_GSTS);
    if (out->curmodOk == (BOOL)0) {
        out->error = "curmod-device";
        return FALSE;
    }

    /* Restore the device QSCRATCH mux (UTMI clock as UTMI; PIPE selects cleared). */
    general = dwc3->rd32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG);
    general &= ~(USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
                 USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW |
                 USB_DWC3_QS_GCFG_UTMI_MUX_CLEAR);
    DwcWriteGated(dwc3, hooks, USB_DWC3_QSCRATCH_GENERAL_CFG, general, &out->stores);
    check = dwc3->rd32(dwc3->ctx, USB_DWC3_QSCRATCH_GENERAL_CFG);
    out->muxOk = ((check & (USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
                            USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW)) == 0u)
                     ? TRUE
                     : FALSE;

    /* Release the host-only 19.2 MHz repeater force.  This is the last confirmation: when
     * the EE0 gate refuses, the caller must pin the controller. */
    if (hooks->forceRepeater19m2 == 0 ||
        hooks->forceRepeater19m2(hooks->ctx, FALSE) == (BOOL)0) {
        out->error = "repeater-restore";
        return FALSE;
    }
    out->repeaterOk = TRUE;
    out->ok = (out->muxOk && out->gctlOk && out->curmodOk) ? TRUE : FALSE;
    if (out->ok == (BOOL)0) {
        out->error = "device-role";
        return FALSE;
    }
    return TRUE;
}

/* ============================================================================================
 * Bounded controller loan
 * ============================================================================================ */

VOID usbLoanReset(UsbLoanMachine *m, UINT32 mode, BOOL handoffAllowed)
{
    if (m == 0) {
        return;
    }
    XZero(m, sizeof(*m));
    m->mode = mode;
    m->handoffAllowed = (handoffAllowed != (BOOL)0) ? TRUE : FALSE;
    m->state = (m->handoffAllowed != (BOOL)0) ? USB_LOAN_DEVICE : USB_LOAN_LOCKED;
    m->teardownStep = USB_TEARDOWN_DONE;
    m->endReason = USB_LOAN_END_NONE;
}

BOOL usbLoanCanBeginHost(const UsbLoanMachine *m, const UsbLoanInputs *in)
{
    if (m == 0 || in == 0) {
        return FALSE;
    }
    if (m->pinned != (BOOL)0 || m->handoffAllowed == (BOOL)0) {
        return FALSE;
    }
    if (m->mode == 0u) {
        return FALSE; /* device only */
    }
    if (m->state != USB_LOAN_DEVICE) {
        return FALSE;
    }
    if (in->observerFresh == (BOOL)0 || in->connected == (BOOL)0) {
        return FALSE;
    }
    if (in->role != USBC_ROLE_HOST) {
        return FALSE;
    }
    if (in->altModeActive != (BOOL)0 || in->portEventRoleLost != (BOOL)0) {
        return FALSE;
    }
    return TRUE;
}

VOID usbLoanBeginHost(UsbLoanMachine *m, UINT64 nowUs, UINT32 budgetMs)
{
    if (m == 0 || m->pinned != (BOOL)0) {
        return;
    }
    /* A host loan can only start from the device state with handoff explicitly allowed. */
    if (m->state != USB_LOAN_DEVICE || m->handoffAllowed == (BOOL)0) {
        return;
    }
    if (budgetMs == 0u) {
        budgetMs = USB_LOAN_DEFAULT_BUDGET_MS;
    }
    if (budgetMs > USB_LOAN_MAX_BUDGET_MS) {
        budgetMs = USB_LOAN_MAX_BUDGET_MS;
    }
    m->budgetMs = budgetMs;
    m->deadlineUs = nowUs + (UINT64)budgetMs * 1000ULL;
    m->state = USB_LOAN_HOST;
    m->endReason = USB_LOAN_END_NONE;
    m->teardownStep = USB_TEARDOWN_DONE;
    m->loansStarted++;
}

VOID usbLoanAbortHost(UsbLoanMachine *m)
{
    if (m == 0 || m->pinned != (BOOL)0) {
        return;
    }
    if (m->state != USB_LOAN_HOST) {
        return;
    }
    m->state = (m->handoffAllowed != (BOOL)0) ? USB_LOAN_DEVICE : USB_LOAN_LOCKED;
    m->deadlineUs = 0u;
    m->budgetMs = 0u;
    m->endReason = USB_LOAN_END_NONE;
    m->teardownStep = USB_TEARDOWN_DONE;
}

VOID usbLoanStartTeardown(UsbLoanMachine *m, UsbLoanEndReason reason)
{
    if (m == 0 || m->pinned != (BOOL)0) {
        return;
    }
    if (m->state != USB_LOAN_HOST) {
        return;
    }
    m->state = USB_LOAN_RETURNING;
    m->endReason = reason;
    m->teardownStep = USB_TEARDOWN_DEVICE_HALT;
    m->teardowns++;
}

UsbLoanEndReason usbLoanEvaluate(UsbLoanMachine *m, const UsbLoanInputs *in)
{
    UsbLoanEndReason reason = USB_LOAN_END_NONE;

    if (m == 0 || in == 0 || m->pinned != (BOOL)0) {
        return USB_LOAN_END_NONE;
    }
    if (in->snapshotGeneration > m->generation) {
        m->generation = in->snapshotGeneration;
    }
    if (m->state != USB_LOAN_HOST) {
        return USB_LOAN_END_NONE;
    }
    if (in->observerFresh == (BOOL)0) {
        reason = USB_LOAN_END_OBSERVER_LOSS;
    } else if (in->connected == (BOOL)0) {
        reason = USB_LOAN_END_UNPLUG;
    } else if (in->role != USBC_ROLE_HOST) {
        reason = USB_LOAN_END_ROLE_LOSS;
    } else if (in->altModeActive != (BOOL)0 || in->portEventRoleLost != (BOOL)0) {
        reason = USB_LOAN_END_ROLE_LOSS;
    } else if (m->deadlineUs != 0u && in->nowUs >= m->deadlineUs) {
        reason = USB_LOAN_END_DEADLINE;
    }
    if (reason != USB_LOAN_END_NONE) {
        usbLoanStartTeardown(m, reason);
    }
    return reason;
}

UsbTeardownStep usbLoanTeardownNext(const UsbLoanMachine *m)
{
    if (m == 0 || m->state != USB_LOAN_RETURNING) {
        return USB_TEARDOWN_DONE;
    }
    return m->teardownStep;
}

BOOL usbLoanTeardownStepDone(UsbLoanMachine *m, UsbTeardownStep step, BOOL confirmed)
{
    if (m == 0 || m->state != USB_LOAN_RETURNING) {
        return FALSE;
    }
    if (step != m->teardownStep) {
        return FALSE;
    }
    if (confirmed == (BOOL)0) {
        m->pinned = TRUE;
        m->state = USB_LOAN_PINNED;
        m->loansPinned++;
        m->teardownStep = USB_TEARDOWN_DONE;
        return FALSE;
    }
    m->teardownStep = (UsbTeardownStep)((UINT32)m->teardownStep + 1u);
    if (m->teardownStep == USB_TEARDOWN_DONE) {
        m->state = (m->handoffAllowed != (BOOL)0) ? USB_LOAN_DEVICE : USB_LOAN_LOCKED;
        m->deadlineUs = 0u;
        m->loansCompleted++;
    }
    return TRUE;
}

BOOL usbLoanHostActive(const UsbLoanMachine *m)
{
    return (m != 0 && m->state == USB_LOAN_HOST) ? TRUE : FALSE;
}

BOOL usbLoanIsPinned(const UsbLoanMachine *m)
{
    return (m != 0 && m->pinned != (BOOL)0) ? TRUE : FALSE;
}

const CHAR8 *usbLoanStateName(UsbLoanState state)
{
    switch (state) {
    case USB_LOAN_LOCKED:
        return "locked";
    case USB_LOAN_DEVICE:
        return "device";
    case USB_LOAN_HOST:
        return "host";
    case USB_LOAN_RETURNING:
        return "returning";
    case USB_LOAN_PINNED:
        return "pinned";
    default:
        return "?";
    }
}

const CHAR8 *usbLoanEndReasonName(UsbLoanEndReason reason)
{
    switch (reason) {
    case USB_LOAN_END_NONE:
        return "none";
    case USB_LOAN_END_UNPLUG:
        return "unplug";
    case USB_LOAN_END_ROLE_LOSS:
        return "role-loss";
    case USB_LOAN_END_OBSERVER_LOSS:
        return "observer-loss";
    case USB_LOAN_END_DEADLINE:
        return "deadline";
    case USB_LOAN_END_HOST_FAILURE:
        return "host-failure";
    case USB_LOAN_END_RELEASE:
        return "release";
    default:
        return "?";
    }
}

const CHAR8 *usbTeardownStepName(UsbTeardownStep step)
{
    switch (step) {
    case USB_TEARDOWN_DEVICE_HALT:
        return "device-halt";
    case USB_TEARDOWN_HOST_STOP:
        return "host-stop";
    case USB_TEARDOWN_XHCI_RESET:
        return "xhci-reset";
    case USB_TEARDOWN_DEVICE_ROLE:
        return "device-role";
    case USB_TEARDOWN_GADGET_RECLAIM:
        return "gadget-reclaim";
    case USB_TEARDOWN_DONE:
    default:
        return "done";
    }
}

} /* namespace usb */
