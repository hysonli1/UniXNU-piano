/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalPolicy.h — SM8750 (piano) TSENS zone map, ADC5-Gen3/Gen4 channel helpers,
 * stepped hysteresis pressure ladder, GPU CeilingArbiter math, and portable Controller.
 *
 * Dual-reference hardware facts (verified read-only):
 *   - TSENS v2 (qcom,tsens-v2, sun-thermal.dtsi + sun-v2.dtsi, mccding Tsens.h,
 *     onepluspad ErhaiThermalBoard.h):
 *       TSENS0 (TM 0x0C228000, SROT 0x0C222000): 15 sensors; eACC CPU0..5 = [1..12]
 *       TSENS1 (TM 0x0C229000, SROT 0x0C223000):  7 sensors; pACC CPU6..7 = [1..4]
 *       TSENS2 (TM 0x0C22A000, SROT 0x0C224000): 16 sensors; GPU  gpuss0..7 = [1..8]
 *       TSENS3 (TM 0x0C22B000, SROT 0x0C225000):  9 sensors; NSP/DDR = [1..8]
 *   - PMK8550 ADC5-Gen3 SDAM (PPID 0x090, Board/PowerMap.h, piano-sm8750.dtsi):
 *       11 core thermistors kBoardAdcChannels[0..10]:
 *         [0..3]  PMIH010x SID 7 -> ADC5-Gen4 (fullScale 0xFFFF, 340 decimation, 15 us)
 *         [4..10] PM8550 SID 1 / PMK8550 SID 0 -> ADC5-Gen3 (0x4000, 1360, 200 us)
 *
 * Header-only freestanding C++20: zero heap, zero static constructors, zero float.
 */
#pragma once
#ifndef PIANO_THERMAL_POLICY_H
#define PIANO_THERMAL_POLICY_H

#include "types.h"
#include "ThermalDriver.h"
#include "CrossDriverContract.h"
#include "HidSensorContract.h"
#include "TimeContract.h"
#include "Board/PowerMap.h"
#include "QcomSocConfig.h"
#include "tsens/QcomTsens.h"
#include "adc/QcomAdc5Gen3.h"
#include "spmi/QcomSpmiV7.h"
#include "scmi/QcomScmiPerf.h"

