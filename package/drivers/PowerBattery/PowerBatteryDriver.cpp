/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryDriver.cpp — L3 Phase 1 piano PowerBattery C ABI controller.
 *
 * Strictly read-only hardware monitoring (zero ADSP, zero charge-pump enable, zero SPMI
 * writes, zero gauge writes):
 *   - Stage 0 INERT  : returns TRUE immediately; zero bus/GPIO/SPMI/telemetry access.
 *   - Stage 1 SURVEY : read-only SPMI0 + TLMM GPIO survey only; bit-bang I2C stays off.
 *   - Stage 2 INIT   : survey + read-only bit-bang I2C poll + truthful PowerSample +
 *                      runtime charge-limit policy (50..100 % or 0 to disable cap).
 *   - Stage 3 ACTIVE : same as INIT; XNU service adds periodic timer polling.
 *
 * Zero heap allocation, zero static constructors (all state is zero-initialized .bss),
 * zero floating point, zero weak_import.
 */
#include "types.h"
#include "PowerBatteryDriver.h"
#include "Bq27z561Protocol.h"
#include "Sc8541Safety.h"
#include "time/ArchTimer.h"

namespace {

struct PowerControllerState {
    PowerBatteryAggregate battery;
    PowerSafetyState      safety;
    PowerSpmiSurvey       spmi;
    PowerGpioSurvey       gpios;
    PowerSample           telemetry;
    BOOL                  limitEnabled;
    UINT32                limitPct;
    BOOL                  hasSurvey;
    BOOL                  hasBattery;
    BOOL                  hasSafety;
    BOOL                  hasTelemetry;
};

/* Zero-initialized .bss state: gStage == 0 is DRV_STAGE_INERT. */
const PowerBatteryBusOps *gOps;
DriverStage               gStage;
PowerControllerState      gState;

VOID ZeroStruct(VOID *ptr, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(ptr);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

UINT64 NowContinuousUs(VOID)
{
    if (gOps != 0 && gOps->nowContinuousUs != 0) {
        return gOps->nowContinuousUs(gOps->ctx);
    }
    return archTimerNowUs();
}

VOID BuildTruthfulTelemetry(const PowerSpmiSurvey &spmi,
                            const PowerBatteryAggregate &batt,
                            PowerSample *out)
{
    ZeroStruct(out, sizeof(*out));
    out->sourceKnown = spmi.typecValid;
    out->online = (spmi.typecValid && spmi.sourceSeen) ? TRUE : FALSE;

    out->pack0Valid = batt.pack0Valid;
    if (batt.pack0Valid) {
        out->pack0Mv = (INT32)batt.packs[0].voltageMv;
        out->pack0Ma = batt.packs[0].currentMa;
    }
    out->pack1Valid = batt.pack1Valid;
    if (batt.pack1Valid) {
        out->pack1Mv = (INT32)batt.packs[1].voltageMv;
        out->pack1Ma = batt.packs[1].currentMa;
    }

    /* Phase 1 has no ADSP pmic_glink: never fabricate measured input or PD contract. */
    out->inputMeasured = FALSE;
    out->inputMv = 0u;
    out->inputMa = 0u;
    out->contractMv = 0u;
    out->contractMa = 0u;
}

VOID PublishTelemetry(VOID)
{
    BuildTruthfulTelemetry(gState.spmi, gState.battery, &gState.telemetry);
    gState.hasTelemetry = TRUE;
    telemetryPublishPower(&gState.telemetry, NowContinuousUs());
}

BOOL RunSurveys(VOID)
{
    BOOL spmiOk = FALSE;
    BOOL gpioOk = FALSE;

    if (gOps == 0) {
        return FALSE;
    }
    if (gOps->surveySpmi != 0) {
        PowerSpmiSurvey spmi = {};
        spmiOk = gOps->surveySpmi(gOps->ctx, &spmi);
        gState.spmi = spmi;
    }
    if (gOps->surveyGpios != 0) {
        PowerGpioSurvey gpios = {};
        gpioOk = gOps->surveyGpios(gOps->ctx, &gpios);
        gState.gpios = gpios;
    }
    gState.hasSurvey = (spmiOk || gpioOk) ? TRUE : FALSE;
    return gState.hasSurvey;
}

VOID ReevaluateSafety(const PowerSc8541State &sc)
{
    const BOOL prevHold = gState.safety.chargeLimitHold;
    PowerSafetyState next = {};

    powerbattery::evaluateSafety(gState.battery, sc,
                               gState.limitEnabled, gState.limitPct,
                               prevHold, &next);
    gState.safety = next;
    gState.hasSafety = TRUE;
}

BOOL ReadIntAsserted(VOID)
{
    if (gOps != 0 && gOps->readSc8541Int != 0) {
        const INT32 level = gOps->readSc8541Int(gOps->ctx);
        if (level >= 0) {
            const BOOL asserted = (level == 0) ? TRUE : FALSE;
            gState.gpios.sc8541IntLow = asserted;
            return asserted;
        }
    }
    return gState.gpios.sc8541IntLow;
}

BOOL DoActivePoll(BOOL refreshSpmi)
{
    if (gOps == 0 || gOps->readGaugeWord == 0) {
        return FALSE;
    }
    if (refreshSpmi && gOps->surveySpmi != 0) {
        PowerSpmiSurvey spmi = {};
        (VOID)gOps->surveySpmi(gOps->ctx, &spmi);
        gState.spmi = spmi;
        gState.hasSurvey = TRUE;
    }

    PowerPackReading packs[POWER_PACK_COUNT] = {};
    (VOID)powerbattery::readPack(gOps->readGaugeWord, gOps->ctx, 0u, &packs[0]);
    (VOID)powerbattery::readPack(gOps->readGaugeWord, gOps->ctx, 1u, &packs[1]);

    PowerBatteryAggregate agg = {};
    powerbattery::aggregatePacks(packs, &agg);
    gState.battery = agg;
    gState.hasBattery = TRUE;

    const BOOL intAsserted = ReadIntAsserted();
    PowerSc8541State sc = {};
    if (gOps->readSc8541Reg != 0) {
        (VOID)powerbattery::readSc8541Snapshot(gOps->readSc8541Reg,
                                             gOps->readSc8541Block,
                                             gOps->ctx,
                                             intAsserted,
                                             &sc);
    } else {
        sc.intAsserted = intAsserted;
    }

    ReevaluateSafety(sc);
    PublishTelemetry();
    return (agg.validPackCount >= 1u) ? TRUE : FALSE;
}

VOID LoadChargeLimitParam(VOID)
{
    const UINT32 paramPct = featureGetParam(FEATURE_PARAM_POWER_CHARGE_LIMIT);
    BOOL enabled = FALSE;
    UINT32 effPct = powerbattery::kChargeLimitMaxPct;

    if (powerbattery::validateChargeLimit(paramPct, &enabled, &effPct)) {
        gState.limitEnabled = enabled;
        gState.limitPct = effPct;
    } else {
        gState.limitEnabled = FALSE;
        gState.limitPct = powerbattery::kChargeLimitMaxPct;
    }
}

} /* namespace */

extern "C" BOOL power_battery_init(VOID)
{
    DriverStage stage;

    if (gOps != 0 && gOps->setBitI2cEnabled != 0) {
        gOps->setBitI2cEnabled(gOps->ctx, FALSE);
    }
    ZeroStruct(&gState, sizeof(gState));
    gStage = DRV_STAGE_INERT;

    stage = featureGetStage(FEATURE_SW_POWER);
    if (stage == DRV_STAGE_INERT) {
        return TRUE; /* stage 0: zero SPMI/GPIO/I2C/telemetry activity */
    }
    if (stage != DRV_STAGE_SURVEY && stage != DRV_STAGE_INIT &&
        stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    if (gOps == 0) {
        return FALSE;
    }

    LoadChargeLimitParam();
    gStage = stage;

    if (stage == DRV_STAGE_SURVEY) {
        BOOL surveyOk;
        PowerSc8541State sc = {};

        if (gOps->setBitI2cEnabled != 0) {
            gOps->setBitI2cEnabled(gOps->ctx, FALSE);
        }
        surveyOk = RunSurveys();
        sc.intAsserted = gState.gpios.sc8541IntLow;
        ReevaluateSafety(sc);
        PublishTelemetry();
        return surveyOk;
    }

    if (gOps->readGaugeWord == 0) {
        gStage = DRV_STAGE_INERT;
        return FALSE;
    }

    (VOID)RunSurveys();
    if (gOps->setBitI2cEnabled != 0) {
        gOps->setBitI2cEnabled(gOps->ctx, TRUE);
    }
    (VOID)DoActivePoll(FALSE);
    return TRUE;
}

extern "C" VOID power_battery_reset(VOID)
{
    if (gOps != 0 && gOps->setBitI2cEnabled != 0) {
        gOps->setBitI2cEnabled(gOps->ctx, FALSE);
    }
    ZeroStruct(&gState, sizeof(gState));
    gStage = DRV_STAGE_INERT;
    telemetryPublishPower(0, 0u);
}

extern "C" VOID power_battery_bind_ops(const PowerBatteryBusOps *ops)
{
    power_battery_reset();
    gOps = ops;
}

extern "C" DriverStage power_battery_stage(VOID)
{
    return gStage;
}

extern "C" BOOL power_battery_poll(VOID)
{
    if (gStage == DRV_STAGE_INERT) {
        return FALSE;
    }
    if (gStage == DRV_STAGE_SURVEY) {
        BOOL ok;
        PowerSc8541State sc = {};

        ok = RunSurveys();
        sc.intAsserted = gState.gpios.sc8541IntLow;
        ReevaluateSafety(sc);
        PublishTelemetry();
        return ok;
    }
    return DoActivePoll(TRUE);
}

extern "C" BOOL power_battery_get_battery(PowerBatteryAggregate *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (!gState.hasBattery) {
        ZeroStruct(out, sizeof(*out));
        return FALSE;
    }
    *out = gState.battery;
    return TRUE;
}

extern "C" BOOL power_battery_get_safety(PowerSafetyState *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (!gState.hasSafety) {
        ZeroStruct(out, sizeof(*out));
        return FALSE;
    }
    *out = gState.safety;
    return TRUE;
}

extern "C" BOOL power_battery_get_spmi_survey(PowerSpmiSurvey *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (!gState.hasSurvey) {
        ZeroStruct(out, sizeof(*out));
        return FALSE;
    }
    *out = gState.spmi;
    return TRUE;
}

extern "C" BOOL power_battery_get_gpio_survey(PowerGpioSurvey *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (!gState.hasSurvey) {
        ZeroStruct(out, sizeof(*out));
        return FALSE;
    }
    *out = gState.gpios;
    return TRUE;
}

extern "C" BOOL power_battery_get_telemetry(PowerSample *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (!gState.hasTelemetry) {
        ZeroStruct(out, sizeof(*out));
        return FALSE;
    }
    *out = gState.telemetry;
    return TRUE;
}

extern "C" BOOL power_battery_set_charge_limit(UINT32 percent)
{
    BOOL enabled = FALSE;
    UINT32 effPct = powerbattery::kChargeLimitMaxPct;

    if (gStage != DRV_STAGE_INIT && gStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    if (!powerbattery::validateChargeLimit(percent, &enabled, &effPct)) {
        return FALSE;
    }
    gState.limitEnabled = enabled;
    gState.limitPct = effPct;
    ReevaluateSafety(gState.safety.sc8541);
    return TRUE;
}

extern "C" UINT32 power_battery_get_charge_limit(BOOL *outEnabled)
{
    if (outEnabled != 0) {
        *outEnabled = gState.limitEnabled;
    }
    return gState.limitEnabled ? gState.limitPct : powerbattery::kChargeLimitMaxPct;
}
