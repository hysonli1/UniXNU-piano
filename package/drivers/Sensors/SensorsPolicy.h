/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsPolicy.h — integer-only policies for the ADSP SSC sensor hub client.
 *
 *   - DSP safety governor: charger-first admission (chargerPdState == ADSP_CHARGER_PD_UP
 *     or the explicit allowWithoutCharger policy flag), token bucket, exponential
 *     backoff, and a BOOT-LATCHED SINGLE-STRIKE shutdown. ANY observation whose
 *     adspHealthIsUsable() is FALSE (fatal, fatalReports, crash reason, DSP down,
 *     contract mismatch) or any charger/link generation jump latches SG_OFF for the
 *     rest of the boot. Only sensors_reset() (which re-inits the driver/governor)
 *     clears the latch.
 *   - Ambient-light curve (lux -> permille, 0 lux is valid darkness), fixed-point
 *     smoothing (up 1000 ms, down 4000 ms), 30 permille hysteresis, 10 permille
 *     minimum publish step and a 250 ms publish cadence.
 *   - Four-edge accelerometer orientation with integer fixed-point axis maps, a
 *     250 ms dwell, flat/face-up/face-down keep the previous edge, plus the display
 *     rotation with settle/min-interval and keyboard-cover/hall normal-landscape lock.
 *
 * Freestanding C/C++ (types.h widths only), zero heap, zero floating point.
 */
#pragma once
#ifndef SENSORS_POLICY_H
#define SENSORS_POLICY_H

#include "types.h"
#include "AdspContract.h"
#include "SensorsHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =====================================================================================
 * DSP safety governor
 * ===================================================================================== */
enum {
    SNS_GUARD_WAIT = 0,
    SNS_GUARD_RUN = 1,
    SNS_GUARD_BACKOFF = 2,
    SNS_GUARD_OFF = 3,
};

enum {
    SNS_GUARD_REASON_NONE = 0,
    SNS_GUARD_REASON_FATAL = 1,
    SNS_GUARD_REASON_CRASH = 2,
    SNS_GUARD_REASON_CHARGER = 3,
    SNS_GUARD_REASON_GENERATION = 4,
    SNS_GUARD_REASON_LINK = 5,
    SNS_GUARD_REASON_FILES = 6,
    SNS_GUARD_REASON_DISABLED = 7,
};

typedef struct SnsGovernorConfig {
    UINT32 settleMs;            /* charger PD up this long before the first action */
    UINT32 backoffFirstMs;
    UINT32 backoffMaxMs;
    UINT32 bucket;              /* tokens available at once */
    UINT32 refillPerSec;
    BOOL   allowWithoutCharger; /* explicit policy flag: admit without charger state */
} SnsGovernorConfig;

typedef struct SnsGovernor {
    SnsGovernorConfig cfg;
    INT32  state;
    INT32  reason;
    BOOL   latched;             /* boot-latched OFF: only sensors_reset() clears it */
    BOOL   baselineSet;
    UINT32 chargerGen0;
    UINT32 linkGen0;
    BOOL   upSeen;
    UINT64 upSince;
    BOOL   started;
    UINT64 backoffUntil;
    UINT32 backoffMs;
    UINT32 tokensMilli;
    UINT64 refillAt;
    UINT32 requests;
    UINT32 refused;
    UINT32 failures;
} SnsGovernor;

VOID snsGovernorDefaults(SnsGovernorConfig *cfg);
VOID snsGovernorInit(SnsGovernor *g, const SnsGovernorConfig *cfg);
/* One health observation; returns the resulting SNS_GUARD_* state. Latches OFF on any
 * unusable snapshot or on a charger/link generation change. */
INT32 snsGovernorObserve(SnsGovernor *g, const AdspHealthSnapshot *health, UINT64 nowMs);
/* Takes one token when RUN; 0 otherwise (or when the bucket is empty). */
BOOL snsGovernorMayRequest(SnsGovernor *g, UINT64 nowMs);
/* Outcome of a started request: failure backs off (exponential); success clears it. */
VOID snsGovernorResult(SnsGovernor *g, BOOL ok, UINT64 nowMs);
VOID snsGovernorStrike(SnsGovernor *g, INT32 reason);
VOID snsGovernorDisable(SnsGovernor *g);
/* TRUE while the DSP file service should serve read-only calls; FALSE in SG_OFF
 * (calls are still answered at once with an error, never left hanging). */
BOOL snsGovernorServeFiles(const SnsGovernor *g);
const CHAR8 *snsGuardStateName(INT32 state);
const CHAR8 *snsGuardReasonName(INT32 reason);

/* =====================================================================================
 * Integer IEEE-754 helpers and axis maps
 * ===================================================================================== */
/* Exact IEEE-754 single bits for an integer rate in Hz (0 for 0). */
UINT32 snsRateBits(UINT32 hz);
/* value * 1000 rounded/saturated to INT32 (negative = darkness). */
INT32 snsFloatToMilli(UINT32 bits);
/* -value / g in 16.16 fixed point (sign reversed, iOS convention). */
INT32 snsAccelToFixed16(UINT32 bits);

typedef struct SnsAxes {
    UINT8 src[3];
    UINT8 neg[3];
} SnsAxes;

