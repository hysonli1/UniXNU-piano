/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sc8541Safety.h — Strictly read-only SC8541 monitor, thermal guard, and charge-limit policy.
 *
 * Hardware facts:
 *   - SC8541 2:1 charge pump at 7-bit I2C address BOARD_I2C_ADDR_SC8541 (0x6A) on SE5
 *     (shared with pack 0 BQ27Z561 @ 0x55), interrupt pin BOARD_PIN_SC8541_INT_GPIO (68).
 *   - Stock DT thresholds (piano-charger-common.dtsi):
 *       bat-ovp-threshold       = 4800 mV (enc 0x60)
 *       bat-ovp-alarm-threshold = 4600 mV (enc 0x4C)
 *       bus-ovp-threshold       = 13000 mV (enc 0x78)
 *       bus-ocp-threshold       = 7000 mA (enc 0x18)
 *       usb-ovp-threshold       = 14000 mV (VAC OVP field 0x60)
 *       ffc_temp_low / high     = 18 C / 48 C
 *   - macOS safety guards (conservative vs stock DT FFC envelope):
 *       thermal guard inhibit   : < 15.0 C (150 deci-C) or >= 45.0 C (450 deci-C)
 *       safe BUSOVP reference   : 11000 mV
 *       die-temp exit threshold : 125.0 C (1250 deci-C)
 *       charge-limit policy     : 50..100 % (0 disables cap), 5 % resume hysteresis
 *
 * Phase 1 invariant: this header provides ZERO write helpers and NEVER enables CHG_EN or
 * modifies OVP/OCP/watchdog/ADC registers.
 *
 * Pure freestanding C++20: zero heap, zero float, zero static constructors, zero IOKit.
 */
#pragma once
#ifndef PIANO_SC8541_SAFETY_H
#define PIANO_SC8541_SAFETY_H

#include "types.h"
#include "PowerBatteryDriver.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"

