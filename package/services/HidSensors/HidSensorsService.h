/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HidSensorsService.h — L4 HID sensor service C ABI (piano, pure L2.5 telemetry consumer).
 *
 * Six Apple Silicon HID sensors are derived from the L2.5 telemetry snapshot only; this
 * module never touches MMIO, drivers, or sibling services:
 *
 *   0  eACC MTR Temp Sensor0  0xFF00 / 5   tempEaccMc / 1000 -> degrees C  (16.16)
 *   1  pACC MTR Temp Sensor0  0xFF00 / 5   tempPaccMc / 1000 -> degrees C  (16.16)
 *   2  GPU MTR Temp Sensor0   0xFF00 / 5   tempGpuMc  / 1000 -> degrees C  (16.16)
 *   3  gas gauge battery      0xFF00 / 5   tempBattMc / 1000 -> degrees C  (16.16)
 *   4  Battery Current        0xFF08 / 2   sum(valid pack*Ma) / 1000 -> A (16.16)
 *   5  Battery Voltage        0xFF08 / 3   avg(valid pack*Mv) / 1000 -> V (16.16)
 *
 * Stage ladder (FeatureSwitches.def: FEATURE_SW_HIDSENSOR = "piano-hidsensor"):
 *   0 INERT  : init is a no-op; zero telemetryReadSnapshot() calls; survey zeroed.
 *   1 SURVEY : one telemetryReadSnapshot() at init fills the survey metadata (identity,
 *              channel availability, sample timestamp); activeMask stays 0.
 *   2 INIT   : survey + the static descriptor table becomes visible
 *              (piano_hidsensors_descriptors() != NULL); reads stay gated.
 *   3 ACTIVE : piano_hidsensors_refresh()/piano_hidsensors_read() serve live readings and
 *              maintain activeMask.  Every failed/missing/stale/backwards check clears the
 *              affected bit and returns { valid = FALSE, fixed16_16 = 0 }.
 *
 * Truthfulness comes from the contract helpers hidSensorReadFresh() and
 * hidSensorFixed16_16(): the default maximum age is 10 s of the continuous clock
 * (PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US, configurable with piano_hidsensors_set_max_age_us).
 * A reading that is no longer fresh is withdrawn — never repeated and never replaced with
 * a fabricated zero.
 *
 * Zero heap, zero floating point, zero static constructors, C11/C++20 compatible.
 */
#pragma once
#ifndef PIANO_SERVICES_HID_SENSORS_SERVICE_H
#define PIANO_SERVICES_HID_SENSORS_SERVICE_H

#include "types.h"
#include "BootArgsContract.h"
#include "HidSensorContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* IOKit personality match (registered by L4 Bootstrap; this module never edits it). */
#define PIANO_HIDSENSORS_COMPATIBLE           "xiaomi,piano-hidsensors"

/* Default freshness window in microseconds of the continuous clock. */
#define PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US   ((UINT64)10000000u)

/* Fixed-width survey identity buffers (same width as TELEMETRY_ID_MAX). */
#define PIANO_HIDSENSORS_SURVEY_ID_MAX        ((UINT32)16u)

/* Sensor indexes (bit positions in activeMask / survey.channelMask). */
#define PIANO_HIDSENSORS_INDEX_EACC_TEMP      ((UINT32)0u)
#define PIANO_HIDSENSORS_INDEX_PACC_TEMP      ((UINT32)1u)
#define PIANO_HIDSENSORS_INDEX_GPU_TEMP       ((UINT32)2u)
#define PIANO_HIDSENSORS_INDEX_BATT_TEMP      ((UINT32)3u)
#define PIANO_HIDSENSORS_INDEX_BATT_CURRENT   ((UINT32)4u)
#define PIANO_HIDSENSORS_INDEX_BATT_VOLTAGE   ((UINT32)5u)
#define PIANO_HIDSENSORS_ACTIVE_MASK_ALL      ((UINT32)((1u << 6) - 1u))

/* IORegistry property keys published by PianoHidSensorsService.
 *
 *   SensorCount / ActiveSensorMask / PrimaryUsagePage / PrimaryUsage : OSNumber (32 bits)
 *   SurveySnapshotReadable / SurveyChannelMask                       : OSNumber (32 bits)
 *   HidSensor<index>Name        : OSString  (descriptor, from stage INIT)
 *   HidSensor<index>UsagePage   : OSNumber  (descriptor, from stage INIT)
 *   HidSensor<index>Usage       : OSNumber  (descriptor, from stage INIT)
 *   HidSensor<index>Value       : OSNumber  (16.16, ONLY while fresh and valid; signed
 *                                 bit pattern in 32 bits) or the OSString "absent" once the
 *                                 reading is stale/invalid.  mock_xnu's IORegistryEntry has
 *                                 no removeProperty(), so absence is an explicit typed
 *                                 marker rather than a deleted key; ActiveSensorMask is the
 *                                 authoritative validity mask.
 */
