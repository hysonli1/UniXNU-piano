/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspQrtr.cpp — portable QRTR v1 router, QMI TLV codec, Service Locator (0x40),
 * and 8-slot client port broker. Zero heap, zero static ctors, zero IOKit.
 */
#include "types.h"
#include "AdspQrtr.h"

namespace {

constexpr UINT32 kServLocNameMax = 64u;
constexpr UINT32 kServLocListMax = 32u;

const CHAR8 *const kAudioServices[] = { "avs/audio", 0 };
const CHAR8 *const kGpsServices[]   = { "gps/gps_service", 0 };

const AdspPdDomain kDefaultDomains[] = {
    { "msm/adsp/charger_pd", 74u,  0 },
    { "msm/adsp/audio_pd",   74u,  kAudioServices },
    { "msm/adsp/sensor_pd",  74u,  0 },
    { "msm/adsp/root_pd",    74u,  0 },
    { "msm/cdsp/root_pd",    76u,  0 },
    { "msm/modem/root_pd",   180u, kGpsServices },
};

inline VOID ZeroMem(VOID *dst, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(dst);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

inline UINT16 RdLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}

inline UINT32 RdLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

inline VOID WrLe16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
}

inline VOID WrLe32(UINT8 *p, UINT32 v)
{
    WrLe16(p, v);
    WrLe16(p + 2u, v >> 16);
}

BOOL StrEqBytes(const CHAR8 *a, const UINT8 *b, UINT32 len)
{
    UINT32 i = 0u;
    if (a == 0 || b == 0) {
        return FALSE;
    }
    while (i < len && a[i] != '\0') {
        if ((UINT8)a[i] != b[i]) {
            return FALSE;
        }
        ++i;
    }
    return (i == len && a[i] == '\0') ? TRUE : FALSE;
}

