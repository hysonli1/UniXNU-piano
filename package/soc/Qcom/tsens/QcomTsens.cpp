/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomTsens.cpp — SM8750 TSENS v2 decode and read-only sampling. */
#include "types.h"
#include "QcomTsens.h"

extern "C" {

INT32 qcomTsensDecode(UINT32 status, INT32 *outDeciC)
{
    if (outDeciC == 0) {
        return QCOM_ERR_ARG;
    }
    if ((status & QCOM_TSENS_VALID_BIT) == 0u) {
        return 0;
    }
    UINT32 raw = status & QCOM_TSENS_TEMP_MASK;
    if ((raw & QCOM_TSENS_TEMP_SIGN_BIT) != 0u) {
        raw |= ~QCOM_TSENS_TEMP_MASK;
    }
    *outDeciC = (INT32)raw;
    return 1;
}

BOOL qcomTsensPlausible(INT32 deciC)
{
    return (deciC >= QCOM_TSENS_DECI_MIN && deciC <= QCOM_TSENS_DECI_MAX) ? (BOOL)1 : (BOOL)0;
}

INT32 qcomTsensReadSensor(const QcomRegIo *io, UINT32 tmBase, UINT32 sensor,
                          UINT32 tries, QcomTsensReading *out)
{
    if (out == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); ++i) {
        zp[i] = 0u;
    }
    if (!qcomRegIoValid(io) || sensor >= QCOM_TSENS_MAX_SENSORS) {
        return QCOM_ERR_ARG;
    }
    if (tries == 0u) {
        tries = QCOM_TSENS_DEFAULT_TRIES;
    }
    const UINT32 offset = QCOM_TSENS_STATUS_BASE + QCOM_TSENS_STATUS_STRIDE * sensor;
    if (offset + 4u > QCOM_SOC_TSENS_WINDOW_SIZE) {
        return QCOM_ERR_RANGE;
    }
    for (UINT32 i = 0; i < tries; ++i) {
        const UINT32 raw = io->rd32(io->ctx, tmBase + offset);
        out->raw = raw;
        out->tries++;
        INT32 deci = 0;
        if (qcomTsensDecode(raw, &deci) == 1) {
            out->deciC = deci;
            out->valid = (BOOL)1;
            out->plausible = qcomTsensPlausible(deci);
            return QCOM_OK;
        }
        if (io->udelay != 0) {
            io->udelay(io->ctx, 1u);
        }
    }
    return QCOM_ERR_NODEV;
}

VOID qcomTsensTrackerInit(QcomTsensTracker *tracker, UINT32 sensor)
{
    if (tracker == 0) {
        return;
    }
    UINT8 *zp = (UINT8 *)tracker;
    for (UINTN i = 0; i < sizeof(*tracker); ++i) {
        zp[i] = 0u;
    }
    tracker->sensor = sensor;
}

INT32 qcomTsensTrackerUpdate(QcomTsensTracker *tracker, const QcomRegIo *io, UINT32 tmBase,
                             UINT64 nowNs, UINT64 maxAgeNs, QcomTsensReading *out)
{
    if (tracker == 0 || out == 0) {
        return QCOM_ERR_ARG;
    }
    const INT32 rc = qcomTsensReadSensor(io, tmBase, tracker->sensor, QCOM_TSENS_DEFAULT_TRIES, out);
    tracker->samples++;
    if (rc == QCOM_OK && out->plausible) {
        tracker->lastRaw = out->raw;
        tracker->lastDeciC = out->deciC;
        tracker->lastValidNs = nowNs;
        tracker->everValid = (BOOL)1;
        out->timestampNs = nowNs;
        return QCOM_OK;
    }
    tracker->invalidSamples++;
    if (tracker->everValid) {
        out->deciC = tracker->lastDeciC;
        out->raw = tracker->lastRaw;
        if (maxAgeNs != 0u && nowNs > tracker->lastValidNs &&
            (nowNs - tracker->lastValidNs) > maxAgeNs) {
            out->stale = (BOOL)1;
            out->valid = (BOOL)0;
        } else {
            out->valid = (BOOL)1; /* last sample is still fresh */
            out->plausible = qcomTsensPlausible(tracker->lastDeciC);
        }
        out->timestampNs = tracker->lastValidNs;
        return (rc == QCOM_OK) ? rc : QCOM_ERR_NODEV;
    }
    out->valid = (BOOL)0;
    return (rc == QCOM_OK) ? rc : QCOM_ERR_NODEV;
}

INT32 qcomTsensControllerInfo(UINT32 index, UINT32 *tmBase, UINT32 *srotBase,
                              UINT32 *tmSpi, UINT32 *srotSpi)
{
    if (index >= QCOM_SOC_TSENS_COUNT) {
        return QCOM_ERR_ARG;
    }
    if (tmBase != 0) {
        *tmBase = (UINT32)QCOM_SOC_TSENS_TM_BASE(index);
    }
    if (srotBase != 0) {
        *srotBase = (UINT32)QCOM_SOC_TSENS_SROT_BASE(index);
    }
    if (tmSpi != 0) {
        *tmSpi = QCOM_SOC_TSENS_TM_SPI(index);
    }
    if (srotSpi != 0) {
        *srotSpi = QCOM_SOC_TSENS_SROT_SPI(index);
    }
    return QCOM_OK;
}

} /* extern "C" */
