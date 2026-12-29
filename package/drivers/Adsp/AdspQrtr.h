/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspQrtr.h — portable QRTR v1 router, QMI TLV codec, Service Locator (0x40),
 * and 8-slot client port broker implementing L2.5 AdspContract.h.
 *
 * Clean-room freestanding C++20 implementation with a C11-clean header.
 * Zero IOKit, zero heap allocation, zero static constructors. Callers own
 * AdspQrtr / AdspQrtrBroker storage (place in .bss, never on the stack).
 */
#pragma once
#ifndef ADSP_QRTR_H
#define ADSP_QRTR_H

#include "types.h"
#include "AdspContract.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* ---- QRTR v1 framing -------------------------------------------------------------------- */
#define ADSP_QRTR_VERSION              ((UINT32)1u)
#define ADSP_QRTR_HEADER_BYTES         ((UINT32)32u)
#define ADSP_QRTR_CTRL_BYTES           ((UINT32)20u)
#define ADSP_QRTR_PORT_CTRL            ((UINT32)0xFFFFFFFEu)
#define ADSP_QRTR_NODE_BROADCAST       ((UINT32)0xFFFFFFFFu)
#define ADSP_QRTR_LOCAL_NODE           ((UINT32)1u)
#define ADSP_QRTR_SERVLOC_PORT         ((UINT32)1u)
#define ADSP_QRTR_SERVREG_PORT         ((UINT32)2u)
#define ADSP_QRTR_MAX_PAYLOAD          QRTR_MAX_PAYLOAD
#define ADSP_QRTR_MAX_PACKET           (ADSP_QRTR_HEADER_BYTES + ADSP_QRTR_MAX_PAYLOAD)
#define ADSP_QRTR_MAX_LOCAL_PORTS      ((UINT32)12u)
#define ADSP_QRTR_MAX_REMOTE_SERVERS   ((UINT32)64u)
#define ADSP_QRTR_MAX_PENDING_RESUMES  ((UINT32)8u)
#define ADSP_QRTR_RESERVED_QUEUE_SLOTS ((UINT32)4u)

enum AdspQrtrPacketType {
    ADSP_QRTR_DATA       = 1,
    ADSP_QRTR_HELLO      = 2,
    ADSP_QRTR_BYE        = 3,
    ADSP_QRTR_NEW_SERVER = 4,
    ADSP_QRTR_DEL_SERVER = 5,
    ADSP_QRTR_DEL_CLIENT = 6,
    ADSP_QRTR_RESUME_TX  = 7,
    ADSP_QRTR_EXIT       = 8,
    ADSP_QRTR_PING       = 9,
    ADSP_QRTR_NEW_LOOKUP = 10,
    ADSP_QRTR_DEL_LOOKUP = 11,
};

/* ---- QMI 7-byte header and TLV codec ---------------------------------------------------- */
#define ADSP_QMI_HEADER_BYTES ((UINT32)7u)
#define ADSP_QMI_REQUEST      ((UINT8)0u)
#define ADSP_QMI_RESPONSE     ((UINT8)2u)
#define ADSP_QMI_INDICATION   ((UINT8)4u)

typedef struct AdspQmiMessage {
    UINT8        type;
    UINT16       txn;
    UINT16       msgId;
    UINT16       length;
    const UINT8 *tlvs;
} AdspQmiMessage;

INT32        adspQmiParse(const UINT8 *data, UINT32 len, AdspQmiMessage *out);
const UINT8 *adspQmiFindTlv(const AdspQmiMessage *msg, UINT8 type, UINT32 *outSize);
UINT32       adspQmiAppendTlv(UINT8 *out, UINT32 offset, UINT32 capacity,
                              UINT8 type, const VOID *value, UINT16 len);
UINT32       adspQmiWriteHeader(UINT8 *out, UINT8 type, UINT16 txn,
                                UINT16 msgId, UINT32 totalLen);

