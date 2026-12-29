/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomSpmiV7.cpp — SM8750 SPMI PMIC Arbiter v7 (dual bus, EE 0). */
#include "types.h"
#include "QcomSpmiV7.h"

namespace {

inline BOOL BusValid(UINT32 bus)
{
    return (bus < QCOM_SOC_SPMI_BUS_COUNT) ? (BOOL)1 : (BOOL)0;
}

inline BOOL IoValid(const QcomSpmiIo *io)
{
    return (io != 0 && io->rd32 != 0 && io->wr32 != 0) ? (BOOL)1 : (BOOL)0;
}

VOID ZeroBytes(VOID *p, UINTN n)
{
    UINT8 *b = (UINT8 *)p;
    for (UINTN i = 0; i < n; ++i) {
        b[i] = 0;
    }
}

VOID CopyBytes(UINT8 *dst, const UINT8 *src, UINT32 n)
{
    for (UINT32 i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
}

BOOL SameBytes(const UINT8 *a, const UINT8 *b, UINT32 n)
{
    for (UINT32 i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return (BOOL)0;
        }
    }
    return (BOOL)1;
}

inline UINT32 CmdWord(UINT32 opcode, UINT8 reg, UINT32 len)
{
    return (opcode << QCOM_SPMI_CMD_OPCODE_SHIFT) |
           (((UINT32)reg & QCOM_SPMI_CMD_ADDR_MASK) << QCOM_SPMI_CMD_ADDR_SHIFT) |
           ((len - 1u) & QCOM_SPMI_CMD_BC_MASK);
}

inline UINT32 WordFromBytes(const UINT8 *src, UINT32 n)
{
    UINT32 w = 0;
    for (UINT32 i = 0; i < n && i < 4u; ++i) {
        w |= (UINT32)src[i] << (8u * i);
    }
    return w;
}

inline VOID BytesFromWords(UINT8 *dst, UINT32 n, UINT32 w0, UINT32 w1)
{
    for (UINT32 i = 0; i < n && i < 4u; ++i) {
        dst[i] = (UINT8)((w0 >> (8u * i)) & 0xFFu);
    }
    for (UINT32 i = 4u; i < n && i < 8u; ++i) {
        dst[i] = (UINT8)((w1 >> (8u * (i - 4u))) & 0xFFu);
    }
}

INT32 StatusToError(UINT32 status)
{
    if ((status & QCOM_SPMI_STATUS_DENIED) != 0u) {
        return QCOM_ERR_PERM;
    }
    if ((status & (QCOM_SPMI_STATUS_FAILURE | QCOM_SPMI_STATUS_DROPPED)) != 0u) {
        return QCOM_ERR_IO;
    }
    if ((status & QCOM_SPMI_STATUS_DONE) != 0u) {
        return QCOM_OK;
    }
    return QCOM_ERR_IO;
}

/* Polls the channel status at `channel + statusOff` and returns QCOM_OK on DONE, or the
 * status-derived error. `outStatus` always receives the last status word read. */
INT32 PollDone(const QcomSpmiIo *io, UINT32 bus, UINT32 window, UINT32 channel,
               UINT32 statusOff, UINT32 *outStatus)
{
    UINT32 status = 0;
    for (UINT32 i = 0; i < QCOM_SPMI_POLL_TRIES; ++i) {
        status = io->rd32(io->ctx, bus, window, channel + statusOff);
        if ((status & QCOM_SPMI_STATUS_ERROR_MASK) != 0u) {
            if (outStatus != 0) {
                *outStatus = status;
            }
            return StatusToError(status);
        }
        if ((status & QCOM_SPMI_STATUS_DONE) != 0u) {
            if (outStatus != 0) {
                *outStatus = status;
            }
            return QCOM_OK;
        }
        if (io->udelay != 0) {
            io->udelay(io->ctx, 1u);
        }
    }
    if (outStatus != 0) {
        *outStatus = status;
    }
    return QCOM_ERR_TIMEOUT;
}

INT32 ReadOneChunk(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                   UINT8 *dst, UINT32 len, UINT32 *outStatus)
{
    const UINT32 channel = apid * QCOM_SPMI_OBS_STRIDE;
    io->wr32(io->ctx, bus, QCOM_SPMI_WIN_OBSRVR, channel + QCOM_SPMI_OBS_CMD,
             CmdWord(QCOM_SPMI_OP_EXT_READL, reg, len));
    const INT32 rc = PollDone(io, bus, QCOM_SPMI_WIN_OBSRVR, channel, QCOM_SPMI_OBS_STATUS, outStatus);
    if (rc != QCOM_OK) {
        return rc;
    }
    const UINT32 w0 = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_OBSRVR, channel + QCOM_SPMI_OBS_RDATA0);
    const UINT32 w1 = (len > 4u) ? io->rd32(io->ctx, bus, QCOM_SPMI_WIN_OBSRVR, channel + QCOM_SPMI_OBS_RDATA1) : 0u;
    BytesFromWords(dst, len, w0, w1);
    return QCOM_OK;
}

