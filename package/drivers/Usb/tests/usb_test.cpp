/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* usb_test.cpp — host ASan/UBSan test for package/drivers/Usb (portable parts).
 *
 * Exercises:
 *   - Stage 0 inert ABI (zero reads, zero writes);
 *   - Stage 1 read-only survey with every gating rule (xHCI cap/op, QMP, TLMM reserved
 *     GPIOs, SPMI observer via QcomBusArbiter, orientation/role witnesses, no writes);
 *   - Stage 2 SMMU SID 0x40 guard (overlap, active firmware context bank, geometry) and
 *     L1 QcomUsbHw clock/PHY/device bring-up;
 *   - DWC3 device core: descriptors (composite 2-port CDC-ACM), chapter 9 + CDC-ACM EP0
 *     state machine, event ring parser, TX FIFO planner, watchdog recovery, idle tiers;
 *   - xHCI host: halt, HCRST/CNR, 64-bit lo-hi registers, No-Op completion, PORTSC
 *     inspection/reset, Apple DMA readback gate with CRCR == 0 status-only;
 *   - DWC3->host role switch (GCTL/QMP/repeater EE0 gate/QSCRATCH), loan machine (all end
 *     reasons, bounded deadline, ordered teardown) and fail-closed pinning;
 *   - Stage 3 driver integration: successful bounded host loan, then an unconfirmed
 *     teardown step pins the controller for the rest of the boot.
 */
#include "types.h"
#include "UsbDriver.h"
#include "UsbDwc3Device.h"
#include "UsbXhciHost.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "AdspContract.h"
#include "arbiter/QcomBusArbiter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace usb;

static int gChecks;
static int gFailures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(cond)) {                                                        \
            ++gFailures;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                     \
    } while (0)

/* ============================================================================================
 * Fake SM8750 USB hardware
 * ============================================================================================ */

struct FakeHw {
    UINT32 *w[USB_WIN_COUNT];
    UINT32 words[USB_WIN_COUNT];
    UINT32 reads[USB_WIN_COUNT];
    UINT32 writes[USB_WIN_COUNT];
    UINT32 writeLog[4096];
    UINT32 writeLogCount;

    UINT8 *arena;
    UINT64 arenaPhys;
    UINT32 arenaBytes;

    /* SPMI observer/channel model */
    UINT8 spmiRegs[16][256];
    UINT32 spmiChnlW0[16];
    UINT32 spmiObsW0;
    UINT32 spmiObsW1;
    UINT32 spmiWrites;
    UINT32 spmiReads;

    /* xHCI register model */
    UINT32 caplength;
    UINT32 hcsparams1;
    UINT32 hcsparams2;
    UINT32 hccparams1;
    UINT32 dboff;
    UINT32 rtsoff;
    UINT32 usbcmd;
    UINT32 usbsts;
    UINT32 dcbaapLo;
    UINT32 dcbaapHi;
    UINT32 erstbaLo;
    UINT32 erstbaHi;
    UINT32 erdpLo;
    UINT32 erdpHi;
    UINT32 config;
    UINT32 cnrLeft;
    UINT32 portsc[4];
    UINT32 portViolations;
    UINT32 noopCode;
    BOOL   suppressDoorbell;
    UINT32 doorbellCount;
    UINT32 eventSlot;
    UINT32 eventCycle;
    UINT64 clockUs;

    /* Stage 2 fault injection */
    BOOL qscratchStuck;
};

static UINT32 *AllocWords(UINT32 words)
{
    UINT32 *p = (UINT32 *)calloc((size_t)words, sizeof(UINT32));
    if (p == 0) {
        printf("out of memory\n");
        exit(2);
    }
    return p;
}

static VOID FakeAlloc(FakeHw *f)
{
    memset(f, 0, sizeof(*f));
    f->words[USB_WIN_DWC3] = USB_DWC3_MIN_BYTES / 4u;
    f->words[USB_WIN_EUSB2] = USB_EUSB2_MIN_BYTES / 4u;
    f->words[USB_WIN_QMP] = USB_QMP_MIN_BYTES / 4u;
    f->words[USB_WIN_GCC] = USB_GCC_MIN_BYTES / 4u;
    f->words[USB_WIN_TCSR] = USB_TCSR_MIN_BYTES / 4u;
    f->words[USB_WIN_SMMU] = USB_SMMU_MIN_BYTES / 4u;
    f->words[USB_WIN_TLMM] = USB_TLMM_MIN_BYTES / 4u;
    f->words[USB_WIN_SE3] = USB_SE3_MIN_BYTES / 4u;
    f->words[USB_WIN_SPMI_CORE] = USB_SPMI_CORE_MIN_BYTES / 4u;
    f->words[USB_WIN_SPMI_CNFG] = USB_SPMI_CNFG_MIN_BYTES / 4u;
    f->words[USB_WIN_SPMI_OBS] = USB_SPMI_OBS_MIN_BYTES / 4u;
    f->words[USB_WIN_SPMI_CHNLS] = USB_SPMI_CHNLS_MIN_BYTES / 4u;
    for (UINT32 i = 0u; i < USB_WIN_COUNT; ++i) {
        f->w[i] = AllocWords(f->words[i]);
    }
    f->caplength = 0x20u;
    f->hcsparams1 = (4u << 24) | 16u;
    f->hcsparams2 = 0u;
    f->hccparams1 = 1u; /* AC64 */
    f->dboff = 0x2000u;
    f->rtsoff = 0x1000u;
    f->usbsts = 1u; /* HCHalted */
    f->noopCode = 1u;
    f->eventSlot = 0u;
    f->eventCycle = 1u;
}

static VOID FakeFree(FakeHw *f)
{
    for (UINT32 i = 0u; i < USB_WIN_COUNT; ++i) {
        free(f->w[i]);
        f->w[i] = 0;
    }
    free(f->arena);
    f->arena = 0;
}

static VOID FakeResetCounts(FakeHw *f)
{
    for (UINT32 i = 0u; i < USB_WIN_COUNT; ++i) {
        f->reads[i] = 0u;
        f->writes[i] = 0u;
    }
    f->writeLogCount = 0u;
    f->spmiWrites = 0u;
    f->spmiReads = 0u;
    f->doorbellCount = 0u;
    f->portViolations = 0u;
}

/* Writes other than the SPMI observer read-command store.  Stage 1 may issue observer
 * read commands (a store to the OBS CMD register) but must not write any other register. */
static UINT32 NonObserverWrites(const FakeHw *f)
{
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < f->writeLogCount; ++i) {
        if ((f->writeLog[i] >> 24) != USB_WIN_SPMI_OBS) {
            n++;
        }
    }
    return n;
}

static VOID SeedGcc(FakeHw *f)
{
    /* USB30 GDSC PWR_ON, all branch clocks running, PHY GDSC PWR_ON. */
    f->w[USB_WIN_GCC][USB_GCC_USB30_GDSC / 4u] = 0x80000000u;
    f->w[USB_WIN_GCC][USB_GCC_MASTER_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_SLEEP_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_MOCK_UTMI_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_PHY_AUX_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_PHY_COM_AUX_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_PHY_PIPE_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_CFG_NOC_AXI_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_AGGRE_AXI_CLK / 4u] = 0x1u;
    f->w[USB_WIN_GCC][USB_GCC_PHY_GDSC / 4u] = 0x80000000u;
}

static VOID SeedTcsr(FakeHw *f)
{
    f->w[USB_WIN_TCSR][USB_TCSR_USB2_CLKREF_OFF / 4u] = 0x1u;
    f->w[USB_WIN_TCSR][USB_TCSR_USB3_CLKREF_OFF / 4u] = 0x1u;
}

static VOID SeedDwc3Core(FakeHw *f)
{
    f->w[USB_WIN_DWC3][USB_DWC3_GSNPSID / 4u] = 0x5533D93Cu;
    f->w[USB_WIN_DWC3][USB_DWC3_GCTL / 4u] =
        USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_DEVICE);
    f->w[USB_WIN_DWC3][USB_DWC3_GVERSION / 4u] = 0x3139302Au;
    f->w[USB_WIN_DWC3][USB_DWC3_GHWPARAMS0 / 4u] = 64u << 8; /* 8-byte MDWIDTH */
    f->w[USB_WIN_DWC3][USB_DWC3_GHWPARAMS7 / 4u] = 0x800u;  /* 2048 TX words */
    f->w[USB_WIN_DWC3][USB_DWC3_GTXFIFOSIZ0 / 4u] = 0x0040u;
    f->w[USB_WIN_DWC3][USB_DWC3_DSTS / 4u] = USB_DWC3_DSTS_DEVCTRLHLT;
}

static VOID SeedSmmu(FakeHw *f)
{
    /* IDR0: 16 SMRs, S1TS; IDR1: 4 CBs, table pages 2^(0+1)=2; IDR2: 4K | 36-bit IAS. */
    f->w[USB_WIN_SMMU][0x20u / 4u] = 0x40000010u;
    f->w[USB_WIN_SMMU][0x24u / 4u] = 0x00000004u;
    f->w[USB_WIN_SMMU][0x28u / 4u] = 0x00001001u;
}

static VOID SeedSpmi(FakeHw *f)
{
    UINT32 *core = f->w[USB_WIN_SPMI_CORE];
    core[0] = 0x70000000u; /* v7 */
    core[1] = 5u;
    /* APID 0: PMIH REVID (0x701), APID 1: PMIH charger (0x716), APID 2: repeater (0x7FD),
     * APID 3: an unrelated PMK peripheral (0x061). */
    core[(0x2000u + 0u) / 4u] = (0x701u << 8) | 1u;
    core[(0x2000u + 4u) / 4u] = (0x716u << 8) | 1u;
    core[(0x2000u + 8u) / 4u] = (0x7FDu << 8) | 1u;
    core[(0x2000u + 12u) / 4u] = (0x061u << 8) | 1u;
    core[(0x2000u + 16u) / 4u] = (0x71Cu << 8) | 1u; /* PMIH Type-C block at +0x1C00 */
    memset(f->spmiRegs, 0, sizeof(f->spmiRegs));
    f->spmiRegs[0][0x04] = 0x51u; /* REVID */
    f->spmiRegs[0][0x05] = 0x56u; /* model B */
    f->spmiRegs[1][0x04] = 0x02u; /* charger */
    f->spmiRegs[1][0x05] = 0x7Fu;
    f->spmiRegs[4][0x06] = 0x08u; /* SNK_STATUS */
    f->spmiRegs[4][0x08] = 0x08u; /* SRC_STATUS */
    f->spmiRegs[4][0x0B] = 0x41u; /* MISC: attached + source mode, CC1 */
    f->spmiRegs[2][0x08] = 0x80u; /* repeater status READY */
    f->spmiRegs[2][0x46] = 0x80u; /* repeater enable */
    /* CNFG owner table: EE0 for every APID. */
    for (UINT32 i = 0u; i < 4u; ++i) {
        f->w[USB_WIN_SPMI_CNFG][i] = 0u;
    }
}

static VOID SeedHardware(FakeHw *f)
{
    SeedGcc(f);
    SeedTcsr(f);
    SeedDwc3Core(f);
    SeedSmmu(f);
    SeedSpmi(f);
    /* TLMM GPIO 61: orientation low (normal). */
    f->w[USB_WIN_TLMM][usbGpioCfgOffset(USB_ORIENTATION_GPIO) / 4u] = 0u;
    f->w[USB_WIN_TLMM][usbGpioIoOffset(USB_ORIENTATION_GPIO) / 4u] = 0u;
}

