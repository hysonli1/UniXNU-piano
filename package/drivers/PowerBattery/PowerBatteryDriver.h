/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryDriver.h — L3 Phase 1 piano PowerBattery C ABI (zero ADSP).
 *
 * C11-clean, types.h widths only, zero libc/STL, zero weak_import. Hardware access is
 * injected through PowerBatteryBusOps, which exposes strictly read-only operations:
 *   - Dual BQ27Z561 fuel gauges (0x55) on SE5 (pack 0, master) and SE11 (pack 1, slave);
 *   - SC8541 charge pump (0x6A on SE5): read-only status/fault/ADC monitoring only
 *     (pump is NEVER enabled in Phase 1);
 *   - SPMI0 read-only observer survey (PMK8550 RTC/SDAM2/PON, PMIH010x SID 7 Type-C);
 *   - TLMM read-only GPIO survey (68, 112, 113, 52, 53, 12, 13).
 *
 * Stage ladder (FeatureSwitches.def, boot arg "piano-power"):
 *   0 INERT  : init does nothing (zero SPMI/GPIO/I2C reads or writes, zero telemetry);
 *   1 SURVEY : read-only SPMI0 + TLMM GPIO survey only (zero bit-bang I2C line mutations);
 *   2 INIT   : survey + read-only bit-bang I2C polling + truthful telemetry + charge limit;
 *   3 ACTIVE : same as INIT plus periodic polling driven by the XNU work loop timer.
 */
#pragma once
#ifndef PIANO_POWER_BATTERY_DRIVER_H
#define PIANO_POWER_BATTERY_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* IORegistry property keys published by PianoPowerBatteryService (OSNumber, 32-bit). */
#define PIANO_PROP_POWER_STAGE          "piano-power-stage"
#define PIANO_PROP_POWER_PACK_MASK      "piano-power-pack-mask"
#define PIANO_PROP_POWER_SOC_PCT        "piano-power-soc"
#define PIANO_PROP_POWER_VOLTAGE_MV     "piano-power-voltage-mv"
#define PIANO_PROP_POWER_CURRENT_MA     "piano-power-current-ma"
#define PIANO_PROP_POWER_REM_MAH        "piano-power-remaining-mah"
#define PIANO_PROP_POWER_FCC_MAH        "piano-power-fcc-mah"
#define PIANO_PROP_POWER_DESIGN_MAH     "piano-power-design-mah"
#define PIANO_PROP_POWER_TEMP_DC        "piano-power-temp-dc"
#define PIANO_PROP_POWER_CYCLES         "piano-power-cycles"
#define PIANO_PROP_POWER_CHARGE_LIMIT   "piano-power-charge-limit"
#define PIANO_PROP_POWER_CHARGE_INHIBIT "piano-power-charge-inhibit"
#define PIANO_PROP_POWER_THERMAL_GUARD  "piano-power-thermal-guard"
#define PIANO_PROP_POWER_PUMP_DISABLED  "piano-power-pump-disabled"
#define PIANO_PROP_POWER_SC8541_PRESENT "piano-power-sc8541-present"
#define PIANO_PROP_POWER_RTC_SECONDS    "piano-power-rtc-seconds"
#define PIANO_PROP_POWER_PMIH_PRESENT   "piano-power-pmih-present"
#define PIANO_PROP_POWER_PON_REASON     "piano-power-pon-reason"
#define PIANO_PROP_POWER_SOURCE_KNOWN   "piano-power-source-known"
#define PIANO_PROP_POWER_ONLINE         "piano-power-online"

#define PIANO_POWER_PACK_COUNT          ((UINT32)2u)
#define PIANO_POWER_GPIO_SURVEY_COUNT   ((UINT32)7u)
#define PIANO_POWER_SC8541_STAT_BYTES   ((UINT32)10u)
#define PIANO_POWER_TIME_UNKNOWN        ((UINT32)0xFFFFu)
#define PIANO_POWER_CYCLES_UNKNOWN      ((UINT32)0xFFFFu)