/* ---- Service Locator (QMI service 0x40) ------------------------------------------------- */
#define ADSP_SERVLOC_SERVICE          ((UINT32)0x40u)
#define ADSP_SERVLOC_INSTANCE         ((UINT32)0x101u)
#define ADSP_SERVLOC_GET_DOMAIN_LIST  ((UINT16)0x21u)

typedef struct AdspPdDomain {
    const CHAR8        *domain;
    UINT32              instance;
    const CHAR8 *const *services;
} AdspPdDomain;

const AdspPdDomain *adspServLocDefaultDomains(UINT32 *outCount);
UINT32 adspServLocAnswer(const AdspPdDomain *domains, UINT32 domainCount,
                         const UINT8 *request, UINT32 reqLen,
                         UINT8 *out, UINT32 outCap);

/* ---- Router callbacks and state --------------------------------------------------------- */
typedef struct AdspQrtr AdspQrtr;
typedef struct AdspQrtrBroker AdspQrtrBroker;

/* Sends one complete QRTR packet (32-byte header + padded payload).
 * Returns 0 on queued, negative when refused (e.g. queue full or keepFree reserve hit).
 * Driver/control packets pass keepFree = 0; client broker sends pass
 * ADSP_QRTR_RESERVED_QUEUE_SLOTS. */
typedef INT32 (*AdspQrtrSendFn)(VOID *ctx, const UINT8 *packet, UINT32 length, UINT32 keepFree);

/* Delivers a DATA payload arriving at localPort from srcNode:srcPort. */
typedef VOID (*AdspQrtrPortRxFn)(VOID *ctx, UINT32 localPort, UINT32 srcNode,
                                 UINT32 srcPort, const UINT8 *data, UINT32 length);

typedef struct AdspQrtrLocalPort {
    BOOL             used;
    UINT32           service; /* 0 for client ports (never announced) */
    UINT32           instance;
    UINT32           port;
    AdspQrtrPortRxFn receive;
    VOID            *ctx;
} AdspQrtrLocalPort;

typedef struct AdspQrtrRemoteServer {
    UINT32 service;
    UINT32 instance;
    UINT32 node;
    UINT32 port;
} AdspQrtrRemoteServer;

typedef struct AdspQrtrPendingResume {
    BOOL   used;
    UINT32 dstNode;
    UINT32 dstPort;
    UINT32 localPort;
} AdspQrtrPendingResume;

struct AdspQrtr {
    UINT32 localNode;
    UINT32 remoteNode;
    BOOL   helloSent;
    BOOL   helloReceived;
    BOOL   brokerDirty;

    AdspQrtrSendFn send;
    VOID          *sendCtx;

    const AdspPdDomain *servLocDomains;
    UINT32              servLocDomainCount;
    BOOL                servLocEnabled;

    AdspQrtrBroker *broker;

    AdspQrtrLocalPort     local[ADSP_QRTR_MAX_LOCAL_PORTS];
    AdspQrtrRemoteServer  remote[ADSP_QRTR_MAX_REMOTE_SERVERS];
    UINT32                remoteCount;
    AdspQrtrPendingResume pendingResumes[ADSP_QRTR_MAX_PENDING_RESUMES];

    UINT32 rxPackets;
    UINT32 rxData;
    UINT32 rxBad;
    UINT32 rxUnrouted;
    UINT32 rxConfirms;
    UINT32 rxDelClients;
    UINT32 txPackets;
    UINT32 txRefused;
    UINT32 resumesSent;
    UINT32 resumesDeferred;
    UINT32 resumesReceived;
    UINT32 resumeQueueDropped;
    UINT32 servLocRequests;
    UINT32 servLocAnswers;

    /* Scratch buffers embedded in router state to keep stack frames small. */
    UINT8 txScratch[ADSP_QRTR_MAX_PACKET];
    UINT8 servLocScratch[ADSP_QRTR_MAX_PAYLOAD];
};

