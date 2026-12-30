/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioReach.cpp — GPR packet builders, APM/PRM single-step sequencer with reverse
 * unwind, rotation remap, TDM plan and integer-only limiter.
 *
 * The wire codec is L1 Qcom's qcomGprEncode/Decode/Spf*; this file only composes the
 * AudioReach payloads around those packets. no I/O, no heap, no float.
 */
#include "types.h"
#include "AudioReach.h"
#include "AudioHardware.h"

namespace {

constexpr UINT32 kCmdHeaderBytes = 16u;
constexpr UINT32 kParamHeaderBytes = 16u;
constexpr UINT32 kParamSgList = 0x08001005u;
constexpr UINT32 kParamHwClock = 0x0800102Cu;

inline VOID Put16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
}

inline VOID Put32(UINT8 *p, UINT32 v)
{
    Put16(p, v);
    Put16(p + 2u, v >> 16);
}

inline UINT32 Le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) |
           ((UINT32)p[3] << 24);
}

/* Small bounded writer for AudioReach parameter blocks. */
struct Writer {
    UINT8 *p;
    UINT32 n;
    UINT32 cap;
    BOOL bad;
};

VOID WPut8(Writer *w, UINT32 v)
{
    if (w->n + 1u > w->cap) {
        w->bad = (BOOL)1;
        return;
    }
    w->p[w->n++] = (UINT8)v;
}

VOID WPut16(Writer *w, UINT32 v)
{
    WPut8(w, v & 0xFFu);
    WPut8(w, (v >> 8) & 0xFFu);
}

VOID WPut32(Writer *w, UINT32 v)
{
    WPut16(w, v & 0xFFFFu);
    WPut16(w, (v >> 16) & 0xFFFFu);
}

VOID WPadTo(Writer *w, UINT32 end)
{
    while (w->bad == (BOOL)0 && w->n < end) {
        WPut8(w, 0u);
    }
}

VOID WSet32(Writer *w, UINT32 at, UINT32 v)
{
    if (at + 4u <= w->n) {
        Put32(w->p + at, v);
    }
}

UINT32 WAlign8(UINT32 v)
{
    return (v + 7u) & ~7u;
}

/* AudioReach command header: 16 bytes, the payload byte count at offset 12. */
UINT32 WCmdBegin(Writer *w)
{
    const UINT32 at = w->n;
    WPut32(w, 0u);
    WPut32(w, 0u);
    WPut32(w, 0u);
    WPut32(w, 0u);
    return at;
}

VOID WCmdEnd(Writer *w, UINT32 at)
{
    WSet32(w, at + 12u, w->n - at - kCmdHeaderBytes);
}

UINT32 WParamBegin(Writer *w, UINT32 iid, UINT32 id)
{
    const UINT32 at = w->n;
    WPut32(w, iid);
    WPut32(w, id);
    WPut32(w, 0u);
    WPut32(w, 0u);
    return at;
}

VOID WParamEnd(Writer *w, UINT32 at)
{
    WPadTo(w, at + WAlign8(w->n - at));
    WSet32(w, at + 8u, w->n - at - kParamHeaderBytes);
}

VOID WParamEndExact(Writer *w, UINT32 at)
{
    WSet32(w, at + 8u, w->n - at - kParamHeaderBytes);
}

const UINT8 kBaseChannels[AUDIO_REACH_CHANNELS] = {
    AUDIO_REACH_CH_FL, AUDIO_REACH_CH_FR, AUDIO_REACH_CH_LS, AUDIO_REACH_CH_RS,
};

} /* namespace */

