/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomScmiPerf.h — CPUCP SCMI shared-memory channel and PERF/CLK/QCOM protocols.
 *
 * Firmware-verified (OS4.0.5.0.XPYCNXM):
 *   SCMI shmem TX @ 0x17B4E000 (0x200), RX @ 0x17B4E200 (0x200); protocols:
 *   PERF 0x13, CLK 0x14, QCOM 0x80.
 * Channel word offsets (SCMI shared memory): channel status +0x04 (bit0 FREE, bit1 ERROR),
 * flags +0x10, length +0x14, message header +0x18, payload +0x1C. Header: message id [7:0],
 * type [9:8], protocol [17:10], token [27:18]. The CPUCP transport is cpucp@17830000
 * (qcom,cpucp-v2): rx @ 0x16430000 (0x4C08), tx @ 0x17830000 (0x300), GIC SPI 26, SCMI mbox
 * tx channel 0 / rx channel 2 (QCOM_SOC_CPUCP_* / QCOM_SOC_SCMI_MBOX_* in QcomSocConfig.h).
 * The doorbell write itself is supplied as QcomScmiIo.ring().
 *
 * PERF: DOMAIN_ATTRIBUTES 0x3, DESCRIBE_LEVELS 0x4, LIMITS_SET 0x5, LIMITS_GET 0x6,
 * LEVEL_SET 0x7, LEVEL_GET 0x8. DESCRIBE_LEVELS returns {numLevels[11:0], flags} followed
 * by 3 words per level {level, power, transition latency}. LEVEL_SET takes
 * {flags, domain, level}; LEVEL_GET takes {domain} and returns {level}.
 * CLK: RATE_SET 0x5 {clockId, rate, flags} returns {rate}; RATE_GET 0x6 {clockId} returns
 * {rate}. QCOM 0x80 is passed through generically.
 */
#pragma once
#ifndef QCOM_SCMI_PERF_H
#define QCOM_SCMI_PERF_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SCMI_SHARED_BYTES        QCOM_SOC_SCMI_SHMEM_TX_SIZE
#define QCOM_SCMI_OFF_STATUS          0x04u
#define QCOM_SCMI_OFF_FLAGS           0x10u
#define QCOM_SCMI_OFF_LENGTH          0x14u
#define QCOM_SCMI_OFF_HEADER          0x18u
#define QCOM_SCMI_OFF_PAYLOAD         0x1Cu
#define QCOM_SCMI_PAYLOAD_MAX_WORDS   ((QCOM_SCMI_SHARED_BYTES - QCOM_SCMI_OFF_PAYLOAD) / 4u)
#define QCOM_SCMI_STATUS_FREE         ((UINT32)1u << 0)
#define QCOM_SCMI_STATUS_ERROR        ((UINT32)1u << 1)
#define QCOM_SCMI_TOKEN_MASK          0x3FFu
#define QCOM_SCMI_TOKEN_SHIFT         18u
#define QCOM_SCMI_PROTO_SHIFT         10u
#define QCOM_SCMI_MSG_MASK            0xFFu
#define QCOM_SCMI_TYPE_MASK           3u
#define QCOM_SCMI_TYPE_SHIFT          8u

/* SCMI status codes (returned by the firmware, negative) */
#define QCOM_SCMI_NOT_SUPPORTED       (-1)
#define QCOM_SCMI_INVALID_PARAMETERS  (-2)
#define QCOM_SCMI_DENIED              (-3)
#define QCOM_SCMI_NOT_FOUND           (-4)
#define QCOM_SCMI_OUT_OF_RANGE        (-5)
#define QCOM_SCMI_BUSY                (-6)
#define QCOM_SCMI_COMMS_ERROR         (-7)
#define QCOM_SCMI_GENERIC_ERROR       (-8)
#define QCOM_SCMI_HARDWARE_ERROR      (-9)
#define QCOM_SCMI_PROTOCOL_ERROR      (-10)

/* Transport errors invented by this file (below the SCMI range) */
#define QCOM_SCMI_ERR_BUSY            (-100)
#define QCOM_SCMI_ERR_TIMEOUT         (-101)
#define QCOM_SCMI_ERR_CHANNEL         (-102)
#define QCOM_SCMI_ERR_WRONG_ANSWER    (-103)
#define QCOM_SCMI_ERR_SHORT           (-104)
#define QCOM_SCMI_ERR_NO_CHANNEL      (-105)

