/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomAdc5Gen3.cpp — ADC5-Gen3 command encoding, NTC scaling and voltage conversion. */
#include "types.h"
#include "QcomAdc5Gen3.h"

/* NTC resistance in ohms at -40..125 C, 1 C steps, from R(T) = R25 * exp(B * (1/T - 1/T25))
 * with R25 = 100 kOhm and B = 3435 K (model data, not a board calibration). */
static const UINT32 kNtcOhms[166] = {
    2482765u, 2331360u, 2190359u, 2058974u, 1936480u, 1822212u, 1715559u, 1615959u,
    1522898u, 1435898u, 1354525u, 1278373u, 1207072u, 1140280u, 1077680u, 1018980u,
    963911u, 912223u, 863686u, 818086u, 775225u, 734922u, 697005u, 661318u,
    627715u, 596060u, 566227u, 538100u, 511570u, 486535u, 462902u, 440583u,
    419496u, 399566u, 380722u, 362897u, 346029u, 330062u, 314942u, 300618u,
    287043u, 274173u, 261968u, 250389u, 239400u, 228966u, 219058u, 209644u,
    200698u, 192193u, 184104u, 176410u, 169087u, 162117u, 155479u, 149157u,
    143133u, 137391u, 131916u, 126695u, 121714u, 116961u, 112424u, 108091u,
    103953u, 100000u, 96222u, 92610u, 89157u, 85854u, 82694u, 79670u,
    76775u, 74004u, 71349u, 68806u, 66369u, 64034u, 61795u, 59647u,
    57588u, 55612u, 53715u, 51895u, 50147u, 48469u, 46856u, 45307u,
    43819u, 42388u, 41012u, 39689u, 38416u, 37192u, 36014u, 34879u,
    33788u, 32736u, 31724u, 30748u, 29809u, 28903u, 28030u, 27188u,
    26376u, 25593u, 24838u, 24110u, 23406u, 22728u, 22072u, 21440u,
    20828u, 20238u, 19668u, 19117u, 18584u, 18069u, 17571u, 17090u,
    16624u, 16174u, 15738u, 15317u, 14908u, 14513u, 14131u, 13761u,
    13402u, 13055u, 12718u, 12392u, 12076u, 11770u, 11473u, 11185u,
    10906u, 10635u, 10372u, 10118u, 9870u, 9630u, 9398u, 9172u,
    8952u, 8739u, 8532u, 8331u, 8136u, 7947u, 7762u, 7583u,
    7409u, 7240u, 7076u, 6916u, 6760u, 6609u, 6462u, 6319u,
    6180u, 6044u, 5912u, 5784u, 5659u, 5537u,
};

namespace {

INT32 DecimationIndex(UINT32 us)
{
    switch (us) {
    case 85u: return 0;
    case 340u: return 1;
    case 1360u: return 2;
    default: return -1;
    }
}

INT32 SettleIndex(UINT32 us)
{
    static const UINT32 kSettle[16] = {15u, 100u, 200u, 300u, 400u, 500u, 600u, 700u,
                                       1000u, 2000u, 4000u, 8000u, 16000u, 32000u, 64000u, 128000u};
    for (UINT32 i = 0; i < 16u; ++i) {
        if (kSettle[i] == us) {
            return (INT32)i;
        }
    }
    return -1;
}

} /* namespace */

