/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalDriver.h — L3 piano thermal driver C ABI (SM8750, stage ladder 0..3).
 *
 * C11-clean, types.h widths only, zero libc/STL. Hardware access (4x TSENS v2 read-only,
 * PMK8550 ADC5-Gen3 SDAM PPID 0x090, CPUCP SCMI PERF 0x13) is injected through
 * ThermalOps; there are no weak_import declarations.
 *
 * Stage semantics (FeatureSwitches.def: FEATURE_SW_THERMAL = "piano-thermal"):
 *   0 INERT  : init does nothing at all (zero TSENS/SPMI/SCMI callbacks);
 *   1 SURVEY : strictly read-only survey (TSENS TM/SROT, ADC SDAM header/status, SCMI
 *              status word) + truthful telemetryPublishThermal(). Zero SPMI writes,
 *              zero SCMI shmem writes, zero doorbells;
 *   2 INIT   : survey + enable ADC conversions ONLY if EE0 owns PPID 0x090 (else
 *              read-only fallback without faulting) + SCMI OPP discovery
 *              (DESCRIBE_LEVELS only, zero LEVEL_SET throttling) + initial poll and
 *              GPU ceiling computation;
 *   3 ACTIVE : init + stepped hysteresis pressure ladder + SCMI LEVEL_SET throttling +
 *              runtime profile override via CROSS_PFN_THERMAL_PROFILE.
 */
#pragma once
#ifndef PIANO_THERMAL_DRIVER_H
#define PIANO_THERMAL_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "HidSensorContract.h"
#include "PowerTelemetryContract.h"
#include "Board/PowerMap.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* IORegistry property keys published by PianoThermalService (OSNumber, 32 bits).
 * CROSS_PROP_THERMAL_STATE ("thermal-state") and CROSS_PFN_THERMAL_PROFILE
 * ("piano-thermal-profile") come from CrossDriverContract.h. */
#define PIANO_PROP_THERMAL_PROFILE      "piano-thermal-profile"
#define PIANO_PROP_THERMAL_GPU_CEILING  "piano-thermal-gpu-ceiling-khz"
#define PIANO_PROP_THERMAL_POLL_MS      "piano-thermal-poll-ms"
#define PIANO_PROP_THERMAL_VALID_MASK   "piano-thermal-valid-mask"
#define PIANO_PROP_THERMAL_TEMP_EACC    "piano-thermal-temp-eacc-mc"
#define PIANO_PROP_THERMAL_TEMP_PACC    "piano-thermal-temp-pacc-mc"
#define PIANO_PROP_THERMAL_TEMP_GPU     "piano-thermal-temp-gpu-mc"
#define PIANO_PROP_THERMAL_TEMP_BATT    "piano-thermal-temp-batt-mc"

#define PIANO_THERMAL_CPU_DOMAINS       ((UINT32)2u)
#define PIANO_THERMAL_MAX_OPP_LEVELS    ((UINT32)32u)

#define PIANO_THERMAL_VALID_EACC        BIT(0)
#define PIANO_THERMAL_VALID_PACC        BIT(1)
#define PIANO_THERMAL_VALID_GPU         BIT(2)
#define PIANO_THERMAL_VALID_BATT        BIT(3)

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ThermalPressure {
    THERMAL_PRESSURE_NORMAL   = 0,
    THERMAL_PRESSURE_MODERATE = 1,
    THERMAL_PRESSURE_HEAVY    = 2,
    THERMAL_PRESSURE_CRITICAL = 3,
} ThermalPressure;

typedef enum ThermalProfile {
    THERMAL_PROFILE_BALANCED    = 0,
    THERMAL_PROFILE_POWER_SAVER = 1,
    THERMAL_PROFILE_PERFORMANCE = 2,
} ThermalProfile;

