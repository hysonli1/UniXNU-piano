/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* thermal_test.cpp — host ASan/UBSan test suite for ThermalDriver, ThermalPolicy, and
 * ThermalHwAdapter (TSENS v2 0xFFFFFFFF guard & staleness, PMK8550 ADC5-Gen3/Gen4 SDAM +
 * QcomBusArbiter 'THRM' serialization, CPUCP SCMI PERF 0x13 stage gating, stepped
 * hysteresis pressure ladder, CeilingArbiter GPU ceilings, and truthful telemetry). */
#include "types.h"
#include "ThermalDriver.h"
#include "ThermalPolicy.h"
#include "ThermalHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"

#include <stdio.h>
#include <string.h>

using namespace pianothermal;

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

/* ---- Helpers --------------------------------------------------------------------------- */

static inline UINT32 makeTsensRaw(INT32 deciC, BOOL valid)
{
    UINT32 w = ((UINT32)deciC) & QCOM_TSENS_TEMP_MASK;
    if (valid != FALSE) {
        w |= QCOM_TSENS_VALID_BIT;
    }
    return w;
}

static UINT16 ratiometricCodeForOhms(UINT64 ohms, UINT32 fullScale, UINT32 pullUp)
{
    const UINT64 num = ohms * (UINT64)fullScale;
    const UINT64 den = ohms + (UINT64)pullUp;
    return (UINT16)((num + den / 2ULL) / den);
}

/* ---- Stateful Fake Hardware (4x TSENS, SPMI v7 + SDAM PBS, CPUCP SCMI PERF) ------------ */

struct FakeHw {
    /* Clock */
    UINT64 nowUs;

    /* 4x TSENS */
    UINT32 tsensRaw[QCOM_SOC_TSENS_COUNT][QCOM_TSENS_MAX_SENSORS];
    UINT32 tsensFailOnce[QCOM_SOC_TSENS_COUNT][QCOM_TSENS_MAX_SENSORS];
    UINT32 tsensReadCount;
    UINT32 tsensWriteCount;
    UINT32 srotReadCount;

    /* SPMI v7 + SDAM PPID 0x090 */
    UINT32 spmiVersion;
    UINT32 apidCount;
    UINT32 apidMap[8];
    UINT32 apidOwner[8];
    UINT32 adcApid;
    UINT32 spmiCoreWrites;
    UINT32 spmiCnfgWrites;
    UINT32 spmiChnlWrites;
    UINT32 spmiObsWrites;
    UINT8  sdam[256];
    UINT8  lastCmd[QCOM_ADC5_CONFIG_BYTES];
    BOOL   badSdamWrite;
    BOOL   injectConvFault;
    BOOL   neverReady;
    BOOL   neverEoc;
    UINT16 adcCodeByCh[BOARD_ADC_CORE_THERM_COUNT];
    UINT32 adcConversions;
    UINT32 adcStaleClears;
    UINT32 obsLastCmd;
    UINT32 obsLastRdata0;
    UINT32 obsLastRdata1;
    UINT32 chnlLastWdata0;
    UINT32 chnlLastWdata1;
    UINT32 chnlLastCmd;
    UINT32 chnlStatus;
    UINT32 observedOwnerDuringSpmi;
    QcomBusArbiter *arbiter;

    /* CPUCP SCMI PERF (0x13) */
    UINT32 scmiShmem[QCOM_SCMI_SHARED_BYTES / 4u];
    UINT32 scmiWrites;
    UINT32 scmiDoorbells;
    UINT32 scmiDescribeCalls;
    UINT32 scmiSetCalls;
    UINT32 scmiLastLevel[PIANO_THERMAL_CPU_DOMAINS];
    UINT32 scmiLevels[PIANO_THERMAL_CPU_DOMAINS][4];
    UINT32 scmiLevelCount[PIANO_THERMAL_CPU_DOMAINS];
    BOOL   scmiDropReply;
};

static FakeHw gHw;

static void fakeHwReset(QcomBusArbiter *arb)
{
    memset(&gHw, 0, sizeof(gHw));
    gHw.arbiter = arb;
    if (arb != 0) {
        qcomBusArbiterReset(arb);
    }
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gHw.tsensRaw[c][s] = makeTsensRaw(350, TRUE); /* 35.0 C baseline */
        }
    }

    gHw.spmiVersion = 0x70010000u;
    gHw.apidCount = 4u;
    gHw.adcApid = 2u;
    gHw.apidMap[2] = ((UINT32)QCOM_ADC5_PMK8550_PPID << QCOM_SPMI_PPID_SHIFT);
    gHw.apidOwner[2] = QCOM_SPMI_EE_AP;
    gHw.sdam[QCOM_ADC5_REG_TYPE] = QCOM_ADC5_TYPE_ADC;
    gHw.sdam[QCOM_ADC5_REG_SUBTYPE] = QCOM_ADC5_SUBTYPE_ADC;
    gHw.sdam[QCOM_ADC5_REG_SDAM_SIZE] = 0x80u;
    gHw.sdam[QCOM_ADC5_REG_HS] = QCOM_ADC5_HS_READY;

    /* Default plausible thermistor codes (~25 C for Gen4 and Gen3). */
    const UINT16 gen4_25c = ratiometricCodeForOhms(100000ULL, QCOM_ADC5_FULL_SCALE_GEN4,
                                                   QCOM_ADC5_PULL_UP_OHMS);
    const UINT16 gen3_35c = ratiometricCodeForOhms(66369ULL, QCOM_ADC5_FULL_SCALE_GEN3,
                                                   QCOM_ADC5_PULL_UP_OHMS);
    for (UINT32 i = 0u; i < BOARD_ADC_CORE_THERM_COUNT; ++i) {
        gHw.adcCodeByCh[i] = (isAdcChannelGen4(kBoardAdcChannels[i].code) != FALSE)
                                 ? gen4_25c
                                 : gen3_35c;
    }

    gHw.scmiShmem[QCOM_SCMI_OFF_STATUS >> 2] = QCOM_SCMI_STATUS_FREE;
    /* Deliberately unsorted domain 0 levels to verify ascending sort. */
    gHw.scmiLevelCount[0] = 4u;
    gHw.scmiLevels[0][0] = 2000000u;
    gHw.scmiLevels[0][1] = 384000u;
    gHw.scmiLevels[0][2] = 3000000u;
    gHw.scmiLevels[0][3] = 1000000u;
    gHw.scmiLevelCount[1] = 4u;
    gHw.scmiLevels[1][0] = 1017000u;
    gHw.scmiLevels[1][1] = 2000000u;
    gHw.scmiLevels[1][2] = 3000000u;
    gHw.scmiLevels[1][3] = 4000000u;
}