INT32 ReadChunks(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                 UINT8 *dst, UINT32 len, UINT32 *outStatus)
{
    for (UINT32 off = 0; off < len; off += QCOM_SPMI_MAX_TRANS_BYTES) {
        const UINT32 chunk = ((len - off) > QCOM_SPMI_MAX_TRANS_BYTES) ? QCOM_SPMI_MAX_TRANS_BYTES : (len - off);
        const UINT32 r = (UINT32)reg + off;
        if (r > 0xFFu) {
            return QCOM_ERR_ARG;
        }
        const INT32 rc = ReadOneChunk(io, bus, apid, (UINT8)r, dst + off, chunk, outStatus);
        if (rc != QCOM_OK) {
            return rc;
        }
    }
    return QCOM_OK;
}

} /* namespace */

extern "C" {

INT32 qcomSpmiProbe(const QcomSpmiIo *io, UINT32 bus, QcomSpmiArbiter *out)
{
    if (!IoValid(io) || out == 0 || !BusValid(bus)) {
        return QCOM_ERR_ARG;
    }
    out->version = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_CORE, QCOM_SPMI_CORE_VERSION_OFF);
    out->count = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_CORE, QCOM_SPMI_CORE_COUNT_OFF) & QCOM_SPMI_APID_COUNT_MASK;
    out->v7 = (out->version >= QCOM_SPMI_VERSION_V7_MIN && out->version < QCOM_SPMI_VERSION_V8_MIN &&
               out->count > 0u && out->count <= QCOM_SPMI_MAX_APIDS) ? (BOOL)1 : (BOOL)0;
    return out->v7 ? QCOM_OK : QCOM_ERR_UNSUPPORTED;
}

INT32 qcomSpmiFindPpid(const QcomSpmiIo *io, UINT32 bus, UINT16 ppid, QcomSpmiApid *out)
{
    if (!IoValid(io) || out == 0 || !BusValid(bus)) {
        return QCOM_ERR_ARG;
    }
    ZeroBytes(out, sizeof(*out));
    QcomSpmiArbiter arbiter;
    const INT32 prc = qcomSpmiProbe(io, bus, &arbiter);
    if (prc != QCOM_OK) {
        return prc;
    }
    for (UINT32 apid = 0; apid < arbiter.count; ++apid) {
        const UINT32 map = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_CORE,
                                    QCOM_SPMI_APID_MAP_OFF + 4u * apid);
        if (map == 0u || (((map >> QCOM_SPMI_PPID_SHIFT) & QCOM_SPMI_PPID_MASK) != (UINT32)ppid)) {
            continue;
        }
        const UINT32 owner = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_CNFG, 4u * apid) & QCOM_SPMI_OWNER_MASK;
        out->matches++;
        if (!out->found || (owner == QCOM_SPMI_EE_AP && out->owner != QCOM_SPMI_EE_AP)) {
            out->apid = apid;
            out->owner = owner;
            out->found = (BOOL)1;
        }
    }
    return out->found ? QCOM_OK : QCOM_ERR_NODEV;
}

INT32 qcomSpmiRead(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                   UINT8 *dst, UINT32 len, UINT32 *outStatus)
{
    if (outStatus != 0) {
        *outStatus = 0u;
    }
    if (!IoValid(io) || dst == 0 || !BusValid(bus) || apid >= QCOM_SPMI_MAX_APIDS || len == 0u ||
        len > QCOM_SPMI_MAX_TRANS_BYTES || ((UINT32)reg + len) > QCOM_SPMI_PERIPH_BYTES) {
        return QCOM_ERR_ARG;
    }
    return ReadOneChunk(io, bus, apid, reg, dst, len, outStatus);
}