namespace pianothermal {

/* ---- 1. SM8750 (Sun v2 / piano) TSENS v2 controller & zone map ------------------------- */

struct TsensControllerMap {
    UINT64 tmBase;
    UINT64 srotBase;
    UINT32 sensorCount;
    UINT32 zoneFirst;
    UINT32 zoneLast;
};

constexpr UINT32 kEaccController    = 0u;
constexpr UINT32 kPaccController    = 1u;
constexpr UINT32 kGpuController     = 2u;
constexpr UINT32 kNspController     = 3u;
constexpr UINT32 kTsensTotalSensors = 47u; /* 15 + 7 + 16 + 9 */
constexpr UINT32 kTsensMaxStalePolls = 3u;

constexpr TsensControllerMap kTsensControllers[QCOM_SOC_TSENS_COUNT] = {
    { QCOM_SOC_TSENS0_TM_BASE, QCOM_SOC_TSENS0_SROT_BASE, 15u, 1u, 12u }, /* eACC cpu-0-* */
    { QCOM_SOC_TSENS1_TM_BASE, QCOM_SOC_TSENS1_SROT_BASE,  7u, 1u,  4u }, /* pACC cpu-1-* */
    { QCOM_SOC_TSENS2_TM_BASE, QCOM_SOC_TSENS2_SROT_BASE, 16u, 1u,  8u }, /* GPU gpuss0..7 */
    { QCOM_SOC_TSENS3_TM_BASE, QCOM_SOC_TSENS3_SROT_BASE,  9u, 1u,  8u }, /* NSP/DDR */
};

static_assert(kTsensControllers[0].sensorCount + kTsensControllers[1].sensorCount +
                  kTsensControllers[2].sensorCount + kTsensControllers[3].sensorCount ==
              kTsensTotalSensors,
              "SM8750 Sun v2 TSENS sensor count mismatch");

/* ---- 2. PMK8550 ADC5-Gen3 / PMIH010x Gen4 thermistor helpers --------------------------- */

constexpr UINT32 kAdcBattIndex = 0u;  /* pmih010x_batt_therm (0x744) */
constexpr UINT32 kAdcXoIndex   = 10u; /* pmk8550_xo_therm (0x044) */

static_assert(BOARD_ADC_CORE_THERM_COUNT == 11u, "expected 11 core board thermistors");
static_assert(kBoardAdcChannels[kAdcBattIndex].code == (UINT16)0x744u,
              "index 0 must be pmih010x_batt_therm");
static_assert(kBoardAdcChannels[kAdcXoIndex].code == (UINT16)0x044u,
              "index 10 must be pmk8550_xo_therm");

constexpr BOOL isAdcChannelGen4(UINT16 code)
{
    return ((((UINT32)code >> 8) & 0x1Fu) == 7u) ? TRUE : FALSE;
}

constexpr QcomAdc5Channel adcChannelSpec(UINT32 index)
{
    const UINT16 code = (index < BOARD_ADC_CORE_THERM_COUNT)
                            ? kBoardAdcChannels[index].code
                            : (UINT16)0u;
    const BOOL gen4 = isAdcChannelGen4(code);
    QcomAdc5Channel ch = {};
    ch.reg = code;
    ch.decimation = (gen4 != FALSE) ? (UINT16)340u : (UINT16)1360u;
    ch.settleUs = (gen4 != FALSE) ? (UINT16)15u : (UINT16)200u;
    ch.gen4 = gen4;
    return ch;
}

constexpr UINT32 adcChannelFullScale(BOOL gen4)
{
    return (gen4 != FALSE) ? QCOM_ADC5_FULL_SCALE_GEN4 : QCOM_ADC5_FULL_SCALE_GEN3;
}

/* SDAM write allowlist (defense in depth): EOC_CLR, CONV_ERR_CLR, 0x4F..0x55 config,
 * and CONV_REQ only. Everything else in SDAM 0 is strictly read-only. */
constexpr BOOL adcWriteByteAllowed(UINT32 reg)
{
    return (reg == QCOM_ADC5_REG_EOC_CLR ||
            reg == QCOM_ADC5_REG_CONV_ERR_CLR ||
            (reg >= QCOM_ADC5_REG_SID && reg <= QCOM_ADC5_REG_DELAY_CTL) ||
            reg == QCOM_ADC5_REG_CONV_REQ)
               ? TRUE
               : FALSE;
}

constexpr BOOL adcWriteOffsetAllowed(UINT8 reg, UINT32 len)
{
    if (len == 0u || len > QCOM_SPMI_MAX_TRANS_BYTES ||
        ((UINT32)reg + len) > QCOM_SPMI_PERIPH_BYTES) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < len; ++i) {
        if (adcWriteByteAllowed((UINT32)reg + i) == FALSE) {
            return FALSE;
        }
    }
    return TRUE;
}

/* ---- 3. Stepped hysteresis pressure ladder (milli-Celsius) ----------------------------- */

constexpr INT32 kTempModerateUpMc   = 80000;  /* 80.0 C */
constexpr INT32 kTempModerateDownMc = 74000;  /* 74.0 C (6.0 C hysteresis) */
constexpr INT32 kTempHeavyUpMc      = 90000;  /* 90.0 C */
constexpr INT32 kTempHeavyDownMc    = 83000;  /* 83.0 C (7.0 C hysteresis) */
constexpr INT32 kTempCriticalUpMc   = 100000; /* 100.0 C */
constexpr INT32 kTempCriticalDownMc = 92000;  /* 92.0 C (8.0 C hysteresis) */

constexpr INT32 kXoModerateUpMc     = 88000;  /* 88.0 C */
constexpr INT32 kXoHeavyUpMc        = 90000;  /* 90.0 C */
constexpr INT32 kXoDownMc           = 80000;  /* 80.0 C */

