/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* power_battery_test.cpp — host ASan/UBSan test for PowerBattery (L3 Phase 1).
 *
 * Exercises the production C ABI, Bq27z561Protocol, Sc8541Safety, and PowerBatteryHwAdapter
 * through full fake hardware:
 *   - Open-drain bit-bang I2C slave simulator intercepting QcomTlmm registers for SE5
 *     (GPIO 52/53: BQ27Z561 pack 0 @ 0x55 + SC8541 @ 0x6A) and SE11 (GPIO 12/13: pack 1 @ 0x55),
 *     hard-trapping on any register write or non-open-drain output high.
 *   - Fake SPMI0 v7 arbiter trapping on any write to CHNLS/CORE/CNFG or non-EXT_READL cmd,
 *     covering PMK8550 RTC (with carry rollover re-read), SDAM2, PON_HLOS/history, PMIH010x
 *     REVID/Type-C, and QcomBusArbiter stale-owner takeover.
 */
#include "types.h"
#include "PowerBatteryDriver.h"
#include "Bq27z561Protocol.h"
#include "Sc8541Safety.h"
#include "PowerBatteryHwAdapter.h"
#include "BootArgsContract.h"
#include "PowerTelemetryContract.h"
#include "ObserveSysctlContract.h"

#include <stdio.h>
#include <string.h>

using namespace powerbattery;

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

/* ---- Fake dual-pack BQ27Z561 + SC8541 bit-bang I2C slave simulator -------------------- */

struct FakeGauge {
    BOOL   present;
    UINT16 regs[64];
    UINT16 glitchCmd;
    UINT16 glitchVal;
    UINT32 glitchLeft;
    BOOL   nackOnce;
};

struct FakeSc8541 {
    BOOL   present;
    UINT8  regs[64];
    BOOL   tdieGlitchOnce;
    UINT8  tdieGlitchHi;
    UINT8  tdieGlitchLo;
};

enum FakeI2cState : UINT8 {
    I2C_IDLE = 0,
    I2C_RECV_ADDR,
    I2C_ACK_ADDR,
    I2C_RECV_REG,
    I2C_ACK_REG,
    I2C_SEND_DATA,
    I2C_RECV_MACK,
    I2C_WAIT_STOP,
};

struct FakeI2cBus {
    UINT32       sdaGpio;
    UINT32       sclGpio;
    FakeGauge   *gauge;
    FakeSc8541  *sc;
    BOOL         prevSdaHigh;
    BOOL         prevSclHigh;
    BOOL         slaveSdaLow;
    FakeI2cState state;
    UINT8        shift;
    UINT32       bitPos;
    UINT8        addr7;
    BOOL         isRead;
    UINT8        activeReg;
    UINT32       writeBytes;
    UINT8        txByte;
    UINT32       readOffset;
    UINT32       forbiddenWrites;
    UINT32       transactions;
    BOOL         openDrainViolation;
};

struct FakeSpmiPeriph {
    UINT16 ppid;
    UINT32 owner;
    UINT8  regs[256];
};

struct FakeHw {
    /* TLMM */
    UINT32     tlmmCfg[BOARD_TLMM_GPIO_COUNT];
    BOOL       tlmmPinLevel[BOARD_TLMM_GPIO_COUNT];
    UINT32     tlmmReads;
    UINT32     tlmmWrites;
    UINT32     tlmmNonI2cWrites;
    UINT32     tlmmReservedWrites;
    FakeI2cBus se5;
    FakeI2cBus se11;
    FakeGauge  pack0;
    FakeGauge  pack1;
    FakeSc8541 sc;

    /* SPMI0 v7 */
    UINT32         spmiVersion;
    UINT32         spmiCount;
    FakeSpmiPeriph periphs[16];
    UINT32         spmiObsCmds;
    UINT32         spmiForbiddenWrites;
    BOOL           rtcCarryOnce;
    BOOL           rtcCarried;

    /* Deterministic clock */
    UINT64 ticks;
    UINT64 nowUs;
};

static FakeHw gHw;

static VOID SeedDefaultGauge(FakeGauge *g, UINT16 mv, INT16 curMa, INT16 avgMa,
                             UINT16 rem, UINT16 fcc, UINT16 design,
                             UINT16 tempDeciK, UINT16 soc, UINT16 status,
                             UINT16 cycles, UINT16 tte, UINT16 ttf)
{
    memset(g, 0, sizeof(*g));
    g->present = TRUE;
    g->regs[kCmdVoltage >> 1] = mv;
    g->regs[kCmdCurrent >> 1] = (UINT16)curMa;
    g->regs[kCmdAvgCurrent >> 1] = (UINT16)avgMa;
    g->regs[kCmdRemainingCap >> 1] = rem;
    g->regs[kCmdFullChargeCap >> 1] = fcc;
    g->regs[kCmdDesignCap >> 1] = design;
    g->regs[kCmdTemperature >> 1] = tempDeciK;
    g->regs[kCmdRelativeSoc >> 1] = soc;
    g->regs[kCmdBatteryStatus >> 1] = status;
    g->regs[kCmdCycleCount >> 1] = cycles;
    g->regs[kCmdTimeToEmpty >> 1] = tte;
    g->regs[kCmdTimeToFull >> 1] = ttf;
}

static VOID SeedDefaultSc8541(FakeSc8541 *sc)
{
    memset(sc, 0, sizeof(*sc));
    sc->present = TRUE;
    sc->regs[kScRegBatOvp] = 0x60u;     /* 4800 mV */
    sc->regs[kScRegBatOvpAlm] = 0x4Cu;  /* 4600 mV */
    sc->regs[kScRegBatOcp] = 0x50u;     /* 8000 mA */
    sc->regs[kScRegBusOvp] = 0x78u;     /* 13000 mV (stock DT) */
    sc->regs[kScRegBusOvpAlm] = 0x46u;  /* 10500 mV */
    sc->regs[kScRegBusOcp] = 0x18u;     /* 7000 mA */
    sc->regs[kScRegTempCtrl] = 0x00u;   /* TSHUT enabled */
    sc->regs[kScRegUsbOvp] = 0x60u;     /* stock 14000 mV */
    sc->regs[kScRegCtrl2] = 0x00u;      /* CHG_EN=0, EN_BYPASS=0 */
    sc->regs[kScRegCtrl3] = 0x00u;
    sc->regs[kScRegDeviceId] = kScDeviceIdValue; /* 0x41 */
    sc->regs[kScRegAdcCtrl1] = 0x00u;   /* ADC_EN=0 by default */
}

