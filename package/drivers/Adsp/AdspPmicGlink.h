/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspPmicGlink.h — portable PMIC GLINK AltMode (0x800C), UCSI (0x800B + 0x800A compat),
 * and Charger PD ServReg (QMI 0x42, instance 74) protocol engine.
 *
 * Owner IDs verified against SM8750 / Linux include/linux/soc/qcom/pmic_glink.h:
 *   - ADSP_PMIC_OWNER_BATTMGR = 0x800Au (32778): Battery Manager / Xiaomi MCA.
 *     Also accepted as a read-only UCSI compatibility alias strictly for opcode
 *     0x11 (read response, 64/544B) or 0x13 (notify indication, >=16B) so it
 *     never collides with BATTMGR read/write opcodes (0x01/0x02).
 *   - ADSP_PMIC_OWNER_UCSI    = 0x800Bu (32779): Authoritative UCSI owner (used
 *     for all outbound UCSI read requests).
 *   - ADSP_PMIC_OWNER_ALTMODE = 0x800Cu (32780): USB-C AltMode / port notifications.
 *
 * Clean-room freestanding C++20 with C11-clean header. Zero IOKit, zero heap,
 * zero static constructors.
 */
#pragma once
#ifndef ADSP_PMIC_GLINK_H
#define ADSP_PMIC_GLINK_H

#include "types.h"
#include "AdspContract.h"
#include "TimeContract.h"
#include "AdspQrtr.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* ---- PMIC GLINK common header ----------------------------------------------------------- */
#define ADSP_PMIC_HDR_BYTES            ((UINT32)12u)
#define ADSP_PMIC_OWNER_BATTMGR        ((UINT32)0x800Au)
#define ADSP_PMIC_OWNER_UCSI           ((UINT32)0x800Bu)
#define ADSP_PMIC_OWNER_ALTMODE        ((UINT32)0x800Cu)
#define ADSP_PMIC_TYPE_REQ_RESP        ((UINT32)1u)
#define ADSP_PMIC_TYPE_NOTIFY          ((UINT32)2u)

/* ---- AltMode / PAN (owner 0x800C) ------------------------------------------------------- */
#define ADSP_ALTMODE_OP_WRITE          ((UINT32)0x15u)
#define ADSP_ALTMODE_OP_NOTIFY         ((UINT32)0x16u)
#define ADSP_ALTMODE_CMD_ENABLE        ((UINT32)0x10u)
#define ADSP_ALTMODE_CMD_ACK           ((UINT32)0x11u)
#define ADSP_ALTMODE_REQ_BYTES         ((UINT32)24u)
#define ADSP_ALTMODE_NOTIFY_MIN_BYTES  ((UINT32)15u)
#define ADSP_ALTMODE_NOTIFY_FULL_BYTES ((UINT32)32u)
#define ADSP_ALTMODE_MAX_PORTS         ((UINT32)3u)
#define ADSP_ALTMODE_SVID_DP           ((UINT16)0xFF01u)

/* ---- UCSI (owner 0x800B, compat 0x800A on op 0x11/0x13) --------------------------------- */
#define ADSP_UCSI_OP_READ              ((UINT32)0x11u)
#define ADSP_UCSI_OP_WRITE             ((UINT32)0x12u)
#define ADSP_UCSI_OP_NOTIFY            ((UINT32)0x13u)
#define ADSP_UCSI_READ_REQ_BYTES       ((UINT32)12u)
#define ADSP_UCSI_BUF_V1_BYTES         ((UINT32)48u)
#define ADSP_UCSI_BUF_V2_BYTES         ((UINT32)528u)
#define ADSP_UCSI_RESP_V1_BYTES        (ADSP_PMIC_HDR_BYTES + ADSP_UCSI_BUF_V1_BYTES + 4u)
#define ADSP_UCSI_RESP_V2_BYTES        (ADSP_PMIC_HDR_BYTES + ADSP_UCSI_BUF_V2_BYTES + 4u)
#define ADSP_UCSI_CMD_GET_CONN_STATUS  ((UINT8)0x12u)
#define ADSP_UCSI_CCI_ERROR            BIT(30)
#define ADSP_UCSI_CCI_CMD_COMPLETE     BIT(31)
#define ADSP_UCSI_MAX_SOURCE_PDOS      ((UINT32)7u)

