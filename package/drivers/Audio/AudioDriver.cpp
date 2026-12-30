/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioDriver.cpp — L3 audio driver: stage ladder, read-only survey, read-only ADSP
 * client, amplifier/preset bring-up, SPF probe, PRM-gated LPASS access and the
 * bounded 128-entry ring ledger.
 *
 * Safety invariants:
 *   - no DSP power/clock/rail write exists in this file (the only ADSP operations are
 *     an injected health snapshot read and GPR packet send/receive);
 *   - AudioDriverDspSend() checks adspHealthIsUsable() immediately before every send
 *     and latches fail-closed on any anomaly (zero further DSP sends, amplifiers
 *     muted/powered down/reset low);
 *   - stage 1 reads only main TLMM (14 pads) and the Apps SMMU global page; the VA
 *     macro and LPI TLMM windows are never accessed until PRM clocks are confirmed.
 *
 * Zero heap, zero static constructors, no floating point.
 */
#include "types.h"
#include "AudioDriver.h"
#include "SmmuMap.h"

namespace {

constexpr UINT32 kPresetBufferBytes = AUDIO_AMP_PRESET_MAX_BYTES;
constexpr UINT64 kSpfAnswerTimeoutUs = 100000ULL;
constexpr UINT32 kSpfDrainPerPoll = 4u;
constexpr UINT32 kSpfTimeoutRetries = 3u;

/* Static staging buffer for the runtime preset (never compiled in). */
UINT8 gPresetBuffer[kPresetBufferBytes];

struct AudioDriverState {
    AudioPlatformOps ops;
    BOOL             opsBound;
    DriverStage      stage;
    BOOL             initialized;
    AudioSurvey      survey;
    AudioAmps        amps;
    AudioReachTdmPlan plan;
    BOOL             planValid;
    QcomGprSpfProbe  spf;
    BOOL             spfSupported;
    BOOL             spfInitialized;
    BOOL             spfReady;
    BOOL             spfHaveSent;
    UINT64           lastSpfSentUs;
    BOOL             adspHealthUsable;
    BOOL             toneEnabled;
    UINT32           rotation;
    BOOL             faultLatched;
    UINT32           faultReason;
    UINT32           dspCommands;
    UINT32           dspRejected;
    UINT32           healthChecks;
    UINT32           vaAccesses;
    UINT32           lpiAccesses;
    BOOL             prmClocksConfirmed;
    UINT32           pollCount;
};

AudioDriverState gAudio;
AudioLedger gLedger;

UINT64 NowUs(VOID)
{
    if (gAudio.ops.nowUs != nullptr) {
        return gAudio.ops.nowUs(gAudio.ops.ctx);
    }
    return 0u;
}

/* Bounded ring, zero heap. `written` and `overwritten` are monotonic atomics; only
 * numeric metadata is stored, never PCM bytes. */
VOID LedgerRecord(UINT16 kind, UINT16 slot, UINT32 a, UINT32 b, UINT32 c)
{
    AudioLedger *ledger = &gLedger;
    const UINT32 seq = __atomic_add_fetch(&ledger->written, 1u, __ATOMIC_RELAXED);
    const UINT32 index = (seq - 1u) % AUDIO_LEDGER_ENTRIES;
    AudioLedgerEntry *entry = &ledger->entries[index];

    entry->seq = seq;
    entry->timeUs = NowUs();
    entry->kind = kind;
    entry->slot = slot;
    entry->a = a;
    entry->b = b;
    entry->c = c;
    if (seq > AUDIO_LEDGER_ENTRIES) {
        (VOID)__atomic_add_fetch(&ledger->overwritten, 1u, __ATOMIC_RELAXED);
    }
}

VOID DriverDelayMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    if (gAudio.ops.delayMs != nullptr && ms != 0u) {
        gAudio.ops.delayMs(gAudio.ops.ctx, ms);
    }
}

