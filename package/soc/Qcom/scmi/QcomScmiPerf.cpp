/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomScmiPerf.cpp — CPUCP SCMI shared-memory channel and protocol helpers. */
#include "types.h"
#include "QcomScmiPerf.h"

namespace {

inline BOOL IoValid(const QcomScmiIo *io)
{
    return (io != 0 && io->rd32 != 0 && io->wr32 != 0 && io->ring != 0 &&
            io->nowUs != 0 && io->pause != 0) ? (BOOL)1 : (BOOL)0;
}

/* Waits until the channel's FREE bit is set or the budget expires. */
BOOL WaitFree(const QcomScmiChannel *c, UINT64 start, UINT32 limitUs)
{
    for (;;) {
        if ((c->io.rd32(c->io.ctx, QCOM_SCMI_OFF_STATUS) & QCOM_SCMI_STATUS_FREE) != 0u) {
            return (BOOL)1;
        }
        if (c->io.nowUs(c->io.ctx) - start >= (UINT64)limitUs) {
            return (BOOL)0;
        }
        c->io.pause(c->io.ctx, 10u);
    }
}

VOID ZeroWords(UINT32 *p, UINT32 n)
{
    for (UINT32 i = 0; i < n; ++i) {
        p[i] = 0u;
    }
}

} /* namespace */

extern "C" {

INT32 qcomScmiChannelInit(QcomScmiChannel *channel, const QcomScmiIo *io,
                          UINT32 freeWaitUs, UINT32 replyWaitUs)
{
    if (channel == 0 || !IoValid(io)) {
        return QCOM_SCMI_ERR_NO_CHANNEL;
    }
    UINT8 *zp = (UINT8 *)channel;
    for (UINTN i = 0; i < sizeof(*channel); ++i) {
        zp[i] = 0u;
    }
    channel->io = *io;
    channel->freeWaitUs = (freeWaitUs == 0u) ? 10000u : freeWaitUs;
    channel->replyWaitUs = (replyWaitUs == 0u) ? 50000u : replyWaitUs;
    return QCOM_OK;
}

INT32 qcomScmiCall(QcomScmiChannel *channel, UINT8 protocol, UINT8 message,
                   const UINT32 *in, UINT32 inWords, UINT32 *out, UINT32 *inoutWords)
{
    if (channel == 0 || !IoValid(&channel->io) || (inWords != 0u && in == 0) ||
        inWords > QCOM_SCMI_PAYLOAD_MAX_WORDS - 1u) {
        return QCOM_SCMI_INVALID_PARAMETERS;
    }
    const UINT32 room = (inoutWords != 0) ? *inoutWords : 0u;
    if (inoutWords != 0) {
        *inoutWords = 0u;
    }
    if (out != 0) {
        ZeroWords(out, room);
    }
    const UINT64 start = channel->io.nowUs(channel->io.ctx);
    const UINT32 header = qcomScmiEncodeHeader(message, protocol, channel->token++);
    INT32 result = 0;

    if (!WaitFree(channel, start, channel->freeWaitUs)) {
        result = QCOM_SCMI_ERR_BUSY;
    } else {
        channel->io.wr32(channel->io.ctx, QCOM_SCMI_OFF_STATUS, 0u);
        channel->io.wr32(channel->io.ctx, QCOM_SCMI_OFF_FLAGS, 0u);
        channel->io.wr32(channel->io.ctx, QCOM_SCMI_OFF_LENGTH, 4u + 4u * inWords);
        channel->io.wr32(channel->io.ctx, QCOM_SCMI_OFF_HEADER, header);
        for (UINT32 i = 0; i < inWords; ++i) {
            channel->io.wr32(channel->io.ctx, QCOM_SCMI_OFF_PAYLOAD + 4u * i, in[i]);
        }
        channel->io.ring(channel->io.ctx);
        if (!WaitFree(channel, channel->io.nowUs(channel->io.ctx), channel->replyWaitUs)) {
            result = QCOM_SCMI_ERR_TIMEOUT;
        } else if ((channel->io.rd32(channel->io.ctx, QCOM_SCMI_OFF_STATUS) & QCOM_SCMI_STATUS_ERROR) != 0u) {
            result = QCOM_SCMI_ERR_CHANNEL;
        } else if (channel->io.rd32(channel->io.ctx, QCOM_SCMI_OFF_HEADER) != header) {
            result = QCOM_SCMI_ERR_WRONG_ANSWER;
        } else {
            const UINT32 length = channel->io.rd32(channel->io.ctx, QCOM_SCMI_OFF_LENGTH);
            UINT32 got = (length >= 8u) ? (length - 8u) / 4u : 0u;
            const UINT32 maxPayload = QCOM_SCMI_PAYLOAD_MAX_WORDS - 1u;
            if (got > maxPayload) {
                got = maxPayload;
            }
            if (got > room) {
                got = room;
            }
            for (UINT32 i = 0; i < got; ++i) {
                out[i] = channel->io.rd32(channel->io.ctx, QCOM_SCMI_OFF_PAYLOAD + 4u + 4u * i);
            }
            if (inoutWords != 0) {
                *inoutWords = got;
            }
            result = (length >= 8u) ? (INT32)channel->io.rd32(channel->io.ctx, QCOM_SCMI_OFF_PAYLOAD)
                                    : QCOM_SCMI_ERR_SHORT;
        }
    }
    channel->messages++;
    if (result != 0) {
        channel->failures++;
        if (result <= -100) {
            channel->lastError = result;
        }
    }
    return result;
}

INT32 qcomScmiPerfDescribeLevels(QcomScmiChannel *channel, UINT32 domain,
                                 QcomScmiPerfLevel *levels, UINT32 maxLevels,
                                 UINT32 *outNumLevels, UINT32 *outFlags)
{
    if (outNumLevels == 0) {
        return QCOM_SCMI_INVALID_PARAMETERS;
    }
    *outNumLevels = 0u;
    if (outFlags != 0) {
        *outFlags = 0u;
    }
    const UINT32 in[1] = {domain};
    /* 1 header word + up to 32 levels x 3 words: bounded by the 121-word payload area. */
    UINT32 out[QCOM_SCMI_PAYLOAD_MAX_WORDS];
    UINT32 words = QCOM_SCMI_PAYLOAD_MAX_WORDS;
    const INT32 rc = qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_PERF,
                                  QCOM_SCMI_PERF_MSG_DESCRIBE_LEVELS, in, 1u, out, &words);
    if (rc != 0) {
        return rc;
    }
    if (words < 1u) {
        return QCOM_SCMI_ERR_SHORT;
    }
    const UINT32 num = out[0] & 0xFFFu;
    if (outFlags != 0) {
        *outFlags = out[0] & 0xFFFFF000u;
    }
    if (num > maxLevels || (num != 0u && levels == 0)) {
        return QCOM_SCMI_OUT_OF_RANGE;
    }
    if (words < 1u + 3u * num) {
        return QCOM_SCMI_ERR_SHORT;
    }
    for (UINT32 i = 0; i < num; ++i) {
        levels[i].level = out[1u + 3u * i];
        levels[i].power = out[2u + 3u * i];
        levels[i].transitionLatency = out[3u + 3u * i];
    }
    *outNumLevels = num;
    return QCOM_OK;
}

