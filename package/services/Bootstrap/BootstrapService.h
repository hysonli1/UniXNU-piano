/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapService.h — L4 piano bootstrap orchestration ABI (freestanding, no IOKit).
 *
 * The XNU adapter (xnu/BootstrapXnu.cpp) owns the IOService and the IOKit catalogue
 * registration; this header only exposes the platform-independent orchestration and the
 * string-only DT personality table used to match L3 drivers (no L3 includes).
 *
 * Zero heap, zero static constructors, no floating point, C11/C++20 compatible.
 */
#pragma once
#ifndef PIANO_BOOTSTRAP_SERVICE_H
#define PIANO_BOOTSTRAP_SERVICE_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_BOARD_NUB_MAX_WINDOWS ((UINT32)16u)
#define PIANO_BOARD_NUB_MAX_PROPS   ((UINT32)4u)

/* BootLog checkpoint recorded by piano_bootstrap_run(): tag "EBRL" (early-bootstrap),
 * value 1.  The checkpoint is written only when a BootLog-sized buffer is supplied. */
#define PIANO_BOOTLOG_TAG_EARLY_BOOTSTRAP   ((UINT32)0x4542524Cu)
#define PIANO_BOOTLOG_VALUE_EARLY_BOOTSTRAP ((UINT32)1u)

/* One IOKit DT personality entry.  All strings are static string literals; the L3 driver
 * class is referenced by name only, never by symbol/include. */
typedef struct PianoDtPersonality {
    const CHAR8 *ioClass;
    const CHAR8 *providerClass;
    const CHAR8 *ionameMatch;
    const CHAR8 *bundleId;
    UINT32       probeScore;
} PianoDtPersonality;

/* One physical MMIO window exported on a software-published PianoBoardNub. */
typedef struct PianoBoardMmioWindow {
    UINT64 base;
    UINT64 size;
} PianoBoardMmioWindow;

/* One static string property exported on a software-published PianoBoardNub. */
typedef struct PianoBoardStringProp {
    const CHAR8 *key;
    const CHAR8 *value;
} PianoBoardStringProp;

/* One software-published PianoBoardNub descriptor (for < 16 MiB QUPv3 engines and
 * Stage 2 Batch 2 board devices).  All pointers are static string literals. */
typedef struct PianoBoardNubDesc {
    const CHAR8         *name;
    const CHAR8         *compatible;
    UINT32               gicIntId;
    UINT32               windowCount;
    PianoBoardMmioWindow windows[PIANO_BOARD_NUB_MAX_WINDOWS];
    UINT32               propCount;
    PianoBoardStringProp props[PIANO_BOARD_NUB_MAX_PROPS];
} PianoBoardNubDesc;

/* Return the static personality table (from BootstrapDevices.def) and (when
 * outCount != NULL) its entry count. */
const PianoDtPersonality *piano_bootstrap_personalities(UINT32 *outCount);

/* Return the static software board nub table (from BootstrapDevices.def) and (when
 * outCount != NULL) its entry count. */
const PianoBoardNubDesc *piano_bootstrap_board_nubs(UINT32 *outCount);

/* Idempotently run the early bootstrap:
 *   1. merge legacyBootArgs + adtPianoBootArgs into the 4 KiB Contracts boot-args store;
 *   2. install DebugUtil's boot-arg lookup and apply piano-log-* masks;
 *   3. if bootLogBuf holds at least sizeof(BootLog) bytes, initialise it and record the
 *      early-bootstrap checkpoint;
 *   4. piano_board_init_run_early() then piano_board_init_run_storage().
 * Returns TRUE on success (and immediately TRUE on a repeat call). */
BOOL piano_bootstrap_run(const CHAR8 *legacyBootArgs, const CHAR8 *adtPianoBootArgs,
                         VOID *bootLogBuf, UINT32 bootLogBytes);

/* Idempotently run piano_board_init_run_late() (L5_POST_PERIPH / STAGE=late bridge). */
VOID piano_bootstrap_run_late(VOID);

/* Reset the idempotency flags and clear the Contracts boot-args store. */
VOID piano_bootstrap_reset(VOID);

BOOL piano_bootstrap_is_done(VOID);
BOOL piano_bootstrap_is_late_done(VOID);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOOTSTRAP_SERVICE_H */