INT32 DriverResetSet(VOID *ctx, UINT32 slot, BOOL release)
{
    (VOID)ctx;
    if (gAudio.ops.resetSet == nullptr) {
        return -1;
    }
    return gAudio.ops.resetSet(gAudio.ops.ctx, slot, release);
}

VOID LatchFault(UINT32 reason)
{
    if (gAudio.faultLatched != (BOOL)0) {
        return;
    }
    gAudio.faultLatched = (BOOL)1;
    gAudio.faultReason = reason;
    gAudio.spfReady = (BOOL)0;
    LedgerRecord(AUDIO_LEDGER_FAIL_SAFE, 0, reason, 0u, gAudio.dspCommands);
    if (gAudio.amps.initialized != (BOOL)0) {
        (VOID)audioAmpsFailSafe(&gAudio.amps);
        LedgerRecord(AUDIO_LEDGER_FAIL_SAFE_DONE, 0,
                     gAudio.amps.resetErrors, gAudio.amps.offErrors, 0u);
    }
}

BOOL CheckHealth(VOID)
{
    AdspHealthSnapshot snapshot;
    UINT8 *p = (UINT8 *)&snapshot;
    UINTN i;
    BOOL ok;

    if (gAudio.faultLatched != (BOOL)0) {
        return (BOOL)0;
    }
    if (gAudio.ops.adspHealth == nullptr) {
        gAudio.adspHealthUsable = (BOOL)0;
        LedgerRecord(AUDIO_LEDGER_HEALTH_FAULT, 0, AUDIO_FAULT_ADSP_HEALTH_UNAVAILABLE,
                     0u, 0u);
        LatchFault(AUDIO_FAULT_ADSP_HEALTH_UNAVAILABLE);
        return (BOOL)0;
    }
    for (i = 0u; i < sizeof(snapshot); ++i) {
        p[i] = 0u;
    }
    gAudio.healthChecks++;
    ok = gAudio.ops.adspHealth(gAudio.ops.ctx, &snapshot);
    if (ok == (BOOL)0 || adspHealthIsUsable(&snapshot) == (BOOL)0) {
        gAudio.adspHealthUsable = (BOOL)0;
        LedgerRecord(AUDIO_LEDGER_HEALTH_FAULT, 0,
                     (ok != (BOOL)0) ? 1u : 0u, (UINT32)snapshot.fatal,
                     snapshot.fatalReports);
        LatchFault(AUDIO_FAULT_ADSP_HEALTH_UNUSABLE);
        return (BOOL)0;
    }
    if (gAudio.adspHealthUsable == (BOOL)0) {
        LedgerRecord(AUDIO_LEDGER_HEALTH_OK, 0, (UINT32)snapshot.stage,
                     snapshot.linkGeneration, (UINT32)snapshot.dspUp);
    }
    gAudio.adspHealthUsable = (BOOL)1;
    return (BOOL)1;
}

/* The ONLY path that hands a packet to the ADSP. It re-checks health and the latch
 * immediately before the send, so a health anomaly can never be followed by another
 * DSP command. */
BOOL DspSend(const UINT8 *data, UINT32 length)
{
    INT32 rc;

    if (gAudio.faultLatched != (BOOL)0) {
        gAudio.dspRejected++;
        LedgerRecord(AUDIO_LEDGER_DSP_REJECT, 0, 1u, length, gAudio.dspRejected);
        return (BOOL)0;
    }
    if (CheckHealth() == (BOOL)0) {
        gAudio.dspRejected++;
        LedgerRecord(AUDIO_LEDGER_DSP_REJECT, 0, 2u, length, gAudio.dspRejected);
        return (BOOL)0;
    }
    if (gAudio.ops.gprSend == nullptr) {
        gAudio.dspRejected++;
        return (BOOL)0;
    }
    rc = gAudio.ops.gprSend(gAudio.ops.ctx, data, length);
    if (rc != 0) {
        gAudio.dspRejected++;
        LedgerRecord(AUDIO_LEDGER_DSP_REJECT, 0, 3u, length, (UINT32)rc);
        return (BOOL)0;
    }
    gAudio.dspCommands++;
    return (BOOL)1;
}