constexpr ThermalPressure stepSocPressure(ThermalPressure current, INT32 hotSocMc,
                                          BOOL hasSoc)
{
    if (hasSoc == FALSE) {
        return current; /* fail-safe: never relax while blind */
    }
    ThermalPressure next = THERMAL_PRESSURE_NORMAL;
    if (hotSocMc >= kTempCriticalUpMc) {
        next = THERMAL_PRESSURE_CRITICAL;
    } else if (hotSocMc >= kTempHeavyUpMc) {
        next = THERMAL_PRESSURE_HEAVY;
    } else if (hotSocMc >= kTempModerateUpMc) {
        next = THERMAL_PRESSURE_MODERATE;
    }

    if ((UINT32)next < (UINT32)current) {
        if (current == THERMAL_PRESSURE_CRITICAL && hotSocMc >= kTempCriticalDownMc) {
            next = THERMAL_PRESSURE_CRITICAL;
        } else if ((UINT32)current >= (UINT32)THERMAL_PRESSURE_HEAVY &&
                   hotSocMc >= kTempHeavyDownMc) {
            next = THERMAL_PRESSURE_HEAVY;
        } else if ((UINT32)current >= (UINT32)THERMAL_PRESSURE_MODERATE &&
                   hotSocMc >= kTempModerateDownMc) {
            next = THERMAL_PRESSURE_MODERATE;
        }
    }
    return next;
}

constexpr ThermalPressure stepXoPressure(ThermalPressure current, INT32 xoMc, BOOL hasXo)
{
    if (hasXo == FALSE) {
        return current;
    }
    ThermalPressure next = THERMAL_PRESSURE_NORMAL;
    if (xoMc >= kXoHeavyUpMc) {
        next = THERMAL_PRESSURE_HEAVY;
    } else if (xoMc >= kXoModerateUpMc) {
        next = THERMAL_PRESSURE_MODERATE;
    }
    if ((UINT32)next < (UINT32)current && xoMc >= kXoDownMc) {
        next = current;
    }
    return next;
}

constexpr ThermalPressure stepPressure(ThermalPressure current, INT32 hotSocMc,
                                       BOOL hasSoc, INT32 xoMc, BOOL hasXo)
{
    if (hasSoc == FALSE && hasXo == FALSE) {
        return current;
    }
    const ThermalPressure soc = stepSocPressure(current, hotSocMc, hasSoc);
    const ThermalPressure xo = stepXoPressure(current, xoMc, hasXo);
    if (hasSoc == FALSE) {
        return xo;
    }
    if (hasXo == FALSE) {
        return soc;
    }
    return ((UINT32)soc >= (UINT32)xo) ? soc : xo;
}

/* ---- 4. GPU CeilingArbiter computation & CPU SCMI OPP selection ------------------------ */

constexpr UINT32 kGpuDefaultMaxKhz = 1100000u;
constexpr UINT32 kGpuMinKhz        = 160000u;
constexpr UINT32 kGpuLpmCapKhz     = 650000u;

constexpr UINT32 gpuThermalSlotKhz(ThermalPressure pressure, ThermalProfile profile)
{
    switch (pressure) {
    case THERMAL_PRESSURE_NORMAL:
        return 0u; /* no thermal limit */
    case THERMAL_PRESSURE_MODERATE:
        return (profile == THERMAL_PROFILE_PERFORMANCE) ? 900000u : 734000u;
    case THERMAL_PRESSURE_HEAVY:
        if (profile == THERMAL_PROFILE_PERFORMANCE) {
            return 550000u;
        }
        return (profile == THERMAL_PROFILE_POWER_SAVER) ? 350000u : 450000u;
    case THERMAL_PRESSURE_CRITICAL:
        return kGpuMinKhz;
    }
    return kGpuMinKhz;
}

constexpr UINT32 gpuPolicyLpmSlotKhz(ThermalProfile profile)
{
    return (profile == THERMAL_PROFILE_POWER_SAVER) ? kGpuLpmCapKhz : 0u;
}

