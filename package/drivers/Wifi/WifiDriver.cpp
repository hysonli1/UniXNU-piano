/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiDriver.cpp — L3 WCN7860 Wi-Fi (17cb:110e on PCIe0) staged driver.
 *
 * Zero heap, zero static constructors (all state is zero-initialized .bss), zero libc.
 * Stage 0 is inert; stage 1 issues only loads (plus the SPMI observer read commands);
 * stage 2 brings the PCIe0 link up through the L1 QcomPcieRc / QcomAppsSmmu /
 * QcomBusArbiter APIs; stage 3 boots the runtime firmware over MHI and drives the
 * QMI/CE/WMI link model.  Every failure after hardware has been touched runs the
 * fail-closed teardown (PERST# asserted, WLAN_EN low, rails released).
 */
#include "types.h"
#include "WifiDriver.h"
#include "pcie/QcomPcieRc.h"
#include "smmu/QcomAppsSmmu.h"
#include "arbiter/QcomBusArbiter.h"
#include "spmi/QcomSpmiV7.h"
#include "rpmh/QcomRpmh.h"
#include "clk/QcomClk.h"

namespace {

constexpr UINT32 kArbiterTag = QCOM_ARBITER_TAG('W', 'I', 'F', 'I');
constexpr UINT64 kSpmiLockTicks = 384000ULL;   /* 20 ms at 19.2 MHz */
constexpr UINT64 kGccLockTicks = 384000ULL;
constexpr UINT64 kRpmhLockTicks = 384000ULL;
constexpr UINT32 kRpmhTimeoutUs = 100000u;
constexpr UINT32 kRpmhPollUs = 10u;
constexpr UINT32 kSpmiTries = 4u;
constexpr UINT32 kRcgTimeoutUs = 1000u;
constexpr UINT32 kRcgPollUs = 10u;
constexpr UINT32 kEndpointPollLimitMs = WIFI_ENDPOINT_ANSWER_MS;
constexpr UINT32 kEndpointPollUs = 10000u;
constexpr UINT32 kSmrValidBit = 0x80000000u;
constexpr UINT32 kSmrMaskShift = 16u;
constexpr UINT32 kS2crTypeShift = 16u;
constexpr UINT32 kS2crTypeMask = 3u;
constexpr UINT32 kS2crFault = 2u << 16;
constexpr UINT32 kCbSctlr = 0x0000u;
constexpr UINT32 kCbTlbAll = 0x0618u;
constexpr UINT32 kCbTlbSync = 0x07F0u;
constexpr UINT32 kCbTlbStatus = 0x07F4u;
constexpr UINT32 kSmmuCbDescOffsetBase = 0x1000u;
constexpr UINT32 kSmmuCba2rOffsetBase = 0x1800u;
constexpr UINT32 kSmmuSmrBase = 0x0800u;
constexpr UINT32 kSmmuS2crBase = 0x0C00u;
constexpr UINT32 kSmmuCbarValue = 0x00010000u; /* stage-1 context, stage-2 bypass */
constexpr UINT32 kSmmuTlbPollLimit = 100000u;
constexpr UINT32 kPerstLowUs = WIFI_PERST_LOW_MS * 1000u;
constexpr UINT32 kBarMinAlign = 0x10000u;
constexpr UINT32 kNoSlot = 0xFFFFFFFFu;

struct RegCtx {
    const WifiOps *ops;
    UINT32 window;
    UINT32 bias;
};

struct RegIo {
    QcomRegIo io;
    RegCtx ctx;
};

struct DriverState {
    BOOL initialized;
    const WifiOps *ops;
    DriverStage stage;
    UINT32 gen;
    UINT64 nowUs;
    UINT32 pollCount;
    UINT32 surveyRuns;

    /* read-only survey */
    WifiSurvey survey;
    BOOL spmiReady;

    /* register bindings */
    RegIo gcc;
    RegIo rsc;
    RegIo smmu;
    QcomSpmiIo spmi;
    QcomBusArbiter *arb;
    QcomRpmhTcsLayout rscLayout;
    BOOL rscReady;

    /* stage 2 bring-up */
    BOOL bringupAttempted;
    BOOL bringupOk;
    const CHAR8 *error;
    BOOL hwOwned;
    BOOL railsAcquired;
    BOOL railsVoted;
    UINT32 railsEnabled;
    WifiRailStatus rails[WIFI_RAIL_COUNT];
    UINT32 railAddress[WIFI_RAIL_COUNT];
    BOOL smmuInit;
    BOOL smmuBypassOk;
    BOOL bypassOwnedSmr;
    BOOL bypassReused;
    UINT32 bypassSlot;
    UINT32 bypassBank;
    UINT32 savedSmr;
    UINT32 savedS2cr;
    QcomAppsSmmu smmuState;
    BOOL endpointOk;
    UINT32 endpointId;
    UINT32 barAddress;
    UINT32 barBytes;
    UINT32 barOffset;
    UINT32 perstLowUs;
    UINT32 perstLowMs;
    UINT32 linkGen;
    UINT32 phyWrites;

    /* stage 3 */
    BOOL linkAttempted;
    BOOL mhiAttempted;
    BOOL tornDown;
    WifiMhiIo mhiIo;
    WifiMhiModel mhi;
    WifiMhiContexts mhiCtx;
    BOOL mhiCtxProgrammed;
    BOOL mhiCtxPlanned;
    WifiFirmwareImage fwImage;
    WifiLinkModel link;
    UINT64 mhiDeadlineUs;
    UINT32 teardowns;
};

const WifiOps *gOps;
BOOL gOpsBound;
DriverState gState;

/* ============================================================================================
 * Basic helpers
 * ============================================================================================ */

VOID ZeroBytes(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    UINTN i;
    for (i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID AdvanceUs(UINT32 us)
{
    if (gOps != 0 && gOps->nowUs != 0) {
        gState.nowUs = gOps->nowUs(gOps->ctx);
        return;
    }
    gState.nowUs += (UINT64)us;
}

VOID DelayUs(UINT32 us)
{
    if (us == 0u) {
        return;
    }
    if (gOps != 0 && gOps->udelay != 0) {
        gOps->udelay(gOps->ctx, us);
    }
    AdvanceUs(us);
}

VOID DelayMs(UINT32 ms)
{
    if (ms == 0u) {
        return;
    }
    if (gOps != 0 && gOps->msleep != 0) {
        gOps->msleep(gOps->ctx, ms);
    }
    AdvanceUs(ms * 1000u);
}

VOID RefreshNow(VOID)
{
    if (gOps != 0 && gOps->nowUs != 0) {
        gState.nowUs = gOps->nowUs(gOps->ctx);
    }
}

UINT64 NowMs(VOID)
{
    RefreshNow();
    return gState.nowUs / 1000u;
}

UINT32 Rd(UINT32 window, UINT32 offset)
{
    if (gOps == 0 || gOps->rd32 == 0) {
        return 0u;
    }
    return gOps->rd32(gOps->ctx, window, offset);
}

VOID Wr(UINT32 window, UINT32 offset, UINT32 value)
{
    if (gOps == 0 || gOps->wr32 == 0) {
        return;
    }
    gOps->wr32(gOps->ctx, window, offset, value);
}

UINT64 NowTicks(VOID *ctx)
{
    (VOID)ctx;
    RefreshNow();
    return (gState.nowUs * 192ULL) / 10ULL; /* 19.2 MHz CNTVCT */
}

VOID TickDelay(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    DelayUs(us);
}

/* ============================================================================================
 * Register backends
 * ============================================================================================ */

UINT32 RegRd(VOID *ctx, UINT32 offset)
{
    const RegCtx *c = (const RegCtx *)ctx;
    if (c == 0 || c->ops == 0 || c->ops->rd32 == 0) {
        return 0u;
    }
    return c->ops->rd32(c->ops->ctx, c->window, offset + c->bias);
}

VOID RegWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    const RegCtx *c = (const RegCtx *)ctx;
    if (c == 0 || c->ops == 0 || c->ops->wr32 == 0) {
        return;
    }
    c->ops->wr32(c->ops->ctx, c->window, offset + c->bias, value);
}

VOID RegDelay(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    DelayUs(us);
}

VOID SetupReg(RegIo *r, UINT32 window, UINT32 bias)
{
    ZeroBytes(r, sizeof(*r));
    r->ctx.ops = gOps;
    r->ctx.window = window;
    r->ctx.bias = bias;
    r->io.ctx = &r->ctx;
    r->io.rd32 = &RegRd;
    r->io.wr32 = &RegWr;
    r->io.udelay = &RegDelay;
}

UINT32 SpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    (VOID)ctx;
    if (bus != 0u) {
        return 0u;
    }
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        return Rd(WIFI_WIN_SPMI_CORE, offset);
    case QCOM_SPMI_WIN_CNFG:
        return Rd(WIFI_WIN_SPMI_CNFG, offset);
    case QCOM_SPMI_WIN_OBSRVR:
        return Rd(WIFI_WIN_SPMI_OBS, offset);
    default:
        return 0u;
    }
}

VOID SpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    if (bus != 0u) {
        return;
    }
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        Wr(WIFI_WIN_SPMI_CORE, offset, value);
        break;
    case QCOM_SPMI_WIN_CNFG:
        Wr(WIFI_WIN_SPMI_CNFG, offset, value);
        break;
    case QCOM_SPMI_WIN_OBSRVR:
        Wr(WIFI_WIN_SPMI_OBS, offset, value);
        break;
    default:
        break;
    }
}