VOID SpfPump(VOID)
{
    UINT32 drained = 0u;

    if (gAudio.spfSupported == (BOOL)0 || gAudio.spfInitialized == (BOOL)0) {
        return;
    }
    if (gAudio.faultLatched != (BOOL)0) {
        return;
    }
    if (CheckHealth() == (BOOL)0) {
        return;
    }
    if (gAudio.ops.gprReceive != nullptr) {
        while (drained < kSpfDrainPerPoll) {
            UINT8 packet[QCOM_GPR_MAX_PACKET];
            UINT32 length = 0u;
            INT32 got;
            INT32 result;

            got = gAudio.ops.gprReceive(gAudio.ops.ctx, packet,
                                        (UINT32)sizeof(packet), &length);
            if (got <= 0) {
                break;
            }
            drained++;
            if (length == 0u || length > QCOM_GPR_MAX_PACKET) {
                continue;
            }
            result = audioReachSpfReceive(&gAudio.spf, packet, length);
            LedgerRecord(AUDIO_LEDGER_SPF_RECV, 0, (UINT32)result, length,
                         gAudio.spf.lastStatus);
            if (gAudio.spf.state == QcomGprSpfReady) {
                if (gAudio.spfReady == (BOOL)0) {
                    gAudio.spfReady = (BOOL)1;
                    LedgerRecord(AUDIO_LEDGER_SPF_READY, 0, gAudio.spf.answers,
                                 gAudio.spf.token, 0u);
                }
            }
        }
    }
    if (gAudio.spf.state == QcomGprSpfReady) {
        gAudio.spfReady = (BOOL)1;
        return;
    }
    if (gAudio.spf.state == QcomGprSpfWaiting) {
        const UINT64 now = NowUs();
        if (gAudio.spfHaveSent == (BOOL)0 || now == 0u ||
            now - gAudio.lastSpfSentUs < kSpfAnswerTimeoutUs) {
            return;
        }
        (VOID)audioReachSpfTimeout(&gAudio.spf);
        LedgerRecord(AUDIO_LEDGER_SPF_TIMEOUT, 0, gAudio.spf.timeouts,
                     gAudio.spf.token, 0u);
    }
    if (gAudio.spf.state == QcomGprSpfIdle) {
        UINT8 header[QCOM_GPR_HEADER_BYTES];
        const UINT32 length = audioReachSpfNext(&gAudio.spf, header);

        if (length != 0u) {
            if (DspSend(header, length) != (BOOL)0) {
                gAudio.spfHaveSent = (BOOL)1;
                gAudio.lastSpfSentUs = NowUs();
                LedgerRecord(AUDIO_LEDGER_SPF_SEND, 0, gAudio.spf.token, length,
                             gAudio.spf.queries);
            }
        }
    }
}

VOID ResetSurvey(VOID)
{
    UINT8 *p = (UINT8 *)&gAudio.survey;
    UINTN i;
    for (i = 0u; i < sizeof(gAudio.survey); ++i) {
        p[i] = 0u;
    }
}

inline UINT32 ReadTlmm32(const volatile UINT8 *base, UINT32 offset)
{
    return *(const volatile UINT32 *)(const volatile VOID *)(base + offset);
}

