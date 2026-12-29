/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HidSensorContract.h — 6 Apple Silicon IOHID sensor descriptors & TSENS validity (L2.5). */
#pragma once
#ifndef PIANO_HID_SENSOR_CONTRACT_H
#define PIANO_HID_SENSOR_CONTRACT_H

#include "types.h"
#include "TimeContract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_HID_SENSOR_COUNT       ((UINT32)6u)

#define PIANO_HID_USAGE_PAGE_TEMP    ((UINT32)0xFF00u)
#define PIANO_HID_USAGE_TEMP         ((UINT32)5u)
#define PIANO_HID_USAGE_PAGE_POWER   ((UINT32)0xFF08u)
#define PIANO_HID_USAGE_CURRENT      ((UINT32)2u)
#define PIANO_HID_USAGE_VOLTAGE      ((UINT32)3u)

#define PIANO_HID_NAME_EACC_TEMP     "eACC MTR Temp Sensor0"
#define PIANO_HID_NAME_PACC_TEMP     "pACC MTR Temp Sensor0"
#define PIANO_HID_NAME_GPU_TEMP      "GPU MTR Temp Sensor0"
#define PIANO_HID_NAME_BATT_TEMP     "gas gauge battery"
#define PIANO_HID_NAME_BATT_CURRENT  "Battery Current"
#define PIANO_HID_NAME_BATT_VOLTAGE  "Battery Voltage"

#define PIANO_TSENS_VALID_BIT        BIT(21)

typedef struct PianoHidReading {
    BOOL  valid;
    INT32 fixed16_16;
} PianoHidReading;

/* Rejects 0xFFFFFFFF bus-error words whose VALID bit and signed -1 code look plausible. */
static inline BOOL pianoTsensRawValid(UINT32 rawStatus)
{
    if (rawStatus == 0xFFFFFFFFu) {
        return (BOOL)0;
    }
    return ((rawStatus & PIANO_TSENS_VALID_BIT) != 0u) ? (BOOL)1 : (BOOL)0;
}

static inline INT32 pianoHidFixed16_16(INT64 scaledVal, INT64 divisor)
{
    INT64 num;
    INT64 res;
    if (divisor <= 0) {
        return 0;
    }
    num = scaledVal * 65536LL;
    res = (num >= 0) ? ((num + divisor / 2) / divisor) : ((num - divisor / 2) / divisor);
    if (res > 0x7FFFFFFFLL) {
        return (INT32)0x7FFFFFFF;
    }
    if (res < (-0x7FFFFFFFLL - 1LL)) {
        return (INT32)(-0x7FFFFFFF - 1);
    }
    return (INT32)res;
}

static inline VOID pianoHidReadFresh(BOOL rawValid, INT64 scaledVal, INT64 divisor,
                                     UINT64 sampleContinuousUs, UINT64 nowContinuousUs,
                                     UINT64 maxAgeUs, PianoHidReading *out)
{
    if (out == 0) {
        return;
    }
    out->valid = (BOOL)0;
    out->fixed16_16 = 0;
    if (!rawValid || divisor <= 0) {
        return;
    }
    if (!pianoTimeIsFresh(sampleContinuousUs, nowContinuousUs, maxAgeUs)) {
        return;
    }
    out->valid = (BOOL)1;
    out->fixed16_16 = pianoHidFixed16_16(scaledVal, divisor);
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_HID_SENSOR_CONTRACT_H */