static UINT64 fakeNowTicks(VOID *ctx)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    return archTimerUsToTicks(hw->nowUs, ARCH_TIMER_CNTFRQ_HZ);
}

static UINT64 fakeNowUs(VOID *ctx)
{
    return static_cast<FakeHw *>(ctx)->nowUs;
}

static VOID fakeDelayUs(VOID *ctx, UINT32 us)
{
    static_cast<FakeHw *>(ctx)->nowUs += (UINT64)us;
}

static UINT32 fakeTsensRead(UINT32 ctrl, UINT32 offset)
{
    gHw.tsensReadCount++;
    if (offset < QCOM_TSENS_STATUS_BASE) {
        return 0u;
    }
    const UINT32 s = (offset - QCOM_TSENS_STATUS_BASE) / QCOM_TSENS_STATUS_STRIDE;
    if (ctrl >= QCOM_SOC_TSENS_COUNT || s >= QCOM_TSENS_MAX_SENSORS) {
        return 0u;
    }
    if (gHw.tsensFailOnce[ctrl][s] > 0u) {
        gHw.tsensFailOnce[ctrl][s]--;
        return makeTsensRaw(350, FALSE); /* VALID bit low -> retry */
    }
    return gHw.tsensRaw[ctrl][s];
}

static UINT32 fakeTmRd0(VOID *, UINT32 off) { return fakeTsensRead(0u, off); }
static UINT32 fakeTmRd1(VOID *, UINT32 off) { return fakeTsensRead(1u, off); }
static UINT32 fakeTmRd2(VOID *, UINT32 off) { return fakeTsensRead(2u, off); }
static UINT32 fakeTmRd3(VOID *, UINT32 off) { return fakeTsensRead(3u, off); }
static VOID fakeTsensWr(VOID *, UINT32, UINT32) { gHw.tsensWriteCount++; }
static UINT32 fakeSrotRd(VOID *, UINT32 off)
{
    gHw.srotReadCount++;
    return (off == 0x00u) ? 0x20030000u : 0x00200001u;
}

static UINT16 fakeFindAdcCode(UINT8 sid, UINT8 adcCh)
{
    const UINT16 code = (UINT16)(((UINT32)sid << 8) | (UINT32)adcCh);
    for (UINT32 i = 0u; i < BOARD_ADC_CORE_THERM_COUNT; ++i) {
        if (kBoardAdcChannels[i].code == code) {
            return gHw.adcCodeByCh[i];
        }
    }
    return 0x8000u;
}

static VOID fakeHandleSdamTrigger(FakeHw *hw)
{
    if ((hw->sdam[QCOM_ADC5_REG_CONV_REQ] & QCOM_ADC5_CONV_REQ_START) == 0u) {
        return;
    }
    if (hw->sdam[QCOM_ADC5_REG_PERPH_CH] == 0x00u) {
        /* Status clear command */
        hw->adcStaleClears++;
        if ((hw->sdam[QCOM_ADC5_REG_CONV_ERR_CLR] & QCOM_ADC5_CLEAR_REQ) != 0u) {
            hw->sdam[QCOM_ADC5_REG_STATUS1] &= (UINT8)~QCOM_ADC5_STATUS1_FAULT;
            hw->sdam[QCOM_ADC5_REG_CONV_ERR_CLR] = 0u;
        }
        if ((hw->sdam[QCOM_ADC5_REG_EOC_CLR] & QCOM_ADC5_EOC_CHANNEL0) != 0u) {
            hw->sdam[QCOM_ADC5_REG_STATUS1] &= (UINT8)~QCOM_ADC5_STATUS1_EOC;
            hw->sdam[QCOM_ADC5_REG_EOC_STS] &= (UINT8)~QCOM_ADC5_EOC_CHANNEL0;
            hw->sdam[QCOM_ADC5_REG_EOC_CLR] = 0u;
        }
        hw->sdam[QCOM_ADC5_REG_CONV_REQ] = 0u;
        return;
    }
    if ((hw->sdam[QCOM_ADC5_REG_PERPH_CH] & QCOM_ADC5_CHAN_CONV_REQ) != 0u) {
        hw->adcConversions++;
        for (UINT32 i = 0u; i < QCOM_ADC5_CONFIG_BYTES; ++i) {
            hw->lastCmd[i] = hw->sdam[QCOM_ADC5_REG_SID + i];
        }
        hw->sdam[QCOM_ADC5_REG_CONV_REQ] = 0u;
        if (hw->injectConvFault != FALSE) {
            hw->sdam[QCOM_ADC5_REG_STATUS1] = QCOM_ADC5_STATUS1_FAULT;
            return;
        }
        if (hw->neverEoc != FALSE) {
            hw->sdam[QCOM_ADC5_REG_STATUS1] = 0u;
            hw->sdam[QCOM_ADC5_REG_EOC_STS] = 0u;
            return;
        }
        const UINT8 sid = (UINT8)(hw->sdam[QCOM_ADC5_REG_SID] & 0x1Fu);
        const UINT8 ch = hw->sdam[QCOM_ADC5_REG_CH_SEL];
        const UINT16 result = fakeFindAdcCode(sid, ch);
        hw->sdam[QCOM_ADC5_REG_DATA0] = (UINT8)(result & 0xFFu);
        hw->sdam[QCOM_ADC5_REG_DATA1] = (UINT8)((result >> 8) & 0xFFu);
        hw->sdam[QCOM_ADC5_REG_STATUS1] = QCOM_ADC5_STATUS1_EOC;
        hw->sdam[QCOM_ADC5_REG_EOC_STS] = QCOM_ADC5_EOC_CHANNEL0;
    }
}