VOID SurveyReadOnly(VOID)
{
    UINT32 i;

    ResetSurvey();
    if (gAudio.ops.mmio.tlmmBase != nullptr &&
        gAudio.ops.mmio.tlmmSize >= AUDIO_MIN_TLMM_WINDOW) {
        for (i = 0u; i < AUDIO_HW_PIN_COUNT; ++i) {
            const UINT32 offset = AUDIO_TLMM_GPIO_OFFSET +
                                  kAudioHwPins[i].gpio * BOARD_TLMM_GPIO_STRIDE;
            AudioPinSurvey *pin = &gAudio.survey.pins[i];

            if (offset > gAudio.ops.mmio.tlmmSize ||
                (gAudio.ops.mmio.tlmmSize - offset) < AUDIO_TLMM_PIN_BYTES) {
                continue;
            }
            pin->gpio = kAudioHwPins[i].gpio;
            pin->cfg = ReadTlmm32(gAudio.ops.mmio.tlmmBase, offset);
            pin->io = ReadTlmm32(gAudio.ops.mmio.tlmmBase, offset + 4u);
            pin->read = (BOOL)1;
            gAudio.survey.tlmmReads += 2u;
        }
    }
    if (gAudio.ops.mmio.smmuBase != nullptr &&
        gAudio.ops.mmio.smmuSize >= AUDIO_MIN_SMMU_WINDOW) {
        volatile UINT8 *smmu = gAudio.ops.mmio.smmuBase;
        UINT32 smrCount;

        gAudio.survey.smmuIdr0 = ReadTlmm32(smmu, AUDIO_SMMU_REG_IDR0);
        gAudio.survey.smmuIdr1 = ReadTlmm32(smmu, AUDIO_SMMU_REG_IDR1);
        gAudio.survey.smmuIdr2 = ReadTlmm32(smmu, AUDIO_SMMU_REG_IDR2);
        gAudio.survey.smmuReads += 3u;
        smrCount = gAudio.survey.smmuIdr0 & 0xFFu;
        if (smrCount > AUDIO_SMMU_MAX_SMR) {
            smrCount = AUDIO_SMMU_MAX_SMR;
        }
        gAudio.survey.smmuSmrCount = smrCount;
        for (i = 0u; i < smrCount; ++i) {
            const UINT32 smr = ReadTlmm32(smmu, AUDIO_SMMU_REG_SMR_BASE + 4u * i);
            const UINT32 s2cr = ReadTlmm32(smmu, AUDIO_SMMU_REG_S2CR_BASE + 4u * i);
            gAudio.survey.smmuReads += 2u;
            if ((smr & AUDIO_SMMU_SMR_VALID) == 0u) {
                continue;
            }
            const UINT16 sid = (UINT16)(smr & AUDIO_SMMU_SMR_SID_MASK);
            const UINT16 mask = (UINT16)((smr >> AUDIO_SMMU_SMR_MASK_SHIFT) & AUDIO_SMMU_SMR_SID_MASK);
            if (gAudio.survey.streamA.present == (BOOL)0 &&
                boardSmmuStreamsOverlap(sid, mask, AUDIO_SMMU_SID_A,
                                        AUDIO_SMMU_MASK_A) != (BOOL)0) {
                gAudio.survey.streamA.present = (BOOL)1;
                gAudio.survey.streamA.slot = i;
                gAudio.survey.streamA.smr = smr;
                gAudio.survey.streamA.s2cr = s2cr;
            }
            if (gAudio.survey.streamB.present == (BOOL)0 &&
                boardSmmuStreamsOverlap(sid, mask, AUDIO_SMMU_SID_B,
                                        AUDIO_SMMU_MASK_B) != (BOOL)0) {
                gAudio.survey.streamB.present = (BOOL)1;
                gAudio.survey.streamB.slot = i;
                gAudio.survey.streamB.smr = smr;
                gAudio.survey.streamB.s2cr = s2cr;
            }
        }
    }
    gAudio.survey.valid = (gAudio.survey.tlmmReads != 0u &&
                           gAudio.survey.smmuReads != 0u) ? (BOOL)1 : (BOOL)0;
}

