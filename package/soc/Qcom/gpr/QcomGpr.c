/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGpr.c — AudioReach GPR packet codec and SPF-state probe. */
#include "types.h"
#include "QcomGpr.h"

static VOID Put32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static UINT32 Le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

UINT32 qcomGprEncode(UINT8 *out, UINT32 capacity, const QcomGprPacket *packet,
                     const VOID *payload, UINT32 payloadBytes)
{
    if (out == 0 || packet == 0 || payloadBytes > QCOM_GPR_MAX_PACKET - QCOM_GPR_HEADER_BYTES ||
        (payloadBytes != 0u && payload == 0)) {
        return 0u;
    }
    const UINT32 size = QCOM_GPR_HEADER_BYTES + payloadBytes;
    if (size > capacity) {
        return 0u;
    }
    Put32(out, (QCOM_GPR_VERSION & 0xFu) | ((QCOM_GPR_HEADER_BYTES / 4u) << 4) | (size << 8));
    Put32(out + 4u, (packet->dstDomain & 0xFFu) | ((packet->srcDomain & 0xFFu) << 8));
    Put32(out + 8u, packet->srcPort);
    Put32(out + 12u, packet->dstPort);
    Put32(out + 16u, packet->token);
    Put32(out + 20u, packet->opcode);
    const UINT8 *src = (const UINT8 *)payload;
    for (UINT32 i = 0; i < payloadBytes; ++i) {
        out[QCOM_GPR_HEADER_BYTES + i] = src[i];
    }
    return size;
}

INT32 qcomGprDecode(const UINT8 *in, UINT32 length, QcomGprPacket *packet)
{
    if (in == 0 || packet == 0) {
        return QCOM_ERR_ARG;
    }
    if (length < QCOM_GPR_HEADER_BYTES) {
        return QcomGprShort;
    }
    const UINT32 w0 = Le32(in);
    const UINT32 w1 = Le32(in + 4u);
    packet->version = w0 & 0xFu;
    packet->headerBytes = ((w0 >> 4) & 0xFu) * 4u;
    packet->size = w0 >> 8;
    if (packet->version != QCOM_GPR_VERSION) {
        return QcomGprBadVersion;
    }
    if (packet->headerBytes < QCOM_GPR_HEADER_BYTES) {
        return QcomGprBadHeader;
    }
    if (packet->size < packet->headerBytes || packet->size > length) {
        return QcomGprBadSize;
    }
    packet->dstDomain = w1 & 0xFFu;
    packet->srcDomain = (w1 >> 8) & 0xFFu;
    packet->srcPort = Le32(in + 8u);
    packet->dstPort = Le32(in + 12u);
    packet->token = Le32(in + 16u);
    packet->opcode = Le32(in + 20u);
    packet->payload = in + packet->headerBytes;
    packet->payloadBytes = packet->size - packet->headerBytes;
    return QcomGprOk;
}

INT32 qcomGprBasicResult(const QcomGprPacket *packet, UINT32 *opcode, UINT32 *status)
{
    if (packet == 0 || opcode == 0 || status == 0 || packet->opcode != QCOM_GPR_OP_BASIC_RESULT ||
        packet->payloadBytes < 8u) {
        return -1;
    }
    *opcode = Le32(packet->payload);
    *status = Le32(packet->payload + 4u);
    return 0;
}

VOID qcomGprSpfInit(QcomGprSpfProbe *probe, UINT32 port, UINT32 maxQueries)
{
    if (probe == 0) {
        return;
    }
    UINT8 *p = (UINT8 *)probe;
    for (UINTN i = 0; i < sizeof(*probe); ++i) {
        p[i] = 0u;
    }
    probe->port = port;
    probe->maxQueries = maxQueries;
    probe->state = QcomGprSpfIdle;
}

UINT32 qcomGprSpfNext(QcomGprSpfProbe *probe, UINT8 out[QCOM_GPR_HEADER_BYTES])
{
    if (probe == 0 || out == 0 || probe->state != QcomGprSpfIdle ||
        (probe->maxQueries != 0u && probe->queries >= probe->maxQueries)) {
        return 0u;
    }
    QcomGprPacket p;
    UINT8 *zp = (UINT8 *)&p;
    for (UINTN i = 0; i < sizeof(p); ++i) {
        zp[i] = 0u;
    }
    p.dstDomain = QCOM_GPR_DOMAIN_ADSP;
    p.srcDomain = QCOM_GPR_DOMAIN_APPS;
    p.srcPort = probe->port;
    p.dstPort = QCOM_GPR_PORT_APM;
    p.token = ++probe->token;
    p.opcode = QCOM_GPR_OP_APM_GET_SPF_STATE;
    probe->queries++;
    probe->state = QcomGprSpfWaiting;
    return qcomGprEncode(out, QCOM_GPR_HEADER_BYTES, &p, 0, 0u);
}

static INT32 RetryOrStop(QcomGprSpfProbe *probe)
{
    if (probe->maxQueries != 0u && probe->queries >= probe->maxQueries) {
        probe->state = QcomGprSpfGaveUp;
        return QcomGprSpfDone;
    }
    probe->state = QcomGprSpfIdle;
    return QcomGprSpfNotReady;
}

INT32 qcomGprSpfReceive(QcomGprSpfProbe *probe, const UINT8 *data, UINT32 length)
{
    if (probe == 0 || data == 0) {
        return QcomGprSpfIgnored;
    }
    QcomGprPacket p;
    if (qcomGprDecode(data, length, &p) != QcomGprOk || p.dstPort != probe->port ||
        p.srcDomain != QCOM_GPR_DOMAIN_ADSP) {
        probe->ignored++;
        return QcomGprSpfIgnored;
    }
    probe->lastOpcode = p.opcode;
    if (probe->state != QcomGprSpfWaiting || p.token != probe->token) {
        probe->ignored++;
        return QcomGprSpfIgnored;
    }
    if (p.opcode == QCOM_GPR_OP_APM_SPF_STATE && p.payloadBytes >= 4u) {
        probe->answers++;
        probe->lastStatus = Le32(p.payload);
        if (probe->lastStatus == 1u) {
            probe->state = QcomGprSpfReady;
            return QcomGprSpfIsReady;
        }
        return RetryOrStop(probe);
    }
    UINT32 basicOpcode = 0, basicStatus = 0;
    if (qcomGprBasicResult(&p, &basicOpcode, &basicStatus) == 0 &&
        basicOpcode == QCOM_GPR_OP_APM_GET_SPF_STATE) {
        probe->errors++;
        probe->lastStatus = basicStatus;
        (VOID)RetryOrStop(probe);
        return QcomGprSpfError;
    }
    probe->ignored++;
    return QcomGprSpfIgnored;
}

INT32 qcomGprSpfTimeout(QcomGprSpfProbe *probe)
{
    if (probe == 0 || probe->state != QcomGprSpfWaiting) {
        return QcomGprSpfIgnored;
    }
    probe->timeouts++;
    return (RetryOrStop(probe) == QcomGprSpfDone) ? QcomGprSpfDone : QcomGprSpfIgnored;
}
