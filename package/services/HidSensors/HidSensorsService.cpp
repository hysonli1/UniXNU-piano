/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HidSensorsService.cpp — portable C++20 core of the L4 HID sensor service.
 *
 * Pure L2.5 consumer: the only external data source is telemetryReadSnapshot() from
 * PowerTelemetryContract.h, and freshness/scaling use the inline contract helpers
 * hidSensorReadFresh() / hidSensorFixed16_16() from HidSensorContract.h.  There is no
 * IOKit, no driver include, no MMIO and no heap allocation in this translation unit.
 *
 * All runtime state is a single zero-initialised .bss object (no static constructor).
 * The exported descriptor table is constant-initialised read-only data.
 */
#include "types.h"
#include "HidSensorsService.h"
#include "PowerTelemetryContract.h"

namespace {

constexpr UINT64 kDefaultMaxAgeUs = PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US;
constexpr UINT32 kSensorCount = (UINT32)HID_SENSOR_SENSOR_COUNT;

/* Zero-initialised .bss runtime state.  `maxAgeUs` is only consulted when
 * `maxAgeConfigured` is TRUE; the default lives in kDefaultMaxAgeUs. */
struct CoreState {
    DriverStage     stage;
    UINT32          activeMask;
    UINT64          maxAgeUs;
    BOOL            maxAgeConfigured;
    HidSensorSurvey survey;
    HidReading      readings[kSensorCount];
};

CoreState gCore;

inline BOOL IsTrue(BOOL value)
{
    return (value != (BOOL)0) ? (BOOL)1 : (BOOL)0;
}

UINT64 EffectiveMaxAgeUs(VOID)
{
    return (gCore.maxAgeConfigured != (BOOL)0) ? gCore.maxAgeUs : kDefaultMaxAgeUs;
}

VOID ClearSurvey(VOID)
{
    UINT32 i;

    gCore.survey.snapshotReadable = (BOOL)0;
    gCore.survey.identityValid = (BOOL)0;
    for (i = 0u; i < PIANO_HIDSENSORS_SURVEY_ID_MAX; ++i) {
        gCore.survey.board[i] = 0;
        gCore.survey.soc[i] = 0;
    }
    gCore.survey.cpuCount = 0u;
    gCore.survey.channelMask = 0u;
    gCore.survey.sampleContinuousUs = 0u;
}

VOID ClearReadings(VOID)
{
    UINT32 i;

    gCore.activeMask = 0u;
    for (i = 0u; i < kSensorCount; ++i) {
        gCore.readings[i].valid = (BOOL)0;
        gCore.readings[i].fixed16_16 = 0;
    }
}

/* Bounded NUL-terminated copy into a PIANO_HIDSENSORS_SURVEY_ID_MAX buffer. */
VOID CopyBoundedId(CHAR8 *dst, const CHAR8 *src)
{
    UINT32 i = 0u;

    if (src != 0) {
        while ((i + 1u) < PIANO_HIDSENSORS_SURVEY_ID_MAX && src[i] != 0) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = 0;
}

/* Channel availability (presence, not freshness) of the six sensors in one snapshot. */
UINT32 ChannelMaskFromSnapshot(const TelemetrySnapshot &snap)
{
    UINT32 mask = 0u;
    const BOOL anyPack = (IsTrue(snap.power.pack0Valid) != (BOOL)0 ||
                          IsTrue(snap.power.pack1Valid) != (BOOL)0) ? (BOOL)1 : (BOOL)0;

    if (IsTrue(snap.hasEaccTemp) != (BOOL)0) {
        mask |= (1u << PIANO_HIDSENSORS_INDEX_EACC_TEMP);
    }
    if (IsTrue(snap.hasPaccTemp) != (BOOL)0) {
        mask |= (1u << PIANO_HIDSENSORS_INDEX_PACC_TEMP);
    }
    if (IsTrue(snap.hasGpuTemp) != (BOOL)0) {
        mask |= (1u << PIANO_HIDSENSORS_INDEX_GPU_TEMP);
    }
    if (IsTrue(snap.hasBattTemp) != (BOOL)0) {
        mask |= (1u << PIANO_HIDSENSORS_INDEX_BATT_TEMP);
    }
    if (anyPack != (BOOL)0) {
        mask |= (1u << PIANO_HIDSENSORS_INDEX_BATT_CURRENT);
        mask |= (1u << PIANO_HIDSENSORS_INDEX_BATT_VOLTAGE);
    }
    return mask;
}

VOID SurveyFromSnapshot(const TelemetrySnapshot &snap)
{
    HidSensorSurvey &s = gCore.survey;

    s.snapshotReadable = (BOOL)1;
    s.identityValid = IsTrue(snap.identityValid);
    CopyBoundedId(s.board, snap.board);
    CopyBoundedId(s.soc, snap.soc);
    s.cpuCount = snap.cpuCount;
    s.channelMask = ChannelMaskFromSnapshot(snap);
    s.sampleContinuousUs = snap.updatedContinuousUs;
}

/* Map one snapshot field group to (raw valid, scaled numerator, divisor) for sensor index.
 * The contract converts scaled/divisor to 16.16 fixed point. */
VOID ComputeRawSensor(const TelemetrySnapshot &snap, UINT32 index, BOOL *rawValid,
                      INT64 *scaledVal, INT64 *divisor)
{
    const BOOL pack0 = IsTrue(snap.power.pack0Valid);
    const BOOL pack1 = IsTrue(snap.power.pack1Valid);

    *rawValid = (BOOL)0;
    *scaledVal = 0;
    *divisor = 1000;

    switch (index) {
    case PIANO_HIDSENSORS_INDEX_EACC_TEMP:
        *rawValid = IsTrue(snap.hasEaccTemp);
        *scaledVal = (INT64)snap.tempEaccMc;
        break;
    case PIANO_HIDSENSORS_INDEX_PACC_TEMP:
        *rawValid = IsTrue(snap.hasPaccTemp);
        *scaledVal = (INT64)snap.tempPaccMc;
        break;
    case PIANO_HIDSENSORS_INDEX_GPU_TEMP:
        *rawValid = IsTrue(snap.hasGpuTemp);
        *scaledVal = (INT64)snap.tempGpuMc;
        break;
    case PIANO_HIDSENSORS_INDEX_BATT_TEMP:
        *rawValid = IsTrue(snap.hasBattTemp);
        *scaledVal = (INT64)snap.tempBattMc;
        break;
    case PIANO_HIDSENSORS_INDEX_BATT_CURRENT:
        *divisor = 1000;
        if (pack0 != (BOOL)0 && pack1 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack0Ma + (INT64)snap.power.pack1Ma;
        } else if (pack0 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack0Ma;
        } else if (pack1 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack1Ma;
        }
        break;
    case PIANO_HIDSENSORS_INDEX_BATT_VOLTAGE:
        /* Average of the valid packs in millivolts, then /1000 -> volts: sum / (n*1000). */
        if (pack0 != (BOOL)0 && pack1 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack0Mv + (INT64)snap.power.pack1Mv;
            *divisor = 2000;
        } else if (pack0 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack0Mv;
            *divisor = 1000;
        } else if (pack1 != (BOOL)0) {
            *rawValid = (BOOL)1;
            *scaledVal = (INT64)snap.power.pack1Mv;
            *divisor = 1000;
        }
        break;
    default:
        break;
    }
}

/* Recompute all six readings for one snapshot at nowUs and replace activeMask. */
VOID EvaluateSnapshot(const TelemetrySnapshot &snap, UINT64 nowUs)
{
    const UINT64 maxAgeUs = EffectiveMaxAgeUs();
    UINT32 mask = 0u;
    UINT32 i;

    for (i = 0u; i < kSensorCount; ++i) {
        BOOL rawValid = (BOOL)0;
        INT64 scaledVal = 0;
        INT64 divisor = 1000;

        ComputeRawSensor(snap, i, &rawValid, &scaledVal, &divisor);
        hidSensorReadFresh(rawValid, scaledVal, divisor, snap.updatedContinuousUs,
                           nowUs, maxAgeUs, &gCore.readings[i]);
        if (gCore.readings[i].valid != (BOOL)0) {
            mask |= (1u << i);
        }
    }
    gCore.activeMask = mask;
    SurveyFromSnapshot(snap);
}

} /* namespace */

/* Constant-initialised read-only descriptor table (exported C symbol; no static ctor). */
extern "C" const HidSensorDescriptor piano_hidsensors_descriptor[HID_SENSOR_SENSOR_COUNT] = {
    { HID_SENSOR_NAME_EACC_TEMP,    HID_SENSOR_USAGE_PAGE_TEMP,  HID_SENSOR_USAGE_TEMP },
    { HID_SENSOR_NAME_PACC_TEMP,    HID_SENSOR_USAGE_PAGE_TEMP,  HID_SENSOR_USAGE_TEMP },
    { HID_SENSOR_NAME_GPU_TEMP,     HID_SENSOR_USAGE_PAGE_TEMP,  HID_SENSOR_USAGE_TEMP },
    { HID_SENSOR_NAME_BATT_TEMP,    HID_SENSOR_USAGE_PAGE_TEMP,  HID_SENSOR_USAGE_TEMP },
    { HID_SENSOR_NAME_BATT_CURRENT, HID_SENSOR_USAGE_PAGE_POWER, HID_SENSOR_USAGE_CURRENT },
    { HID_SENSOR_NAME_BATT_VOLTAGE, HID_SENSOR_USAGE_PAGE_POWER, HID_SENSOR_USAGE_VOLTAGE },
};

extern "C" BOOL piano_hidsensors_init(VOID)
{
    DriverStage stage;
    TelemetrySnapshot snap;

    gCore.stage = DRV_STAGE_INERT;
    ClearReadings();
    ClearSurvey();

    stage = featureGetStage(FEATURE_SW_HIDSENSOR);
    if (stage == DRV_STAGE_INERT) {
        return TRUE; /* zero telemetry snapshot reads at stage 0 */
    }
    if (stage != DRV_STAGE_SURVEY && stage != DRV_STAGE_INIT &&
        stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }

    gCore.stage = stage;

    /* Stages 1..3: exactly one read-only survey snapshot.  Live data is only advertised
     * by refresh()/read() at stage ACTIVE. */
    if (telemetryReadSnapshot(&snap) != FALSE) {
        SurveyFromSnapshot(snap);
    }
    return TRUE;
}

extern "C" VOID piano_hidsensors_reset(VOID)
{
    gCore.stage = DRV_STAGE_INERT;
    ClearReadings();
    ClearSurvey();
    gCore.maxAgeUs = kDefaultMaxAgeUs;
    gCore.maxAgeConfigured = (BOOL)0;
}

extern "C" DriverStage piano_hidsensors_stage(VOID)
{
    return gCore.stage;
}

extern "C" const HidSensorDescriptor *piano_hidsensors_descriptors(VOID)
{
    if (gCore.stage == DRV_STAGE_INIT || gCore.stage == DRV_STAGE_ACTIVE) {
        return piano_hidsensors_descriptor;
    }
    return 0;
}

extern "C" const HidSensorSurvey *piano_hidsensors_survey(VOID)
{
    return &gCore.survey;
}

extern "C" BOOL piano_hidsensors_refresh(UINT64 nowUs)
{
    TelemetrySnapshot snap;

    if (gCore.stage != DRV_STAGE_ACTIVE) {
        return FALSE; /* live reads are gated until ACTIVE */
    }
    if (telemetryReadSnapshot(&snap) == FALSE) {
        ClearReadings(); /* unstable snapshot: withdraw everything */
        gCore.survey.snapshotReadable = (BOOL)0; /* the most recent read failed */
        return FALSE;
    }
    EvaluateSnapshot(snap, nowUs);
    return TRUE;
}

extern "C" BOOL piano_hidsensors_read(UINT32 index, UINT64 nowUs, HidReading *out)
{
    if (out != 0) {
        out->valid = (BOOL)0;
        out->fixed16_16 = 0;
    }
    if (out == 0 || index >= kSensorCount) {
        return FALSE;
    }
    if (gCore.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    /* Refresh at the caller's timestamp so activeMask always agrees with the returned
     * reading and stale/backwards samples clear their bits immediately. */
    if (piano_hidsensors_refresh(nowUs) == FALSE) {
        return FALSE;
    }
    *out = gCore.readings[index];
    return (out->valid != (BOOL)0) ? TRUE : FALSE;
}

extern "C" BOOL piano_hidsensors_last_reading(UINT32 index, HidReading *out)
{
    if (out == 0 || index >= kSensorCount) {
        if (out != 0) {
            out->valid = (BOOL)0;
            out->fixed16_16 = 0;
        }
        return FALSE;
    }
    *out = gCore.readings[index];
    return (out->valid != (BOOL)0) ? TRUE : FALSE;
}

extern "C" UINT32 piano_hidsensors_active_mask(VOID)
{
    return gCore.activeMask;
}

extern "C" VOID piano_hidsensors_set_max_age_us(UINT64 maxAgeUs)
{
    gCore.maxAgeUs = maxAgeUs;
    gCore.maxAgeConfigured = (BOOL)1;
}

extern "C" UINT64 piano_hidsensors_max_age_us(VOID)
{
    return EffectiveMaxAgeUs();
}
