/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PrevLog.h — cross-boot SHPREV01 snapshot encoder/validator over BootLog (L0). */
#pragma once
#ifndef PIANO_PREV_LOG_H
#define PIANO_PREV_LOG_H

#include "types.h"
#include "bootlog/BootLog.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_PREV_LOG_MAGIC_LEN  ((UINT32)8u)
#define PIANO_PREV_LOG_VERSION    ((UINT32)1u)

typedef struct PianoPrevLogHeader {
    CHAR8  magic[PIANO_PREV_LOG_MAGIC_LEN]; /* "SHPREV01" */
    UINT32 version;
    UINT64 bootId;
    UINT32 checkpointCount;
    UINT32 logBytes;
    UINT32 dropped;
    UINT32 crc32; /* CRC32 over payload bytes immediately following this header */
} PianoPrevLogHeader;

UINT32 piano_prev_log_crc32(const VOID *data, UINT32 len);
BOOL   piano_prev_log_pack(const BootLog *log, UINT8 *outBuf, UINT32 cap, UINT32 *outBytes);
BOOL   piano_prev_log_validate(const UINT8 *buf, UINT32 len, PianoPrevLogHeader *outHeader);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_PREV_LOG_H */