inline UINT32 computeGpuCeilingKhz(CeilingArbiter *arb, ThermalPressure pressure,
                                   ThermalProfile profile)
{
    if (arb == 0) {
        return 0u;
    }
    (VOID)ceilingArbiterSet(arb, CEILING_SLOT_THERMAL, gpuThermalSlotKhz(pressure, profile));
    (VOID)ceilingArbiterSet(arb, CEILING_SLOT_POLICY_LPM, gpuPolicyLpmSlotKhz(profile));
    return ceilingArbiterEffective(arb);
}

constexpr UINT32 cpuCeilingPermille(ThermalPressure pressure, ThermalProfile profile)
{
    switch (pressure) {
    case THERMAL_PRESSURE_NORMAL:
        return (profile == THERMAL_PROFILE_POWER_SAVER) ? 600u : 1000u;
    case THERMAL_PRESSURE_MODERATE:
        if (profile == THERMAL_PROFILE_PERFORMANCE) {
            return 900u;
        }
        return (profile == THERMAL_PROFILE_POWER_SAVER) ? 500u : 800u;
    case THERMAL_PRESSURE_HEAVY:
        if (profile == THERMAL_PROFILE_PERFORMANCE) {
            return 650u;
        }
        return (profile == THERMAL_PROFILE_POWER_SAVER) ? 350u : 550u;
    case THERMAL_PRESSURE_CRITICAL:
        return 0u;
    }
    return 0u;
}

/* Selects the highest OPP level in ascending `sortedLevels[0..count-1]` within
 * `permille` of the maximum level, clamping at `sortedLevels[0]`. */
inline UINT32 selectOppLevel(const UINT32 *sortedLevels, UINT32 count, UINT32 permille)
{
    if (sortedLevels == 0 || count == 0u) {
        return 0u;
    }
    if (permille >= 1000u) {
        return sortedLevels[count - 1u];
    }
    if (permille == 0u) {
        return sortedLevels[0];
    }
    const UINT32 maxLevel = sortedLevels[count - 1u];
    const UINT32 cap = (UINT32)(((UINT64)maxLevel * (UINT64)permille) / 1000ULL);
    UINT32 chosen = sortedLevels[0];
    for (UINT32 i = 0u; i < count; ++i) {
        if (sortedLevels[i] <= cap) {
            chosen = sortedLevels[i];
        } else {
            break;
        }
    }
    return chosen;
}

/* ---- 5. Portable Controller (POD / zero-initialized .bss safe) ------------------------- */