static UINT32 FakeRd(VOID *ctx, UINT32 window, UINT32 off)
{
    FakeHw *f = (FakeHw *)ctx;
    UINT32 op;
    UINT32 rt;

    if (f == 0 || window >= USB_WIN_COUNT) {
        return 0u;
    }
    f->reads[window]++;
    if (window == USB_WIN_DWC3) {
        op = f->caplength & 0xFFu;
        rt = f->rtsoff & ~0x1Fu;
        if (f->caplength != 0u) {
            if (off == 0x00u) {
                return f->caplength;
            }
            if (off == 0x04u) {
                return f->hcsparams1;
            }
            if (off == 0x08u) {
                return f->hcsparams2;
            }
            if (off == 0x10u) {
                return f->hccparams1;
            }
            if (off == 0x14u) {
                return f->dboff;
            }
            if (off == 0x18u) {
                return f->rtsoff;
            }
            if (off == op + 0x00u) {
                return f->usbcmd;
            }
            if (off == op + 0x04u) {
                if (f->cnrLeft > 0u) {
                    f->cnrLeft--;
                    if (f->cnrLeft == 0u) {
                        f->usbsts &= ~kXhciStsCnr;
                    }
                }
                return f->usbsts;
            }
            if (off == op + 0x08u) {
                return 1u; /* 4 KiB page size */
            }
            if (off == op + 0x18u || off == op + 0x1Cu) {
                return 0u; /* CRCR reads zero: xHCI 1.2 Table 5-24 */
            }
            if (off == op + 0x30u) {
                return f->dcbaapLo;
            }
            if (off == op + 0x34u) {
                return f->dcbaapHi;
            }
            if (off == op + 0x38u) {
                return f->config;
            }
            if (off >= op + 0x400u && off < op + 0x400u + 0x40u) {
                const UINT32 idx = (off - (op + 0x400u)) / 0x10u;
                return (idx < 4u) ? f->portsc[idx] : 0u;
            }
            if (off == rt + 0x20u + 0x08u) {
                return 1u;
            }
            if (off == rt + 0x20u + 0x10u) {
                return f->erstbaLo;
            }
            if (off == rt + 0x20u + 0x14u) {
                return f->erstbaHi;
            }
            if (off == rt + 0x20u + 0x18u) {
                return f->erdpLo;
            }
            if (off == rt + 0x20u + 0x1Cu) {
                return f->erdpHi;
            }
        }
        if (off == USB_DWC3_GSTS) {
            const UINT32 role = usbDwc3Role(f->w[window][USB_DWC3_GCTL / 4u]);
            return (f->w[window][off / 4u] & ~3u) |
                   ((role == USB_DWC3_ROLE_HOST) ? 1u : 0u);
        }
        return f->w[window][off / 4u];
    }
    if (window == USB_WIN_SPMI_OBS) {
        const UINT32 sub = off % 0x20u;
        if (sub == 0x08u) {
            return 1u; /* DONE */
        }
        if (sub == 0x18u) {
            return f->spmiObsW0;
        }
        if (sub == 0x1Cu) {
            return f->spmiObsW1;
        }
        return 0u;
    }
    if (window == USB_WIN_SPMI_CHNLS) {
        if ((off % 0x1000u) == 0x08u) {
            return 1u; /* DONE */
        }
        return 0u;
    }
    if (window == USB_WIN_SPMI_CORE || window == USB_WIN_SPMI_CNFG) {
        if (off / 4u < f->words[window]) {
            return f->w[window][off / 4u];
        }
        return 0u;
    }
    if (off / 4u < f->words[window]) {
        return f->w[window][off / 4u];
    }
    return 0u;
}

static VOID FakeWr(VOID *ctx, UINT32 window, UINT32 off, UINT32 value)
{
    FakeHw *f = (FakeHw *)ctx;
    UINT32 op;
    UINT32 rt;

    if (f == 0 || window >= USB_WIN_COUNT) {
        return;
    }
    f->writes[window]++;
    if (f->writeLogCount < (UINT32)(sizeof(f->writeLog) / sizeof(f->writeLog[0]))) {
        f->writeLog[f->writeLogCount++] = (window << 24) | (off & 0x00FFFFFFu);
    }
    if (window == USB_WIN_DWC3) {
        if (f->qscratchStuck != (BOOL)0 && off == USB_DWC3_QSCRATCH_GENERAL_CFG) {
            return; /* drop the store so the L1 RMW readback mismatches */
        }
        if (off == USB_DWC3_GSBUSCFG0) {
            f->w[window][off / 4u] = value & ~USB_DWC3_GCTL_CORESOFTRESET;
            return;
        }
        if (off == USB_DWC3_GCTL) {
            f->w[window][off / 4u] = value & ~USB_DWC3_GCTL_CORESOFTRESET;
            return;
        }
        if (off == USB_DWC3_DCTL) {
            f->w[window][off / 4u] = value;
            if ((value & USB_DWC3_DCTL_RUNSTOP) != 0u) {
                f->w[window][USB_DWC3_DSTS / 4u] &=
                    ~USB_DWC3_DSTS_DEVCTRLHLT;
            } else {
                f->w[window][USB_DWC3_DSTS / 4u] |=
                    USB_DWC3_DSTS_DEVCTRLHLT;
            }
            return;
        }
        op = f->caplength & 0xFFu;
        rt = f->rtsoff & ~0x1Fu;
        if (f->caplength != 0u) {
            if (off == op + 0x00u) {
                if ((value & kXhciCmdHcrst) != 0u) {
                    f->cnrLeft = 1u;
                    f->usbsts |= kXhciStsCnr;
                    /* HCRST resets the controller's event-ring producer index. */
                    f->eventSlot = 0u;
                    f->eventCycle = 1u;
                }
                if ((value & kXhciCmdRun) != 0u) {
                    f->usbsts &= ~kXhciStsHalted;
                } else {
                    f->usbsts |= kXhciStsHalted;
                }
                f->usbcmd = value & ~kXhciCmdHcrst;
                return;
            }
            if (off == op + 0x04u) {
                f->usbsts = value;
                return;
            }
            if (off == op + 0x18u || off == op + 0x1Cu) {
                return; /* CRCR: status-only readback */
            }
            if (off == op + 0x30u) {
                f->dcbaapLo = value;
                return;
            }
            if (off == op + 0x34u) {
                f->dcbaapHi = value;
                return;
            }
            if (off == op + 0x38u) {
                f->config = value;
                return;
            }
            if (off == f->dboff) {
                f->doorbellCount++;
                if (f->suppressDoorbell == (BOOL)0 && f->arena != 0) {
                    UINT32 *cmd = (UINT32 *)(VOID *)(f->arena + kXhciCmdRingOff);
                    const UINT32 type = (cmd[3] >> kXhciTrbTypeShift) & 0x3Fu;
                    if (type == kXhciTrbNoopCmd) {
                        UINT32 *ev = (UINT32 *)(VOID *)(f->arena + kXhciEventRingOff +
                                                       f->eventSlot * 16u);
                        const UINT64 trbPhys = f->arenaPhys + kXhciCmdRingOff;
                        ev[0] = (UINT32)(trbPhys & 0xFFFFFFFFULL);
                        ev[1] = (UINT32)(trbPhys >> 32);
                        ev[2] = (f->noopCode & 0xFFu) << 24;
                        ev[3] = (kXhciTrbCmdCompletion << kXhciTrbTypeShift) |
                                (f->eventCycle & 1u);
                        f->eventSlot++;
                        if (f->eventSlot >= kXhciEventTrbs) {
                            f->eventSlot = 0u;
                            f->eventCycle ^= 1u;
                        }
                    }
                }
                return;
            }
            if (off >= op + 0x400u && off < op + 0x400u + 0x40u) {
                const UINT32 idx = (off - (op + 0x400u)) / 0x10u;
                if (idx < 4u) {
                    UINT32 cur = f->portsc[idx];
                    if ((value & kXhciPortPed) != 0u) {
                        f->portViolations++;
                    }
                    if ((value & kXhciPortPr) != 0u) {
                        cur &= ~kXhciPortPr;
                        cur |= kXhciPortPrc | kXhciPortPed;
                    }
                    cur &= ~(value & kXhciPortChangeBits);
                    f->portsc[idx] = cur;
                }
                return;
            }
            if (off == rt + 0x20u + 0x10u) {
                f->erstbaLo = value;
                return;
            }
            if (off == rt + 0x20u + 0x14u) {
                f->erstbaHi = value;
                return;
            }
            if (off == rt + 0x20u + 0x18u) {
                f->erdpLo = value;
                return;
            }
            if (off == rt + 0x20u + 0x1Cu) {
                f->erdpHi = value;
                return;
            }
        }
        if (off / 4u < f->words[window]) {
            f->w[window][off / 4u] = value;
        }
        return;
    }
    if (window == USB_WIN_SPMI_OBS) {
        const UINT32 apid = off / 0x20u;
        const UINT32 sub = off % 0x20u;
        if (sub == 0x00u && apid < 16u) {
            const UINT32 cmd = value;
            const UINT32 op2 = (cmd >> 27) & 0x1Fu;
            const UINT32 reg = (cmd >> 4) & 0xFFu;
            const UINT32 len = (cmd & 7u) + 1u;
            if (op2 == 1u) {
                UINT32 i;
                f->spmiReads++;
                f->spmiObsW0 = 0u;
                f->spmiObsW1 = 0u;
                for (i = 0u; i < len && i < 4u; ++i) {
                    f->spmiObsW0 |= (UINT32)f->spmiRegs[apid][(reg + i) & 0xFFu] << (8u * i);
                }
                for (; i < len && i < 8u; ++i) {
                    f->spmiObsW1 |= (UINT32)f->spmiRegs[apid][(reg + i) & 0xFFu]
                                    << (8u * (i - 4u));
                }
            }
        }
        return;
    }
    if (window == USB_WIN_SPMI_CHNLS) {
        const UINT32 apid = off / 0x1000u;
        const UINT32 sub = off % 0x1000u;
        if (apid < 16u && sub == 0x10u) {
            f->spmiChnlW0[apid] = value;
            return;
        }
        if (apid < 16u && sub == 0x00u) {
            const UINT32 cmd = value;
            const UINT32 op2 = (cmd >> 27) & 0x1Fu;
            const UINT32 reg = (cmd >> 4) & 0xFFu;
            const UINT32 len = (cmd & 7u) + 1u;
            if (op2 == 0u) {
                f->spmiWrites++;
                for (UINT32 i = 0u; i < len && i < 4u; ++i) {
                    f->spmiRegs[apid][(reg + i) & 0xFFu] =
                        (UINT8)((f->spmiChnlW0[apid] >> (8u * i)) & 0xFFu);
                }
            }
        }
        return;
    }
    if (off / 4u < f->words[window]) {
        f->w[window][off / 4u] = value;
    }
}

static VOID FakeDelay(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    (VOID)microseconds;
}

static UINT64 FakeNow(VOID *ctx)
{
    FakeHw *f = (FakeHw *)ctx;
    return f->clockUs;
}

static BOOL FakeGetDmaArena(VOID *ctx, UsbDmaArena *out)
{
    FakeHw *f = (FakeHw *)ctx;
    if (f == 0 || f->arena == 0 || out == 0) {
        return FALSE;
    }
    out->cpu = f->arena;
    out->phys = f->arenaPhys;
    out->windowBase = f->arenaPhys;
    out->windowBytes = f->arenaBytes;
    out->bytes = f->arenaBytes;
    return TRUE;
}

static UsbOps MakeOps(FakeHw *f)
{
    UsbOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = f;
    ops.rd32 = FakeRd;
    ops.wr32 = FakeWr;
    ops.udelay = FakeDelay;
    ops.nowContinuousUs = FakeNow;
    ops.getDmaArena = FakeGetDmaArena;
    return ops;
}

static UsbOps gTestOps;

static BOOL DriverInit(FakeHw *f, const char *args)
{
    usb_reset();
    bootArgsStoreInit(args, "");
    gTestOps = MakeOps(f);
    usb_bind_ops(&gTestOps);
    return usb_init();
}

static BOOL AllocArena(FakeHw *f)
{
    void *p = 0;
    if (posix_memalign(&p, 4096, kXhciArenaBytes) != 0) {
        return FALSE;
    }
    memset(p, 0, kXhciArenaBytes);
    f->arena = (UINT8 *)p;
    f->arenaPhys = 0x40000000ULL;
    f->arenaBytes = kXhciArenaBytes;
    return TRUE;
}

/* ============================================================================================
 * Stage 0 / Stage 1 tests
 * ============================================================================================ */

static VOID TestStage0(void)
{
    FakeHw f;
    UsbStatus st;
    UsbSurvey survey;

    FakeAlloc(&f);
    SeedHardware(&f);
    CHECK(DriverInit(&f, "") == TRUE);
    CHECK(usb_stage() == DRV_STAGE_INERT);
    CHECK(usb_poll() == FALSE);
    for (UINT32 i = 0u; i < USB_WIN_COUNT; ++i) {
        CHECK(f.reads[i] == 0u);
        CHECK(f.writes[i] == 0u);
    }
    CHECK(usb_get_status(&st) == TRUE);
    CHECK(st.stage == DRV_STAGE_INERT);
    CHECK(usb_get_survey(&survey) == FALSE);
    CHECK(usb_handoff_acquire(1000u) == FALSE);
    CHECK(usb_handoff_release() == FALSE);
    FakeFree(&f);
}