BOOL DomainProvides(const AdspPdDomain *dom, const UINT8 *name, UINT32 len)
{
    if (dom == 0 || dom->domain == 0) {
        return FALSE;
    }
    if (StrEqBytes("tms/servreg", name, len)) {
        return TRUE;
    }
    if (dom->services != 0) {
        for (UINT32 i = 0u; dom->services[i] != 0; ++i) {
            if (StrEqBytes(dom->services[i], name, len)) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

INT32 EmitPacket(AdspQrtr *q, UINT32 type, UINT32 fromPort, UINT32 dstNode,
                 UINT32 dstPort, const UINT8 *data, UINT32 length, UINT32 keepFree)
{
    UINT32 padded;
    UINT8 *pkt;
    INT32 rc;

    if (q == 0 || q->send == 0 || length > ADSP_QRTR_MAX_PAYLOAD) {
        return -1;
    }
    if (length != 0u && data == 0) {
        return -1;
    }
    padded = (length + 3u) & ~3u;
    pkt = q->txScratch;

    WrLe32(pkt + 0u,  ADSP_QRTR_VERSION);
    WrLe32(pkt + 4u,  type);
    WrLe32(pkt + 8u,  q->localNode);
    WrLe32(pkt + 12u, fromPort);
    WrLe32(pkt + 16u, 0u); /* confirm_rx */
    WrLe32(pkt + 20u, length);
    WrLe32(pkt + 24u, dstNode);
    WrLe32(pkt + 28u, dstPort);
    for (UINT32 i = 0u; i < padded; ++i) {
        pkt[ADSP_QRTR_HEADER_BYTES + i] = (i < length) ? data[i] : 0u;
    }

    rc = q->send(q->sendCtx, pkt, ADSP_QRTR_HEADER_BYTES + padded, keepFree);
    if (rc != 0) {
        q->txRefused++;
        return -1;
    }
    q->txPackets++;
    return 0;
}

INT32 EmitControlFrom(AdspQrtr *q, UINT32 fromPort, UINT32 dstNode, UINT32 dstPort,
                      UINT32 cmd, const UINT32 words[4])
{
    UINT8 ctrl[ADSP_QRTR_CTRL_BYTES];

    WrLe32(ctrl + 0u, cmd);
    for (UINT32 i = 0u; i < 4u; ++i) {
        WrLe32(ctrl + 4u + i * 4u, (words != 0) ? words[i] : 0u);
    }
    return EmitPacket(q, cmd, fromPort, dstNode, dstPort, ctrl, ADSP_QRTR_CTRL_BYTES, 0u);
}

INT32 EmitControl(AdspQrtr *q, UINT32 cmd, const UINT32 words[4])
{
    return EmitControlFrom(q, ADSP_QRTR_PORT_CTRL, q->remoteNode, ADSP_QRTR_PORT_CTRL,
                           cmd, words);
}

VOID AnnounceLocalPort(AdspQrtr *q, const AdspQrtrLocalPort *lp)
{
    UINT32 words[4];

    if (!lp->used || lp->service == 0u) {
        return;
    }
    words[0] = lp->service;
    words[1] = lp->instance;
    words[2] = q->localNode;
    words[3] = lp->port;
    (VOID)EmitControl(q, ADSP_QRTR_NEW_SERVER, words);
}

VOID UpdateRemoteServer(AdspQrtr *q, const UINT8 *words, BOOL add)
{
    const UINT32 service  = RdLe32(words + 0u);
    const UINT32 instance = RdLe32(words + 4u);
    const UINT32 node     = RdLe32(words + 8u);
    const UINT32 port     = RdLe32(words + 12u);

    if (service == 0u && instance == 0u && node == 0u && port == 0u) {
        return; /* end-of-table sentinel */
    }
    for (UINT32 i = 0u; i < q->remoteCount; ++i) {
        if (q->remote[i].node == node && q->remote[i].port == port) {
            if (add) {
                q->remote[i].service = service;
                q->remote[i].instance = instance;
            } else {
                q->remote[i] = q->remote[--q->remoteCount];
                ZeroMem(&q->remote[q->remoteCount], sizeof(q->remote[0]));
            }
            q->brokerDirty = TRUE;
            return;
        }
    }
    if (!add || q->remoteCount >= ADSP_QRTR_MAX_REMOTE_SERVERS) {
        return;
    }
    q->remote[q->remoteCount].service = service;
    q->remote[q->remoteCount].instance = instance;
    q->remote[q->remoteCount].node = node;
    q->remote[q->remoteCount].port = port;
    q->remoteCount++;
    q->brokerDirty = TRUE;
}

INT32 TrySendResumeTx(AdspQrtr *q, UINT32 dstNode, UINT32 dstPort, UINT32 localPort)
{
    const UINT32 words[4] = { q->localNode, localPort, 0u, 0u };
    const INT32 rc = EmitControlFrom(q, localPort, dstNode, dstPort,
                                     ADSP_QRTR_RESUME_TX, words);
    if (rc == 0) {
        q->resumesSent++;
    }
    return rc;
}

VOID QueuePendingResume(AdspQrtr *q, UINT32 dstNode, UINT32 dstPort, UINT32 localPort)
{
    UINT32 freeSlot = ADSP_QRTR_MAX_PENDING_RESUMES;

    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_PENDING_RESUMES; ++i) {
        if (q->pendingResumes[i].used) {
            if (q->pendingResumes[i].dstNode == dstNode &&
                q->pendingResumes[i].dstPort == dstPort &&
                q->pendingResumes[i].localPort == localPort) {
                return; /* already owed */
            }
        } else if (freeSlot == ADSP_QRTR_MAX_PENDING_RESUMES) {
            freeSlot = i;
        }
    }
    if (freeSlot < ADSP_QRTR_MAX_PENDING_RESUMES) {
        q->pendingResumes[freeSlot].used = TRUE;
        q->pendingResumes[freeSlot].dstNode = dstNode;
        q->pendingResumes[freeSlot].dstPort = dstPort;
        q->pendingResumes[freeSlot].localPort = localPort;
        q->resumesDeferred++;
    } else {
        q->resumeQueueDropped++;
    }
}

VOID ServLocRxThunk(VOID *ctx, UINT32 localPort, UINT32 srcNode, UINT32 srcPort,
                    const UINT8 *data, UINT32 length)
{
    AdspQrtr *q = static_cast<AdspQrtr *>(ctx);
    UINT32 respLen;

    if (q == 0 || !q->servLocEnabled || q->servLocDomains == 0) {
        return;
    }
    q->servLocRequests++;
    respLen = adspServLocAnswer(q->servLocDomains, q->servLocDomainCount,
                                data, length, q->servLocScratch,
                                sizeof(q->servLocScratch));
    if (respLen != 0u) {
        if (adspQrtrSendDataKeep(q, localPort, srcNode, srcPort,
                                 q->servLocScratch, respLen, 0u) == 0) {
            q->servLocAnswers++;
        }
    }
}

VOID BrokerRxThunk(VOID *ctx, UINT32 localPort, UINT32 srcNode, UINT32 srcPort,
                   const UINT8 *data, UINT32 length)
{
    AdspQrtrBroker *b = static_cast<AdspQrtrBroker *>(ctx);

    if (b == 0) {
        return;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        AdspQrtrClientSlot *slot = &b->slots[i];
        if (!slot->used || slot->closing || slot->localPort != localPort) {
            continue;
        }
        if (slot->cb.onReceive != 0) {
            b->delivered++;
            slot->cb.onReceive(slot->ctx, localPort, srcNode, srcPort, data, length);
        }
        return;
    }
}

BOOL PortInUse(const AdspQrtr *q, const AdspQrtrBroker *b, UINT32 port)
{
    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_LOCAL_PORTS; ++i) {
        if (q->local[i].used && q->local[i].port == port) {
            return TRUE;
        }
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (b->slots[i].used && b->slots[i].localPort == port) {
            return TRUE;
        }
    }
    return FALSE;
}

BOOL ServerMatches(const AdspQrtrClientSlot *slot, const AdspQrtrRemoteServer *srv)
{
    if (srv->service != slot->service) {
        return FALSE;
    }
    if (slot->instance == QRTR_PORT_ANY) {
        return TRUE;
    }
    return (srv->instance == slot->instance) ? TRUE : FALSE;
}

INT32 FindMatchingRemote(const AdspQrtr *q, const AdspQrtrClientSlot *slot)
{
    for (UINT32 i = 0u; i < q->remoteCount; ++i) {
        if (ServerMatches(slot, &q->remote[i])) {
            return (INT32)i;
        }
    }
    return -1;
}

} /* namespace */