UINT32 audioReachBuildPacket(UINT8 *out, UINT32 capacity, UINT32 dstPort, UINT32 srcPort,
                             UINT32 token, UINT32 opcode, const VOID *payload,
                             UINT32 payloadBytes)
{
    QcomGprPacket packet;
    UINT8 *zp = (UINT8 *)&packet;
    UINTN i;

    for (i = 0u; i < sizeof(packet); ++i) {
        zp[i] = 0u;
    }
    packet.version = QCOM_GPR_VERSION;
    packet.headerBytes = QCOM_GPR_HEADER_BYTES;
    packet.size = QCOM_GPR_HEADER_BYTES + payloadBytes;
    packet.dstDomain = QCOM_GPR_DOMAIN_ADSP;
    packet.srcDomain = QCOM_GPR_DOMAIN_APPS;
    packet.srcPort = srcPort;
    packet.dstPort = dstPort;
    packet.token = token;
    packet.opcode = opcode;
    return qcomGprEncode(out, capacity, &packet, payload, payloadBytes);
}

UINT32 audioReachBuildBasicResult(UINT8 *out, UINT32 capacity, UINT32 dstPort,
                                  UINT32 srcPort, UINT32 token, UINT32 opcode,
                                  UINT32 status)
{
    QcomGprPacket packet;
    UINT8 *zp = (UINT8 *)&packet;
    UINT8 payload[8];
    UINTN i;

    for (i = 0u; i < sizeof(packet); ++i) {
        zp[i] = 0u;
    }
    Put32(payload, opcode);
    Put32(payload + 4u, status);
    packet.version = QCOM_GPR_VERSION;
    packet.headerBytes = QCOM_GPR_HEADER_BYTES;
    packet.size = QCOM_GPR_HEADER_BYTES + 8u;
    packet.dstDomain = QCOM_GPR_DOMAIN_APPS;
    packet.srcDomain = QCOM_GPR_DOMAIN_ADSP;
    packet.srcPort = srcPort;
    packet.dstPort = dstPort;
    packet.token = token;
    packet.opcode = QCOM_GPR_OP_BASIC_RESULT;
    return qcomGprEncode(out, capacity, &packet, payload, 8u);
}

UINT32 audioReachBuildGraphCommand(UINT8 *out, UINT32 capacity, UINT32 srcPort,
                                   UINT32 token, UINT32 opcode, UINT32 subgraph)
{
    UINT8 payload[AUDIO_REACH_MAX_PACKET];
    Writer w = { payload, 0u, (UINT32)sizeof(payload), (BOOL)0 };
    UINT32 cmd;
    UINT32 param;
    UINT32 total;

    cmd = WCmdBegin(&w);
    param = WParamBegin(&w, AUDIO_REACH_APM_INSTANCE, kParamSgList);
    WPut32(&w, 1u);
    WPut32(&w, subgraph);
    WParamEnd(&w, param);
    WCmdEnd(&w, cmd);
    if (w.bad != (BOOL)0) {
        return 0u;
    }
    total = audioReachBuildPacket(out, capacity, AUDIO_REACH_APM_INSTANCE, srcPort,
                                  token, opcode, payload, w.n);
    return total;
}

UINT32 audioReachBuildPrmClock(UINT8 *out, UINT32 capacity, UINT32 srcPort, UINT32 token,
                               UINT32 clockId, UINT32 hz, BOOL enable)
{
    UINT8 payload[AUDIO_REACH_MAX_PACKET];
    Writer w = { payload, 0u, (UINT32)sizeof(payload), (BOOL)0 };
    UINT32 cmd;
    UINT32 param;
    UINT32 opcode;
    UINT32 total;

    if (enable != (BOOL)0 && hz == 0u) {
        return 0u;
    }
    opcode = (enable != (BOOL)0) ? AUDIO_REACH_OP_PRM_REQUEST
                                 : AUDIO_REACH_OP_PRM_RELEASE;
    cmd = WCmdBegin(&w);
    param = WParamBegin(&w, AUDIO_REACH_PRM_INSTANCE, kParamHwClock);
    WPut32(&w, 1u);
    WPut32(&w, clockId);
    if (enable != (BOOL)0) {
        WPut32(&w, hz);
        WPut32(&w, 1u); /* attribute "couple no" */
        WPut32(&w, 0u); /* default root */
    }
    WParamEndExact(&w, param);
    WCmdEnd(&w, cmd);
    if (w.bad != (BOOL)0) {
        return 0u;
    }
    total = audioReachBuildPacket(out, capacity, AUDIO_REACH_PRM_INSTANCE, srcPort,
                                  token, opcode, payload, w.n);
    return total;
}