VOID SpmiDelay(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    DelayUs(us);
}

/* ============================================================================================
 * PCIe backend (L1 QcomPcieRc window order)
 * ============================================================================================ */

UINT32 PcieWinToBoard(UINT32 window)
{
    switch (window) {
    case QCOM_PCIE_WIN_PARF:
        return WIFI_WIN_PARF;
    case QCOM_PCIE_WIN_PHY:
        return WIFI_WIN_PHY;
    case QCOM_PCIE_WIN_DBI:
        return WIFI_WIN_DM_CORE;
    case QCOM_PCIE_WIN_ATU:
        return WIFI_WIN_IATU;
    case QCOM_PCIE_WIN_ELBI:
        return WIFI_WIN_ELBI;
    default:
        return WIFI_WIN_COUNT;
    }
}

UINT32 PcieRd(VOID *ctx, UINT32 window, UINT32 offset)
{
    (VOID)ctx;
    return Rd(PcieWinToBoard(window), offset);
}

VOID PcieWr(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    Wr(PcieWinToBoard(window), offset, value);
}

VOID PcieDelay(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    DelayUs(us);
}

/* ============================================================================================
 * Small arithmetic helpers
 * ============================================================================================ */

BOOL WaitSet(UINT32 window, UINT32 offset, UINT32 mask, UINT32 timeoutUs, UINT32 pollUs)
{
    UINT32 elapsed = 0u;

    if (pollUs == 0u) {
        pollUs = 1u;
    }
    for (;;) {
        if ((Rd(window, offset) & mask) == mask) {
            return TRUE;
        }
        if (elapsed >= timeoutUs) {
            return FALSE;
        }
        DelayUs(pollUs);
        elapsed += pollUs;
    }
}

BOOL WaitClear(UINT32 window, UINT32 offset, UINT32 mask, UINT32 timeoutUs, UINT32 pollUs)
{
    UINT32 elapsed = 0u;

    if (pollUs == 0u) {
        pollUs = 1u;
    }
    for (;;) {
        if ((Rd(window, offset) & mask) == 0u) {
            return TRUE;
        }
        if (elapsed >= timeoutUs) {
            return FALSE;
        }
        DelayUs(pollUs);
        elapsed += pollUs;
    }
}

UINT64 BarSizeOf(UINT32 mask)
{
    UINT32 bits;
    UINT64 size;
    UINT32 flag;

    if (mask == 0xFFFFFFFFu || (mask & 1u) != 0u) {
        return 0u;
    }
    bits = mask & ~0xFu;
    if (bits == 0u) {
        return 0u;
    }
    size = ((UINT64)(~bits)) + 1u;
    flag = (UINT32)(size & (size - 1u));
    return (flag != 0u) ? 0u : size;
}

BOOL BarIs64(UINT32 mask)
{
    return (((mask & 6u) == 4u) ? TRUE : FALSE);
}

UINT64 BarPlace(UINT64 base, UINT64 bytes, UINT64 size)
{
    UINT64 at;
    if (size == 0u || size > bytes) {
        return 0u;
    }
    at = (base + size - 1u) & ~(size - 1u);
    return (at + size <= base + bytes) ? at : 0u;
}

UINT32 MemBaseLimit(UINT64 base, UINT64 bytes)
{
    const UINT64 last = base + bytes - 1u;
    return (UINT32)((last & 0xFFF00000u) | ((base >> 16) & 0xFFF0u));
}

BOOL IdPending(UINT32 id)
{
    return (id == 0xFFFFFFFFu || (id & 0xFFFFu) == 0x0001u) ? TRUE : FALSE;
}

/* ============================================================================================
 * Survery (read-only)
 * ============================================================================================ */

BOOL ReadRailPmic(UINT32 index, UINT32 *type, UINT32 *status, UINT32 *enable, UINT32 *mode,
                  UINT32 *mv)
{
    const WifiRail *rail = &kWifiRails[index];
    const UINT16 ppid = wifiRailPpid(rail);
    UINT8 b[2];
    UINT32 st = 0u;
    INT32 rc;

    if (gState.spmiReady == (BOOL)0 || gState.arb == 0) {
        return FALSE;
    }
    b[0] = 0u;
    rc = qcomArbiterSpmiReadStable(gState.arb, &gState.spmi, 0u, ppid,
                                   WIFI_SPMI_REG_TYPE, b, 1u, kSpmiTries, &st,
                                   kArbiterTag, &NowTicks, &TickDelay,
                                   kSpmiLockTicks, kSpmiLockTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }
    *type = b[0];
    b[0] = 0u;
    rc = qcomArbiterSpmiReadStable(gState.arb, &gState.spmi, 0u, ppid,
                                   WIFI_SPMI_REG_STATUS, b, 1u, kSpmiTries, &st,
                                   kArbiterTag, &NowTicks, &TickDelay,
                                   kSpmiLockTicks, kSpmiLockTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }
    *status = b[0];
    b[0] = 0u;
    b[1] = 0u;
    rc = qcomArbiterSpmiReadStable(gState.arb, &gState.spmi, 0u, ppid,
                                   WIFI_SPMI_REG_VOLTAGE_LO, b, 2u, kSpmiTries, &st,
                                   kArbiterTag, &NowTicks, &TickDelay,
                                   kSpmiLockTicks, kSpmiLockTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }
    *mv = (UINT32)b[0] | ((UINT32)b[1] << 8);
    b[0] = 0u;
    b[1] = 0u;
    rc = qcomArbiterSpmiReadStable(gState.arb, &gState.spmi, 0u, ppid,
                                   WIFI_SPMI_REG_MODE, b, 2u, kSpmiTries, &st,
                                   kArbiterTag, &NowTicks, &TickDelay,
                                   kSpmiLockTicks, kSpmiLockTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }
    *mode = b[0];
    *enable = b[1];
    return TRUE;
}

VOID ReadSmmuSurvey(WifiSurvey *v)
{
    UINT32 i;
    UINT32 numSmr;

    v->smmuIdr0 = Rd(WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR0);
    v->smmuIdr1 = Rd(WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR1);
    v->smmuIdr2 = Rd(WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR2);
    numSmr = v->smmuIdr0 & QCOM_SMMU_IDR0_NUMSMR_MASK;
    if (numSmr > QCOM_SMMU_MAX_SMR) {
        numSmr = QCOM_SMMU_MAX_SMR;
    }
    for (i = 0u; i < numSmr; ++i) {
        const UINT32 smr = Rd(WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE + 4u * i);
        const UINT32 s2cr = Rd(WIFI_WIN_SMMU, QCOM_SMMU_REG_S2CR_BASE + 4u * i);
        const UINT32 esid = smr & QCOM_SMMU_SMR_SID_MASK;
        const UINT32 emask = (smr >> QCOM_SMMU_SMR_MASK_SHIFT) & 0x7FFFu;

        if ((smr & QCOM_SMMU_SMR_VALID) == 0u) {
            continue;
        }
        if (esid == (UINT32)WIFI_SMMU_STREAM_ROOT && emask == 0u &&
            v->smmuRootFound == (BOOL)0) {
            v->smmuRootFound = TRUE;
            v->smmuRootS2cr = s2cr;
        }
        if (esid == (UINT32)WIFI_SMMU_STREAM_ENDPOINT && emask == 0u &&
            v->smmuEndpointFound == (BOOL)0) {
            v->smmuEndpointFound = TRUE;
            v->smmuEndpointS2cr = s2cr;
        }
    }
}

BOOL SurveyPowerGate(const WifiSurvey *v)
{
    if ((v->gccCollapse & (WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY)) != 0u) {
        return FALSE;
    }
    if ((v->gccPcie0Gdsc & WIFI_GCC_GDSC_PWR_ON) == 0u ||
        (v->gccPcie0PhyGdsc & WIFI_GCC_GDSC_PWR_ON) == 0u) {
        return FALSE;
    }
    if ((v->gccPcie0GdscCfg & WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE) == 0u ||
        (v->gccPcie0PhyGdscCfg & WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE) == 0u) {
        return FALSE;
    }
    if ((v->gccVote8 & WIFI_GCC_VOTE8_BITS) != WIFI_GCC_VOTE8_BITS ||
        (v->gccVote0 & WIFI_GCC_VOTE0_BITS) != WIFI_GCC_VOTE0_BITS) {
        return FALSE;
    }
    if ((v->tcsrClkRef & WIFI_TCSR_PCIE0_CLKREF_ENABLE) == 0u) {
        return FALSE;
    }
    return TRUE;
}