extern "C" {

/* ---- QMI codec -------------------------------------------------------------------------- */
INT32 adspQmiParse(const UINT8 *data, UINT32 len, AdspQmiMessage *out)
{
    if (data == 0 || out == 0 || len < ADSP_QMI_HEADER_BYTES) {
        return -1;
    }
    out->type = data[0];
    out->txn = RdLe16(data + 1u);
    out->msgId = RdLe16(data + 3u);
    out->length = RdLe16(data + 5u);
    if ((UINT32)out->length > len - ADSP_QMI_HEADER_BYTES) {
        return -1;
    }
    out->tlvs = data + ADSP_QMI_HEADER_BYTES;
    return 0;
}

const UINT8 *adspQmiFindTlv(const AdspQmiMessage *msg, UINT8 type, UINT32 *outSize)
{
    UINT32 at = 0u;

    if (msg == 0 || msg->tlvs == 0) {
        return 0;
    }
    while (at + 3u <= (UINT32)msg->length) {
        const UINT32 tlvLen = RdLe16(msg->tlvs + at + 1u);
        if (tlvLen > (UINT32)msg->length - at - 3u) {
            return 0;
        }
        if (msg->tlvs[at] == type) {
            if (outSize != 0) {
                *outSize = tlvLen;
            }
            return msg->tlvs + at + 3u;
        }
        at += 3u + tlvLen;
    }
    return 0;
}

UINT32 adspQmiAppendTlv(UINT8 *out, UINT32 offset, UINT32 capacity,
                        UINT8 type, const VOID *value, UINT16 len)
{
    const UINT8 *src = static_cast<const UINT8 *>(value);

    if (out == 0 || offset > capacity || (UINT32)3u + (UINT32)len > capacity - offset) {
        return 0u;
    }
    if (len != 0u && src == 0) {
        return 0u;
    }
    out[offset] = type;
    WrLe16(out + offset + 1u, len);
    for (UINT32 i = 0u; i < (UINT32)len; ++i) {
        out[offset + 3u + i] = src[i];
    }
    return offset + 3u + (UINT32)len;
}

UINT32 adspQmiWriteHeader(UINT8 *out, UINT8 type, UINT16 txn,
                          UINT16 msgId, UINT32 totalLen)
{
    UINT32 payloadLen;

    if (out == 0 || totalLen < ADSP_QMI_HEADER_BYTES) {
        return 0u;
    }
    payloadLen = totalLen - ADSP_QMI_HEADER_BYTES;
    if (payloadLen > 0xFFFFu) {
        return 0u;
    }
    out[0] = type;
    WrLe16(out + 1u, txn);
    WrLe16(out + 3u, msgId);
    WrLe16(out + 5u, payloadLen);
    return totalLen;
}

/* ---- Service Locator -------------------------------------------------------------------- */
const AdspPdDomain *adspServLocDefaultDomains(UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = (UINT32)ARRAY_SIZE(kDefaultDomains);
    }
    return kDefaultDomains;
}