static VOID TestStage1Survey(void)
{
    FakeHw f;
    UsbSurvey s;
    UsbStatus st;
    UsbDeviceStatus dev;

    FakeAlloc(&f);
    SeedHardware(&f);
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_stage() == DRV_STAGE_SURVEY);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.runCount == 1u);
    CHECK(s.probeOk && s.core.probeOk && s.core.known);
    CHECK(s.core.gsnpsid == 0x5533D93Cu);
    CHECK(s.core.prtcapdir == USB_DWC3_ROLE_DEVICE);
    CHECK(s.gcc.usb30GdscOn && s.gcc.masterClkRunning && s.gcc.phyGdscOn);
    CHECK(s.gcc.sleepClkRunning && s.gcc.mockUtmiRunning && s.gcc.phyAuxRunning &&
          s.gcc.phyComAuxRunning && s.gcc.phyPipeRunning && s.gcc.cfgNocRunning &&
          s.gcc.aggreAxiRunning);
    CHECK(s.tcsr.usb2ClkrefOn && s.tcsr.usb3ClkrefOn);
    CHECK(s.xhci.capRead == TRUE);
    CHECK(s.xhci.opRead == FALSE); /* device mode: op/port regs must not be read */
    CHECK(s.xhci.maxPorts == 4u && s.xhci.maxSlots == 16u);
    CHECK(s.xhci.caplength == 0x20u && s.xhci.dboff == 0x2000u &&
          s.xhci.rtsoff == 0x1000u);
    CHECK(s.qmp.read == TRUE);
    CHECK(s.orientationGpio.readOk == TRUE);
    CHECK(s.orientationGpio.level == FALSE);
    CHECK(s.typec.typecValid && s.typec.pmicPresent && s.typec.attached &&
          s.typec.sourceMode);
    CHECK(s.typec.cc2 == FALSE && s.typec.typecPpid == 0x71Cu);
    CHECK(s.spmi.probed && s.spmi.v7 && s.spmi.apidCount == 5u);
    CHECK(s.spmi.repeaterFound && s.spmi.repeaterApid == 2u &&
          s.spmi.repeaterOwnerEe0);
    CHECK(s.spmi.repeaterStatusRead && s.spmi.repeaterReady);
    CHECK(s.spmi.repeaterEnableRead && s.spmi.repeaterEnabled);
    CHECK(s.spmi.observerArbiterOk && s.spmi.observerReads >= 3u);
    CHECK(s.orientationKnown && !s.orientationConflict &&
          s.orientation == USBC_ORIENT_NORMAL);
    CHECK(s.proposedRoleKnown && s.proposedRole == USBC_ROLE_HOST);
    /* Stage 1 is strictly read-only (the SPMI observer command store is the only store). */
    CHECK(NonObserverWrites(&f) == 0u);
    CHECK(f.writes[USB_WIN_SPMI_CHNLS] == 0u);

    /* Poll re-runs the survey; still zero writes. */
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.runCount == 2u);
    CHECK(NonObserverWrites(&f) == 0u);

    CHECK(usb_get_status(&st) == TRUE);
    CHECK(st.stage == DRV_STAGE_SURVEY && st.probeOk);
    CHECK(st.proposedRole == USBC_ROLE_HOST);
    CHECK(st.snapshotValid == FALSE);
    CHECK(usb_get_device(&dev) == TRUE);
    FakeFree(&f);
}

static VOID TestStage1Gates(void)
{
    FakeHw f;
    UsbSurvey s;

    FakeAlloc(&f);
    SeedHardware(&f);
    /* 1. USB30 GDSC off: xHCI capability reads must be gated off. */
    f.w[USB_WIN_GCC][USB_GCC_USB30_GDSC / 4u] = 0u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(!s.gcc.usb30GdscOn);
    CHECK(s.xhci.capRead == FALSE);
    CHECK(s.xhci.opRead == FALSE);
    CHECK(s.qmp.read == TRUE); /* QMP gate is the PHY, not USB30 GDSC */
    CHECK(NonObserverWrites(&f) == 0u);
    usb_reset();

    /* 2. master clock gated off: xHCI capability reads gated off too. */
    SeedHardware(&f);
    f.w[USB_WIN_GCC][USB_GCC_MASTER_CLK / 4u] = 0x80000001u; /* CLK_OFF */
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(!s.gcc.masterClkRunning);
    CHECK(s.xhci.capRead == FALSE);
    usb_reset();

    /* 3. PHY GDSC off: QMP DP_COM/PCS reads must be gated off. */
    SeedHardware(&f);
    f.w[USB_WIN_GCC][USB_GCC_PHY_GDSC / 4u] = 0u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(!s.gcc.phyGdscOn);
    CHECK(s.qmp.read == FALSE);
    usb_reset();

    /* 4. PHY aux clock off: QMP gate off. */
    SeedHardware(&f);
    f.w[USB_WIN_GCC][USB_GCC_PHY_COM_AUX_CLK / 4u] = 0x80000001u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.qmp.read == FALSE);
    usb_reset();

    /* 5. Host/OTG PRTCAPDIR: xHCI op/port reads are allowed and capture PORTSC. */
    SeedHardware(&f);
    f.w[USB_WIN_DWC3][USB_DWC3_GCTL / 4u] =
        USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_HOST);
    f.portsc[0] = kXhciPortCcs | kXhciPortPed | kXhciPortPp |
                  (3u << 10) | (0u << 5);
    f.usbcmd = kXhciCmdRun;
    f.usbsts = 0u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.xhci.capRead == TRUE);
    CHECK(s.xhci.opRead == TRUE);
    CHECK(s.xhci.portCount == 4u);
    CHECK(s.xhci.usbcmd == kXhciCmdRun);
    CHECK(s.xhci.usbsts == 0u);
    CHECK((s.xhci.portsc[0] & kXhciPortCcs) != 0u);
    CHECK(((s.xhci.portsc[0] >> 10) & 0xFu) == 3u);
    CHECK(NonObserverWrites(&f) == 0u);
    usb_reset();
    FakeFree(&f);
}

static VOID TestReservedGpioGuard(void)
{
    FakeHw f;
    UsbGpioSurvey g;
    const UINT32 reserved[] = { 36u, 37u, 38u, 39u, 48u, 49u, 50u, 51u, 74u };

    FakeAlloc(&f);
    SeedHardware(&f);
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    FakeResetCounts(&f);
    for (UINT32 i = 0u; i < (UINT32)(sizeof(reserved) / sizeof(reserved[0])); ++i) {
        CHECK(usb_read_gpio(reserved[i], &g) == FALSE);
        CHECK(g.reserved == TRUE);
        CHECK(g.readOk == FALSE);
    }
    CHECK(f.reads[USB_WIN_TLMM] == 0u); /* the guard ran before any MMIO read */
    CHECK(usb_read_gpio(61u, &g) == TRUE);
    CHECK(g.readOk && g.reserved == FALSE);
    CHECK(f.reads[USB_WIN_TLMM] == 2u);
    CHECK(usb_read_gpio(216u, &g) == FALSE); /* out of range */
    CHECK(f.reads[USB_WIN_TLMM] == 2u);
    FakeFree(&f);
}

static VOID TestOrientationWitnesses(void)
{
    FakeHw f;
    UsbSurvey s;

    FakeAlloc(&f);
    SeedHardware(&f);
    /* GPIO high (reverse) but PMIC CC1 (normal): conflicting witnesses -> unknown. */
    f.w[USB_WIN_TLMM][usbGpioIoOffset(USB_ORIENTATION_GPIO) / 4u] = 1u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.orientationKnown == FALSE);
    CHECK(s.orientationConflict == TRUE);
    CHECK(s.orientation == USBC_ORIENT_UNKNOWN);
    usb_reset();

    /* Both witnesses say reverse (GPIO high, PMIC CC2). */
    SeedHardware(&f);
    f.w[USB_WIN_TLMM][usbGpioIoOffset(USB_ORIENTATION_GPIO) / 4u] = 1u;
    f.spmiRegs[4][0x0B] = 0x43u; /* attached + CC2 + source */
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.typec.cc2 == TRUE);
    CHECK(s.orientationKnown == TRUE && s.orientation == USBC_ORIENT_REVERSE);
    CHECK(s.orientationConflict == FALSE);
    usb_reset();

    /* Cable detached: orientation is unknown, role NONE. */
    SeedHardware(&f);
    f.spmiRegs[4][0x0B] = 0x00u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.typec.typecValid && !s.typec.attached);
    CHECK(s.orientationKnown == FALSE);
    CHECK(s.proposedRoleKnown && s.proposedRole == USBC_ROLE_NONE);
    usb_reset();

    /* Sink (device) role: attached, not source mode. */
    SeedHardware(&f);
    f.spmiRegs[4][0x0B] = 0x01u;
    CHECK(DriverInit(&f, "piano-usb=1") == TRUE);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.typec.attached && !s.typec.sourceMode);
    CHECK(s.proposedRole == USBC_ROLE_DEVICE);
    FakeFree(&f);
}

static UINT32 FindWrite(const FakeHw *f, UINT32 win, UINT32 off, UINT32 from);

/* ============================================================================================
 * Stage 2: SMMU SID 0x40 guard + L1 bring-up
 * ============================================================================================ */

static VOID Reseed(FakeHw *f)
{
    SeedHardware(f);
    SeedDwc3Core(f);
    FakeResetCounts(f);
}

static VOID TestStage2BringUp(void)
{
    FakeHw f;
    UsbDeviceStatus d;
    UsbSurvey s;

    FakeAlloc(&f);
    Reseed(&f);
    CHECK(AllocArena(&f) == TRUE);
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_stage() == DRV_STAGE_INIT);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(d.attempted && d.ready);
    CHECK(d.smmuChecked && d.smmuOk && d.smmuClaimed);
    CHECK(!d.smmuOverlap && !d.smmuFirmwareBank);
    CHECK(d.smmuNumSmr == 16u && d.smmuNumCb == 4u && d.smmuTablePages == 2u);
    CHECK(d.smmuFreeBanks == 4u);
    CHECK(d.error == 0);
    CHECK(d.dmaReady && d.hwRunning);
    CHECK(d.txFifoError == 0 && d.txFifoFifos == 5u);
    CHECK(d.address == 0u && d.configuration == 0u);
    CHECK(!d.configured && !d.portOpen && !d.ep0Active && !d.wedged);
    /* L1 clock/PHY/core bring-up really wrote GCC, EUSB2 and DWC3. */
    CHECK(f.writes[USB_WIN_GCC] > 0u);
    CHECK(f.writes[USB_WIN_EUSB2] > 0u);
    CHECK(f.writes[USB_WIN_DWC3] > 0u);
    /* TCSR clock refs were enabled through the +8-biased TCSRCC view. */
    CHECK(f.w[USB_WIN_TCSR][USB_TCSR_USB2_CLKREF_OFF / 4u] == 1u);
    CHECK(f.w[USB_WIN_TCSR][USB_TCSR_USB3_CLKREF_OFF / 4u] == 1u);
    /* The L1 helper's 0x2000/0x3000 stores landed at the +8-biased exact offsets. */
    CHECK(FindWrite(&f, USB_WIN_TCSR, USB_TCSR_USB2_CLKREF_OFF, 0u) !=
          0xFFFFFFFFu);
    CHECK(FindWrite(&f, USB_WIN_TCSR, USB_TCSR_USB3_CLKREF_OFF, 0u) !=
          0xFFFFFFFFu);
    /* Device role was requested through GCTL.PRTCAPDIR. */
    CHECK(usbDwc3Role(f.w[USB_WIN_DWC3][USB_DWC3_GCTL / 4u]) ==
          USB_DWC3_ROLE_DEVICE);
    /* L1 qcomUsbDwc3Init() ran at the real Synopsys offsets: GCTL 0xC110, GSTS 0xC118. */
    CHECK(USB_DWC3_GSBUSCFG0 == 0x0C100u && USB_DWC3_GCTL == 0x0C110u &&
          USB_DWC3_GSTS == 0x0C118u && USB_DWC3_GSNPSID == 0x0C120u);
    CHECK(FindWrite(&f, USB_WIN_DWC3, USB_DWC3_GCTL, 0u) != 0xFFFFFFFFu);
    /* Read-only survey still runs and still sees a valid core. */
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.core.known && s.core.prtcapdir == USB_DWC3_ROLE_DEVICE);
    /* After the 200 ms busy hold with nothing configured, the tier is no_host. */
    f.clockUs = 300000ULL;
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(d.ready && d.idleTier == USB_IDLE_TIER_NO_HOST);
    CHECK(d.idlePeriodMs == USB_IDLE_NO_HOST_MS);
    CHECK(usb_get_survey(&s) == TRUE);
    CHECK(s.runCount >= 2u);
    FakeFree(&f);
}

/* Stage 2 must fail closed when the L1 qcomUsbDwc3Init() returns an error. */
static VOID TestStage2CoreInitFailClosed(void)
{
    FakeHw f;
    UsbDeviceStatus d;

    FakeAlloc(&f);
    Reseed(&f);
    CHECK(AllocArena(&f) == TRUE);
    /* Drop QSCRATCH_GENERAL_CFG stores: the L1 RMW readback fails, qcomUsbDwc3Init()
     * returns QCOM_ERR_IO, and Stage 2 must report "core-reset" without becoming ready. */
    f.qscratchStuck = TRUE;
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_stage() == DRV_STAGE_INIT);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(d.attempted && !d.ready);
    CHECK(d.error != 0 && strcmp(d.error, "core-reset") == 0);
    /* The core reset itself was issued at the corrected GCTL offset 0xC110. */
    CHECK(FindWrite(&f, USB_WIN_DWC3, USB_DWC3_GCTL, 0u) != 0xFFFFFFFFu);

    FakeFree(&f);
}

