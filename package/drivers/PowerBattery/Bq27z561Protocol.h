/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bq27z561Protocol.h — Dual TI BQ27Z561 SMBus protocol, decode, and aggregation (header-only).
 *
 * Board wiring reused directly from Board/BusMap.h and Board/PinMap.h:
 *   - Pack 0 (master): SE5 (0x00A94000), GPIO 52 SDA / 53 SCL, CTL GPIO 112, addr 0x55, 4620 mAh.
 *   - Pack 1 (slave) : SE11 (0x0088C000), GPIO 12 SDA / 13 SCL, CTL GPIO 113, addr 0x55, 4620 mAh.
 *
 * Standard read-only SMBus commands verified against Linux bq27xxx_battery.c (bq27z561_regs)
 * and piano-charger-common.dtsi. Temperature conversion subtracts 2732 (0.1 K -> 0.1 C),
 * matching TI 273.15 K rounded to 0.1 K (Linux bq27xxx_battery.c subtracts 2731; 0.1 C delta
 * documented in ARCHITECTURE.md).
 *
 * Pure freestanding C++20: zero heap, zero float, zero static constructors, zero IOKit.
 */
#pragma once
#ifndef PIANO_BQ27Z561_PROTOCOL_H
#define PIANO_BQ27Z561_PROTOCOL_H

#include "types.h"
#include "PowerBatteryDriver.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"