static UINT32 fakeSpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    if (bus != 0u) {
        return 0u;
    }
    if (hw->arbiter != 0) {
        hw->observedOwnerDuringSpmi = hw->arbiter->spmiLock.ownerTag;
    }
    if (window == QCOM_SPMI_WIN_CORE) {
        if (offset == QCOM_SPMI_CORE_VERSION_OFF) {
            return hw->spmiVersion;
        }
        if (offset == QCOM_SPMI_CORE_COUNT_OFF) {
            return hw->apidCount;
        }
        if (offset >= QCOM_SPMI_APID_MAP_OFF) {
            const UINT32 idx = (offset - QCOM_SPMI_APID_MAP_OFF) / 4u;
            return (idx < 8u) ? hw->apidMap[idx] : 0u;
        }
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        const UINT32 idx = offset / 4u;
        return (idx < 8u) ? hw->apidOwner[idx] : 0u;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        const UINT32 reg = offset % QCOM_SPMI_OBS_STRIDE;
        if (reg == QCOM_SPMI_OBS_STATUS) {
            return QCOM_SPMI_STATUS_DONE;
        }
        if (reg == QCOM_SPMI_OBS_RDATA0) {
            return hw->obsLastRdata0;
        }
        if (reg == QCOM_SPMI_OBS_RDATA1) {
            return hw->obsLastRdata1;
        }
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CHNLS) {
        const UINT32 reg = offset % QCOM_SPMI_CHNL_STRIDE;
        if (reg == QCOM_SPMI_CH_STATUS) {
            return hw->chnlStatus;
        }
        return 0u;
    }
    return 0u;
}

static VOID fakeSpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    if (bus != 0u) {
        return;
    }
    if (hw->arbiter != 0) {
        hw->observedOwnerDuringSpmi = hw->arbiter->spmiLock.ownerTag;
    }
    if (window == QCOM_SPMI_WIN_CORE) {
        hw->spmiCoreWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        hw->spmiCnfgWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        hw->spmiObsWrites++;
        const UINT32 reg = offset % QCOM_SPMI_OBS_STRIDE;
        if (reg == QCOM_SPMI_OBS_CMD) {
            hw->obsLastCmd = value;
            const UINT32 addr = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK;
            const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
            UINT32 w0 = 0u;
            UINT32 w1 = 0u;
            for (UINT32 i = 0u; i < len && i < 4u && (addr + i) < 256u; ++i) {
                UINT8 b = hw->sdam[addr + i];
                if ((addr + i) == QCOM_ADC5_REG_HS && hw->neverReady != FALSE) {
                    b = QCOM_ADC5_HS_BUSY;
                }
                w0 |= (UINT32)b << (8u * i);
            }
            for (UINT32 i = 4u; i < len && i < 8u && (addr + i) < 256u; ++i) {
                w1 |= (UINT32)hw->sdam[addr + i] << (8u * (i - 4u));
            }
            hw->obsLastRdata0 = w0;
            hw->obsLastRdata1 = w1;
        }
        return;
    }
    if (window == QCOM_SPMI_WIN_CHNLS) {
        hw->spmiChnlWrites++;
        const UINT32 reg = offset % QCOM_SPMI_CHNL_STRIDE;
        if (reg == QCOM_SPMI_CH_WDATA0) {
            hw->chnlLastWdata0 = value;
        } else if (reg == QCOM_SPMI_CH_WDATA1) {
            hw->chnlLastWdata1 = value;
        } else if (reg == QCOM_SPMI_CH_CMD) {
            hw->chnlLastCmd = value;
            const UINT32 addr = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK;
            const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
            if (adcWriteOffsetAllowed((UINT8)addr, len) == FALSE) {
                hw->badSdamWrite = TRUE;
                hw->chnlStatus = QCOM_SPMI_STATUS_DENIED;
                return;
            }
            for (UINT32 i = 0u; i < len && i < 4u && (addr + i) < 256u; ++i) {
                hw->sdam[addr + i] = (UINT8)((hw->chnlLastWdata0 >> (8u * i)) & 0xFFu);
            }
            for (UINT32 i = 4u; i < len && i < 8u && (addr + i) < 256u; ++i) {
                hw->sdam[addr + i] = (UINT8)((hw->chnlLastWdata1 >> (8u * (i - 4u))) & 0xFFu);
            }
            hw->chnlStatus = QCOM_SPMI_STATUS_DONE;
            if (addr <= QCOM_ADC5_REG_CONV_REQ &&
                (addr + len) > QCOM_ADC5_REG_CONV_REQ) {
                fakeHandleSdamTrigger(hw);
            }
        }
    }
}

static UINT32 fakeScmiRd(VOID *ctx, UINT32 offset)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    if ((offset & 3u) != 0u || offset + 4u > QCOM_SCMI_SHARED_BYTES) {
        return 0u;
    }
    return hw->scmiShmem[offset >> 2];
}

static VOID fakeScmiWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    hw->scmiWrites++;
    if ((offset & 3u) != 0u || offset + 4u > QCOM_SCMI_SHARED_BYTES) {
        return;
    }
    hw->scmiShmem[offset >> 2] = value;
}