namespace pianopower {

constexpr UINT8  kSc8541I2cAddr            = BOARD_I2C_ADDR_SC8541;     /* 0x6A */
constexpr UINT32 kSc8541IntGpio            = BOARD_PIN_SC8541_INT_GPIO; /* 68 */

/* Read-only register map. */
constexpr UINT8  kScRegBatOvp              = 0x00u; /* bit7 dis, [6:0] 3840 + 10 mV */
constexpr UINT8  kScRegBatOvpAlm           = 0x01u;
constexpr UINT8  kScRegBatOcp              = 0x02u; /* bit7 dis, [6:0] 100 mA steps */
constexpr UINT8  kScRegReverse             = 0x05u;
constexpr UINT8  kScRegBusOvp              = 0x06u; /* [7:0] 7000 + 50 mV */
constexpr UINT8  kScRegBusOvpAlm           = 0x07u;
constexpr UINT8  kScRegBusOcp              = 0x08u; /* bit7 dis, [4:0] 1000 + 250 mA */
constexpr UINT8  kScRegTempCtrl            = 0x0Au; /* bit7 TSHUT disable */
constexpr UINT8  kScRegUsbOvp              = 0x0Eu; /* [7:5] VAC OVP */
constexpr UINT8  kScRegCtrl2               = 0x0Fu; /* bit4 CHG_EN, bit3 EN_BYPASS */
constexpr UINT8  kScRegCtrl3               = 0x10u; /* [4:2] watchdog */
constexpr UINT8  kScRegProtCtrl            = 0x12u;
constexpr UINT8  kScRegStatFirst           = 0x13u; /* 0x13..0x17 status, 0x18..0x1C flags */
constexpr UINT32 kScStatBytes              = PIANO_POWER_SC8541_STAT_BYTES; /* 10 */
constexpr UINT8  kScRegDeviceId            = 0x22u;
constexpr UINT8  kScDeviceIdValue          = 0x41u;
constexpr UINT8  kScRegAdcCtrl1            = 0x23u; /* bit7 ADC_EN */
constexpr UINT8  kScRegAdcCtrl2            = 0x24u;
constexpr UINT8  kScRegAdcBase             = 0x25u; /* 10 channels x 2 bytes BE (0x25..0x38) */
constexpr UINT32 kScAdcChannels            = 10u;
constexpr UINT32 kScAdcBytes               = 20u;
constexpr UINT32 kScAdcTdieIndex           = 9u;

/* Register bit masks. */
constexpr UINT8  kScCtrl2ChgEn             = 0x10u;
constexpr UINT8  kScCtrl2EnBypass          = 0x08u;
constexpr UINT8  kScCtrl3WdMask            = 0x1Cu;
constexpr UINT8  kScTempCtrlTshutDis       = 0x80u;
constexpr UINT8  kScUsbOvpMask             = 0xE0u;
constexpr UINT8  kScUsbOvpStock            = 0x60u;
constexpr UINT8  kScAdcEn                  = 0x80u;

/* Stock DT reference thresholds (piano-charger-common.dtsi). */
constexpr UINT32 kDtBatOvpMv               = 4800u;
constexpr UINT32 kDtBatOvpAlmMv            = 4600u;
constexpr UINT32 kDtBusOvpMv               = 13000u;
constexpr UINT32 kDtBusOcpMa               = 7000u;
constexpr UINT32 kDtUsbOvpMv               = 14000u;
constexpr INT32  kDtFfcTempLowC            = 18;
constexpr INT32  kDtFfcTempHighC           = 48;

/* Conservative macOS safety thresholds (deci-C units for exact integer comparison). */
constexpr UINT32 kSafeBusOvpMv             = 11000u;
constexpr INT32  kThermalColdGuardDeciC    = 150;   /* < 15.0 C inhibits charging */
constexpr INT32  kThermalHotGuardDeciC     = 450;   /* >= 45.0 C inhibits charging */
constexpr INT32  kDieTempVerifyDeciC       = 1200;  /* >= 120.0 C triggers direct re-read */
constexpr INT32  kDieTempExitDeciC         = 1250;  /* >= 125.0 C faults */

/* Charge-limit policy constants. */
constexpr UINT32 kChargeLimitMinPct        = 50u;
constexpr UINT32 kChargeLimitMaxPct        = 100u;
constexpr UINT32 kChargeLimitHysteresisPct = 5u;

/* macOS 27.3 powerd NotChargingReason bit 24 for charge-limit hold. */
constexpr UINT64 kNotChargingReasonChargeLimit = ((UINT64)1u << 24);

typedef BOOL (*ScReadRegFn)(VOID *ctx, UINT8 reg, UINT8 *outVal);
typedef BOOL (*ScReadBlockFn)(VOID *ctx, UINT8 reg, UINT8 *dst, UINT32 len);

constexpr UINT32 decodeBatOvpMv(UINT8 reg)
{
    return 3840u + ((UINT32)(reg & 0x7Fu) * 10u);
}

constexpr UINT32 decodeBatOcpMa(UINT8 reg)
{
    return (UINT32)(reg & 0x7Fu) * 100u;
}

constexpr UINT32 decodeBusOvpMv(UINT8 reg)
{
    return 7000u + ((UINT32)reg * 50u);
}

constexpr UINT32 decodeBusOcpMa(UINT8 reg)
{
    return 1000u + ((UINT32)(reg & 0x1Fu) * 250u);
}

static_assert(decodeBatOvpMv(0x60u) == kDtBatOvpMv, "BATOVP 0x60 == 4800 mV");
static_assert(decodeBatOvpMv(0x4Cu) == kDtBatOvpAlmMv, "BATOVP_ALM 0x4C == 4600 mV");
static_assert(decodeBusOvpMv(0x78u) == kDtBusOvpMv, "BUSOVP 0x78 == 13000 mV");
static_assert(decodeBusOvpMv(0x50u) == kSafeBusOvpMv, "BUSOVP 0x50 == 11000 mV");
static_assert(decodeBusOcpMa(0x18u) == kDtBusOcpMa, "BUSOCP 0x18 == 7000 mA");
static_assert(decodeBatOcpMa(0x50u) == 8000u, "BATOCP 0x50 == 8000 mA");

inline VOID clearSc8541State(PowerSc8541State *out)
{
    if (out == 0) {
        return;
    }
    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerSc8541State); ++i) {
        bytes[i] = 0u;
    }
}