UINT32 adspServLocAnswer(const AdspPdDomain *domains, UINT32 domainCount,
                         const UINT8 *request, UINT32 reqLen,
                         UINT8 *out, UINT32 outCap)
{
    AdspQmiMessage msg;
    UINT32 nameSize = 0u;
    UINT32 skipSize = 0u;
    const UINT8 *name;
    const UINT8 *skip;
    UINT32 first = 0u;
    UINT32 total = 0u;
    UINT32 listed = 0u;
    UINT32 at;
    UINT32 listTlvAt;
    UINT32 entryAt;

    if (domains == 0 || request == 0 || out == 0) {
        return 0u;
    }
    if (adspQmiParse(request, reqLen, &msg) != 0 ||
        msg.type != ADSP_QMI_REQUEST ||
        msg.msgId != ADSP_SERVLOC_GET_DOMAIN_LIST) {
        return 0u;
    }
    name = adspQmiFindTlv(&msg, 0x01u, &nameSize);
    skip = adspQmiFindTlv(&msg, 0x10u, &skipSize);
    if (name == 0 || nameSize > kServLocNameMax || (skip != 0 && skipSize != 4u)) {
        return 0u;
    }
    while (nameSize != 0u && name[nameSize - 1u] == 0u) {
        --nameSize;
    }
    if (skip != 0) {
        first = RdLe32(skip);
    }
    /* Header(7) + result TLV(7) + total TLV(5) + db_rev TLV(5) = 24 bytes minimum. */
    if (outCap < ADSP_QMI_HEADER_BYTES + 7u + 5u + 5u) {
        return 0u;
    }

    at = ADSP_QMI_HEADER_BYTES;
    /* TLV 0x02: result = 0, error = 0 */
    {
        const UINT8 okRes[4] = { 0u, 0u, 0u, 0u };
        at = adspQmiAppendTlv(out, at, outCap, 0x02u, okRes, 4u);
        if (at == 0u) {
            return 0u;
        }
    }
    /* Reserve TLV 0x10 (total, u16) and TLV 0x11 (db_rev=1, u16). */
    const UINT32 totalTlvAt = at;
    at += 5u;
    const UINT32 revTlvAt = at;
    at += 5u;

    listTlvAt = at;
    entryAt = listTlvAt + 4u; /* TLV header (3) + count byte (1) */
    for (UINT32 i = 0u; i < domainCount; ++i) {
        UINT32 domLen = 0u;
        if (!DomainProvides(&domains[i], name, nameSize)) {
            continue;
        }
        const UINT32 idx = total++;
        if (idx < first || listed >= kServLocListMax) {
            continue;
        }
        while (domains[i].domain[domLen] != '\0' && domLen < kServLocNameMax) {
            ++domLen;
        }
        if (entryAt > outCap || 1u + domLen + 9u > outCap - entryAt) {
            return 0u;
        }
        out[entryAt++] = (UINT8)domLen;
        for (UINT32 b = 0u; b < domLen; ++b) {
            out[entryAt++] = (UINT8)domains[i].domain[b];
        }
        WrLe32(out + entryAt, domains[i].instance);
        out[entryAt + 4u] = 0u; /* service_data_valid = 0 */
        WrLe32(out + entryAt + 5u, 0u);
        entryAt += 9u;
        listed++;
    }

    out[totalTlvAt] = 0x10u;
    WrLe16(out + totalTlvAt + 1u, 2u);
    WrLe16(out + totalTlvAt + 3u, total);

    out[revTlvAt] = 0x11u;
    WrLe16(out + revTlvAt + 1u, 2u);
    WrLe16(out + revTlvAt + 3u, 1u);

    if (listed != 0u) {
        out[listTlvAt] = 0x12u;
        WrLe16(out + listTlvAt + 1u, entryAt - listTlvAt - 3u);
        out[listTlvAt + 3u] = (UINT8)listed;
        at = entryAt;
    }

    return adspQmiWriteHeader(out, ADSP_QMI_RESPONSE, msg.txn, msg.msgId, at);
}