static VOID fakeScmiRing(VOID *ctx)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    hw->scmiDoorbells++;
    if (hw->scmiDropReply != FALSE) {
        return;
    }
    const UINT32 hdrWord = hw->scmiShmem[QCOM_SCMI_OFF_HEADER >> 2];
    const QcomScmiHeader h = qcomScmiDecodeHeader(hdrWord);
    const UINT32 p0 = hw->scmiShmem[(QCOM_SCMI_OFF_PAYLOAD + 0u) >> 2];
    const UINT32 p1 = hw->scmiShmem[(QCOM_SCMI_OFF_PAYLOAD + 4u) >> 2];
    const UINT32 p2 = hw->scmiShmem[(QCOM_SCMI_OFF_PAYLOAD + 8u) >> 2];

    if (h.protocol == QCOM_SOC_SCMI_PROTO_PERF &&
        h.message == QCOM_SCMI_PERF_MSG_DESCRIBE_LEVELS) {
        hw->scmiDescribeCalls++;
        if (p0 >= PIANO_THERMAL_CPU_DOMAINS) {
            hw->scmiShmem[QCOM_SCMI_OFF_PAYLOAD >> 2] = (UINT32)QCOM_SCMI_NOT_FOUND;
            hw->scmiShmem[QCOM_SCMI_OFF_LENGTH >> 2] = 8u;
        } else {
            const UINT32 n = hw->scmiLevelCount[p0];
            hw->scmiShmem[QCOM_SCMI_OFF_PAYLOAD >> 2] = 0u; /* status OK */
            hw->scmiShmem[(QCOM_SCMI_OFF_PAYLOAD + 4u) >> 2] = n;
            for (UINT32 i = 0u; i < n; ++i) {
                const UINT32 base = (QCOM_SCMI_OFF_PAYLOAD + 8u + i * 12u) >> 2;
                hw->scmiShmem[base + 0u] = hw->scmiLevels[p0][i];
                hw->scmiShmem[base + 1u] = 100u + i * 50u;
                hw->scmiShmem[base + 2u] = 200u;
            }
            hw->scmiShmem[QCOM_SCMI_OFF_LENGTH >> 2] = 8u + 4u * (1u + 3u * n);
        }
    } else if (h.protocol == QCOM_SOC_SCMI_PROTO_PERF &&
               h.message == QCOM_SCMI_PERF_MSG_LEVEL_SET) {
        hw->scmiSetCalls++;
        if (p1 < PIANO_THERMAL_CPU_DOMAINS) {
            hw->scmiLastLevel[p1] = p2;
        }
        hw->scmiShmem[QCOM_SCMI_OFF_PAYLOAD >> 2] = 0u;
        hw->scmiShmem[QCOM_SCMI_OFF_LENGTH >> 2] = 8u;
    } else {
        hw->scmiShmem[QCOM_SCMI_OFF_PAYLOAD >> 2] = (UINT32)QCOM_SCMI_NOT_SUPPORTED;
        hw->scmiShmem[QCOM_SCMI_OFF_LENGTH >> 2] = 8u;
    }
    hw->scmiShmem[QCOM_SCMI_OFF_STATUS >> 2] = QCOM_SCMI_STATUS_FREE;
}

static BOOL bindFakeAdapter(HwAdapter *adapter, QcomBusArbiter *arb,
                            BOOL hasSpmi, BOOL hasSpmiChnls, BOOL hasScmi)
{
    HwAdapterIo io = {};
    io.tsensTm[0] = { &gHw, &fakeTmRd0, &fakeTsensWr, &fakeDelayUs };
    io.tsensTm[1] = { &gHw, &fakeTmRd1, &fakeTsensWr, &fakeDelayUs };
    io.tsensTm[2] = { &gHw, &fakeTmRd2, &fakeTsensWr, &fakeDelayUs };
    io.tsensTm[3] = { &gHw, &fakeTmRd3, &fakeTsensWr, &fakeDelayUs };
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        io.tsensSrot[c] = { &gHw, &fakeSrotRd, &fakeTsensWr, 0 };
    }
    io.hasSpmi = hasSpmi;
    io.hasSpmiChnls = hasSpmiChnls;
    io.spmi = { &gHw, &fakeSpmiRd, &fakeSpmiWr, &fakeDelayUs };
    io.hasScmi = hasScmi;
    io.scmi = { &gHw, &fakeScmiRd, &fakeScmiWr, &fakeScmiRing, &fakeNowUs, &fakeDelayUs };
    io.arbiter = arb;
    io.nowTicks = &fakeNowTicks;
    io.nowUs = &fakeNowUs;
    io.delayUs = &fakeDelayUs;
    io.timeCtx = &gHw;
    return adapter->bindIo(io);
}

/* ---- Tests ----------------------------------------------------------------------------- */

static void testStage0Inert(void)
{
    QcomBusArbiter arb = {};
    HwAdapter adapter = {};
    ThermalSnapshot snap = {};

    fakeHwReset(&arb);
    telemetryReset();
    bootArgsStoreReset();

    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, TRUE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
    CHECK(piano_thermal_poll(1000ULL) == FALSE);
    CHECK(piano_thermal_set_profile(THERMAL_PROFILE_POWER_SAVER) == FALSE);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.stage == DRV_STAGE_INERT);
    CHECK(piano_thermal_snapshot(0) == FALSE);

    CHECK(gHw.tsensReadCount == 0u);
    CHECK(gHw.tsensWriteCount == 0u);
    CHECK(gHw.srotReadCount == 0u);
    CHECK(gHw.spmiChnlWrites == 0u);
    CHECK(gHw.spmiObsWrites == 0u);
    CHECK(gHw.scmiWrites == 0u);
    CHECK(gHw.scmiDoorbells == 0u);
    piano_thermal_bind_ops(0);
}

