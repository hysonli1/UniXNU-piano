/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspPmicGlink.cpp — portable PMIC GLINK AltMode (0x800C), UCSI (0x800B + 0x800A
 * compat), and Charger PD ServReg decoder. Zero heap, zero static ctors, zero IOKit.
 */
#include "types.h"
#include "AdspPmicGlink.h"

namespace {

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

inline VOID WrLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
    p[2] = (UINT8)((v >> 16) & 0xFFu);
    p[3] = (UINT8)((v >> 24) & 0xFFu);
}

UINT16 BoundedStrLen(const CHAR8 *s)
{
    UINT16 n = 0u;
    if (s == 0) {
        return 0u;
    }
    while (s[n] != '\0' && n < 64u) {
        ++n;
    }
    return n;
}

BOOL BytesMatchStr(const UINT8 *bytes, UINT32 len, const CHAR8 *str)
{
    const UINT16 slen = BoundedStrLen(str);
    if (bytes == 0 || len != (UINT32)slen) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < len; ++i) {
        if (bytes[i] != (UINT8)str[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

UINT64 NowContinuousUs(const AdspPmicGlink *p)
{
    if (p != 0 && p->nowContinuousUs != 0) {
        return p->nowContinuousUs(p->timeCtx);
    }
    return 0u;
}

VOID InvalidateUsbc(AdspPmicGlink *p)
{
    p->usbc.valid = FALSE;
    p->usbc.connected = FALSE;
    p->usbc.role = USBC_ROLE_NONE;
    p->usbc.orientation = USBC_ORIENT_UNKNOWN;
    p->usbc.sourcingVbus = FALSE;
    p->usbc.contractMv = 0u;
    p->usbc.contractMa = 0u;
    p->usbc.generation = ++p->usbcGen;
    p->usbc.updatedContinuousUs = NowContinuousUs(p);
}

VOID FlushPendingAcks(AdspPmicGlink *p)
{
    UINT8 frame[ADSP_ALTMODE_REQ_BYTES];

    if (p == 0 || p->ackGated || p->send == 0) {
        return;
    }
    for (UINT32 conn = 0u; conn < ADSP_ALTMODE_MAX_PORTS; ++conn) {
        const UINT32 bit = BIT(conn);
        if ((p->pendingAckMask & bit) == 0u) {
            continue;
        }
        const UINT32 n = adspPmicGlinkBuildAltModeAck(conn, frame, sizeof(frame));
        if (n != 0u && p->send(p->sendCtx, frame, n) == 0) {
            p->pendingAckMask &= ~bit;
            p->altModeAcksSent++;
        }
    }
}

BOOL DecodePdContract(const UINT32 *pdos, UINT32 pdoCount, UINT32 rdo,
                      UINT32 *outMv, UINT32 *outMa)
{
    const UINT32 objPos = (rdo >> 28) & 0xFu;
    UINT32 pdo;
    UINT32 kind;

    *outMv = 0u;
    *outMa = 0u;
    if (pdos == 0 || pdoCount == 0u || objPos == 0u || objPos > pdoCount) {
        return FALSE;
    }
    pdo = pdos[objPos - 1u];
    kind = pdo >> 30;
    if (kind == 0u) {
        /* Fixed supply PDO */
        const UINT32 mv = ((pdo >> 10) & 0x3FFu) * 50u;
        const UINT32 sourceMa = (pdo & 0x3FFu) * 10u;
        const UINT32 opMa = ((rdo >> 10) & 0x3FFu) * 10u;
        const UINT32 maxOrMinMa = (rdo & 0x3FFu) * 10u;
        const BOOL giveBack = ((rdo & BIT(27)) != 0u) ? TRUE : FALSE;
        if (mv < 3000u || mv > 21000u || sourceMa < 100u || sourceMa > 5000u ||
            opMa < 100u || opMa > sourceMa || maxOrMinMa < 100u || maxOrMinMa > sourceMa) {
            return FALSE;
        }
        if (giveBack ? (maxOrMinMa > opMa) : (maxOrMinMa < opMa)) {
            return FALSE;
        }
        *outMv = mv;
        *outMa = opMa;
        return TRUE;
    }
    if (kind == 3u && ((pdo >> 28) & 3u) == 0u) {
        /* Programmable Power Supply (PPS) APDO */
        const UINT32 minMv = ((pdo >> 8) & 0xFFu) * 100u;
        const UINT32 maxMv = ((pdo >> 17) & 0xFFu) * 100u;
        const UINT32 maxMa = (pdo & 0x7Fu) * 50u;
        const UINT32 reqMv = ((rdo >> 9) & 0xFFFu) * 20u;
        const UINT32 reqMa = (rdo & 0x7Fu) * 50u;
        if (minMv < 3000u || maxMv > 21000u || minMv > maxMv ||
            reqMv < minMv || reqMv > maxMv || reqMa < 100u || reqMa > maxMa) {
            return FALSE;
        }
        *outMv = reqMv;
        *outMa = reqMa;
        return TRUE;
    }
    return FALSE;
}

INT32 HandleAltModeNotify(AdspPmicGlink *p, UINT32 type, UINT32 opcode,
                          const UINT8 *data, UINT32 length)
{
    const UINT32 opLow = opcode & 0xFFu;
    UINT16 svid;
    UINT32 connectorId;
    UsbcOrientation orient;
    UsbcMuxMode mux;
    UINT8 pinAssign = 0u;
    BOOL hpd = FALSE;
    BOOL active;
    UsbcPortEvent ev;

    if (opLow == ADSP_ALTMODE_OP_WRITE) {
        return 0; /* acknowledgement of enable/ack write */
    }
    if (type != ADSP_PMIC_TYPE_NOTIFY || opLow != ADSP_ALTMODE_OP_NOTIFY ||
        length < ADSP_ALTMODE_NOTIFY_MIN_BYTES) {
        p->altModeRejected++;
        return -1;
    }
    connectorId = (UINT32)data[12];
    if (connectorId >= ADSP_ALTMODE_MAX_PORTS) {
        p->altModeRejected++;
        return -1;
    }

    if (data[13] == 0u) {
        orient = USBC_ORIENT_NORMAL;
    } else if (data[13] == 1u) {
        orient = USBC_ORIENT_REVERSE;
    } else {
        orient = USBC_ORIENT_UNKNOWN;
    }

    switch (data[14]) {
    case 1u:  mux = USBC_MUX_USB_ONLY;    break;
    case 2u:  mux = USBC_MUX_DP_4LANE;    break;
    case 3u:  mux = USBC_MUX_USB_DP_2LANE; break;
    default:  mux = USBC_MUX_SAFE;        break;
    }

    svid = (UINT16)(opcode >> 16);
    if (length >= ADSP_ALTMODE_NOTIFY_FULL_BYTES) {
        if (svid == 0u) {
            svid = RdLe16(data + 18u);
        }
        pinAssign = (UINT8)(data[20] & 0x3Fu);
        hpd = ((data[20] & 0x40u) != 0u) ? TRUE : FALSE;
    }

    active = (mux == USBC_MUX_DP_4LANE || mux == USBC_MUX_USB_DP_2LANE ||
              (svid == ADSP_ALTMODE_SVID_DP && (pinAssign != 0u || hpd)))
                 ? TRUE
                 : FALSE;

    ev.connectorId = connectorId;
    ev.orientation = orient;
    ev.muxMode = mux;
    ev.pinAssign = pinAssign;
    ev.hpdAsserted = hpd;
    ev.altModeActive = active;
    ev.generation = ++p->portEventGen;

    p->lastPortEvent = ev;
    p->hasPortEvent = TRUE;
    p->altModeEvents++;

    /* Explicit portDone() gate: hold ALTMODE_PAN_ACK until caller confirms. */
    p->pendingAckMask |= BIT(connectorId);
    if (p->onPortEvent != 0 && p->onPortEvent(p->portCbCtx, &ev) != FALSE) {
        p->ackGated = TRUE;
        p->gatedConnectorId = connectorId;
    } else {
        FlushPendingAcks(p);
    }
    return 1;
}

INT32 HandleUcsiMessage(AdspPmicGlink *p, UINT32 owner, UINT32 type, UINT32 opcode,
                        const UINT8 *data, UINT32 length)
{
    UINT32 bufLen;
    const UINT8 *buf;
    UINT32 retCode;
    UINT16 ucsiVer;
    UINT32 cci;
    UINT8 cmdOp;
    UINT32 ctrlConn;
    UINT32 msgLen;
    const UINT8 *msg;
    UINT32 flags;
    UINT32 rdo;
    UINT32 powerMode;
    BOOL connected;
    BOOL provider;
    UINT32 partnerType;
    UsbcRole role;
    UsbcOrientation orient;
    UINT32 contractMv = 0u;
    UINT32 contractMa = 0u;

    /* For 0x800A compat alias, only accept strictly shaped UCSI read/notify frames. */
    if (owner == ADSP_PMIC_OWNER_BATTMGR) {
        if (opcode == ADSP_UCSI_OP_READ && type == ADSP_PMIC_TYPE_REQ_RESP &&
            (length == ADSP_UCSI_RESP_V1_BYTES || length == ADSP_UCSI_RESP_V2_BYTES)) {
            /* accepted */
        } else if (opcode == ADSP_UCSI_OP_NOTIFY && type == ADSP_PMIC_TYPE_NOTIFY &&
                   length >= 16u) {
            /* accepted */
        } else {
            return 0; /* leave unrelated BATTMGR/MCA traffic untouched */
        }
    }

    if (opcode == ADSP_UCSI_OP_NOTIFY && type == ADSP_PMIC_TYPE_NOTIFY) {
        if (length < 16u) {
            return -1;
        }
        p->ucsiNotifies++;
        p->ucsiReadPending = TRUE;
        return 1;
    }

    if (opcode != ADSP_UCSI_OP_READ || type != ADSP_PMIC_TYPE_REQ_RESP) {
        return 0;
    }
    if (length == ADSP_UCSI_RESP_V1_BYTES) {
        bufLen = ADSP_UCSI_BUF_V1_BYTES;
    } else if (length == ADSP_UCSI_RESP_V2_BYTES) {
        bufLen = ADSP_UCSI_BUF_V2_BYTES;
    } else {
        return -1;
    }

    buf = data + ADSP_PMIC_HDR_BYTES;
    retCode = RdLe32(buf + bufLen);
    if (retCode != 0u) {
        InvalidateUsbc(p);
        return -1;
    }

    ucsiVer = RdLe16(buf + 0u);
    cci = RdLe32(buf + 4u);
    cmdOp = buf[8];
    p->ucsiVersion = (UINT32)ucsiVer;
    p->ucsiReads++;

    if ((cci & ADSP_UCSI_CCI_ERROR) != 0u) {
        InvalidateUsbc(p);
        return -1;
    }
    if ((cci & ADSP_UCSI_CCI_CMD_COMPLETE) == 0u || cmdOp != ADSP_UCSI_CMD_GET_CONN_STATUS) {
        return 0;
    }

    msgLen = (cci >> 8) & 0xFFu;
    if (msgLen < 9u || msgLen > bufLen - 16u) {
        InvalidateUsbc(p);
        return -1;
    }
    msg = buf + 16u;
    flags = RdLe32(msg + 0u);
    rdo = RdLe32(msg + 4u);
    powerMode = (flags >> 16) & 7u;
    connected = ((flags & BIT(19)) != 0u) ? TRUE : FALSE;
    provider = (connected && ((flags & BIT(20)) != 0u)) ? TRUE : FALSE;
    partnerType = (flags >> 29) & 7u;
    ctrlConn = (UINT32)(buf[10] & 0x7Fu);

    if (!connected) {
        role = USBC_ROLE_NONE;
        orient = USBC_ORIENT_UNKNOWN;
        contractMv = 0u;
        contractMa = 0u;
    } else {
        switch (partnerType) {
        case 1u: /* DFP */
            role = USBC_ROLE_DEVICE;
            break;
        case 2u: /* UFP */
        case 3u: /* powered cable */
        case 4u: /* powered cable + UFP */
            role = USBC_ROLE_HOST;
            break;
        default:
            role = provider ? USBC_ROLE_HOST : USBC_ROLE_DEVICE;
            break;
        }

        if (ucsiVer >= 0x0200u && msgLen >= 11u) {
            orient = (((msg[10] >> 6) & 1u) != 0u) ? USBC_ORIENT_REVERSE : USBC_ORIENT_NORMAL;
        } else if (p->hasPortEvent) {
            orient = p->lastPortEvent.orientation;
        } else {
            orient = USBC_ORIENT_UNKNOWN;
        }

        if (powerMode == 3u) {
            /* PD contract: decode strictly from verified source PDOs; else stay 0/0. */
            if (!DecodePdContract(p->sourcePdos, p->sourcePdoCount, rdo,
                                  &contractMv, &contractMa)) {
                contractMv = 0u;
                contractMa = 0u;
            }
        } else if (powerMode == 1u) {
            contractMv = 5000u;
            contractMa = 500u;
        } else if (powerMode == 4u) {
            contractMv = 5000u;
            contractMa = 1500u;
        } else if (powerMode == 5u) {
            contractMv = 5000u;
            contractMa = 3000u;
        }
    }

    p->usbc.valid = TRUE;
    p->usbc.connectorId = (ctrlConn > 0u) ? (ctrlConn - 1u) : 0u;
    p->usbc.connected = connected;
    p->usbc.role = role;
    p->usbc.orientation = orient;
    p->usbc.sourcingVbus = provider;
    p->usbc.contractMv = contractMv;
    p->usbc.contractMa = contractMa;
    p->usbc.generation = ++p->usbcGen;
    p->usbc.updatedContinuousUs = NowContinuousUs(p);
    return 1;
}

VOID UpdateChargerPdState(AdspPmicGlink *p, UINT32 nextState)
{
    const UINT32 prev = p->chargerPdState;
    p->chargerPdState = nextState;
    p->servRegUpdates++;
    if (nextState == ADSP_SERVREG_STATE_UP && prev != ADSP_SERVREG_STATE_UP) {
        p->chargerGeneration++;
    } else if (nextState != ADSP_SERVREG_STATE_UP && prev == ADSP_SERVREG_STATE_UP) {
        InvalidateUsbc(p);
    }
}

} /* namespace */

extern "C" {

VOID adspPmicGlinkInit(AdspPmicGlink *p, AdspPmicSendFn send, VOID *sendCtx,
                       AdspContinuousUsFn nowContinuousUs, VOID *timeCtx)
{
    if (p == 0) {
        return;
    }
    ZeroMem(p, sizeof(*p));
    p->send = send;
    p->sendCtx = sendCtx;
    p->nowContinuousUs = nowContinuousUs;
    p->timeCtx = timeCtx;
    p->servRegTxn = 1u;
}

VOID adspPmicGlinkSetPortCallback(AdspPmicGlink *p, AdspPortEventCb cb, VOID *ctx)
{
    if (p == 0) {
        return;
    }
    p->onPortEvent = cb;
    p->portCbCtx = ctx;
}

VOID adspPmicGlinkSetSourcePdos(AdspPmicGlink *p, const UINT32 *pdos, UINT32 count)
{
    if (p == 0) {
        return;
    }
    ZeroMem(p->sourcePdos, sizeof(p->sourcePdos));
    p->sourcePdoCount = 0u;
    if (pdos == 0 || count == 0u) {
        return;
    }
    const UINT32 keep = (count <= ADSP_UCSI_MAX_SOURCE_PDOS) ? count : ADSP_UCSI_MAX_SOURCE_PDOS;
    for (UINT32 i = 0u; i < keep; ++i) {
        p->sourcePdos[i] = pdos[i];
    }
    p->sourcePdoCount = keep;
}

VOID adspPmicGlinkResetLink(AdspPmicGlink *p)
{
    if (p == 0) {
        return;
    }
    p->ackGated = FALSE;
    p->gatedConnectorId = 0u;
    p->pendingAckMask = 0u;
    p->ucsiReadPending = FALSE;
    p->servRegRegistered = FALSE;
    p->sourcePdoCount = 0u;
    ZeroMem(p->sourcePdos, sizeof(p->sourcePdos));
    p->chargerPdState = 0u;
    InvalidateUsbc(p);
}

UINT32 adspPmicGlinkBuildAltModeEnable(UINT8 *out, UINT32 cap)
{
    if (out == 0 || cap < ADSP_ALTMODE_REQ_BYTES) {
        return 0u;
    }
    ZeroMem(out, ADSP_ALTMODE_REQ_BYTES);
    WrLe32(out + 0u,  ADSP_PMIC_OWNER_ALTMODE);
    WrLe32(out + 4u,  ADSP_PMIC_TYPE_REQ_RESP);
    WrLe32(out + 8u,  ADSP_ALTMODE_OP_WRITE);
    WrLe32(out + 12u, ADSP_ALTMODE_CMD_ENABLE);
    WrLe32(out + 16u, 0u);
    WrLe32(out + 20u, 0u);
    return ADSP_ALTMODE_REQ_BYTES;
}

UINT32 adspPmicGlinkBuildAltModeAck(UINT32 connectorId, UINT8 *out, UINT32 cap)
{
    if (out == 0 || cap < ADSP_ALTMODE_REQ_BYTES || connectorId >= ADSP_ALTMODE_MAX_PORTS) {
        return 0u;
    }
    ZeroMem(out, ADSP_ALTMODE_REQ_BYTES);
    WrLe32(out + 0u,  ADSP_PMIC_OWNER_ALTMODE);
    WrLe32(out + 4u,  ADSP_PMIC_TYPE_REQ_RESP);
    WrLe32(out + 8u,  ADSP_ALTMODE_OP_WRITE);
    WrLe32(out + 12u, ADSP_ALTMODE_CMD_ACK);
    WrLe32(out + 16u, connectorId);
    WrLe32(out + 20u, 0u);
    return ADSP_ALTMODE_REQ_BYTES;
}

UINT32 adspPmicGlinkBuildUcsiRead(UINT8 *out, UINT32 cap)
{
    if (out == 0 || cap < ADSP_UCSI_READ_REQ_BYTES) {
        return 0u;
    }
    WrLe32(out + 0u, ADSP_PMIC_OWNER_UCSI);
    WrLe32(out + 4u, ADSP_PMIC_TYPE_REQ_RESP);
    WrLe32(out + 8u, ADSP_UCSI_OP_READ);
    return ADSP_UCSI_READ_REQ_BYTES;
}

INT32 adspPmicGlinkSendAltModeEnable(AdspPmicGlink *p)
{
    UINT8 frame[ADSP_ALTMODE_REQ_BYTES];
    UINT32 n;

    if (p == 0 || p->send == 0) {
        return -1;
    }
    n = adspPmicGlinkBuildAltModeEnable(frame, sizeof(frame));
    if (n == 0u || p->send(p->sendCtx, frame, n) != 0) {
        return -1;
    }
    p->altModeEnableSent++;
    return 0;
}

INT32 adspPmicGlinkSendUcsiRead(AdspPmicGlink *p)
{
    UINT8 frame[ADSP_UCSI_READ_REQ_BYTES];
    UINT32 n;

    if (p == 0 || p->send == 0) {
        return -1;
    }
    n = adspPmicGlinkBuildUcsiRead(frame, sizeof(frame));
    if (n == 0u || p->send(p->sendCtx, frame, n) != 0) {
        return -1;
    }
    p->ucsiReadPending = FALSE;
    return 0;
}

INT32 adspPmicGlinkHandleMessage(AdspPmicGlink *p, const UINT8 *data, UINT32 length)
{
    UINT32 owner, type, opcode;

    if (p == 0 || data == 0 || length < ADSP_PMIC_HDR_BYTES) {
        return -1;
    }
    owner = RdLe32(data + 0u);
    type = RdLe32(data + 4u);
    opcode = RdLe32(data + 8u);

    if (owner == ADSP_PMIC_OWNER_ALTMODE) {
        return HandleAltModeNotify(p, type, opcode, data, length);
    }
    if (owner == ADSP_PMIC_OWNER_UCSI || owner == ADSP_PMIC_OWNER_BATTMGR) {
        return HandleUcsiMessage(p, owner, type, opcode, data, length);
    }
    return 0;
}

VOID adspPmicGlinkPortDone(AdspPmicGlink *p)
{
    if (p == 0) {
        return;
    }
    p->ackGated = FALSE;
    FlushPendingAcks(p);
}

VOID adspPmicGlinkPoll(AdspPmicGlink *p)
{
    if (p == 0) {
        return;
    }
    FlushPendingAcks(p);
    if (p->ucsiReadPending) {
        (VOID)adspPmicGlinkSendUcsiRead(p);
    }
}

BOOL adspPmicGlinkGetUsbcSnapshot(const AdspPmicGlink *p, UsbcConnectorSnapshot *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (p == 0 || !p->usbc.valid) {
        ZeroMem(out, sizeof(*out));
        return FALSE;
    }
    *out = p->usbc;
    return TRUE;
}

BOOL adspPmicGlinkGetLastPortEvent(const AdspPmicGlink *p, UsbcPortEvent *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (p == 0 || !p->hasPortEvent) {
        ZeroMem(out, sizeof(*out));
        return FALSE;
    }
    *out = p->lastPortEvent;
    return TRUE;
}

UINT32 adspServRegBuildRegister(UINT8 *out, UINT32 cap, UINT16 txn, const CHAR8 *path)
{
    const UINT8 enable = 1u;
    const UINT16 pathLen = BoundedStrLen(path);
    UINT32 at = ADSP_QMI_HEADER_BYTES;

    if (out == 0 || path == 0 || pathLen == 0u || cap < at) {
        return 0u;
    }
    at = adspQmiAppendTlv(out, at, cap, 0x01u, &enable, 1u);
    if (at == 0u) {
        return 0u;
    }
    at = adspQmiAppendTlv(out, at, cap, 0x02u, path, pathLen);
    if (at == 0u) {
        return 0u;
    }
    return adspQmiWriteHeader(out, ADSP_QMI_REQUEST, txn, ADSP_SERVREG_MSG_REGISTER, at);
}

UINT32 adspServRegBuildAck(UINT8 *out, UINT32 cap, UINT16 txn,
                           const CHAR8 *path, UINT16 indTxn)
{
    const UINT8 idBytes[2] = { (UINT8)(indTxn & 0xFFu), (UINT8)((indTxn >> 8) & 0xFFu) };
    const UINT16 pathLen = BoundedStrLen(path);
    UINT32 at = ADSP_QMI_HEADER_BYTES;

    if (out == 0 || path == 0 || pathLen == 0u || cap < at) {
        return 0u;
    }
    at = adspQmiAppendTlv(out, at, cap, 0x01u, path, pathLen);
    if (at == 0u) {
        return 0u;
    }
    at = adspQmiAppendTlv(out, at, cap, 0x02u, idBytes, 2u);
    if (at == 0u) {
        return 0u;
    }
    return adspQmiWriteHeader(out, ADSP_QMI_REQUEST, txn, ADSP_SERVREG_MSG_SET_ACK, at);
}

INT32 adspPmicGlinkHandleServReg(AdspPmicGlink *p, const UINT8 *data, UINT32 length,
                                 UINT8 *outAck, UINT32 outAckCap)
{
    AdspQmiMessage msg;

    if (p == 0 || data == 0) {
        return -1;
    }
    if (adspQmiParse(data, length, &msg) != 0) {
        return -1;
    }
    if (msg.type == ADSP_QMI_RESPONSE && msg.msgId == ADSP_SERVREG_MSG_REGISTER) {
        UINT32 resLen = 0u;
        const UINT8 *res = adspQmiFindTlv(&msg, 0x02u, &resLen);
        if (res == 0 || resLen < 4u || RdLe16(res) != 0u) {
            p->servRegRegistered = FALSE;
            return -1;
        }
        p->servRegRegistered = TRUE;
        UINT32 stateLen = 0u;
        const UINT8 *st = adspQmiFindTlv(&msg, 0x10u, &stateLen);
        if (st != 0 && stateLen >= 4u) {
            UpdateChargerPdState(p, RdLe32(st));
        }
        return 0;
    }
    if (msg.type == ADSP_QMI_INDICATION && msg.msgId == ADSP_SERVREG_MSG_STATE_UPDATED) {
        UINT32 stLen = 0u;
        UINT32 pathLen = 0u;
        UINT32 txnLen = 0u;
        const UINT8 *st = adspQmiFindTlv(&msg, 0x01u, &stLen);
        const UINT8 *path = adspQmiFindTlv(&msg, 0x02u, &pathLen);
        const UINT8 *indTxnBytes = adspQmiFindTlv(&msg, 0x03u, &txnLen);
        if (st == 0 || stLen < 4u || path == 0 || indTxnBytes == 0 || txnLen < 2u) {
            return -1;
        }
        if (!BytesMatchStr(path, pathLen, ADSP_SERVREG_CHARGER_PD_PATH)) {
            return 0;
        }
        UpdateChargerPdState(p, RdLe32(st));
        if (outAck != 0 && outAckCap != 0u) {
            const UINT16 indTxn = RdLe16(indTxnBytes);
            const UINT16 nextTxn = (p->servRegTxn == 0u) ? 1u : p->servRegTxn++;
            const UINT32 ackLen = adspServRegBuildAck(outAck, outAckCap, nextTxn,
                                                      ADSP_SERVREG_CHARGER_PD_PATH, indTxn);
            if (ackLen != 0u) {
                p->servRegAcks++;
                return (INT32)ackLen;
            }
        }
        return 0;
    }
    return 0;
}

} /* extern "C" */