static VOID SeedDefaultSpmi(FakeHw *hw)
{
    hw->spmiVersion = QCOM_SPMI_VERSION_V7_MIN | 0x00010000u;
    hw->spmiCount = 6u;
    memset(hw->periphs, 0, sizeof(hw->periphs));

    /* [0] PMK8550 RTC_RW (0x061) */
    hw->periphs[0].ppid = kPmkRtcPpid;
    hw->periphs[0].owner = 1u;
    hw->periphs[0].regs[0x04] = 0x09u;
    hw->periphs[0].regs[0x05] = 0x01u;
    hw->periphs[0].regs[0x46] = 0x80u; /* enabled */
    hw->periphs[0].regs[0x48] = 0xFFu;
    hw->periphs[0].regs[0x49] = 0x10u;
    hw->periphs[0].regs[0x4A] = 0x00u;
    hw->periphs[0].regs[0x4B] = 0x00u;

    /* [1] PMK8550 SDAM2 (0x071): restart reason + RTC offset = 1790000000 (2026-09) */
    hw->periphs[1].ppid = kPmkSdam2Ppid;
    hw->periphs[1].owner = 0u;
    hw->periphs[1].regs[0x48] = (UINT8)(0x05u << 1);
    const UINT32 off = 1790000000u;
    hw->periphs[1].regs[0x72] = (UINT8)(off & 0xFFu);
    hw->periphs[1].regs[0x73] = (UINT8)((off >> 8) & 0xFFu);
    hw->periphs[1].regs[0x74] = (UINT8)((off >> 16) & 0xFFu);
    hw->periphs[1].regs[0x75] = (UINT8)((off >> 24) & 0xFFu);

    /* [2] PMK8550 PON_HLOS (0x013) */
    hw->periphs[2].ppid = kPmkPonHlosPpid;
    hw->periphs[2].owner = 0u;
    hw->periphs[2].regs[0x04] = 0x01u;
    hw->periphs[2].regs[0x05] = 0x09u;
    hw->periphs[2].regs[0x10] = 0x80u;

    /* [3] PMIH010x REVID (0x701) */
    hw->periphs[3].ppid = kPmihRevidPpid;
    hw->periphs[3].owner = 0u;
    hw->periphs[3].regs[0x04] = 0x51u;
    hw->periphs[3].regs[0x05] = 0x56u;

    /* [4] PMIH010x Charger (0x710, subtype 0xBA -> shift 0x300, Type-C @ 0x719) */
    hw->periphs[4].ppid = 0x710u;
    hw->periphs[4].owner = 2u;
    hw->periphs[4].regs[0x04] = 0x02u;
    hw->periphs[4].regs[0x05] = 0xBAu;

    /* [5] PMIH010x Type-C (0x719): attached, CC2, Rp=3.0A (bit 1) */
    hw->periphs[5].ppid = 0x719u;
    hw->periphs[5].owner = 2u;
    hw->periphs[5].regs[0x06] = 0x02u; /* sink Rp 3.0 A */
    hw->periphs[5].regs[0x08] = 0x00u; /* source Rd none */
    hw->periphs[5].regs[0x0B] = 0x03u; /* attached + CC2 */
}

static VOID ResetFakeHw(FakeHw *hw)
{
    memset(hw, 0, sizeof(*hw));
    for (UINT32 i = 0u; i < BOARD_TLMM_GPIO_COUNT; ++i) {
        hw->tlmmPinLevel[i] = TRUE; /* pull-ups idle high */
    }
    hw->se5.sdaGpio = BOARD_PIN_SE5_I2C_SDA_GPIO;
    hw->se5.sclGpio = BOARD_PIN_SE5_I2C_SCL_GPIO;
    hw->se5.gauge = &hw->pack0;
    hw->se5.sc = &hw->sc;
    hw->se5.prevSdaHigh = TRUE;
    hw->se5.prevSclHigh = TRUE;

    hw->se11.sdaGpio = BOARD_PIN_SE11_I2C_SDA_GPIO;
    hw->se11.sclGpio = BOARD_PIN_SE11_I2C_SCL_GPIO;
    hw->se11.gauge = &hw->pack1;
    hw->se11.sc = 0;
    hw->se11.prevSdaHigh = TRUE;
    hw->se11.prevSclHigh = TRUE;

    SeedDefaultGauge(&hw->pack0, 3920u, 1500, 1400, 3200u, 4500u, 4620u,
                     3012u /* 28.0 C */, 71u, 0x0000u, 42u, 0xFFFFu, 52u);
    SeedDefaultGauge(&hw->pack1, 3940u, 1600, 1500, 3300u, 4500u, 4620u,
                     3032u /* 30.0 C */, 73u, 0x0000u, 44u, 0xFFFFu, 48u);
    SeedDefaultSc8541(&hw->sc);
    SeedDefaultSpmi(hw);
    hw->ticks = 1000u;
    hw->nowUs = 5000000u;
}

static UINT8 SlaveFetchByte(FakeI2cBus *bus)
{
    if (bus->addr7 == kBq27I2cAddr && bus->gauge != 0 && bus->gauge->present) {
        const UINT8 cmd = (UINT8)(bus->activeReg & 0xFEu);
        UINT16 word = (cmd < 128u) ? bus->gauge->regs[cmd >> 1] : 0u;
        if (bus->gauge->glitchLeft > 0u && cmd == bus->gauge->glitchCmd) {
            word = bus->gauge->glitchVal;
            if (bus->readOffset == 1u) {
                bus->gauge->glitchLeft--;
            }
        }
        return (bus->readOffset == 0u) ? (UINT8)(word & 0xFFu) : (UINT8)(word >> 8);
    }
    if (bus->addr7 == kSc8541I2cAddr && bus->sc != 0 && bus->sc->present) {
        const UINT8 reg = (UINT8)(bus->activeReg + bus->readOffset);
        if (bus->sc->tdieGlitchOnce && reg == (kScRegAdcBase + 2u * kScAdcTdieIndex)) {
            bus->sc->tdieGlitchOnce = FALSE;
            return bus->sc->tdieGlitchHi;
        }
        if (reg == (kScRegAdcBase + 2u * kScAdcTdieIndex + 1u) && bus->sc->tdieGlitchLo != 0u) {
            const UINT8 v = bus->sc->tdieGlitchLo;
            bus->sc->tdieGlitchLo = 0u;
            return v;
        }
        return (reg < 64u) ? bus->sc->regs[reg] : 0u;
    }
    return 0xFFu;
}

