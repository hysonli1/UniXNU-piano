/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageInternal.h — C++-only driver state layout shared by the production TU and
 * the host tests. Not part of the C ABI. */
#pragma once
#ifndef PIANO_UFS_STORAGE_INTERNAL_H
#define PIANO_UFS_STORAGE_INTERNAL_H

#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"

namespace piano {
namespace ufs {

struct UfsDriverStats {
    UINT32 probeAttempts;
    UINT32 probeFailures;
    UINT32 enableAttempts;
    UINT32 enableFailures;
    UINT32 listBasePrograms;
    UINT32 irqEnables;
    UINT32 gptScans;
    UINT32 gptFailures;
    UINT32 windowRegistrations;
    UINT32 windowFailures;
};

/* Static zero-initialized .bss driver state (no static constructor: every member is a
 * plain zero-initializable value and init()/reset() set up the engine and guard). */
struct UfsDriverState {
    BOOL opsBound;
    UfsPlatformOps ops;
    PianoDriverStage stage;
    PianoStoragePublishMode mode;
    BOOL writeSwitch;
    BOOL writeEnabled;
    BOOL probeOk;
    BOOL gptOk;
    BOOL windowOk;
    UINT32 gicIntid;
    UINT32 gicSpi;
    UINT32 nutrs;
    UfsAsyncEngine engine;
    UfsWriteGuard guard;
    UINT8 gptScratch[kUfsGptScratchBytes];
    UfsDriverStats stats;
};

} /* namespace ufs */
} /* namespace piano */

#endif /* PIANO_UFS_STORAGE_INTERNAL_H */