inline BOOL decodeSc8541Adc(const UINT8 raw[kScAdcBytes], PowerSc8541Adc *out)
{
    static constexpr struct {
        UINT32 num;
        UINT32 den;
    } kScale[kScAdcChannels] = {
        { 2500u, 1000u }, /* IBUS (mA) */
        { 3750u, 1000u }, /* VBUS (mV) */
        { 5000u, 1000u }, /* VAC1 (mV) */
        { 5000u, 1000u }, /* VAC2 (mV) */
        { 1250u, 1000u }, /* VOUT (mV) */
        { 1250u, 1000u }, /* VBAT (mV) */
        { 3125u, 1000u }, /* IBAT (mA) */
        {    1u,    1u }, /* TSBUS raw */
        {    1u,    1u }, /* TSBAT raw */
        {    5u,    1u }, /* TDIE (0.1 C) */
    };

    if (raw == 0 || out == 0) {
        return FALSE;
    }
    out->valid = FALSE;

    INT32 v[kScAdcChannels] = {};
    for (UINT32 c = 0u; c < kScAdcChannels; ++c) {
        const UINT32 code = ((UINT32)raw[2u * c] << 8) | (UINT32)raw[2u * c + 1u];
        if (code > 0x0FFFu) {
            return FALSE;
        }
        v[c] = (INT32)(((UINT64)code * (UINT64)kScale[c].num) / (UINT64)kScale[c].den);
    }

    out->ibusMa = v[0];
    out->vbusMv = v[1];
    out->vac1Mv = v[2];
    out->vac2Mv = v[3];
    out->voutMv = v[4];
    out->vbatMv = v[5];
    out->ibatMa = v[6];
    out->tsbusRaw = v[7];
    out->tsbatRaw = v[8];
    out->tdieDeciC = v[9];
    out->valid = TRUE;
    return TRUE;
}