static void testStage1SurveyReadOnly(void)
{
    QcomBusArbiter arb = {};
    HwAdapter adapter = {};
    ThermalSnapshot snap = {};
    TelemetrySnapshot tsnap = {};

    fakeHwReset(&arb);
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=500", "") == TRUE);

    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, TRUE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(piano_thermal_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_thermal_poll_period_ms() == 500u);
    CHECK(gHw.tsensReadCount == kTsensTotalSensors);
    CHECK(gHw.srotReadCount == 8u); /* ver + ctrl for 4 controllers */
    CHECK(gHw.tsensWriteCount == 0u);
    CHECK(gHw.spmiChnlWrites == 0u); /* strictly zero SPMI writes in Stage 1 */
    CHECK(gHw.spmiCoreWrites == 0u);
    CHECK(gHw.spmiCnfgWrites == 0u);
    CHECK(gHw.adcConversions == 0u);
    CHECK(gHw.scmiWrites == 0u);
    CHECK(gHw.scmiDoorbells == 0u); /* strictly zero doorbells in Stage 1 */
    CHECK(adapter.scmiDoorbells() == 0u);
    CHECK(arb.spmiLock.ownerTag == 0u);
    CHECK(arb.spmiLock.acquires == 1u); /* survey acquired & released 'THRM' lock */

    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.adcSurveyed == TRUE);
    CHECK(snap.adcWritable == TRUE);
    CHECK(snap.scmiReady == TRUE);
    CHECK(snap.hasEacc == TRUE && snap.eaccMc == 35000);
    CHECK(snap.hasPacc == TRUE && snap.paccMc == 35000);
    CHECK(snap.hasGpu == TRUE && snap.gpuMc == 35000);
    CHECK(snap.hasBatt == FALSE); /* no ADC conversion in Stage 1 */

    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == TRUE && tsnap.tempEaccMc == 35000);
    CHECK(tsnap.hasPaccTemp == TRUE && tsnap.tempPaccMc == 35000);
    CHECK(tsnap.hasGpuTemp == TRUE && tsnap.tempGpuMc == 35000);
    CHECK(tsnap.hasBattTemp == FALSE);

    /* Repeated Stage 1 polls stay strictly read-only. */
    CHECK(piano_thermal_poll(500000ULL) == TRUE);
    CHECK(gHw.spmiChnlWrites == 0u);
    CHECK(gHw.scmiWrites == 0u);
    CHECK(gHw.scmiDoorbells == 0u);
    CHECK(piano_thermal_set_profile(THERMAL_PROFILE_PERFORMANCE) == FALSE);

    piano_thermal_reset();
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == FALSE && tsnap.hasPaccTemp == FALSE &&
          tsnap.hasGpuTemp == FALSE && tsnap.hasBattTemp == FALSE);
    piano_thermal_bind_ops(0);
}

static void testTsensGuardStalenessAndZones(void)
{
    QcomBusArbiter arb = {};
    HwAdapter adapter = {};
    ThermalSnapshot snap = {};
    TelemetrySnapshot tsnap = {};
    CHAR8 kv[512];
    BOOL overflow = FALSE;

    /* 1. Cold-start 0xFFFFFFFF bus-error words MUST be rejected (never -0.1 C or 0 C). */
    fakeHwReset(&arb);
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=1000", "") == TRUE);
    for (UINT32 s = 0u; s < 15u; ++s) {
        gHw.tsensRaw[0][s] = 0xFFFFFFFFu;
    }
    /* Put hot values on non-zone sensors to prove exact zone boundaries. */
    gHw.tsensRaw[0][0] = makeTsensRaw(950, TRUE);  /* aoss-0 (not eACC) */
    gHw.tsensRaw[0][13] = makeTsensRaw(950, TRUE); /* cpuss-0-0 (not eACC) */
    gHw.tsensRaw[0][14] = makeTsensRaw(950, TRUE); /* cpuss-0-1 (not eACC) */
    gHw.tsensRaw[1][0] = makeTsensRaw(990, TRUE);  /* aoss-1 (not pACC) */
    gHw.tsensRaw[1][5] = makeTsensRaw(990, TRUE);  /* cpuss-1-0 (not pACC) */
    gHw.tsensRaw[1][6] = makeTsensRaw(990, TRUE);  /* cpuss-1-1 (not pACC) */
    gHw.tsensRaw[2][0] = makeTsensRaw(980, TRUE);  /* aoss-2 (not GPU) */
    gHw.tsensRaw[2][9] = makeTsensRaw(980, TRUE);  /* modem0 (not GPU) */
    gHw.tsensRaw[2][15] = makeTsensRaw(980, TRUE); /* video (not GPU) */
    /* Valid zone hot values */
    gHw.tsensRaw[1][4] = makeTsensRaw(520, TRUE);  /* cpu-1-1-1 -> 52.0 C */
    gHw.tsensRaw[2][8] = makeTsensRaw(610, TRUE);  /* gpuss-7 -> 61.0 C */
    /* Transient VALID=0 retry succeeds on 2nd read */
    gHw.tsensFailOnce[1][4] = 1u;
    /* Implausible temp (> 125.0 C) ignored */
    gHw.tsensRaw[1][1] = makeTsensRaw(1400, TRUE);
    gHw.tsensRaw[2][1] = makeTsensRaw(-500, TRUE);

    CHECK(bindFakeAdapter(&adapter, &arb, FALSE, FALSE, FALSE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == FALSE && snap.eaccMc == 0);
    CHECK(snap.tsensBusErrors > 0u);
    CHECK(snap.hasPacc == TRUE && snap.paccMc == 52000);
    CHECK(snap.hasGpu == TRUE && snap.gpuMc == 61000);

    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == FALSE);
    CHECK(tsnap.hasPaccTemp == TRUE && tsnap.tempPaccMc == 52000);
    CHECK(tsnap.hasGpuTemp == TRUE && tsnap.tempGpuMc == 61000);
    (void)telemetryFormatObserveKv(kv, (UINT32)sizeof(kv), &overflow);
    CHECK(overflow == FALSE);
    CHECK(strstr(kv, "temp.eacc_mc=") == 0);
    CHECK(strstr(kv, "temp.pacc_mc=52000") != 0);
    CHECK(strstr(kv, "temp.gpu_mc=61000") != 0);

    /* 2. Now make eACC valid at t=1s, fail within maxAge (t=3s -> held), fail past
     * maxAge (t=5s > 3s -> stale, hasEacc becomes FALSE). */
    gHw.tsensRaw[0][12] = makeTsensRaw(485, TRUE); /* cpu-0-5-1 -> 48.5 C */
    gHw.tsensRaw[0][0] = 0xFFFFFFFFu;
    gHw.tsensRaw[0][13] = 0xFFFFFFFFu;
    gHw.tsensRaw[0][14] = 0xFFFFFFFFu;
    CHECK(piano_thermal_poll(1000000ULL) == TRUE);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == TRUE && snap.eaccMc == 48500);

    gHw.tsensRaw[0][12] = 0xFFFFFFFFu;
    CHECK(piano_thermal_poll(3000000ULL) == TRUE); /* age = 2s <= 3s */
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == TRUE && snap.eaccMc == 48500);

    CHECK(piano_thermal_poll(5000000ULL) == TRUE); /* age = 4s > 3s -> stale */
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == FALSE && snap.eaccMc == 0);
    CHECK(snap.tsensStaleSensors > 0u);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == FALSE);

    /* Backwards timestamp is treated as stale rather than accepted fresh. */
    gHw.tsensRaw[0][1] = makeTsensRaw(420, TRUE);
    CHECK(piano_thermal_poll(10000000ULL) == TRUE);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == TRUE && snap.eaccMc == 42000);
    gHw.tsensRaw[0][1] = 0xFFFFFFFFu;
    CHECK(piano_thermal_poll(9000000ULL) == TRUE);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == FALSE);

    piano_thermal_bind_ops(0);
}