static VOID TestSmmuGuard(void)
{
    FakeHw f;
    UsbDeviceStatus d;

    FakeAlloc(&f);

    /* 1. An overlapping valid SMR for SID 0x40 refuses the takeover before any clock write. */
    Reseed(&f);
    memset(f.w[USB_WIN_SMMU] + 0x800u / 4u, 0, 0x400u);
    f.w[USB_WIN_SMMU][(0x800u + 4u * 5u) / 4u] = 0x80000000u | 0x40u;
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(d.attempted && !d.ready);
    CHECK(d.smmuChecked && !d.smmuOk && !d.smmuClaimed);
    CHECK(d.smmuOverlap && d.smmuOverlapSlot == 5u);
    CHECK(d.smmuFirmwareBank == FALSE);
    CHECK(d.error != 0 && strcmp(d.error, "smmu-overlap") == 0);
    CHECK(f.writes[USB_WIN_GCC] == 0u);
    CHECK(f.writes[USB_WIN_DWC3] == 0u);

    /* 2. A masked SMR that still covers 0x40 (SID 0x41, mask bit 0) also overlaps. */
    Reseed(&f);
    memset(f.w[USB_WIN_SMMU] + 0x800u / 4u, 0, 0x400u);
    f.w[USB_WIN_SMMU][(0x800u + 4u * 2u) / 4u] =
        0x80000000u | (0x41u) | (1u << 16);
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(!d.ready && d.smmuOverlap && d.smmuOverlapSlot == 2u);
    CHECK(d.error != 0 && strcmp(d.error, "smmu-overlap") == 0);
    CHECK(f.writes[USB_WIN_GCC] == 0u);

    /* 3. An unrelated SMR (SID 0x41, no mask) does not overlap 0x40. */
    Reseed(&f);
    memset(f.w[USB_WIN_SMMU] + 0x800u / 4u, 0, 0x400u);
    f.w[USB_WIN_SMMU][(0x800u + 4u * 3u) / 4u] = 0x80000000u | 0x41u;
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(d.ready && d.smmuOk && d.smmuClaimed);
    CHECK(!d.smmuOverlap);
    CHECK(d.error == 0);
    CHECK(f.writes[USB_WIN_GCC] > 0u);

    /* 4. A context bank with SCTLR.M already set is a live firmware translation: refuse. */
    Reseed(&f);
    memset(f.w[USB_WIN_SMMU] + 0x800u / 4u, 0, 0x400u);
    f.w[USB_WIN_SMMU][((2u + 1u) * 0x1000u) / 4u] = 1u; /* CB1 SCTLR.M */
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(!d.ready && d.smmuChecked && !d.smmuOk);
    CHECK(d.smmuFirmwareBank && d.smmuFirmwareBankIndex == 1u);
    CHECK(d.smmuOk == FALSE && d.smmuClaimed == FALSE);
    CHECK(d.error != 0 && strcmp(d.error, "smmu-firmware-bank") == 0);
    CHECK(f.writes[USB_WIN_GCC] == 0u);

    /* 5. A malformed SMMU geometry (IDR1 numCb = 0) refuses. */
    Reseed(&f);
    memset(f.w[USB_WIN_SMMU] + 0x800u / 4u, 0, 0x400u);
    f.w[USB_WIN_SMMU][0x24u / 4u] = 0u;
    CHECK(DriverInit(&f, "piano-usb=2") == TRUE);
    CHECK(usb_get_device(&d) == TRUE);
    CHECK(!d.ready && d.smmuChecked && !d.smmuOk);
    CHECK(d.error != 0 && strcmp(d.error, "smmu-init") == 0);
    CHECK(f.writes[USB_WIN_GCC] == 0u);

    FakeFree(&f);
}

/* ============================================================================================
 * Portable DWC3 device core
 * ============================================================================================ */

static VOID TestDescriptors(void)
{
    UINT8 d[64];
    UINT8 cfg[200];
    UINT32 len;
    UINT32 pos;
    UINT32 iads = 0u;
    UINT32 ifaces = 0u;
    UINT32 eps = 0u;
    BOOL seenIf[4] = { FALSE, FALSE, FALSE, FALSE };
    BOOL seenEp[6] = { FALSE, FALSE, FALSE, FALSE, FALSE, FALSE };
    const UINT8 expectedEp[6] = { 0x81u, 0x02u, 0x82u, 0x83u, 0x04u, 0x84u };

    memset(d, 0, sizeof(d));
    len = usbBuildDeviceDescriptor(d, sizeof(d));
    CHECK(len == 18u && d[0] == 18u && d[1] == 1u);
    CHECK((d[2] | (d[3] << 8)) == 0x0200u);
    CHECK(d[4] == 0xEFu && d[5] == 0x02u && d[6] == 0x01u);
    CHECK(d[7] == 64u);
    CHECK((d[8] | (d[9] << 8)) == kUsbVendorId);
    CHECK((d[10] | (d[11] << 8)) == kUsbProductId);
    CHECK(d[14] == 1u && d[15] == 2u && d[16] == 3u && d[17] == 1u);
    len = usbBuildDeviceQualifier(d, sizeof(d));
    CHECK(len == 10u && d[0] == 10u && d[1] == 6u && d[7] == 64u && d[8] == 1u);

    /* High-speed composite configuration. */
    memset(cfg, 0, sizeof(cfg));
    len = usbBuildConfigDescriptor(cfg, sizeof(cfg), 2u, TRUE);
    CHECK(len == kUsbConfigBytes && len == 141u);
    CHECK(cfg[0] == 9u && cfg[1] == 2u && (cfg[2] | (cfg[3] << 8)) == 141u);
    CHECK(cfg[4] == 4u && cfg[5] == 1u && cfg[7] == 0x80u && cfg[8] == 50u);
    pos = 0u;
    while (pos + 2u <= len) {
        const UINT32 l = cfg[pos];
        const UINT8 t = cfg[pos + 1u];
        if (l < 2u || pos + l > len) {
            CHECK(FALSE);
            break;
        }
        if (t == 0x0Bu) {
            iads++;
            CHECK(cfg[pos + 2u] == (UINT8)(2u * iads - 2u));
            CHECK(cfg[pos + 3u] == 2u);
            CHECK(cfg[pos + 4u] == 0x02u && cfg[pos + 5u] == 0x02u &&
                  cfg[pos + 6u] == 0x01u);
            CHECK(cfg[pos + 7u] == (UINT8)(3u + iads));
        } else if (t == 4u) {
            ifaces++;
            seenIf[cfg[pos + 2u] & 3u] = TRUE;
            if ((cfg[pos + 2u] & 1u) == 0u) {
                CHECK(cfg[pos + 5u] == 0x02u && cfg[pos + 6u] == 0x02u &&
                      cfg[pos + 7u] == 0x01u);
            } else {
                CHECK(cfg[pos + 5u] == 0x0Au);
            }
        } else if (t == 5u) {
            const UINT8 addr = cfg[pos + 2u];
            const UINT16 mps = (UINT16)(cfg[pos + 4u] | (cfg[pos + 5u] << 8));
            UINT32 k;
            eps++;
            for (k = 0u; k < 6u; ++k) {
                if (addr == expectedEp[k]) {
                    seenEp[k] = TRUE;
                }
            }
            if ((addr & 0x03u) == 0x02u || addr == 0x02u || addr == 0x04u ||
                addr == 0x82u || addr == 0x84u) {
                /* bulk endpoints (0x02/0x82/0x04/0x84) */
                if (addr == 0x02u || addr == 0x82u || addr == 0x04u || addr == 0x84u) {
                    CHECK(mps == kUsbBulkMpsHighSpeed);
                    CHECK(cfg[pos + 3u] == 0x02u);
                }
            }
            if (addr == 0x81u || addr == 0x83u) {
                CHECK(cfg[pos + 3u] == 0x03u);
                CHECK(mps == kUsbNotifyMps);
                CHECK(cfg[pos + 6u] == kUsbNotifyIntervalHighSpeed);
            }
        }
        pos += l;
    }
    CHECK(pos == len);
    CHECK(iads == 2u && ifaces == 4u && eps == 6u);
    for (UINT32 k = 0u; k < 4u; ++k) {
        CHECK(seenIf[k]);
    }
    for (UINT32 k = 0u; k < 6u; ++k) {
        CHECK(seenEp[k]);
    }

    /* Full speed: 64-byte bulk MPS; other-speed descriptor carries type 7. */
    len = usbBuildConfigDescriptor(cfg, sizeof(cfg), 7u, FALSE);
    CHECK(len == 141u && cfg[1] == 7u);
    pos = 0u;
    while (pos + 2u <= len) {
        const UINT32 l = cfg[pos];
        const UINT8 t = cfg[pos + 1u];
        if (l < 2u || pos + l > len) {
            break;
        }
        if (t == 5u && (cfg[pos + 2u] == 0x02u || cfg[pos + 2u] == 0x82u ||
                        cfg[pos + 2u] == 0x04u || cfg[pos + 2u] == 0x84u)) {
            CHECK((cfg[pos + 4u] | (cfg[pos + 5u] << 8)) == kUsbBulkMpsFullSpeed);
        }
        pos += l;
    }

    /* Strings: language ID, fixed strings only. */
    CHECK(usbStringCount() == 6u);
    len = usbBuildStringDescriptor(d, sizeof(d), 0u);
    CHECK(len == 4u && d[1] == 3u && d[2] == 0x09u && d[3] == 0x04u);
    len = usbBuildStringDescriptor(d, sizeof(d), 2u);
    CHECK(len == 2u + 2u * 15u);
    CHECK(d[0] == len && d[1] == 3u && d[2] == 'p' && d[4] == 'i');
    len = usbBuildStringDescriptor(d, sizeof(d), 4u);
    CHECK(len == 2u + 2u * 20u && d[1] == 3u);
    CHECK(usbBuildStringDescriptor(d, sizeof(d), 6u) == 0u);
    CHECK(usbBuildStringDescriptor(d, sizeof(d), 99u) == 0u);
}

static VOID Ep0Setup(UsbDwc3Ep0 *ep0, UINT8 bm, UINT8 req, UINT16 wValue, UINT16 wIndex,
                     UINT16 wLength, UsbEp0Response *out)
{
    UsbSetupPacket p;
    p.bmRequestType = bm;
    p.bRequest = req;
    p.wValue = wValue;
    p.wIndex = wIndex;
    p.wLength = wLength;
    usbEp0Setup(ep0, &p, out);
}