UINT32 audioReachBuildMemMap(UINT8 *out, UINT32 capacity, UINT32 srcPort, UINT32 token,
                             UINT64 address, UINT32 bytes)
{
    UINT8 payload[kCmdHeaderBytes + 24u + 16u];
    UINT32 n = 0u;
    UINT32 total;

    if (bytes == 0u || bytes > 0xFFFFF000u) {
        return 0u;
    }
    /* Region follows the GPR header directly; the APM command header trails. */
    Put16(payload + n, 3u); n += 2u;
    Put16(payload + n, 1u); n += 2u;
    Put32(payload + n, 0u); n += 4u;
    Put32(payload + n, (UINT32)(address & 0xFFFFFFFFULL)); n += 4u;
    Put32(payload + n, (UINT32)(address >> 32)); n += 4u;
    Put32(payload + n, (bytes + 4095u) & ~4095u); n += 4u;
    for (UINT32 i = 0u; i < kCmdHeaderBytes; ++i) {
        payload[n++] = 0u;
    }
    total = audioReachBuildPacket(out, capacity, AUDIO_REACH_APM_INSTANCE, srcPort,
                                  token, AUDIO_REACH_OP_MEM_MAP, payload, n);
    return total;
}

VOID audioReachSpfInit(QcomGprSpfProbe *probe, UINT32 port, UINT32 maxQueries)
{
    qcomGprSpfInit(probe, port, maxQueries);
}

UINT32 audioReachSpfNext(QcomGprSpfProbe *probe, UINT8 out[QCOM_GPR_HEADER_BYTES])
{
    return qcomGprSpfNext(probe, out);
}

INT32 audioReachSpfReceive(QcomGprSpfProbe *probe, const UINT8 *data, UINT32 length)
{
    return qcomGprSpfReceive(probe, data, length);
}

INT32 audioReachSpfTimeout(QcomGprSpfProbe *probe)
{
    return qcomGprSpfTimeout(probe);
}

/* --------------------------------------------------------------------------------------
 * Sequencer
 * -------------------------------------------------------------------------------------- */

namespace {

VOID SeqBeginUnwind(AudioReachSequencer *seq, INT32 error, UINT32 stepIndex,
                    BOOL includeStep)
{
    seq->error = error;
    seq->errorStep = stepIndex;
    seq->pending = -1;
    seq->pendingUndo = (BOOL)0;
    seq->undo = includeStep ? (INT32)stepIndex : (INT32)stepIndex - 1;
    seq->state = AUDIO_REACH_SEQ_UNWINDING;
}

UINT32 SeqPortForStep(const AudioReachSequencer *seq, const AudioReachStep *step)
{
    return (step->prm != (BOOL)0) ? seq->prmPort : seq->port;
}

} /* namespace */

VOID audioReachSeqInit(AudioReachSequencer *seq, const AudioReachStep *steps,
                       UINT32 count, UINT32 apmPort, UINT32 prmPort,
                       UINT32 tokenBase, VOID *ctx)
{
    if (seq == nullptr) {
        return;
    }
    UINT8 *p = (UINT8 *)seq;
    UINTN i;
    for (i = 0u; i < sizeof(*seq); ++i) {
        p[i] = 0u;
    }
    seq->steps = steps;
    seq->count = count;
    seq->port = apmPort;
    seq->prmPort = prmPort;
    seq->tokenBase = tokenBase;
    seq->ctx = ctx;
    seq->pending = -1;
    seq->next = 0;
    seq->undo = 0;
    seq->state = AUDIO_REACH_SEQ_IDLE;
}