/* ---- Router ----------------------------------------------------------------------------- */
VOID adspQrtrInit(AdspQrtr *q, UINT32 localNode, AdspQrtrSendFn send, VOID *sendCtx)
{
    if (q == 0) {
        return;
    }
    ZeroMem(q, sizeof(*q));
    q->localNode = localNode;
    q->remoteNode = ADSP_QRTR_NODE_BROADCAST;
    q->send = send;
    q->sendCtx = sendCtx;
}

INT32 adspQrtrStart(AdspQrtr *q)
{
    if (q == 0 || q->send == 0) {
        return -1;
    }
    if (EmitControl(q, ADSP_QRTR_HELLO, 0) != 0) {
        return -1;
    }
    q->helloSent = TRUE;
    return 0;
}

INT32 adspQrtrAddService(AdspQrtr *q, UINT32 service, UINT32 instance, UINT32 port,
                         AdspQrtrPortRxFn receive, VOID *ctx)
{
    UINT32 freeSlot = ADSP_QRTR_MAX_LOCAL_PORTS;

    if (q == 0 || port == 0u || port == ADSP_QRTR_PORT_CTRL || receive == 0) {
        return -1;
    }
    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_LOCAL_PORTS; ++i) {
        if (q->local[i].used) {
            if (q->local[i].port == port) {
                return -1;
            }
        } else if (freeSlot == ADSP_QRTR_MAX_LOCAL_PORTS) {
            freeSlot = i;
        }
    }
    if (freeSlot == ADSP_QRTR_MAX_LOCAL_PORTS) {
        return -1;
    }
    q->local[freeSlot].used = TRUE;
    q->local[freeSlot].service = service;
    q->local[freeSlot].instance = instance;
    q->local[freeSlot].port = port;
    q->local[freeSlot].receive = receive;
    q->local[freeSlot].ctx = ctx;
    if (q->helloReceived && service != 0u) {
        AnnounceLocalPort(q, &q->local[freeSlot]);
    }
    return 0;
}

INT32 adspQrtrAddClient(AdspQrtr *q, UINT32 port, AdspQrtrPortRxFn receive, VOID *ctx)
{
    return adspQrtrAddService(q, 0u, 0u, port, receive, ctx);
}

INT32 adspQrtrRemovePort(AdspQrtr *q, UINT32 port)
{
    if (q == 0) {
        return -1;
    }
    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_LOCAL_PORTS; ++i) {
        if (q->local[i].used && q->local[i].port == port) {
            ZeroMem(&q->local[i], sizeof(q->local[i]));
            return 0;
        }
    }
    return -1;
}

INT32 adspQrtrDelClient(AdspQrtr *q, UINT32 port)
{
    if (q == 0) {
        return -1;
    }
    const UINT32 words[4] = { q->localNode, port, 0u, 0u };
    return EmitControl(q, ADSP_QRTR_DEL_CLIENT, words);
}

INT32 adspQrtrEnableServLoc(AdspQrtr *q, const AdspPdDomain *domains, UINT32 domainCount)
{
    if (q == 0) {
        return -1;
    }
    if (domains == 0) {
        q->servLocDomains = adspServLocDefaultDomains(&q->servLocDomainCount);
    } else {
        q->servLocDomains = domains;
        q->servLocDomainCount = domainCount;
    }
    q->servLocEnabled = TRUE;
    return adspQrtrAddService(q, ADSP_SERVLOC_SERVICE, ADSP_SERVLOC_INSTANCE,
                              ADSP_QRTR_SERVLOC_PORT, ServLocRxThunk, q);
}