namespace pianopower {

constexpr UINT8  kBq27I2cAddr          = BOARD_I2C_ADDR_BQ27Z561; /* 0x55 */
constexpr UINT64 kPack0BusBase         = BOARD_BUS_SE5_I2C_BASE;
constexpr UINT64 kPack1BusBase         = BOARD_BUS_SE11_I2C_BASE;
constexpr UINT32 kPack0SdaGpio         = BOARD_PIN_SE5_I2C_SDA_GPIO;      /* 52 */
constexpr UINT32 kPack0SclGpio         = BOARD_PIN_SE5_I2C_SCL_GPIO;      /* 53 */
constexpr UINT32 kPack0CtlGpio         = BOARD_PIN_BQ27_MASTER_CTL_GPIO;  /* 112 */
constexpr UINT32 kPack1SdaGpio         = BOARD_PIN_SE11_I2C_SDA_GPIO;     /* 12 */
constexpr UINT32 kPack1SclGpio         = BOARD_PIN_SE11_I2C_SCL_GPIO;     /* 13 */
constexpr UINT32 kPack1CtlGpio         = BOARD_PIN_BQ27_SLAVE_CTL_GPIO;   /* 113 */

constexpr UINT32 kPackDesignCapMah     = 4620u;
constexpr UINT32 kCombinedDesignCapMah = 9240u;

/* Read-only standard SMBus commands (two bytes little-endian). */
constexpr UINT8 kCmdTemperature        = 0x06u; /* 0.1 K */
constexpr UINT8 kCmdVoltage            = 0x08u; /* mV */
constexpr UINT8 kCmdBatteryStatus      = 0x0Au;
constexpr UINT8 kCmdCurrent            = 0x0Cu; /* signed mA, + charging */
constexpr UINT8 kCmdRemainingCap       = 0x10u; /* mAh */
constexpr UINT8 kCmdFullChargeCap      = 0x12u; /* mAh */
constexpr UINT8 kCmdAvgCurrent         = 0x14u; /* signed mA, + charging */
constexpr UINT8 kCmdTimeToEmpty        = 0x16u; /* minutes */
constexpr UINT8 kCmdTimeToFull         = 0x18u; /* minutes */
constexpr UINT8 kCmdCycleCount         = 0x2Au;
constexpr UINT8 kCmdRelativeSoc        = 0x2Cu; /* % */
constexpr UINT8 kCmdDesignCap          = 0x3Cu; /* mAh */

/* BatteryStatus (0x0A) flags for BQ27Z561. */
constexpr UINT16 kStatusFd             = (UINT16)(1u << 4); /* Fully Discharged */
constexpr UINT16 kStatusFc             = (UINT16)(1u << 5); /* Fully Charged */
constexpr UINT16 kStatusDsg            = (UINT16)(1u << 6); /* Discharging */
constexpr UINT16 kStatusInit           = (UINT16)(1u << 7); /* Initialization */

constexpr UINT16 kGaugeWordSentinel    = 0xFFFFu;
constexpr INT32  kMaxCredibleCurrentMa = 16000;
constexpr INT32  kChargeCurrentThreshMa = 20;
constexpr UINT16 kTempKelvinOffsetDeci = 2732u;

typedef BOOL (*GaugeReadWordFn)(VOID *ctx, UINT32 packIndex, UINT8 cmd, UINT16 *outWord);

constexpr BOOL isReadOnlyGaugeCommand(UINT8 cmd)
{
    switch (cmd) {
    case kCmdTemperature:
    case kCmdVoltage:
    case kCmdBatteryStatus:
    case kCmdCurrent:
    case kCmdRemainingCap:
    case kCmdFullChargeCap:
    case kCmdAvgCurrent:
    case kCmdTimeToEmpty:
    case kCmdTimeToFull:
    case kCmdCycleCount:
    case kCmdRelativeSoc:
    case kCmdDesignCap:
        return TRUE;
    default:
        return FALSE;
    }
}

constexpr UINT16 decodeLe16(UINT8 lo, UINT8 hi)
{
    return (UINT16)((UINT16)lo | ((UINT16)hi << 8));
}

constexpr INT32 decodeSignedMa(UINT16 raw)
{
    return (INT32)(INT16)raw;
}

constexpr INT32 decodeTempDeciC(UINT16 rawDeciK)
{
    return (INT32)rawDeciK - (INT32)kTempKelvinOffsetDeci;
}

constexpr INT32 decodeTempMilliC(UINT16 rawDeciK)
{
    return decodeTempDeciC(rawDeciK) * 100;
}

constexpr BOOL isGaugeWordCredible(UINT8 cmd, UINT16 raw)
{
    switch (cmd) {
    case kCmdVoltage:
        return (raw >= 2500u && raw <= 5000u) ? TRUE : FALSE;
    case kCmdCurrent:
    case kCmdAvgCurrent: {
        const INT32 ma = decodeSignedMa(raw);
        return (ma >= -kMaxCredibleCurrentMa && ma <= kMaxCredibleCurrentMa) ? TRUE : FALSE;
    }
    case kCmdRelativeSoc:
        return (raw <= 100u) ? TRUE : FALSE;
    case kCmdTemperature:
        /* (-40.0 C, +90.0 C) in 0.1 K units. */
        return (raw > 2332u && raw < 3632u) ? TRUE : FALSE;
    case kCmdRemainingCap:
    case kCmdFullChargeCap:
    case kCmdBatteryStatus:
    case kCmdCycleCount:
        return (raw != kGaugeWordSentinel) ? TRUE : FALSE;
    case kCmdDesignCap:
        return (raw > 0u && raw != kGaugeWordSentinel) ? TRUE : FALSE;
    case kCmdTimeToEmpty:
    case kCmdTimeToFull:
        return TRUE;
    default:
        return FALSE;
    }
}

inline BOOL gaugeHasSentinel(const PowerPackReading &p)
{
    return (p.remainingMah == kGaugeWordSentinel ||
            p.fullChargeMah == kGaugeWordSentinel ||
            p.status == kGaugeWordSentinel ||
            p.cycleCount == kGaugeWordSentinel) ? TRUE : FALSE;
}

inline VOID clearPackReading(PowerPackReading *out)
{
    if (out == 0) {
        return;
    }
    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerPackReading); ++i) {
        bytes[i] = 0u;
    }
    out->timeToEmptyMin = (UINT16)PIANO_POWER_TIME_UNKNOWN;
    out->timeToFullMin = (UINT16)PIANO_POWER_TIME_UNKNOWN;
    out->cycleCount = (UINT16)PIANO_POWER_CYCLES_UNKNOWN;
}