BOOL ReadGated32(volatile UINT8 *base, UINT32 size, UINT32 offset, UINT32 *out,
                 UINT32 *counter, UINT16 kind)
{
    if (!gAudio.initialized || gAudio.stage < DRV_STAGE_INIT) {
        return (BOOL)0;
    }
    if (gAudio.prmClocksConfirmed == (BOOL)0) {
        LedgerRecord((kind == AUDIO_LEDGER_VA_ACCESS) ? AUDIO_LEDGER_VA_BLOCKED
                                                      : AUDIO_LEDGER_LPI_BLOCKED,
                     0, offset, 0u, 0u);
        return (BOOL)0;
    }
    if (base == nullptr || out == nullptr || (offset & 3u) != 0u || size < 4u ||
        offset > size - 4u) {
        return (BOOL)0;
    }
    *out = ReadTlmm32(base, offset);
    if (counter != nullptr) {
        (*counter)++;
    }
    LedgerRecord(kind, 0, offset, *out, 0u);
    return (BOOL)1;
}

VOID Stage2Init(VOID)
{
    AudioAmpBus bus;
    AudioAmpsIo ampsIo;
    UINT32 gain;
    UINT32 ceiling;
    UINT32 presetSize = 0u;
    INT32 rc;

    gain = featureGetParam(FEATURE_PARAM_AUDIO_GAIN);
    ceiling = featureGetParam(FEATURE_PARAM_AUDIO_CEILING);
    gAudio.toneEnabled = (featureGetParam(FEATURE_PARAM_AUDIO_TONE) == 1u)
                             ? (BOOL)1 : (BOOL)0;
    if (gAudio.ops.speakerRotation != nullptr) {
        gAudio.rotation = gAudio.ops.speakerRotation(gAudio.ops.ctx);
    }
    gAudio.planValid = (audioReachTdmPlanInit(&gAudio.plan, gain, ceiling,
                                              (UINT32)gAudio.toneEnabled,
                                              gAudio.rotation) == 0)
                           ? (BOOL)1 : (BOOL)0;
    LedgerRecord(AUDIO_LEDGER_PLAN, 0, gAudio.plan.gain, gAudio.plan.ceilingDb,
                 (UINT32)gAudio.plan.toneEnabled);

    UINT8 *busBytes = (UINT8 *)&bus;
    UINTN bi;
    for (bi = 0u; bi < sizeof(bus); ++bi) {
        busBytes[bi] = 0u;
    }
    if (gAudio.ops.i2cBus != nullptr) {
        (VOID)audioAmpBusInitBitI2c(&bus, gAudio.ops.i2cBus);
    } else if (gAudio.ops.i2cTransfer != nullptr) {
        (VOID)audioAmpBusInit(&bus, gAudio.ops.i2cTransfer, gAudio.ops.delayUs,
                              gAudio.ops.ctx);
    }
    UINT8 *ioBytes = (UINT8 *)&ampsIo;
    UINTN ii;
    for (ii = 0u; ii < sizeof(ampsIo); ++ii) {
        ioBytes[ii] = 0u;
    }
    ampsIo.ctx = nullptr;
    ampsIo.resetSet = &DriverResetSet;
    ampsIo.delayMs = &DriverDelayMs;
    audioAmpsInit(&gAudio.amps, &ampsIo, &bus);

    /* Health is checked before any amplifier is probed or any DSP command is built. */
    if (CheckHealth() == (BOOL)0) {
        return;
    }

    rc = audioAmpsProbe(&gAudio.amps);
    LedgerRecord(AUDIO_LEDGER_AMP_PROBE, 0, gAudio.amps.presentMask,
                 (UINT32)rc, gAudio.amps.resetErrors);
    if (rc != AUDIO_AMP_OK) {
        LatchFault(AUDIO_FAULT_AMP_PROBE);
        return;
    }

    if (gAudio.ops.loadPreset == nullptr) {
        rc = 1;
    } else {
        rc = gAudio.ops.loadPreset(gAudio.ops.ctx, AUDIO_AMP_PRESET_PATH,
                                   gPresetBuffer, (UINT32)sizeof(gPresetBuffer),
                                   &presetSize);
    }
    if (rc != 0 || presetSize == 0u) {
        LedgerRecord(AUDIO_LEDGER_PRESET, 0, (UINT32)rc, presetSize, 1u);
        LatchFault(AUDIO_FAULT_PRESET);
        return;
    }
    rc = audioAmpsLoadPreset(&gAudio.amps, gPresetBuffer, presetSize);
    LedgerRecord(AUDIO_LEDGER_PRESET, 0, (UINT32)rc, presetSize,
                 (UINT32)gAudio.amps.presetVerdict);
    if (rc != AUDIO_AMP_OK) {
        LatchFault(AUDIO_FAULT_PRESET);
        return;
    }

    if (gAudio.ops.gprSend != nullptr) {
        gAudio.spfSupported = (BOOL)1;
        audioReachSpfInit(&gAudio.spf, AUDIO_GPR_PORT_APM, kSpfTimeoutRetries);
        gAudio.spfInitialized = (BOOL)1;
    }
    SpfPump();
}

