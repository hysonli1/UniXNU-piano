/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomTsens.h — SM8750 TSENS v2 read-only sensor decode (four controllers).
 *
 * Firmware-verified windows (OS4.0.5.0.XPYCNXM DTB/DTBO):
 *   TSENS0..3 TM   @ 0x0C228000 / 0x0C229000 / 0x0C22A000 / 0x0C22B000 (0x1FF), SPIs 0x303..0x306
 *   TSENS0..3 SROT @ 0x0C222000 / 0x0C223000 / 0x0C224000 / 0x0C225000 (0x1FF), SPIs 0x1E4..0x1E7
 * Per sensor n, TM_Sn_STATUS = TM + 0xA0 + 4*n: last temperature [11:0] signed in deci-Celsius,
 * VALID in bit 21. VALID drops for a few cycles while a sensor updates; reads retry.
 *
 * This module is strictly read-only: it never writes TM or SROT (thresholds, interrupts and
 * calibration stay as firmware left them) and never issues the SCM thermal calibration call.
 * Each controller's channel count comes from board DT (max 16 here); only the geometry and
 * the decode/validation are SoC-level.
 */
#pragma once
#ifndef QCOM_TSENS_H
#define QCOM_TSENS_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_TSENS_MAX_SENSORS        16u
#define QCOM_TSENS_STATUS_BASE        0x00A0u
#define QCOM_TSENS_STATUS_STRIDE      4u
#define QCOM_TSENS_VALID_BIT          ((UINT32)1u << 21)
#define QCOM_TSENS_TEMP_MASK          ((UINT32)0x0FFFu)
#define QCOM_TSENS_TEMP_SIGN_BIT      ((UINT32)0x0800u)

#define QCOM_TSENS_DECI_MIN           (-400)
#define QCOM_TSENS_DECI_MAX           1250
#define QCOM_TSENS_DEFAULT_TRIES      3u

typedef struct QcomTsensReading {
    UINT32 raw;
    INT32  deciC;          /* signed, deci-Celsius */
    BOOL   valid;          /* VALID bit seen */
    BOOL   plausible;      /* within QCOM_TSENS_DECI_MIN..MAX */
    BOOL   stale;          /* tracker age exceeded */
    UINT32 tries;
    UINT64 timestampNs;
} QcomTsensReading;

/* 1 and *outDeciC when VALID is set (sign-extended 12-bit field), else 0. */
INT32 qcomTsensDecode(UINT32 status, INT32 *outDeciC);
BOOL  qcomTsensPlausible(INT32 deciC);

/* Reads TM_Sn_STATUS up to `tries` times (0 => default 3), retrying while VALID is low.
 * Returns QCOM_OK when a VALID reading was produced (out->deciC valid, out->plausible
 * reports range), QCOM_ERR_NODEV when VALID never appeared, QCOM_ERR_ARG on bad input. */
INT32 qcomTsensReadSensor(const QcomRegIo *io, UINT32 tmBase, UINT32 sensor,
                          UINT32 tries, QcomTsensReading *out);

/* Per-sensor staleness tracker. Update reads the sensor; a reading whose age since the
 * last valid sample exceeds maxAgeNs is flagged stale (out->stale = 1, out->valid = 0)
 * even though its deciC field still holds the last value. */
typedef struct QcomTsensTracker {
    UINT32 sensor;
    UINT32 samples;
    UINT32 invalidSamples;
    UINT32 lastRaw;
    INT32  lastDeciC;
    UINT64 lastValidNs;
    BOOL   everValid;
} QcomTsensTracker;

VOID qcomTsensTrackerInit(QcomTsensTracker *tracker, UINT32 sensor);
INT32 qcomTsensTrackerUpdate(QcomTsensTracker *tracker, const QcomRegIo *io, UINT32 tmBase,
                             UINT64 nowNs, UINT64 maxAgeNs, QcomTsensReading *out);

/* Controller geometry from QcomSocConfig.h. `index` must be < QCOM_SOC_TSENS_COUNT. */
INT32 qcomTsensControllerInfo(UINT32 index, UINT32 *tmBase, UINT32 *srotBase,
                              UINT32 *tmSpi, UINT32 *srotSpi);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_TSENS_H */