static VOID TestEp0Chapter9(void)
{
    UsbDwc3Ep0 ep0;
    UsbEp0Response r;
    static const UINT8 line[7] = { 0x80u, 0x25u, 0x00u, 0x00u, 0x00u, 0x00u, 0x08u };

    usbEp0Reset(&ep0);
    CHECK(ep0.phase == USB_EP0_IDLE && ep0.address == 0u && ep0.configuration == 0u);
    CHECK(ep0.stringLength[1] == 14u && ep0.stringLength[4] == 42u);

    /* GET_DESCRIPTOR device. */
    Ep0Setup(&ep0, 0x80u, 6u, 0x0100u, 0u, 64u, &r);
    CHECK(r.handled && r.hasData && r.dataIn && r.dataLength == 18u);
    CHECK(r.data != 0 && r.data[0] == 18u && r.data[1] == 1u);
    CHECK(ep0.phase == USB_EP0_DATA_IN);
    CHECK(usbEp0DataInComplete(&ep0, 8u) == FALSE);
    CHECK(usbEp0DataInComplete(&ep0, 10u) == TRUE);
    CHECK(ep0.phase == USB_EP0_STATUS_OUT);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(ep0.phase == USB_EP0_IDLE);

    /* GET_DESCRIPTOR with a short wLength clamps the reply. */
    Ep0Setup(&ep0, 0x80u, 6u, 0x0200u, 0u, 9u, &r);
    CHECK(r.hasData && r.dataLength == 9u && r.data[1] == 2u);
    CHECK(usbEp0DataInComplete(&ep0, 9u) == TRUE);
    usbEp0StatusComplete(&ep0, TRUE);

    /* Unsupported descriptor type stalls. */
    Ep0Setup(&ep0, 0x80u, 6u, 0x0500u, 0u, 64u, &r);
    CHECK(r.stall && ep0.phase == USB_EP0_STALL);
    CHECK(usbEp0Resync(&ep0) == TRUE && ep0.phase == USB_EP0_IDLE);

    /* SET_ADDRESS only takes effect after a successful status stage. */
    Ep0Setup(&ep0, 0x00u, 5u, 7u, 0u, 0u, &r);
    CHECK(r.handled && !r.hasData && r.statusIn && !r.stall);
    CHECK(ep0.address == 0u);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(ep0.address == 7u);
    Ep0Setup(&ep0, 0x00u, 5u, 9u, 0u, 0u, &r);
    usbEp0StatusComplete(&ep0, FALSE);
    CHECK(ep0.address == 7u);
    Ep0Setup(&ep0, 0x00u, 5u, 200u, 0u, 0u, &r);
    CHECK(r.stall);

    /* SET_CONFIGURATION 1 applies on status; GET_CONFIGURATION reflects it. */
    Ep0Setup(&ep0, 0x00u, 9u, 1u, 0u, 0u, &r);
    CHECK(r.handled && !r.hasData && r.statusIn);
    CHECK(ep0.configuration == 0u);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(ep0.configuration == 1u && usbEp0IsConfigured(&ep0));
    Ep0Setup(&ep0, 0x80u, 8u, 0u, 0u, 1u, &r);
    CHECK(r.hasData && r.dataLength == 1u && r.data[0] == 1u);
    usbEp0DataInComplete(&ep0, 1u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x00u, 9u, 2u, 0u, 0u, &r);
    CHECK(r.stall);
    usbEp0Resync(&ep0);

    /* GET_STATUS device / interface / endpoint. */
    Ep0Setup(&ep0, 0x80u, 0u, 0u, 0u, 2u, &r);
    CHECK(r.hasData && r.dataLength == 2u && r.data[0] == 0u && r.data[1] == 0u);
    usbEp0DataInComplete(&ep0, 2u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x81u, 0u, 0u, 0u, 2u, &r);
    CHECK(r.hasData && r.dataLength == 2u && r.data[0] == 0u);
    usbEp0DataInComplete(&ep0, 2u);
    usbEp0StatusComplete(&ep0, TRUE);

    /* SET_FEATURE / CLEAR_FEATURE ENDPOINT_HALT round-trip. */
    Ep0Setup(&ep0, 0x02u, 3u, 0u, 0x82u, 0u, &r);
    CHECK(r.handled && r.statusIn && !r.stall);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x82u, 0u, 0u, 0x82u, 2u, &r);
    CHECK(r.hasData && r.data[0] == 1u);
    usbEp0DataInComplete(&ep0, 2u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x02u, 1u, 0u, 0x82u, 0u, &r);
    CHECK(r.handled && r.statusIn);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x82u, 0u, 0u, 0x82u, 2u, &r);
    CHECK(r.hasData && r.data[0] == 0u);
    usbEp0DataInComplete(&ep0, 2u);
    usbEp0StatusComplete(&ep0, TRUE);
    /* Remote wakeup is not supported: SET_FEATURE stalls. */
    Ep0Setup(&ep0, 0x00u, 3u, 1u, 0u, 0u, &r);
    CHECK(r.stall);
    usbEp0Resync(&ep0);

    /* GET_INTERFACE / SET_INTERFACE alternate setting 0 only. */
    Ep0Setup(&ep0, 0x81u, 10u, 0u, 0u, 1u, &r);
    CHECK(r.hasData && r.dataLength == 1u && r.data[0] == 0u);
    usbEp0DataInComplete(&ep0, 1u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x01u, 11u, 0u, 1u, 0u, &r);
    CHECK(r.handled && r.statusIn);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x01u, 11u, 1u, 1u, 0u, &r);
    CHECK(r.stall);
    usbEp0Resync(&ep0);

    /* Vendor request stalls. */
    Ep0Setup(&ep0, 0x40u, 1u, 0u, 0u, 0u, &r);
    CHECK(r.stall && ep0.stallCount >= 5u);
    CHECK(usbEp0Resync(&ep0) == TRUE);

    /* CDC-ACM class requests on interface 0. */
    Ep0Setup(&ep0, 0x21u, 0x20u, 0u, 0u, 7u, &r);
    CHECK(r.handled && r.hasData && !r.dataIn && r.dataLength == 7u);
    CHECK(ep0.phase == USB_EP0_DATA_OUT);
    CHECK(usbEp0DataOut(&ep0, line, 7u) == TRUE);
    CHECK(ep0.phase == USB_EP0_STATUS_IN);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(ep0.ports[0].lineCoding[0] == 0x80u && ep0.ports[0].lineCoding[1] == 0x25u);
    CHECK(ep0.ports[0].lineCodingChanges == 1u);
    Ep0Setup(&ep0, 0xA1u, 0x21u, 0u, 0u, 7u, &r);
    CHECK(r.hasData && r.dataLength == 7u && memcmp(r.data, line, 7u) == 0);
    usbEp0DataInComplete(&ep0, 7u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0xA1u, 0x21u, 0u, 2u, 7u, &r);
    CHECK(r.hasData && r.dataLength == 7u);
    CHECK(r.data[0] == 0x00u && r.data[1] == 0xC2u && r.data[2] == 0x01u &&
          r.data[6] == 8u);
    usbEp0DataInComplete(&ep0, 7u);
    usbEp0StatusComplete(&ep0, TRUE);
    Ep0Setup(&ep0, 0x21u, 0x22u, 3u, 0u, 0u, &r);
    CHECK(r.handled && r.statusIn && !r.stall);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(ep0.ports[0].dtr && ep0.ports[0].rts && ep0.ports[0].open);
    CHECK(usbEp0PortOpen(&ep0) == TRUE);
    Ep0Setup(&ep0, 0x21u, 0x22u, 0u, 0u, 0u, &r);
    usbEp0StatusComplete(&ep0, TRUE);
    CHECK(!ep0.ports[0].open && usbEp0PortOpen(&ep0) == FALSE);
    /* Class request on the data interface (odd) stalls. */
    Ep0Setup(&ep0, 0xA1u, 0x21u, 0u, 1u, 7u, &r);
    CHECK(r.stall);
    usbEp0Resync(&ep0);
    /* Wrong wLength for SET_LINE_CODING stalls; a short OUT data write is refused. */
    Ep0Setup(&ep0, 0x21u, 0x20u, 0u, 0u, 5u, &r);
    CHECK(r.stall);
    usbEp0Resync(&ep0);
    Ep0Setup(&ep0, 0x21u, 0x20u, 0u, 0u, 7u, &r);
    CHECK(usbEp0DataOut(&ep0, line, 3u) == FALSE);
    CHECK(ep0.phase == USB_EP0_DATA_OUT);
    CHECK(usbEp0DataOut(&ep0, line, 7u) == TRUE);
    usbEp0StatusComplete(&ep0, TRUE);

    /* Bus reset clears address/configuration and closes the ports. */
    Ep0Setup(&ep0, 0x00u, 5u, 11u, 0u, 0u, &r);
    usbEp0StatusComplete(&ep0, TRUE);
    usbEp0BusReset(&ep0);
    CHECK(ep0.address == 0u && ep0.configuration == 0u && !usbEp0IsConfigured(&ep0));
    CHECK(ep0.busResets == 1u && ep0.phase == USB_EP0_IDLE);
    CHECK(ep0.ports[0].lineCodingChanges == 2u); /* line coding survives a bus reset */
}

static VOID TestEventRing(void)
{
    UINT32 ring[16];
    UsbDwc3EventRing er;
    UsbDwc3Event ev[4];

    memset(ring, 0, sizeof(ring));
    usbDwc3EventRingReset(&er, 64u); /* 4 events */
    CHECK(er.bytes == 64u && er.head == 0u);
    ring[0] = 1u | (USB_DWC3_DEVT_LINK_CHANGE << 8) | (5u << 16);
    ring[4] = 1u | (3u << 1) | (USB_DWC3_EVT_XFER_COMPLETE << 6) | (2u << 12) |
              (7u << 24);
    ring[5] = 0x00123456u;
    CHECK(usbDwc3EventRingConsume(&er, ring, 16u, ev, 4u) == 1u);
    CHECK(ev[0].isDevice && ev[0].deviceType == USB_DWC3_DEVT_LINK_CHANGE &&
          ev[0].deviceInfo == 5u);
    CHECK(er.head == 16u && er.consumed == 1u && er.events == 1u);
    CHECK(usbDwc3EventRingConsume(&er, ring, 32u, ev, 4u) == 2u);
    CHECK(!ev[0].isDevice && ev[0].endpoint == 3u &&
          ev[0].endpointEvent == USB_DWC3_EVT_XFER_COMPLETE && ev[0].status == 2u &&
          ev[0].command == 7u && ev[0].raw[1] == 0x00123456u);
    CHECK(er.head == 48u && er.consumed == 3u);
    CHECK(usbDwc3EventRingConsume(&er, ring, 16u, ev, 4u) == 1u);
    CHECK(er.head == 0u && er.consumed == 4u);
    /* maxEvents caps the pass; pendingBytes is clamped to the ring size. */
    CHECK(usbDwc3EventRingConsume(&er, ring, 64u, ev, 0u) == 0u);
    CHECK(usbDwc3EventRingConsume(&er, ring, 4096u, ev, 2u) == 2u);
    CHECK(er.head == 32u);
    usbDwc3EventRingReset(&er, 60u);
    CHECK(er.bytes == 48u);
}

static VOID TestTxFifo(void)
{
    UINT8 packets[5] = { 0u, 1u, 8u, 1u, 8u };
    UsbTxFifoPlan plan;

    CHECK(usbTxFifoWordBytes(64u << 8, 0u, FALSE) == 8u);
    CHECK(usbTxFifoWordBytes(64u << 8, 0x300u, TRUE) == 8u + 0x300u / 8u);
    CHECK(usbTxFifoRamWords(0u, 0x1234u << 16, 0x800u) == 0x800u);
    CHECK(usbTxFifoRamWords(BIT(23), 0x1234u << 16, 0x800u) == 0x1234u);

    plan = usbPlanTxFifos(packets, 5u, 0x0040u, 2048u, 8u, FALSE);
    CHECK(plan.error == 0);
    CHECK(plan.fifos == 5u && plan.begin == 64u && plan.end == 1238u);
    CHECK(plan.value[1] == ((64u << 16) | 66u));
    CHECK(plan.value[2] == ((130u << 16) | 521u));
    CHECK(plan.value[3] == ((651u << 16) | 66u));
    CHECK(plan.value[4] == ((717u << 16) | 521u));
    CHECK(plan.value[0] == 0u);

    plan = usbPlanTxFifos(packets, 5u, 0x0040u, 512u, 8u, FALSE);
    CHECK(plan.error != 0);
    plan = usbPlanTxFifos(packets, 5u, 0x0040u, 2048u, 7u, FALSE);
    CHECK(plan.error != 0);
    plan = usbPlanTxFifos(packets, 5u, 0x0000u, 2048u, 8u, FALSE);
    CHECK(plan.error != 0);
    plan = usbPlanTxFifos(0, 5u, 0x0040u, 2048u, 8u, FALSE);
    CHECK(plan.error != 0);
    /* DWC31: depth field is 15 bits (bit 15 is TXFRAMNUM). */
    plan = usbPlanTxFifos(packets, 5u, 0x9000u, 16384u, 8u, TRUE);
    CHECK(plan.error == 0 && plan.begin == 0x1000u);
}

static VOID TestWatchdogAndIdle(void)
{
    UsbDwc3Ep0 ep0;
    UsbDwc3Watchdog wd;
    UsbLinkActivity a;

    usbEp0Reset(&ep0);
    usbDwc3WatchdogReset(&wd, 1000u);
    CHECK(!wd.active && !wd.wedged && wd.resyncs == 0u);
    /* Disarmed watchdog never fires. */
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 9000000u, 500000u) == USB_RECOVERY_NONE);
    usbDwc3WatchdogArm(&wd, 1000u);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 1000u + 499999u, 500000u) ==
          USB_RECOVERY_NONE);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 1000u + 500000u, 500000u) ==
          USB_RECOVERY_RESYNC);
    CHECK(wd.resyncs == 1u && wd.recoveries == 1u && wd.consecutiveTimeouts == 1u);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 1000000u + 500000u, 500000u) ==
          USB_RECOVERY_SOFT_RESET);
    CHECK(wd.softResets == 1u && wd.recoveries == 2u && ep0.busResets == 1u);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 1500000u + 500000u, 500000u) ==
          USB_RECOVERY_WEDGED);
    CHECK(wd.wedged && wd.wedges == 1u);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 9000000u, 500000u) == USB_RECOVERY_WEDGED);
    usbDwc3WatchdogRecovered(&wd, 9000000u);
    CHECK(!wd.wedged && wd.consecutiveTimeouts == 0u);
    CHECK(usbDwc3WatchdogStep(&ep0, &wd, 9000000u + 500000u, 500000u) ==
          USB_RECOVERY_RESYNC);
    usbDwc3WatchdogDisarm(&wd);
    CHECK(!wd.active);

    memset(&a, 0, sizeof(a));
    a.sinceActivityMs = 1000u;
    a.sinceEventMs = 1000u;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_NO_HOST);
    CHECK(usbIdlePeriodMs(USB_IDLE_TIER_NO_HOST) == 250u);
    a.ep0Active = TRUE;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_BUSY);
    CHECK(usbIdlePeriodMs(USB_IDLE_TIER_BUSY) == 1u);
    a.ep0Active = FALSE;
    a.txPending = TRUE;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_BUSY);
    a.txPending = FALSE;
    a.sinceActivityMs = 199u;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_BUSY);
    a.sinceActivityMs = 200u;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_NO_HOST);
    a.configured = TRUE;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_CONFIGURED);
    CHECK(usbIdlePeriodMs(USB_IDLE_TIER_CONFIGURED) == 50u);
    a.portOpen = TRUE;
    CHECK(usbIdleTierOf(&a) == USB_IDLE_TIER_OPEN);
    CHECK(usbIdlePeriodMs(USB_IDLE_TIER_OPEN) == 20u);
    CHECK(usbIdleTierOf(0) == USB_IDLE_TIER_NO_HOST);
}