static BOOL SlaveAddrMatches(FakeI2cBus *bus, UINT8 addr7)
{
    if (addr7 == kBq27I2cAddr && bus->gauge != 0 && bus->gauge->present) {
        if (bus->gauge->nackOnce) {
            bus->gauge->nackOnce = FALSE;
            return FALSE;
        }
        return TRUE;
    }
    if (addr7 == kSc8541I2cAddr && bus->sc != 0 && bus->sc->present) {
        return TRUE;
    }
    return FALSE;
}

static BOOL BusLineHigh(const FakeHw *hw, const FakeI2cBus *bus, BOOL isSda)
{
    const UINT32 gpio = isSda ? bus->sdaGpio : bus->sclGpio;
    const BOOL masterLow = ((hw->tlmmCfg[gpio] & QCOM_TLMM_OE_BIT) != 0u) ? TRUE : FALSE;
    if (isSda) {
        return (!masterLow && !bus->slaveSdaLow) ? TRUE : FALSE;
    }
    return !masterLow;
}

static VOID StepFakeI2c(FakeHw *hw, FakeI2cBus *bus)
{
    const BOOL sdaHigh = BusLineHigh(hw, bus, TRUE);
    const BOOL sclHigh = BusLineHigh(hw, bus, FALSE);

    if (bus->prevSclHigh && sclHigh && bus->prevSdaHigh && !sdaHigh) {
        /* START or repeated START */
        bus->state = I2C_RECV_ADDR;
        bus->shift = 0u;
        bus->bitPos = 0u;
        bus->slaveSdaLow = FALSE;
        bus->writeBytes = 0u;
    } else if (bus->prevSclHigh && sclHigh && !bus->prevSdaHigh && sdaHigh) {
        /* STOP */
        if (bus->writeBytes > 1u) {
            bus->forbiddenWrites++;
        }
        bus->transactions++;
        bus->state = I2C_IDLE;
        bus->slaveSdaLow = FALSE;
        bus->writeBytes = 0u;
    } else if (!bus->prevSclHigh && sclHigh) {
        /* SCL rising */
        if (bus->state == I2C_RECV_ADDR || bus->state == I2C_RECV_REG) {
            bus->shift = (UINT8)((bus->shift << 1) | (sdaHigh ? 1u : 0u));
            bus->bitPos++;
        } else if (bus->state == I2C_SEND_DATA) {
            bus->bitPos++;
        } else if (bus->state == I2C_RECV_MACK) {
            bus->isRead = !sdaHigh; /* reuse flag to remember master ACK */
        }
    } else if (bus->prevSclHigh && !sclHigh) {
        /* SCL falling */
        switch (bus->state) {
        case I2C_RECV_ADDR:
            if (bus->bitPos == 8u) {
                bus->addr7 = (UINT8)(bus->shift >> 1);
                bus->isRead = ((bus->shift & 1u) != 0u) ? TRUE : FALSE;
                bus->bitPos = 0u;
                bus->state = I2C_ACK_ADDR;
                bus->slaveSdaLow = SlaveAddrMatches(bus, bus->addr7);
            }
            break;
        case I2C_ACK_ADDR:
            if (!bus->slaveSdaLow) {
                bus->state = I2C_WAIT_STOP;
            } else if (bus->isRead) {
                bus->readOffset = 0u;
                bus->txByte = SlaveFetchByte(bus);
                bus->bitPos = 0u;
                bus->state = I2C_SEND_DATA;
                bus->slaveSdaLow = (((bus->txByte >> 7) & 1u) == 0u) ? TRUE : FALSE;
            } else {
                bus->shift = 0u;
                bus->bitPos = 0u;
                bus->state = I2C_RECV_REG;
                bus->slaveSdaLow = FALSE;
            }
            break;
        case I2C_RECV_REG:
            if (bus->bitPos == 8u) {
                if (bus->writeBytes == 0u) {
                    bus->activeReg = bus->shift;
                    bus->slaveSdaLow = TRUE;
                } else {
                    bus->forbiddenWrites++;
                    bus->slaveSdaLow = FALSE;
                }
                bus->writeBytes++;
                bus->bitPos = 0u;
                bus->state = I2C_ACK_REG;
            }
            break;
        case I2C_ACK_REG:
            bus->shift = 0u;
            bus->bitPos = 0u;
            bus->state = I2C_RECV_REG;
            bus->slaveSdaLow = FALSE;
            break;
        case I2C_SEND_DATA:
            if (bus->bitPos == 8u) {
                bus->bitPos = 0u;
                bus->state = I2C_RECV_MACK;
                bus->slaveSdaLow = FALSE;
            } else {
                const UINT8 bit = (UINT8)((bus->txByte >> (7u - bus->bitPos)) & 1u);
                bus->slaveSdaLow = (bit == 0u) ? TRUE : FALSE;
            }
            break;
        case I2C_RECV_MACK:
            if (bus->isRead) {
                bus->readOffset++;
                bus->txByte = SlaveFetchByte(bus);
                bus->bitPos = 0u;
                bus->state = I2C_SEND_DATA;
                bus->slaveSdaLow = (((bus->txByte >> 7) & 1u) == 0u) ? TRUE : FALSE;
            } else {
                bus->state = I2C_WAIT_STOP;
                bus->slaveSdaLow = FALSE;
            }
            break;
        default:
            break;
        }
    }

    bus->prevSdaHigh = sdaHigh;
    bus->prevSclHigh = sclHigh;
}