VOID ClearCore(VOID)
{
    UINT8 *p = (UINT8 *)&gAudio;
    UINTN i;
    for (i = 0u; i < sizeof(gAudio); ++i) {
        p[i] = 0u;
    }
}

} /* namespace */

VOID audio_bind_ops(const AudioPlatformOps *ops)
{
    ClearCore();
    if (ops != nullptr) {
        gAudio.ops = *ops;
        gAudio.opsBound = (BOOL)1;
    } else {
        gAudio.opsBound = (BOOL)0;
    }
}

BOOL audio_init(VOID)
{
    AudioPlatformOps savedOps;
    BOOL bound = gAudio.opsBound;
    DriverStage stage = featureGetStage(FEATURE_SW_AUDIO);
    UINT8 *sp = (UINT8 *)&savedOps;
    UINTN i;

    for (i = 0u; i < sizeof(savedOps); ++i) {
        sp[i] = 0u;
    }
    if (bound != (BOOL)0) {
        savedOps = gAudio.ops;
    }
    ClearCore();
    if (bound != (BOOL)0) {
        gAudio.ops = savedOps;
        gAudio.opsBound = (BOOL)1;
    }
    gAudio.stage = stage;
    LedgerRecord(AUDIO_LEDGER_INIT, 0, (UINT32)stage, 0u, 0u);

    if (stage == DRV_STAGE_INERT) {
        gAudio.initialized = (BOOL)1;
        LedgerRecord(AUDIO_LEDGER_STAGE, 0, (UINT32)stage, 0u, 0u);
        return (BOOL)1;
    }
    if (gAudio.opsBound == (BOOL)0) {
        return (BOOL)0;
    }
    if (gAudio.ops.mmio.tlmmBase == nullptr ||
        gAudio.ops.mmio.tlmmSize < AUDIO_MIN_TLMM_WINDOW ||
        gAudio.ops.mmio.smmuBase == nullptr ||
        gAudio.ops.mmio.smmuSize < AUDIO_MIN_SMMU_WINDOW) {
        return (BOOL)0;
    }
    SurveyReadOnly();
    gAudio.initialized = (BOOL)1;
    LedgerRecord(AUDIO_LEDGER_SURVEY, 0, gAudio.survey.tlmmReads,
                 gAudio.survey.smmuReads,
                 (UINT32)((gAudio.survey.streamA.present ? 1u : 0u) |
                          (gAudio.survey.streamB.present ? 2u : 0u)));
    if (stage >= DRV_STAGE_INIT) {
        Stage2Init();
    }
    LedgerRecord(AUDIO_LEDGER_STAGE, 0, (UINT32)stage,
                 gAudio.faultLatched, (UINT32)gAudio.spfReady);
    return (BOOL)1;
}

VOID audio_reset(VOID)
{
    /* Ledger is deliberately preserved (monotonic counters); no hardware access. */
    LedgerRecord(AUDIO_LEDGER_RESET, 0, (UINT32)gAudio.stage,
                 gAudio.faultLatched, gAudio.dspCommands);
    ClearCore();
}