INT32 adspQrtrReceive(AdspQrtr *q, const UINT8 *packet, UINT32 length)
{
    UINT32 version, type, srcNode, srcPort, confirmRx, size, dstPort;
    const UINT8 *data;

    if (q == 0 || packet == 0 || length < ADSP_QRTR_HEADER_BYTES) {
        if (q != 0) {
            q->rxBad++;
        }
        return -1;
    }
    version   = RdLe32(packet + 0u);
    type      = RdLe32(packet + 4u);
    srcNode   = RdLe32(packet + 8u);
    srcPort   = RdLe32(packet + 12u);
    confirmRx = RdLe32(packet + 16u);
    size      = RdLe32(packet + 20u);
    dstPort   = RdLe32(packet + 28u);

    if (version != ADSP_QRTR_VERSION || size > length - ADSP_QRTR_HEADER_BYTES) {
        q->rxBad++;
        return -1;
    }
    data = packet + ADSP_QRTR_HEADER_BYTES;
    q->rxPackets++;

    if (type == ADSP_QRTR_DATA) {
        BOOL delivered = FALSE;
        q->rxData++;
        for (UINT32 i = 0u; i < ADSP_QRTR_MAX_LOCAL_PORTS; ++i) {
            if (q->local[i].used && q->local[i].port == dstPort) {
                delivered = TRUE;
                q->local[i].receive(q->local[i].ctx, dstPort, srcNode, srcPort, data, size);
                break;
            }
        }
        if (!delivered) {
            q->rxUnrouted++;
        }
        if (confirmRx != 0u) {
            q->rxConfirms++;
            if (TrySendResumeTx(q, srcNode, srcPort, dstPort) != 0) {
                QueuePendingResume(q, srcNode, srcPort, dstPort);
            }
        }
        return 0;
    }

    switch (type) {
    case ADSP_QRTR_HELLO:
        q->remoteNode = srcNode;
        if (!q->helloSent) {
            (VOID)adspQrtrStart(q);
        }
        q->helloReceived = TRUE;
        for (UINT32 i = 0u; i < ADSP_QRTR_MAX_LOCAL_PORTS; ++i) {
            AnnounceLocalPort(q, &q->local[i]);
        }
        break;
    case ADSP_QRTR_NEW_SERVER:
    case ADSP_QRTR_DEL_SERVER:
        if (size < ADSP_QRTR_CTRL_BYTES) {
            q->rxBad++;
            return -1;
        }
        UpdateRemoteServer(q, data + 4u, (type == ADSP_QRTR_NEW_SERVER) ? TRUE : FALSE);
        break;
    case ADSP_QRTR_BYE:
        q->remoteCount = 0u;
        q->helloReceived = FALSE;
        q->remoteNode = ADSP_QRTR_NODE_BROADCAST;
        q->brokerDirty = TRUE;
        break;
    case ADSP_QRTR_DEL_CLIENT:
        q->rxDelClients++;
        break;
    case ADSP_QRTR_RESUME_TX:
        q->resumesReceived++;
        break;
    default:
        break;
    }
    return 0;
}

INT32 adspQrtrSendDataKeep(AdspQrtr *q, UINT32 fromPort, UINT32 dstNode, UINT32 dstPort,
                           const UINT8 *data, UINT32 length, UINT32 keepFree)
{
    return EmitPacket(q, ADSP_QRTR_DATA, fromPort, dstNode, dstPort, data, length, keepFree);
}

INT32 adspQrtrSendData(AdspQrtr *q, UINT32 fromPort, UINT32 dstNode, UINT32 dstPort,
                       const UINT8 *data, UINT32 length)
{
    return adspQrtrSendDataKeep(q, fromPort, dstNode, dstPort, data, length, 0u);
}

INT32 adspQrtrFindRemote(const AdspQrtr *q, UINT32 service, UINT32 instance)
{
    if (q == 0) {
        return -1;
    }
    for (UINT32 i = 0u; i < q->remoteCount; ++i) {
        if (q->remote[i].service == service &&
            (instance == QRTR_PORT_ANY || q->remote[i].instance == instance)) {
            return (INT32)i;
        }
    }
    return -1;
}

UINT32 adspQrtrPendingResumeCount(const AdspQrtr *q)
{
    UINT32 count = 0u;

    if (q == 0) {
        return 0u;
    }
    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_PENDING_RESUMES; ++i) {
        if (q->pendingResumes[i].used) {
            count++;
        }
    }
    return count;
}

