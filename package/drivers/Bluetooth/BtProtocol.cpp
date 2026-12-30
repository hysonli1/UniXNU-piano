/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtProtocol.cpp — freestanding HCI H4 codec and QCA controller set-up state machine. */
#include "types.h"
#include "BtProtocol.h"

namespace bt {

namespace {

/* ------------------------------------------------------------------------------------------
 * Small pure helpers
 * ---------------------------------------------------------------------------------------- */
VOID ZeroBytes(VOID *ptr, UINT32 bytes)
{
    UINT8 *p = static_cast<UINT8 *>(ptr);
    for (UINT32 i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID CopyBytes(UINT8 *dst, const UINT8 *src, UINT32 bytes)
{
    for (UINT32 i = 0u; i < bytes; ++i) {
        dst[i] = src[i];
    }
}

BOOL SameAddress(const UINT8 *a, const UINT8 *b)
{
    for (UINT32 i = 0u; i < 6u; ++i) {
        if (a[i] != b[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

BOOL StrCopy(CHAR8 *out, UINT32 cap, const CHAR8 *src)
{
    UINT32 i = 0u;
    if (out == 0 || cap == 0u || src == 0) {
        return FALSE;
    }
    while (src[i] != 0) {
        if (i + 1u >= cap) {
            out[cap - 1u] = 0;
            return FALSE;
        }
        out[i] = src[i];
        ++i;
    }
    out[i] = 0;
    return TRUE;
}

BOOL StrAppend(CHAR8 *out, UINT32 cap, UINT32 *at, const CHAR8 *src)
{
    while (*src != 0) {
        if (*at + 1u >= cap) {
            return FALSE;
        }
        out[*at] = *src;
        ++*at;
        ++src;
    }
    out[*at] = 0;
    return TRUE;
}

BOOL AppendHex(CHAR8 *out, UINT32 cap, UINT32 *at, UINT32 value, UINT32 minDigits)
{
    CHAR8 digits[8];
    UINT32 n = 0u;

    do {
        digits[n] = "0123456789abcdef"[value & 0x0Fu];
        value >>= 4;
        ++n;
    } while (value != 0u && n < 8u);
    while (n < minDigits && n < 8u) {
        digits[n] = '0';
        ++n;
    }
    while (n > 0u) {
        if (*at + 1u >= cap) {
            return FALSE;
        }
        out[*at] = digits[n - 1u];
        ++*at;
        --n;
    }
    out[*at] = 0;
    return TRUE;
}

UINT32 HeaderLength(UINT8 type)
{
    switch (type) {
    case kH4Command: return kH4CommandHeader;
    case kH4Acl: return kH4AclHeader;
    case kH4Sco: return kH4CommandHeader;
    case kH4Event: return kH4EventHeader;
    case kH4Iso: return kH4AclHeader;
    default: return 0u;
    }
}

UINT32 PayloadLength(const H4Decoder *decoder)
{
    switch (decoder->type) {
    case kH4Command: return (UINT32)decoder->buf[2];
    case kH4Acl: return (UINT32)hciLe16(decoder->buf + 2);
    case kH4Sco: return (UINT32)decoder->buf[2];
    case kH4Event: return (UINT32)decoder->buf[1];
    case kH4Iso: return (UINT32)(hciLe16(decoder->buf + 2) & 0x3FFFu);
    default: return 0u;
    }
}

/* ------------------------------------------------------------------------------------------
 * QCA command transport helpers
 * ---------------------------------------------------------------------------------------- */
INT32 SendFrame(const QcaIo *io, const UINT8 *frame, UINT32 length, QcaResult *result)
{
    if (io == 0 || io->send == 0 || frame == 0 || length == 0u || length > kH4MaxCommandFrame) {
        return kQcaErrArg;
    }
    if (result != 0) {
        ++result->commandsSent;
    }
    if (io->send(io->ctx, frame, length) < 0) {
        return kQcaErrTransport;
    }
    return kQcaOk;
}

/* Waits for the Command Complete of `opcode`. Other events are skipped (bounded). */
INT32 WaitComplete(const QcaIo *io, UINT16 opcode, UINT8 *event, UINT32 cap,
                   UINT32 *outLength, UINT32 timeoutMs, QcaResult *result)
{
    UINT32 attempts;

    if (io == 0 || io->pollEvent == 0 || event == 0 || outLength == 0 || cap < kHciEventMax) {
        return kQcaErrArg;
    }
    for (attempts = 0u; attempts < 8u; ++attempts) {
        const INT32 got = io->pollEvent(io->ctx, event, cap, timeoutMs);
        HciCommandComplete cc;
        HciCommandStatus cs;

        if (got < 0) {
            return kQcaErrTransport;
        }
        if (got == 0) {
            return kQcaErrTimeout;
        }
        const UINT32 length = (UINT32)got;
        if (result != 0) {
            ++result->eventsSeen;
        }
        if (length < 1u) {
            continue;
        }
        if (event[0] == kHciEvHardwareError) {
            if (result != 0) {
                result->hardwareError = (length >= 3u) ? event[2] : 0xFFu;
            }
            return kQcaErrHardware;
        }
        /* Event parameter length must match the buffer. */
        if (length < 2u || length < 2u + (UINT32)event[1]) {
            return kQcaErrBadReply;
        }
        if (hciParseCommandComplete(event, length, &cc) != FALSE) {
            if (result != 0) {
                result->lastOpcode = cc.opcode;
                result->lastStatus = cc.status;
            }
            if (cc.opcode != opcode) {
                continue;
            }
            *outLength = length;
            if (cc.status != 0u) {
                return kQcaErrStatus;
            }
            return kQcaOk;
        }
        if (hciParseCommandStatus(event, length, &cs) != FALSE) {
            if (result != 0) {
                result->lastOpcode = cs.opcode;
                result->lastStatus = cs.status;
            }
            if (cs.opcode != opcode) {
                continue;
            }
            if (cs.status != 0u) {
                return kQcaErrStatus;
            }
            /* accepted; the completion event follows */
            continue;
        }
        /* Some other event: keep looking. */
    }
    return kQcaErrTimeout;
}

INT32 SendRawCommand(const QcaIo *io, UINT16 opcode, const UINT8 *params, UINT8 paramLen,
                     QcaResult *result)
{
    UINT8 frame[kH4MaxCommandFrame];
    const UINT32 length = h4EncodeCommand(frame, (UINT32)sizeof(frame), opcode, params, paramLen);

    if (length == 0u) {
        return kQcaErrArg;
    }
    return SendFrame(io, frame, length, result);
}

/* Sends an EDL sub-command and waits for the matching Command Complete. */
INT32 ExecEdl(const QcaIo *io, UINT8 subCommand, const UINT8 *extra, UINT32 extraLength,
              UINT8 *event, UINT32 cap, UINT32 *outLength, UINT32 timeoutMs, QcaResult *result)
{
    UINT8 params[255];
    HciCommandComplete cc;
    INT32 rc;

    if (extraLength > 254u) {
        return kQcaErrArg;
    }
    params[0] = subCommand;
    for (UINT32 i = 0u; i < extraLength; ++i) {
        params[1u + i] = extra[i];
    }
    {
        UINT8 frame[kH4MaxCommandFrame];
        const UINT32 frameLen = h4EncodeCommand(frame, (UINT32)sizeof(frame), kOpEdl, params,
                                                (UINT8)(1u + extraLength));
        if (frameLen == 0u) {
            return kQcaErrArg;
        }
        rc = SendFrame(io, frame, frameLen, result);
        if (rc != kQcaOk) {
            return rc;
        }
    }
    rc = WaitComplete(io, kOpEdl, event, cap, outLength, timeoutMs, result);
    if (rc != kQcaOk) {
        return rc;
    }
    if (hciParseCommandComplete(event, *outLength, &cc) == FALSE) {
        return kQcaErrBadReply;
    }
    if (qcaEdlReply(&cc, subCommand) == FALSE) {
        if (result != 0) {
            ++result->unmatched;
        }
        return kQcaErrBadReply;
    }
    return kQcaOk;
}

INT32 ExecCommand(const QcaIo *io, UINT16 opcode, const UINT8 *params, UINT8 paramLen,
                  UINT8 *event, UINT32 cap, UINT32 *outLength, UINT32 timeoutMs,
                  QcaResult *result)
{
    INT32 rc = SendRawCommand(io, opcode, params, paramLen, result);
    if (rc != kQcaOk) {
        return rc;
    }
    rc = WaitComplete(io, opcode, event, cap, outLength, timeoutMs, result);
    if (rc != kQcaOk) {
        return rc;
    }
    return kQcaOk;
}

} /* namespace */

/* ============================================================================================
 * H4 decoder / encoders
 * ============================================================================================ */
VOID h4DecoderReset(H4Decoder *decoder)
{
    if (decoder == 0) {
        return;
    }
    decoder->type = 0u;
    decoder->have = 0u;
    decoder->need = 0u;
    decoder->header = 0u;
    decoder->skip = FALSE;
}

VOID h4DecoderInit(H4Decoder *decoder)
{
    if (decoder == 0) {
        return;
    }
    ZeroBytes(decoder, (UINT32)sizeof(*decoder));
}

UINT32 h4DecoderFeed(H4Decoder *decoder, const UINT8 *in, UINT32 length,
                     H4Sink sink, VOID *sinkCtx)
{
    UINT32 i;

    if (decoder == 0 || (in == 0 && length != 0u)) {
        return 0u;
    }
    for (i = 0u; i < length; ++i) {
        const UINT8 b = in[i];
        ++decoder->stats.bytes;

        if (decoder->type == 0u) {
            if (h4IsIbs(b) != FALSE) {
                ++decoder->stats.ibs;
                if (sink != 0) {
                    sink(sinkCtx, b, static_cast<const UINT8 *>(0), 0u);
                }
                continue;
            }
            decoder->header = HeaderLength(b);
            if (decoder->header == 0u) {
                ++decoder->stats.resyncs;
                continue;
            }
            decoder->type = b;
            decoder->have = 0u;
            decoder->need = decoder->header;
            decoder->skip = FALSE;
            continue;
        }

        if (decoder->skip == FALSE) {
            if (decoder->have >= kH4MaxFrame) {
                /* Defensive: cannot happen because `need` is bounded. */
                decoder->skip = TRUE;
                ++decoder->stats.oversized;
            } else {
                decoder->buf[decoder->have] = b;
            }
        }
        ++decoder->have;
        if (decoder->have < decoder->need) {
            continue;
        }
        if (decoder->need == decoder->header) {
            const UINT32 payload = PayloadLength(decoder);
            decoder->need = decoder->header + payload;
            if (decoder->need > kH4MaxFrame) {
                decoder->skip = TRUE;
                ++decoder->stats.oversized;
            }
            if (payload != 0u) {
                continue;
            }
        }
        if (decoder->skip == FALSE) {
            ++decoder->stats.packets;
            if (sink != 0) {
                sink(sinkCtx, decoder->type, decoder->buf, decoder->have);
            }
        }
        decoder->type = 0u;
        decoder->have = 0u;
        decoder->need = 0u;
        decoder->header = 0u;
        decoder->skip = FALSE;
    }
    return length;
}

BOOL h4DecoderIdle(const H4Decoder *decoder)
{
    return (decoder != 0 && decoder->type == 0u) ? TRUE : FALSE;
}

UINT32 h4EncodeCommand(UINT8 *out, UINT32 cap, UINT16 opcode, const UINT8 *params, UINT8 paramLen)
{
    UINT32 i;

    if (out == 0 || cap < 4u + (UINT32)paramLen) {
        return 0u;
    }
    if (paramLen != 0u && params == 0) {
        return 0u;
    }
    out[0] = kH4Command;
    out[1] = (UINT8)(opcode & 0xFFu);
    out[2] = (UINT8)(opcode >> 8);
    out[3] = paramLen;
    for (i = 0u; i < (UINT32)paramLen; ++i) {
        out[4u + i] = params[i];
    }
    return 4u + (UINT32)paramLen;
}

UINT32 h4EncodeAcl(UINT8 *out, UINT32 cap, UINT16 handle, UINT8 flags,
                   const UINT8 *data, UINT16 length)
{
    UINT32 i;
    UINT16 header;

    if (out == 0 || cap < 5u + (UINT32)length || handle > 0x0EFFu) {
        return 0u;
    }
    if (length != 0u && data == 0) {
        return 0u;
    }
    header = (UINT16)(handle | ((UINT16)(flags & 0x0Fu) << 12));
    out[0] = kH4Acl;
    out[1] = (UINT8)(header & 0xFFu);
    out[2] = (UINT8)(header >> 8);
    out[3] = (UINT8)(length & 0xFFu);
    out[4] = (UINT8)(length >> 8);
    for (i = 0u; i < (UINT32)length; ++i) {
        out[5u + i] = data[i];
    }
    return 5u + (UINT32)length;
}

/* ============================================================================================
 * HCI event views
 * ============================================================================================ */
BOOL hciParseCommandComplete(const UINT8 *event, UINT32 length, HciCommandComplete *out)
{
    UINT32 paramLen;

    if (event == 0 || out == 0 || length < 6u || event[0] != kHciEvCommandComplete) {
        return FALSE;
    }
    paramLen = (UINT32)event[1];
    if (paramLen < 4u || length < 2u + paramLen || 2u + paramLen > kHciEventMax) {
        return FALSE;
    }
    out->numCompleted = event[2];
    out->opcode = (UINT16)((UINT16)event[3] | ((UINT16)event[4] << 8));
    out->retLen = (UINT32)event[5];
    if (out->retLen > paramLen - 4u) {
        return FALSE;
    }
    out->ret = event + 6;
    out->status = (out->retLen > 0u) ? out->ret[0] : 0u;
    return TRUE;
}

BOOL hciParseCommandStatus(const UINT8 *event, UINT32 length, HciCommandStatus *out)
{
    UINT32 paramLen;

    if (event == 0 || out == 0 || length < 6u || event[0] != kHciEvCommandStatus) {
        return FALSE;
    }
    paramLen = (UINT32)event[1];
    if (paramLen < 4u || length < 2u + paramLen || 2u + paramLen > kHciEventMax) {
        return FALSE;
    }
    out->status = event[2];
    out->opcode = (UINT16)((UINT16)event[4] | ((UINT16)event[5] << 8));
    return TRUE;
}

/* ============================================================================================
 * QCA helpers and reply parsers
 * ============================================================================================ */
BOOL qcaBaudCode(UINT32 baud, UINT8 *outCode)
{
    for (UINT32 i = 0u; i < kBaudCodeCount; ++i) {
        if (kBaudCodes[i].baud == baud) {
            if (outCode != 0) {
                *outCode = kBaudCodes[i].code;
            }
            return TRUE;
        }
    }
    return FALSE;
}

UINT32 qcaSelectBaud(UINT32 requested, UINT8 *outCode)
{
    UINT32 bestBaud = kMinBaud;
    UINT8 bestCode = 0u;

    for (UINT32 i = 0u; i < kBaudCodeCount; ++i) {
        if (kBaudCodes[i].code > kBaudCodeMax || kBaudCodes[i].baud > kMaxBaud) {
            continue;
        }
        if (kBaudCodes[i].baud <= requested && kBaudCodes[i].baud >= bestBaud) {
            if (kBaudCodes[i].baud > bestBaud || bestCode == 0u) {
                bestBaud = kBaudCodes[i].baud;
                bestCode = kBaudCodes[i].code;
            }
        }
    }
    if (outCode != 0) {
        *outCode = bestCode;
    }
    return bestBaud;
}

UINT32 qcaPeriBaudFrame(UINT8 out[kPeriFrameBytes], UINT8 code)
{
    static const UINT8 frame[kPeriFrameBytes] = { 0x31u, 0x00u, 0xF1u, 0xFFu, 0x02u, 0x02u, 0x00u };

    if (out == 0 || code > kBaudCodeMax) {
        return 0u;
    }
    for (UINT32 i = 0u; i < kPeriFrameBytes; ++i) {
        out[i] = frame[i];
    }
    out[kPeriFrameBytes - 1u] = code;
    return kPeriFrameBytes;
}

UINT32 qcaEncodeEdl(UINT8 *out, UINT32 cap, UINT8 subCommand)
{
    return h4EncodeCommand(out, cap, kOpEdl, &subCommand, 1u);
}

UINT32 qcaEncodeSegment(UINT8 *out, UINT32 cap, const UINT8 *data, UINT32 length)
{
    UINT8 params[2u + kQcaSegmentMax];
    UINT32 i;

    if (data == 0 || length == 0u || length > kQcaSegmentMax) {
        return 0u;
    }
    params[0] = kEdlTlvSegment;
    params[1] = (UINT8)length;
    for (i = 0u; i < length; ++i) {
        params[2u + i] = data[i];
    }
    return h4EncodeCommand(out, cap, kOpEdl, params, (UINT8)(2u + length));
}

UINT32 qcaEncodeSetBaud(UINT8 *out, UINT32 cap, UINT8 code)
{
    if (code > kBaudCodeMax) {
        return 0u;
    }
    return h4EncodeCommand(out, cap, kOpSetBaud, &code, 1u);
}

UINT32 qcaEncodeDisableLogging(UINT8 *out, UINT32 cap)
{
    const UINT8 params[2] = { kLoggingSubOp, 0x00u };
    return h4EncodeCommand(out, cap, kOpLogging, params, 2u);
}

UINT32 qcaEncodeWriteBdAddr(UINT8 *out, UINT32 cap, const UINT8 address[6])
{
    if (address == 0) {
        return 0u;
    }
    return h4EncodeCommand(out, cap, kOpWriteBdAddr, address, 6u);
}

UINT32 qcaEncodePlain(UINT8 *out, UINT32 cap, UINT16 opcode)
{
    return h4EncodeCommand(out, cap, opcode, 0, 0u);
}

BOOL qcaEdlReply(const HciCommandComplete *cc, UINT8 subCommand)
{
    if (cc == 0 || cc->opcode != kOpEdl || cc->retLen < 2u) {
        return FALSE;
    }
    return (cc->ret[0] == 0u && cc->ret[1] == subCommand) ? TRUE : FALSE;
}

BOOL qcaParseVersion(const UINT8 *event, UINT32 length, QcaVersion *out)
{
    HciCommandComplete cc;
    const UINT8 *p;
    QcaVersion v;

    if (out == 0 || hciParseCommandComplete(event, length, &cc) == FALSE) {
        return FALSE;
    }
    if (qcaEdlReply(&cc, kEdlVersion) == FALSE || cc.retLen != 15u) {
        return FALSE;
    }
    ZeroBytes(&v, (UINT32)sizeof(v));
    p = cc.ret + 3u;
    v.product = hciLe32(p);
    v.patch = hciLe16(p + 4u);
    v.rom = hciLe16(p + 6u);
    v.soc = hciLe32(p + 8u);
    v.controller = (v.soc << 16) | (UINT32)v.rom;
    v.romCode = (UINT8)(((v.controller & 0x0F00u) >> 4) | (v.controller & 0x0Fu));
    if (v.soc == 0u || v.rom == 0u) {
        return FALSE;
    }
    *out = v;
    return TRUE;
}

BOOL qcaParseBoardId(const UINT8 *event, UINT32 length, UINT16 *outBoardId)
{
    HciCommandComplete cc;

    if (outBoardId == 0 || hciParseCommandComplete(event, length, &cc) == FALSE) {
        return FALSE;
    }
    if (qcaEdlReply(&cc, kEdlBoardId) == FALSE || cc.retLen < 5u) {
        return FALSE;
    }
    *outBoardId = (UINT16)(((UINT16)cc.ret[3] << 8) | (UINT16)cc.ret[4]);
    return TRUE;
}

BOOL qcaParseBuildInfo(const UINT8 *event, UINT32 length, CHAR8 *out, UINT32 cap)
{
    HciCommandComplete cc;
    UINT32 n;

    if (out == 0 || cap == 0u || hciParseCommandComplete(event, length, &cc) == FALSE) {
        return FALSE;
    }
    if (qcaEdlReply(&cc, kEdlBuildInfo) == FALSE || cc.retLen < 3u) {
        return FALSE;
    }
    if (cc.retLen < 3u + (UINT32)cc.ret[2]) {
        return FALSE;
    }
    n = (UINT32)cc.ret[2];
    if (n > cap - 1u) {
        n = cap - 1u;
    }
    for (UINT32 i = 0u; i < n; ++i) {
        const UINT8 c = cc.ret[3u + i];
        out[i] = (c >= 0x20u && c < 0x7Fu) ? (CHAR8)c : (CHAR8)'?';
    }
    out[n] = 0;
    return TRUE;
}

BOOL qcaSegmentAck(const UINT8 *event, UINT32 length)
{
    HciCommandComplete cc;

    if (hciParseCommandComplete(event, length, &cc) == FALSE) {
        return FALSE;
    }
    return (qcaEdlReply(&cc, kEdlTlvSegment) != FALSE && cc.retLen == 2u) ? TRUE : FALSE;
}

BOOL qcaParseLocalVersion(const UINT8 *event, UINT32 length, LocalVersion *out)
{
    HciCommandComplete cc;
    LocalVersion l;

    if (out == 0 || hciParseCommandComplete(event, length, &cc) == FALSE) {
        return FALSE;
    }
    if (cc.opcode != kOpReadLocalVersion || cc.retLen != 9u || cc.ret[0] != 0u) {
        return FALSE;
    }
    ZeroBytes(&l, (UINT32)sizeof(l));
    l.hci = cc.ret[1];
    l.hciRevision = hciLe16(cc.ret + 2u);
    l.lmp = cc.ret[4];
    l.manufacturer = hciLe16(cc.ret + 5u);
    l.lmpSubversion = hciLe16(cc.ret + 7u);
    *out = l;
    return TRUE;
}

/* ============================================================================================
 * Firmware names, plans, NVM patch
 * ============================================================================================ */
BOOL qcaRampatchName(CHAR8 *out, UINT32 cap, UINT8 rom)
{
    UINT32 at = 0u;

    if (out == 0 || cap == 0u) {
        return FALSE;
    }
    out[0] = 0;
    if (StrAppend(out, cap, &at, "gngbtfw") == FALSE ||
        AppendHex(out, cap, &at, rom, 2u) == FALSE ||
        StrAppend(out, cap, &at, ".mbn") == FALSE) {
        return FALSE;
    }
    return TRUE;
}

BOOL qcaNvmName(CHAR8 *out, UINT32 cap, UINT8 rom, UINT16 boardId)
{
    UINT32 at = 0u;

    if (out == 0 || cap == 0u) {
        return FALSE;
    }
    out[0] = 0;
    if (StrAppend(out, cap, &at, "gngbtnv") == FALSE ||
        AppendHex(out, cap, &at, rom, 2u) == FALSE) {
        return FALSE;
    }
    if (boardId == 0u || boardId == 0xFFFFu) {
        return StrAppend(out, cap, &at, ".bin");
    }
    if (StrAppend(out, cap, &at, ".b") == FALSE ||
        AppendHex(out, cap, &at, boardId, 2u) == FALSE) {
        return FALSE;
    }
    return TRUE;
}

BOOL qcaFirmwarePath(CHAR8 *out, UINT32 cap, const CHAR8 *fileName)
{
    UINT32 at = 0u;

    if (out == 0 || cap == 0u || fileName == 0) {
        return FALSE;
    }
    out[0] = 0;
    if (StrAppend(out, cap, &at, "image/") == FALSE ||
        StrAppend(out, cap, &at, fileName) == FALSE) {
        return FALSE;
    }
    return TRUE;
}

BOOL qcaPlanDownload(const UINT8 *head, UINT32 headBytes, UINT32 fileBytes, BOOL nvm,
                     DownloadPlan *out)
{
    DownloadPlan p;

    if (out == 0) {
        return FALSE;
    }
    ZeroBytes(&p, (UINT32)sizeof(p));
    p.ok = FALSE;
    p.bytes = fileBytes;
    p.segments = (fileBytes + kQcaSegmentMax - 1u) / kQcaSegmentMax;
    if (fileBytes == 0u) {
        *out = p;
        return FALSE;
    }
    if (nvm != FALSE) {
        if (fileBytes < 4u) {
            *out = p;
            return FALSE;
        }
        p.kind = kFirmwareTlvNvm;
        p.mode = 0u;
    } else if (head != 0 && headBytes >= 7u &&
               head[0] == 0x7Fu && head[1] == 'E' && head[2] == 'L' && head[3] == 'F') {
        p.kind = kFirmwareElf;
        p.mode = 3u;
    } else {
        if (fileBytes < 4u + 24u || head == 0 || headBytes < 15u) {
            *out = p;
            return FALSE;
        }
        p.kind = kFirmwareTlvPatch;
        p.mode = head[14];
    }
    p.ok = TRUE;
    *out = p;
    return TRUE;
}

BOOL qcaSegmentWaits(const DownloadPlan *plan, UINT32 index, UINT32 bytes)
{
    if (plan == 0) {
        return TRUE;
    }
    if (index + 1u >= plan->segments || bytes < kQcaSegmentMax) {
        return TRUE;
    }
    return (plan->mode != 1u && plan->mode != 3u) ? TRUE : FALSE;
}

BOOL qcaPatchNvm(UINT8 *file, UINT32 bytes, UINT8 baudCode, INT32 ibs, INT32 deepSleep,
                 NvmInfo *out)
{
    NvmInfo info;
    UINT32 at = 0u;
    UINT32 typeLen;
    UINT32 length;
    UINT32 data;
    UINT32 idx = 0u;

    if (out == 0) {
        return FALSE;
    }
    ZeroBytes(&info, (UINT32)sizeof(info));
    info.ok = FALSE;
    if (file == 0 || bytes < 4u) {
        info.why = "shorter than its header";
        *out = info;
        return FALSE;
    }
    typeLen = hciLe32(file);
    if ((typeLen & 0xFFu) == 4u) {
        if (bytes < 8u) {
            info.why = "an enclosing header without a second one";
            *out = info;
            return FALSE;
        }
        if ((typeLen >> 8) != bytes - 4u) {
            info.why = "the enclosing length does not match the file";
            *out = info;
            return FALSE;
        }
        at = 4u;
        typeLen = hciLe32(file + 4u);
    }
    if ((typeLen & 0xFFu) != 2u) {
        info.ok = TRUE;
        info.why = "not a tag list";
        *out = info;
        return TRUE;
    }
    length = typeLen >> 8;
    data = at + 4u;
    if (length == 0u) {
        info.why = "empty tag list";
        *out = info;
        return FALSE;
    }
    if (bytes < data + length) {
        info.why = "the tag list is longer than the file";
        *out = info;
        return FALSE;
    }
    while (idx + 12u <= length) {
        UINT8 *tag = file + data + idx;
        const UINT16 id = hciLe16(tag);
        const UINT16 tagLen = hciLe16(tag + 2u);
        UINT8 *payload;

        if (length < idx + 12u + (UINT32)tagLen) {
            info.why = "a tag runs past the list";
            *out = info;
            return FALSE;
        }
        payload = tag + 12u;
        ++info.tags;
        if (id == kTagBdAddr) {
            if (tagLen != 6u) {
                info.why = "the address tag is not six bytes";
                *out = info;
                return FALSE;
            }
            info.hasBdAddr = TRUE;
            info.addressOffset = (UINT32)(payload - file);
        } else if (id == kTagHci) {
            if (tagLen < 3u) {
                info.why = "the HCI tag is shorter than three bytes";
                *out = info;
                return FALSE;
            }
            info.hasHci = TRUE;
            info.hciBefore = payload[0];
            info.baudBefore = payload[1];
            if (ibs == 1) {
                payload[0] = (UINT8)(payload[0] | 0x80u);
            } else if (ibs == 0) {
                payload[0] = (UINT8)(payload[0] & 0x7Fu);
            }
            payload[1] = baudCode;
            info.hciAfter = payload[0];
            info.baudAfter = payload[1];
        } else if (id == kTagDeepSleep) {
            if (tagLen < 1u) {
                info.why = "the sleep tag is empty";
                *out = info;
                return FALSE;
            }
            info.hasSleep = TRUE;
            info.sleepBefore = payload[0];
            if (deepSleep == 1) {
                payload[0] = (UINT8)(payload[0] | 0x01u);
            } else if (deepSleep == 0) {
                payload[0] = (UINT8)(payload[0] & 0xFEu);
            }
            info.sleepAfter = payload[0];
        }
        idx += 12u + (UINT32)tagLen;
    }
    if (idx != length) {
        info.why = "truncated tag header";
        *out = info;
        return FALSE;
    }
    info.ok = TRUE;
    *out = info;
    return TRUE;
}

/* ============================================================================================
 * BD_ADDR
 * ============================================================================================ */
BOOL addressValid(const UINT8 address[6])
{
    BOOL allZero = TRUE;
    BOOL allOnes = TRUE;

    if (address == 0) {
        return FALSE;
    }
    if ((address[0] & 0x01u) != 0u) {
        return FALSE; /* multicast */
    }
    for (UINT32 i = 0u; i < 6u; ++i) {
        if (address[i] != 0u) {
            allZero = FALSE;
        }
        if (address[i] != 0xFFu) {
            allOnes = FALSE;
        }
    }
    return (allZero == FALSE && allOnes == FALSE) ? TRUE : FALSE;
}

BOOL addressDeriveLocal(const UINT8 *seed, UINT32 seedLen, UINT8 out[6])
{
    static const CHAR8 domain[] = "unixnu-bluetooth";
    UINT64 hash = 0xCBF29CE484222325ULL;
    BOOL nonzero = FALSE;
    UINT8 address[6];

    if (seed == 0 || seedLen < 8u || out == 0) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < (UINT32)(sizeof(domain) - 1u); ++i) {
        hash = (hash ^ (UINT64)(UINT8)domain[i]) * 0x100000001B3ULL;
    }
    for (UINT32 i = 0u; i < seedLen; ++i) {
        if (seed[i] != 0u) {
            nonzero = TRUE;
        }
        hash = (hash ^ (UINT64)seed[i]) * 0x100000001B3ULL;
    }
    if (nonzero == FALSE) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < 6u; ++i) {
        address[i] = (UINT8)(hash >> (i * 8u));
    }
    address[0] = (UINT8)((address[0] & 0xFEu) | 0x02u); /* unicast, locally administered */
    if (addressValid(address) == FALSE) {
        return FALSE;
    }
    CopyBytes(out, address, 6u);
    return TRUE;
}

/* ============================================================================================
 * QCA set-up state machine
 * ============================================================================================ */
const CHAR8 *qcaErrorName(INT32 error)
{
    switch (error) {
    case kQcaOk: return "none";
    case kQcaErrArg: return "bad arguments";
    case kQcaErrTransport: return "the UART failed";
    case kQcaErrTimeout: return "no reply within the timeout";
    case kQcaErrBadReply: return "a reply of the wrong shape";
    case kQcaErrStatus: return "a command failed (status)";
    case kQcaErrHardware: return "the controller reported a hardware error";
    case kQcaErrNoFile: return "a firmware file is missing";
    case kQcaErrBadFile: return "a firmware file is not usable";
    case kQcaErrBaud: return "the controller does not answer at the new speed";
    default: return "?";
    }
}

VOID qcaOptionsInit(QcaOptions *options)
{
    if (options == 0) {
        return;
    }
    ZeroBytes(options, (UINT32)sizeof(*options));
    options->operBaud = kMaxBaud;
    options->flags = kQcaOptPeri | kQcaOptResetFirst | kQcaOptVerifyBaud | kQcaOptRequireFirmware;
    options->commandTimeoutMs = 3000u;
    options->finalSegmentTimeoutMs = 10000u;
}

VOID qcaSetupInit(QcaState *state, const QcaOptions *options)
{
    if (state == 0 || options == 0) {
        return;
    }
    ZeroBytes(state, (UINT32)sizeof(*state));
    state->options = *options;
    state->step = ((options->flags & kQcaOptResetFirst) != 0u) ? (UINT32)kStepReset0
                                                                : (UINT32)kStepVersion;
    state->result.step = (INT32)state->step;
    state->result.baud = kInitBaud;
    state->result.reset0Status = 0xFFu;
    if (options->seedLen >= 8u && options->seedLen <= (UINT32)sizeof(options->seed)) {
        if (addressDeriveLocal(options->seed, options->seedLen, state->fallback) != FALSE) {
            state->haveFallback = TRUE;
        }
    }
    if ((options->flags & kQcaOptPrivateAddress) != 0u &&
        addressValid(options->privateAddress) != FALSE) {
        CopyBytes(state->target, options->privateAddress, 6u);
        state->haveTarget = TRUE;
    }
}

namespace {

VOID QcaStepNotify(const QcaIo *io, UINT32 step, const CHAR8 *name)
{
    if (io != 0 && io->step != 0) {
        io->step(io->ctx, step, name);
    }
}

VOID QcaSleep(const QcaIo *io, UINT32 ms)
{
    if (io != 0 && io->sleepMs != 0 && ms != 0u) {
        io->sleepMs(io->ctx, ms);
    }
}

/* One firmware segment through the EDL segment command. */
INT32 SendSegment(const QcaIo *io, const UINT8 *data, UINT32 length, QcaResult *result)
{
    UINT8 frame[kH4MaxCommandFrame];
    const UINT32 frameLen = qcaEncodeSegment(frame, (UINT32)sizeof(frame), data, length);

    if (frameLen == 0u) {
        return kQcaErrArg;
    }
    return SendFrame(io, frame, frameLen, result);
}

INT32 WaitSegmentAck(const QcaIo *io, UINT8 *event, UINT32 cap, UINT32 timeoutMs,
                     QcaResult *result)
{
    UINT32 eventLen = 0u;
    INT32 rc = WaitComplete(io, kOpEdl, event, cap, &eventLen, timeoutMs, result);

    if (rc != kQcaOk) {
        return rc;
    }
    if (qcaSegmentAck(event, eventLen) == FALSE) {
        if (result != 0) {
            ++result->unmatched;
        }
        return kQcaErrBadReply;
    }
    if (result != 0) {
        ++result->acks;
    }
    return kQcaOk;
}

/* Streams a file from the injected reader in EDL segments. Returns 0 on success, 1 when
 * skipped because neither the reader nor the file is present (and it is not required),
 * or a negative QcaSetupError. */
INT32 RampatchDownload(const QcaIo *io, const QcaOptions *o, QcaResult *r,
                       const CHAR8 *path)
{
    UINT8 head[16];
    UINT32 size = 0u;
    UINT32 headBytes;
    DownloadPlan plan;
    INT32 rc;

    if (io->fwSize == 0 || io->fwRead == 0) {
        return ((o->flags & kQcaOptRequireFirmware) != 0u) ? kQcaErrNoFile : 1;
    }
    if (io->fwSize(io->ctx, path, &size) == FALSE || size == 0u) {
        return ((o->flags & kQcaOptRequireFirmware) != 0u) ? kQcaErrNoFile : 1;
    }
    headBytes = (size < (UINT32)sizeof(head)) ? size : (UINT32)sizeof(head);
    if (io->fwRead(io->ctx, path, 0u, head, headBytes) == FALSE) {
        return kQcaErrBadFile;
    }
    if (qcaPlanDownload(head, headBytes, size, FALSE, &plan) == FALSE) {
        return kQcaErrBadFile;
    }
    r->rampatchBytes = size;
    r->rampatchSegments = plan.segments;
    for (UINT32 index = 0u; index < plan.segments; ++index) {
        UINT8 segment[kQcaSegmentMax];
        const UINT32 offset = index * kQcaSegmentMax;
        const UINT32 segmentLength =
            (size - offset < kQcaSegmentMax) ? (size - offset) : kQcaSegmentMax;
        UINT8 ev[kHciEventMax];

        if (io->fwRead(io->ctx, path, offset, segment, segmentLength) == FALSE) {
            return kQcaErrBadFile;
        }
        rc = SendSegment(io, segment, segmentLength, r);
        if (rc != kQcaOk) {
            return rc;
        }
        if (qcaSegmentWaits(&plan, index, segmentLength) != FALSE) {
            const UINT32 timeoutMs =
                (index + 1u >= plan.segments) ? o->finalSegmentTimeoutMs : o->commandTimeoutMs;
            rc = WaitSegmentAck(io, ev, (UINT32)sizeof(ev), timeoutMs, r);
            if (rc != kQcaOk) {
                return rc;
            }
        }
    }
    return kQcaOk;
}

/* NVM is read whole into the caller's buffer, patched in place, then streamed from it. */
INT32 NvmDownload(const QcaIo *io, const QcaOptions *o, QcaResult *r, const CHAR8 *path,
                  UINT8 baudCode)
{
    UINT32 size = 0u;
    DownloadPlan plan;
    INT32 rc;

    if (io->fwSize == 0 || io->fwRead == 0) {
        return ((o->flags & kQcaOptRequireFirmware) != 0u) ? kQcaErrNoFile : 1;
    }
    if (io->fwSize(io->ctx, path, &size) == FALSE || size == 0u) {
        return ((o->flags & kQcaOptRequireFirmware) != 0u) ? kQcaErrNoFile : 1;
    }
    if (size < 4u || o->nvmBuffer == 0 || size > o->nvmBufferBytes ||
        size > kFirmwareMaxBytes) {
        return kQcaErrBadFile;
    }
    if (io->fwRead(io->ctx, path, 0u, o->nvmBuffer, size) == FALSE) {
        return kQcaErrBadFile;
    }
    if (qcaPatchNvm(o->nvmBuffer, size, baudCode, (INT32)o->ibs, (INT32)o->deepSleep,
                    &r->nvmInfo) == FALSE) {
        return kQcaErrBadFile;
    }
    if (qcaPlanDownload(o->nvmBuffer, 15u, size, TRUE, &plan) == FALSE) {
        return kQcaErrBadFile;
    }
    r->nvmBytes = size;
    r->nvmSegments = plan.segments;
    for (UINT32 index = 0u; index < plan.segments; ++index) {
        UINT8 ev[kHciEventMax];
        const UINT32 offset = index * kQcaSegmentMax;
        const UINT32 segmentLength =
            (size - offset < kQcaSegmentMax) ? (size - offset) : kQcaSegmentMax;

        rc = SendSegment(io, o->nvmBuffer + offset, segmentLength, r);
        if (rc != kQcaOk) {
            return rc;
        }
        if (qcaSegmentWaits(&plan, index, segmentLength) != FALSE) {
            const UINT32 timeoutMs =
                (index + 1u >= plan.segments) ? o->finalSegmentTimeoutMs : o->commandTimeoutMs;
            rc = WaitSegmentAck(io, ev, (UINT32)sizeof(ev), timeoutMs, r);
            if (rc != kQcaOk) {
                return rc;
            }
        }
    }
    return kQcaOk;
}

/* Read BD_ADDR into `out`. Returns 0 on a shaped reply, negative otherwise. */
INT32 ReadBdAddr(const QcaIo *io, UINT8 *event, UINT32 cap, UINT32 *outLength,
                 UINT32 timeoutMs, QcaResult *r, UINT8 out[6], BOOL *outShaped)
{
    HciCommandComplete cc;
    INT32 rc = ExecCommand(io, kOpReadBdAddr, 0, 0u, event, cap, outLength, timeoutMs, r);

    *outShaped = FALSE;
    if (rc == kQcaErrTimeout || rc == kQcaErrStatus || rc == kQcaErrBadReply) {
        return 0;
    }
    if (rc != kQcaOk) {
        return rc;
    }
    if (hciParseCommandComplete(event, *outLength, &cc) == FALSE || cc.retLen != 7u) {
        return 0;
    }
    CopyBytes(out, cc.ret + 1u, 6u);
    *outShaped = TRUE;
    return 0;
}

INT32 WriteBdAddr(const QcaIo *io, UINT8 *event, UINT32 cap, UINT32 *outLength,
                  UINT32 timeoutMs, QcaResult *r, const UINT8 address[6])
{
    UINT8 frame[kH4MaxCommandFrame];
    const UINT32 frameLen = qcaEncodeWriteBdAddr(frame, (UINT32)sizeof(frame), address);

    if (frameLen == 0u) {
        return kQcaErrArg;
    }
    INT32 rc = SendFrame(io, frame, frameLen, r);
    if (rc != kQcaOk) {
        return rc;
    }
    return WaitComplete(io, kOpWriteBdAddr, event, cap, outLength, timeoutMs, r);
}

INT32 ReadLocalVersion(const QcaIo *io, UINT8 *event, UINT32 cap, UINT32 *outLength,
                       UINT32 timeoutMs, QcaResult *r)
{
    return ExecCommand(io, kOpReadLocalVersion, 0, 0u, event, cap, outLength, timeoutMs, r);
}

} /* namespace */

INT32 qcaSetupStep(QcaState *state, const QcaIo *io)
{
    QcaOptions *o;
    QcaResult *r;
    UINT8 ev[kHciEventMax];
    UINT32 evLen = 0u;
    INT32 rc = kQcaOk;

    if (state == 0 || io == 0) {
        return kQcaErrArg;
    }
    if (state->done != FALSE) {
        return 1;
    }
    if (io->send == 0 || io->pollEvent == 0) {
        return kQcaErrArg;
    }
    o = &state->options;
    r = &state->result;
    r->step = (INT32)state->step;

    switch (state->step) {
    case kStepReset0:
        QcaStepNotify(io, state->step, "reset0");
        if ((o->flags & kQcaOptResetFirst) != 0u) {
            rc = ExecCommand(io, kOpReset, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                             o->commandTimeoutMs, r);
            if (rc == kQcaErrStatus) {
                r->reset0 = rc;
                r->reset0Status = r->lastStatus;
                rc = kQcaOk; /* noted, not fatal */
            } else if (rc == kQcaErrTimeout) {
                r->reset0 = rc;
                r->reset0Status = 0xFFu;
                rc = kQcaOk; /* the ROM may still answer the version */
            } else if (rc == kQcaOk) {
                r->reset0 = 0;
                r->reset0Status = r->lastStatus;
            }
            if (rc != kQcaOk) {
                break;
            }
        }
        state->step = kStepVersion;
        break;

    case kStepVersion: {
        QcaStepNotify(io, state->step, "version");
        rc = ExecEdl(io, kEdlVersion, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                     o->commandTimeoutMs, r);
        if (rc == kQcaOk && qcaParseVersion(ev, evLen, &r->version) == FALSE) {
            rc = kQcaErrBadReply;
        }
        if (rc == kQcaOk) {
            state->step = kStepPeriBaud;
        }
        break;
    }

    case kStepPeriBaud: {
        QcaStepNotify(io, state->step, "peri-baud");
        if ((o->flags & kQcaOptPeri) != 0u && o->operBaud != kInitBaud) {
            UINT8 code = 0u;
            UINT8 frame[kPeriFrameBytes];
            const UINT8 wake = kIbsWakeInd;

            if (qcaBaudCode(o->operBaud, &code) == FALSE) {
                rc = kQcaErrBaud;
                break;
            }
            rc = SendFrame(io, &wake, 1u, r);
            if (rc != kQcaOk) {
                break;
            }
            QcaSleep(io, 10u);
            if (qcaPeriBaudFrame(frame, code) == 0u) {
                rc = kQcaErrBaud;
                break;
            }
            rc = SendFrame(io, frame, kPeriFrameBytes, r);
            if (rc != kQcaOk) {
                break;
            }
            QcaSleep(io, 100u);
        }
        state->step = kStepBaud;
        break;
    }

    case kStepBaud: {
        UINT8 code = 0u;
        UINT8 frame[kH4MaxCommandFrame];

        QcaStepNotify(io, state->step, "baud");
        if (o->operBaud == kInitBaud || o->operBaud == 0u) {
            r->baud = kInitBaud;
            state->step = kStepRampatch;
            break;
        }
        if (qcaBaudCode(o->operBaud, &code) == FALSE || io->setBaud == 0) {
            rc = kQcaErrBaud;
            break;
        }
        if (io->setBaud(io->ctx, kInitBaud, FALSE) < 0) {
            rc = kQcaErrTransport;
            break;
        }
        {
            const UINT32 frameLen = qcaEncodeSetBaud(frame, (UINT32)sizeof(frame), code);
            if (frameLen == 0u) {
                rc = kQcaErrArg;
                break;
            }
            rc = SendFrame(io, frame, frameLen, r);
            if (rc != kQcaOk) {
                break;
            }
            rc = WaitComplete(io, kOpSetBaud, ev, (UINT32)sizeof(ev), &evLen,
                              o->commandTimeoutMs, r);
            if (rc != kQcaOk) {
                break;
            }
        }
        if (io->drain != 0 && io->drain(io->ctx, o->commandTimeoutMs) < 0) {
            rc = kQcaErrTransport;
            break;
        }
        QcaSleep(io, 10u);
        if (io->setBaud(io->ctx, o->operBaud, TRUE) < 0) {
            rc = kQcaErrBaud;
            break;
        }
        QcaSleep(io, 10u);
        if ((o->flags & kQcaOptVerifyBaud) != 0u) {
            rc = ExecEdl(io, kEdlVersion, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                         o->commandTimeoutMs, r);
            if (rc == kQcaOk && qcaParseVersion(ev, evLen, &r->versionAtSpeed) == FALSE) {
                rc = kQcaErrBadReply;
            }
            if (rc != kQcaOk) {
                rc = kQcaErrBaud;
                break;
            }
        }
        r->baud = o->operBaud;
        state->step = kStepRampatch;
        break;
    }

    case kStepRampatch: {
        CHAR8 name[24];
        CHAR8 path[48];

        QcaStepNotify(io, state->step, "rampatch");
        if (r->version.rom == 0u || qcaRampatchName(name, (UINT32)sizeof(name), r->version.romCode) == FALSE) {
            rc = kQcaErrBadFile;
            break;
        }
        StrCopy(r->rampatch, (UINT32)sizeof(r->rampatch), name);
        if (qcaFirmwarePath(path, (UINT32)sizeof(path), name) == FALSE) {
            rc = kQcaErrArg;
            break;
        }
        rc = RampatchDownload(io, o, r, path);
        if (rc == 1) {
            rc = kQcaOk;
            r->rampatch[0] = 0;
            r->rampatchBytes = 0u;
            r->rampatchSegments = 0u;
        }
        if (rc == kQcaOk) {
            state->step = kStepBoardId;
        }
        break;
    }

    case kStepBoardId: {
        UINT16 boardId = 0u;
        BOOL read = FALSE;

        QcaStepNotify(io, state->step, "board-id");
        rc = ExecEdl(io, kEdlBoardId, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                     o->commandTimeoutMs, r);
        if (rc == kQcaOk) {
            read = qcaParseBoardId(ev, evLen, &boardId);
            rc = kQcaOk; /* a failed board id read is not fatal */
        } else if (rc == kQcaErrTransport || rc == kQcaErrHardware || rc == kQcaErrArg) {
            break;
        } else {
            rc = kQcaOk;
        }
        r->boardIdRead = read;
        if (read != FALSE && boardId != 0u && boardId != 0xFFFFu) {
            r->boardId = boardId;
        } else if (o->fallbackBoardId != 0u && o->fallbackBoardId != 0xFFFFu) {
            r->boardId = o->fallbackBoardId;
            r->boardIdOverride = TRUE;
        } else {
            r->boardId = 0u;
        }
        state->step = kStepNvm;
        break;
    }

    case kStepNvm: {
        CHAR8 name[24];
        CHAR8 path[48];
        UINT8 code = 0u;

        QcaStepNotify(io, state->step, "nvm");
        if (r->version.rom == 0u ||
            qcaNvmName(name, (UINT32)sizeof(name), r->version.romCode, r->boardId) == FALSE) {
            rc = kQcaErrBadFile;
            break;
        }
        StrCopy(r->nvm, (UINT32)sizeof(r->nvm), name);
        r->nvmFallback = (r->boardId == 0u || r->boardId == 0xFFFFu) ? TRUE : FALSE;
        if (qcaFirmwarePath(path, (UINT32)sizeof(path), name) == FALSE) {
            rc = kQcaErrArg;
            break;
        }
        if (o->operBaud != kInitBaud) {
            if (qcaBaudCode(o->operBaud, &code) == FALSE) {
                rc = kQcaErrBaud;
                break;
            }
        }
        rc = NvmDownload(io, o, r, path, code);
        if (rc == 1) {
            rc = kQcaOk;
            r->nvm[0] = 0;
            r->nvmBytes = 0u;
            r->nvmSegments = 0u;
        }
        if (rc == kQcaOk) {
            state->step = kStepLogging;
        }
        break;
    }

    case kStepLogging: {
        UINT8 frame[kH4MaxCommandFrame];
        UINT32 frameLen;

        QcaStepNotify(io, state->step, "logging-off");
        frameLen = qcaEncodeDisableLogging(frame, (UINT32)sizeof(frame));
        if (frameLen == 0u) {
            rc = kQcaErrArg;
            break;
        }
        rc = SendFrame(io, frame, frameLen, r);
        if (rc != kQcaOk) {
            break;
        }
        rc = WaitComplete(io, kOpLogging, ev, (UINT32)sizeof(ev), &evLen,
                          o->commandTimeoutMs, r);
        if (rc == kQcaOk) {
            state->step = kStepReset;
        }
        break;
    }

    case kStepReset:
        QcaStepNotify(io, state->step, "reset");
        rc = ExecCommand(io, kOpReset, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                         o->commandTimeoutMs, r);
        if (rc == kQcaOk) {
            state->step = kStepBuildInfo;
        }
        break;

    case kStepBuildInfo:
        QcaStepNotify(io, state->step, "build-info");
        rc = ExecEdl(io, kEdlBuildInfo, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                     o->commandTimeoutMs, r);
        if (rc == kQcaOk) {
            (VOID)qcaParseBuildInfo(ev, evLen, r->build, (UINT32)sizeof(r->build));
        } else if (rc == kQcaErrTransport || rc == kQcaErrHardware || rc == kQcaErrArg) {
            break;
        } else {
            rc = kQcaOk; /* build information is informational */
        }
        state->step = kStepAddress;
        break;

    case kStepAddress: {
        UINT8 current[6];
        BOOL shaped = FALSE;

        QcaStepNotify(io, state->step, "address");
        rc = ReadBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r, current,
                        &shaped);
        if (rc != kQcaOk) {
            break;
        }
        r->addressRead = shaped;
        {
            const BOOL currentValid = (shaped != FALSE && addressValid(current) != FALSE) ? TRUE : FALSE;
            const BOOL candidate = ((o->flags & kQcaOptPrivateAddress) != 0u &&
                                    addressValid(o->privateAddress) != FALSE) ? TRUE : FALSE;

            if (candidate != FALSE) {
                CopyBytes(state->target, o->privateAddress, 6u);
                state->haveTarget = TRUE;
                r->addressKind = 2u;
                if (currentValid != FALSE && SameAddress(current, state->target) != FALSE) {
                    r->addressKept = TRUE;
                    r->addressVerified = TRUE;
                }
            } else if (currentValid != FALSE) {
                r->addressKind = 1u;
                r->addressKept = TRUE;
                r->addressVerified = TRUE;
            } else if (state->haveFallback != FALSE) {
                CopyBytes(state->target, state->fallback, 6u);
                state->haveTarget = TRUE;
                r->addressDerived = TRUE;
                r->addressKind = 3u;
                if (shaped != FALSE && SameAddress(current, state->target) != FALSE) {
                    r->addressKept = TRUE;
                    r->addressVerified = TRUE;
                }
            } else {
                rc = kQcaErrBadReply;
                break;
            }

            if (state->haveTarget != FALSE && r->addressKept == FALSE) {
                rc = WriteBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r,
                                 state->target);
                if (rc != kQcaOk) {
                    break;
                }
                r->addressWritten = TRUE;
                {
                    UINT8 verify[6];
                    BOOL verifyShaped = FALSE;
                    rc = ReadBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r,
                                    verify, &verifyShaped);
                    if (rc != kQcaOk) {
                        break;
                    }
                    if (verifyShaped == FALSE ||
                        SameAddress(verify, state->target) == FALSE) {
                        rc = kQcaErrBadReply;
                        break;
                    }
                    r->addressVerified = TRUE;
                }
            }
        }
        state->step = kStepReset2;
        break;
    }

    case kStepReset2:
        QcaStepNotify(io, state->step, "reset2");
        rc = ExecCommand(io, kOpReset, 0, 0u, ev, (UINT32)sizeof(ev), &evLen,
                         o->commandTimeoutMs, r);
        if (rc == kQcaOk) {
            state->step = kStepLocalVersion;
        }
        break;

    case kStepLocalVersion: {
        UINT8 current[6];
        BOOL shaped = FALSE;

        QcaStepNotify(io, state->step, "local-version");
        rc = ReadLocalVersion(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r);
        if (rc == kQcaOk && qcaParseLocalVersion(ev, evLen, &r->local) == FALSE) {
            rc = kQcaErrBadReply;
            break;
        }
        if (rc != kQcaOk) {
            break;
        }
        rc = ReadBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r, current,
                        &shaped);
        if (rc != kQcaOk) {
            break;
        }
        if (state->haveTarget != FALSE) {
            if (shaped == FALSE || SameAddress(current, state->target) == FALSE) {
                rc = WriteBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r,
                                 state->target);
                if (rc != kQcaOk) {
                    break;
                }
                r->addressRewritten = TRUE;
                r->addressWritten = TRUE;
                rc = ReadBdAddr(io, ev, (UINT32)sizeof(ev), &evLen, o->commandTimeoutMs, r,
                                current, &shaped);
                if (rc != kQcaOk) {
                    break;
                }
                if (shaped == FALSE || SameAddress(current, state->target) == FALSE) {
                    rc = kQcaErrBadReply;
                    break;
                }
            }
            r->addressVerified = TRUE;
        } else if (shaped == FALSE || addressValid(current) == FALSE) {
            rc = kQcaErrBadReply;
            break;
        }
        state->step = kStepDone;
        state->done = TRUE;
        r->step = (INT32)kStepDone;
        r->error = kQcaOk;
        /* Scrub the address material now that it is no longer needed. */
        ZeroBytes(state->target, 6u);
        ZeroBytes(state->fallback, 6u);
        ZeroBytes(state->options.privateAddress, 6u);
        ZeroBytes(state->options.seed, (UINT32)sizeof(state->options.seed));
        state->haveTarget = FALSE;
        state->haveFallback = FALSE;
        return 1;
    }

    case kStepDone:
        return 1;

    default:
        rc = kQcaErrArg;
        break;
    }

    if (rc != kQcaOk) {
        r->error = rc;
        r->step = (INT32)state->step;
    }
    return rc;
}

} /* namespace bt */
