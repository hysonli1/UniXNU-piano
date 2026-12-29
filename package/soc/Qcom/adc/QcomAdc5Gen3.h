/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomAdc5Gen3.h — PMK8550 ADC5-Gen3 (PMIC5) SDAM protocol and scaling core, SM8750.
 *
 * PMK8550 sits on PMIC SID 0; its SDAM page is 0x9000, so the PPID is 0x090
 * (PPID = (sid << 8) | (sdam_page >> 8)). SDAM register map (byte offsets):
 *   0x04 TYPE (0x04), 0x05 SUBTYPE (0x05), 0x44 SDAM_SIZE, 0x45 HS,
 *   0x46 STATUS1 (0x80 fault, 0x01 EOC), 0x4A EOC_STS (bit0 = channel 0),
 *   0x4B EOC_CLR, 0x4E CONV_ERR_CLR, 0x4F SID, 0x50 PERPH_CH, 0x51 TIMER_SEL,
 *   0x52 DIG_PARAM (cal [5:4], decimation [3:2]), 0x53 FAST_AVG (bit7 enable),
 *   0x54 CH_SEL, 0x55 DELAY_CTL, 0x5C DATA0/0x5D DATA1 (little endian code),
 *   0xE5 CONV_REQ (bit0 start, bit7 channel request).
 * A conversion writes the 7 command bytes 0x4F..0x55, keeps the found DIG_PARAM's
 * calibration bits, selects ratiometric calibration (1), decimation and settle indices,
 * then requests an immediate single-sample conversion on SDAM channel 0.
 *
 * Temperature: the NTC conversion uses a B-parameter (B=3435 K, R25=100 kOhm) model table
 * generated for -40..125 C at 1 C steps and linear interpolation. Replace the model with
 * the board-calibrated NTC curve during bring-up; the scaling mechanics stay identical.
 * Voltage channels use milliVolt = code * vrefMilliVolt / fullScale (Gen3 fs 0x4000,
 * Gen4 fs 0xFFFF; Gen3 no-data code 0x8000).
 */
#pragma once
#ifndef QCOM_ADC5_GEN3_H
#define QCOM_ADC5_GEN3_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_ADC5_SDAM_BASE           0x9000u
#define QCOM_ADC5_SDAM1_BASE          0x9100u
#define QCOM_ADC5_PPID(sid, base)     ((((UINT32)(sid) & 0xFFu) << 8) | (((UINT32)(base) >> 8) & 0xFFu))
#define QCOM_ADC5_PMK8550_PPID        0x0090u

#define QCOM_ADC5_REG_TYPE            0x04u
#define QCOM_ADC5_REG_SUBTYPE         0x05u
#define QCOM_ADC5_REG_SDAM_SIZE       0x44u
#define QCOM_ADC5_REG_HS              0x45u
#define QCOM_ADC5_REG_STATUS1         0x46u
#define QCOM_ADC5_REG_EOC_STS         0x4Au
#define QCOM_ADC5_REG_EOC_CLR         0x4Bu
#define QCOM_ADC5_REG_CONV_ERR_CLR    0x4Eu
#define QCOM_ADC5_REG_SID             0x4Fu
#define QCOM_ADC5_REG_PERPH_CH        0x50u
#define QCOM_ADC5_REG_TIMER_SEL       0x51u
#define QCOM_ADC5_REG_DIG_PARAM       0x52u
#define QCOM_ADC5_REG_FAST_AVG        0x53u
#define QCOM_ADC5_REG_CH_SEL          0x54u
#define QCOM_ADC5_REG_DELAY_CTL       0x55u
#define QCOM_ADC5_REG_DATA0           0x5Cu
#define QCOM_ADC5_REG_DATA1           0x5Du
#define QCOM_ADC5_REG_CONV_REQ        0xE5u

#define QCOM_ADC5_TYPE_ADC            0x04u
#define QCOM_ADC5_SUBTYPE_ADC         0x05u
#define QCOM_ADC5_HS_READY            0x01u
#define QCOM_ADC5_HS_BUSY             0x80u
#define QCOM_ADC5_STATUS1_FAULT       0x80u
#define QCOM_ADC5_STATUS1_EOC         0x01u
#define QCOM_ADC5_EOC_CHANNEL0        0x01u
#define QCOM_ADC5_CLEAR_REQ           0x01u
#define QCOM_ADC5_CHAN_CONV_REQ       0x80u
#define QCOM_ADC5_TIME_IMMEDIATE      0x01u
#define QCOM_ADC5_FAST_AVG_ENABLE     0x80u
#define QCOM_ADC5_CONV_REQ_START      0x01u