INT32 adspQrtrPoll(AdspQrtr *q)
{
    INT32 sent = 0;
    BOOL owed = FALSE;

    if (q == 0) {
        return -1;
    }
    for (UINT32 i = 0u; i < ADSP_QRTR_MAX_PENDING_RESUMES; ++i) {
        AdspQrtrPendingResume *pr = &q->pendingResumes[i];
        if (!pr->used) {
            continue;
        }
        owed = TRUE;
        if (TrySendResumeTx(q, pr->dstNode, pr->dstPort, pr->localPort) == 0) {
            ZeroMem(pr, sizeof(*pr));
            sent++;
        }
    }
    if (q->broker != 0 && q->brokerDirty) {
        (VOID)adspQrtrBrokerSync(q->broker, q);
    }
    if (sent > 0) {
        return sent;
    }
    return owed ? -1 : 0;
}

/* ---- 8-slot client port broker ---------------------------------------------------------- */
VOID adspQrtrBrokerInit(AdspQrtrBroker *b, AdspQrtr *q)
{
    if (b == 0) {
        return;
    }
    ZeroMem(b, sizeof(*b));
    b->nextPort = QRTR_FIRST_CLIENT_PORT;
    if (q != 0) {
        q->broker = b;
    }
}

VOID adspQrtrBrokerBindExisting(AdspQrtrBroker *b, AdspQrtr *q)
{
    if (b == 0 || q == 0) {
        return;
    }
    q->broker = b;
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (b->slots[i].used && !b->slots[i].closing) {
            (VOID)adspQrtrAddClient(q, b->slots[i].localPort, BrokerRxThunk, b);
        }
    }
    q->brokerDirty = TRUE;
}

INT32 adspQrtrBrokerOpen(AdspQrtrBroker *b, AdspQrtr *q, UINT32 service, UINT32 instance,
                         const AdspQrtrClientCallbacks *cb, VOID *ctx)
{
    UINT32 freeSlot = QRTR_MAX_CLIENT_PORTS;
    UINT32 portNum = 0u;

    if (b == 0 || q == 0 || cb == 0 || (cb->onServer == 0 && cb->onReceive == 0)) {
        return -2;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (!b->slots[i].used) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot == QRTR_MAX_CLIENT_PORTS) {
        return -1;
    }

    /* Monotonic port allocation: never reuse a closed port number. */
    for (UINT32 tries = 0u; tries < 65536u; ++tries) {
        UINT32 cand = b->nextPort++;
        if (cand < QRTR_FIRST_CLIENT_PORT || cand >= ADSP_QRTR_PORT_CTRL) {
            b->nextPort = QRTR_FIRST_CLIENT_PORT;
            cand = b->nextPort++;
        }
        if (!PortInUse(q, b, cand)) {
            portNum = cand;
            break;
        }
    }
    if (portNum == 0u) {
        return -1;
    }

    if (adspQrtrAddClient(q, portNum, BrokerRxThunk, b) != 0) {
        return -1;
    }
    AdspQrtrClientSlot *slot = &b->slots[freeSlot];
    ZeroMem(slot, sizeof(*slot));
    slot->used = TRUE;
    slot->closing = FALSE;
    slot->localPort = portNum;
    slot->service = service;
    slot->instance = instance;
    slot->cb = *cb;
    slot->ctx = ctx;
    b->opened++;
    q->broker = b;
    q->brokerDirty = TRUE;
    return (INT32)portNum;
}

INT32 adspQrtrBrokerServer(const AdspQrtrBroker *b, UINT32 localPort, QrtrServerInfo *out)
{
    if (b == 0 || out == 0 || localPort < QRTR_FIRST_CLIENT_PORT) {
        return -1;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (b->slots[i].used && !b->slots[i].closing && b->slots[i].localPort == localPort) {
            *out = b->slots[i].server;
            return 0;
        }
    }
    return -1;
}

INT32 adspQrtrBrokerSend(AdspQrtrBroker *b, AdspQrtr *q, UINT32 localPort,
                         UINT32 dstNode, UINT32 dstPort, const UINT8 *data, UINT32 length)
{
    INT32 found = -1;

    if (b == 0 || q == 0 || data == 0 || length == 0u ||
        length > QRTR_MAX_PAYLOAD || localPort < QRTR_FIRST_CLIENT_PORT) {
        return -2;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (b->slots[i].used && !b->slots[i].closing && b->slots[i].localPort == localPort) {
            found = (INT32)i;
            break;
        }
    }
    if (found < 0) {
        return -2;
    }
    if (!q->helloReceived) {
        return -3;
    }
    if (adspQrtrSendDataKeep(q, localPort, dstNode, dstPort, data, length,
                             ADSP_QRTR_RESERVED_QUEUE_SLOTS) != 0) {
        b->txRefused++;
        return -1;
    }
    b->txSent++;
    return 0;
}