VOID snsAxesIdentity(SnsAxes *a);
BOOL snsAxesValid(const SnsAxes *a);
VOID snsAxesApply(const SnsAxes *a, const INT32 in[3], INT32 out[3]);
/* Parses "a+y+x+z" (groups a/g/m, optionally separated by ',' or '.'); any subset of
 * groups is accepted, each given group must map x/y/z bijectively. FALSE on error. */
BOOL snsAxesParse(const CHAR8 *text, SnsAxes *accel, SnsAxes *gyro, SnsAxes *mag);
VOID snsAxesText(const SnsAxes *a, CHAR8 out[7]);

/* =====================================================================================
 * Ambient-light curve, smoothing and hysteresis
 * ===================================================================================== */
typedef struct SnsCurvePoint {
    UINT32 lux;
    UINT32 permille;
} SnsCurvePoint;

extern const SnsCurvePoint kSnsAlsCurve[];
extern const UINT32 kSnsAlsCurveCount;

#define SNS_ALS_HYSTERESIS  ((UINT32)30u)   /* permille goal deadband */
#define SNS_ALS_STEP        ((UINT32)10u)   /* permille minimum publish step */
#define SNS_ALS_UP_MS       ((UINT32)1000u) /* smoothing towards brighter */
#define SNS_ALS_DOWN_MS     ((UINT32)4000u) /* smoothing towards darker */
#define SNS_ALS_PUBLISH_MS  ((UINT32)250u)  /* at most one target this often */

UINT32 snsAlsCurvePermille(UINT32 lux); /* 0 lux is valid darkness (curve floor) */
UINT32 snsAlsEndLux(VOID);

typedef struct SnsAls {
    BOOL   has;
    UINT32 goal;
    UINT32 smoothQ16;
    UINT32 published;
    UINT64 lastMs;
    UINT64 publishedMs;
} SnsAls;

VOID snsAlsInit(SnsAls *a);
/* A sample (milli-lux; <= 0 is darkness) or a tick without one (haveSample FALSE).
 * Returns the target permille to publish now, or -1. */
INT32 snsAlsStep(SnsAls *a, BOOL haveSample, INT32 milliLux, UINT64 nowMs);

/* =====================================================================================
 * Accelerometer orientation and display rotation
 * ===================================================================================== */
enum {
    SNS_STATE_UNKNOWN = 0,
    SNS_STATE_PORTRAIT = 1,
    SNS_STATE_UPSIDE_DOWN = 2,
    SNS_STATE_LANDSCAPE_LEFT = 3,
    SNS_STATE_LANDSCAPE_RIGHT = 4,
    SNS_STATE_FACE_UP = 5,
    SNS_STATE_FACE_DOWN = 6,
};

enum {
    SNS_EDGE_NONE = -1,
    SNS_EDGE_TOP = 0,
    SNS_EDGE_LEFT = 1,
    SNS_EDGE_BOTTOM = 2,
    SNS_EDGE_RIGHT = 3,
};

#define SNS_ORIENT_HOLD_MS ((UINT32)250u)

typedef struct SnsOrient {
    INT32  state;      /* last reported orientation state */
    INT32  candidate;
    UINT64 since;
    INT32  edge;       /* last reported edge (kept across flat poses) */
} SnsOrient;

VOID snsOrientInit(SnsOrient *o);
INT32 snsOrientEdgeOf(INT32 state); /* SNS_EDGE_NONE for flat/unknown */
const CHAR8 *snsEdgeName(INT32 edge);
/* One mapped 16.16 g sample vector; returns the new orientation state when it changed
 * (dwell enforced), else -1. */
INT32 snsOrientUpdateAt(SnsOrient *o, INT32 x, INT32 y, INT32 z, UINT64 nowMs,
                        UINT64 holdMs);
INT32 snsOrientUpdate(SnsOrient *o, INT32 x, INT32 y, INT32 z, UINT64 nowMs);
/* One raw accelerometer sample (three IEEE-754 float bits, m/s^2): converts, applies
 * the panel-frame axis map and returns the new edge (0..3) when it changed, else -1.
 * Flat/face-up/face-down samples keep the previous edge. */
INT32 snsOrientSample(SnsOrient *o, const SnsAxes *axes, const UINT32 bits[3],
                      UINT64 nowMs);

typedef struct SnsRotationConfig {
    UINT16 degrees[4];  /* rotation for each edge up: TOP, LEFT, BOTTOM, RIGHT */
    UINT32 settleMs;
    UINT32 minIntervalMs;
} SnsRotationConfig;

typedef struct SnsRotation {
    INT32  rotation;    /* degrees last applied, -1 before the first */
    INT32  edge;
    UINT64 edgeSince;
    UINT64 changedMs;
} SnsRotation;

VOID snsRotationDefaults(SnsRotationConfig *cfg);
VOID snsRotationInit(SnsRotation *r);
/* Returns the rotation to apply now (0/90/180/270), or -1 to keep the current one.
 * attached or hallClosed locks the normal landscape (0 degrees). */
INT32 snsRotationStep(SnsRotation *r, const SnsRotationConfig *cfg, INT32 edge,
                      BOOL attached, BOOL hallClosed, BOOL locked, UINT64 nowMs);

#ifdef __cplusplus
}
#endif
#endif /* SENSORS_POLICY_H */