#define QCOM_ADC5_DIG_CAL_SHIFT       4u
#define QCOM_ADC5_DIG_CAL_MASK        0x30u
#define QCOM_ADC5_DIG_DEC_SHIFT       2u
#define QCOM_ADC5_DIG_DEC_MASK        0x0Cu
#define QCOM_ADC5_CAL_RATIOMETRIC     1u
#define QCOM_ADC5_SID_BUS_SHIFT       5u
#define QCOM_ADC5_SETTLE_MASK         0x0Fu

#define QCOM_ADC5_FULL_SCALE_GEN3     0x4000u
#define QCOM_ADC5_FULL_SCALE_GEN4     0xFFFFu
#define QCOM_ADC5_INVALID_CODE_GEN3   0x8000u
#define QCOM_ADC5_PULL_UP_OHMS        100000u
#define QCOM_ADC5_CONFIG_BYTES        7u

#define QCOM_ADC5_MILLI_C_MIN         (-40000)
#define QCOM_ADC5_MILLI_C_MAX         125000
#define QCOM_ADC5_NTC_R25_OHMS        100000u
#define QCOM_ADC5_NTC_BETA_K          3435u

typedef struct QcomAdc5Channel {
    UINT16 reg;         /* DT reg: bus<<13 | sid<<8 | adc channel */
    UINT16 decimation;  /* 85, 340 or 1360 */
    UINT16 settleUs;    /* 15,100,200,...128000 */
    BOOL   gen4;        /* FALSE: Gen3 (full scale 0x4000) */
} QcomAdc5Channel;

typedef enum QcomAdc5Code {
    QcomAdc5Ok = 0,
    QcomAdc5InvalidData = 1,  /* Gen3 no-data code 0x8000 */
    QcomAdc5Open = 2,         /* code at full scale: no thermistor */
    QcomAdc5Shorted = 3,      /* code 0 (or a Gen3 code above the 0x8000 marker) */
    QcomAdc5Implausible = 4,  /* temperature outside -40..125 C */
    QcomAdc5BadChannel = 5
} QcomAdc5Code;

typedef struct QcomAdc5Sample {
    UINT16 code;
    UINT64 ohms;
    INT32  milliC;
    UINT32 milliVolt;    /* voltage channels only (qcomAdc5DecodeVoltage) */
    UINT32 status;       /* QcomAdc5Code */
} QcomAdc5Sample;

/* Computes the 7 command bytes (0x4F..0x55) for an immediate single conversion. `found`
 * is the SDAM's current 7-byte block read from 0x4F (keeps calibration bits). */
INT32 qcomAdc5EncodeCommand(const QcomAdc5Channel *channel, const UINT8 found[QCOM_ADC5_CONFIG_BYTES],
                            UINT8 out[QCOM_ADC5_CONFIG_BYTES]);

/* Validates a SDAM header: TYPE == 4, SUBTYPE == 5. */
BOOL qcomAdc5ValidateSdam(UINT8 type, UINT8 subtype);

/* Converts a raw code to a resistance and a temperature for the channel's generation.
 * `sample->status` receives the QcomAdc5Code; returns QCOM_OK only for a usable reading
 * inside -40..125 C. `*outOhms` and `*outMilliC` are always filled when they can be
 * computed (invalid/open/shorted leave them zero). */
INT32 qcomAdc5DecodeThermistor(UINT16 code, UINT32 fullScale, UINT32 pullUpOhms,
                               BOOL gen4, QcomAdc5Sample *sample);

/* Voltage-channel scaling: code * vrefMilliVolt / fullScale (Gen3 no-data -> error). */
INT32 qcomAdc5DecodeVoltage(UINT16 code, UINT32 fullScale, UINT32 vrefMilliVolt,
                            BOOL gen4, QcomAdc5Sample *sample);

/* Board NTC model: interpolates the generated resistance table (ohms -> milliC). */
INT32 qcomAdc5ResistanceToMilliC(UINT64 ohms);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_ADC5_GEN3_H */
