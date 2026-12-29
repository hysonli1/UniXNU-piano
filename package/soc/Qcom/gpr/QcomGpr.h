/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGpr.h — AudioReach GPR (Generic Packet Router) 24-byte header codec and SPF probe.
 *
 * Wire format (SM8750 AudioReach, "adsp_apps" GLINK channel; verified on SM8550/SM8750):
 *   word 0: version [3:0] (=0), header size in words [7:4] (=6), packet size in bytes [31:8]
 *   word 1: destination domain [7:0], source domain [15:8] (MODEM 1, ADSP 2, APPS 3)
 *   word 2: source port, word 3: destination port, word 4: token, word 5: opcode
 *   payload follows at header_bytes (payload size = size - header_bytes).
 * Opcodes: APM_GET_SPF_STATE 0x01001021, APM_SPF_STATE 0x02001007 (payload status, 1 ready),
 * BASIC_RESULT 0x02001005 (payload {opcode, status}). APM port 1.
 *
 * The SPF probe is the first exchange an audio client makes: one query in flight, retried
 * after a not-ready answer or owner timeout until maxQueries. No I/O, no waits, no globals.
 */
#pragma once
#ifndef QCOM_GPR_H
#define QCOM_GPR_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_GPR_HEADER_BYTES         24u
#define QCOM_GPR_VERSION              0u
#define QCOM_GPR_DOMAIN_MODEM         1u
#define QCOM_GPR_DOMAIN_ADSP          2u
#define QCOM_GPR_DOMAIN_APPS          3u
#define QCOM_GPR_PORT_APM             1u
#define QCOM_GPR_OP_BASIC_RESULT      0x02001005u
#define QCOM_GPR_OP_APM_GET_SPF_STATE 0x01001021u
#define QCOM_GPR_OP_APM_SPF_STATE     0x02001007u
#define QCOM_GPR_MAX_PACKET           512u

enum {
    QcomGprOk = 0,
    QcomGprShort = -1,
    QcomGprBadVersion = -2,
    QcomGprBadHeader = -3,
    QcomGprBadSize = -4
};

typedef struct QcomGprPacket {
    UINT32 version, headerBytes, size;
    UINT32 dstDomain, srcDomain, srcPort, dstPort, token, opcode;
    const UINT8 *payload;
    UINT32 payloadBytes;
} QcomGprPacket;

/* Writes header and payload; returns the packet size, or 0 when it does not fit. */
UINT32 qcomGprEncode(UINT8 *out, UINT32 capacity, const QcomGprPacket *packet,
                     const VOID *payload, UINT32 payloadBytes);
/* Parses a received packet; `length` is the bytes received (the packet may be shorter). */
INT32 qcomGprDecode(const UINT8 *in, UINT32 length, QcomGprPacket *packet);
/* Extracts {opcode, status} from a BASIC_RESULT; returns 0 when the packet is one. */
INT32 qcomGprBasicResult(const QcomGprPacket *packet, UINT32 *opcode, UINT32 *status);

enum { QcomGprSpfIdle = 0, QcomGprSpfWaiting, QcomGprSpfReady, QcomGprSpfGaveUp };
enum { QcomGprSpfIgnored = 0, QcomGprSpfNotReady = 1, QcomGprSpfIsReady = 2,
       QcomGprSpfError = 3, QcomGprSpfDone = 4 };

typedef struct QcomGprSpfProbe {
    UINT32 port, token, state, queries, maxQueries;
    UINT32 answers, errors, timeouts, ignored, lastStatus, lastOpcode;
} QcomGprSpfProbe;

VOID qcomGprSpfInit(QcomGprSpfProbe *probe, UINT32 port, UINT32 maxQueries);
/* The query to send now (writes the 24-byte header), or 0 when one is in flight/ready/done. */
UINT32 qcomGprSpfNext(QcomGprSpfProbe *probe, UINT8 out[QCOM_GPR_HEADER_BYTES]);
/* Feeds one received packet; returns QcomGprSpf*. */
INT32 qcomGprSpfReceive(QcomGprSpfProbe *probe, const UINT8 *data, UINT32 length);
/* Owner answer timer expired; returns QcomGprSpfDone when out of tries, else Ignored. */
INT32 qcomGprSpfTimeout(QcomGprSpfProbe *probe);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_GPR_H */
