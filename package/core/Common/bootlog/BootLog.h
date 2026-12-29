/* BootLog.h — persistent-log primitives: byte ring buffer + checkpoint records (L0).
 *
 * This is the pure, host-testable core of the persistent boot log.  It owns no backing store
 * and performs no I/O: a Board/UfsDisk writer drains the ring through boot_log_peek()/a sink
 * callback and persists checkpoint records so a panic or power loss leaves the last boot
 * stage visible.  Ring contents are oldest-first when read with boot_log_peek().
 *
 * Zero heap, zero static constructors, zero libc calls beyond explicit byte copies.
 * C11 and C++20 compatible (extern "C" ABI, plain structs).
 */
#ifndef CORE_COMMON_BOOTLOG_H
#define CORE_COMMON_BOOTLOG_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define BOOTLOG_CAPACITY        4096u  /* bytes retained in RAM */
#define BOOTLOG_CHECKPOINT_MAX  16u    /* retained checkpoint records */

typedef struct BootLogCheckpoint {
    UINT32 seq;         /* 1-based checkpoint sequence (0 = empty slot) */
    UINT32 tag;         /* caller-defined stage id */
    UINT32 value;       /* caller-defined progress value */
    UINT32 ringPos;     /* log->head when the checkpoint was taken */
    UINT32 totalAppend; /* cumulative bytes appended at that moment */
    UINT32 dropped;     /* cumulative overwritten bytes at that moment */
    UINT64 tick;        /* pianoTimeNowTicks() at the checkpoint */
} BootLogCheckpoint;

typedef struct BootLog {
    UINT8             buf[BOOTLOG_CAPACITY];
    UINT32            head;   /* next write position */
    UINT32            used;   /* valid bytes currently retained (<= capacity) */
    UINT32            total;  /* cumulative bytes ever appended (wraps) */
    UINT32            dropped;/* cumulative bytes overwritten before being drained */
    UINT32            nextCheckpointSeq;
    UINT32            reserved;
    UINT64            bootId;
    BootLogCheckpoint checkpoints[BOOTLOG_CHECKPOINT_MAX];
} BootLog;

/* Initialise (clear) the ring and remember the boot id.  A zero-initialised BootLog is also
 * valid until boot_log_init() is called. */
VOID   boot_log_init(BootLog *log, UINT64 bootId);
VOID   boot_log_reset(BootLog *log);

/* Append up to len bytes; returns the number appended (all of them unless log == NULL).
 * Writing when full overwrites the oldest bytes and bumps the dropped counter. */
UINT32 boot_log_append(BootLog *log, const VOID *data, UINT32 len);
/* Append a NUL-terminated string (the NUL itself is not stored). */
UINT32 boot_log_append_str(BootLog *log, const CHAR8 *text);

UINT32 boot_log_used(const BootLog *log);
UINT32 boot_log_capacity(VOID);
UINT32 boot_log_total(const BootLog *log);
UINT32 boot_log_dropped(const BootLog *log);

/* Copy `len` bytes starting at logical offset `offset` (0 = oldest retained byte) into dst.
 * Returns the number of bytes actually available/copied (0 on bad args or past the end). */
UINT32 boot_log_peek(const BootLog *log, UINT32 offset, VOID *dst, UINT32 len);

/* Take a checkpoint snapshot.  Returns the new sequence number, or 0 if log == NULL. */
UINT32 boot_log_checkpoint(BootLog *log, UINT32 tag, UINT32 value);
/* Fetch the record with 1-based `seq`; pass 0 for the most recent checkpoint.
 * Returns TRUE when a matching record exists. */
BOOL   boot_log_get_checkpoint(const BootLog *log, UINT32 seq, BootLogCheckpoint *out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOOTLOG_H */