/* ============================================================================================
 * Stage 3: xHCI host, Apple DMA readback gate, role switch, loan machine
 * ============================================================================================ */

static UINT32 FakeDwcRd(VOID *ctx, UINT32 off)
{
    return FakeRd(ctx, USB_WIN_DWC3, off);
}

static VOID FakeDwcWr(VOID *ctx, UINT32 off, UINT32 value)
{
    FakeWr(ctx, USB_WIN_DWC3, off, value);
}

static QcomRegIo DwcIo(FakeHw *f)
{
    QcomRegIo io;
    io.ctx = f;
    io.rd32 = FakeDwcRd;
    io.wr32 = FakeDwcWr;
    io.udelay = FakeDelay;
    return io;
}

static UINT32 FindWrite(const FakeHw *f, UINT32 win, UINT32 off, UINT32 from)
{
    for (UINT32 i = from; i < f->writeLogCount; ++i) {
        if (f->writeLog[i] == ((win << 24) | (off & 0x00FFFFFFu))) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static VOID TestXhciHost(void)
{
    FakeHw f;
    QcomRegIo io;
    UsbXhciHost h;
    UsbDmaArena arena;
    const CHAR8 *err = 0;
    UsbAppleDmaReadback rb;
    XhciPortInfo ports[4];
    UINT32 count = 0u;

    FakeAlloc(&f);
    SeedHardware(&f);
    CHECK(AllocArena(&f) == TRUE);
    io = DwcIo(&f);

    /* --- bind validation --- */
    arena.cpu = f.arena;
    arena.phys = f.arenaPhys;
    arena.windowBase = f.arenaPhys;
    arena.windowBytes = kXhciArenaBytes;
    arena.bytes = kXhciArenaBytes;
    CHECK(usbXhciBind(&h, &io, &arena, &err) == TRUE);
    {
        UsbXhciHost h2;
        UsbDmaArena bad = arena;
        bad.windowBytes = 0u;
        CHECK(usbXhciBind(&h2, &io, &bad, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "dma-window") == 0);
        bad = arena;
        bad.phys = 0u;
        CHECK(usbXhciBind(&h2, &io, &bad, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "dma-phys-zero") == 0);
        bad = arena;
        bad.phys = arena.phys + 1u;
        CHECK(usbXhciBind(&h2, &io, &bad, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "dma-align") == 0);
        bad = arena;
        bad.cpu = 0;
        CHECK(usbXhciBind(&h2, &io, &bad, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "dma-arena-small") == 0);
    }

    /* --- capabilities --- */
    CHECK(usbXhciReadCapabilities(&h, &err) == TRUE);
    CHECK(h.caplength == 0x20u && h.opBase == 0x20u);
    CHECK(h.maxPorts == 4u && h.maxSlots == 16u && h.maxSlotsReported == 16u);
    CHECK(h.dboff == 0x2000u && h.rtsoff == 0x1000u && h.ac64);
    CHECK(h.scratchpads == 0u && h.erstMax == 1u);
    {
        UsbXhciHost h3;
        CHECK(usbXhciBind(&h3, &io, &arena, &err) == TRUE);
        f.hcsparams2 = 1u << 27; /* one scratchpad requested */
        CHECK(usbXhciReadCapabilities(&h3, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "scratchpads-unsupported") == 0);
        f.hcsparams2 = 0u;
        f.caplength = 0x10u;
        CHECK(usbXhciReadCapabilities(&h3, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "bad-caplength") == 0);
        f.caplength = 0x20u;
        f.hcsparams1 = 0u; /* zero ports/slots */
        CHECK(usbXhciReadCapabilities(&h3, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "bad-hcs1") == 0);
        f.hcsparams1 = (4u << 24) | 16u;
    }

    /* --- halt, HCRST and CNR polling --- */
    f.usbcmd = kXhciCmdRun;
    f.usbsts = 0u;
    CHECK(usbXhciHalt(&h, 1000u, &err) == TRUE);
    CHECK(h.halted && (f.usbsts & kXhciStsHalted) != 0u);
    CHECK(usbXhciResetController(&h, 1000u, &err) == TRUE);
    CHECK(h.resetDone && h.halted);
    CHECK((f.usbsts & kXhciStsCnr) == 0u);
    /* Reset refuses to run while the controller is not halted. */
    {
        UsbXhciHost h4;
        CHECK(usbXhciBind(&h4, &io, &arena, &err) == TRUE);
        CHECK(usbXhciReadCapabilities(&h4, &err) == TRUE);
        f.usbsts = 0u;
        CHECK(usbXhciResetController(&h4, 1000u, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "not-halted") == 0);
        f.usbsts = kXhciStsHalted;
    }

    /* --- rings: 64-bit registers written low dword first, then high dword --- */
    FakeResetCounts(&f);
    f.eventSlot = 0u;
    f.eventCycle = 1u;
    CHECK(usbXhciSetupRings(&h, &err) == TRUE);
    CHECK(h.ringsReady);
    {
        const UINT32 a30 = FindWrite(&f, USB_WIN_DWC3, 0x50u, 0u); /* op+DCBAAP */
        const UINT32 a34 = FindWrite(&f, USB_WIN_DWC3, 0x54u, 0u);
        const UINT32 a18 = FindWrite(&f, USB_WIN_DWC3, 0x38u, 0u); /* op+CRCR */
        const UINT32 a1c = FindWrite(&f, USB_WIN_DWC3, 0x3Cu, 0u);
        const UINT32 aE0 = FindWrite(&f, USB_WIN_DWC3, 0x1030u, 0u);
        const UINT32 aE1 = FindWrite(&f, USB_WIN_DWC3, 0x1034u, 0u);
        const UINT32 aD0 = FindWrite(&f, USB_WIN_DWC3, 0x1038u, 0u);
        const UINT32 aD1 = FindWrite(&f, USB_WIN_DWC3, 0x103Cu, 0u);
        CHECK(a30 != 0xFFFFFFFFu && a34 != 0xFFFFFFFFu && a30 < a34);
        CHECK(a18 != 0xFFFFFFFFu && a1c != 0xFFFFFFFFu && a18 < a1c);
        CHECK(aE0 != 0xFFFFFFFFu && aE1 != 0xFFFFFFFFu && aE0 < aE1);
        CHECK(aD0 != 0xFFFFFFFFu && aD1 != 0xFFFFFFFFu && aD0 < aD1);
    }
    CHECK(f.dcbaapLo == 0x40000000u && f.dcbaapHi == 0u);
    CHECK(f.erstbaLo == 0x40003000u && f.erstbaHi == 0u);
    CHECK(f.erdpLo == 0x40002000u && f.erdpHi == 0u);
    CHECK(f.config == h.maxSlots);
    {
        const UINT32 *cmd = (const UINT32 *)(const VOID *)(f.arena + kXhciCmdRingOff);
        const UINT32 *link = &cmd[(kXhciCmdTrbs - 1u) * 4u];
        const UINT32 *erst = (const UINT32 *)(const VOID *)(f.arena + kXhciErstOff);
        CHECK(link[0] == 0x40001000u && link[1] == 0u && link[2] == 0u);
        CHECK(((link[3] >> kXhciTrbTypeShift) & 0x3Fu) == kXhciTrbLink);
        CHECK((link[3] & kXhciTrbCycle) != 0u && (link[3] & kXhciTrbToggle) != 0u);
        CHECK(erst[0] == 0x40002000u && erst[1] == 0u && erst[2] == 0u);
        CHECK(erst[3] == kXhciEventTrbs);
    }

    /* --- start + No-Op: a failed completion code is rejected, then success --- */
    CHECK(usbXhciStart(&h, 1000u, &err) == TRUE);
    CHECK(h.running && !h.halted);
    f.noopCode = 0u;
    CHECK(usbXhciNoop(&h, 1000u, &err) == FALSE);
    CHECK(err != 0 && strcmp(err, "noop-failed") == 0);
    CHECK(h.noopCount == 0u && !h.noopDone);
    f.noopCode = 1u;
    CHECK(usbXhciNoop(&h, 1000u, &err) == TRUE);
    CHECK(h.noopDone && h.noopCount == 1u && h.eventCount == 2u);
    CHECK(f.doorbellCount == 2u);
    {
        const UINT32 *cmd = (const UINT32 *)(const VOID *)(f.arena + kXhciCmdRingOff);
        const UINT32 *ev = (const UINT32 *)(const VOID *)(f.arena + kXhciEventRingOff +
                                                          16u * 1u);
        CHECK(((cmd[3] >> kXhciTrbTypeShift) & 0x3Fu) == kXhciTrbNoopCmd);
        CHECK((cmd[3] & kXhciTrbCycle) != 0u && (cmd[3] & kXhciTrbIoc) != 0u);
        CHECK(ev[0] == 0x40001000u && ev[1] == 0u && ((ev[2] >> 24) & 0xFFu) == 1u);
        CHECK(((ev[3] >> kXhciTrbTypeShift) & 0x3Fu) == kXhciTrbCmdCompletion);
        /* ERDP was advanced past the consumed event, with EHB set. */
        CHECK(f.erdpLo == (0x40002000u + 16u * 2u + kXhciErdpEhb));
    }

    /* --- Apple DMA readback gate: CRCR reads 0 and is status-only --- */
    CHECK(usbXhciAppleDmaReadback(&h, &rb, &err) == TRUE);
    CHECK(rb.dcbaap == 0x40000000u && rb.erstba == 0x40003000u);
    CHECK(rb.crcr == 0u && rb.crcrZero && rb.crcrStatusOnly);
    CHECK(rb.dcbaapOk && rb.erstbaOk && rb.erdpOk && rb.ok && rb.error == 0);
    f.dcbaapLo = 0u;
    CHECK(usbXhciAppleDmaReadback(&h, &rb, &err) == FALSE);
    CHECK(!rb.dcbaapOk && rb.error != 0 && strcmp(rb.error, "apple-dma-dcbaap") == 0);
    f.dcbaapLo = 0x40000000u;
    f.erstbaLo = 0x12340000u;
    CHECK(usbXhciAppleDmaReadback(&h, &rb, &err) == FALSE);
    CHECK(!rb.erstbaOk && strcmp(rb.error, "apple-dma-erstba") == 0);
    f.erstbaLo = 0x40003000u;
    f.erdpLo = 0x40000000u;
    CHECK(usbXhciAppleDmaReadback(&h, &rb, &err) == FALSE);
    CHECK(!rb.erdpOk && strcmp(rb.error, "apple-dma-erdp") == 0);
    f.erdpLo = 0x40002000u + 16u * 2u + kXhciErdpEhb;

    /* --- PORTSC inspection and reset (never writes PED) --- */
    f.portsc[0] = kXhciPortCcs | kXhciPortPed | kXhciPortPp | (3u << 10);
    f.portsc[1] = kXhciPortCcs | kXhciPortPp | (4u << 5);
    f.portViolations = 0u;
    CHECK(usbXhciInspectPorts(&h, ports, 4u, &count, &err) == TRUE);
    CHECK(count == 4u);
    CHECK(ports[0].ccs && ports[0].ped && ports[0].pp && ports[0].speed == 3u);
    CHECK(ports[1].ccs && !ports[1].ped && ports[1].pls == 4u);
    CHECK(usbXhciResetPort(&h, 0u, 1000u, &ports[0], &err) == TRUE);
    CHECK(ports[0].ccs && ports[0].ped);
    CHECK(f.portViolations == 0u);
    CHECK(usbXhciResetPort(&h, 2u, 1000u, &ports[2], &err) == TRUE);
    CHECK(ports[2].ccs == FALSE && ports[2].ped == FALSE); /* not connected: no reset */
    CHECK(usbXhciResetPort(&h, 9u, 1000u, &ports[0], &err) == FALSE);
    CHECK(err != 0 && strcmp(err, "port-index") == 0);

    /* --- stop --- */
    CHECK(usbXhciStop(&h, 1000u, &err) == TRUE);
    CHECK(h.halted && !h.running);

    /* --- No-Op timeout when the controller never answers --- */
    {
        UsbXhciHost h5;
        CHECK(usbXhciBind(&h5, &io, &arena, &err) == TRUE);
        CHECK(usbXhciReadCapabilities(&h5, &err) == TRUE);
        f.usbsts = kXhciStsHalted;
        f.eventSlot = 0u;
        f.eventCycle = 1u;
        CHECK(usbXhciHalt(&h5, 1000u, &err) == TRUE);
        CHECK(usbXhciResetController(&h5, 1000u, &err) == TRUE);
        CHECK(usbXhciSetupRings(&h5, &err) == TRUE);
        CHECK(usbXhciStart(&h5, 1000u, &err) == TRUE);
        f.suppressDoorbell = TRUE;
        CHECK(usbXhciNoop(&h5, 1000u, &err) == FALSE);
        CHECK(err != 0 && strcmp(err, "noop-timeout") == 0);
        f.suppressDoorbell = FALSE;
    }
    FakeFree(&f);
}

/* ---- role switch fixture ---- */

struct RoleFixture {
    UINT32 *dwc;
    UINT32 *qmp;
    UINT32 *gcc;
    BOOL glue;
    BOOL phy;
    BOOL repeaterOk;
    BOOL quiesceOk;
    UINT32 repeaterCalls;
    BOOL repeaterForce;
    UINT32 quiesceCalls;
};

struct RoleWin {
    RoleFixture *f;
    UINT32 which; /* 0 dwc, 1 qmp, 2 gcc */
    UINT32 *mem;
    UINT32 words;
};

static UINT32 RoleRd(VOID *ctx, UINT32 off)
{
    RoleWin *w = (RoleWin *)ctx;
    if (w->which == 0u && off == USB_DWC3_GSTS) {
        const UINT32 role = usbDwc3Role(w->mem[USB_DWC3_GCTL / 4u]);
        return (w->mem[off / 4u] & ~3u) | ((role == USB_DWC3_ROLE_HOST) ? 1u : 0u);
    }
    if (w->which == 0u && off == USB_DWC3_GSNPSID) {
        return 0x5533D93Cu;
    }
    if (w->which == 0u && off == USB_DWC3_GVERSION) {
        return 0x3139302Au;
    }
    return (off / 4u < w->words) ? w->mem[off / 4u] : 0u;
}

static VOID RoleWr(VOID *ctx, UINT32 off, UINT32 value)
{
    RoleWin *w = (RoleWin *)ctx;
    if (off / 4u < w->words) {
        w->mem[off / 4u] = value;
    }
}

static BOOL RoleHookGlue(VOID *ctx)
{
    return ((RoleFixture *)ctx)->glue;
}

static BOOL RoleHookPhy(VOID *ctx)
{
    return ((RoleFixture *)ctx)->phy;
}

static BOOL RoleHookRepeater(VOID *ctx, BOOL force)
{
    RoleFixture *f = (RoleFixture *)ctx;
    f->repeaterCalls++;
    f->repeaterForce = force;
    return f->repeaterOk;
}

static BOOL RoleHookQuiesce(VOID *ctx)
{
    RoleFixture *f = (RoleFixture *)ctx;
    f->quiesceCalls++;
    return f->quiesceOk;
}

static VOID RoleFixtureInit(RoleFixture *f, RoleWin *dwcWin, RoleWin *qmpWin, QcomRegIo *dwcIo,
                            QcomRegIo *qmpIo)
{
    memset(f, 0, sizeof(*f));
    f->dwc = (UINT32 *)calloc(0xF9000u / 4u, sizeof(UINT32));
    f->qmp = (UINT32 *)calloc(0x4000u / 4u, sizeof(UINT32));
    f->gcc = (UINT32 *)calloc(0x1000u / 4u, sizeof(UINT32));
    if (f->dwc == 0 || f->qmp == 0 || f->gcc == 0) {
        printf("out of memory\n");
        exit(2);
    }
    f->glue = TRUE;
    f->phy = TRUE;
    f->repeaterOk = TRUE;
    f->quiesceOk = TRUE;
    f->dwc[USB_DWC3_GCTL / 4u] =
        USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_DEVICE);
    dwcWin->f = f;
    dwcWin->which = 0u;
    dwcWin->mem = f->dwc;
    dwcWin->words = 0xF9000u / 4u;
    qmpWin->f = f;
    qmpWin->which = 1u;
    qmpWin->mem = f->qmp;
    qmpWin->words = 0x4000u / 4u;
    memset(dwcIo, 0, sizeof(*dwcIo));
    memset(qmpIo, 0, sizeof(*qmpIo));
    dwcIo->ctx = dwcWin;
    dwcIo->rd32 = RoleRd;
    dwcIo->wr32 = RoleWr;
    qmpIo->ctx = qmpWin;
    qmpIo->rd32 = RoleRd;
    qmpIo->wr32 = RoleWr;
}

static VOID RoleFixtureFree(RoleFixture *f)
{
    free(f->dwc);
    free(f->qmp);
    free(f->gcc);
    f->dwc = 0;
    f->qmp = 0;
    f->gcc = 0;
}

static VOID TestRoleSwitch(void)
{
    RoleFixture f;
    RoleWin dwcWin, qmpWin;
    QcomRegIo dwcIo, qmpIo;
    UsbHostSwitchHooks hooks;
    UsbRoleSwitchResult r;

    RoleFixtureInit(&f, &dwcWin, &qmpWin, &dwcIo, &qmpIo);
    memset(&hooks, 0, sizeof(hooks));
    hooks.ctx = &f;
    hooks.glueClocked = RoleHookGlue;
    hooks.phyReady = RoleHookPhy;
    hooks.forceRepeater19m2 = RoleHookRepeater;
    hooks.gadgetQuiesce = RoleHookQuiesce;

    /* Glue off: fail closed with no GCTL/QSCRATCH/QMP stores. */
    f.glue = FALSE;
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_NORMAL, 1000u, 50u,
                              &r) == FALSE);
    CHECK(r.error != 0 && strcmp(r.error, "glue-off") == 0);
    CHECK(!r.glueOk && r.stores == 0u);
    CHECK(usbDwc3Role(f.dwc[USB_DWC3_GCTL / 4u]) == USB_DWC3_ROLE_DEVICE);
    CHECK(f.repeaterCalls == 0u && f.quiesceCalls == 0u);
    f.glue = TRUE;

    /* PHY not ready: fail before anything. */
    f.phy = FALSE;
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_NORMAL, 1000u, 50u,
                              &r) == FALSE);
    CHECK(r.error != 0 && strcmp(r.error, "phy-off") == 0);
    CHECK(r.stores == 0u && f.repeaterCalls == 0u);
    f.phy = TRUE;

    /* Repeater EE0 gate refuses: NOTHING else is touched (fail-closed). */
    f.repeaterOk = FALSE;
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_NORMAL, 1000u, 50u,
                              &r) == FALSE);
    CHECK(r.error != 0 && strcmp(r.error, "repeater-refused") == 0);
    CHECK(r.qmpOk);
    CHECK(!r.repeaterOk && !r.quiesced && !r.gctlOk);
    CHECK(f.repeaterCalls == 1u && f.quiesceCalls == 0u);
    CHECK(usbDwc3Role(f.dwc[USB_DWC3_GCTL / 4u]) == USB_DWC3_ROLE_DEVICE);
    CHECK(f.dwc[USB_DWC3_QSCRATCH_GENERAL_CFG / 4u] == 0u);
    f.repeaterOk = TRUE;

    /* Gadget halt unconfirmed: GCTL untouched. */
    f.quiesceOk = FALSE;
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_NORMAL, 1000u, 50u,
                              &r) == FALSE);
    CHECK(r.error != 0 && strcmp(r.error, "gadget-halt") == 0);
    CHECK(!r.quiesced && !r.gctlOk);
    CHECK(usbDwc3Role(f.dwc[USB_DWC3_GCTL / 4u]) == USB_DWC3_ROLE_DEVICE);
    f.quiesceOk = TRUE;

    /* Successful switch to host: QSCRATCH UTMI-as-PIPE, QMP orientation, repeater on. */
    f.repeaterCalls = 0u;
    f.quiesceCalls = 0u;
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_REVERSE, 1000u, 50u,
                              &r) == TRUE);
    CHECK(r.ok && r.glueOk && r.phyOk && r.qmpOk && r.repeaterOk && r.quiesced &&
          r.muxOk && r.gctlOk && r.curmodOk);
    CHECK(r.stores > 0u);
    CHECK(f.repeaterCalls == 1u && f.repeaterForce == TRUE && f.quiesceCalls == 1u);
    CHECK(usbDwc3Role(f.dwc[USB_DWC3_GCTL / 4u]) == USB_DWC3_ROLE_HOST);
    {
        const UINT32 g = f.dwc[USB_DWC3_QSCRATCH_GENERAL_CFG / 4u];
        CHECK((g & USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL) != 0u);
        CHECK((g & USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW) != 0u);
        CHECK((g & USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS) == 0u);
        CHECK((g & USB_DWC3_QS_GCFG_UTMI_MUX_CLEAR) == 0u);
    }
    CHECK(f.qmp[USB_QMP_COM_TYPEC / 4u] ==
          (2u | USB_QMP_COM_TYPEC_VAL));
    CHECK(f.qmp[USB_QMP_COM_MODE / 4u] == 3u); /* DP | USB3 lanes */

    /* Device switch restores role, QSCRATCH and the 19.2 MHz force. */
    f.repeaterCalls = 0u;
    CHECK(usbRoleSwitchToDevice(&dwcIo, &hooks, 1000u, 50u, &r) == TRUE);
    CHECK(r.ok && r.gctlOk && r.curmodOk && r.repeaterOk);
    CHECK(usbDwc3Role(f.dwc[USB_DWC3_GCTL / 4u]) == USB_DWC3_ROLE_DEVICE);
    CHECK(f.repeaterCalls == 1u && f.repeaterForce == FALSE);
    CHECK((f.dwc[USB_DWC3_QSCRATCH_GENERAL_CFG / 4u] &
           (USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL |
            USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW)) == 0u);

    /* The repeater release is the last confirmation: a refusal reports failure even
     * though GCTL already moved back to device (the driver then pins). */
    CHECK(usbRoleSwitchToHost(&dwcIo, &qmpIo, &hooks, USBC_ORIENT_NORMAL, 1000u, 50u,
                              &r) == TRUE);
    f.repeaterOk = FALSE;
    CHECK(usbRoleSwitchToDevice(&dwcIo, &hooks, 1000u, 50u, &r) == FALSE);
    CHECK(r.error != 0 && strcmp(r.error, "repeater-restore") == 0);
    RoleFixtureFree(&f);
}