VOID RunSurvey(VOID)
{
    WifiSurvey *v = &gState.survey;
    UINT32 i;
    UINT32 bytes = 0u;
    const UINT8 *cmdDb = 0;

    ZeroBytes(v, sizeof(*v));
    gState.surveyRuns++;
    v->runs = gState.surveyRuns;
    v->gccCollapse = Rd(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE);
    v->gccPcie0Gdsc = Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC);
    v->gccPcie0GdscCfg = Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC + WIFI_GCC_GDSC_CFG_OFFSET);
    v->gccPcie0PhyGdsc = Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC);
    v->gccPcie0PhyGdscCfg =
        Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC + WIFI_GCC_GDSC_CFG_OFFSET);
    v->gccVote8 = Rd(WIFI_WIN_GCC, WIFI_GCC_VOTE8);
    v->gccVote0 = Rd(WIFI_WIN_GCC, WIFI_GCC_VOTE0);
    v->tcsrClkRef = Rd(WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF);
    for (i = 0u; i < WIFI_PIN_COUNT; ++i) {
        const UINT32 gpio = kWifiPins[i].gpio;
        v->pinCfg[i] = Rd(WIFI_WIN_TLMM, wifiPinCfgOffset(gpio));
        v->pinIo[i] = Rd(WIFI_WIN_TLMM, wifiPinIoOffset(gpio));
    }
    v->pciePowered = SurveyPowerGate(v);
    if (v->pciePowered != (BOOL)0) {
        v->parfDeviceType = Rd(WIFI_WIN_PARF, QCOM_PCIE_PARF_DEVICE_TYPE);
        v->parfLtssm = Rd(WIFI_WIN_PARF, QCOM_PCIE_PARF_LTSSM);
        v->parfStatus = Rd(WIFI_WIN_PARF, QCOM_PCIE_PARF_STATUS);
        v->parfBdfSidCfg = Rd(WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_CFG);
        v->dbiId = Rd(WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_ID);
        v->dbiCommand = Rd(WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_COMMAND);
        v->dbiPortDebug1 = Rd(WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_PORT_DEBUG1);
        v->pcsStatus1 = Rd(WIFI_WIN_PHY, QCOM_PCIE_PHY_PCS_STATUS1);
        v->linkUp = ((((v->parfLtssm & QCOM_PCIE_PARF_LTSSM_MASK) == QCOM_PCIE_PARF_LTSSM_L0) ||
                      ((v->dbiPortDebug1 & QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP) != 0u))
                         ? TRUE
                         : FALSE);
    }
    ReadSmmuSurvey(v);

    gState.spmi.ctx = &gState;
    gState.spmi.rd32 = &SpmiRd;
    gState.spmi.wr32 = &SpmiWr;
    gState.spmi.udelay = &SpmiDelay;
    {
        QcomSpmiArbiter arb;
        ZeroBytes(&arb, sizeof(arb));
        if (qcomSpmiProbe(&gState.spmi, 0u, &arb) == QCOM_OK) {
            gState.spmiReady = TRUE;
            v->spmiV7 = TRUE;
            v->spmiVersion = arb.version;
            v->spmiApidCount = arb.count;
        } else {
            gState.spmiReady = FALSE;
            v->spmiV7 = FALSE;
        }
    }
    for (i = 0u; i < WIFI_RAIL_COUNT; ++i) {
        UINT32 type = 0u;
        UINT32 status = 0u;
        UINT32 enable = 0u;
        UINT32 mode = 0u;
        UINT32 mv = 0u;
        if (ReadRailPmic(i, &type, &status, &enable, &mode, &mv) != (BOOL)0) {
            v->railReadMask |= ((UINT32)1u << i);
            v->railType[i] = type;
            v->railStatus[i] = status;
            v->railEnable[i] = enable;
            v->railMode[i] = mode;
            v->railMv[i] = mv;
        }
    }
    if (gOps != 0 && gOps->windowMemory != 0) {
        cmdDb = gOps->windowMemory(gOps->ctx, WIFI_WIN_CMD_DB, &bytes);
    }
    if (cmdDb != 0 && bytes != 0u) {
        for (i = 0u; i < WIFI_RAIL_COUNT; ++i) {
            QcomRpmhResource res;
            ZeroBytes(&res, sizeof(res));
            if (qcomRpmhCmdDbParse(cmdDb, bytes, kWifiRails[i].cmdDb, &res) == QCOM_OK) {
                v->cmdDbFoundMask |= ((UINT32)1u << i);
                v->cmdDbAddress[i] = res.address;
            }
        }
    }
    v->valid = TRUE;
}

/* ============================================================================================
 * Pins and rails
 * ============================================================================================ */

BOOL WritePin(UINT32 gpio, UINT32 cfg, BOOL writeIo, UINT32 ioValue)
{
    if (boardGpioIsReserved(gpio) != (BOOL)0) {
        return FALSE;
    }
    Wr(WIFI_WIN_TLMM, wifiPinCfgOffset(gpio), cfg);
    if (writeIo != (BOOL)0) {
        Wr(WIFI_WIN_TLMM, wifiPinIoOffset(gpio), (ioValue != 0u) ? WIFI_TLMM_IO_OUT : 0u);
    }
    {
        const UINT32 cfgRead = Rd(WIFI_WIN_TLMM, wifiPinCfgOffset(gpio));
        if ((((cfgRead >> 9) & 1u) != 0u) != (((cfg >> 9) & 1u) != 0u)) {
            return FALSE;
        }
        if (writeIo != (BOOL)0) {
            const UINT32 ioRead = Rd(WIFI_WIN_TLMM, wifiPinIoOffset(gpio));
            if (((ioRead & WIFI_TLMM_IO_OUT) != 0u) != (ioValue != 0u)) {
                return FALSE;
            }
        }
    }
    return TRUE;
}

BOOL VoteRailsOn(VOID)
{
    QcomRpmhRscInfo info;
    UINT32 i;

    if (gState.rscReady == (BOOL)0) {
        ZeroBytes(&info, sizeof(info));
        if (qcomRpmhRscProbe(&gState.rsc.io, 0u, &info) != QCOM_OK) {
            return FALSE;
        }
        ZeroBytes(&gState.rscLayout, sizeof(gState.rscLayout));
        if (qcomRpmhLayout(info.hwMajor, info.ncmd, &gState.rscLayout) != QCOM_OK) {
            return FALSE;
        }
        gState.rscReady = TRUE;
    }
    for (i = 0u; i < WIFI_VOTED_RAIL_COUNT; ++i) {
        const WifiRail *rail = &kWifiRails[i];
        WifiRailStatus *rs = &gState.rails[i];
        UINT32 address;
        UINT32 voteMv;
        QcomRpmhCmd cmds[3];
        QcomRpmhResult res;
        INT32 rc;

        ZeroBytes(&res, sizeof(res));
        ZeroBytes(cmds, sizeof(cmds));
        rs->voted = rail->voted;
        if ((gState.survey.cmdDbFoundMask & ((UINT32)1u << i)) == 0u) {
            rs->voteRc = (UINT32)(-QCOM_ERR_NODEV);
            return FALSE;
        }
        address = gState.survey.cmdDbAddress[i];
        if (address == 0u) {
            rs->voteRc = (UINT32)(-QCOM_ERR_PROTOCOL);
            return FALSE;
        }
        gState.railAddress[i] = address;
        rs->address = address;
        if ((gState.survey.railReadMask & ((UINT32)1u << i)) != 0u) {
            rs->readBefore = TRUE;
            rs->typeBefore = gState.survey.railType[i];
            rs->statusBefore = gState.survey.railStatus[i];
            rs->enableBefore = gState.survey.railEnable[i];
            rs->modeBefore = gState.survey.railMode[i];
            rs->mvBefore = gState.survey.railMv[i];
        }
        voteMv = rail->voteMv;
        if (voteMv < rail->minMv) {
            voteMv = rail->minMv;
        }
        if (voteMv > rail->maxMv) {
            voteMv = rail->maxMv;
        }
        cmds[0].addr = address + WIFI_VRM_REG_MODE;
        cmds[0].data = WIFI_SPMI_VRM_MODE_NPM;
        cmds[0].waitForCompletion = TRUE;
        cmds[1].addr = address + WIFI_VRM_REG_VOLTAGE;
        cmds[1].data = voteMv;
        cmds[1].waitForCompletion = TRUE;
        cmds[2].addr = address + WIFI_VRM_REG_ENABLE;
        cmds[2].data = 1u;
        cmds[2].waitForCompletion = TRUE;
        rc = qcomArbiterRpmhSend(gState.arb, &gState.rsc.io, 0u, &gState.rscLayout,
                                 cmds, 3u, kRpmhTimeoutUs, kRpmhPollUs, &res,
                                 kArbiterTag, &NowTicks, &TickDelay,
                                 kRpmhLockTicks, kRpmhLockTicks);
        rs->voteRc = (UINT32)((rc < 0) ? -rc : rc);
        if (rc != QCOM_OK) {
            return FALSE;
        }
        rs->voted = TRUE;
        rs->enabledByUs = TRUE;
        gState.railsEnabled++;
        {
            UINT32 type = 0u;
            UINT32 status = 0u;
            UINT32 enable = 0u;
            UINT32 mode = 0u;
            UINT32 mv = 0u;
            if (ReadRailPmic(i, &type, &status, &enable, &mode, &mv) != (BOOL)0) {
                rs->readAfter = TRUE;
                rs->statusAfter = status;
                rs->enableAfter = enable;
                rs->mvAfter = mv;
            }
        }
    }
    return TRUE;
}

VOID VoteRailsOff(VOID)
{
    UINT32 i;

    for (i = 0u; i < WIFI_VOTED_RAIL_COUNT; ++i) {
        WifiRailStatus *rs = &gState.rails[i];
        QcomRpmhCmd cmd;
        QcomRpmhResult res;
        if (rs->enabledByUs == (BOOL)0 || gState.railAddress[i] == 0u ||
            gState.rscReady == (BOOL)0) {
            continue;
        }
        ZeroBytes(&cmd, sizeof(cmd));
        ZeroBytes(&res, sizeof(res));
        cmd.addr = gState.railAddress[i] + WIFI_VRM_REG_ENABLE;
        cmd.data = 0u;
        cmd.waitForCompletion = TRUE;
        (void)qcomArbiterRpmhSend(gState.arb, &gState.rsc.io, 0u, &gState.rscLayout,
                                  &cmd, 1u, kRpmhTimeoutUs, kRpmhPollUs, &res,
                                  kArbiterTag, &NowTicks, &TickDelay,
                                  kRpmhLockTicks, kRpmhLockTicks);
        rs->enabledByUs = FALSE;
        if (gState.railsEnabled > 0u) {
            gState.railsEnabled--;
        }
    }
}