extern "C" {

BOOL qcomAdc5ValidateSdam(UINT8 type, UINT8 subtype)
{
    return (type == QCOM_ADC5_TYPE_ADC && subtype == QCOM_ADC5_SUBTYPE_ADC) ? (BOOL)1 : (BOOL)0;
}

INT32 qcomAdc5EncodeCommand(const QcomAdc5Channel *channel, const UINT8 found[QCOM_ADC5_CONFIG_BYTES],
                            UINT8 out[QCOM_ADC5_CONFIG_BYTES])
{
    if (channel == 0 || found == 0 || out == 0) {
        return QCOM_ERR_ARG;
    }
    const INT32 dec = DecimationIndex(channel->decimation);
    const INT32 settle = SettleIndex(channel->settleUs);
    if (dec < 0 || settle < 0) {
        return QCOM_ERR_ARG;
    }
    const UINT8 bus = (UINT8)((channel->reg >> 13) & 3u);
    const UINT8 sid = (UINT8)((channel->reg >> 8) & 0x1Fu);
    const UINT8 adcChannel = (UINT8)(channel->reg & 0xFFu);
    out[0] = (UINT8)((bus << QCOM_ADC5_SID_BUS_SHIFT) | sid);
    out[1] = (UINT8)(QCOM_ADC5_CHAN_CONV_REQ | 0u);          /* SDAM channel 0 request */
    out[2] = QCOM_ADC5_TIME_IMMEDIATE;
    out[3] = (UINT8)((found[3] & (UINT8)~(QCOM_ADC5_DIG_CAL_MASK | QCOM_ADC5_DIG_DEC_MASK)) |
                     (QCOM_ADC5_CAL_RATIOMETRIC << QCOM_ADC5_DIG_CAL_SHIFT) |
                     ((UINT8)dec << QCOM_ADC5_DIG_DEC_SHIFT));
    out[4] = QCOM_ADC5_FAST_AVG_ENABLE;                      /* one sample */
    out[5] = adcChannel;
    out[6] = (UINT8)((UINT32)settle & QCOM_ADC5_SETTLE_MASK);
    return QCOM_OK;
}

INT32 qcomAdc5ResistanceToMilliC(UINT64 ohms)
{
    const UINT32 last = (UINT32)(ARRAY_SIZE(kNtcOhms) - 1u);
    if (ohms >= (UINT64)kNtcOhms[0]) {
        return -40000;
    }
    if (ohms <= (UINT64)kNtcOhms[last]) {
        return 125000;
    }
    for (UINT32 i = 1; i <= last; ++i) {
        if (ohms >= (UINT64)kNtcOhms[i]) {
            const UINT64 hi = kNtcOhms[i - 1u];
            const UINT64 lo = kNtcOhms[i];
            const UINT64 span = hi - lo;
            const UINT64 above = hi - ohms;
            const INT32 baseMilliC = -40000 + (INT32)(i - 1u) * 1000;
            const INT32 frac = (span == 0u) ? 0 : (INT32)((above * 1000u) / span);
            return baseMilliC + frac;
        }
    }
    return 125000;
}

INT32 qcomAdc5DecodeThermistor(UINT16 code, UINT32 fullScale, UINT32 pullUpOhms,
                               BOOL gen4, QcomAdc5Sample *sample)
{
    if (sample == 0 || fullScale == 0u || pullUpOhms == 0u) {
        return QCOM_ERR_ARG;
    }
    sample->code = code;
    sample->ohms = 0u;
    sample->milliC = 0;
    sample->milliVolt = 0u;
    if (!gen4 && code == QCOM_ADC5_INVALID_CODE_GEN3) {
        sample->status = (UINT32)QcomAdc5InvalidData;
        return QCOM_ERR_NODEV;
    }
    if (code == 0u || (!gen4 && (code & 0x8000u) != 0u)) {
        sample->status = (UINT32)QcomAdc5Shorted;
        return QCOM_ERR_NODEV;
    }
    if ((UINT32)code >= fullScale) {
        sample->status = (UINT32)QcomAdc5Open;
        return QCOM_ERR_NODEV;
    }
    const UINT64 ohms = ((UINT64)code * (UINT64)pullUpOhms) / (UINT64)(fullScale - (UINT32)code);
    sample->ohms = ohms;
    const INT32 milliC = qcomAdc5ResistanceToMilliC(ohms);
    sample->milliC = milliC;
    if (milliC < QCOM_ADC5_MILLI_C_MIN || milliC > QCOM_ADC5_MILLI_C_MAX) {
        sample->status = (UINT32)QcomAdc5Implausible;
        return QCOM_ERR_RANGE;
    }
    sample->status = (UINT32)QcomAdc5Ok;
    return QCOM_OK;
}

INT32 qcomAdc5DecodeVoltage(UINT16 code, UINT32 fullScale, UINT32 vrefMilliVolt,
                            BOOL gen4, QcomAdc5Sample *sample)
{
    if (sample == 0 || fullScale == 0u) {
        return QCOM_ERR_ARG;
    }
    sample->code = code;
    sample->ohms = 0u;
    sample->milliC = 0;
    sample->milliVolt = 0u;
    if (!gen4 && code == QCOM_ADC5_INVALID_CODE_GEN3) {
        sample->status = (UINT32)QcomAdc5InvalidData;
        return QCOM_ERR_NODEV;
    }
    const UINT64 v = ((UINT64)code * (UINT64)vrefMilliVolt) / (UINT64)fullScale;
    sample->milliVolt = (UINT32)v;
    sample->status = (UINT32)QcomAdc5Ok;
    return QCOM_OK;
}

} /* extern "C" */