VOID  adspQrtrInit(AdspQrtr *q, UINT32 localNode, AdspQrtrSendFn send, VOID *sendCtx);
INT32 adspQrtrStart(AdspQrtr *q);
INT32 adspQrtrAddService(AdspQrtr *q, UINT32 service, UINT32 instance, UINT32 port,
                         AdspQrtrPortRxFn receive, VOID *ctx);
INT32 adspQrtrAddClient(AdspQrtr *q, UINT32 port, AdspQrtrPortRxFn receive, VOID *ctx);
INT32 adspQrtrRemovePort(AdspQrtr *q, UINT32 port);
INT32 adspQrtrDelClient(AdspQrtr *q, UINT32 port);
INT32 adspQrtrEnableServLoc(AdspQrtr *q, const AdspPdDomain *domains, UINT32 domainCount);
INT32 adspQrtrReceive(AdspQrtr *q, const UINT8 *packet, UINT32 length);
INT32 adspQrtrSendData(AdspQrtr *q, UINT32 fromPort, UINT32 dstNode, UINT32 dstPort,
                       const UINT8 *data, UINT32 length);
INT32 adspQrtrSendDataKeep(AdspQrtr *q, UINT32 fromPort, UINT32 dstNode, UINT32 dstPort,
                           const UINT8 *data, UINT32 length, UINT32 keepFree);
INT32 adspQrtrFindRemote(const AdspQrtr *q, UINT32 service, UINT32 instance);
INT32 adspQrtrPoll(AdspQrtr *q);
UINT32 adspQrtrPendingResumeCount(const AdspQrtr *q);

/* ---- 8-slot QRTR client port broker (AdspContract.h) ------------------------------------ */
typedef struct AdspQrtrClientCallbacks {
    VOID (*onServer)(VOID *ctx, UINT32 localPort, const QrtrServerInfo *info);
    VOID (*onReceive)(VOID *ctx, UINT32 localPort, UINT32 srcNode, UINT32 srcPort,
                      const UINT8 *data, UINT32 length);
} AdspQrtrClientCallbacks;

typedef struct AdspQrtrClientSlot {
    BOOL                    used;
    BOOL                    closing;
    UINT32                  localPort;
    UINT32                  service;
    UINT32                  instance;
    AdspQrtrClientCallbacks cb;
    VOID                   *ctx;
    QrtrServerInfo          server;
} AdspQrtrClientSlot;

struct AdspQrtrBroker {
    AdspQrtrClientSlot slots[QRTR_MAX_CLIENT_PORTS];
    UINT32             nextPort;
    UINT32             opened;
    UINT32             closed;
    UINT32             delivered;
    UINT32             txSent;
    UINT32             txRefused;
};

VOID  adspQrtrBrokerInit(AdspQrtrBroker *b, AdspQrtr *q);
INT32 adspQrtrBrokerOpen(AdspQrtrBroker *b, AdspQrtr *q, UINT32 service, UINT32 instance,
                         const AdspQrtrClientCallbacks *cb, VOID *ctx);
INT32 adspQrtrBrokerServer(const AdspQrtrBroker *b, UINT32 localPort, QrtrServerInfo *out);
INT32 adspQrtrBrokerSend(AdspQrtrBroker *b, AdspQrtr *q, UINT32 localPort,
                         UINT32 dstNode, UINT32 dstPort, const UINT8 *data, UINT32 length);
VOID  adspQrtrBrokerClose(AdspQrtrBroker *b, AdspQrtr *q, UINT32 localPort);
VOID  adspQrtrBrokerBindExisting(AdspQrtrBroker *b, AdspQrtr *q);
UINT32 adspQrtrBrokerSync(AdspQrtrBroker *b, AdspQrtr *q);
UINT32 adspQrtrBrokerOpenCount(const AdspQrtrBroker *b);

#ifdef __cplusplus
}
#endif
#endif /* ADSP_QRTR_H */