VOID ReleaseSmmuBypass(VOID)
{
    if (gState.smmuBypassOk == (BOOL)0 || gState.bypassOwnedSmr == (BOOL)0) {
        return;
    }
    if (gState.bypassReused != (BOOL)0) {
        Wr(WIFI_WIN_SMMU, kSmmuSmrBase + 4u * gState.bypassSlot, gState.savedSmr);
        Wr(WIFI_WIN_SMMU, kSmmuS2crBase + 4u * gState.bypassSlot, gState.savedS2cr);
    } else {
        Wr(WIFI_WIN_SMMU, kSmmuSmrBase + 4u * gState.bypassSlot, 0u);
        Wr(WIFI_WIN_SMMU, kSmmuS2crBase + 4u * gState.bypassSlot, kS2crFault);
    }
    gState.bypassOwnedSmr = FALSE;
    gState.smmuBypassOk = FALSE;
}

/* Fail-closed hardware teardown.  Safe to call at any stage; does nothing before hwOwned
 * or railsAcquired.  Never votes the two shared PHY LDOs. */
VOID SafeOffHardware(VOID)
{
    if (gState.hwOwned != (BOOL)0) {
        ReleaseSmmuBypass();
        (void)WritePin(WIFI_PIN_PERST, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 0u);
        (void)WritePin(WIFI_PIN_WLAN_EN, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 0u);
        Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_BCR, Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_BCR) |
                                                 WIFI_GCC_BCR_ASSERT);
        Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_BCR,
           Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_BCR) | WIFI_GCC_BCR_ASSERT);
        if (gState.arb != 0 &&
            qcomArbiterLockAcquire(&gState.arb->gccVoteLock, kArbiterTag, 0, 0, 0, 0u, 0u) ==
                QCOM_OK) {
            const UINT32 collapse = Rd(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE);
            Wr(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE,
               collapse | WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY);
            (void)qcomArbiterLockRelease(&gState.arb->gccVoteLock, kArbiterTag);
        }
        gState.hwOwned = FALSE;
    } else if (gState.smmuBypassOk != (BOOL)0) {
        ReleaseSmmuBypass();
    }
    if (gState.railsAcquired != (BOOL)0) {
        BOOL needPowerOff = FALSE;
        if (gState.arb != 0) {
            (void)qcomArbiterWcnRelease(gState.arb, QCOM_WCN_CLIENT_WIFI, &needPowerOff);
        }
        if (needPowerOff != (BOOL)0 && gState.railsEnabled > 0u) {
            VoteRailsOff();
        }
        gState.railsAcquired = FALSE;
        gState.railsVoted = FALSE;
    }
    gState.teardowns++;
}

BOOL FailBringup(const CHAR8 *what)
{
    gState.error = what;
    gState.bringupOk = FALSE;
    SafeOffHardware();
    return FALSE;
}

/* ============================================================================================
 * Apps SMMU bypass context bank for stream 0x1401
 * ============================================================================================ */

BOOL SmmuWriteVerify(UINT32 offset, UINT32 value)
{
    Wr(WIFI_WIN_SMMU, offset, value);
    return (Rd(WIFI_WIN_SMMU, offset) == value) ? TRUE : FALSE;
}

BOOL SetupSmmuBypass(VOID)
{
    const UINT16 stream = WIFI_SMMU_STREAM_ENDPOINT;
    UINT32 numSmr;
    UINT32 numCb;
    UINT32 tablePages;
    UINT64 usedMask = 0u;
    UINT32 freeSlot = kNoSlot;
    UINT32 exactSlot = kNoSlot;
    UINT32 exactS2cr = 0u;
    UINT32 exactSmr = 0u;
    UINT32 bank = kNoSlot;
    UINT32 slot;
    UINT32 cb;
    UINT32 i;
    UINT32 tries;
    BOOL check;

    ZeroBytes(&gState.smmuState, sizeof(gState.smmuState));
    if (qcomAppsSmmuInit(&gState.smmuState, &gState.smmu.io) != QCOM_OK) {
        return FALSE;
    }
    gState.smmuInit = TRUE;
    numSmr = gState.smmuState.info.numSmr;
    numCb = gState.smmuState.info.numCb;
    tablePages = gState.smmuState.info.tablePages;
    for (i = 0u; i < numSmr; ++i) {
        const UINT32 smr = Rd(WIFI_WIN_SMMU, kSmmuSmrBase + 4u * i);
        const UINT32 s2cr = Rd(WIFI_WIN_SMMU, kSmmuS2crBase + 4u * i);
        const UINT32 esid = smr & 0xFFFFu;
        const UINT32 emask = (smr >> kSmrMaskShift) & 0x7FFFu;
        const UINT32 type = (s2cr >> kS2crTypeShift) & kS2crTypeMask;
        if ((smr & kSmrValidBit) == 0u) {
            if (freeSlot == kNoSlot) {
                freeSlot = i;
            }
            continue;
        }
        if (type == 0u) {
            const UINT32 b = s2cr & 0xFFu;
            if (b < numCb && b < 64u) {
                usedMask |= ((UINT64)1u << b);
            }
        }
        if ((((esid ^ (UINT32)stream) & ~(emask)) & 0x7FFFu) == 0u) {
            if (esid == (UINT32)stream && emask == 0u) {
                if (exactSlot != kNoSlot) {
                    return FALSE; /* stream matches several groups */
                }
                exactSlot = i;
                exactS2cr = s2cr;
                exactSmr = smr;
            } else {
                return FALSE; /* protected overlapping stream */
            }
        }
    }
    if (exactSlot != kNoSlot) {
        gState.savedSmr = exactSmr;
        gState.savedS2cr = exactS2cr;
        gState.bypassSlot = exactSlot;
        if (((exactS2cr >> kS2crTypeShift) & kS2crTypeMask) == 1u) {
            gState.bypassOwnedSmr = FALSE;
            gState.bypassReused = TRUE;
            gState.bypassBank = kNoSlot;
            gState.smmuBypassOk = TRUE;
            return TRUE; /* already bypass */
        }
        if (((exactS2cr >> kS2crTypeShift) & kS2crTypeMask) == 0u) {
            const UINT32 b = exactS2cr & 0xFFu;
            if (b < numCb) {
                const UINT32 scb = (tablePages + b) * 0x1000u;
                const UINT32 sctlr = Rd(WIFI_WIN_SMMU, scb + kCbSctlr);
                const UINT32 cba2r = Rd(WIFI_WIN_SMMU, kSmmuCba2rOffsetBase + 4u * b);
                if ((sctlr & 1u) == 0u && (cba2r & 1u) != 0u) {
                    gState.bypassOwnedSmr = FALSE;
                    gState.bypassReused = TRUE;
                    gState.bypassBank = b;
                    gState.smmuBypassOk = TRUE;
                    return TRUE; /* an existing bypass bank with VA64 */
                }
            }
        }
    }
    for (bank = numCb - 1u; bank-- > 0u;) {
        if (bank < 64u && (usedMask & ((UINT64)1u << bank)) != 0u) {
            continue;
        }
        if ((Rd(WIFI_WIN_SMMU, (tablePages + bank) * 0x1000u + kCbSctlr) & 1u) != 0u) {
            continue;
        }
        break;
    }
    if (bank == kNoSlot || bank >= numCb) {
        return FALSE;
    }
    slot = (exactSlot != kNoSlot) ? exactSlot : freeSlot;
    if (slot == kNoSlot) {
        return FALSE;
    }
    cb = (tablePages + bank) * 0x1000u;
    if (!SmmuWriteVerify(cb + kCbSctlr, 0u) ||
        !SmmuWriteVerify(kSmmuCba2rOffsetBase + 4u * bank, QCOM_SMMU_CBA2R_VA64) ||
        !SmmuWriteVerify(kSmmuCbDescOffsetBase + 4u * bank, kSmmuCbarValue)) {
        Wr(WIFI_WIN_SMMU, cb + kCbSctlr, 0u);
        return FALSE;
    }
    if (!SmmuWriteVerify(kSmmuS2crBase + 4u * slot, bank)) {
        Wr(WIFI_WIN_SMMU, cb + kCbSctlr, 0u);
        return FALSE;
    }
    if (!SmmuWriteVerify(kSmmuSmrBase + 4u * slot, kSmrValidBit | (UINT32)stream)) {
        Wr(WIFI_WIN_SMMU, kSmmuSmrBase + 4u * slot, (exactSlot != kNoSlot) ? exactSmr : 0u);
        Wr(WIFI_WIN_SMMU, kSmmuS2crBase + 4u * slot,
           (exactSlot != kNoSlot) ? exactS2cr : kS2crFault);
        Wr(WIFI_WIN_SMMU, cb + kCbSctlr, 0u);
        return FALSE;
    }
    Wr(WIFI_WIN_SMMU, cb + kCbTlbAll, 0xFFFFFFFFu);
    Wr(WIFI_WIN_SMMU, cb + kCbTlbSync, 0xFFFFFFFFu);
    check = FALSE;
    for (tries = 0u; tries < kSmmuTlbPollLimit; ++tries) {
        if ((Rd(WIFI_WIN_SMMU, cb + kCbTlbStatus) & 1u) == 0u) {
            check = TRUE;
            break;
        }
        DelayUs(1u);
    }
    if (check == (BOOL)0) {
        Wr(WIFI_WIN_SMMU, kSmmuSmrBase + 4u * slot, (exactSlot != kNoSlot) ? exactSmr : 0u);
        Wr(WIFI_WIN_SMMU, kSmmuS2crBase + 4u * slot,
           (exactSlot != kNoSlot) ? exactS2cr : kS2crFault);
        Wr(WIFI_WIN_SMMU, cb + kCbSctlr, 0u);
        return FALSE;
    }
    gState.bypassReused = (exactSlot != kNoSlot) ? TRUE : FALSE;
    gState.bypassOwnedSmr = TRUE;
    gState.bypassSlot = slot;
    gState.bypassBank = bank;
    gState.smmuBypassOk = TRUE;
    return TRUE;
}