UINT32 audioReachSeqNext(AudioReachSequencer *seq, UINT8 *out, UINT32 capacity)
{
    if (seq == nullptr || out == nullptr || seq->steps == nullptr) {
        return 0u;
    }
    for (;;) {
        if (seq->state == AUDIO_REACH_SEQ_IDLE) {
            const AudioReachStep *step;
            UINT32 token;
            UINT32 size;

            if (seq->next < 0 || (UINT32)seq->next >= seq->count) {
                seq->state = AUDIO_REACH_SEQ_UP;
                return 0u;
            }
            step = &seq->steps[seq->next];
            if (step->encode == nullptr) {
                if (step->local != nullptr) {
                    const INT32 rc = step->local(seq->ctx);
                    seq->localActions++;
                    if (rc != 0) {
                        SeqBeginUnwind(seq, AUDIO_REACH_SEQ_ERR_LOCAL,
                                       (UINT32)seq->next, (BOOL)1);
                        continue;
                    }
                }
                seq->next++;
                seq->done = (UINT32)seq->next;
                continue;
            }
            token = seq->tokenBase + (UINT32)seq->next;
            size = step->encode(step, out, capacity,
                                SeqPortForStep(seq, step), token, seq->ctx);
            if (size == 0u) {
                SeqBeginUnwind(seq, AUDIO_REACH_SEQ_ERR_BUILD,
                               (UINT32)seq->next, (BOOL)1);
                continue;
            }
            seq->pending = seq->next;
            seq->pendingUndo = (BOOL)0;
            seq->pendingToken = token;
            seq->pendingPort = SeqPortForStep(seq, step);
            seq->pendingOpcode = step->opcode;
            seq->pendingAnswerOpcode = (step->answerOpcode != 0u)
                                           ? step->answerOpcode
                                           : QCOM_GPR_OP_BASIC_RESULT;
            seq->commandsSent++;
            seq->state = AUDIO_REACH_SEQ_WAITING;
            return size;
        }
        if (seq->state == AUDIO_REACH_SEQ_WAITING) {
            return 0u;
        }
        if (seq->state == AUDIO_REACH_SEQ_UNWINDING) {
            while (seq->undo >= 0 && (UINT32)seq->undo < seq->count) {
                const AudioReachStep *step = &seq->steps[seq->undo];
                UINT32 token;
                UINT32 size;

                if (step->undo != nullptr && seq->dspDown == (BOOL)0) {
                    token = seq->tokenBase + AUDIO_REACH_TOKEN_UNDO_BASE +
                            (UINT32)seq->undo;
                    size = step->undo(step, out, capacity,
                                      SeqPortForStep(seq, step), token, seq->ctx);
                    if (size == 0u) {
                        seq->undoErrors++;
                        seq->undo--;
                        continue;
                    }
                    seq->pending = seq->undo;
                    seq->undo--;
                    seq->pendingUndo = (BOOL)1;
                    seq->pendingToken = token;
                    seq->pendingPort = SeqPortForStep(seq, step);
                    seq->pendingOpcode = step->undoOpcode;
                    seq->pendingAnswerOpcode = (step->undoAnswerOpcode != 0u)
                                                   ? step->undoAnswerOpcode
                                                   : QCOM_GPR_OP_BASIC_RESULT;
                    seq->undoCommandsSent++;
                    seq->state = AUDIO_REACH_SEQ_WAITING;
                    return size;
                }
                if (step->undoLocal != nullptr) {
                    if (step->undoLocal(seq->ctx) != 0) {
                        seq->undoErrors++;
                    }
                    seq->localActions++;
                }
                seq->undo--;
            }
            seq->undo = -1;
            seq->pending = -1;
            seq->pendingUndo = (BOOL)0;
            seq->state = AUDIO_REACH_SEQ_DOWN;
            return 0u;
        }
        return 0u;
    }
}