/* Strictly read-only SC8541 snapshot. Reads ADC only if ADC_EN is already set by firmware. */
inline BOOL readSc8541Snapshot(ScReadRegFn readReg, ScReadBlockFn readBlock, VOID *ctx,
                               BOOL intAsserted, PowerSc8541State *out)
{
    if (out == 0) {
        return FALSE;
    }
    clearSc8541State(out);
    out->intAsserted = intAsserted;
    if (readReg == 0) {
        return FALSE;
    }

    UINT8 id = 0u;
    if (!readReg(ctx, kScRegDeviceId, &id)) {
        return FALSE;
    }
    out->deviceId = id;
    if (id != kScDeviceIdValue) {
        return FALSE;
    }
    out->present = TRUE;

    UINT8 val = 0u;
    if (readReg(ctx, kScRegCtrl2, &val)) {
        out->ctrl2 = val;
    }
    if (readReg(ctx, kScRegCtrl3, &val)) {
        out->ctrl3 = val;
    }
    if (readReg(ctx, kScRegTempCtrl, &val)) {
        out->tempCtrl = val;
    }
    if (readReg(ctx, kScRegUsbOvp, &val)) {
        out->usbOvp = val;
    }
    if (readReg(ctx, kScRegBatOvp, &val)) {
        out->batOvpMv = decodeBatOvpMv(val);
    }
    if (readReg(ctx, kScRegBatOvpAlm, &val)) {
        out->batOvpAlmMv = decodeBatOvpMv(val);
    }
    if (readReg(ctx, kScRegBatOcp, &val)) {
        out->batOcpMa = decodeBatOcpMa(val);
    }
    if (readReg(ctx, kScRegBusOvp, &val)) {
        out->busOvpMv = decodeBusOvpMv(val);
    }
    if (readReg(ctx, kScRegBusOvpAlm, &val)) {
        out->busOvpAlmMv = decodeBusOvpMv(val);
    }
    if (readReg(ctx, kScRegBusOcp, &val)) {
        out->busOcpMa = decodeBusOcpMa(val);
    }

    if (readBlock != 0) {
        out->statValid = readBlock(ctx, kScRegStatFirst, out->stat, kScStatBytes);
    }

    /* Read ADC only when ADC_EN is already active; never write ADC_CTRL1. */
    UINT8 adcCtrl1 = 0u;
    if (readBlock != 0 && readReg(ctx, kScRegAdcCtrl1, &adcCtrl1) &&
        (adcCtrl1 & kScAdcEn) != 0u) {
        UINT8 raw[kScAdcBytes] = {};
        for (UINT32 attempt = 0u; attempt < 2u; ++attempt) {
            if (readBlock(ctx, kScRegAdcBase, raw, kScAdcBytes) &&
                decodeSc8541Adc(raw, &out->adc)) {
                break;
            }
        }
        if (out->adc.valid && out->adc.tdieDeciC >= kDieTempVerifyDeciC) {
            UINT8 tdieRaw[2] = {};
            const UINT8 tdieReg = (UINT8)(kScRegAdcBase + 2u * kScAdcTdieIndex);
            if (!readBlock(ctx, tdieReg, tdieRaw, 2u)) {
                out->adc.valid = FALSE;
            } else {
                const UINT32 code = ((UINT32)tdieRaw[0] << 8) | (UINT32)tdieRaw[1];
                if (code > 0x0FFFu) {
                    out->adc.valid = FALSE;
                } else {
                    out->adc.tdieDeciC = (INT32)(code * 5u);
                }
            }
        }
    }

    return TRUE;
}

/* Validates a charge-limit request:
 *   0       -> valid, disables cap (enabled = FALSE, effectivePct = 100)
 *   100     -> valid, disables cap (enabled = FALSE, effectivePct = 100)
 *   50..99  -> valid, enables cap  (enabled = TRUE,  effectivePct = percent)
 *   1..49 or >100 -> rejected (FALSE). */
constexpr BOOL validateChargeLimit(UINT32 percent, BOOL *outEnabled,
                                   UINT32 *outEffectivePct)
{
    if (percent == 0u || percent == kChargeLimitMaxPct) {
        if (outEnabled != 0) {
            *outEnabled = FALSE;
        }
        if (outEffectivePct != 0) {
            *outEffectivePct = kChargeLimitMaxPct;
        }
        return TRUE;
    }
    if (percent >= kChargeLimitMinPct && percent < kChargeLimitMaxPct) {
        if (outEnabled != 0) {
            *outEnabled = TRUE;
        }
        if (outEffectivePct != 0) {
            *outEffectivePct = percent;
        }
        return TRUE;
    }
    return FALSE;
}