static UINT32 FakeTlmmRead(VOID *ctx, UINT32 offset)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    const UINT32 gpio = offset / BOARD_TLMM_GPIO_STRIDE;
    const UINT32 regOff = offset % BOARD_TLMM_GPIO_STRIDE;

    hw->tlmmReads++;
    if (gpio >= BOARD_TLMM_GPIO_COUNT) {
        return 0u;
    }
    if (regOff == QCOM_TLMM_REG_CFG) {
        return hw->tlmmCfg[gpio];
    }
    if (regOff == QCOM_TLMM_REG_IO) {
        if (gpio == hw->se5.sdaGpio) {
            return BusLineHigh(hw, &hw->se5, TRUE) ? QCOM_TLMM_IO_IN : 0u;
        }
        if (gpio == hw->se5.sclGpio) {
            return BusLineHigh(hw, &hw->se5, FALSE) ? QCOM_TLMM_IO_IN : 0u;
        }
        if (gpio == hw->se11.sdaGpio) {
            return BusLineHigh(hw, &hw->se11, TRUE) ? QCOM_TLMM_IO_IN : 0u;
        }
        if (gpio == hw->se11.sclGpio) {
            return BusLineHigh(hw, &hw->se11, FALSE) ? QCOM_TLMM_IO_IN : 0u;
        }
        return hw->tlmmPinLevel[gpio] ? QCOM_TLMM_IO_IN : 0u;
    }
    return 0u;
}

static VOID FakeTlmmWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    const UINT32 gpio = offset / BOARD_TLMM_GPIO_STRIDE;
    const UINT32 regOff = offset % BOARD_TLMM_GPIO_STRIDE;

    hw->tlmmWrites++;
    if (gpio >= BOARD_TLMM_GPIO_COUNT) {
        return;
    }
    if (boardGpioIsReserved(gpio)) {
        hw->tlmmReservedWrites++;
    }
    if (gpio != BOARD_PIN_SE5_I2C_SDA_GPIO && gpio != BOARD_PIN_SE5_I2C_SCL_GPIO &&
        gpio != BOARD_PIN_SE11_I2C_SDA_GPIO && gpio != BOARD_PIN_SE11_I2C_SCL_GPIO) {
        hw->tlmmNonI2cWrites++;
        return;
    }
    if (regOff == QCOM_TLMM_REG_IO) {
        if ((value & QCOM_TLMM_IO_OUT) != 0u) {
            hw->se5.openDrainViolation = TRUE;
        }
        return;
    }
    if (regOff == QCOM_TLMM_REG_CFG) {
        hw->tlmmCfg[gpio] = value;
        if (gpio == hw->se5.sdaGpio || gpio == hw->se5.sclGpio) {
            StepFakeI2c(hw, &hw->se5);
        } else {
            StepFakeI2c(hw, &hw->se11);
        }
    }
}

static UINT32 FakeSpmiRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    if (bus != 0u) {
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CORE) {
        if (offset == QCOM_SPMI_CORE_VERSION_OFF) {
            return hw->spmiVersion;
        }
        if (offset == QCOM_SPMI_CORE_COUNT_OFF) {
            return hw->spmiCount;
        }
        if (offset >= QCOM_SPMI_APID_MAP_OFF &&
            offset < QCOM_SPMI_APID_MAP_OFF + 4u * hw->spmiCount) {
            const UINT32 idx = (offset - QCOM_SPMI_APID_MAP_OFF) / 4u;
            return ((UINT32)hw->periphs[idx].ppid << QCOM_SPMI_PPID_SHIFT) | 1u;
        }
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        const UINT32 idx = offset / 4u;
        return (idx < hw->spmiCount) ? hw->periphs[idx].owner : 0u;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        const UINT32 apid = offset / QCOM_SPMI_OBS_STRIDE;
        const UINT32 reg = offset % QCOM_SPMI_OBS_STRIDE;
        if (apid >= hw->spmiCount) {
            return 0u;
        }
        if (reg == QCOM_SPMI_OBS_STATUS) {
            return QCOM_SPMI_STATUS_DONE;
        }
        /* Data words stored in periphs[apid] scratch via FakeSpmiWrite */
        if (reg == QCOM_SPMI_OBS_RDATA0) {
            return (UINT32)hw->periphs[apid].regs[0xF0] |
                   ((UINT32)hw->periphs[apid].regs[0xF1] << 8) |
                   ((UINT32)hw->periphs[apid].regs[0xF2] << 16) |
                   ((UINT32)hw->periphs[apid].regs[0xF3] << 24);
        }
        if (reg == QCOM_SPMI_OBS_RDATA1) {
            return (UINT32)hw->periphs[apid].regs[0xF4] |
                   ((UINT32)hw->periphs[apid].regs[0xF5] << 8) |
                   ((UINT32)hw->periphs[apid].regs[0xF6] << 16) |
                   ((UINT32)hw->periphs[apid].regs[0xF7] << 24);
        }
    }
    return 0u;
}

static VOID FakeSpmiWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    const UINT32 apid = offset / QCOM_SPMI_OBS_STRIDE;
    const UINT32 regOff = offset % QCOM_SPMI_OBS_STRIDE;
    const UINT32 opcode = value >> QCOM_SPMI_CMD_OPCODE_SHIFT;

    if (bus != 0u || window != QCOM_SPMI_WIN_OBSRVR || regOff != QCOM_SPMI_OBS_CMD ||
        opcode != QCOM_SPMI_OP_EXT_READL || apid >= hw->spmiCount) {
        hw->spmiForbiddenWrites++;
        return;
    }
    hw->spmiObsCmds++;
    const UINT8 reg = (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK);
    const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;

    /* Carry rollover simulation for PMK8550 RTC RDATA (+0x48). */
    if (hw->periphs[apid].ppid == kPmkRtcPpid && reg == 0x48u && len == 1u &&
        hw->rtcCarryOnce && !hw->rtcCarried) {
        hw->rtcCarried = TRUE;
        hw->periphs[apid].regs[0x48] = 0x00u;
        hw->periphs[apid].regs[0x49] = 0x11u;
    }

    for (UINT32 i = 0u; i < 8u; ++i) {
        hw->periphs[apid].regs[0xF0 + i] = (i < len) ? hw->periphs[apid].regs[reg + i] : 0u;
    }
}