INT32 audioReachSeqReceive(AudioReachSequencer *seq, const UINT8 *in, UINT32 length)
{
    QcomGprPacket packet;
    UINT32 status = 0u;
    UINT32 answerOpcode = 0u;
    BOOL isBasic;
    INT32 index;

    if (seq == nullptr || in == nullptr || seq->state != AUDIO_REACH_SEQ_WAITING ||
        seq->pending < 0) {
        return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
    }
    if (qcomGprDecode(in, length, &packet) != QcomGprOk) {
        return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
    }
    if (packet.token != seq->pendingToken || packet.dstPort != seq->pendingPort ||
        packet.srcDomain != QCOM_GPR_DOMAIN_ADSP) {
        seq->ignored++;
        return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
    }
    isBasic = (packet.opcode == QCOM_GPR_OP_BASIC_RESULT) ? (BOOL)1 : (BOOL)0;
    if (isBasic != (BOOL)0) {
        UINT32 resultOpcode = 0u;
        if (seq->pendingAnswerOpcode != QCOM_GPR_OP_BASIC_RESULT) {
            seq->ignored++;
            return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
        }
        if (qcomGprBasicResult(&packet, &resultOpcode, &status) != 0) {
            seq->ignored++;
            return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
        }
        if (seq->pendingOpcode != 0u && resultOpcode != seq->pendingOpcode) {
            seq->ignored++;
            return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
        }
        answerOpcode = resultOpcode;
    } else {
        if (packet.opcode != seq->pendingAnswerOpcode || packet.payloadBytes < 4u) {
            seq->ignored++;
            return AUDIO_REACH_SEQ_RECEIVE_IGNORED;
        }
        status = Le32(packet.payload);
        answerOpcode = packet.opcode;
    }
    seq->answers++;
    seq->lastStatus = status;
    seq->lastAnswerOpcode = answerOpcode;
    index = seq->pending;

    if (seq->pendingUndo != (BOOL)0) {
        if (status != 0u) {
            seq->undoErrors++;
        }
        seq->pending = -1;
        seq->pendingUndo = (BOOL)0;
        seq->state = AUDIO_REACH_SEQ_UNWINDING;
        return AUDIO_REACH_SEQ_RECEIVE_ADVANCED;
    }
    if (status != 0u) {
        /* Include the failed step in the unwind: it may have half-applied. */
        seq->done = (UINT32)index;
        SeqBeginUnwind(seq, AUDIO_REACH_SEQ_ERR_STATUS, (UINT32)index, (BOOL)1);
        return AUDIO_REACH_SEQ_RECEIVE_ERROR;
    }
    seq->next = index + 1;
    seq->done = (UINT32)seq->next;
    seq->pending = -1;
    seq->state = AUDIO_REACH_SEQ_IDLE;
    return AUDIO_REACH_SEQ_RECEIVE_ADVANCED;
}

VOID audioReachSeqTimeout(AudioReachSequencer *seq)
{
    if (seq == nullptr || seq->state != AUDIO_REACH_SEQ_WAITING ||
        seq->pending < 0) {
        return;
    }
    seq->timeouts++;
    if (seq->pendingUndo != (BOOL)0) {
        seq->undoErrors++;
        seq->undo = seq->pending - 1;
        seq->pending = -1;
        seq->pendingUndo = (BOOL)0;
        seq->state = AUDIO_REACH_SEQ_UNWINDING;
        return;
    }
    seq->done = (UINT32)seq->pending;
    SeqBeginUnwind(seq, AUDIO_REACH_SEQ_ERR_TIMEOUT, (UINT32)seq->pending, (BOOL)1);
}

VOID audioReachSeqAbort(AudioReachSequencer *seq, INT32 error, BOOL dspDown)
{
    if (seq == nullptr) {
        return;
    }
    if (seq->state == AUDIO_REACH_SEQ_DOWN || seq->state == AUDIO_REACH_SEQ_FAILED) {
        return;
    }
    switch (seq->state) {
    case AUDIO_REACH_SEQ_IDLE:
        seq->undo = seq->next - 1;
        break;
    case AUDIO_REACH_SEQ_WAITING:
        if (seq->pendingUndo != (BOOL)0) {
            seq->undoErrors++;
            seq->undo = seq->pending - 1;
        } else {
            seq->undo = seq->pending;
            seq->done = (UINT32)seq->pending;
        }
        break;
    case AUDIO_REACH_SEQ_UP:
        seq->undo = (INT32)seq->count - 1;
        break;
    case AUDIO_REACH_SEQ_UNWINDING:
        break;
    default:
        break;
    }
    seq->pending = -1;
    seq->pendingUndo = (BOOL)0;
    if (dspDown != (BOOL)0) {
        seq->dspDown = (BOOL)1;
    }
    if (error != 0) {
        seq->error = error;
    }
    seq->state = AUDIO_REACH_SEQ_UNWINDING;
}