DriverStage audio_stage(VOID)
{
    return gAudio.stage;
}

BOOL audio_survey(AudioSurvey *out)
{
    if (out == nullptr) {
        return (BOOL)0;
    }
    *out = gAudio.survey;
    return gAudio.survey.valid;
}

BOOL audio_get_status(AudioDriverStatus *out)
{
    if (out == nullptr) {
        return (BOOL)0;
    }
    UINT8 *p = (UINT8 *)out;
    UINTN i;
    for (i = 0u; i < sizeof(*out); ++i) {
        p[i] = 0u;
    }
    out->stage = (UINT32)gAudio.stage;
    out->initialized = gAudio.initialized;
    out->opsBound = gAudio.opsBound;
    out->faultLatched = gAudio.faultLatched;
    out->faultReason = gAudio.faultReason;
    out->adspHealthUsable = gAudio.adspHealthUsable;
    out->toneEnabled = gAudio.toneEnabled;
    out->ampProbeOk = (gAudio.amps.initialized != (BOOL)0 &&
                       gAudio.amps.presentMask == 0x0Fu) ? (BOOL)1 : (BOOL)0;
    out->presetLoaded = (gAudio.amps.initialized != (BOOL)0 &&
                         gAudio.amps.configuredMask == 0x0Fu) ? (BOOL)1 : (BOOL)0;
    out->ampPresentMask = gAudio.amps.presentMask;
    out->ampConfiguredMask = gAudio.amps.configuredMask;
    out->ampResetErrors = gAudio.amps.resetErrors;
    out->ampOffErrors = gAudio.amps.offErrors;
    out->presetBytes = gAudio.amps.presetBytes;
    out->presetVerdict = gAudio.amps.presetVerdict;
    out->planValid = gAudio.planValid;
    out->plan = gAudio.plan;
    out->spfSupported = gAudio.spfSupported;
    out->spfInitialized = gAudio.spfInitialized;
    out->spfReady = gAudio.spfReady;
    out->spfState = gAudio.spf.state;
    out->spfQueries = gAudio.spf.queries;
    out->spfAnswers = gAudio.spf.answers;
    out->spfErrors = gAudio.spf.errors;
    out->dspCommands = gAudio.dspCommands;
    out->dspRejected = gAudio.dspRejected;
    out->healthChecks = gAudio.healthChecks;
    out->vaAccesses = gAudio.vaAccesses;
    out->lpiAccesses = gAudio.lpiAccesses;
    out->prmClocksConfirmed = gAudio.prmClocksConfirmed;
    out->rotation = gAudio.rotation;
    out->ledgerWritten = __atomic_load_n(&gLedger.written, __ATOMIC_RELAXED);
    out->ledgerOverwritten = __atomic_load_n(&gLedger.overwritten, __ATOMIC_RELAXED);
    out->active = (gAudio.stage == DRV_STAGE_ACTIVE && gAudio.initialized != (BOOL)0 &&
                   gAudio.faultLatched == (BOOL)0 && out->ampProbeOk != (BOOL)0 &&
                   out->presetLoaded != (BOOL)0 && gAudio.planValid != (BOOL)0 &&
                   gAudio.spfSupported != (BOOL)0 && gAudio.spfReady != (BOOL)0 &&
                   gAudio.adspHealthUsable != (BOOL)0)
                      ? (BOOL)1 : (BOOL)0;
    return (BOOL)1;
}

