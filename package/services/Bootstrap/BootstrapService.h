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
#ifndef SERVICES_BOOTSTRAP_SERVICE_H
#define SERVICES_BOOTSTRAP_SERVICE_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_NUB_MAX_WINDOWS ((UINT32)16u)
#define BOARD_NUB_MAX_PROPS   ((UINT32)4u)

/* BootLog checkpoint recorded by bootstrap_run(): tag "EBRL" (early-bootstrap),
 * value 1.  The checkpoint is written only when a BootLog-sized buffer is supplied. */
#define BOOTSTRAP_BOOTLOG_TAG_EARLY   ((UINT32)0x4542524Cu)
#define BOOTSTRAP_BOOTLOG_VALUE_EARLY ((UINT32)1u)

/* One IOKit DT personality entry.  All strings are static string literals; the L3 driver
 * class is referenced by name only, never by symbol/include. */
typedef struct BootstrapDtPersonality {
    const CHAR8 *ioClass;
    const CHAR8 *providerClass;
    const CHAR8 *ionameMatch;
    const CHAR8 *bundleId;
    UINT32       probeScore;
} BootstrapDtPersonality;

/* One physical MMIO window exported on a software-published BoardNub. */
typedef struct BoardNubMmioWindow {
    UINT64 base;
    UINT64 size;
} BoardNubMmioWindow;

/* One static string property exported on a software-published BoardNub. */
typedef struct BoardNubStringProp {
    const CHAR8 *key;
    const CHAR8 *value;
} BoardNubStringProp;

/* One software-published BoardNub descriptor (for < 16 MiB QUPv3 engines and
 * Stage 2 Batch 2 board devices).  All pointers are static string literals. */
typedef struct BoardNubDesc {
    const CHAR8         *name;
    const CHAR8         *compatible;
    UINT32               gicIntId;
    UINT32               windowCount;
    BoardNubMmioWindow windows[BOARD_NUB_MAX_WINDOWS];
    UINT32               propCount;
    BoardNubStringProp props[BOARD_NUB_MAX_PROPS];
} BoardNubDesc;

/* Return the static personality table (from BootstrapDevices.def) and (when
 * outCount != NULL) its entry count. */
const BootstrapDtPersonality *bootstrap_personalities(UINT32 *outCount);

/* Return the static software board nub table (from BootstrapDevices.def) and (when
 * outCount != NULL) its entry count. */
const BoardNubDesc *bootstrap_board_nubs(UINT32 *outCount);

/* Idempotently run the early bootstrap:
 *   1. merge legacyBootArgs + adtBootArgs into the 4 KiB Contracts boot-args store;
 *   2. install DebugUtil's boot-arg lookup and apply piano-log-* masks;
 *   3. if bootLogBuf holds at least sizeof(BootLog) bytes, initialise it and record the
 *      early-bootstrap checkpoint;
 *   4. board_init_run_early() then board_init_run_storage().
 * Returns TRUE on success (and immediately TRUE on a repeat call). */
BOOL bootstrap_run(const CHAR8 *legacyBootArgs, const CHAR8 *adtBootArgs,
                   VOID *bootLogBuf, UINT32 bootLogBytes);

/* Idempotently run board_init_run_late() (L5_POST_PERIPH / STAGE=late bridge). */
VOID bootstrap_run_late(VOID);

/* Reset the idempotency flags and clear the Contracts boot-args store. */
VOID bootstrap_reset(VOID);

BOOL bootstrap_is_done(VOID);
BOOL bootstrap_is_late_done(VOID);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* SERVICES_BOOTSTRAP_SERVICE_H */