INT32 qcomSpmiRead8(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                    UINT8 *outValue, UINT32 *outStatus)
{
    if (outValue == 0) {
        return QCOM_ERR_ARG;
    }
    return qcomSpmiRead(io, bus, apid, reg, outValue, 1u, outStatus);
}

INT32 qcomSpmiWrite(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                    const UINT8 *src, UINT32 len, UINT32 *outStatus)
{
    if (outStatus != 0) {
        *outStatus = 0u;
    }
    if (!IoValid(io) || src == 0 || !BusValid(bus) || apid >= QCOM_SPMI_MAX_APIDS || len == 0u ||
        len > QCOM_SPMI_MAX_TRANS_BYTES || ((UINT32)reg + len) > QCOM_SPMI_PERIPH_BYTES) {
        return QCOM_ERR_ARG;
    }
    /* Only an APID whose ownership table entry names EE 0 may be written by the AP. */
    const UINT32 owner = io->rd32(io->ctx, bus, QCOM_SPMI_WIN_CNFG, 4u * apid) & QCOM_SPMI_OWNER_MASK;
    if (owner != QCOM_SPMI_EE_AP) {
        if (outStatus != 0) {
            *outStatus = QCOM_SPMI_STATUS_DENIED;
        }
        return QCOM_ERR_PERM;
    }
    const UINT32 channel = apid * QCOM_SPMI_CHNL_STRIDE;
    const UINT32 w0 = WordFromBytes(src, (len > 4u) ? 4u : len);
    const UINT32 w1 = (len > 4u) ? WordFromBytes(src + 4u, len - 4u) : 0u;
    io->wr32(io->ctx, bus, QCOM_SPMI_WIN_CHNLS, channel + QCOM_SPMI_CH_WDATA0, w0);
    if (len > 4u) {
        io->wr32(io->ctx, bus, QCOM_SPMI_WIN_CHNLS, channel + QCOM_SPMI_CH_WDATA1, w1);
    }
    io->wr32(io->ctx, bus, QCOM_SPMI_WIN_CHNLS, channel + QCOM_SPMI_CH_CMD,
             CmdWord(QCOM_SPMI_OP_EXT_WRITEL, reg, len));
    return PollDone(io, bus, QCOM_SPMI_WIN_CHNLS, channel, QCOM_SPMI_CH_STATUS, outStatus);
}

INT32 qcomSpmiWrite8(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                     UINT8 value, UINT32 *outStatus)
{
    return qcomSpmiWrite(io, bus, apid, reg, &value, 1u, outStatus);
}

INT32 qcomSpmiReadStable(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                         UINT8 *dst, UINT32 len, UINT32 tries, UINT32 *outStatus)
{
    if (outStatus != 0) {
        *outStatus = 0u;
    }
    if (!IoValid(io) || dst == 0 || !BusValid(bus) || apid >= QCOM_SPMI_MAX_APIDS || len == 0u ||
        len > QCOM_SPMI_STABLE_BYTES || ((UINT32)reg + len) > QCOM_SPMI_PERIPH_BYTES) {
        return QCOM_ERR_ARG;
    }
    if (tries < 2u) {
        tries = 2u;
    }
    UINT8 previous[QCOM_SPMI_STABLE_BYTES];
    BOOL havePrevious = (BOOL)0;
    INT32 lastError = QCOM_ERR_IO;

    for (UINT32 attempt = 0; attempt < tries; ++attempt) {
        UINT8 current[QCOM_SPMI_STABLE_BYTES];
        UINT32 status = 0;
        const INT32 rc = ReadChunks(io, bus, apid, reg, current, len, &status);
        if (status != 0u && outStatus != 0) {
            *outStatus = status;
        }
        if (rc != QCOM_OK) {
            lastError = rc;
            havePrevious = (BOOL)0;
        } else {
            CopyBytes(dst, current, len);
            if (havePrevious && SameBytes(previous, current, len)) {
                return QCOM_OK;
            }
            CopyBytes(previous, current, len);
            havePrevious = (BOOL)1;
            lastError = QCOM_OK;
        }
        if (attempt + 1u < tries && io->udelay != 0) {
            io->udelay(io->ctx, 500u);
        }
    }
    return (lastError == QCOM_OK) ? QCOM_ERR_IO : lastError;
}

} /* extern "C" */