/* Safety fault bitmask reported in PowerSafetyState.faultMask. */
#define POWER_SAFETY_FAULT_NONE         ((UINT32)0u)
#define POWER_SAFETY_FAULT_PUMP_ACTIVE  BIT(0) /* SC8541 CHG_EN or EN_BYPASS unexpectedly set */
#define POWER_SAFETY_FAULT_THERM_COLD   BIT(1) /* min pack temp < 15.0 C */
#define POWER_SAFETY_FAULT_THERM_HOT    BIT(2) /* max pack temp >= 45.0 C */
#define POWER_SAFETY_FAULT_THERM_UNKNOWN BIT(3) /* battery temp unavailable (fail-safe inhibit) */
#define POWER_SAFETY_FAULT_SC_STATUS    BIT(4) /* non-zero SC8541 status/flag byte (0x13..0x1C) */
#define POWER_SAFETY_FAULT_SC_INT       BIT(5) /* SC8541 INT GPIO 68 asserted low */
#define POWER_SAFETY_FAULT_TSHUT_DIS    BIT(6) /* SC8541 TEMP_CTRL bit 7 TSHUT disabled */
#define POWER_SAFETY_FAULT_VACOVP       BIT(7) /* SC8541 USBOVP [7:5] differs from stock 0x60 */
#define POWER_SAFETY_FAULT_TDIE_HOT     BIT(8) /* SC8541 die temp >= 125.0 C */
#define POWER_SAFETY_FAULT_CHARGE_LIMIT BIT(9) /* held at configured charge-limit percentage */

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PowerThermalGuardState {
    POWER_THERM_UNKNOWN = 0,
    POWER_THERM_OK      = 1,
    POWER_THERM_COLD    = 2,
    POWER_THERM_HOT     = 3,
} PowerThermalGuardState;

typedef struct PowerPackReading {
    BOOL   valid;
    UINT16 voltageMv;
    INT32  currentMa;       /* signed: + charging, - discharging */
    INT32  avgCurrentMa;    /* signed: + charging, - discharging */
    UINT16 remainingMah;
    UINT16 fullChargeMah;
    UINT16 designMah;
    INT32  tempDeciC;       /* 0.1 C (raw 0.1 K - 2732) */
    INT32  tempMilliC;      /* 0.001 C (tempDeciC * 100) */
    UINT16 rsocPct;         /* 0..100 */
    UINT16 status;          /* BQ27Z561 BatteryStatus (0x0A) */
    UINT16 cycleCount;
    UINT16 timeToEmptyMin;  /* 0xFFFF = unknown */
    UINT16 timeToFullMin;   /* 0xFFFF = unknown */
    UINT32 wordRereads;
    UINT8  failedCmd;
} PowerPackReading;

typedef struct PowerBatteryAggregate {
    BOOL             valid;
    BOOL             pack0Valid;
    BOOL             pack1Valid;
    UINT32           validPackCount;
    UINT32           voltageMv;       /* averaged across valid packs */
    INT32            currentMa;       /* summed across valid packs */
    INT32            avgCurrentMa;    /* summed across valid packs */
    UINT32           remainingMah;    /* summed across valid packs */
    UINT32           fullChargeMah;   /* summed across valid packs */
    UINT32           designMah;       /* summed across valid packs (4620 fallback) */
    UINT32           socPct;          /* FCC-weighted across valid packs, clamped <=100 */
    INT32            minTempDeciC;    /* cooler valid pack (cold guard <15.0 C) */
    INT32            maxTempDeciC;    /* warmer valid pack (hot guard >=45.0 C) */
    INT32            minTempMilliC;
    INT32            maxTempMilliC;
    BOOL             tempValid;
    UINT32           cycleCount;      /* max across valid packs, or 0xFFFF */
    UINT32           timeToEmptyMin;  /* min across valid packs, or 0xFFFF */
    UINT32           timeToFullMin;   /* max across valid packs, or 0xFFFF */
    BOOL             charging;
    BOOL             discharging;
    BOOL             full;
    BOOL             fullyDischarged;
    PowerPackReading packs[PIANO_POWER_PACK_COUNT];
} PowerBatteryAggregate;

typedef struct PowerSc8541Adc {
    BOOL  valid;
    INT32 ibusMa;
    INT32 vbusMv;
    INT32 vac1Mv;
    INT32 vac2Mv;
    INT32 voutMv;
    INT32 vbatMv;
    INT32 ibatMa;
    INT32 tsbusRaw;
    INT32 tsbatRaw;
    INT32 tdieDeciC;
} PowerSc8541Adc;

typedef struct PowerSc8541State {
    BOOL           present;
    UINT8          deviceId;
    UINT8          ctrl2;
    UINT8          ctrl3;
    UINT8          tempCtrl;
    UINT8          usbOvp;
    UINT32         batOvpMv;
    UINT32         batOvpAlmMv;
    UINT32         batOcpMa;
    UINT32         busOvpMv;
    UINT32         busOvpAlmMv;
    UINT32         busOcpMa;
    BOOL           statValid;
    UINT8          stat[PIANO_POWER_SC8541_STAT_BYTES];
    BOOL           intAsserted;
    PowerSc8541Adc adc;
} PowerSc8541State;