/* ============================================================================================
 * Stage 2 bring-up
 * ============================================================================================ */

BOOL Bringup(VOID)
{
    QcomPcieIo pcie;
    QcomPcieInfo info;
    UINT32 i;
    UINT32 v;
    UINT32 expCap = 0u;
    UINT32 savedBar;
    UINT32 barMask;
    UINT64 barSize;
    UINT64 barAt;
    UINT32 elapsedUs;

    if (gState.bringupAttempted != (BOOL)0) {
        return gState.bringupOk;
    }
    gState.bringupAttempted = TRUE;
    gState.arb = qcomBusArbiterGlobal();
    if (gState.arb == 0) {
        return FailBringup("no-arbiter");
    }
    {
        BOOL needPowerOn = FALSE;
        if (qcomArbiterWcnAcquire(gState.arb, QCOM_WCN_CLIENT_WIFI, &needPowerOn) != QCOM_OK) {
            return FailBringup("wcn-acquire");
        }
        gState.railsAcquired = TRUE;
        if (needPowerOn != (BOOL)0) {
            if (VoteRailsOn() == (BOOL)0) {
                return FailBringup("rail-vote");
            }
            gState.railsVoted = TRUE;
        }
    }
    gState.hwOwned = TRUE;
    gState.linkGen = gState.gen;

    /* PERST# low, CLKREQ# to its PCIe function. */
    if (WritePin(WIFI_PIN_PERST, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 0u) ==
        (BOOL)0) {
        return FailBringup("perst-low");
    }
    gState.perstLowUs = (UINT32)(gState.nowUs & 0xFFFFFFFFu);
    if (WritePin(WIFI_PIN_CLKREQ, wifiPinConfig(1, WIFI_PIN_FUNC_CLKREQ, 2u, FALSE), FALSE, 0u) ==
        (BOOL)0) {
        return FailBringup("clkreq");
    }
    /* WLAN_EN low for 150 ms, then high; the PMU's 50 ms power-up. */
    if (WritePin(WIFI_PIN_WLAN_EN, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 0u) ==
        (BOOL)0) {
        return FailBringup("wlan-en-low");
    }
    DelayMs(WIFI_WLAN_EN_LOW_MS);
    if (WritePin(WIFI_PIN_WLAN_EN, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 1u) ==
        (BOOL)0) {
        return FailBringup("wlan-en-high");
    }
    DelayMs(WIFI_PMU_POWER_UP_MS);

    /* GDSCs out of collapse (the collapse word is shared: RMW under the GCC vote lock). */
    v = Rd(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE);
    if ((v & (WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY)) != 0u) {
        if (qcomArbiterLockAcquire(&gState.arb->gccVoteLock, kArbiterTag, 0, 0, 0, 0u, 0u) !=
            QCOM_OK) {
            return FailBringup("gcc-lock");
        }
        v = Rd(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE) &
            ~(WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY);
        Wr(WIFI_WIN_GCC, WIFI_GCC_COLLAPSE, v);
        (void)qcomArbiterLockRelease(&gState.arb->gccVoteLock, kArbiterTag);
    }
    if (WaitSet(WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC, WIFI_GCC_GDSC_PWR_ON,
                WIFI_GDSC_TIMEOUT_US, WIFI_GDSC_POLL_US) == (BOOL)0 ||
        WaitSet(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC, WIFI_GCC_GDSC_PWR_ON,
                WIFI_GDSC_TIMEOUT_US, WIFI_GDSC_POLL_US) == (BOOL)0) {
        return FailBringup("gdsc");
    }
    if ((Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC + WIFI_GCC_GDSC_CFG_OFFSET) &
         WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE) == 0u ||
        (Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC + WIFI_GCC_GDSC_CFG_OFFSET) &
         WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE) == 0u) {
        return FailBringup("gdsc-status");
    }

    /* RCG sources, pipe mux parked on TCXO, branch votes, TCSR reference gate. */
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_AUX_RCG + WIFI_GCC_RCG_CFG_OFFSET, WIFI_GCC_AUX_CFG_TCXO);
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_AUX_RCG,
       Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_AUX_RCG) | WIFI_GCC_RCG_CMD_UPDATE);
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_RCHNG_RCG + WIFI_GCC_RCG_CFG_OFFSET,
       WIFI_GCC_RCHNG_CFG_100MHZ);
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_RCHNG_RCG,
       Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_RCHNG_RCG) | WIFI_GCC_RCG_CMD_UPDATE);
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PIPE_MUX,
       (Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PIPE_MUX) & ~WIFI_GCC_PIPE_MUX_MASK) |
           WIFI_GCC_PIPE_MUX_TCXO);
    if (qcomArbiterGccVoteSet(gState.arb, &gState.gcc.io, WIFI_GCC_VOTE8,
                              WIFI_GCC_VOTE8_BITS, &v, kArbiterTag, &NowTicks, &TickDelay,
                              kGccLockTicks, kGccLockTicks) != QCOM_OK ||
        qcomArbiterGccVoteSet(gState.arb, &gState.gcc.io, WIFI_GCC_VOTE0,
                              WIFI_GCC_VOTE0_BITS, &v, kArbiterTag, &NowTicks, &TickDelay,
                              kGccLockTicks, kGccLockTicks) != QCOM_OK) {
        return FailBringup("gcc-vote");
    }
    Wr(WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF,
       Rd(WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF) | WIFI_TCSR_PCIE0_CLKREF_ENABLE);
    DelayUs(200u);
    if ((Rd(WIFI_WIN_GCC, WIFI_GCC_VOTE8) & WIFI_GCC_VOTE8_BITS) != WIFI_GCC_VOTE8_BITS ||
        (Rd(WIFI_WIN_GCC, WIFI_GCC_VOTE0) & WIFI_GCC_VOTE0_BITS) != WIFI_GCC_VOTE0_BITS ||
        (Rd(WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF) & WIFI_TCSR_PCIE0_CLKREF_ENABLE) ==
            0u) {
        return FailBringup("gcc-status");
    }
    if (WaitClear(WIFI_WIN_GCC, WIFI_GCC_PCIE0_AUX_RCG, WIFI_GCC_RCG_CMD_UPDATE,
                  kRcgTimeoutUs, kRcgPollUs) == (BOOL)0 ||
        WaitClear(WIFI_WIN_GCC, WIFI_GCC_PCIE0_RCHNG_RCG, WIFI_GCC_RCG_CMD_UPDATE,
                  kRcgTimeoutUs, kRcgPollUs) == (BOOL)0) {
        return FailBringup("rcg");
    }

    /* Block resets, pulsed. */
    {
        const UINT32 bcrs[2] = {WIFI_GCC_PCIE0_BCR, WIFI_GCC_PCIE0_PHY_BCR};
        for (i = 0u; i < 2u; ++i) {
            Wr(WIFI_WIN_GCC, bcrs[i], Rd(WIFI_WIN_GCC, bcrs[i]) | WIFI_GCC_BCR_ASSERT);
            DelayUs(WIFI_RESET_PULSE_US);
            Wr(WIFI_WIN_GCC, bcrs[i], Rd(WIFI_WIN_GCC, bcrs[i]) & ~WIFI_GCC_BCR_ASSERT);
            DelayUs(WIFI_RESET_PULSE_US);
            if ((Rd(WIFI_WIN_GCC, bcrs[i]) & WIFI_GCC_BCR_ASSERT) != 0u) {
                return FailBringup("bcr");
            }
        }
    }

    /* PARF: root complex, PHY test power-down off, bases, PM bits. */
    Wr(WIFI_WIN_PARF, WIFI_PARF_DEVICE_TYPE, WIFI_PARF_DEVICE_TYPE_RC);
    Wr(WIFI_WIN_PARF, WIFI_PARF_PHY_CTRL,
       Rd(WIFI_WIN_PARF, WIFI_PARF_PHY_CTRL) & ~WIFI_PARF_PHY_TEST_PWR_DOWN);
    Wr(WIFI_WIN_PARF, WIFI_PARF_DBI_BASE, (UINT32)BOARD_PCIE0_DM_CORE_BASE);
    Wr(WIFI_WIN_PARF, WIFI_PARF_DBI_BASE_HI, (UINT32)(BOARD_PCIE0_DM_CORE_BASE >> 32));
    Wr(WIFI_WIN_PARF, WIFI_PARF_ATU_BASE, (UINT32)BOARD_PCIE0_IATU_BASE);
    Wr(WIFI_WIN_PARF, WIFI_PARF_ATU_BASE_HI, (UINT32)(BOARD_PCIE0_IATU_BASE >> 32));
    Wr(WIFI_WIN_PARF, WIFI_PARF_SLV_SPACE, 0u);
    Wr(WIFI_WIN_PARF, WIFI_PARF_SLV_SPACE_HI, 0x80000000u);
    Wr(WIFI_WIN_PARF, WIFI_PARF_SYS_CTRL,
       Rd(WIFI_WIN_PARF, WIFI_PARF_SYS_CTRL) & ~WIFI_PARF_SYS_CTRL_MSTR_AXI_CLK_EN);
    Wr(WIFI_WIN_PARF, WIFI_PARF_MHI_CLOCK_RESET_CTRL,
       Rd(WIFI_WIN_PARF, WIFI_PARF_MHI_CLOCK_RESET_CTRL) | WIFI_PARF_MHI_CLK_RESET_BYPASS);
    Wr(WIFI_WIN_PARF, WIFI_PARF_PM_CTRL,
       Rd(WIFI_WIN_PARF, WIFI_PARF_PM_CTRL) & ~WIFI_PARF_PM_CTRL_REQ_NOT_ENTR);
    Wr(WIFI_WIN_PARF, WIFI_PARF_AXI_MSTR_WR_ADDR_HALT,
       Rd(WIFI_WIN_PARF, WIFI_PARF_AXI_MSTR_WR_ADDR_HALT) | WIFI_PARF_AXI_MSTR_WR_HALT_EN);
    if ((Rd(WIFI_WIN_PARF, WIFI_PARF_DEVICE_TYPE) & 0xFu) != WIFI_PARF_DEVICE_TYPE_RC ||
        Rd(WIFI_WIN_PARF, WIFI_PARF_DBI_BASE) != (UINT32)BOARD_PCIE0_DM_CORE_BASE ||
        Rd(WIFI_WIN_PARF, WIFI_PARF_ATU_BASE) != (UINT32)BOARD_PCIE0_IATU_BASE ||
        (Rd(WIFI_WIN_PARF, WIFI_PARF_PHY_CTRL) & WIFI_PARF_PHY_TEST_PWR_DOWN) != 0u) {
        return FailBringup("parf");
    }

    /* L1 QcomPcieRc backend bound to the five PCIe windows. */
    ZeroBytes(&pcie, sizeof(pcie));
    pcie.ctx = &gState;
    pcie.rd32 = &PcieRd;
    pcie.wr32 = &PcieWr;
    pcie.udelay = &PcieDelay;
    ZeroBytes(&info, sizeof(info));
    if (qcomPcieProbe(&pcie, &info) != QCOM_OK) {
        return FailBringup("pcie-probe");
    }

    /* Root port: bus numbers, 32-bit memory window, closed I/O and prefetchable windows. */
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_BUS_NUMBERS, WIFI_PCI_BUS_RANGE);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_MEM_BASE_LIMIT,
       MemBaseLimit(BOARD_PCIE0_MEM_BASE, BOARD_PCIE0_MEM_SIZE));
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_IO_UPPER, WIFI_PCI_IO_UPPER_DISABLED);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_IO_BASE_LIMIT, WIFI_PCI_IO_WINDOW_CLOSED);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_IO_UPPER, 0u);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_PREF_LIMIT_HI, 0u);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_PREF_BASE_LIMIT, WIFI_PCI_PREF_WINDOW_CLOSED);
    Wr(WIFI_WIN_DM_CORE, WIFI_DBI_PREF_BASE_HI, 0u);
    {
        UINT32 cap = Rd(WIFI_WIN_DM_CORE, WIFI_DBI_CAP_PTR) & 0xFCu;
        UINT32 guard = 0u;
        while (cap >= 0x40u && cap < 0x100u && guard < 16u) {
            const UINT32 w = Rd(WIFI_WIN_DM_CORE, cap);
            if ((w & 0xFFu) == WIFI_PCI_CAP_ID_PCIE) {
                expCap = cap;
                break;
            }
            cap = (w >> 8) & 0xFCu;
            guard++;
        }
    }
    if (expCap != 0u) {
        const UINT32 speed = (gState.linkGen == 1u)
                                 ? WIFI_PCI_LINK_SPEED_GEN1
                                 : ((gState.linkGen == 3u) ? WIFI_PCI_LINK_SPEED_GEN3
                                                           : WIFI_PCI_LINK_SPEED_GEN2);
        Wr(WIFI_WIN_DM_CORE, expCap + WIFI_PCI_CAP_LINK_CTL2,
           (Rd(WIFI_WIN_DM_CORE, expCap + WIFI_PCI_CAP_LINK_CTL2) &
            ~WIFI_PCI_LINK_SPEED_MASK) |
               speed);
    }
    Wr(WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_COMMAND,
       Rd(WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_COMMAND) | WIFI_PCI_CMD_MEMORY |
           WIFI_PCI_CMD_MASTER);
    if (Rd(WIFI_WIN_DM_CORE, WIFI_DBI_BUS_NUMBERS) != WIFI_PCI_BUS_RANGE) {
        return FailBringup("root-port");
    }

    /* QMP v7 PHY via L1 (PCS reset release, power-down = 3, start = 3, PHYSTATUS clear). */
    if (qcomPciePhyInit(&pcie, WIFI_PHY_TIMEOUT_US, WIFI_PHY_POLL_US) != QCOM_OK) {
        return FailBringup("phy");
    }
    Wr(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PIPE_MUX,
       (Rd(WIFI_WIN_GCC, WIFI_GCC_PCIE0_PIPE_MUX) & ~WIFI_GCC_PIPE_MUX_MASK) |
           WIFI_GCC_PIPE_MUX_PHY);
    if ((Rd(WIFI_WIN_PHY, QCOM_PCIE_PHY_PCS_STATUS1) & QCOM_PCIE_PHY_PCS_PHYSTATUS) != 0u) {
        return FailBringup("phy-status");
    }
    gState.phyWrites = 3u;

    /* BDF-to-SID: clear the table, leave bypass, map requester 0x100 to stream 0x1401. */
    for (i = 0u; i < WIFI_BDF_SID_TABLE_ENTRIES; ++i) {
        Wr(WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_TABLE + 4u * i, 0u);
    }
    if (qcomPcieBdfSidBypass(&pcie, FALSE) != QCOM_OK) {
        return FailBringup("bdf-sid-bypass");
    }
    {
        const UINT32 hash = qcomPcieBdfSidHash(WIFI_ENDPOINT_BDF);
        const UINT32 entry =
            ((UINT32)WIFI_ENDPOINT_BDF << 16) |
            (((UINT32)WIFI_SMMU_STREAM_ENDPOINT - (UINT32)WIFI_SMMU_STREAM_ROOT) << 8);
        Wr(WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_TABLE + 4u * hash, entry);
        if (Rd(WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_TABLE + 4u * hash) != entry ||
            (Rd(WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_CFG) & WIFI_PARF_BDF_TO_SID_BYPASS) !=
                0u) {
            return FailBringup("bdf-sid");
        }
    }

    /* PERST# released at least 100 ms after it was asserted. */
    RefreshNow();
    elapsedUs = (UINT32)(gState.nowUs - (UINT64)gState.perstLowUs);
    if (elapsedUs < kPerstLowUs) {
        DelayUs(kPerstLowUs - elapsedUs);
    }
    gState.perstLowMs = (UINT32)((gState.nowUs - (UINT64)gState.perstLowUs) / 1000u);
    if (WritePin(WIFI_PIN_PERST, wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE), TRUE, 1u) ==
        (BOOL)0) {
        return FailBringup("perst-release");
    }
    DelayUs(1000u);

    /* iATU region 0: the 1 MiB configuration window to bus 1, device 0. */
    if (qcomPcieIatuProgram(&pcie, 0u, QCOM_PCIE_ATU_TYPE_CFG0, BOARD_PCIE0_CONF_BASE,
                            BOARD_PCIE0_CONF_SIZE,
                            (UINT64)WIFI_ENDPOINT_BUS << 24) != QCOM_OK) {
        return FailBringup("iatu-cfg");
    }
    {
        UINT32 id = 0u;
        UINT32 elapsed = 0u;
        for (;;) {
            id = Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_ID);
            if (IdPending(id) == (BOOL)0 || elapsed >= kEndpointPollLimitMs * 1000u) {
                break;
            }
            DelayUs(kEndpointPollUs);
            elapsed += kEndpointPollUs;
        }
        if (id != WIFI_ENDPOINT_ID) {
            return FailBringup("endpoint");
        }
        gState.endpointId = id;
        gState.endpointOk = TRUE;
    }

    /* LTSSM training to L0 (L1 waits for L0 / PORT_DEBUG1.LINK_UP). */
    if (qcomPcieWaitLink(&pcie, WIFI_LINK_TIMEOUT_MS * 1000u,
                         WIFI_LINK_POLL_MS * 1000u, &info) != QCOM_OK) {
        return FailBringup("ltssm");
    }

    /* iATU region 1: the 32-bit memory window (CPU address == PCI address). */
    if (qcomPcieIatuProgram(&pcie, 1u, QCOM_PCIE_ATU_TYPE_MEM, BOARD_PCIE0_MEM_BASE,
                            BOARD_PCIE0_MEM_SIZE, BOARD_PCIE0_MEM_BASE) != QCOM_OK) {
        return FailBringup("iatu-mem");
    }

    /* BAR0 sizing and placement inside the memory window. */
    savedBar = Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0);
    Wr(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0, 0xFFFFFFFFu);
    barMask = Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0);
    Wr(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0, savedBar);
    barSize = BarSizeOf(barMask);
    barAt = BarPlace(BOARD_PCIE0_MEM_BASE, BOARD_PCIE0_MEM_SIZE, barSize);
    if (barSize < kBarMinAlign || barAt == 0u) {
        return FailBringup("bar");
    }
    Wr(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0, (UINT32)barAt | (barMask & 0xFu));
    if (BarIs64(barMask) != (BOOL)0) {
        Wr(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR1, (UINT32)(barAt >> 32));
    }
    Wr(WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND,
       Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND) | WIFI_PCI_CMD_MEMORY | WIFI_PCI_CMD_MASTER);
    if ((Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0) & ~0xFu) != (UINT32)barAt ||
        (Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND) & WIFI_PCI_CMD_MEMORY) == 0u ||
        (Rd(WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND) & WIFI_PCI_CMD_MASTER) == 0u) {
        return FailBringup("bar");
    }
    gState.barAddress = (UINT32)barAt;
    gState.barBytes = (UINT32)barSize;
    gState.barOffset = (UINT32)(barAt - BOARD_PCIE0_MEM_BASE);

    /* Apps SMMU stream 0x1401: bypass context bank (never a firmware translating bank). */
    if (SetupSmmuBypass() == (BOOL)0) {
        return FailBringup("smmu");
    }
    gState.bringupOk = TRUE;
    gState.error = "ok";
    RunSurvey(); /* refresh the survey with the powered link state */
    return TRUE;
}