inline BOOL readPackOnce(GaugeReadWordFn readWord, VOID *ctx, UINT32 packIndex,
                         PowerPackReading *out)
{
    static constexpr UINT8 kCoreCmds[9] = {
        kCmdVoltage,
        kCmdCurrent,
        kCmdAvgCurrent,
        kCmdRelativeSoc,
        kCmdRemainingCap,
        kCmdFullChargeCap,
        kCmdTemperature,
        kCmdBatteryStatus,
        kCmdCycleCount,
    };

    if (out == 0) {
        return FALSE;
    }
    clearPackReading(out);
    if (readWord == 0 || packIndex >= PIANO_POWER_PACK_COUNT) {
        out->failedCmd = 0xFFu;
        return FALSE;
    }

    UINT16 v[9] = {};
    for (UINT32 i = 0u; i < 9u; ++i) {
        const UINT8 cmd = kCoreCmds[i];
        if (!isReadOnlyGaugeCommand(cmd) || !readWord(ctx, packIndex, cmd, &v[i])) {
            out->failedCmd = cmd;
            return FALSE;
        }
        if (!isGaugeWordCredible(cmd, v[i])) {
            /* Single-word reread before exposing the rest of the snapshot to retry. */
            UINT16 retryVal = 0u;
            out->wordRereads++;
            if (!readWord(ctx, packIndex, cmd, &retryVal)) {
                out->failedCmd = cmd;
                return FALSE;
            }
            v[i] = retryVal;
        }
    }

    out->voltageMv = v[0];
    out->currentMa = decodeSignedMa(v[1]);
    out->avgCurrentMa = decodeSignedMa(v[2]);
    out->rsocPct = v[3];
    out->remainingMah = v[4];
    out->fullChargeMah = v[5];
    out->tempDeciC = decodeTempDeciC(v[6]);
    out->tempMilliC = decodeTempMilliC(v[6]);
    out->status = v[7];
    out->cycleCount = v[8];

    /* Optional metadata reads never invalidate a credible core sample. */
    UINT16 design = 0u;
    if (readWord(ctx, packIndex, kCmdDesignCap, &design) &&
        isGaugeWordCredible(kCmdDesignCap, design)) {
        out->designMah = design;
    }

    const BOOL coreCredible =
        (isGaugeWordCredible(kCmdVoltage, v[0]) &&
         isGaugeWordCredible(kCmdCurrent, v[1]) &&
         isGaugeWordCredible(kCmdAvgCurrent, v[2]) &&
         isGaugeWordCredible(kCmdRelativeSoc, v[3]) &&
         isGaugeWordCredible(kCmdTemperature, v[6]) &&
         v[5] > 0u && v[5] != kGaugeWordSentinel &&
         v[4] != kGaugeWordSentinel) ? TRUE : FALSE;

    out->valid = coreCredible;
    if (!coreCredible) {
        out->failedCmd = 0xFFu;
        return FALSE;
    }

    UINT16 tte = (UINT16)PIANO_POWER_TIME_UNKNOWN;
    UINT16 ttf = (UINT16)PIANO_POWER_TIME_UNKNOWN;
    if (readWord(ctx, packIndex, kCmdTimeToEmpty, &tte)) {
        out->timeToEmptyMin = tte;
    }
    if (readWord(ctx, packIndex, kCmdTimeToFull, &ttf)) {
        out->timeToFullMin = ttf;
    }
    return TRUE;
}

inline BOOL readPack(GaugeReadWordFn readWord, VOID *ctx, UINT32 packIndex,
                     PowerPackReading *out)
{
    if (out == 0) {
        return FALSE;
    }
    PowerPackReading first = {};
    if (readPackOnce(readWord, ctx, packIndex, &first) && !gaugeHasSentinel(first)) {
        *out = first;
        return TRUE;
    }

    PowerPackReading second = {};
    (VOID)readPackOnce(readWord, ctx, packIndex, &second);
    const UINT32 totalRereads = first.wordRereads + second.wordRereads;
    if (second.valid || !first.valid) {
        *out = second;
    } else {
        *out = first;
    }
    out->wordRereads = totalRereads;
    return out->valid;
}