/* ---- Charger PD ServReg (QMI service 0x42, ADSP instance 74) ---------------------------- */
#define ADSP_SERVREG_SERVICE           ((UINT32)0x42u)
#define ADSP_SERVREG_ADSP_INSTANCE     ((UINT32)74u)
#define ADSP_SERVREG_MSG_REGISTER      ((UINT16)0x20u)
#define ADSP_SERVREG_MSG_STATE_UPDATED ((UINT16)0x22u)
#define ADSP_SERVREG_MSG_SET_ACK       ((UINT16)0x23u)
#define ADSP_SERVREG_STATE_UP          ADSP_CHARGER_PD_UP
#define ADSP_SERVREG_STATE_DOWN        ((UINT32)0x0FFFFFFFu)
#define ADSP_SERVREG_STATE_EARLY_DOWN  ((UINT32)0x2FFFFFFFu)
#define ADSP_SERVREG_STATE_UNINIT      ((UINT32)0x7FFFFFFFu)
#define ADSP_SERVREG_CHARGER_PD_PATH   "msm/adsp/charger_pd"

typedef INT32  (*AdspPmicSendFn)(VOID *ctx, const UINT8 *data, UINT32 length);
typedef BOOL   (*AdspPortEventCb)(VOID *ctx, const UsbcPortEvent *event);
typedef UINT64 (*AdspContinuousUsFn)(VOID *ctx);

typedef struct AdspPmicGlink {
    AdspPmicSendFn     send;
    VOID              *sendCtx;
    AdspPortEventCb    onPortEvent;
    VOID              *portCbCtx;
    AdspContinuousUsFn nowContinuousUs;
    VOID              *timeCtx;

    /* AltMode port notification state and explicit portDone() ack gate. */
    BOOL          hasPortEvent;
    UsbcPortEvent lastPortEvent;
    UINT32        portEventGen;
    BOOL          ackGated;
    UINT32        gatedConnectorId;
    UINT32        pendingAckMask;
    UINT32        altModeEnableSent;
    UINT32        altModeAcksSent;
    UINT32        altModeEvents;
    UINT32        altModeRejected;

    /* UCSI connector snapshot and optional verified source PDOs for PD decode. */
    UsbcConnectorSnapshot usbc;
    UINT32                usbcGen;
    UINT32                ucsiVersion;
    UINT32                ucsiReads;
    UINT32                ucsiNotifies;
    BOOL                  ucsiReadPending;
    UINT32                sourcePdos[ADSP_UCSI_MAX_SOURCE_PDOS];
    UINT32                sourcePdoCount;

    /* Charger PD servreg state. */
    UINT32 chargerPdState;
    UINT32 chargerGeneration;
    BOOL   servRegRegistered;
    UINT16 servRegTxn;
    UINT32 servRegUpdates;
    UINT32 servRegAcks;
} AdspPmicGlink;

VOID   adspPmicGlinkInit(AdspPmicGlink *p, AdspPmicSendFn send, VOID *sendCtx,
                         AdspContinuousUsFn nowContinuousUs, VOID *timeCtx);
VOID   adspPmicGlinkSetPortCallback(AdspPmicGlink *p, AdspPortEventCb cb, VOID *ctx);
VOID   adspPmicGlinkSetSourcePdos(AdspPmicGlink *p, const UINT32 *pdos, UINT32 count);
VOID   adspPmicGlinkResetLink(AdspPmicGlink *p);

UINT32 adspPmicGlinkBuildAltModeEnable(UINT8 *out, UINT32 cap);
UINT32 adspPmicGlinkBuildAltModeAck(UINT32 connectorId, UINT8 *out, UINT32 cap);
UINT32 adspPmicGlinkBuildUcsiRead(UINT8 *out, UINT32 cap);

INT32  adspPmicGlinkSendAltModeEnable(AdspPmicGlink *p);
INT32  adspPmicGlinkSendUcsiRead(AdspPmicGlink *p);
INT32  adspPmicGlinkHandleMessage(AdspPmicGlink *p, const UINT8 *data, UINT32 length);
VOID   adspPmicGlinkPortDone(AdspPmicGlink *p);
VOID   adspPmicGlinkPoll(AdspPmicGlink *p);

BOOL   adspPmicGlinkGetUsbcSnapshot(const AdspPmicGlink *p, UsbcConnectorSnapshot *out);
BOOL   adspPmicGlinkGetLastPortEvent(const AdspPmicGlink *p, UsbcPortEvent *out);

/* ServReg helpers. */
UINT32 adspServRegBuildRegister(UINT8 *out, UINT32 cap, UINT16 txn, const CHAR8 *path);
UINT32 adspServRegBuildAck(UINT8 *out, UINT32 cap, UINT16 txn,
                           const CHAR8 *path, UINT16 indTxn);
/* Decodes a ServReg QMI response/indication. If an ACK must be sent, writes it
 * into outAck (capacity outAckCap) and returns its length (>0); otherwise 0, or
 * negative on malformed / unrelated message. */
INT32  adspPmicGlinkHandleServReg(AdspPmicGlink *p, const UINT8 *data, UINT32 length,
                                  UINT8 *outAck, UINT32 outAckCap);

#ifdef __cplusplus
}
#endif
#endif /* ADSP_PMIC_GLINK_H */