/* ============================================================================================
 * Stage 3: MHI boot + link model
 * ============================================================================================ */

UINT32 MhiIoRead(VOID *ctx, UINT32 reg)
{
    (VOID)ctx;
    if ((UINT64)gState.barOffset + (UINT64)reg + 4u > (UINT64)BOARD_PCIE0_MEM_SIZE) {
        return 0u;
    }
    return Rd(WIFI_WIN_MEM, gState.barOffset + reg);
}

VOID MhiIoWrite(VOID *ctx, UINT32 reg, UINT32 value)
{
    (VOID)ctx;
    if ((UINT64)gState.barOffset + (UINT64)reg + 4u > (UINT64)BOARD_PCIE0_MEM_SIZE) {
        return;
    }
    Wr(WIFI_WIN_MEM, gState.barOffset + reg, value);
}

BOOL FailLink(const CHAR8 *what)
{
    gState.error = what;
    gState.bringupOk = FALSE;
    gState.linkAttempted = TRUE;
    SafeOffHardware();
    return FALSE;
}

BOOL RunLink(VOID)
{
    const WifiFirmwareIo *fw;
    const UINT8 *digest;
    WifiDmaArena dma;
    WifiArena arena;
    UINT8 chunk[WIFI_FW_VERIFY_CHUNK];
    UINT64 sblBus = 0u;
    UINT64 tableBus = 0u;
    UINT32 sblBytes = 0u;
    UINT32 tableBytes = 0u;
    UINT8 *ctxVa = 0;
    UINT64 ctxBus = 0u;
    UINT32 phase;

    if (gState.linkAttempted != (BOOL)0) {
        return gState.mhiAttempted;
    }
    gState.linkAttempted = TRUE;
    if (gState.bringupOk == (BOOL)0) {
        gState.error = "no-link";
        return FALSE;
    }
    if (gOps == 0 || gOps->firmware == 0 || gOps->firmwareDigest == 0 ||
        gOps->getDmaArena == 0) {
        return FailLink("no-firmware-source");
    }
    fw = gOps->firmware(gOps->ctx);
    digest = gOps->firmwareDigest(gOps->ctx);
    if (fw == 0 || digest == 0) {
        return FailLink("no-firmware-source");
    }
    ZeroBytes(&dma, sizeof(dma));
    if (gOps->getDmaArena(gOps->ctx, &dma) == (BOOL)0 || dma.cpu == 0 ||
        dma.bytes == 0u) {
        return FailLink("no-dma-arena");
    }
    wifiArenaInit(&arena, dma.cpu, dma.bus, dma.bytes);
    if (wifiFirmwareVerify(fw, digest, chunk, WIFI_FW_VERIFY_CHUNK, &gState.fwImage) ==
        (BOOL)0) {
        return FailLink("firmware-hash");
    }
    if (wifiFirmwareLoad(fw, &gState.fwImage, &arena, &sblBus, &sblBytes, &tableBus,
                         &tableBytes) == (BOOL)0) {
        return FailLink("firmware-load");
    }
    ctxVa = wifiArenaAlloc(&arena, WIFI_MHI_CONTEXT_BYTES, &ctxBus);
    if (ctxVa == 0) {
        return FailLink("arena");
    }
    if (wifiMhiContextsPlan(&gState.mhiCtx, ctxVa, ctxBus, WIFI_MHI_CONTEXT_BYTES) ==
        (BOOL)0) {
        return FailLink("mhi-contexts");
    }
    gState.mhiCtxPlanned = TRUE;
    gState.mhiCtxProgrammed = FALSE;
    ZeroBytes(&gState.mhiIo, sizeof(gState.mhiIo));
    gState.mhiIo.ctx = &gState;
    gState.mhiIo.read = &MhiIoRead;
    gState.mhiIo.write = &MhiIoWrite;
    if (wifiMhiOpen(&gState.mhi, &gState.mhiIo, gState.barBytes) == (BOOL)0) {
        return FailLink("mhi-layout");
    }
    gState.mhiAttempted = TRUE;
    (void)wifiMhiClearRxVectors(&gState.mhi);
    phase = wifiMhiBegin(&gState.mhi, WIFI_FW_BHI_MSI_VECTOR, sblBus, sblBytes, tableBus,
                         tableBytes, WIFI_FW_BHI_SEQ_DEFAULT);
    if (phase == WIFI_MHI_PHASE_FAILED) {
        return FailLink(wifiMhiErrorName(gState.mhi.error));
    }
    gState.mhiDeadlineUs = gState.nowUs + (UINT64)WIFI_MHI_BOOT_TIMEOUT_MS * 1000u;
    wifiLinkInit(&gState.link);
    return TRUE;
}