BOOL audio_poll(VOID)
{
    if (gAudio.initialized == (BOOL)0) {
        return (BOOL)0;
    }
    if (gAudio.stage == DRV_STAGE_INERT) {
        return (BOOL)1;
    }
    gAudio.pollCount++;
    LedgerRecord(AUDIO_LEDGER_POLL, 0, (UINT32)gAudio.stage,
                 gAudio.faultLatched, gAudio.spfReady);
    if (gAudio.faultLatched != (BOOL)0) {
        return (BOOL)0;
    }
    if (gAudio.stage >= DRV_STAGE_INIT) {
        UINT32 rotation;
        if (CheckHealth() == (BOOL)0) {
            return (BOOL)0;
        }
        rotation = gAudio.rotation;
        if (gAudio.ops.speakerRotation != nullptr) {
            rotation = gAudio.ops.speakerRotation(gAudio.ops.ctx);
        }
        if (rotation != gAudio.rotation) {
            gAudio.rotation = rotation;
            gAudio.plan.rotationQuarter = audioReachRotationQuarterTurns(rotation);
            audioReachChannelRemap(rotation, gAudio.plan.channelForSlot);
            LedgerRecord(AUDIO_LEDGER_ROTATION, 0, rotation,
                         gAudio.plan.rotationQuarter,
                         (UINT32)gAudio.plan.channelForSlot[0] |
                             ((UINT32)gAudio.plan.channelForSlot[1] << 8) |
                             ((UINT32)gAudio.plan.channelForSlot[2] << 16) |
                             ((UINT32)gAudio.plan.channelForSlot[3] << 24));
        }
        SpfPump();
    }
    return (BOOL)1;
}

VOID audio_fail_safe(VOID)
{
    if (gAudio.faultLatched != (BOOL)0) {
        return;
    }
    gAudio.faultLatched = (BOOL)1;
    gAudio.faultReason = AUDIO_FAULT_MANUAL;
    gAudio.spfReady = (BOOL)0;
    LedgerRecord(AUDIO_LEDGER_FAIL_SAFE, 0, AUDIO_FAULT_MANUAL, 0u,
                 gAudio.dspCommands);
    if (gAudio.amps.initialized != (BOOL)0) {
        (VOID)audioAmpsFailSafe(&gAudio.amps);
        LedgerRecord(AUDIO_LEDGER_FAIL_SAFE_DONE, 0, gAudio.amps.resetErrors,
                     gAudio.amps.offErrors, 0u);
    }
}

VOID audio_driver_prm_confirm(BOOL confirmed)
{
    if (gAudio.initialized == (BOOL)0 || gAudio.stage < DRV_STAGE_INIT) {
        return;
    }
    gAudio.prmClocksConfirmed = confirmed;
    LedgerRecord(AUDIO_LEDGER_PRM_CONFIRM, 0, (UINT32)confirmed,
                 gAudio.vaAccesses, gAudio.lpiAccesses);
}

INT32 audio_driver_va_read32(UINT32 offset, UINT32 *out)
{
    if (!ReadGated32(gAudio.ops.mmio.vaMacroBase, gAudio.ops.mmio.vaMacroSize,
                     offset, out, &gAudio.vaAccesses, AUDIO_LEDGER_VA_ACCESS)) {
        return (gAudio.initialized != (BOOL)0 && gAudio.stage >= DRV_STAGE_INIT &&
                gAudio.prmClocksConfirmed != (BOOL)0)
                   ? AUDIO_DRIVER_ERR_ARG
                   : AUDIO_DRIVER_ERR_NOT_READY;
    }
    return AUDIO_DRIVER_OK;
}

INT32 audio_driver_lpi_read32(UINT32 offset, UINT32 *out)
{
    if (!ReadGated32(gAudio.ops.mmio.lpiTlmmBase, gAudio.ops.mmio.lpiTlmmSize,
                     offset, out, &gAudio.lpiAccesses, AUDIO_LEDGER_LPI_ACCESS)) {
        return (gAudio.initialized != (BOOL)0 && gAudio.stage >= DRV_STAGE_INIT &&
                gAudio.prmClocksConfirmed != (BOOL)0)
                   ? AUDIO_DRIVER_ERR_ARG
                   : AUDIO_DRIVER_ERR_NOT_READY;
    }
    return AUDIO_DRIVER_OK;
}

const AudioLedger *audio_driver_ledger(VOID)
{
    return &gLedger;
}