VOID adspQrtrBrokerClose(AdspQrtrBroker *b, AdspQrtr *q, UINT32 localPort)
{
    if (b == 0 || localPort < QRTR_FIRST_CLIENT_PORT) {
        return;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        AdspQrtrClientSlot *slot = &b->slots[i];
        if (!slot->used || slot->localPort != localPort) {
            continue;
        }
        /* Stop callbacks immediately before notifying peer or removing port. */
        slot->closing = TRUE;
        slot->cb.onServer = 0;
        slot->cb.onReceive = 0;
        if (q != 0) {
            if (q->helloReceived) {
                (VOID)adspQrtrDelClient(q, localPort);
            }
            (VOID)adspQrtrRemovePort(q, localPort);
        }
        ZeroMem(slot, sizeof(*slot));
        b->closed++;
        return;
    }
}

UINT32 adspQrtrBrokerSync(AdspQrtrBroker *b, AdspQrtr *q)
{
    struct PendingEvent {
        UINT32         slotIdx;
        UINT32         localPort;
        QrtrServerInfo info;
    };
    PendingEvent events[QRTR_MAX_CLIENT_PORTS * 2u];
    UINT32 eventCount = 0u;

    if (b == 0) {
        return 0u;
    }
    if (q != 0) {
        q->brokerDirty = FALSE;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        AdspQrtrClientSlot *slot = &b->slots[i];
        INT32 matchIdx;
        if (!slot->used || slot->closing) {
            continue;
        }
        matchIdx = (q != 0 && q->helloReceived) ? FindMatchingRemote(q, slot) : -1;
        if (slot->server.up) {
            const BOOL gone = (matchIdx < 0) ? TRUE : FALSE;
            const BOOL moved = (!gone &&
                                (q->remote[matchIdx].node != slot->server.node ||
                                 q->remote[matchIdx].port != slot->server.port ||
                                 q->remote[matchIdx].instance != slot->server.instance))
                                   ? TRUE
                                   : FALSE;
            if (gone || moved) {
                slot->server.up = FALSE;
                slot->server.node = 0u;
                slot->server.port = 0u;
                slot->server.instance = 0u;
                slot->server.generation++;
                if (eventCount < (UINT32)ARRAY_SIZE(events)) {
                    events[eventCount].slotIdx = i;
                    events[eventCount].localPort = slot->localPort;
                    events[eventCount].info = slot->server;
                    eventCount++;
                }
            }
        }
        if (!slot->server.up && matchIdx >= 0) {
            slot->server.up = TRUE;
            slot->server.node = q->remote[matchIdx].node;
            slot->server.port = q->remote[matchIdx].port;
            slot->server.instance = q->remote[matchIdx].instance;
            slot->server.generation++;
            if (eventCount < (UINT32)ARRAY_SIZE(events)) {
                events[eventCount].slotIdx = i;
                events[eventCount].localPort = slot->localPort;
                events[eventCount].info = slot->server;
                eventCount++;
            }
        }
    }

    for (UINT32 e = 0u; e < eventCount; ++e) {
        AdspQrtrClientSlot *slot = &b->slots[events[e].slotIdx];
        if (!slot->used || slot->closing || slot->localPort != events[e].localPort) {
            continue;
        }
        if (slot->cb.onServer != 0) {
            slot->cb.onServer(slot->ctx, events[e].localPort, &events[e].info);
        }
    }
    return eventCount;
}

UINT32 adspQrtrBrokerOpenCount(const AdspQrtrBroker *b)
{
    UINT32 count = 0u;

    if (b == 0) {
        return 0u;
    }
    for (UINT32 i = 0u; i < QRTR_MAX_CLIENT_PORTS; ++i) {
        if (b->slots[i].used && !b->slots[i].closing) {
            count++;
        }
    }
    return count;
}

} /* extern "C" */