class Controller {
public:
    VOID reset()
    {
        UINT8 *p = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(Controller); ++i) {
            p[i] = 0u;
        }
    }

    BOOL init(const ThermalOps *ops, DriverStage stage, UINT32 pollPeriodMs)
    {
        reset();
        if (stage == DRV_STAGE_INERT) {
            return TRUE; /* zero callbacks */
        }
        if (stage != DRV_STAGE_SURVEY && stage != DRV_STAGE_INIT &&
            stage != DRV_STAGE_ACTIVE) {
            return FALSE;
        }
        if (ops == 0 || ops->readTsensStatus == 0) {
            return FALSE;
        }

        ops_ = ops;
        stage_ = stage;
        pollPeriodMs_ = (pollPeriodMs >= 250u && pollPeriodMs <= 5000u)
                            ? pollPeriodMs
                            : 1000u;
        profile_ = THERMAL_PROFILE_BALANCED;
        ceilingArbiterInit(&gpuArbiter_, kGpuDefaultMaxKhz);

        for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
            for (UINT32 s = 0u; s < kTsensControllers[c].sensorCount; ++s) {
                qcomTsensTrackerInit(&trackers_[c][s], s);
            }
            if (ops_->readTsensSrot != 0) {
                UINT32 ver = 0u;
                UINT32 ctrl = 0u;
                (VOID)ops_->readTsensSrot(ops_->ctx, c, &ver, &ctrl);
            }
        }

        /* Stage 1..3: strictly read-only ADC SDAM header/status & SCMI status survey. */
        if (ops_->surveyAdc != 0) {
            BOOL sdamValid = FALSE;
            BOOL ee0Owned = FALSE;
            if (ops_->surveyAdc(ops_->ctx, &sdamValid, &ee0Owned) != FALSE) {
                adcSurveyed_ = TRUE;
                adcWritable_ = (sdamValid != FALSE && ee0Owned != FALSE) ? TRUE : FALSE;
            }
        }
        if (ops_->surveyScmi != 0) {
            BOOL channelFree = FALSE;
            if (ops_->surveyScmi(ops_->ctx, &channelFree) != FALSE && channelFree != FALSE) {
                scmiReady_ = TRUE;
            }
        }

        /* Stage 2..3: discover CPU SCMI OPP levels (zero LEVEL_SET in Stage 2). */
        if ((UINT32)stage_ >= (UINT32)DRV_STAGE_INIT && ops_->describeLevels != 0) {
            BOOL anyDomain = FALSE;
            for (UINT32 d = 0u; d < PIANO_THERMAL_CPU_DOMAINS; ++d) {
                UINT32 count = 0u;
                if (ops_->describeLevels(ops_->ctx, d, cpuLevels_[d],
                                         PIANO_THERMAL_MAX_OPP_LEVELS, &count) != FALSE &&
                    count > 0u) {
                    if (count > PIANO_THERMAL_MAX_OPP_LEVELS) {
                        count = PIANO_THERMAL_MAX_OPP_LEVELS;
                    }
                    sortAscending(cpuLevels_[d], count);
                    cpuLevelCount_[d] = count;
                    anyDomain = TRUE;
                }
            }
            if (anyDomain != FALSE) {
                scmiReady_ = TRUE;
            }
        }

        const UINT64 nowUs = (ops_->nowUs != 0) ? ops_->nowUs(ops_->ctx) : 0u;
        return poll(nowUs);
    }

    BOOL poll(UINT64 nowContinuousUs)
    {
        if (stage_ == DRV_STAGE_INERT || ops_ == 0 || ops_->readTsensStatus == 0) {
            return FALSE;
        }
        lastPollUs_ = nowContinuousUs;

        const UINT64 maxAgeUs = (UINT64)pollPeriodMs_ * (UINT64)kTsensMaxStalePolls * 1000ULL;
        const UINT64 maxAgeNs = maxAgeUs * 1000ULL;
        const UINT64 nowNs = (nowContinuousUs <= (0xFFFFFFFFFFFFFFFFULL / 1000ULL))
                                 ? (nowContinuousUs * 1000ULL)
                                 : 0xFFFFFFFFFFFFFFFFULL;

        pollTsens(nowContinuousUs, nowNs, maxAgeUs, maxAgeNs);
        pollAdc(nowContinuousUs, maxAgeUs);
        updatePolicy();
        publishTelemetry(nowContinuousUs);
        return TRUE;
    }

    BOOL setProfile(ThermalProfile profile)
    {
        if (stage_ != DRV_STAGE_ACTIVE) {
            return FALSE;
        }
        if ((UINT32)profile > (UINT32)THERMAL_PROFILE_PERFORMANCE) {
            return FALSE;
        }
        profile_ = profile;
        gpuCeilingKhz_ = computeGpuCeilingKhz(&gpuArbiter_, pressure_, profile_);
        applyCpuCeilings();
        return TRUE;
    }

    DriverStage stage() const { return stage_; }
    ThermalPressure pressure() const { return pressure_; }
    ThermalProfile profile() const { return profile_; }
    UINT32 gpuCeilingKhz() const { return gpuCeilingKhz_; }
    UINT32 pollPeriodMs() const { return pollPeriodMs_; }

    VOID snapshot(ThermalSnapshot *out) const
    {
        if (out == 0) {
            return;
        }
        UINT8 *zp = reinterpret_cast<UINT8 *>(out);
        for (UINTN i = 0u; i < sizeof(*out); ++i) {
            zp[i] = 0u;
        }
        out->stage = stage_;
        out->pressure = pressure_;
        out->profile = profile_;
        out->pollPeriodMs = pollPeriodMs_;

        out->hasEacc = hasEacc_;
        out->eaccMc = eaccMc_;
        out->hasPacc = hasPacc_;
        out->paccMc = paccMc_;
        out->hasGpu = hasGpu_;
        out->gpuMc = gpuMc_;
        out->hasBatt = hasBatt_;
        out->battMc = battMc_;
        out->hasXo = hasXo_;
        out->xoMc = xoMc_;

        UINT32 mask = 0u;
        for (UINT32 ch = 0u; ch < BOARD_ADC_CORE_THERM_COUNT; ++ch) {
            if (adcValid_[ch] != FALSE) {
                mask |= BIT(ch);
                out->adcMc[ch] = adcMc_[ch];
            }
        }
        out->adcValidMask = mask;

        out->gpuCeilingKhz = gpuCeilingKhz_;
        for (UINT32 d = 0u; d < PIANO_THERMAL_CPU_DOMAINS; ++d) {
            out->cpuLevelCount[d] = cpuLevelCount_[d];
            out->cpuLevelApplied[d] = cpuLevelApplied_[d];
            out->cpuTargetLevel[d] = cpuTargetLevel_[d];
        }

        out->adcSurveyed = adcSurveyed_;
        out->adcWritable = adcWritable_;
        out->scmiReady = scmiReady_;
        out->tsensBusErrors = tsensBusErrors_;
        out->tsensStaleSensors = tsensStaleSensors_;
        out->lastPollUs = lastPollUs_;
    }