static UINT64 FakeNowTicks(VOID *ctx)
{
    return static_cast<FakeHw *>(ctx)->ticks;
}

static VOID FakeDelayUs(VOID *ctx, UINT32 us)
{
    FakeHw *hw = static_cast<FakeHw *>(ctx);
    hw->nowUs += (UINT64)us;
    hw->ticks += (UINT64)us * 19u;
}

static UINT64 FakeNowUs(VOID *ctx)
{
    return static_cast<FakeHw *>(ctx)->nowUs;
}

static BOOL BindFakeAdapter(HwAdapter *adapter, FakeHw *hw, QcomBusArbiter *arb)
{
    HwAdapterIo io = {};
    io.spmi.ctx = hw;
    io.spmi.rd32 = &FakeSpmiRead;
    io.spmi.wr32 = &FakeSpmiWrite;
    io.spmi.udelay = &FakeDelayUs;
    io.tlmm.ctx = hw;
    io.tlmm.rd32 = &FakeTlmmRead;
    io.tlmm.wr32 = &FakeTlmmWrite;
    io.tlmmSize = BOARD_TLMM_GPIO_COUNT * BOARD_TLMM_GPIO_STRIDE;
    io.arbiter = arb;
    io.nowTicks = &FakeNowTicks;
    io.delayUs = &FakeDelayUs;
    io.nowContinuousUs = &FakeNowUs;
    io.timeCtx = hw;
    return adapter->bindIo(io);
}

/* ---- Unit tests ------------------------------------------------------------------------ */

static void testProtocolAndAggregation(void)
{
    CHECK(isReadOnlyGaugeCommand(kCmdTemperature) == TRUE);
    CHECK(isReadOnlyGaugeCommand(kCmdDesignCap) == TRUE);
    CHECK(isReadOnlyGaugeCommand(0x00u) == FALSE);
    CHECK(isReadOnlyGaugeCommand(0x3Eu) == FALSE);
    CHECK(decodeLe16(0x34u, 0x12u) == 0x1234u);
    CHECK(decodeSignedMa(0xFC18u) == -1000);
    CHECK(decodeTempDeciC(2982u) == 250);
    CHECK(decodeTempMilliC(2982u) == 25000);

    /* Asymmetric dual-pack FCC-weighted SoC and min/max temps. */
    PowerPackReading packs[2] = {};
    packs[0].valid = TRUE;
    packs[0].voltageMv = 3900u;
    packs[0].currentMa = -500;
    packs[0].avgCurrentMa = -450;
    packs[0].remainingMah = 1000u;
    packs[0].fullChargeMah = 2000u; /* 50% */
    packs[0].designMah = 4620u;
    packs[0].tempDeciC = 140;       /* 14.0 C (cold!) */
    packs[0].rsocPct = 50u;
    packs[0].status = kStatusDsg;
    packs[0].cycleCount = 30u;
    packs[0].timeToEmptyMin = 120u;
    packs[0].timeToFullMin = POWER_TIME_UNKNOWN;

    packs[1].valid = TRUE;
    packs[1].voltageMv = 4000u;
    packs[1].currentMa = -300;
    packs[1].avgCurrentMa = -350;
    packs[1].remainingMah = 6000u;
    packs[1].fullChargeMah = 6000u; /* 100% */
    packs[1].designMah = 0u;        /* falls back to 4620 */
    packs[1].tempDeciC = 450;       /* 45.0 C (hot!) */
    packs[1].rsocPct = 100u;
    packs[1].status = kStatusFc;
    packs[1].cycleCount = 55u;
    packs[1].timeToEmptyMin = 240u;
    packs[1].timeToFullMin = POWER_TIME_UNKNOWN;

    PowerBatteryAggregate agg = {};
    aggregatePacks(packs, &agg);
    CHECK(agg.valid == TRUE);
    CHECK(agg.pack0Valid == TRUE && agg.pack1Valid == TRUE && agg.validPackCount == 2u);
    CHECK(agg.voltageMv == 3950u);
    CHECK(agg.currentMa == -800 && agg.avgCurrentMa == -800);
    CHECK(agg.remainingMah == 7000u && agg.fullChargeMah == 8000u);
    CHECK(agg.designMah == kCombinedDesignCapMah);
    CHECK(agg.socPct == 88u); /* 7000/8000 = 87.5 -> rounded 88 */
    CHECK(agg.minTempDeciC == 140 && agg.maxTempDeciC == 450);
    CHECK(agg.minTempMilliC == 14000 && agg.maxTempMilliC == 45000);
    CHECK(agg.cycleCount == 55u);
    CHECK(agg.timeToEmptyMin == 120u);
    CHECK(agg.discharging == TRUE && agg.charging == FALSE && agg.full == FALSE);

    /* Single-pack fallback. */
    packs[1].valid = FALSE;
    aggregatePacks(packs, &agg);
    CHECK(agg.valid == TRUE && agg.pack0Valid == TRUE && agg.pack1Valid == FALSE);
    CHECK(agg.voltageMv == 3900u && agg.remainingMah == 1000u && agg.fullChargeMah == 2000u);
    CHECK(agg.designMah == kPackDesignCapMah && agg.socPct == 50u);

    /* Zero valid packs. */
    packs[0].valid = FALSE;
    aggregatePacks(packs, &agg);
    CHECK(agg.valid == FALSE && agg.validPackCount == 0u);
}