INT32 qcomScmiPerfLevelSet(QcomScmiChannel *channel, UINT32 domain, UINT32 level)
{
    const UINT32 in[3] = {0u, domain, level};
    UINT32 out[1] = {0u};
    UINT32 words = 1u;
    return qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_PERF, QCOM_SCMI_PERF_MSG_LEVEL_SET,
                        in, 3u, out, &words);
}

INT32 qcomScmiPerfLevelGet(QcomScmiChannel *channel, UINT32 domain, UINT32 *outLevel)
{
    if (outLevel == 0) {
        return QCOM_SCMI_INVALID_PARAMETERS;
    }
    const UINT32 in[1] = {domain};
    UINT32 out[1] = {0u};
    UINT32 words = 1u;
    const INT32 rc = qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_PERF, QCOM_SCMI_PERF_MSG_LEVEL_GET,
                                  in, 1u, out, &words);
    if (rc == 0) {
        if (words < 1u) {
            return QCOM_SCMI_ERR_SHORT;
        }
        *outLevel = out[0];
    }
    return rc;
}

INT32 qcomScmiClkSetRate(QcomScmiChannel *channel, UINT32 clockId, UINT32 rateHz,
                         UINT32 *outRateHz)
{
    const UINT32 in[3] = {clockId, rateHz, 0u};
    UINT32 out[1] = {0u};
    UINT32 words = 1u;
    const INT32 rc = qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_CLK, QCOM_SCMI_CLK_MSG_RATE_SET,
                                  in, 3u, out, &words);
    if (rc == 0 && outRateHz != 0) {
        *outRateHz = (words >= 1u) ? out[0] : rateHz;
    }
    return rc;
}

INT32 qcomScmiClkGetRate(QcomScmiChannel *channel, UINT32 clockId, UINT32 *outRateHz)
{
    if (outRateHz == 0) {
        return QCOM_SCMI_INVALID_PARAMETERS;
    }
    const UINT32 in[1] = {clockId};
    UINT32 out[1] = {0u};
    UINT32 words = 1u;
    const INT32 rc = qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_CLK, QCOM_SCMI_CLK_MSG_RATE_GET,
                                  in, 1u, out, &words);
    if (rc == 0) {
        if (words < 1u) {
            return QCOM_SCMI_ERR_SHORT;
        }
        *outRateHz = out[0];
    }
    return rc;
}

INT32 qcomScmiQcomCall(QcomScmiChannel *channel, UINT8 message,
                       const UINT32 *in, UINT32 inWords, UINT32 *out, UINT32 *inoutWords)
{
    return qcomScmiCall(channel, QCOM_SOC_SCMI_PROTO_QCOM, message, in, inWords, out, inoutWords);
}

} /* extern "C" */
