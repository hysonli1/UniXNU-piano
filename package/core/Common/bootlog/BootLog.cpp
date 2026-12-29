/* BootLog.cpp — byte ring buffer and checkpoint records (L0, no I/O, no heap). */
#include "types.h"
#include "bootlog/BootLog.h"
#include "time/PianoTime.h"

namespace {

VOID CopyBytes(VOID *dst, const VOID *src, UINT32 len)
{
    UINT8 *d = static_cast<UINT8 *>(dst);
    const UINT8 *s = static_cast<const UINT8 *>(src);
    for (UINT32 i = 0u; i < len; ++i) {
        d[i] = s[i];
    }
}

VOID ZeroBytes(VOID *dst, UINTN len)
{
    UINT8 *d = static_cast<UINT8 *>(dst);
    for (UINTN i = 0u; i < len; ++i) {
        d[i] = 0u;
    }
}

} /* namespace */

extern "C" VOID boot_log_reset(BootLog *log)
{
    const UINT64 bootId = (log != nullptr) ? log->bootId : 0u;

    if (log == nullptr) {
        return;
    }
    ZeroBytes(log, sizeof(*log));
    log->bootId = bootId;
}

extern "C" VOID boot_log_init(BootLog *log, UINT64 bootId)
{
    if (log == nullptr) {
        return;
    }
    ZeroBytes(log, sizeof(*log));
    log->bootId = bootId;
}

extern "C" UINT32 boot_log_append(BootLog *log, const VOID *data, UINT32 len)
{
    const UINT8 *src = static_cast<const UINT8 *>(data);

    if (log == nullptr || (data == nullptr && len != 0u)) {
        return 0u;
    }
    for (UINT32 i = 0u; i < len; ++i) {
        if (log->used == BOOTLOG_CAPACITY) {
            ++log->dropped; /* overwriting the oldest byte */
        } else {
            ++log->used;
        }
        log->buf[log->head] = src[i];
        log->head = (log->head + 1u) % BOOTLOG_CAPACITY;
        ++log->total;
    }
    return len;
}

extern "C" UINT32 boot_log_append_str(BootLog *log, const CHAR8 *text)
{
    UINT32 len = 0u;

    if (log == nullptr || text == nullptr) {
        return 0u;
    }
    while (text[len] != '\0') {
        ++len;
    }
    return boot_log_append(log, text, len);
}

extern "C" UINT32 boot_log_used(const BootLog *log)
{
    return (log != nullptr) ? log->used : 0u;
}

extern "C" UINT32 boot_log_capacity(VOID)
{
    return BOOTLOG_CAPACITY;
}

extern "C" UINT32 boot_log_total(const BootLog *log)
{
    return (log != nullptr) ? log->total : 0u;
}

extern "C" UINT32 boot_log_dropped(const BootLog *log)
{
    return (log != nullptr) ? log->dropped : 0u;
}

extern "C" UINT32 boot_log_peek(const BootLog *log, UINT32 offset, VOID *dst, UINT32 len)
{
    UINT32 available;
    UINT32 take;
    UINT32 start;
    UINT32 first;
    UINT8 *d = static_cast<UINT8 *>(dst);

    if (log == nullptr || dst == nullptr || offset >= log->used) {
        return 0u;
    }
    available = log->used - offset;
    take = (len < available) ? len : available;
    if (take == 0u) {
        return 0u;
    }
    /* Oldest byte is at (head - used) mod capacity. */
    start = (log->head + BOOTLOG_CAPACITY - log->used) % BOOTLOG_CAPACITY;
    first = (start + offset) % BOOTLOG_CAPACITY;
    {
        UINT32 toEnd = BOOTLOG_CAPACITY - first;
        UINT32 chunk = (take < toEnd) ? take : toEnd;
        CopyBytes(d, log->buf + first, chunk);
        if (chunk < take) {
            CopyBytes(d + chunk, log->buf, take - chunk);
        }
    }
    return take;
}

extern "C" UINT32 boot_log_checkpoint(BootLog *log, UINT32 tag, UINT32 value)
{
    UINT32 seq;
    BootLogCheckpoint *slot;

    if (log == nullptr) {
        return 0u;
    }
    seq = ++log->nextCheckpointSeq;
    if (seq == 0u) {
        seq = ++log->nextCheckpointSeq; /* 0 is the empty-slot sentinel */
    }
    slot = &log->checkpoints[(seq - 1u) % BOOTLOG_CHECKPOINT_MAX];
    slot->seq         = seq;
    slot->tag         = tag;
    slot->value       = value;
    slot->ringPos     = log->head;
    slot->totalAppend = log->total;
    slot->dropped     = log->dropped;
    slot->tick        = pianoTimeNowTicks();
    return seq;
}

extern "C" BOOL boot_log_get_checkpoint(const BootLog *log, UINT32 seq,
                                        BootLogCheckpoint *out)
{
    UINT32 wanted;

    if (log == nullptr || out == nullptr || log->nextCheckpointSeq == 0u) {
        return FALSE;
    }
    wanted = (seq == 0u) ? log->nextCheckpointSeq : seq;
    if (wanted > log->nextCheckpointSeq) {
        return FALSE;
    }
    if (log->nextCheckpointSeq - wanted >= BOOTLOG_CHECKPOINT_MAX) {
        return FALSE; /* overwritten by newer checkpoints */
    }
    {
        const BootLogCheckpoint *slot =
            &log->checkpoints[(wanted - 1u) % BOOTLOG_CHECKPOINT_MAX];
        if (slot->seq != wanted) {
            return FALSE;
        }
        *out = *slot;
    }
    return TRUE;
}