static void testSafetyAndPolicy(void)
{
    CHECK(decodeBatOvpMv(0x60u) == kDtBatOvpMv);
    CHECK(decodeBatOvpMv(0x4Cu) == kDtBatOvpAlmMv);
    CHECK(decodeBusOvpMv(0x78u) == kDtBusOvpMv);
    CHECK(decodeBusOvpMv(0x50u) == kSafeBusOvpMv);
    CHECK(decodeBusOcpMa(0x18u) == kDtBusOcpMa);

    /* Charge limit validation. */
    BOOL enabled = TRUE;
    UINT32 eff = 0u;
    CHECK(validateChargeLimit(0u, &enabled, &eff) == TRUE && enabled == FALSE && eff == 100u);
    CHECK(validateChargeLimit(100u, &enabled, &eff) == TRUE && enabled == FALSE && eff == 100u);
    CHECK(validateChargeLimit(50u, &enabled, &eff) == TRUE && enabled == TRUE && eff == 50u);
    CHECK(validateChargeLimit(80u, &enabled, &eff) == TRUE && enabled == TRUE && eff == 80u);
    CHECK(validateChargeLimit(99u, &enabled, &eff) == TRUE && enabled == TRUE && eff == 99u);
    CHECK(validateChargeLimit(1u, &enabled, &eff) == FALSE);
    CHECK(validateChargeLimit(49u, &enabled, &eff) == FALSE);
    CHECK(validateChargeLimit(101u, &enabled, &eff) == FALSE);

    /* Thermal guard: unknown, cold (<15C), ok (15..44.9C), hot (>=45C). */
    PowerBatteryAggregate batt = {};
    PowerSc8541State sc = {};
    PowerSafetyState out = {};
    evaluateSafety(batt, sc, FALSE, 100u, FALSE, &out);
    CHECK(out.phase1ReadOnly == TRUE && out.pumpAllowed == FALSE);
    CHECK(out.thermalState == POWER_THERM_UNKNOWN && out.thermalGuardTripped == TRUE);
    CHECK(out.chargeInhibited == TRUE && (out.faultMask & POWER_SAFETY_FAULT_THERM_UNKNOWN));

    batt.valid = TRUE;
    batt.tempValid = TRUE;
    batt.minTempDeciC = 149;
    batt.maxTempDeciC = 250;
    batt.socPct = 60u;
    evaluateSafety(batt, sc, FALSE, 100u, FALSE, &out);
    CHECK(out.thermalState == POWER_THERM_COLD && out.chargeInhibited == TRUE);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_THERM_COLD) != 0u);

    batt.minTempDeciC = 150;
    batt.maxTempDeciC = 449;
    evaluateSafety(batt, sc, FALSE, 100u, FALSE, &out);
    CHECK(out.thermalState == POWER_THERM_OK && out.thermalGuardTripped == FALSE);
    CHECK(out.chargeInhibited == FALSE && out.faultMask == 0u);

    batt.maxTempDeciC = 450;
    evaluateSafety(batt, sc, FALSE, 100u, FALSE, &out);
    CHECK(out.thermalState == POWER_THERM_HOT && out.chargeInhibited == TRUE);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_THERM_HOT) != 0u);

    /* Charge-limit hysteresis: hold >= 80, keep holding at 76, release at <= 75. */
    batt.minTempDeciC = 250;
    batt.maxTempDeciC = 280;
    batt.socPct = 80u;
    evaluateSafety(batt, sc, TRUE, 80u, FALSE, &out);
    CHECK(out.chargeLimitHold == TRUE && out.chargeInhibited == TRUE);
    CHECK(out.notChargingReason == kNotChargingReasonChargeLimit);
    batt.socPct = 76u;
    evaluateSafety(batt, sc, TRUE, 80u, TRUE, &out);
    CHECK(out.chargeLimitHold == TRUE);
    batt.socPct = 75u;
    evaluateSafety(batt, sc, TRUE, 80u, TRUE, &out);
    CHECK(out.chargeLimitHold == FALSE && out.chargeInhibited == FALSE);

    /* SC8541 pump unexpectedly active + TSHUT disabled + VACOVP mismatch + status + INT. */
    sc.present = TRUE;
    sc.ctrl2 = kScCtrl2ChgEn;
    sc.tempCtrl = kScTempCtrlTshutDis;
    sc.usbOvp = 0x20u;
    sc.statValid = TRUE;
    sc.stat[0] = 0x04u;
    sc.intAsserted = TRUE;
    sc.adc.valid = TRUE;
    sc.adc.tdieDeciC = 1250;
    evaluateSafety(batt, sc, FALSE, 100u, FALSE, &out);
    CHECK(out.pumpAllowed == FALSE && out.pumpUnexpectedlyActive == TRUE);
    CHECK(out.tshutDisabled == TRUE && out.vacOvpMismatch == TRUE && out.dieTempHot == TRUE);
    CHECK(out.chargeInhibited == TRUE);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_PUMP_ACTIVE) != 0u);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_TSHUT_DIS) != 0u);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_VACOVP) != 0u);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_SC_STATUS) != 0u);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_TDIE_HOT) != 0u);
    CHECK((out.faultMask & POWER_SAFETY_FAULT_SC_INT) != 0u);

    /* ADC decoder plausibility check. */
    UINT8 rawAdc[kScAdcBytes] = {};
    rawAdc[0] = 0x03u; rawAdc[1] = 0xE8u; /* IBUS 1000 * 2.5 = 2500 mA */
    rawAdc[2] = 0x08u; rawAdc[3] = 0x00u; /* VBUS 2048 * 3.75 = 7680 mV */
    rawAdc[18] = 0x00u; rawAdc[19] = 0x50u; /* TDIE 80 * 5 = 400 (40.0 C) */
    PowerSc8541Adc adc = {};
    CHECK(decodeSc8541Adc(rawAdc, &adc) == TRUE);
    CHECK(adc.ibusMa == 2500 && adc.vbusMv == 7680 && adc.tdieDeciC == 400);
    rawAdc[0] = 0x10u; rawAdc[1] = 0x00u; /* > 0x0FFF rejected */
    CHECK(decodeSc8541Adc(rawAdc, &adc) == FALSE);
}