VOID audioReachSeqStop(AudioReachSequencer *seq)
{
    if (seq == nullptr || seq->state == AUDIO_REACH_SEQ_DOWN ||
        seq->state == AUDIO_REACH_SEQ_FAILED) {
        return;
    }
    audioReachSeqAbort(seq, 0, (BOOL)0);
}

const CHAR8 *audioReachSeqErrorName(INT32 error)
{
    switch (error) {
    case AUDIO_REACH_SEQ_OK: return "ok";
    case AUDIO_REACH_SEQ_ERR_STATUS: return "command status error";
    case AUDIO_REACH_SEQ_ERR_TIMEOUT: return "answer timeout";
    case AUDIO_REACH_SEQ_ERR_BUILD: return "encode failed";
    case AUDIO_REACH_SEQ_ERR_LOCAL: return "local action failed";
    case AUDIO_REACH_SEQ_ERR_ABORT: return "aborted";
    case AUDIO_REACH_SEQ_ERR_HEALTH: return "adsp unhealthy";
    case AUDIO_REACH_SEQ_ERR_ANSWER: return "bad answer";
    default: return "unknown";
    }
}

/* --------------------------------------------------------------------------------------
 * Speaker rotation
 * -------------------------------------------------------------------------------------- */

UINT32 audioReachRotationQuarterTurns(UINT32 rawRotation)
{
    if (rawRotation <= 3u) {
        return rawRotation;
    }
    return (rawRotation / 90u) & 3u;
}

UINT32 audioReachChannelForSlot(UINT32 rawRotation, UINT32 slot)
{
    const UINT32 q = audioReachRotationQuarterTurns(rawRotation);

    if (slot >= AUDIO_REACH_CHANNELS) {
        return 0u;
    }
    return kBaseChannels[(slot + q) & 3u];
}

UINT32 audioReachSlotForChannel(UINT32 rawRotation, UINT32 channelIndex)
{
    const UINT32 q = audioReachRotationQuarterTurns(rawRotation);

    if (channelIndex >= AUDIO_REACH_CHANNELS) {
        return 0xFFFFFFFFu;
    }
    return (channelIndex - q) & 3u;
}

VOID audioReachChannelRemap(UINT32 rawRotation, UINT8 channelForSlot[AUDIO_REACH_CHANNELS])
{
    UINT32 slot;

    if (channelForSlot == nullptr) {
        return;
    }
    for (slot = 0u; slot < AUDIO_REACH_CHANNELS; ++slot) {
        channelForSlot[slot] = (UINT8)audioReachChannelForSlot(rawRotation, slot);
    }
}

/* --------------------------------------------------------------------------------------
 * TDM plan and DMA slice
 * -------------------------------------------------------------------------------------- */

BOOL audioReachDspRangeValid(UINT64 pa, UINT64 bytes)
{
    return adspDspRangeInSlice(pa, bytes, ADSP_DSP_MEM_AUDIO_BASE,
                                ADSP_DSP_MEM_AUDIO_SIZE);
}

INT32 audioReachTdmPlanInit(AudioReachTdmPlan *plan, UINT32 gain, UINT32 ceilingDb,
                            UINT32 tone, UINT32 rawRotation)
{
    if (plan == nullptr) {
        return -1;
    }
    UINT8 *p = (UINT8 *)plan;
    UINTN i;
    for (i = 0u; i < sizeof(*plan); ++i) {
        p[i] = 0u;
    }
    plan->rate = AUDIO_TDM_RATE_HZ;
    plan->slots = AUDIO_TDM_SLOTS;
    plan->slotBits = AUDIO_TDM_SLOT_BITS;
    plan->bitClockHz = AUDIO_TDM_BIT_CLOCK_HZ;
    plan->lpaifType = AUDIO_TDM_LPAIF_TYPE;
    plan->intfIdx = AUDIO_TDM_INTF_IDX;
    plan->slotMask = AUDIO_TDM_SLOT_MASK;
    plan->syncMode = AUDIO_TDM_SYNC_MODE;
    plan->dataDelay = AUDIO_TDM_DATA_DELAY;
    plan->gain = audioReachGainClamp(gain);
    plan->ceilingDb = audioReachCeilingClamp(ceilingDb);
    plan->rotationQuarter = audioReachRotationQuarterTurns(rawRotation);
    plan->toneEnabled = (tone == 1u) ? (BOOL)1 : (BOOL)0;
    audioReachChannelRemap(rawRotation, plan->channelForSlot);
    return 0;
}

