/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PrevLog.cpp — cross-boot SHPREV01 snapshot encoder/validator (zero heap, zero ctors). */
#include "types.h"
#include "bootlog/PrevLog.h"

namespace {

const CHAR8 kMagic[PIANO_PREV_LOG_MAGIC_LEN] = { 'S', 'H', 'P', 'R', 'E', 'V', '0', '1' };

VOID CopyBytes(UINT8 *dst, const UINT8 *src, UINT32 len)
{
    for (UINT32 i = 0u; i < len; ++i) {
        dst[i] = src[i];
    }
}

} /* namespace */

extern "C" {

UINT32 piano_prev_log_crc32(const VOID *data, UINT32 len)
{
    const UINT8 *p = static_cast<const UINT8 *>(data);
    UINT32 crc = 0xFFFFFFFFu;
    if (p == 0 && len != 0u) {
        return 0u;
    }
    for (UINT32 i = 0u; i < len; ++i) {
        crc ^= (UINT32)p[i];
        for (UINT32 b = 0u; b < 8u; ++b) {
            const UINT32 mask = (UINT32)(-(INT32)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

BOOL piano_prev_log_pack(const BootLog *log, UINT8 *outBuf, UINT32 cap, UINT32 *outBytes)
{
    if (outBytes != 0) {
        *outBytes = 0u;
    }
    if (log == 0 || outBuf == 0) {
        return (BOOL)0;
    }

    const UINT32 logBytes = boot_log_used(log);
    UINT32 cpCount = 0u;
    for (UINT32 i = 0u; i < BOOTLOG_CHECKPOINT_MAX; ++i) {
        if (log->checkpoints[i].seq != 0u) {
            ++cpCount;
        }
    }

    const UINT32 hdrSize = (UINT32)sizeof(PianoPrevLogHeader);
    const UINT32 cpBytes = cpCount * (UINT32)sizeof(BootLogCheckpoint);
    if (cap < hdrSize || (cap - hdrSize) < cpBytes || (cap - hdrSize - cpBytes) < logBytes) {
        return (BOOL)0;
    }

    UINT8 *payload = outBuf + hdrSize;
    UINT32 pos = 0u;
    for (UINT32 i = 0u; i < BOOTLOG_CHECKPOINT_MAX; ++i) {
        if (log->checkpoints[i].seq != 0u) {
            CopyBytes(payload + pos,
                      reinterpret_cast<const UINT8 *>(&log->checkpoints[i]),
                      (UINT32)sizeof(BootLogCheckpoint));
            pos += (UINT32)sizeof(BootLogCheckpoint);
        }
    }
    if (logBytes > 0u) {
        const UINT32 copied = boot_log_peek(log, 0u, payload + pos, logBytes);
        if (copied != logBytes) {
            return (BOOL)0;
        }
        pos += copied;
    }

    PianoPrevLogHeader hdr;
    for (UINT32 i = 0u; i < PIANO_PREV_LOG_MAGIC_LEN; ++i) {
        hdr.magic[i] = kMagic[i];
    }
    hdr.version = PIANO_PREV_LOG_VERSION;
    hdr.bootId = log->bootId;
    hdr.checkpointCount = cpCount;
    hdr.logBytes = logBytes;
    hdr.dropped = boot_log_dropped(log);
    hdr.crc32 = piano_prev_log_crc32(payload, pos);

    CopyBytes(outBuf, reinterpret_cast<const UINT8 *>(&hdr), hdrSize);
    if (outBytes != 0) {
        *outBytes = hdrSize + pos;
    }
    return (BOOL)1;
}

BOOL piano_prev_log_validate(const UINT8 *buf, UINT32 len, PianoPrevLogHeader *outHeader)
{
    const UINT32 hdrSize = (UINT32)sizeof(PianoPrevLogHeader);
    if (buf == 0 || len < hdrSize) {
        return (BOOL)0;
    }
    PianoPrevLogHeader hdr;
    CopyBytes(reinterpret_cast<UINT8 *>(&hdr), buf, hdrSize);
    for (UINT32 i = 0u; i < PIANO_PREV_LOG_MAGIC_LEN; ++i) {
        if (hdr.magic[i] != kMagic[i]) {
            return (BOOL)0;
        }
    }
    if (hdr.version != PIANO_PREV_LOG_VERSION) {
        return (BOOL)0;
    }
    if (hdr.checkpointCount > BOOTLOG_CHECKPOINT_MAX || hdr.logBytes > BOOTLOG_CAPACITY) {
        return (BOOL)0;
    }
    const UINT32 payloadExpected = hdr.checkpointCount * (UINT32)sizeof(BootLogCheckpoint) + hdr.logBytes;
    if ((len - hdrSize) != payloadExpected) {
        return (BOOL)0;
    }
    const UINT32 actualCrc = piano_prev_log_crc32(buf + hdrSize, payloadExpected);
    if (actualCrc != hdr.crc32) {
        return (BOOL)0;
    }
    if (outHeader != 0) {
        *outHeader = hdr;
    }
    return (BOOL)1;
}

} /* extern "C" */