static void testStageLadderAndHwSim(void)
{
    HwAdapter adapter;
    QcomBusArbiter arb;
    PowerBatteryAggregate batt = {};
    PowerSafetyState safety = {};
    PowerSpmiSurvey spmi = {};
    PowerGpioSurvey gpios = {};
    PowerSample sample = {};
    TelemetrySnapshot snap = {};
    CHAR8 kvBuf[1024];
    BOOL overflow = FALSE;

    ResetFakeHw(&gHw);
    qcomBusArbiterReset(&arb);
    telemetryReset();
    CHECK(BindFakeAdapter(&adapter, &gHw, &arb) == TRUE);
    power_battery_bind_ops(adapter.busOps());

    /* Stage 0: INERT -> zero hardware activity. */
    bootArgsStoreReset();
    CHECK(power_battery_init() == TRUE);
    CHECK(power_battery_stage() == DRV_STAGE_INERT);
    CHECK(power_battery_poll() == FALSE);
    CHECK(gHw.tlmmReads == 0u && gHw.tlmmWrites == 0u && gHw.spmiObsCmds == 0u);
    CHECK(telemetryReadSnapshot(&snap) == TRUE && snap.power.pack0Valid == FALSE);

    /* Stage 1: SURVEY -> SPMI0 + TLMM survey only, ZERO TLMM writes, ZERO I2C traffic. */
    CHECK(bootArgsStoreInit("piano-power=1", "") == TRUE);
    gHw.rtcCarryOnce = TRUE;
    CHECK(power_battery_init() == TRUE);
    CHECK(power_battery_stage() == DRV_STAGE_SURVEY);
    CHECK(gHw.tlmmWrites == 0u && gHw.se5.transactions == 0u && gHw.se11.transactions == 0u);
    CHECK(gHw.spmiForbiddenWrites == 0u);
    CHECK(power_battery_get_spmi_survey(&spmi) == TRUE);
    CHECK(spmi.arbiterOk == TRUE && spmi.rtcFound == TRUE && spmi.rtcEnabled == TRUE);
    CHECK(spmi.rtcCount == 0x1100u); /* carry rollover re-read succeeded */
    CHECK(spmi.sdamFound == TRUE && spmi.sdamOffsetValid == TRUE && spmi.rtcDated == TRUE);
    CHECK(spmi.restartReasonCode == 0x05u);
    CHECK(spmi.ponHlosFound == TRUE && spmi.pmihPresent == TRUE && spmi.pmihModel == 0x56u);
    CHECK(spmi.typecValid == TRUE && spmi.typecAttached == TRUE &&
          spmi.sourceSeen == TRUE && spmi.typecCc == 2u && spmi.typecRpMa == 3000u);
    CHECK(power_battery_get_gpio_survey(&gpios) == TRUE && gpios.count == 7u);
    CHECK(power_battery_get_battery(&batt) == FALSE);
    CHECK(power_battery_get_safety(&safety) == TRUE && safety.pumpAllowed == FALSE &&
          safety.thermalState == POWER_THERM_UNKNOWN);
    CHECK(power_battery_set_charge_limit(80u) == FALSE);
    CHECK(power_battery_get_telemetry(&sample) == TRUE);
    CHECK(sample.sourceKnown == TRUE && sample.online == TRUE &&
          sample.pack0Valid == FALSE && sample.pack1Valid == FALSE &&
          sample.inputMeasured == FALSE && sample.contractMv == 0u && sample.contractMa == 0u);

    /* Stage 2: INIT -> read-only bit-bang I2C polling of both packs + SC8541. */
    ResetFakeHw(&gHw);
    qcomBusArbiterReset(&arb);
    /* Inject single-word glitch on pack 0 voltage + SC8541 ADC_EN=1 with TDIE re-verify. */
    gHw.pack0.glitchCmd = kCmdVoltage;
    gHw.pack0.glitchVal = 0xFFFFu;
    gHw.pack0.glitchLeft = 1u;
    gHw.sc.regs[kScRegAdcCtrl1] = kScAdcEn;
    gHw.sc.regs[kScRegAdcBase + 0] = 0x01u;
    gHw.sc.regs[kScRegAdcBase + 1] = 0x90u; /* IBUS 400 * 2.5 = 1000 mA */
    gHw.sc.regs[kScRegAdcBase + 18] = 0x00u;
    gHw.sc.regs[kScRegAdcBase + 19] = 0x64u; /* TDIE 100 * 5 = 500 (50.0 C) */
    gHw.sc.tdieGlitchOnce = TRUE;
    gHw.sc.tdieGlitchHi = 0x00u;
    gHw.sc.tdieGlitchLo = 0xFFu; /* 255 * 5 = 1275 >= 1200 -> re-read gets 500! */

    CHECK(bootArgsStoreInit("piano-power=2 piano-charge-limit=80", "") == TRUE);
    CHECK(power_battery_init() == TRUE);
    CHECK(power_battery_stage() == DRV_STAGE_INIT);
    CHECK(gHw.se5.forbiddenWrites == 0u && gHw.se11.forbiddenWrites == 0u);
    CHECK(gHw.se5.openDrainViolation == FALSE && gHw.se11.openDrainViolation == FALSE);
    CHECK(gHw.tlmmNonI2cWrites == 0u && gHw.tlmmReservedWrites == 0u);
    CHECK(gHw.spmiForbiddenWrites == 0u);
    CHECK(adapter.blockedSpmiWrites() == 0u && adapter.blockedTlmmWrites() == 0u);

    CHECK(power_battery_get_battery(&batt) == TRUE);
    CHECK(batt.valid == TRUE && batt.pack0Valid == TRUE && batt.pack1Valid == TRUE);
    CHECK(batt.voltageMv == 3930u && batt.currentMa == 3100 && batt.remainingMah == 6500u);
    CHECK(batt.fullChargeMah == 9000u && batt.designMah == 9240u && batt.socPct == 72u);
    CHECK(batt.packs[0].wordRereads >= 1u);
    CHECK(batt.minTempDeciC == 280 && batt.maxTempDeciC == 300);

    CHECK(power_battery_get_safety(&safety) == TRUE);
    CHECK(safety.phase1ReadOnly == TRUE && safety.pumpAllowed == FALSE);
    CHECK(safety.sc8541.present == TRUE && safety.sc8541.busOvpMv == 13000u &&
          safety.sc8541.batOvpMv == 4800u && safety.sc8541.busOcpMa == 7000u);
    CHECK(safety.sc8541.adc.valid == TRUE && safety.sc8541.adc.ibusMa == 1000 &&
          safety.sc8541.adc.tdieDeciC == 500 && safety.dieTempHot == FALSE);
    BOOL limEn = FALSE;
    CHECK(power_battery_get_charge_limit(&limEn) == 80u && limEn == TRUE);
    CHECK(power_battery_set_charge_limit(70u) == TRUE);
    CHECK(power_battery_get_safety(&safety) == TRUE && safety.chargeLimitHold == TRUE);
    CHECK(power_battery_set_charge_limit(49u) == FALSE);
    CHECK(power_battery_set_charge_limit(0u) == TRUE);
    CHECK(power_battery_get_charge_limit(&limEn) == 100u && limEn == FALSE);
    CHECK(power_battery_get_safety(&safety) == TRUE && safety.chargeLimitHold == FALSE);

    /* Truthful telemetry published to Contracts SeqLock & KV formatter. */
    CHECK(telemetryReadSnapshot(&snap) == TRUE);
    CHECK(snap.power.sourceKnown == TRUE && snap.power.online == TRUE);
    CHECK(snap.power.pack0Valid == TRUE && snap.power.pack0Mv == 3920 &&
          snap.power.pack0Ma == 1500);
    CHECK(snap.power.pack1Valid == TRUE && snap.power.pack1Mv == 3940 &&
          snap.power.pack1Ma == 1600);
    CHECK(snap.power.inputMeasured == FALSE && snap.power.contractMv == 0u &&
          snap.power.contractMa == 0u);
    (VOID)telemetryFormatObserveKv(kvBuf, (UINT32)sizeof(kvBuf), &overflow);
    CHECK(overflow == FALSE);
    CHECK(strstr(kvBuf, "power.input_measured=0") != 0);
    CHECK(strstr(kvBuf, "power.input_mv=") == 0);
    CHECK(strstr(kvBuf, "batt.pack0_mv=3920") != 0);

    /* Stage 3: single-pack graceful degradation (pack 1 absent) + reset clears telemetry. */
    gHw.pack1.present = FALSE;
    CHECK(bootArgsStoreInit("piano-power=3", "") == TRUE);
    CHECK(power_battery_init() == TRUE);
    CHECK(power_battery_get_battery(&batt) == TRUE);
    CHECK(batt.valid == TRUE && batt.pack0Valid == TRUE && batt.pack1Valid == FALSE);
    CHECK(telemetryReadSnapshot(&snap) == TRUE);
    CHECK(snap.power.pack0Valid == TRUE && snap.power.pack1Valid == FALSE);
    (VOID)telemetryFormatObserveKv(kvBuf, (UINT32)sizeof(kvBuf), &overflow);
    CHECK(strstr(kvBuf, "batt.pack1_mv=") == 0);

    /* Arbiter stale-owner takeover: hold spmiLock with an expired timestamp and poll. */
    CHECK(qcomArbiterTryLock(&arb.spmiLock, QCOM_ARBITER_TAG('T', 'E', 'S', 'T'), 0u) == TRUE);
    gHw.ticks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS + 100u;
    CHECK(power_battery_poll() == TRUE);
    CHECK(arb.spmiLock.takeovers >= 1u);

    /* Unplugged Type-C reports online=FALSE honestly. */
    gHw.periphs[5].regs[0x06] = 0x00u;
    gHw.periphs[5].regs[0x0B] = 0x00u;
    CHECK(power_battery_poll() == TRUE);
    CHECK(power_battery_get_telemetry(&sample) == TRUE &&
          sample.sourceKnown == TRUE && sample.online == FALSE);

    /* Reset clears stale telemetry and disables bit-bang I2C. */
    power_battery_reset();
    CHECK(power_battery_stage() == DRV_STAGE_INERT);
    CHECK(adapter.bitI2cEnabled() == FALSE);
    CHECK(telemetryReadSnapshot(&snap) == TRUE &&
          snap.power.pack0Valid == FALSE && snap.power.sourceKnown == FALSE);
    power_battery_bind_ops(0);
}