#define PIANO_HIDSENSORS_PROP_SENSOR_COUNT        "SensorCount"
#define PIANO_HIDSENSORS_PROP_ACTIVE_MASK         "ActiveSensorMask"
#define PIANO_HIDSENSORS_PROP_PRIMARY_USAGE_PAGE  "PrimaryUsagePage"
#define PIANO_HIDSENSORS_PROP_PRIMARY_USAGE       "PrimaryUsage"
#define PIANO_HIDSENSORS_PROP_SURVEY_READABLE     "SurveySnapshotReadable"
#define PIANO_HIDSENSORS_PROP_SURVEY_CHANNEL_MASK "SurveyChannelMask"
#define PIANO_HIDSENSORS_PROP_SENSOR_PREFIX       "HidSensor"
#define PIANO_HIDSENSORS_PROP_NAME_SUFFIX         "Name"
#define PIANO_HIDSENSORS_PROP_USAGE_PAGE_SUFFIX   "UsagePage"
#define PIANO_HIDSENSORS_PROP_USAGE_SUFFIX        "Usage"
#define PIANO_HIDSENSORS_PROP_VALUE_SUFFIX        "Value"
#define PIANO_HIDSENSORS_PROP_ABSENT              "absent"

#ifdef __cplusplus
extern "C" {
#endif

/* One static Apple Silicon HID sensor descriptor (usage page / usage / product name). */
typedef struct HidSensorDescriptor {
    const CHAR8 *name;
    UINT32       usagePage;
    UINT32       usage;
} HidSensorDescriptor;

/* Survey/summary metadata read from a telemetry snapshot (stage 1+; never active data).
 *   snapshotReadable  : the most recent telemetryReadSnapshot() returned TRUE
 *   identityValid     : snapshot.identityValid (board + soc non-empty)
 *   board/soc         : bounded NUL-terminated identity strings
 *   cpuCount          : snapshot.cpuCount
 *   channelMask       : six-bit availability mask of channels present in the snapshot
 *                       (has* == TRUE, or at least one valid battery pack for 4/5);
 *                       it does NOT assert freshness — activeMask does that
 *   sampleContinuousUs: snapshot.updatedContinuousUs of the surveyed snapshot
 */
typedef struct HidSensorSurvey {
    BOOL   snapshotReadable;
    BOOL   identityValid;
    CHAR8  board[PIANO_HIDSENSORS_SURVEY_ID_MAX];
    CHAR8  soc[PIANO_HIDSENSORS_SURVEY_ID_MAX];
    UINT32 cpuCount;
    UINT32 channelMask;
    UINT64 sampleContinuousUs;
} HidSensorSurvey;

/* Static six-entry descriptor table (always linkable; use piano_hidsensors_descriptors()
 * to observe the stage >= INIT exposure rule). */
extern const HidSensorDescriptor piano_hidsensors_descriptor[HID_SENSOR_SENSOR_COUNT];

/* Stage-aware initialisation.  Reads featureGetStage(FEATURE_SW_HIDSENSOR) and clears the
 * previous runtime state first.  A previously configured max age is preserved.
 *   stage 0 -> TRUE, zero telemetry reads
 *   stage 1 -> TRUE, one telemetryReadSnapshot() for survey metadata, activeMask = 0
 *   stage 2 -> as stage 1; descriptor table exposed, reads gated
 *   stage 3 -> as stage 1; live state begins empty until refresh()/read()
 */
BOOL piano_hidsensors_init(VOID);

/* Restore INERT stage, empty survey/readings/mask and the default 10 s max age. */
VOID piano_hidsensors_reset(VOID);

/* Current stage (DRV_STAGE_INERT until a successful init). */
DriverStage piano_hidsensors_stage(VOID);

/* Descriptor table at stage INIT or ACTIVE; NULL at INERT/SURVEY. */
const HidSensorDescriptor *piano_hidsensors_descriptors(VOID);

/* Survey metadata from the most recent snapshot read: snapshotReadable records whether
 * that read succeeded; the other fields retain the last successful snapshot (zeroed at
 * INERT).  Never NULL. */
const HidSensorSurvey *piano_hidsensors_survey(VOID);
/* ACTIVE only: read one telemetry snapshot, evaluate all six sensors against nowUs and
 * replace activeMask/readings atomically with the result.  Returns TRUE when a stable
 * snapshot was read (even if every channel was stale/missing); FALSE at stage < ACTIVE,
 * or when telemetryReadSnapshot() failed (activeMask/readings are cleared and
 * survey.snapshotReadable becomes FALSE then).
 */
BOOL piano_hidsensors_refresh(UINT64 nowUs);

/* ACTIVE only: refresh at nowUs, then return sensor index's reading.  On any failure
 * (non-ACTIVE stage, invalid index, NULL out, unstable snapshot, missing channel,
 * backwards timestamp, stale sample) *out is { valid = FALSE, fixed16_16 = 0 } and the
 * affected activeMask bits are cleared.  Returns TRUE only for a fresh valid reading.
 */
BOOL piano_hidsensors_read(UINT32 index, UINT64 nowUs, HidReading *out);


/* Reading computed by the most recent successful refresh()/read() for sensor index.  This
 * never touches the telemetry slot; it is consistent with activeMask and returns FALSE
 * (and a zeroed *out) when that sensor was not fresh and valid. */
BOOL piano_hidsensors_last_reading(UINT32 index, HidReading *out);
/* Bitmask of sensors that are fresh and valid as of the last refresh/read (0 before
 * ACTIVE, and 0 after a failed/stale refresh). */
UINT32 piano_hidsensors_active_mask(VOID);

/* Configure the continuous-clock freshness window (default 10,000,000 us).  A value of 0
 * accepts only an exact sample timestamp.  Takes effect on the next refresh/read; reset
 * restores the default. */
VOID piano_hidsensors_set_max_age_us(UINT64 maxAgeUs);

/* Currently effective freshness window in microseconds. */
UINT64 piano_hidsensors_max_age_us(VOID);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_SERVICES_HID_SENSORS_SERVICE_H */