typedef struct ThermalSnapshot {
    DriverStage     stage;
    ThermalPressure pressure;
    ThermalProfile  profile;
    UINT32          pollPeriodMs;

    BOOL            hasEacc;
    INT32           eaccMc;
    BOOL            hasPacc;
    INT32           paccMc;
    BOOL            hasGpu;
    INT32           gpuMc;
    BOOL            hasBatt;
    INT32           battMc;
    BOOL            hasXo;
    INT32           xoMc;

    UINT32          adcValidMask;
    INT32           adcMc[BOARD_ADC_CORE_THERM_COUNT];

    UINT32          gpuCeilingKhz;
    UINT32          cpuLevelCount[PIANO_THERMAL_CPU_DOMAINS];
    BOOL            cpuLevelApplied[PIANO_THERMAL_CPU_DOMAINS];
    UINT32          cpuTargetLevel[PIANO_THERMAL_CPU_DOMAINS];

    BOOL            adcSurveyed;
    BOOL            adcWritable;
    BOOL            scmiReady;
    UINT32          tsensBusErrors;
    UINT32          tsensStaleSensors;
    UINT64          lastPollUs;
} ThermalSnapshot;

/* Injected hardware callbacks (zero IOKit, zero weak_import).
 * readTsensStatus is required in stages >= 1; all other callbacks are optional so
 * degraded platforms (missing SPMI/ADC5 or SCMI/CPUCP) remain safely observable. */
typedef struct ThermalOps {
    VOID *ctx;
    BOOL (*readTsensStatus)(VOID *ctx, UINT32 ctrl, UINT32 sensor, UINT32 *outRaw);
    BOOL (*readTsensSrot)(VOID *ctx, UINT32 ctrl, UINT32 *outVersion, UINT32 *outCtrl);
    BOOL (*surveyAdc)(VOID *ctx, BOOL *outSdamValid, BOOL *outEe0Owned);
    BOOL (*convertAdc)(VOID *ctx, UINT32 channelIndex, INT32 *outMilliC);
    BOOL (*surveyScmi)(VOID *ctx, BOOL *outChannelFree);
    BOOL (*describeLevels)(VOID *ctx, UINT32 domain, UINT32 *outLevels,
                           UINT32 maxLevels, UINT32 *outCount);
    BOOL (*setLevel)(VOID *ctx, UINT32 domain, UINT32 level);
    UINT64 (*nowUs)(VOID *ctx);
} ThermalOps;

/* Init / reset / bind.
 * piano_thermal_init(): always TRUE in stage 0 (zero ops calls); FALSE in stages >= 1
 * if readTsensStatus is missing or stage is invalid. Graceful degradation applies to
 * optional ADC5/SCMI subsystems. */
BOOL piano_thermal_init(VOID);
/* Clears all runtime state and returns to INERT (and clears thermal telemetry if active).
 * The bound ops pointer is preserved. */
VOID piano_thermal_reset(VOID);
/* Binds the ops table (may be NULL) and resets driver state to INERT. */
VOID piano_thermal_bind_ops(const ThermalOps *ops);
DriverStage piano_thermal_stage(VOID);

/* Executes one thermal poll at continuous sleep-safe timestamp `nowContinuousUs`
 * (stages 1..3 only; FALSE in stage 0). Publishes truthful telemetry on every poll. */
BOOL piano_thermal_poll(UINT64 nowContinuousUs);

ThermalPressure piano_thermal_pressure(VOID);
ThermalProfile piano_thermal_profile(VOID);
/* Overrides thermal profile (stage 3 only; FALSE otherwise or on invalid enum). Recomputes
 * GPU ceiling and applies CPU SCMI level caps immediately. */
BOOL piano_thermal_set_profile(ThermalProfile profile);
UINT32 piano_thermal_gpu_ceiling_khz(VOID);
UINT32 piano_thermal_poll_period_ms(VOID);
/* Copies the current driver snapshot into *out. Returns FALSE when out == NULL. */
BOOL piano_thermal_snapshot(ThermalSnapshot *out);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_THERMAL_DRIVER_H */