/* PERF message ids */
#define QCOM_SCMI_PERF_MSG_VERSION            0x0u
#define QCOM_SCMI_PERF_MSG_PROTOCOL_ATTRS     0x1u
#define QCOM_SCMI_PERF_MSG_MESSAGE_ATTRS      0x2u
#define QCOM_SCMI_PERF_MSG_DOMAIN_ATTRS       0x3u
#define QCOM_SCMI_PERF_MSG_DESCRIBE_LEVELS    0x4u
#define QCOM_SCMI_PERF_MSG_LIMITS_SET         0x5u
#define QCOM_SCMI_PERF_MSG_LIMITS_GET         0x6u
#define QCOM_SCMI_PERF_MSG_LEVEL_SET          0x7u
#define QCOM_SCMI_PERF_MSG_LEVEL_GET          0x8u

/* CLK message ids */
#define QCOM_SCMI_CLK_MSG_RATE_SET            0x5u
#define QCOM_SCMI_CLK_MSG_RATE_GET            0x6u

typedef struct QcomScmiIo {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 offset);
    VOID   (*wr32)(VOID *ctx, UINT32 offset, UINT32 value);
    VOID   (*ring)(VOID *ctx);                 /* write the CPUCP doorbell */
    UINT64 (*nowUs)(VOID *ctx);
    VOID   (*pause)(VOID *ctx, UINT32 us);
} QcomScmiIo;

typedef struct QcomScmiChannel {
    QcomScmiIo io;
    UINT32 token;
    UINT32 freeWaitUs;
    UINT32 replyWaitUs;
    UINT32 messages;
    UINT32 failures;
    INT32  lastError;
} QcomScmiChannel;

typedef struct QcomScmiHeader {
    UINT8  message;
    UINT8  type;
    UINT8  protocol;
    UINT16 token;
} QcomScmiHeader;

typedef struct QcomScmiPerfLevel {
    UINT32 level;
    UINT32 power;
    UINT32 transitionLatency;
} QcomScmiPerfLevel;

static inline UINT32 qcomScmiEncodeHeader(UINT8 message, UINT8 protocol, UINT32 token)
{
    return ((UINT32)message & QCOM_SCMI_MSG_MASK) |
           ((UINT32)protocol << QCOM_SCMI_PROTO_SHIFT) |
           ((token & QCOM_SCMI_TOKEN_MASK) << QCOM_SCMI_TOKEN_SHIFT);
}

static inline QcomScmiHeader qcomScmiDecodeHeader(UINT32 word)
{
    QcomScmiHeader h;
    h.message = (UINT8)(word & QCOM_SCMI_MSG_MASK);
    h.type = (UINT8)((word >> QCOM_SCMI_TYPE_SHIFT) & QCOM_SCMI_TYPE_MASK);
    h.protocol = (UINT8)((word >> QCOM_SCMI_PROTO_SHIFT) & 0xFFu);
    h.token = (UINT16)((word >> QCOM_SCMI_TOKEN_SHIFT) & QCOM_SCMI_TOKEN_MASK);
    return h;
}

/* Binds a channel and resets its token/statistics. */
INT32 qcomScmiChannelInit(QcomScmiChannel *channel, const QcomScmiIo *io,
                          UINT32 freeWaitUs, UINT32 replyWaitUs);

/* One SCMI command. Returns the firmware status (0 success, negative SCMI status) or a
 * transport error (QCOM_SCMI_ERR_*). *inoutWords on entry is the capacity of `out`; on
 * return the number of return payload words stored after the status word. */
INT32 qcomScmiCall(QcomScmiChannel *channel, UINT8 protocol, UINT8 message,
                   const UINT32 *in, UINT32 inWords, UINT32 *out, UINT32 *inoutWords);

INT32 qcomScmiPerfDescribeLevels(QcomScmiChannel *channel, UINT32 domain,
                                 QcomScmiPerfLevel *levels, UINT32 maxLevels,
                                 UINT32 *outNumLevels, UINT32 *outFlags);
INT32 qcomScmiPerfLevelSet(QcomScmiChannel *channel, UINT32 domain, UINT32 level);
INT32 qcomScmiPerfLevelGet(QcomScmiChannel *channel, UINT32 domain, UINT32 *outLevel);
INT32 qcomScmiClkSetRate(QcomScmiChannel *channel, UINT32 clockId, UINT32 rateHz,
                         UINT32 *outRateHz);
INT32 qcomScmiClkGetRate(QcomScmiChannel *channel, UINT32 clockId, UINT32 *outRateHz);
/* Generic protocol 0x80 passthrough (QCOM message id in `message`). */
INT32 qcomScmiQcomCall(QcomScmiChannel *channel, UINT8 message,
                       const UINT32 *in, UINT32 inWords, UINT32 *out, UINT32 *inoutWords);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_SCMI_PERF_H */