static void testMmioBoundsAndGates(void)
{
    static UINT32 coreBuf[kMinSpmiCoreSize / 4u];
    static UINT32 cnfgBuf[kMinSpmiCnfgSize / 4u];
    static UINT32 obsBuf[kMinSpmiObsrvrSize / 4u];
    static UINT32 tlmmBuf[kMinTlmmGpioSize / 4u];
    HwAdapter adapter;
    HwAdapterConfig cfg = {};

    memset(coreBuf, 0, sizeof(coreBuf));
    memset(cnfgBuf, 0, sizeof(cnfgBuf));
    memset(obsBuf, 0, sizeof(obsBuf));
    memset(tlmmBuf, 0, sizeof(tlmmBuf));
    cfg.spmiCoreBase = coreBuf;
    cfg.spmiCoreSize = (UINT32)sizeof(coreBuf) - 4u; /* too small */
    cfg.spmiCnfgBase = cnfgBuf;
    cfg.spmiCnfgSize = (UINT32)sizeof(cnfgBuf);
    cfg.spmiObsrvrBase = obsBuf;
    cfg.spmiObsrvrSize = (UINT32)sizeof(obsBuf);
    cfg.tlmmBase = tlmmBuf;
    cfg.tlmmSize = (UINT32)sizeof(tlmmBuf);
    CHECK(adapter.bind(cfg) == FALSE);

    cfg.spmiCoreSize = (UINT32)sizeof(coreBuf);
    cfg.tlmmSize = (UINT32)sizeof(tlmmBuf) - 4u;
    CHECK(adapter.bind(cfg) == FALSE);

    cfg.tlmmSize = (UINT32)sizeof(tlmmBuf);
    CHECK(adapter.bind(cfg) == TRUE);
    CHECK(adapter.outOfRangeReads() == 0u && adapter.outOfRangeWrites() == 0u);
    CHECK(adapter.blockedSpmiWrites() == 0u && adapter.blockedTlmmWrites() == 0u);
    adapter.reset();
}

int main(void)
{
    testProtocolAndAggregation();
    testSafetyAndPolicy();
    testStageLadderAndHwSim();
    testMmioBoundsAndGates();

    if (gFailures != 0) {
        fprintf(stderr, "power_battery_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("power_battery_test: PASS: %d checks\n", gChecks);
    return 0;
}