static void testAdc5Gen3AndArbiter(void)
{
    QcomBusArbiter arb = {};
    HwAdapter adapter = {};
    ThermalSnapshot snap = {};
    TelemetrySnapshot tsnap = {};

    /* 1. All 11 channels: Gen4 (SID 7) 0x8000 is valid ~25 C; Gen3 (SID 0/1) 0x8000 invalid. */
    fakeHwReset(&arb);
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-thermal=2 piano-thermal-poll=1000", "") == TRUE);
    gHw.adcCodeByCh[0] = 0x8000u; /* pmih010x_batt_therm (Gen4) -> ~25.0 C valid */
    gHw.adcCodeByCh[4] = 0x8000u; /* pm8550_cpu_therm (Gen3) -> invalid no-data */
    gHw.sdam[QCOM_ADC5_REG_STATUS1] = QCOM_ADC5_STATUS1_FAULT | QCOM_ADC5_STATUS1_EOC;
    gHw.sdam[QCOM_ADC5_REG_EOC_STS] = QCOM_ADC5_EOC_CHANNEL0;

    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, TRUE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(piano_thermal_stage() == DRV_STAGE_INIT);
    CHECK(gHw.scmiDescribeCalls == 2u); /* Stage 2 discovers OPP domains 0 & 1 */
    CHECK(gHw.scmiSetCalls == 0u);      /* Stage 2 does ZERO LEVEL_SET throttling */
    CHECK(gHw.badSdamWrite == FALSE);
    CHECK(gHw.adcStaleClears >= 2u);    /* cleared stale fault & stale EOC */
    CHECK(gHw.adcConversions == BOARD_ADC_CORE_THERM_COUNT);
    CHECK(arb.spmiLock.ownerTag == 0u);

    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.adcSurveyed == TRUE && snap.adcWritable == TRUE);
    CHECK(snap.hasBatt == TRUE);
    CHECK(snap.battMc >= 24000 && snap.battMc <= 26000);
    CHECK((snap.adcValidMask & BIT(0)) != 0u);
    CHECK((snap.adcValidMask & BIT(4)) == 0u); /* Gen3 0x8000 rejected */
    CHECK((snap.adcValidMask & BIT(10)) != 0u); /* XO valid */
    CHECK(snap.cpuLevelCount[0] == 4u && snap.cpuLevelCount[1] == 4u);
    CHECK(snap.cpuLevelApplied[0] == FALSE && snap.cpuLevelApplied[1] == FALSE);

    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasBattTemp == TRUE && tsnap.tempBattMc == snap.battMc);

    /* 2. Arbiter contention: fresh lock held by 'POWR' times out cleanly without stealing. */
    gHw.nowUs = 1000000ULL;
    CHECK(qcomArbiterTryLock(&arb.spmiLock, QCOM_ARBITER_TAG('P', 'O', 'W', 'R'),
                             fakeNowTicks(&gHw)) == TRUE);
    INT32 mc = 0;
    CHECK(adapter.thermalOps()->convertAdc(adapter.thermalOps()->ctx, 0u, &mc) == FALSE);
    CHECK(arb.spmiLock.ownerTag == QCOM_ARBITER_TAG('P', 'O', 'W', 'R'));
    CHECK(arb.spmiLock.takeovers == 0u);

    /* 3. Stale lock past 20 ms takeover window is taken over by 'THRM' and released. */
    gHw.nowUs += 25000ULL; /* 25 ms >= 20 ms takeover */
    CHECK(adapter.thermalOps()->convertAdc(adapter.thermalOps()->ctx, 0u, &mc) == TRUE);
    CHECK(arb.spmiLock.takeovers == 1u);
    CHECK(arb.spmiLock.ownerTag == 0u);
    CHECK(gHw.observedOwnerDuringSpmi == kThermalArbiterTag);

    /* 4. Non-EE0 owner falls back gracefully to read-only without faulting. */
    fakeHwReset(&arb);
    telemetryReset();
    gHw.apidOwner[2] = 1u; /* owned by EE1, not AP EE0 */
    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, FALSE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(gHw.spmiChnlWrites == 0u);
    CHECK(gHw.adcConversions == 0u);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.adcSurveyed == TRUE && snap.adcWritable == FALSE);
    CHECK(snap.hasBatt == FALSE);
    CHECK(snap.hasEacc == TRUE);

    /* 5. Invalid SDAM header disables ADC cleanly. */
    fakeHwReset(&arb);
    telemetryReset();
    gHw.sdam[QCOM_ADC5_REG_TYPE] = 0xFFu;
    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, FALSE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(gHw.spmiChnlWrites == 0u);
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.adcWritable == FALSE && snap.hasBatt == FALSE);

    /* 6. Write allowlist sanity check. */
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_TYPE, 1u) == FALSE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_HS, 1u) == FALSE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_SID, 7u) == TRUE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_SID, 8u) == FALSE); /* 0x56 disallowed */
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_EOC_CLR, 1u) == TRUE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_CONV_ERR_CLR, 1u) == TRUE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_CONV_REQ, 1u) == TRUE);
    CHECK(adcWriteOffsetAllowed(QCOM_ADC5_REG_DATA0, 2u) == FALSE);
    piano_thermal_bind_ops(0);
}