INT32 audioReachTdmPlanSetBuffer(AudioReachTdmPlan *plan, UINT64 pa, UINT32 bytes)
{
    if (plan == nullptr) {
        return -1;
    }
    if (audioReachDspRangeValid(pa, (UINT64)bytes) == (BOOL)0) {
        plan->dmaMapped = (BOOL)0;
        plan->dmaAddress = 0u;
        plan->dmaBytes = 0u;
        return -2;
    }
    plan->dmaMapped = (BOOL)1;
    plan->dmaAddress = pa;
    plan->dmaBytes = bytes;
    return 0;
}

/* --------------------------------------------------------------------------------------
 * Integer-only limiter. gainQ30[g] = 2^30 * 10^((g-255)*0.375/20), g = 0..192 (the
 * board parameter range; 192 is -23.6 dB, 160 is -35.6 dB). ceilingLinear[d] =
 * round(32768 * 10^(-d/20)), d = 1..60 dBFS down. Tables are compile-time data, no
 * floating point runs at boot.
 * -------------------------------------------------------------------------------------- */

namespace {

const UINT32 kGainQ30[AUDIO_REACH_GAIN_MAX + 1u] = {
    17768u, 18552u, 19371u, 20226u, 21118u, 22050u, 23022u, 24038u,
    25099u, 26206u, 27362u, 28569u, 29830u, 31146u, 32520u, 33955u,
    35453u, 37017u, 38650u, 40355u, 42136u, 43995u, 45936u, 47962u,
    50078u, 52288u, 54595u, 57003u, 59518u, 62144u, 64886u, 67749u,
    70738u, 73858u, 77117u, 80519u, 84072u, 87781u, 91654u, 95697u,
    99919u, 104328u, 108931u, 113737u, 118754u, 123994u, 129464u, 135176u,
    141140u, 147367u, 153869u, 160657u, 167745u, 175146u, 182873u, 190941u,
    199365u, 208161u, 217345u, 226934u, 236946u, 247400u, 258315u, 269712u,
    281611u, 294036u, 307008u, 320553u, 334695u, 349462u, 364880u, 380978u,
    397786u, 415336u, 433661u, 452793u, 472770u, 493628u, 515406u, 538146u,
    561888u, 586678u, 612562u, 639587u, 667805u, 697268u, 728031u, 760151u,
    793688u, 828705u, 865266u, 903441u, 943300u, 984918u, 1028371u, 1073742u,
    1121114u, 1170577u, 1222221u, 1276145u, 1332447u, 1391233u, 1452613u, 1516701u,
    1583616u, 1653484u, 1726434u, 1802602u, 1882131u, 1965169u, 2051870u, 2142397u,
    2236917u, 2335608u, 2438652u, 2546243u, 2658581u, 2775875u, 2898344u, 3026216u,
    3159729u, 3299133u, 3444688u, 3596664u, 3755345u, 3921027u, 4094019u, 4274643u,
    4463236u, 4660150u, 4865751u, 5080423u, 5304566u, 5538598u, 5782956u, 6038094u,
    6304489u, 6582636u, 6873056u, 7176288u, 7492899u, 7823478u, 8168642u, 8529034u,
    8905327u, 9298221u, 9708449u, 10136776u, 10584001u, 11050957u, 11538514u, 12047581u,
    12579109u, 13134086u, 13713549u, 14318577u, 14950299u, 15609891u, 16298584u, 17017661u,
    17768463u, 18552390u, 19370903u, 20225528u, 21117858u, 22049557u, 23022362u, 24038085u,
    25098622u, 26205948u, 27362128u, 28569318u, 29829768u, 31145827u, 32519950u, 33954698u,
    35452745u, 37016885u, 38650033u, 40355234u, 42135667u, 43994650u, 45935650u, 47962285u,
    50078334u, 52287740u, 54594623u, 57003283u, 59518211u, 62144095u, 64885831u, 67748529u,
    70737527u,
};

const UINT32 kCeilingLinear[AUDIO_REACH_CEILING_MAX + 1u] = {
    32768u, 29205u, 26029u, 23198u, 20675u, 18427u, 16423u, 14637u,
    13045u, 11627u, 10362u, 9235u, 8231u, 7336u, 6538u, 5827u,
    5193u, 4629u, 4125u, 3677u, 3277u, 2920u, 2603u, 2320u,
    2068u, 1843u, 1642u, 1464u, 1305u, 1163u, 1036u, 924u,
    823u, 734u, 654u, 583u, 519u, 463u, 413u, 368u,
    328u, 292u, 260u, 232u, 207u, 184u, 164u, 146u,
    130u, 116u, 104u, 92u, 82u, 73u, 65u, 58u,
    52u, 46u, 41u, 37u, 33u,
};

} /* namespace */