VOID StepMhiAndLink(VOID)
{
    if (gState.bringupOk == (BOOL)0 || gState.mhiAttempted == (BOOL)0) {
        return;
    }
    if (gState.mhi.phase != WIFI_MHI_PHASE_DONE && gState.mhi.phase != WIFI_MHI_PHASE_FAILED) {
        UINT32 phase = wifiMhiStep(&gState.mhi);
        if (phase == WIFI_MHI_PHASE_NEED_CONTEXTS && gState.mhiCtxProgrammed == (BOOL)0 &&
            gState.mhiCtxPlanned != (BOOL)0) {
            wifiMhiContextsProgram(&gState.mhiCtx, &gState.mhi.io, gState.mhi.reglen);
            gState.mhiCtxProgrammed = TRUE;
            phase = wifiMhiContextsDone(&gState.mhi);
        }
        if (phase == WIFI_MHI_PHASE_FAILED) {
            (void)FailLink(wifiMhiErrorName(gState.mhi.error));
            return;
        }
        if (phase != WIFI_MHI_PHASE_DONE) {
            RefreshNow();
            if (gState.nowUs > gState.mhiDeadlineUs) {
                (void)wifiMhiTimedOut(&gState.mhi);
                (void)FailLink(wifiMhiErrorName(gState.mhi.error));
                return;
            }
        }
    }
    if (gState.mhi.phase == WIFI_MHI_PHASE_DONE &&
        (gState.link.phase == WIFI_LINK_PHASE_OFFLINE ||
         gState.link.phase == WIFI_LINK_PHASE_MHI_BOOT)) {
        (void)wifiLinkMhiReady(&gState.link, NowMs());
    }
    if (gState.link.phase != WIFI_LINK_PHASE_OFFLINE &&
        gState.link.phase != WIFI_LINK_PHASE_MHI_BOOT && !gState.tornDown) {
        (void)wifiLinkPoll(&gState.link, NowMs());
    }
}

} /* namespace */

/* ============================================================================================
 * C ABI
 * ============================================================================================ */