inline VOID evaluateSafety(const PowerBatteryAggregate &batt,
                           const PowerSc8541State &sc,
                           BOOL limitEnabled,
                           UINT32 limitPct,
                           BOOL prevHold,
                           PowerSafetyState *out)
{
    if (out == 0) {
        return;
    }
    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerSafetyState); ++i) {
        bytes[i] = 0u;
    }

    out->phase1ReadOnly = TRUE;
    out->pumpAllowed = FALSE; /* Phase 1 invariant: charge pump is never enabled. */
    out->sc8541 = sc;

    UINT32 effectiveLimit = kChargeLimitMaxPct;
    BOOL effectiveEnabled = FALSE;
    if (limitEnabled && limitPct >= kChargeLimitMinPct && limitPct < kChargeLimitMaxPct) {
        effectiveEnabled = TRUE;
        effectiveLimit = limitPct;
    }
    out->chargeLimitEnabled = effectiveEnabled;
    out->chargeLimitPct = effectiveLimit;
    out->chargeResumePct = effectiveEnabled
        ? (effectiveLimit - kChargeLimitHysteresisPct)
        : kChargeLimitMaxPct;

    /* Fail-safe thermal guard: unknown temperature, < 15.0 C, or >= 45.0 C inhibit charge. */
    if (!batt.valid || !batt.tempValid) {
        out->thermalState = POWER_THERM_UNKNOWN;
        out->thermalGuardTripped = TRUE;
        out->faultMask |= POWER_SAFETY_FAULT_THERM_UNKNOWN;
    } else if (batt.minTempDeciC < kThermalColdGuardDeciC) {
        out->thermalState = POWER_THERM_COLD;
        out->thermalGuardTripped = TRUE;
        out->faultMask |= POWER_SAFETY_FAULT_THERM_COLD;
    } else if (batt.maxTempDeciC >= kThermalHotGuardDeciC) {
        out->thermalState = POWER_THERM_HOT;
        out->thermalGuardTripped = TRUE;
        out->faultMask |= POWER_SAFETY_FAULT_THERM_HOT;
    } else {
        out->thermalState = POWER_THERM_OK;
        out->thermalGuardTripped = FALSE;
    }

    /* Charge-limit hysteresis: hold at >= limitPct, release at <= limitPct - 5. */
    if (effectiveEnabled && batt.valid) {
        if (prevHold) {
            out->chargeLimitHold = (batt.socPct > out->chargeResumePct) ? TRUE : FALSE;
        } else {
            out->chargeLimitHold = (batt.socPct >= effectiveLimit) ? TRUE : FALSE;
        }
    } else {
        out->chargeLimitHold = FALSE;
    }
    if (out->chargeLimitHold) {
        out->faultMask |= POWER_SAFETY_FAULT_CHARGE_LIMIT;
        out->notChargingReason |= kNotChargingReasonChargeLimit;
    }

    /* Read-only SC8541 anomaly flags. */
    if (sc.present) {
        if ((sc.ctrl2 & (kScCtrl2ChgEn | kScCtrl2EnBypass)) != 0u) {
            out->pumpUnexpectedlyActive = TRUE;
            out->faultMask |= POWER_SAFETY_FAULT_PUMP_ACTIVE;
        }
        if ((sc.tempCtrl & kScTempCtrlTshutDis) != 0u) {
            out->tshutDisabled = TRUE;
            out->faultMask |= POWER_SAFETY_FAULT_TSHUT_DIS;
        }
        if ((sc.usbOvp & kScUsbOvpMask) != kScUsbOvpStock) {
            out->vacOvpMismatch = TRUE;
            out->faultMask |= POWER_SAFETY_FAULT_VACOVP;
        }
        if (sc.statValid) {
            for (UINT32 i = 0u; i < kScStatBytes; ++i) {
                if (sc.stat[i] != 0u) {
                    out->faultMask |= POWER_SAFETY_FAULT_SC_STATUS;
                    break;
                }
            }
        }
        if (sc.adc.valid && sc.adc.tdieDeciC >= kDieTempExitDeciC) {
            out->dieTempHot = TRUE;
            out->faultMask |= POWER_SAFETY_FAULT_TDIE_HOT;
        }
    }
    if (sc.intAsserted) {
        out->faultMask |= POWER_SAFETY_FAULT_SC_INT;
    }

    out->chargeInhibited = (out->thermalGuardTripped ||
                            out->chargeLimitHold ||
                            out->pumpUnexpectedlyActive ||
                            out->tshutDisabled ||
                            out->dieTempHot) ? TRUE : FALSE;
}

} /* namespace pianopower */

#endif /* PIANO_SC8541_SAFETY_H */