typedef struct PowerSafetyState {
    BOOL                   phase1ReadOnly;
    BOOL                   pumpAllowed;
    BOOL                   pumpUnexpectedlyActive;
    BOOL                   thermalGuardTripped;
    PowerThermalGuardState thermalState;
    BOOL                   chargeLimitEnabled;
    UINT32                 chargeLimitPct;
    UINT32                 chargeResumePct;
    BOOL                   chargeLimitHold;
    BOOL                   chargeInhibited;
    BOOL                   tshutDisabled;
    BOOL                   vacOvpMismatch;
    BOOL                   dieTempHot;
    UINT32                 faultMask;
    UINT64                 notChargingReason;
    PowerSc8541State       sc8541;
} PowerSafetyState;

typedef struct PowerSpmiSurvey {
    BOOL   arbiterOk;
    UINT32 arbiterVersion;
    UINT32 apidCount;
    BOOL   rtcFound;
    BOOL   rtcEnabled;
    UINT8  rtcType;
    UINT8  rtcSubtype;
    UINT8  rtcEnCtl;
    UINT32 rtcCount;
    BOOL   sdamFound;
    BOOL   sdamOffsetValid;
    UINT32 sdamOffset;
    UINT32 rtcUtc;
    BOOL   rtcDated;
    UINT8  restartReasonRaw;
    UINT8  restartReasonCode;
    BOOL   ponHlosFound;
    UINT8  ponHlosType;
    UINT8  ponHlosSubtype;
    UINT8  ponHlosRtSts;
    BOOL   ponHistoryFound;
    BOOL   pmihPresent;
    UINT8  pmihRevType;
    UINT8  pmihModel;
    UINT32 pmihPeripherals;
    BOOL   typecValid;
    BOOL   typecAttached;
    BOOL   sourceSeen;
    BOOL   sinkSeen;
    UINT8  typecCc;
    UINT8  typecRpBits;
    UINT32 typecRpMa;
} PowerSpmiSurvey;

typedef struct PowerGpioPinState {
    UINT32 gpio;
    BOOL   valid;
    BOOL   level;
    UINT32 cfg;
} PowerGpioPinState;

typedef struct PowerGpioSurvey {
    BOOL              valid;
    UINT32            count;
    PowerGpioPinState pins[PIANO_POWER_GPIO_SURVEY_COUNT];
    BOOL              sc8541IntLow;
} PowerGpioSurvey;

/* Strictly read-only platform operations injected by PowerBatteryHwAdapter or tests. */
typedef struct PowerBatteryBusOps {
    VOID   *ctx;
    VOID  (*setBitI2cEnabled)(VOID *ctx, BOOL enabled);
    BOOL  (*surveySpmi)(VOID *ctx, PowerSpmiSurvey *out);
    BOOL  (*surveyGpios)(VOID *ctx, PowerGpioSurvey *out);
    BOOL  (*readGaugeWord)(VOID *ctx, UINT32 packIndex, UINT8 cmd, UINT16 *outWord);
    BOOL  (*readSc8541Reg)(VOID *ctx, UINT8 reg, UINT8 *outVal);
    BOOL  (*readSc8541Block)(VOID *ctx, UINT8 reg, UINT8 *dst, UINT32 len);
    INT32 (*readSc8541Int)(VOID *ctx);
    UINT64 (*nowContinuousUs)(VOID *ctx);
} PowerBatteryBusOps;

/* Lifecycle & control C ABI (12 exported symbols). */
BOOL        piano_power_init(VOID);
VOID        piano_power_reset(VOID);
VOID        piano_power_bind_ops(const PowerBatteryBusOps *ops);
DriverStage piano_power_stage(VOID);
BOOL        piano_power_poll(VOID);

BOOL   piano_power_get_battery(PowerBatteryAggregate *out);
BOOL   piano_power_get_safety(PowerSafetyState *out);
BOOL   piano_power_get_spmi_survey(PowerSpmiSurvey *out);
BOOL   piano_power_get_gpio_survey(PowerGpioSurvey *out);
BOOL   piano_power_get_telemetry(PowerSample *out);
BOOL   piano_power_set_charge_limit(UINT32 percent);
UINT32 piano_power_get_charge_limit(BOOL *outEnabled);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_POWER_BATTERY_DRIVER_H */
