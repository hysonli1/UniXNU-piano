/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiLinkModel.cpp — freestanding WCN7860 link model implementation.
 *
 * Zero heap, zero static constructors (.bss only), zero libc, zero floating point.
 * Firmware is read at run time through the injected WifiFirmwareIo callbacks and checked
 * against the caller's expected SHA-256 with the L0 sha256_* implementation.
 */
#include "types.h"
#include "fs/Sha256.h"
#include "WifiLinkModel.h"

namespace {

VOID ZeroBytes(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    UINTN i;
    for (i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

UINT32 Min32(UINT32 a, UINT32 b)
{
    return (a < b) ? a : b;
}

UINT32 AlignUpPow2(UINT32 n)
{
    UINT32 a = 64u;
    if (n == 0u) {
        return 0u;
    }
    while (a < n) {
        if (a > 0x40000000u) {
            return 0u;
        }
        a <<= 1;
    }
    return a;
}

VOID PutLe32(UINT8 *at, UINT32 v)
{
    at[0] = (UINT8)(v & 0xFFu);
    at[1] = (UINT8)((v >> 8) & 0xFFu);
    at[2] = (UINT8)((v >> 16) & 0xFFu);
    at[3] = (UINT8)((v >> 24) & 0xFFu);
}

UINT32 GetLe32(const UINT8 *at)
{
    return (UINT32)at[0] | ((UINT32)at[1] << 8) | ((UINT32)at[2] << 16) |
           ((UINT32)at[3] << 24);
}

VOID PutLe64(UINT8 *at, UINT64 v)
{
    PutLe32(at, (UINT32)(v & 0xFFFFFFFFu));
    PutLe32(at + 4u, (UINT32)(v >> 32));
}

/* ============================================================================================
 * Firmware reader helpers
 * ============================================================================================ */

BOOL ReadExact(const WifiFirmwareIo *io, UINT32 offset, UINT8 *dst, UINT32 bytes)
{
    UINT32 done = 0u;

    if (io == 0 || io->readFn == 0) {
        return FALSE;
    }
    while (done < bytes) {
        UINT32 got = 0u;
        const INT32 rc = io->readFn(io->ctx, WIFI_FW_NAME, offset + done, dst + done,
                                    bytes - done, &got);
        if (rc != 0 || got == 0u || got > bytes - done) {
            return FALSE;
        }
        done += got;
    }
    return TRUE;
}

/* ============================================================================================
 * MHI helpers
 * ============================================================================================ */

UINT32 MhiRd(const WifiMhiModel *m, UINT32 reg)
{
    if (m == 0 || m->io.read == 0) {
        return 0u;
    }
    return m->io.read(m->io.ctx, reg);
}

VOID MhiWr(const WifiMhiModel *m, UINT32 reg, UINT32 value)
{
    if (m != 0 && m->io.write != 0) {
        m->io.write(m->io.ctx, reg, value);
    }
}

UINT32 MhiFail(WifiMhiModel *m, UINT32 error)
{
    m->failedPhase = m->phase;
    m->error = error;
    m->phase = WIFI_MHI_PHASE_FAILED;
    return m->phase;
}

VOID MhiReadErrors(WifiMhiModel *m)
{
    m->errcode = MhiRd(m, m->bhi + WIFI_BHI_ERR_CODE);
    m->errdbg[0] = MhiRd(m, m->bhi + WIFI_BHI_ERR_DBG1);
    m->errdbg[1] = MhiRd(m, m->bhi + WIFI_BHI_ERR_DBG2);
    m->errdbg[2] = MhiRd(m, m->bhi + WIFI_BHI_ERR_DBG3);
}

UINT32 MhiStartSbl(WifiMhiModel *m)
{
    MhiWr(m, m->bhi + WIFI_BHI_INT_VEC, m->msiVector);
    m->statusBefore = MhiRd(m, m->bhi + WIFI_BHI_STATUS);
    MhiWr(m, m->bhi + WIFI_BHI_STATUS, 0u);
    m->statusCleared = MhiRd(m, m->bhi + WIFI_BHI_STATUS);
    m->clearTook = ((m->statusCleared >> 30) != WIFI_MHI_XFER_ERROR) ? TRUE : FALSE;
    MhiWr(m, m->bhi + WIFI_BHI_IMG_ADDR_HI, (UINT32)(m->sblBus >> 32));
    MhiWr(m, m->bhi + WIFI_BHI_IMG_ADDR_LO, (UINT32)(m->sblBus & 0xFFFFFFFFu));
    MhiWr(m, m->bhi + WIFI_BHI_IMG_SIZE, m->sblBytes);
    MhiWr(m, m->bhi + WIFI_BHI_IMG_TX_DB, m->seq);
    m->phase = WIFI_MHI_PHASE_SBL_LOADING;
    return m->phase;
}

UINT32 MhiStartImage(WifiMhiModel *m)
{
    m->seq = (m->seq + 1u) & WIFI_MHI_SEQ_MASK;
    if (m->seq == 0u) {
        m->seq = 1u;
    }
    MhiWr(m, m->bhie + WIFI_BHIE_TX_VEC_ADDR_HI, (UINT32)(m->tableBus >> 32));
    MhiWr(m, m->bhie + WIFI_BHIE_TX_VEC_ADDR_LO, (UINT32)(m->tableBus & 0xFFFFFFFFu));
    MhiWr(m, m->bhie + WIFI_BHIE_TX_VEC_SIZE, m->tableBytes);
    MhiWr(m, m->bhie + WIFI_BHIE_TX_VEC_DB, m->seq);
    m->phase = WIFI_MHI_PHASE_IMAGE_LOADING;
    return m->phase;
}

/* ============================================================================================
 * Ring / message helpers
 * ============================================================================================ */

VOID RingReset(WifiCeRing *ring)
{
    ZeroBytes(ring, sizeof(*ring));
}

BOOL BuildRequest(WifiLinkModel *m, UINT32 op, UINT32 seq, UINT32 arg)
{
    UINT8 *msg = m->txMsg;

    ZeroBytes(msg, WIFI_MSG_HEADER_BYTES);
    PutLe32(msg + 0u, WIFI_MSG_MAGIC);
    PutLe32(msg + 4u, WIFI_MSG_VERSION);
    PutLe32(msg + 8u, op);
    PutLe32(msg + 12u, seq);
    PutLe32(msg + 16u, arg);
    m->txLen = WIFI_MSG_HEADER_BYTES;
    m->txKind = op;
    m->txSeq = seq;
    return wifiCeRingSubmit(&m->txRing, WIFI_MSG_HEADER_BYTES);
}

VOID DecodeScanEntry(const UINT8 *at, WifiScanEntry *entry)
{
    UINT32 i;

    ZeroBytes(entry, sizeof(*entry));
    entry->band = GetLe32(at + 0u);
    entry->channel = GetLe32(at + 4u);
    entry->rssi = (INT32)GetLe32(at + 8u);
    entry->capabilities = GetLe32(at + 12u);
    entry->ssidLen = GetLe32(at + 16u);
    if (entry->ssidLen > WIFI_LINK_SSID_MAX) {
        entry->ssidLen = WIFI_LINK_SSID_MAX;
    }
    for (i = 0u; i < WIFI_LINK_SSID_MAX; ++i) {
        entry->ssid[i] = at[20u + i];
    }
    for (i = 0u; i < 6u; ++i) {
        entry->bssid[i] = at[52u + i];
    }
}

VOID EncodeScanEntry(UINT8 *at, const WifiScanEntry *entry)
{
    UINT32 i;
    UINT32 ssidLen = entry->ssidLen;

    if (ssidLen > WIFI_LINK_SSID_MAX) {
        ssidLen = WIFI_LINK_SSID_MAX;
    }
    PutLe32(at + 0u, entry->band);
    PutLe32(at + 4u, entry->channel);
    PutLe32(at + 8u, (UINT32)entry->rssi);
    PutLe32(at + 12u, entry->capabilities);
    PutLe32(at + 16u, ssidLen);
    for (i = 0u; i < WIFI_LINK_SSID_MAX; ++i) {
        at[20u + i] = (i < ssidLen) ? entry->ssid[i] : 0u;
    }
    for (i = 0u; i < 6u; ++i) {
        at[52u + i] = entry->bssid[i];
    }
    at[58u] = 0u;
    at[59u] = 0u;
}

} /* namespace */

/* ============================================================================================
 * Arena + firmware
 * ============================================================================================ */

extern "C" {

VOID wifiArenaInit(WifiArena *a, UINT8 *va, UINT64 bus, UINT32 bytes)
{
    if (a == 0) {
        return;
    }
    a->va = va;
    a->bus = bus;
    a->bytes = bytes;
    a->used = 0u;
    a->allocations = 0u;
    a->failures = 0u;
}

UINT8 *wifiArenaAlloc(WifiArena *a, UINT32 bytes, UINT64 *outBus)
{
    UINT32 align;
    UINT64 at;
    UINT64 offset;
    UINT8 *p;
    UINT32 i;

    if (a == 0 || a->va == 0 || bytes == 0u) {
        if (a != 0) {
            a->failures++;
        }
        return 0;
    }
    align = AlignUpPow2(bytes);
    if (align == 0u) {
        a->failures++;
        return 0;
    }
    at = (a->bus + (UINT64)a->used + (UINT64)align - 1u) & ~((UINT64)align - 1u);
    offset = at - a->bus;
    if (offset > (UINT64)a->bytes || (UINT64)bytes > (UINT64)a->bytes - offset) {
        a->failures++;
        return 0;
    }
    p = a->va + (UINT32)offset;
    for (i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
    a->used = (UINT32)offset + bytes;
    a->allocations++;
    if (outBus != 0) {
        *outBus = at;
    }
    return p;
}

BOOL wifiFirmwareInspect(const WifiFirmwareIo *io, WifiFirmwareImage *out)
{
    UINT32 size = 0u;
    UINT8 magic[WIFI_FW_ELF_MAGIC_BYTES];

    if (io == 0 || io->sizeFn == 0 || io->readFn == 0 || out == 0) {
        return FALSE;
    }
    ZeroBytes(out, sizeof(*out));
    if (io->sizeFn(io->ctx, WIFI_FW_NAME, &size) != 0) {
        return FALSE;
    }
    if (size < WIFI_FW_MIN_BYTES || size > WIFI_FW_MAX_BYTES) {
        return FALSE;
    }
    out->size = size;
    out->sblBytes = Min32(size, WIFI_FW_SBL_BYTES);
    out->split = FALSE;
    out->imageOffset = 0u;
    out->imageBytes = size;
    if (size > out->sblBytes && (size - out->sblBytes) >= WIFI_FW_ELF_MAGIC_BYTES) {
        if (!ReadExact(io, out->sblBytes, magic, WIFI_FW_ELF_MAGIC_BYTES)) {
            return FALSE;
        }
        if (magic[0] == 0x7Fu && magic[1] == (UINT8)'E' && magic[2] == (UINT8)'L' &&
            magic[3] == (UINT8)'F') {
            out->split = TRUE;
            out->imageOffset = out->sblBytes;
            out->imageBytes = size - out->sblBytes;
        }
    }
    out->segments = (out->imageBytes + WIFI_FW_SEGMENT_BYTES - 1u) / WIFI_FW_SEGMENT_BYTES;
    out->verified = FALSE;
    return TRUE;
}

BOOL wifiFirmwareVerify(const WifiFirmwareIo *io, const UINT8 expected[SHA256_BYTES],
                        UINT8 *chunk, UINT32 chunkBytes, WifiFirmwareImage *out)
{
    WifiFirmwareImage img;
    Sha256Ctx ctx;
    UINT32 offset = 0u;

    if (io == 0 || expected == 0 || chunk == 0 || chunkBytes < 16u) {
        return FALSE;
    }
    if (!wifiFirmwareInspect(io, &img)) {
        return FALSE;
    }
    sha256_init(&ctx);
    while (offset < img.size) {
        UINT32 want = img.size - offset;
        UINT32 got = 0u;
        if (want > chunkBytes) {
            want = chunkBytes;
        }
        if (io->readFn(io->ctx, WIFI_FW_NAME, offset, chunk, want, &got) != 0 ||
            got == 0u || got > want) {
            return FALSE;
        }
        sha256_update(&ctx, chunk, (BYTES)got);
        offset += got;
    }
    sha256_final(&ctx, img.digest);
    img.verified = sha256_equals(img.digest, expected);
    if (out != 0) {
        *out = img;
    }
    return img.verified;
}

BOOL wifiFirmwareLoad(const WifiFirmwareIo *io, const WifiFirmwareImage *img,
                      WifiArena *arena, UINT64 *outSblBus, UINT32 *outSblBytes,
                      UINT64 *outTableBus, UINT32 *outTableBytes)
{
    UINT64 sblBus = 0u;
    UINT64 tableBus = 0u;
    UINT8 *sbl;
    UINT8 *table;
    UINT32 tableBytes;
    UINT32 i;

    if (io == 0 || io->readFn == 0 || img == 0 || arena == 0 ||
        outSblBus == 0 || outSblBytes == 0 || outTableBus == 0 || outTableBytes == 0) {
        return FALSE;
    }
    if (!img->verified || img->sblBytes == 0u || img->segments == 0u ||
        img->segments > (WIFI_FW_MAX_BYTES / WIFI_FW_SEGMENT_BYTES)) {
        return FALSE;
    }
    sbl = wifiArenaAlloc(arena, img->sblBytes, &sblBus);
    if (sbl == 0 || !ReadExact(io, 0u, sbl, img->sblBytes)) {
        return FALSE;
    }
    tableBytes = img->segments * 16u;
    table = wifiArenaAlloc(arena, tableBytes, &tableBus);
    if (table == 0) {
        return FALSE;
    }
    for (i = 0u; i < img->segments; ++i) {
        const UINT32 left = img->imageBytes - i * WIFI_FW_SEGMENT_BYTES;
        const UINT32 segBytes = Min32(left, WIFI_FW_SEGMENT_BYTES);
        UINT64 segBus = 0u;
        UINT8 *seg = wifiArenaAlloc(arena, segBytes, &segBus);
        if (seg == 0 || !ReadExact(io, img->imageOffset + i * WIFI_FW_SEGMENT_BYTES, seg,
                                   segBytes)) {
            return FALSE;
        }
        PutLe64(table + i * 16u, segBus);
        PutLe64(table + i * 16u + 8u, (UINT64)segBytes);
    }
    *outSblBus = sblBus;
    *outSblBytes = img->sblBytes;
    *outTableBus = tableBus;
    *outTableBytes = tableBytes;
    return TRUE;
}

/* ============================================================================================
 * MHI / BHI / BHIe
 * ============================================================================================ */

BOOL wifiMhiOpen(WifiMhiModel *m, const WifiMhiIo *io, UINT32 spaceBytes)
{
    UINT32 reglen;
    UINT32 bhi;
    UINT32 bhie;
    UINT32 limit;

    if (m == 0 || io == 0 || io->read == 0 || io->write == 0) {
        return FALSE;
    }
    ZeroBytes(m, sizeof(*m));
    m->io = *io;
    m->space = spaceBytes;
    reglen = (spaceBytes != 0u) ? spaceBytes : MhiRd(m, WIFI_MHI_REG_LEN);
    m->reglen = reglen;
    m->bhi = MhiRd(m, WIFI_MHI_BHI_OFF);
    m->bhie = MhiRd(m, WIFI_MHI_BHIE_OFF);
    bhi = m->bhi;
    bhie = m->bhie;
    limit = (spaceBytes != 0u) ? 0x01000000u : 0x00100000u;
    if (reglen < 0x100u || reglen > limit ||
        bhi < 0x100u || bhi + WIFI_BHI_ERR_DBG3 + 4u > reglen ||
        bhie < 0x100u || bhie + WIFI_BHIE_RX_VEC_STATUS + 4u > reglen ||
        (bhi & 3u) != 0u || (bhie & 3u) != 0u) {
        m->phase = WIFI_MHI_PHASE_FAILED;
        m->error = WIFI_MHI_ERR_LAYOUT;
        m->failedPhase = WIFI_MHI_PHASE_IDLE;
        return FALSE;
    }
    m->phase = WIFI_MHI_PHASE_IDLE;
    m->error = WIFI_MHI_ERR_NONE;
    return TRUE;
}

UINT32 wifiMhiClearRxVectors(WifiMhiModel *m)
{
    UINT32 off;
    UINT32 n = 0u;

    if (m == 0 || m->phase != WIFI_MHI_PHASE_IDLE || m->bhie == 0u ||
        m->bhie + WIFI_BHIE_RX_VEC_STATUS + 4u > m->reglen) {
        return 0u;
    }
    for (off = WIFI_BHIE_RX_VEC_ADDR_LO; off <= WIFI_BHIE_RX_VEC_STATUS; off += 4u) {
        MhiWr(m, m->bhie + off, 0u);
        ++n;
    }
    return n;
}

UINT32 wifiMhiBegin(WifiMhiModel *m, UINT32 msiVector, UINT64 sblBus, UINT32 sblBytes,
                    UINT64 tableBus, UINT32 tableBytes, UINT32 seq)
{
    UINT32 status;
    UINT32 ee;

    if (m == 0 || m->phase != WIFI_MHI_PHASE_IDLE) {
        if (m != 0) {
            MhiFail(m, WIFI_MHI_ERR_STATE);
        }
        return WIFI_MHI_PHASE_FAILED;
    }
    m->msiVector = msiVector;
    m->sblBus = sblBus;
    m->sblBytes = sblBytes;
    m->tableBus = tableBus;
    m->tableBytes = tableBytes;
    m->seq = seq & WIFI_MHI_SEQ_MASK;
    if (m->seq == 0u) {
        m->seq = 1u;
    }
    ee = wifiMhiReadEe(m);
    if (ee != WIFI_MHI_EE_PBL && ee != WIFI_MHI_EE_EDL) {
        return MhiFail(m, WIFI_MHI_ERR_NOT_PBL);
    }
    status = MhiRd(m, WIFI_MHI_STATUS);
    m->state = (status >> WIFI_MHI_STATE_SHIFT) & WIFI_MHI_STATE_MASK;
    if ((status & WIFI_MHI_STATUS_SYS_ERR) != 0u || m->state == WIFI_MHI_STATE_SYS_ERR) {
        MhiWr(m, WIFI_MHI_CTRL, WIFI_MHI_CTRL_RESET);
        m->phase = WIFI_MHI_PHASE_RESETTING;
        return m->phase;
    }
    return MhiStartSbl(m);
}

UINT32 wifiMhiStep(WifiMhiModel *m)
{
    UINT32 status;
    UINT32 ee;

    if (m == 0) {
        return WIFI_MHI_PHASE_FAILED;
    }
    if (m->phase == WIFI_MHI_PHASE_IDLE || m->phase == WIFI_MHI_PHASE_DONE ||
        m->phase == WIFI_MHI_PHASE_FAILED || m->phase == WIFI_MHI_PHASE_NEED_CONTEXTS) {
        return m->phase;
    }
    status = MhiRd(m, WIFI_MHI_STATUS);
    if (status == 0xFFFFFFFFu) {
        return m->phase; /* the device is not answering yet */
    }
    m->state = (status >> WIFI_MHI_STATE_SHIFT) & WIFI_MHI_STATE_MASK;
    if (m->phase == WIFI_MHI_PHASE_RESETTING) {
        if ((MhiRd(m, WIFI_MHI_CTRL) & WIFI_MHI_CTRL_RESET) != 0u) {
            return m->phase;
        }
        return MhiStartSbl(m);
    }
    ee = wifiMhiReadEe(m);
    if (ee == WIFI_MHI_EE_RDDM) {
        return MhiFail(m, WIFI_MHI_ERR_RDDM);
    }
    if ((status & WIFI_MHI_STATUS_SYS_ERR) != 0u || m->state == WIFI_MHI_STATE_SYS_ERR) {
        return MhiFail(m, WIFI_MHI_ERR_SYS_ERR);
    }
    switch (m->phase) {
    case WIFI_MHI_PHASE_SBL_LOADING: {
        const UINT32 bhi = MhiRd(m, m->bhi + WIFI_BHI_STATUS);
        if ((bhi >> 30) == WIFI_MHI_XFER_ERROR) {
            if (bhi == 0xFFFFFFFFu && MhiRd(m, WIFI_MHI_STATUS) == 0xFFFFFFFFu) {
                return m->phase;
            }
            if (m->clearTook == (BOOL)0 && bhi == m->statusBefore) {
                return m->phase;
            }
            MhiReadErrors(m);
            return MhiFail(m, WIFI_MHI_ERR_BHI);
        }
        if ((bhi >> 30) != WIFI_MHI_XFER_SUCCESS) {
            return m->phase;
        }
        m->phase = WIFI_MHI_PHASE_WAIT_READY;
        return wifiMhiStep(m);
    }
    case WIFI_MHI_PHASE_WAIT_READY:
        if ((MhiRd(m, WIFI_MHI_CTRL) & WIFI_MHI_CTRL_RESET) != 0u ||
            (status & WIFI_MHI_STATUS_READY) == 0u) {
            return m->phase;
        }
        m->phase = WIFI_MHI_PHASE_NEED_CONTEXTS;
        return m->phase;
    case WIFI_MHI_PHASE_WAIT_SBL:
        if (ee == WIFI_MHI_EE_AMSS || ee == WIFI_MHI_EE_WFW) {
            m->phase = WIFI_MHI_PHASE_DONE;
            return m->phase;
        }
        if (ee != WIFI_MHI_EE_SBL) {
            return m->phase;
        }
        return MhiStartImage(m);
    case WIFI_MHI_PHASE_IMAGE_LOADING: {
        const UINT32 tx = MhiRd(m, m->bhie + WIFI_BHIE_TX_VEC_STATUS);
        if ((tx & WIFI_MHI_SEQ_MASK) != m->seq) {
            return m->phase;
        }
        if ((tx >> 30) == WIFI_MHI_XFER_ERROR) {
            return MhiFail(m, WIFI_MHI_ERR_BHIE);
        }
        if ((tx >> 30) != WIFI_MHI_XFER_SUCCESS) {
            return m->phase;
        }
        m->phase = WIFI_MHI_PHASE_WAIT_MISSION;
        return wifiMhiStep(m);
    }
    case WIFI_MHI_PHASE_WAIT_MISSION:
        if (ee == WIFI_MHI_EE_AMSS || ee == WIFI_MHI_EE_WFW) {
            m->phase = WIFI_MHI_PHASE_DONE;
        }
        return m->phase;
    default:
        return m->phase;
    }
}

UINT32 wifiMhiContextsDone(WifiMhiModel *m)
{
    UINT32 ctrl;

    if (m == 0 || m->phase != WIFI_MHI_PHASE_NEED_CONTEXTS) {
        if (m != 0) {
            MhiFail(m, WIFI_MHI_ERR_STATE);
            return m->phase;
        }
        return WIFI_MHI_PHASE_FAILED;
    }
    ctrl = MhiRd(m, WIFI_MHI_CTRL);
    ctrl &= ~(WIFI_MHI_STATE_MASK << WIFI_MHI_STATE_SHIFT);
    ctrl &= ~WIFI_MHI_CTRL_RESET;
    ctrl |= (WIFI_MHI_STATE_M0 & WIFI_MHI_STATE_MASK) << WIFI_MHI_STATE_SHIFT;
    MhiWr(m, WIFI_MHI_CTRL, ctrl);
    m->phase = WIFI_MHI_PHASE_WAIT_SBL;
    return wifiMhiStep(m);
}

UINT32 wifiMhiTimedOut(WifiMhiModel *m)
{
    if (m == 0) {
        return WIFI_MHI_PHASE_FAILED;
    }
    if (m->phase == WIFI_MHI_PHASE_IDLE || m->phase == WIFI_MHI_PHASE_DONE ||
        m->phase == WIFI_MHI_PHASE_FAILED) {
        return m->phase;
    }
    if (m->phase == WIFI_MHI_PHASE_SBL_LOADING) {
        MhiReadErrors(m);
    }
    return MhiFail(m, WIFI_MHI_ERR_TIMEOUT);
}

UINT32 wifiMhiReadEe(WifiMhiModel *m)
{
    if (m == 0) {
        return 0u;
    }
    m->ee = MhiRd(m, m->bhi + WIFI_BHI_EXEC_ENV);
    return m->ee;
}

UINT32 wifiMhiReadState(WifiMhiModel *m)
{
    UINT32 status;

    if (m == 0) {
        return 0u;
    }
    status = MhiRd(m, WIFI_MHI_STATUS);
    m->state = (status >> WIFI_MHI_STATE_SHIFT) & WIFI_MHI_STATE_MASK;
    return m->state;
}

const CHAR8 *wifiMhiPhaseName(UINT32 phase)
{
    switch (phase) {
    case WIFI_MHI_PHASE_IDLE: return "idle";
    case WIFI_MHI_PHASE_RESETTING: return "resetting";
    case WIFI_MHI_PHASE_SBL_LOADING: return "boot-loader over BHI";
    case WIFI_MHI_PHASE_WAIT_READY: return "waiting for READY";
    case WIFI_MHI_PHASE_NEED_CONTEXTS: return "contexts needed";
    case WIFI_MHI_PHASE_WAIT_SBL: return "waiting for the boot loader";
    case WIFI_MHI_PHASE_IMAGE_LOADING: return "image over BHIe";
    case WIFI_MHI_PHASE_WAIT_MISSION: return "waiting for mission mode";
    case WIFI_MHI_PHASE_DONE: return "mission mode";
    case WIFI_MHI_PHASE_FAILED: return "failed";
    default: return "?";
    }
}

const CHAR8 *wifiMhiErrorName(UINT32 error)
{
    switch (error) {
    case WIFI_MHI_ERR_NONE: return "none";
    case WIFI_MHI_ERR_LAYOUT: return "register layout not usable";
    case WIFI_MHI_ERR_NOT_PBL: return "device is not in its primary boot loader";
    case WIFI_MHI_ERR_BHI: return "BHI reported an error";
    case WIFI_MHI_ERR_BHIE: return "BHIe reported an error";
    case WIFI_MHI_ERR_SYS_ERR: return "device reported a system error";
    case WIFI_MHI_ERR_TIMEOUT: return "boot phase timed out";
    case WIFI_MHI_ERR_STATE: return "step in the wrong phase";
    case WIFI_MHI_ERR_RDDM: return "device entered the crash-dump environment";
    default: return "?";
    }
}

BOOL wifiMhiContextsPlan(WifiMhiContexts *c, UINT8 *va, UINT64 bus, UINT32 bytes)
{
    const UINT32 event0 = 32u * WIFI_MHI_ELEMENT_BYTES;
    const UINT32 event1 = 256u * WIFI_MHI_ELEMENT_BYTES;
    const UINT32 commandBytes = WIFI_MHI_COMMAND_ELEMENTS * WIFI_MHI_ELEMENT_BYTES;
    UINT32 cursor = WIFI_MHI_RINGS_OFFSET;
    UINT32 at0;
    UINT32 at1;
    UINT32 commandAt;
    UINT32 i;
    UINT64 at;

    if (c == 0) {
        return FALSE;
    }
    ZeroBytes(c, sizeof(*c));
    c->va = va;
    c->bus = bus;
    c->bytes = bytes;
    c->eventBytes[0] = event0;
    c->eventBytes[1] = event1;
    c->commandBytes = commandBytes;
    if (va == 0 || (bus & 4095u) != 0u) {
        return FALSE;
    }
    at = (bus + (UINT64)cursor + (UINT64)event0 - 1u) & ~((UINT64)event0 - 1u);
    at0 = (UINT32)(at - bus);
    cursor = at0 + event0;
    at = (bus + (UINT64)cursor + (UINT64)event1 - 1u) & ~((UINT64)event1 - 1u);
    at1 = (UINT32)(at - bus);
    cursor = at1 + event1;
    at = (bus + (UINT64)cursor + (UINT64)commandBytes - 1u) & ~((UINT64)commandBytes - 1u);
    commandAt = (UINT32)(at - bus);
    if (commandAt + commandBytes > bytes) {
        return FALSE;
    }
    c->eventBus[0] = bus + at0;
    c->eventBus[1] = bus + at1;
    c->commandBus = bus + commandAt;
    for (i = 0u; i < WIFI_MHI_EVENT_RINGS; ++i) {
        UINT8 *ctx = c->va + WIFI_MHI_EVENT_CTX_OFFSET + i * WIFI_MHI_CONTEXT_STRIDE;
        PutLe32(ctx + 0u, (i == 0u) ? 0u : ((UINT32)1u << 16));
        PutLe32(ctx + 4u, 1u);
        PutLe32(ctx + 8u, i + 1u);
        PutLe64(ctx + 12u, c->eventBus[i]);
        PutLe64(ctx + 20u, (UINT64)c->eventBytes[i]);
        PutLe64(ctx + 28u, c->eventBus[i]);
        PutLe64(ctx + 36u, c->eventBus[i] + c->eventBytes[i] - WIFI_MHI_ELEMENT_BYTES);
        c->acked[i] = c->eventBus[i];
    }
    {
        UINT8 *cmd = c->va + WIFI_MHI_COMMAND_CTX_OFFSET;
        PutLe64(cmd + 12u, c->commandBus);
        PutLe64(cmd + 20u, (UINT64)c->commandBytes);
        PutLe64(cmd + 28u, c->commandBus);
        PutLe64(cmd + 36u, c->commandBus);
    }
    {
        UINT8 *out = c->va + WIFI_MHI_IPC_OUT_CHANNEL * WIFI_MHI_CONTEXT_STRIDE;
        UINT8 *in = c->va + WIFI_MHI_IPC_IN_CHANNEL * WIFI_MHI_CONTEXT_STRIDE;
        PutLe32(out + WIFI_MHI_CHANNEL_CFG,
                WIFI_MHI_CHAN_STATE_DISABLED | (WIFI_MHI_CHAN_BURST_DISABLE << 8));
        PutLe32(out + WIFI_MHI_CHANNEL_TYPE, WIFI_MHI_CHAN_TYPE_OUTBOUND);
        PutLe32(out + WIFI_MHI_CHANNEL_ER_INDEX, WIFI_MHI_IPC_EVENT_RING);
        PutLe32(in + WIFI_MHI_CHANNEL_CFG,
                WIFI_MHI_CHAN_STATE_DISABLED | (WIFI_MHI_CHAN_BURST_DISABLE << 8));
        PutLe32(in + WIFI_MHI_CHANNEL_TYPE, WIFI_MHI_CHAN_TYPE_INBOUND);
        PutLe32(in + WIFI_MHI_CHANNEL_ER_INDEX, WIFI_MHI_IPC_EVENT_RING);
    }
    return TRUE;
}

VOID wifiMhiContextsProgram(WifiMhiContexts *c, const WifiMhiIo *io, UINT32 reglen)
{
    UINT32 erdb;
    UINT32 i;
    UINT32 cfg;

    if (c == 0 || c->va == 0 || io == 0 || io->read == 0 || io->write == 0) {
        return;
    }
    io->write(io->ctx, WIFI_MHI_CCABAP, (UINT32)c->bus);
    io->write(io->ctx, WIFI_MHI_CCABAP + 4u, (UINT32)(c->bus >> 32));
    io->write(io->ctx, WIFI_MHI_ECABAP, (UINT32)(c->bus + WIFI_MHI_EVENT_CTX_OFFSET));
    io->write(io->ctx, WIFI_MHI_ECABAP + 4u,
              (UINT32)((c->bus + WIFI_MHI_EVENT_CTX_OFFSET) >> 32));
    io->write(io->ctx, WIFI_MHI_CRCBAP, (UINT32)(c->bus + WIFI_MHI_COMMAND_CTX_OFFSET));
    io->write(io->ctx, WIFI_MHI_CRCBAP + 4u,
              (UINT32)((c->bus + WIFI_MHI_COMMAND_CTX_OFFSET) >> 32));
    io->write(io->ctx, WIFI_MHI_CTRL_BASE, 0u);
    io->write(io->ctx, WIFI_MHI_CTRL_BASE + 4u, 0u);
    io->write(io->ctx, WIFI_MHI_CTRL_LIMIT, (UINT32)WIFI_MHI_HOST_LIMIT);
    io->write(io->ctx, WIFI_MHI_CTRL_LIMIT + 4u, (UINT32)(WIFI_MHI_HOST_LIMIT >> 32));
    io->write(io->ctx, WIFI_MHI_DATA_BASE, 0u);
    io->write(io->ctx, WIFI_MHI_DATA_BASE + 4u, 0u);
    io->write(io->ctx, WIFI_MHI_DATA_LIMIT, (UINT32)WIFI_MHI_HOST_LIMIT);
    io->write(io->ctx, WIFI_MHI_DATA_LIMIT + 4u, (UINT32)(WIFI_MHI_HOST_LIMIT >> 32));
    cfg = io->read(io->ctx, WIFI_MHI_CFG);
    cfg = (cfg & ~0xFFFF0000u) | (WIFI_MHI_EVENT_RINGS << 16);
    io->write(io->ctx, WIFI_MHI_CFG, cfg);
    erdb = io->read(io->ctx, WIFI_MHI_ERDB_OFF);
    if (erdb >= 0x100u && (erdb & 3u) == 0u &&
        erdb + 8u * WIFI_MHI_EVENT_RINGS <= reglen) {
        for (i = 0u; i < WIFI_MHI_EVENT_RINGS; ++i) {
            const UINT64 db = c->eventBus[i] + c->eventBytes[i] - WIFI_MHI_ELEMENT_BYTES;
            io->write(io->ctx, erdb + 8u * i + 4u, (UINT32)(db >> 32));
            io->write(io->ctx, erdb + 8u * i, (UINT32)db);
        }
    }
    c->writes++;
}

/* ============================================================================================
 * Copy-engine ring model
 * ============================================================================================ */

VOID wifiCeRingInit(WifiCeRing *ring)
{
    if (ring != 0) {
        RingReset(ring);
    }
}

BOOL wifiCeRingSubmit(WifiCeRing *ring, UINT32 bytes)
{
    if (ring == 0 || ring->pending >= WIFI_LINK_RING_ELEMENTS) {
        return FALSE;
    }
    ring->tail = (ring->tail + 1u) % WIFI_LINK_RING_ELEMENTS;
    ring->pending++;
    ring->submitted++;
    ring->bytes += bytes;
    return TRUE;
}

BOOL wifiCeRingComplete(WifiCeRing *ring)
{
    if (ring == 0 || ring->pending == 0u) {
        return FALSE;
    }
    ring->head = (ring->head + 1u) % WIFI_LINK_RING_ELEMENTS;
    ring->pending--;
    ring->completed++;
    return TRUE;
}

UINT32 wifiCeRingPending(const WifiCeRing *ring)
{
    return (ring == 0) ? 0u : ring->pending;
}

/* ============================================================================================
 * Link state machine
 * ============================================================================================ */

VOID wifiLinkInit(WifiLinkModel *m)
{
    if (m == 0) {
        return;
    }
    ZeroBytes(m, sizeof(*m));
    m->phase = WIFI_LINK_PHASE_OFFLINE;
    m->error = WIFI_LINK_ERR_NONE;
    RingReset(&m->txRing);
    RingReset(&m->rxRing);
}

VOID wifiLinkReset(WifiLinkModel *m)
{
    wifiLinkInit(m);
}

BOOL wifiLinkMhiReady(WifiLinkModel *m, UINT64 nowMs)
{
    (VOID)nowMs;
    if (m == 0) {
        return FALSE;
    }
    if (m->phase != WIFI_LINK_PHASE_OFFLINE && m->phase != WIFI_LINK_PHASE_MHI_BOOT) {
        return FALSE;
    }
    m->phase = WIFI_LINK_PHASE_MHI_READY;
    return TRUE;
}

BOOL wifiLinkQmiReady(WifiLinkModel *m, UINT64 nowMs)
{
    (VOID)nowMs;
    if (m == 0 || m->phase != WIFI_LINK_PHASE_MHI_READY) {
        return FALSE;
    }
    m->qmiReady = 1u;
    m->phase = WIFI_LINK_PHASE_READY;
    (void)wifiCeRingSubmit(&m->rxRing, WIFI_LINK_MSG_MAX);
    return TRUE;
}

BOOL wifiLinkRequestScan(WifiLinkModel *m, UINT32 bandMask, UINT64 nowMs, UINT64 timeoutMs)
{
    if (m == 0) {
        return FALSE;
    }
    bandMask &= WIFI_LINK_BAND_ALL;
    if (m->phase != WIFI_LINK_PHASE_READY || bandMask == 0u) {
        m->error = WIFI_LINK_ERR_STATE;
        return FALSE;
    }
    m->seq++;
    if (m->seq == 0u) {
        m->seq = 1u;
    }
    m->scanSeq = m->seq;
    m->scanBandMask = bandMask;
    m->scanCount = 0u;
    m->scanTotal = 0u;
    m->phase = WIFI_LINK_PHASE_SCANNING;
    m->error = WIFI_LINK_ERR_NONE;
    m->scansRequested++;
    m->scanDeadlineMs = nowMs + timeoutMs;
    return BuildRequest(m, WIFI_MSG_OP_SCAN, m->seq, bandMask);
}

BOOL wifiLinkRequestAssociate(WifiLinkModel *m, UINT32 entryIndex, UINT64 nowMs,
                              UINT64 timeoutMs)
{
    if (m == 0) {
        return FALSE;
    }
    if (m->phase != WIFI_LINK_PHASE_READY || entryIndex >= m->scanCount) {
        m->error = WIFI_LINK_ERR_STATE;
        return FALSE;
    }
    m->seq++;
    if (m->seq == 0u) {
        m->seq = 1u;
    }
    m->assocSeq = m->seq;
    m->assocIndex = entryIndex;
    m->phase = WIFI_LINK_PHASE_ASSOCIATING;
    m->error = WIFI_LINK_ERR_NONE;
    m->assocsRequested++;
    m->assocDeadlineMs = nowMs + timeoutMs;
    return BuildRequest(m, WIFI_MSG_OP_ASSOC, m->seq, entryIndex);
}

VOID wifiLinkDisconnect(WifiLinkModel *m)
{
    if (m == 0) {
        return;
    }
    if (m->phase != WIFI_LINK_PHASE_ASSOCIATED && m->phase != WIFI_LINK_PHASE_ASSOCIATING) {
        return;
    }
    m->associated = FALSE;
    m->aid = 0u;
    m->channel = 0u;
    m->band = 0u;
    m->phase = WIFI_LINK_PHASE_READY;
    m->disconnects++;
}

BOOL wifiLinkPoll(WifiLinkModel *m, UINT64 nowMs)
{
    if (m == 0) {
        return FALSE;
    }
    if (m->phase == WIFI_LINK_PHASE_SCANNING && nowMs > m->scanDeadlineMs) {
        m->phase = WIFI_LINK_PHASE_READY;
        m->error = WIFI_LINK_ERR_TIMEOUT;
        m->errors++;
        (void)wifiCeRingComplete(&m->txRing);
    } else if (m->phase == WIFI_LINK_PHASE_ASSOCIATING && nowMs > m->assocDeadlineMs) {
        m->phase = WIFI_LINK_PHASE_READY;
        m->error = WIFI_LINK_ERR_TIMEOUT;
        m->errors++;
        (void)wifiCeRingComplete(&m->txRing);
    }
    return m->associated;
}

BOOL wifiLinkFeedMessage(WifiLinkModel *m, const UINT8 *msg, UINT32 len)
{
    UINT32 kind;
    UINT32 seq;
    UINT32 status;
    UINT32 arg0;
    UINT32 arg1;
    UINT32 count;
    UINT32 i;

    if (m == 0 || msg == 0 || len < WIFI_MSG_HEADER_BYTES) {
        return FALSE;
    }
    if (GetLe32(msg + 0u) != WIFI_MSG_MAGIC ||
        GetLe32(msg + 4u) != WIFI_MSG_VERSION) {
        m->error = WIFI_LINK_ERR_PROTOCOL;
        return FALSE;
    }
    kind = GetLe32(msg + 8u);
    seq = GetLe32(msg + 12u);
    status = GetLe32(msg + 16u);
    count = GetLe32(msg + 20u);
    arg0 = GetLe32(msg + 24u);
    arg1 = GetLe32(msg + 28u);
    m->events++;
    m->lastEventKind = kind;
    m->lastEventStatus = status;

    switch (kind) {
    case WIFI_MSG_KIND_QMI_READY:
        if (m->phase != WIFI_LINK_PHASE_MHI_READY) {
            m->error = WIFI_LINK_ERR_STATE;
            return FALSE;
        }
        m->qmiReady = 1u;
        m->phase = WIFI_LINK_PHASE_READY;
        (void)wifiCeRingSubmit(&m->rxRing, WIFI_LINK_MSG_MAX);
        return TRUE;

    case WIFI_MSG_KIND_SCAN_DONE:
        if (m->phase != WIFI_LINK_PHASE_SCANNING || seq != m->scanSeq ||
            count > WIFI_LINK_SCAN_MAX ||
            len < WIFI_MSG_HEADER_BYTES + count * WIFI_SCAN_ENTRY_BYTES) {
            if (m->phase != WIFI_LINK_PHASE_SCANNING) {
                m->error = WIFI_LINK_ERR_STATE;
            }
            return FALSE;
        }
        m->scanCount = count;
        m->scanTotal = count;
        for (i = 0u; i < count; ++i) {
            DecodeScanEntry(msg + WIFI_MSG_HEADER_BYTES + i * WIFI_SCAN_ENTRY_BYTES,
                            &m->scan[i]);
            m->scan[i].band &= 1u;
        }
        m->phase = WIFI_LINK_PHASE_READY;
        m->scansCompleted++;
        m->error = (status == 0u) ? WIFI_LINK_ERR_NONE : WIFI_LINK_ERR_SCAN;
        (void)wifiCeRingComplete(&m->txRing);
        (void)wifiCeRingComplete(&m->rxRing);
        (void)wifiCeRingSubmit(&m->rxRing, WIFI_LINK_MSG_MAX);
        return TRUE;

    case WIFI_MSG_KIND_ASSOC_DONE:
        if (m->phase != WIFI_LINK_PHASE_ASSOCIATING || seq != m->assocSeq ||
            len < WIFI_MSG_HEADER_BYTES) {
            if (m->phase != WIFI_LINK_PHASE_ASSOCIATING) {
                m->error = WIFI_LINK_ERR_STATE;
            }
            return FALSE;
        }
        m->assocsCompleted++;
        if (status == 0u) {
            m->phase = WIFI_LINK_PHASE_ASSOCIATED;
            m->associated = TRUE;
            m->aid = arg0;
            m->band = (arg1 >> 16) & 1u;
            m->channel = arg1 & 0xFFFFu;
            m->error = WIFI_LINK_ERR_NONE;
        } else {
            m->phase = WIFI_LINK_PHASE_READY;
            m->associated = FALSE;
            m->error = WIFI_LINK_ERR_ASSOC;
            m->errors++;
        }
        (void)wifiCeRingComplete(&m->txRing);
        (void)wifiCeRingComplete(&m->rxRing);
        (void)wifiCeRingSubmit(&m->rxRing, WIFI_LINK_MSG_MAX);
        return TRUE;

    case WIFI_MSG_KIND_DISCONNECTED:
        if (m->phase != WIFI_LINK_PHASE_ASSOCIATED && m->phase != WIFI_LINK_PHASE_ASSOCIATING) {
            m->error = WIFI_LINK_ERR_STATE;
            return FALSE;
        }
        m->associated = FALSE;
        m->aid = 0u;
        m->channel = 0u;
        m->band = 0u;
        m->phase = WIFI_LINK_PHASE_READY;
        m->disconnects++;
        (void)wifiCeRingComplete(&m->rxRing);
        (void)wifiCeRingSubmit(&m->rxRing, WIFI_LINK_MSG_MAX);
        return TRUE;

    case WIFI_MSG_KIND_ERROR:
        m->phase = WIFI_LINK_PHASE_FAILED;
        m->associated = FALSE;
        m->error = WIFI_LINK_ERR_PROTOCOL;
        m->errors++;
        return TRUE;

    default:
        m->error = WIFI_LINK_ERR_PROTOCOL;
        return FALSE;
    }
}

UINT32 wifiLinkBuildEvent(UINT8 *buf, UINT32 cap, UINT32 kind, UINT32 seq, UINT32 status,
                          UINT32 arg0, UINT32 arg1, const WifiScanEntry *entries,
                          UINT32 count)
{
    UINT32 need;
    UINT32 i;

    if (buf == 0) {
        return 0u;
    }
    if (kind == WIFI_MSG_KIND_SCAN_DONE) {
        if (count > WIFI_LINK_SCAN_MAX || entries == 0) {
            return 0u;
        }
    } else {
        count = 0u;
    }
    need = WIFI_MSG_HEADER_BYTES + count * WIFI_SCAN_ENTRY_BYTES;
    if (cap < need) {
        return 0u;
    }
    PutLe32(buf + 0u, WIFI_MSG_MAGIC);
    PutLe32(buf + 4u, WIFI_MSG_VERSION);
    PutLe32(buf + 8u, kind);
    PutLe32(buf + 12u, seq);
    PutLe32(buf + 16u, status);
    PutLe32(buf + 20u, count);
    PutLe32(buf + 24u, arg0);
    PutLe32(buf + 28u, arg1);
    for (i = 0u; i < count; ++i) {
        EncodeScanEntry(buf + WIFI_MSG_HEADER_BYTES + i * WIFI_SCAN_ENTRY_BYTES,
                        &entries[i]);
    }
    return need;
}

const CHAR8 *wifiLinkPhaseName(UINT32 phase)
{
    switch (phase) {
    case WIFI_LINK_PHASE_OFFLINE: return "offline";
    case WIFI_LINK_PHASE_MHI_BOOT: return "mhi-boot";
    case WIFI_LINK_PHASE_MHI_READY: return "mhi-ready";
    case WIFI_LINK_PHASE_READY: return "ready";
    case WIFI_LINK_PHASE_SCANNING: return "scanning";
    case WIFI_LINK_PHASE_ASSOCIATING: return "associating";
    case WIFI_LINK_PHASE_ASSOCIATED: return "associated";
    case WIFI_LINK_PHASE_FAILED: return "failed";
    default: return "?";
    }
}

const CHAR8 *wifiLinkErrorName(UINT32 error)
{
    switch (error) {
    case WIFI_LINK_ERR_NONE: return "none";
    case WIFI_LINK_ERR_TIMEOUT: return "timeout";
    case WIFI_LINK_ERR_STATE: return "wrong state";
    case WIFI_LINK_ERR_SCAN: return "scan failed";
    case WIFI_LINK_ERR_ASSOC: return "association failed";
    case WIFI_LINK_ERR_PROTOCOL: return "protocol error";
    default: return "?";
    }
}

} /* extern "C" */