static void testStage3HysteresisCeilingsAndScmi(void)
{
    QcomBusArbiter arb = {};
    HwAdapter adapter = {};
    ThermalSnapshot snap = {};

    fakeHwReset(&arb);
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-thermal=3 piano-thermal-poll=1000", "") == TRUE);
    CHECK(bindFakeAdapter(&adapter, &arb, TRUE, TRUE, TRUE) == TRUE);
    piano_thermal_bind_ops(adapter.thermalOps());
    CHECK(piano_thermal_init() == TRUE);
    CHECK(piano_thermal_stage() == DRV_STAGE_ACTIVE);

    /* Normal (35 C, Balanced) -> GPU 1100 MHz, CPU max OPP (3000000 / 4000000). */
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_NORMAL);
    CHECK(piano_thermal_gpu_ceiling_khz() == 1100000u);
    CHECK(gHw.scmiLastLevel[0] == 3000000u);
    CHECK(gHw.scmiLastLevel[1] == 4000000u);
    const UINT32 callsAtNormal = gHw.scmiSetCalls;
    CHECK(callsAtNormal == 2u);

    /* Redundant poll at same temp suppresses extra LEVEL_SET calls. */
    CHECK(piano_thermal_poll(1000000ULL) == TRUE);
    CHECK(gHw.scmiSetCalls == callsAtNormal);

    /* Moderate (80.5 C) -> GPU 734 MHz, CPU permille 800 -> d0 <= 2.4M (2M), d1 <= 3.2M (3M). */
    gHw.tsensRaw[0][1] = makeTsensRaw(805, TRUE);
    CHECK(piano_thermal_poll(2000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_MODERATE);
    CHECK(piano_thermal_gpu_ceiling_khz() == 734000u);
    CHECK(gHw.scmiLastLevel[0] == 2000000u);
    CHECK(gHw.scmiLastLevel[1] == 3000000u);

    /* Hysteresis deadband: drop to 75.0 C (>= 74.0 C release) -> MUST stay MODERATE! */
    gHw.tsensRaw[0][1] = makeTsensRaw(750, TRUE);
    CHECK(piano_thermal_poll(3000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_MODERATE);

    /* Heavy (90.5 C) -> GPU 450 MHz, CPU permille 550 -> d0 <= 1.65M (1M), d1 <= 2.2M (2M). */
    gHw.tsensRaw[2][3] = makeTsensRaw(905, TRUE);
    CHECK(piano_thermal_poll(4000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_HEAVY);
    CHECK(piano_thermal_gpu_ceiling_khz() == 450000u);
    CHECK(gHw.scmiLastLevel[0] == 1000000u);
    CHECK(gHw.scmiLastLevel[1] == 2000000u);

    /* Deadband: 85.0 C (>= 83.0 C release) -> MUST stay HEAVY! */
    gHw.tsensRaw[2][3] = makeTsensRaw(850, TRUE);
    CHECK(piano_thermal_poll(5000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_HEAVY);

    /* Critical (100.5 C) -> GPU 160 MHz, CPU permille 0 -> min OPP (384k / 1017k). */
    gHw.tsensRaw[1][2] = makeTsensRaw(1005, TRUE);
    CHECK(piano_thermal_poll(6000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_CRITICAL);
    CHECK(piano_thermal_gpu_ceiling_khz() == 160000u);
    CHECK(gHw.scmiLastLevel[0] == 384000u);
    CHECK(gHw.scmiLastLevel[1] == 1017000u);

    /* Deadband: 95.0 C (>= 92.0 C release) -> MUST stay CRITICAL! */
    gHw.tsensRaw[1][2] = makeTsensRaw(950, TRUE);
    CHECK(piano_thermal_poll(7000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_CRITICAL);

    /* Fail-safe: lose all sensors while CRITICAL -> MUST stay CRITICAL! */
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gHw.tsensRaw[c][s] = 0xFFFFFFFFu;
        }
    }
    CHECK(piano_thermal_poll(12000000ULL) == TRUE); /* past maxAge */
    CHECK(piano_thermal_snapshot(&snap) == TRUE);
    CHECK(snap.hasEacc == FALSE && snap.hasPacc == FALSE && snap.hasGpu == FALSE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_CRITICAL);

    /* Step back down to 85 C -> HEAVY, 75 C -> MODERATE, 70 C -> NORMAL. */
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gHw.tsensRaw[c][s] = makeTsensRaw(850, TRUE);
        }
    }
    CHECK(piano_thermal_poll(13000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_HEAVY);

    gHw.tsensRaw[0][1] = makeTsensRaw(750, TRUE);
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gHw.tsensRaw[c][s] = makeTsensRaw(750, TRUE);
        }
    }
    CHECK(piano_thermal_poll(14000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_MODERATE);

    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gHw.tsensRaw[c][s] = makeTsensRaw(700, TRUE);
        }
    }
    CHECK(piano_thermal_poll(15000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_NORMAL);
    CHECK(piano_thermal_gpu_ceiling_khz() == 1100000u);

    /* Profile override: POWER_SAVER caps GPU at 650 MHz and CPU at 600 permille. */
    CHECK(piano_thermal_set_profile(THERMAL_PROFILE_POWER_SAVER) == TRUE);
    CHECK(piano_thermal_profile() == THERMAL_PROFILE_POWER_SAVER);
    CHECK(piano_thermal_gpu_ceiling_khz() == 650000u);
    CHECK(gHw.scmiLastLevel[0] == 1000000u); /* 60% of 3M = 1.8M -> 1M */
    CHECK(gHw.scmiLastLevel[1] == 2000000u); /* 60% of 4M = 2.4M -> 2M */

    CHECK(piano_thermal_set_profile(THERMAL_PROFILE_PERFORMANCE) == TRUE);
    CHECK(piano_thermal_gpu_ceiling_khz() == 1100000u);
    CHECK(gHw.scmiLastLevel[0] == 3000000u);
    CHECK(gHw.scmiLastLevel[1] == 4000000u);
    CHECK(piano_thermal_set_profile((ThermalProfile)3) == FALSE);

    /* XO thermistor passive floor (>= 88 C -> MODERATE, >= 90 C -> HEAVY, < 80 C release). */
    gHw.adcCodeByCh[kAdcXoIndex] = ratiometricCodeForOhms(7409ULL, QCOM_ADC5_FULL_SCALE_GEN3,
                                                          QCOM_ADC5_PULL_UP_OHMS); /* ~112 C -> HEAVY */
    CHECK(piano_thermal_poll(16000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_HEAVY);
    gHw.adcCodeByCh[kAdcXoIndex] = ratiometricCodeForOhms(100000ULL, QCOM_ADC5_FULL_SCALE_GEN3,
                                                          QCOM_ADC5_PULL_UP_OHMS); /* ~25 C */
    /* Note 0x4000/2 = 0x2000 (not 0x8000). Verify release back to NORMAL. */
    CHECK(piano_thermal_poll(17000000ULL) == TRUE);
    CHECK(piano_thermal_pressure() == THERMAL_PRESSURE_NORMAL);

    /* Pure stepPressure helper matrix */
    CHECK(stepPressure(THERMAL_PRESSURE_NORMAL, 88000, FALSE, 88500, TRUE) ==
          THERMAL_PRESSURE_MODERATE);
    CHECK(stepPressure(THERMAL_PRESSURE_HEAVY, 0, FALSE, 0, FALSE) ==
          THERMAL_PRESSURE_HEAVY);
    CeilingArbiter gpuArb = {};
    ceilingArbiterInit(&gpuArb, kGpuDefaultMaxKhz);
    CHECK(computeGpuCeilingKhz(&gpuArb, THERMAL_PRESSURE_MODERATE,
                               THERMAL_PROFILE_PERFORMANCE) == 900000u);
    CHECK(computeGpuCeilingKhz(&gpuArb, THERMAL_PRESSURE_HEAVY,
                               THERMAL_PROFILE_POWER_SAVER) == 350000u);
    CHECK(computeGpuCeilingKhz(&gpuArb, THERMAL_PRESSURE_CRITICAL,
                               THERMAL_PROFILE_BALANCED) == 160000u);

    /* Param switch bounds: valid 250 / 5000, out-of-range falls back to 1000. */
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=250", "") == TRUE);
    CHECK(piano_thermal_init() == TRUE && piano_thermal_poll_period_ms() == 250u);
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=5000", "") == TRUE);
    CHECK(piano_thermal_init() == TRUE && piano_thermal_poll_period_ms() == 5000u);
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=100", "") == TRUE);
    CHECK(piano_thermal_init() == TRUE && piano_thermal_poll_period_ms() == 1000u);
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=9999", "") == TRUE);
    CHECK(piano_thermal_init() == TRUE && piano_thermal_poll_period_ms() == 1000u);

    piano_thermal_bind_ops(0);
}

static void testAdapterMmioBoundsAndReadOnly(void)
{
    static UINT32 tmWin[4][0x1000 / 4u];
    static UINT32 srotWin[4][0x1000 / 4u];
    HwAdapterConfig cfg = {};
    HwAdapter adapter = {};

    memset(tmWin, 0, sizeof(tmWin));
    memset(srotWin, 0, sizeof(srotWin));
    CHECK(adapter.bind(cfg) == FALSE);

    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        cfg.tsensTmBase[c] = tmWin[c];
        cfg.tsensTmSize[c] = (UINT32)sizeof(tmWin[c]);
        cfg.tsensSrotBase[c] = srotWin[c];
        cfg.tsensSrotSize[c] = (UINT32)sizeof(srotWin[c]);
    }
    cfg.tsensTmSize[2] = 0x100u; /* too small */
    CHECK(adapter.bind(cfg) == FALSE);

    cfg.tsensTmSize[2] = (UINT32)sizeof(tmWin[2]);
    CHECK(adapter.bind(cfg) == TRUE);
    CHECK(adapter.bound() == TRUE);
    CHECK(adapter.tsensWriteAttempts() == 0u);
    CHECK(adapter.outOfRangeReads() == 0u);
    CHECK(adapter.outOfRangeWrites() == 0u);

    /* Missing readTsensStatus handled cleanly when ops == NULL. */
    CHECK(bootArgsStoreInit("piano-thermal=1", "") == TRUE);
    piano_thermal_bind_ops(0);
    CHECK(piano_thermal_init() == FALSE);
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
}

int main(void)
{
    testStage0Inert();
    testStage1SurveyReadOnly();
    testTsensGuardStalenessAndZones();
    testAdc5Gen3AndArbiter();
    testStage3HysteresisCeilingsAndScmi();
    testAdapterMmioBoundsAndReadOnly();

    if (gFailures != 0) {
        fprintf(stderr, "thermal_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("thermal_test: PASS: %d checks\n", gChecks);
    return 0;
}