private:
    struct TsensGuardCtx {
        const ThermalOps *ops;
        UINT32            ctrl;
        UINT32            busErrors;
    };

    static UINT32 guardedTsensRead(VOID *ctx, UINT32 offset)
    {
        TsensGuardCtx *g = static_cast<TsensGuardCtx *>(ctx);
        if (g == 0 || g->ops == 0 || g->ops->readTsensStatus == 0 ||
            offset < QCOM_TSENS_STATUS_BASE) {
            return 0u;
        }
        const UINT32 sensor = (offset - QCOM_TSENS_STATUS_BASE) / QCOM_TSENS_STATUS_STRIDE;
        UINT32 raw = 0u;
        if (g->ops->readTsensStatus(g->ops->ctx, g->ctrl, sensor, &raw) == FALSE) {
            return 0u;
        }
        if (raw == 0xFFFFFFFFu) {
            g->busErrors++;
        }
        /* Reject 0xFFFFFFFF bus-error words whose bit 21 looks valid. */
        if (hidTsensRawValid(raw) == FALSE) {
            return 0u;
        }
        return raw;
    }

    static VOID noopTsensWrite(VOID *ctx, UINT32 offset, UINT32 value)
    {
        (VOID)ctx;
        (VOID)offset;
        (VOID)value;
    }

    static VOID sortAscending(UINT32 *arr, UINT32 count)
    {
        for (UINT32 i = 1u; i < count; ++i) {
            const UINT32 key = arr[i];
            UINT32 j = i;
            while (j > 0u && arr[j - 1u] > key) {
                arr[j] = arr[j - 1u];
                --j;
            }
            arr[j] = key;
        }
    }

    VOID pollTsens(UINT64 nowUs, UINT64 nowNs, UINT64 maxAgeUs, UINT64 maxAgeNs)
    {
        BOOL zoneHas[QCOM_SOC_TSENS_COUNT] = {};
        INT32 zoneMaxMc[QCOM_SOC_TSENS_COUNT] = {};
        UINT32 busErrors = 0u;
        UINT32 staleSensors = 0u;

        for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
            const TsensControllerMap &map = kTsensControllers[c];
            TsensGuardCtx guard = { ops_, c, 0u };
            QcomRegIo regIo = { &guard, &Controller::guardedTsensRead,
                                &Controller::noopTsensWrite, 0 };

            for (UINT32 s = 0u; s < map.sensorCount; ++s) {
                QcomTsensReading reading = {};
                (VOID)qcomTsensTrackerUpdate(&trackers_[c][s], &regIo, 0u,
                                             nowNs, maxAgeNs, &reading);
                /* Guard backwards continuous timestamps that QcomTsens leaves valid. */
                if (reading.valid != FALSE && reading.stale == FALSE &&
                    trackers_[c][s].everValid != FALSE) {
                    const UINT64 lastUs = trackers_[c][s].lastValidNs / 1000ULL;
                    if (timeContractIsFresh(lastUs, nowUs, maxAgeUs) == FALSE) {
                        reading.valid = FALSE;
                        reading.stale = TRUE;
                    }
                }
                if (reading.stale != FALSE) {
                    staleSensors++;
                }
                if (s < map.zoneFirst || s > map.zoneLast) {
                    continue;
                }
                if (reading.valid != FALSE && reading.stale == FALSE &&
                    reading.plausible != FALSE) {
                    const INT32 mc = reading.deciC * 100;
                    if (zoneHas[c] == FALSE || mc > zoneMaxMc[c]) {
                        zoneHas[c] = TRUE;
                        zoneMaxMc[c] = mc;
                    }
                }
            }
            busErrors += guard.busErrors;
        }

        hasEacc_ = zoneHas[kEaccController];
        eaccMc_ = (hasEacc_ != FALSE) ? zoneMaxMc[kEaccController] : 0;
        hasPacc_ = zoneHas[kPaccController];
        paccMc_ = (hasPacc_ != FALSE) ? zoneMaxMc[kPaccController] : 0;
        hasGpu_ = zoneHas[kGpuController];
        gpuMc_ = (hasGpu_ != FALSE) ? zoneMaxMc[kGpuController] : 0;
        tsensBusErrors_ += busErrors;
        tsensStaleSensors_ = staleSensors;
    }

    VOID pollAdc(UINT64 nowUs, UINT64 maxAgeUs)
    {
        if ((UINT32)stage_ < (UINT32)DRV_STAGE_INIT ||
            adcSurveyed_ == FALSE || adcWritable_ == FALSE || ops_->convertAdc == 0) {
            for (UINT32 ch = 0u; ch < BOARD_ADC_CORE_THERM_COUNT; ++ch) {
                adcValid_[ch] = FALSE;
                adcMc_[ch] = 0;
            }
            hasBatt_ = FALSE;
            battMc_ = 0;
            hasXo_ = FALSE;
            xoMc_ = 0;
            return;
        }

        for (UINT32 ch = 0u; ch < BOARD_ADC_CORE_THERM_COUNT; ++ch) {
            INT32 mc = 0;
            if (ops_->convertAdc(ops_->ctx, ch, &mc) != FALSE &&
                mc >= QCOM_ADC5_MILLI_C_MIN && mc <= QCOM_ADC5_MILLI_C_MAX) {
                adcEverValid_[ch] = TRUE;
                adcValid_[ch] = TRUE;
                adcMc_[ch] = mc;
                adcLastValidUs_[ch] = nowUs;
            } else if (adcEverValid_[ch] != FALSE &&
                       timeContractIsFresh(adcLastValidUs_[ch], nowUs, maxAgeUs) != FALSE) {
                adcValid_[ch] = TRUE;
            } else {
                adcValid_[ch] = FALSE;
                adcMc_[ch] = 0;
            }
        }

        hasBatt_ = adcValid_[kAdcBattIndex];
        battMc_ = (hasBatt_ != FALSE) ? adcMc_[kAdcBattIndex] : 0;
        hasXo_ = adcValid_[kAdcXoIndex];
        xoMc_ = (hasXo_ != FALSE) ? adcMc_[kAdcXoIndex] : 0;
    }

    VOID updatePolicy()
    {
        BOOL hasSoc = FALSE;
        INT32 hotSocMc = 0;

        if (hasEacc_ != FALSE) {
            hasSoc = TRUE;
            hotSocMc = eaccMc_;
        }
        if (hasPacc_ != FALSE && (hasSoc == FALSE || paccMc_ > hotSocMc)) {
            hasSoc = TRUE;
            hotSocMc = paccMc_;
        }
        if (hasGpu_ != FALSE && (hasSoc == FALSE || gpuMc_ > hotSocMc)) {
            hasSoc = TRUE;
            hotSocMc = gpuMc_;
        }

        if ((UINT32)stage_ >= (UINT32)DRV_STAGE_ACTIVE) {
            socPressure_ = stepSocPressure(socPressure_, hotSocMc, hasSoc);
            xoPressure_ = stepXoPressure(xoPressure_, xoMc_, hasXo_);
            pressure_ = ((UINT32)socPressure_ >= (UINT32)xoPressure_)
                            ? socPressure_
                            : xoPressure_;
        } else {
            socPressure_ = THERMAL_PRESSURE_NORMAL;
            xoPressure_ = THERMAL_PRESSURE_NORMAL;
            pressure_ = THERMAL_PRESSURE_NORMAL;
        }

        gpuCeilingKhz_ = computeGpuCeilingKhz(&gpuArbiter_, pressure_, profile_);
        if (stage_ == DRV_STAGE_ACTIVE) {
            applyCpuCeilings();
        }
    }

    VOID applyCpuCeilings()
    {
        if (stage_ != DRV_STAGE_ACTIVE || scmiReady_ == FALSE || ops_->setLevel == 0) {
            return;
        }
        const UINT32 permille = cpuCeilingPermille(pressure_, profile_);
        for (UINT32 d = 0u; d < PIANO_THERMAL_CPU_DOMAINS; ++d) {
            if (cpuLevelCount_[d] == 0u) {
                continue;
            }
            const UINT32 target = selectOppLevel(cpuLevels_[d], cpuLevelCount_[d], permille);
            cpuTargetLevel_[d] = target;
            if (cpuLevelApplied_[d] == FALSE || cpuAppliedLevel_[d] != target) {
                if (ops_->setLevel(ops_->ctx, d, target) != FALSE) {
                    cpuLevelApplied_[d] = TRUE;
                    cpuAppliedLevel_[d] = target;
                }
            }
        }
    }

    VOID publishTelemetry(UINT64 nowUs)
    {
        telemetryPublishThermal(eaccMc_, hasEacc_, paccMc_, hasPacc_,
                                gpuMc_, hasGpu_, battMc_, hasBatt_, nowUs);
    }

    const ThermalOps *ops_;
    QcomTsensTracker  trackers_[QCOM_SOC_TSENS_COUNT][QCOM_TSENS_MAX_SENSORS];
    CeilingArbiter    gpuArbiter_;

    BOOL              adcEverValid_[BOARD_ADC_CORE_THERM_COUNT];
    BOOL              adcValid_[BOARD_ADC_CORE_THERM_COUNT];
    INT32             adcMc_[BOARD_ADC_CORE_THERM_COUNT];
    UINT64            adcLastValidUs_[BOARD_ADC_CORE_THERM_COUNT];

    UINT32            cpuLevels_[PIANO_THERMAL_CPU_DOMAINS][PIANO_THERMAL_MAX_OPP_LEVELS];
    UINT32            cpuLevelCount_[PIANO_THERMAL_CPU_DOMAINS];
    BOOL              cpuLevelApplied_[PIANO_THERMAL_CPU_DOMAINS];
    UINT32            cpuAppliedLevel_[PIANO_THERMAL_CPU_DOMAINS];
    UINT32            cpuTargetLevel_[PIANO_THERMAL_CPU_DOMAINS];

    DriverStage       stage_;
    ThermalPressure   socPressure_;
    ThermalPressure   xoPressure_;
    ThermalPressure   pressure_;
    ThermalProfile    profile_;
    UINT32            pollPeriodMs_;
    UINT32            gpuCeilingKhz_;

    BOOL              hasEacc_;
    INT32             eaccMc_;
    BOOL              hasPacc_;
    INT32             paccMc_;
    BOOL              hasGpu_;
    INT32             gpuMc_;
    BOOL              hasBatt_;
    INT32             battMc_;
    BOOL              hasXo_;
    INT32             xoMc_;

    BOOL              adcSurveyed_;
    BOOL              adcWritable_;
    BOOL              scmiReady_;
    UINT32            tsensBusErrors_;
    UINT32            tsensStaleSensors_;
    UINT64            lastPollUs_;
};

} /* namespace pianothermal */

#endif /* PIANO_THERMAL_POLICY_H */