UINT32 audioReachGainClamp(UINT32 gain)
{
    return (gain > AUDIO_REACH_GAIN_MAX) ? AUDIO_REACH_GAIN_MAX : gain;
}

UINT32 audioReachCeilingClamp(UINT32 ceilingDb)
{
    if (ceilingDb < AUDIO_REACH_CEILING_MIN) {
        return AUDIO_REACH_CEILING_MIN;
    }
    return (ceilingDb > AUDIO_REACH_CEILING_MAX) ? AUDIO_REACH_CEILING_MAX
                                                 : ceilingDb;
}

VOID audioReachLimiterInit(AudioReachLimiter *limiter, UINT32 gain, UINT32 ceilingDb)
{
    if (limiter == nullptr) {
        return;
    }
    limiter->gain = audioReachGainClamp(gain);
    limiter->ceilingDb = audioReachCeilingClamp(ceilingDb);
    limiter->gainQ30 = kGainQ30[limiter->gain];
    limiter->ceilingLinear = kCeilingLinear[limiter->ceilingDb];
    limiter->processed = 0u;
    limiter->limited = 0u;
    limiter->peakInput = 0u;
    limiter->peakOutput = 0u;
}

INT32 audioReachLimiterSample16(AudioReachLimiter *limiter, INT32 sample)
{
    INT64 product;
    INT32 out;
    INT32 limit;
    UINT32 inAbs;
    UINT32 outAbs;

    if (limiter == nullptr) {
        return sample;
    }
    if (sample > 32767) {
        sample = 32767;
    } else if (sample < -32768) {
        sample = -32768;
    }
    product = (INT64)sample * (INT64)limiter->gainQ30;
    out = (INT32)(product >> 30);
    limit = (INT32)limiter->ceilingLinear;
    if (out > limit) {
        out = limit;
        limiter->limited++;
    } else if (out < -limit) {
        out = -limit;
        limiter->limited++;
    }
    inAbs = (sample < 0) ? (UINT32)(-sample) : (UINT32)sample;
    outAbs = (out < 0) ? (UINT32)(-out) : (UINT32)out;
    if (inAbs > limiter->peakInput) {
        limiter->peakInput = inAbs;
    }
    if (outAbs > limiter->peakOutput) {
        limiter->peakOutput = outAbs;
    }
    limiter->processed++;
    return out;
}

VOID audioReachLimiterProcess16(AudioReachLimiter *limiter, INT16 *samples, UINT32 count)
{
    UINT32 i;

    if (limiter == nullptr || samples == nullptr) {
        return;
    }
    for (i = 0u; i < count; ++i) {
        const INT32 out = audioReachLimiterSample16(limiter, (INT32)samples[i]);
        samples[i] = (INT16)out;
    }
}