extern "C" BOOL wifi_init(VOID)
{
    DriverStage target;

    ZeroBytes(&gState, sizeof(gState));
    gState.stage = DRV_STAGE_INERT;
    gState.initialized = TRUE;
    gState.ops = gOps;
    gState.error = "inert";
    target = featureGetStage(FEATURE_SW_WIFI);
    if (target == DRV_STAGE_INERT) {
        return TRUE; /* stage 0: zero ops, zero MMIO */
    }
    if (gOpsBound == (BOOL)0 || gOps == 0) {
        return FALSE;
    }
    if (target != DRV_STAGE_SURVEY && target != DRV_STAGE_INIT &&
        target != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    gState.stage = target;
    gState.gen = featureGetParam(FEATURE_PARAM_WIFI_GEN);
    if (gState.gen < 1u || gState.gen > 3u) {
        gState.gen = 2u; /* Gen2 default speed cap unless piano-wifi-gen=3 */
    }
    gState.arb = qcomBusArbiterGlobal();
    SetupReg(&gState.gcc, WIFI_WIN_GCC, 0u);
    SetupReg(&gState.rsc, WIFI_WIN_RSC_DRV2, 0u);
    SetupReg(&gState.smmu, WIFI_WIN_SMMU, 0u);
    gState.spmi.ctx = &gState;
    gState.spmi.rd32 = &SpmiRd;
    gState.spmi.wr32 = &SpmiWr;
    gState.spmi.udelay = &SpmiDelay;
    RefreshNow();
    RunSurvey();
    if (target >= DRV_STAGE_INIT) {
        (void)Bringup();
    }
    if (target == DRV_STAGE_ACTIVE && gState.bringupOk != (BOOL)0) {
        (void)RunLink();
        if (gState.bringupOk != (BOOL)0) {
            StepMhiAndLink();
        }
    }
    return TRUE;
}

extern "C" VOID wifi_reset(VOID)
{
    ZeroBytes(&gState, sizeof(gState));
    gState.stage = DRV_STAGE_INERT;
}

extern "C" VOID wifi_bind_ops(const WifiOps *ops)
{
    wifi_reset();
    gOps = ops;
    gOpsBound = (ops != 0 && ops->rd32 != 0 && ops->wr32 != 0) ? TRUE : FALSE;
}

extern "C" DriverStage wifi_stage(VOID)
{
    return gState.stage;
}

extern "C" BOOL wifi_poll(VOID)
{
    if (gState.initialized == (BOOL)0 || gState.stage == DRV_STAGE_INERT ||
        gState.tornDown != (BOOL)0) {
        return FALSE;
    }
    RefreshNow();
    gState.pollCount++;
    if (gState.stage == DRV_STAGE_SURVEY) {
        RunSurvey(); /* stage 1 is a read-only survey loop; later stages keep the link survey */
    }
    if (gState.stage >= DRV_STAGE_INIT) {
        if (gState.bringupAttempted == (BOOL)0) {
            (void)Bringup();
        }
        if (gState.bringupOk != (BOOL)0) {
            if (gState.stage == DRV_STAGE_ACTIVE) {
                if (gState.linkAttempted == (BOOL)0) {
                    (void)RunLink();
                }
                if (gState.linkAttempted != (BOOL)0) {
                    StepMhiAndLink();
                }
            }
        }
    }
    if (gState.stage == DRV_STAGE_SURVEY) {
        return gState.survey.valid;
    }
    return (gState.bringupOk != (BOOL)0 && gState.tornDown == (BOOL)0) ? TRUE : FALSE;
}

extern "C" BOOL wifi_teardown(VOID)
{
    if (gState.initialized == (BOOL)0 || gOpsBound == (BOOL)0 ||
        gState.stage < DRV_STAGE_INIT) {
        return FALSE;
    }
    if (gState.tornDown != (BOOL)0) {
        return TRUE;
    }
    SafeOffHardware();
    gState.bringupOk = FALSE;
    gState.tornDown = TRUE;
    if (gState.error == 0 || gState.error[0] == 'o' || gState.error[0] == 'i') {
        gState.error = "torn down";
    }
    return TRUE;
}

extern "C" BOOL wifi_get_survey(WifiSurvey *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    *out = gState.survey;
    return gState.survey.valid;
}

extern "C" BOOL wifi_get_status(WifiStatus *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    ZeroBytes(out, sizeof(*out));
    out->stage = gState.stage;
    out->initialized = gState.initialized;
    out->opsBound = gOpsBound;
    out->gen = gState.gen;
    out->bringupAttempted = gState.bringupAttempted;
    out->bringupOk = gState.bringupOk;
    out->error = gState.error;
    out->hwOwned = gState.hwOwned;
    out->railsAcquired = gState.railsAcquired;
    out->railsVoted = gState.railsVoted;
    out->railsEnabled = gState.railsEnabled;
    out->smmuInitOk = gState.smmuInit;
    out->smmuBypassOk = gState.smmuBypassOk;
    out->smmuBypassSlot = gState.bypassSlot;
    out->smmuBypassBank = gState.bypassBank;
    out->endpointOk = gState.endpointOk;
    out->endpointId = gState.endpointId;
    out->barAddress = gState.barAddress;
    out->barBytes = gState.barBytes;
    out->perstLowMs = gState.perstLowMs;
    out->mhiAttempted = gState.mhiAttempted;
    out->mhiPhase = gState.mhi.phase;
    out->mhiError = gState.mhi.error;
    out->linkAttempted = gState.linkAttempted;
    out->linkPhase = gState.link.phase;
    out->linkError = gState.link.error;
    out->scanCount = gState.link.scanCount;
    out->associated = gState.link.associated;
    out->pollCount = gState.pollCount;
    out->teardowns = gState.teardowns;
    out->surveyRuns = gState.surveyRuns;
    return TRUE;
}

extern "C" BOOL wifi_get_link(WifiLinkStatus *out)
{
    if (out == 0 || gState.initialized == (BOOL)0) {
        return FALSE;
    }
    ZeroBytes(out, sizeof(*out));
    out->phase = gState.link.phase;
    out->error = gState.link.error;
    out->associated = gState.link.associated;
    out->aid = gState.link.aid;
    out->channel = gState.link.channel;
    out->band = gState.link.band;
    out->scanCount = gState.link.scanCount;
    out->scanSeq = gState.link.scanSeq;
    out->assocSeq = gState.link.assocSeq;
    out->scansRequested = gState.link.scansRequested;
    out->scansCompleted = gState.link.scansCompleted;
    out->assocsRequested = gState.link.assocsRequested;
    out->assocsCompleted = gState.link.assocsCompleted;
    out->disconnects = gState.link.disconnects;
    out->qmiReady = gState.link.qmiReady;
    out->events = gState.link.events;
    out->mhiPhase = gState.mhi.phase;
    out->mhiError = gState.mhi.error;
    out->txRingPending = gState.link.txRing.pending;
    out->rxRingPending = gState.link.rxRing.pending;
    return TRUE;
}

extern "C" BOOL wifi_get_rail(UINT32 index, WifiRailStatus *out)
{
    if (out == 0 || gState.initialized == (BOOL)0 || index >= WIFI_RAIL_COUNT) {
        return FALSE;
    }
    *out = gState.rails[index];
    out->supply = kWifiRails[index].supply;
    out->cmdDb = kWifiRails[index].cmdDb;
    out->voted = kWifiRails[index].voted;
    return TRUE;
}

extern "C" BOOL wifi_read_gpio(UINT32 gpio, WifiGpioSurvey *out)
{
    UINT32 io;

    if (out == 0 || gState.initialized == (BOOL)0 || gState.stage == DRV_STAGE_INERT ||
        gOpsBound == (BOOL)0 || gOps == 0) {
        return FALSE;
    }
    ZeroBytes(out, sizeof(*out));
    out->gpio = gpio;
    out->reserved = boardGpioIsReserved(gpio);
    if (out->reserved != (BOOL)0) {
        return FALSE; /* zero MMIO for firmware-reserved GPIOs */
    }
    out->cfg = Rd(WIFI_WIN_TLMM, wifiPinCfgOffset(gpio));
    io = Rd(WIFI_WIN_TLMM, wifiPinIoOffset(gpio));
    out->io = io;
    out->readOk = TRUE;
    out->level = ((io & WIFI_TLMM_IO_IN) != 0u) ? TRUE : FALSE;
    return TRUE;
}

extern "C" BOOL wifi_link_scan(UINT32 bandMask)
{
    if (gState.initialized == (BOOL)0 || gState.stage != DRV_STAGE_ACTIVE ||
        gState.tornDown != (BOOL)0 || gState.bringupOk == (BOOL)0 ||
        gState.mhi.phase != WIFI_MHI_PHASE_DONE) {
        return FALSE;
    }
    return wifiLinkRequestScan(&gState.link, bandMask, NowMs(),
                               (UINT64)WIFI_LINK_SCAN_TIMEOUT_MS);
}

extern "C" BOOL wifi_link_associate(UINT32 entryIndex)
{
    if (gState.initialized == (BOOL)0 || gState.stage != DRV_STAGE_ACTIVE ||
        gState.tornDown != (BOOL)0 || gState.bringupOk == (BOOL)0 ||
        gState.mhi.phase != WIFI_MHI_PHASE_DONE) {
        return FALSE;
    }
    return wifiLinkRequestAssociate(&gState.link, entryIndex, NowMs(),
                                    (UINT64)WIFI_LINK_ASSOC_TIMEOUT_MS);
}

extern "C" BOOL wifi_link_disconnect(VOID)
{
    if (gState.initialized == (BOOL)0 || gState.stage != DRV_STAGE_ACTIVE ||
        gState.tornDown != (BOOL)0 || gState.bringupOk == (BOOL)0) {
        return FALSE;
    }
    wifiLinkDisconnect(&gState.link);
    return TRUE;
}

extern "C" BOOL wifi_link_feed(const UINT8 *msg, UINT32 len)
{
    if (gState.initialized == (BOOL)0 || gState.stage != DRV_STAGE_ACTIVE ||
        gState.tornDown != (BOOL)0 || gState.bringupOk == (BOOL)0 ||
        gState.link.phase == WIFI_LINK_PHASE_OFFLINE) {
        return FALSE;
    }
    return wifiLinkFeedMessage(&gState.link, msg, len);
}