/* ---- pure loan machine ---- */

static UsbLoanInputs LoanInputs(void)
{
    UsbLoanInputs in;
    memset(&in, 0, sizeof(in));
    in.observerFresh = TRUE;
    in.connected = TRUE;
    in.role = USBC_ROLE_HOST;
    in.snapshotGeneration = 3u;
    return in;
}

static VOID TestLoanMachine(void)
{
    UsbLoanMachine m;
    UsbLoanInputs in = LoanInputs();
    UsbLoanMachine fresh;

    /* Handoff locked: no host loan, ever. */
    memset(&fresh, 0, sizeof(fresh));
    usbLoanReset(&fresh, 2u, FALSE);
    CHECK(fresh.state == USB_LOAN_LOCKED && !fresh.pinned);
    CHECK(usbLoanCanBeginHost(&fresh, &in) == FALSE);
    usbLoanBeginHost(&fresh, 0u, 1000u);
    CHECK(fresh.state == USB_LOAN_LOCKED && fresh.loansStarted == 0u);

    /* Mode 0 (device only) never begins a host loan. */
    memset(&fresh, 0, sizeof(fresh));
    usbLoanReset(&fresh, 0u, TRUE);
    CHECK(fresh.state == USB_LOAN_DEVICE);
    CHECK(usbLoanCanBeginHost(&fresh, &in) == FALSE);

    /* Eligibility gates. */
    memset(&fresh, 0, sizeof(fresh));
    usbLoanReset(&fresh, 2u, TRUE);
    CHECK(usbLoanCanBeginHost(&fresh, &in) == TRUE);
    {
        UsbLoanInputs bad = in;
        bad.observerFresh = FALSE;
        CHECK(usbLoanCanBeginHost(&fresh, &bad) == FALSE);
        bad = in;
        bad.connected = FALSE;
        CHECK(usbLoanCanBeginHost(&fresh, &bad) == FALSE);
        bad = in;
        bad.role = USBC_ROLE_DEVICE;
        CHECK(usbLoanCanBeginHost(&fresh, &bad) == FALSE);
        bad = in;
        bad.altModeActive = TRUE;
        CHECK(usbLoanCanBeginHost(&fresh, &bad) == FALSE);
        bad = in;
        bad.portEventRoleLost = TRUE;
        CHECK(usbLoanCanBeginHost(&fresh, &bad) == FALSE);
    }

    /* Bounded loan: deadline expiry starts the ordered teardown. */
    memset(&m, 0, sizeof(m));
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 1000000ULL, 1000u);
    CHECK(m.state == USB_LOAN_HOST && m.deadlineUs == 2000000ULL);
    CHECK(usbLoanHostActive(&m));
    in.nowUs = 1500000ULL;
    CHECK(usbLoanEvaluate(&m, &in) == USB_LOAN_END_NONE);
    CHECK(m.state == USB_LOAN_HOST);
    in.nowUs = 2000000ULL;
    CHECK(usbLoanEvaluate(&m, &in) == USB_LOAN_END_DEADLINE);
    CHECK(m.state == USB_LOAN_RETURNING && m.endReason == USB_LOAN_END_DEADLINE);
    CHECK(m.teardownStep == USB_TEARDOWN_DEVICE_HALT && m.teardowns == 1u);
    CHECK(usbLoanTeardownNext(&m) == USB_TEARDOWN_DEVICE_HALT);
    /* Out-of-order confirmation is refused and changes nothing. */
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_HOST_STOP, TRUE) == FALSE);
    CHECK(m.teardownStep == USB_TEARDOWN_DEVICE_HALT);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_DEVICE_HALT, TRUE) == TRUE);
    CHECK(m.teardownStep == USB_TEARDOWN_HOST_STOP);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_HOST_STOP, TRUE) == TRUE);
    CHECK(m.teardownStep == USB_TEARDOWN_XHCI_RESET);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_XHCI_RESET, TRUE) == TRUE);
    CHECK(m.teardownStep == USB_TEARDOWN_DEVICE_ROLE);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_DEVICE_ROLE, TRUE) == TRUE);
    CHECK(m.teardownStep == USB_TEARDOWN_GADGET_RECLAIM);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_GADGET_RECLAIM, TRUE) == TRUE);
    CHECK(m.state == USB_LOAN_DEVICE && m.teardownStep == USB_TEARDOWN_DONE);
    CHECK(m.loansStarted == 1u && m.loansCompleted == 1u && m.pinned == FALSE);
    CHECK(usbLoanCanBeginHost(&m, &in) == TRUE);

    /* Unplug / role loss / observer loss / alt mode / port-event loss reasons. */
    in = LoanInputs();
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = in;
        x.connected = FALSE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_UNPLUG);
        CHECK(m.state == USB_LOAN_RETURNING && m.endReason == USB_LOAN_END_UNPLUG);
    }
    usbLoanReset(&m, 2u, TRUE);
    in.nowUs = 0u;
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = in;
        x.role = USBC_ROLE_DEVICE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_ROLE_LOSS);
    }
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = in;
        x.observerFresh = FALSE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_OBSERVER_LOSS);
    }
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = in;
        x.altModeActive = TRUE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_ROLE_LOSS);
    }
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = in;
        x.portEventRoleLost = TRUE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_ROLE_LOSS);
    }
    /* Evaluate does not act while the loan is not in HOST. */
    usbLoanReset(&m, 2u, TRUE);
    in = LoanInputs();
    CHECK(usbLoanEvaluate(&m, &in) == USB_LOAN_END_NONE);
    CHECK(m.state == USB_LOAN_DEVICE);

    /* An unconfirmed teardown step pins the controller for good. */
    usbLoanBeginHost(&m, 0u, 5000u);
    {
        UsbLoanInputs x = LoanInputs();
        x.connected = FALSE;
        CHECK(usbLoanEvaluate(&m, &x) == USB_LOAN_END_UNPLUG);
    }
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_DEVICE_HALT, TRUE) == TRUE);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_HOST_STOP, FALSE) == FALSE);
    CHECK(m.pinned && m.state == USB_LOAN_PINNED && m.loansPinned == 1u);
    CHECK(usbLoanIsPinned(&m));
    CHECK(usbLoanCanBeginHost(&m, &in) == FALSE);
    usbLoanBeginHost(&m, 0u, 5000u);
    CHECK(m.state == USB_LOAN_PINNED && m.loansStarted == 1u);
    CHECK(usbLoanEvaluate(&m, &in) == USB_LOAN_END_NONE);
    CHECK(usbLoanTeardownStepDone(&m, USB_TEARDOWN_DEVICE_HALT, TRUE) == FALSE);
    CHECK(usbLoanTeardownNext(&m) == USB_TEARDOWN_DONE);
    /* Only a driver reset (next boot) clears the pin. */
    usbLoanReset(&m, 2u, TRUE);
    CHECK(!usbLoanIsPinned(&m) && m.state == USB_LOAN_DEVICE);

    /* Budget default/clamp. */
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 0u);
    CHECK(m.budgetMs == USB_LOAN_DEFAULT_BUDGET_MS && m.deadlineUs == 60000000ULL);
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 0xFFFFFFFFu);
    CHECK(m.budgetMs == USB_LOAN_MAX_BUDGET_MS && m.deadlineUs == 3600000000ULL);

    /* Abort only returns an untouched host attempt to device without pinning. */
    usbLoanReset(&m, 2u, TRUE);
    usbLoanBeginHost(&m, 0u, 5000u);
    usbLoanAbortHost(&m);
    CHECK(m.state == USB_LOAN_DEVICE && !m.pinned && m.endReason == USB_LOAN_END_NONE);
    CHECK(m.deadlineUs == 0u);

    CHECK(strcmp(usbLoanStateName(USB_LOAN_LOCKED), "locked") == 0);
    CHECK(strcmp(usbLoanEndReasonName(USB_LOAN_END_DEADLINE), "deadline") == 0);
    CHECK(strcmp(usbTeardownStepName(USB_TEARDOWN_DEVICE_ROLE), "device-role") == 0);
}

