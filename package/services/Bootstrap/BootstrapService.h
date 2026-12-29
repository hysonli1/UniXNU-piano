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

#define PIANO_BOOTSTRAP_PERSONALITY_COUNT ((UINT32)7u)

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

/* Return the static 7-entry personality table and (when outCount != NULL) its count. */
const PianoDtPersonality *piano_bootstrap_personalities(UINT32 *outCount);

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