inline VOID aggregatePacks(const PowerPackReading packs[PIANO_POWER_PACK_COUNT],
                           PowerBatteryAggregate *out)
{
    if (out == 0) {
        return;
    }
    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerBatteryAggregate); ++i) {
        bytes[i] = 0u;
    }
    out->cycleCount = PIANO_POWER_CYCLES_UNKNOWN;
    out->timeToEmptyMin = PIANO_POWER_TIME_UNKNOWN;
    out->timeToFullMin = PIANO_POWER_TIME_UNKNOWN;
    if (packs == 0) {
        return;
    }

    out->packs[0] = packs[0];
    out->packs[1] = packs[1];
    out->pack0Valid = packs[0].valid;
    out->pack1Valid = packs[1].valid;

    UINT64 voltSum = 0u;
    UINT32 socAvgSum = 0u;
    INT32 minTempDc = 0;
    INT32 maxTempDc = 0;
    UINT32 maxCycle = 0u;
    BOOL haveCycle = FALSE;
    UINT32 minTte = PIANO_POWER_TIME_UNKNOWN;
    UINT32 maxTtf = 0u;
    BOOL haveTtf = FALSE;
    BOOL allFull = TRUE;
    BOOL anyFd = FALSE;

    for (UINT32 i = 0u; i < PIANO_POWER_PACK_COUNT; ++i) {
        const PowerPackReading &p = packs[i];
        if (!p.valid) {
            continue;
        }
        out->validPackCount++;
        voltSum += (UINT64)p.voltageMv;
        out->currentMa += p.currentMa;
        out->avgCurrentMa += p.avgCurrentMa;
        out->remainingMah += (UINT32)p.remainingMah;
        out->fullChargeMah += (UINT32)p.fullChargeMah;
        out->designMah += (p.designMah > 0u) ? (UINT32)p.designMah : kPackDesignCapMah;
        socAvgSum += (UINT32)p.rsocPct;

        if (out->validPackCount == 1u) {
            minTempDc = p.tempDeciC;
            maxTempDc = p.tempDeciC;
        } else {
            if (p.tempDeciC < minTempDc) {
                minTempDc = p.tempDeciC;
            }
            if (p.tempDeciC > maxTempDc) {
                maxTempDc = p.tempDeciC;
            }
        }

        if (p.cycleCount != kGaugeWordSentinel) {
            if (!haveCycle || (UINT32)p.cycleCount > maxCycle) {
                maxCycle = (UINT32)p.cycleCount;
                haveCycle = TRUE;
            }
        }
        if (p.timeToEmptyMin != PIANO_POWER_TIME_UNKNOWN &&
            (UINT32)p.timeToEmptyMin < minTte) {
            minTte = (UINT32)p.timeToEmptyMin;
        }
        if (p.timeToFullMin != PIANO_POWER_TIME_UNKNOWN &&
            (!haveTtf || (UINT32)p.timeToFullMin > maxTtf)) {
            maxTtf = (UINT32)p.timeToFullMin;
            haveTtf = TRUE;
        }

        const BOOL statusValid = (p.status != kGaugeWordSentinel) ? TRUE : FALSE;
        allFull = (allFull && statusValid && ((p.status & kStatusFc) != 0u)) ? TRUE : FALSE;
        if (statusValid && (p.status & kStatusFd) != 0u) {
            anyFd = TRUE;
        }
    }

    if (out->validPackCount == 0u) {
        return;
    }

    out->valid = TRUE;
    out->voltageMv = (UINT32)(voltSum / (UINT64)out->validPackCount);
    out->minTempDeciC = minTempDc;
    out->maxTempDeciC = maxTempDc;
    out->minTempMilliC = minTempDc * 100;
    out->maxTempMilliC = maxTempDc * 100;
    out->tempValid = TRUE;

    if (out->fullChargeMah > 0u) {
        const UINT64 pct = ((UINT64)out->remainingMah * 100u +
                            ((UINT64)out->fullChargeMah / 2u)) /
                           (UINT64)out->fullChargeMah;
        out->socPct = (pct > 100u) ? 100u : (UINT32)pct;
    } else {
        const UINT32 avgSoc = socAvgSum / out->validPackCount;
        out->socPct = (avgSoc > 100u) ? 100u : avgSoc;
    }

    out->cycleCount = haveCycle ? maxCycle : PIANO_POWER_CYCLES_UNKNOWN;
    out->timeToEmptyMin = minTte;
    out->timeToFullMin = haveTtf ? maxTtf : PIANO_POWER_TIME_UNKNOWN;
    out->charging = (out->currentMa > kChargeCurrentThreshMa) ? TRUE : FALSE;
    out->discharging = (out->currentMa < -kChargeCurrentThreshMa) ? TRUE : FALSE;
    out->full = allFull;
    out->fullyDischarged = anyFd;
}

} /* namespace pianopower */

#endif /* PIANO_BQ27Z561_PROTOCOL_H */