/* ============================================================================================
 * Stage 3 driver integration
 * ============================================================================================ */

#define USB3_ARGS "piano-usb=3 piano-usb-mode=2 piano-usb-handoff=1"

static VOID TestStage3ManualLoanPins(void)
{
    FakeHw f;
    UsbHostStatus h;
    UsbLoanStatus l;
    UsbStatus st;
    UsbDeviceStatus d;

    FakeAlloc(&f);
    Reseed(&f);
    CHECK(AllocArena(&f) == TRUE);
    CHECK(DriverInit(&f, USB3_ARGS) == TRUE);
    CHECK(usb_stage() == DRV_STAGE_ACTIVE);
    CHECK(usb_get_device(&d) == TRUE && d.ready && d.smmuOk && d.dmaReady);
    CHECK(usb_get_host(&h) == TRUE && !h.attempted && !h.ready);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.mode == 2u && l.handoffAllowed && l.state == USB_LOAN_DEVICE && !l.pinned);
    CHECK(usb_handoff_acquire(5000u) == TRUE);
    CHECK(usb_get_host(&h) == TRUE);
    CHECK(h.attempted && h.ready && !h.failed && h.error == 0);
    CHECK(h.roleSwitchOk && h.glueOk && h.phyOk && h.repeaterOk);
    CHECK(h.roleSwitchStores > 0u);
    CHECK(h.noopDone && h.noopCount == 1u);
    CHECK(h.appleGateOk && h.crcrZero);
    CHECK(h.caplength == 0x20u && h.maxPorts == 4u && h.maxSlots == 16u);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_HOST && l.budgetMs == 5000u && l.loansStarted == 1u &&
          l.loansCompleted == 0u && !l.pinned && l.manualLease);
    CHECK(usbDwc3Role(f.w[USB_WIN_DWC3][USB_DWC3_GCTL / 4u]) ==
          USB_DWC3_ROLE_HOST);
    CHECK(usb_get_status(&st) == TRUE && st.role == USBC_ROLE_HOST &&
          st.hostReady && !st.hostFailed && st.loanState == USB_LOAN_HOST);

    /* Break the glue clocks: the ordered teardown cannot confirm DEVICE_ROLE. */
    f.w[USB_WIN_GCC][USB_GCC_MASTER_CLK / 4u] = 0x80000001u;
    CHECK(usb_handoff_release() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_PINNED && l.pinned);
    CHECK(l.endReason == USB_LOAN_END_RELEASE);
    CHECK(l.teardownStep == USB_TEARDOWN_DONE);
    CHECK(l.loansPinned == 1u && l.loansCompleted == 0u);
    CHECK(usb_get_host(&h) == TRUE && !h.ready);
    CHECK(usb_handoff_acquire(1000u) == FALSE);
    /* Even after the clocks recover the controller stays pinned (rest of the boot). */
    f.w[USB_WIN_GCC][USB_GCC_MASTER_CLK / 4u] = 1u;
    for (UINT32 i = 0u; i < 4u; ++i) {
        (void)usb_poll();
    }
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_PINNED && l.pinned && l.loansPinned == 1u);
    CHECK(usb_get_status(&st) == TRUE);
    CHECK(st.loanPinned && st.loanState == USB_LOAN_PINNED);
    CHECK(usb_handoff_acquire(1000u) == FALSE);
    CHECK(usb_handoff_release() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE && l.state == USB_LOAN_PINNED);

    /* A driver reset (new boot) clears the latch. */
    usb_reset();
    CHECK(usb_stage() == DRV_STAGE_INERT);
    FakeFree(&f);
}

static VOID TestStage3AutoLoanCleanTeardown(void)
{
    FakeHw f;
    UsbHostStatus h;
    UsbLoanStatus l;
    UsbStatus st;
    UsbcConnectorSnapshot snap;
    UsbcPortEvent ev;
    UsbDeviceStatus dev;

    FakeAlloc(&f);
    Reseed(&f);
    CHECK(AllocArena(&f) == TRUE);
    CHECK(DriverInit(&f, USB3_ARGS) == TRUE);
    CHECK(usb_get_host(&h) == TRUE && !h.attempted);

    /* Observer snapshot says "host role, cable in": the loan begins automatically. */
    memset(&snap, 0, sizeof(snap));
    snap.valid = TRUE;
    snap.connectorId = 0u;
    snap.connected = TRUE;
    snap.role = USBC_ROLE_HOST;
    snap.orientation = USBC_ORIENT_NORMAL;
    snap.updatedContinuousUs = 1000000ULL;
    snap.generation = 7u;
    f.clockUs = 1000000ULL;
    CHECK(usb_adsp_snapshot(&snap) == TRUE);
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_HOST && l.loansStarted == 1u && !l.pinned);
    CHECK(l.budgetMs == USB_LOAN_DEFAULT_BUDGET_MS);
    CHECK(l.deadlineUs == 1000000ULL + 60000000ULL);
    CHECK(usb_get_host(&h) == TRUE && h.ready && h.noopDone);
    CHECK(usb_get_status(&st) == TRUE);
    CHECK(st.haveSnapshot && st.snapshotValid && st.snapshotFresh &&
          st.snapshotConnected && st.snapshotRole == USBC_ROLE_HOST);
    CHECK(st.snapshotGeneration == 7u && !st.observerLost);

    /* Unplug: strict ordered teardown completes and returns to device mode. */
    snap.connected = FALSE;
    snap.generation = 8u;
    snap.updatedContinuousUs = 1000000ULL;
    f.clockUs = 1000000ULL;
    CHECK(usb_adsp_snapshot(&snap) == TRUE);
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_DEVICE && !l.pinned);
    CHECK(l.endReason == USB_LOAN_END_UNPLUG);
    CHECK(l.loansCompleted == 1u && l.loansPinned == 0u && l.teardowns == 1u);
    CHECK(l.teardownStep == USB_TEARDOWN_DONE);
    CHECK(usb_get_host(&h) == TRUE && !h.ready && !h.failed);
    CHECK(usbDwc3Role(f.w[USB_WIN_DWC3][USB_DWC3_GCTL / 4u]) ==
          USB_DWC3_ROLE_DEVICE);
    CHECK(usb_get_status(&st) == TRUE && st.role == USBC_ROLE_DEVICE);
    /* The repeater's host-only 19.2 MHz force was released (EE0 write). */
    CHECK((f.spmiRegs[2][0xE8] & USB_REPEATER_FORCE_19P2) == 0u);
    CHECK((f.spmiRegs[2][0xED] & USB_REPEATER_FORCE_19P2) == 0u);

    /* A manual lease works after the clean return; a port event drops the host role. */
    snap.valid = FALSE; /* observer gone: the manual PFN acquire becomes the witness */
    snap.generation = 9u;
    CHECK(usb_adsp_snapshot(&snap) == TRUE);
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE && l.state == USB_LOAN_DEVICE);
    CHECK(usb_handoff_acquire(2000u) == TRUE);
    CHECK(usb_get_loan(&l) == TRUE && l.state == USB_LOAN_HOST && l.manualLease);
    memset(&ev, 0, sizeof(ev));
    ev.connectorId = 0u;
    ev.orientation = USBC_ORIENT_NORMAL;
    ev.muxMode = USBC_MUX_USB_ONLY;
    ev.generation = 9u;
    CHECK(usb_adsp_port_event(&ev) == TRUE);
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE && l.state == USB_LOAN_HOST);
    ev.muxMode = USBC_MUX_DP_4LANE;
    ev.altModeActive = TRUE;
    ev.generation = 10u;
    CHECK(usb_adsp_port_event(&ev) == TRUE);
    CHECK(usb_poll() == TRUE);
    CHECK(usb_get_loan(&l) == TRUE);
    CHECK(l.state == USB_LOAN_DEVICE && !l.pinned);
    CHECK(l.endReason == USB_LOAN_END_ROLE_LOSS);
    CHECK(l.loansCompleted == 2u && l.loansPinned == 0u);
    CHECK(usb_get_device(&dev) == TRUE);

    FakeFree(&f);
}

/* ============================================================================================ */

int main(void)
{
    TestStage0();
    TestStage1Survey();
    TestStage1Gates();
    TestReservedGpioGuard();
    TestOrientationWitnesses();
    TestStage2BringUp();
    TestStage2CoreInitFailClosed();
    TestSmmuGuard();
    TestDescriptors();
    TestEp0Chapter9();
    TestEventRing();
    TestTxFifo();
    TestWatchdogAndIdle();
    TestXhciHost();
    TestRoleSwitch();
    TestLoanMachine();
    TestStage3ManualLoanPins();
    TestStage3AutoLoanCleanTeardown();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
