/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsDriver.h — L3 ADSP SSC sensor hub client C ABI (Xiaomi Pad 8 Pro, SM8750).
 *
 * Strictly a READ-ONLY client of the running audio DSP:
 *   - never starts, stops, restarts or votes the ADSP; no PAS/SMP2P/QMP access;
 *   - stage 0 INERT: zero maps, zero MMIO reads/writes, zero requests;
 *   - stage 1 SURVEY: validate the <4 GiB sensor arena with adspDspRangeInSlice(),
 *     read-only Apps SMMU survey/plan for streams 0x1003/0x1043, guard state;
 *   - stage 2 INIT: FastRPC read-only pack listener (apps_std open/read/stat/seek/
 *     close) over the runtime pack buffer; SMMU bypass planning (plan only, the
 *     driver never writes SMMU registers);
 *   - stage 3 ACTIVE: SNS SUID lookup / attribute / stream lifecycle on QMI Service
 *     400, ALS and orientation publication gated by FEATURE_PARAM_SENSORS_RATE
 *     (1..100 Hz), sleep and guard-strike teardown.
 *
 * Explicit reset contract: `sensors_reset()` is the ONLY function that clears the
 * boot-latched DSP safety shutdown (any unusable adspHealth health, crash reason or
 * charger/link generation jump). Normal polling, re-init, re-binding ops or sleeping
 * never clears the latch.
 */
#pragma once
#ifndef SENSORS_DRIVER_H
#define SENSORS_DRIVER_H

#include "types.h"
#include "AdspContract.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "SensorsHardware.h"
#include "SensorsPolicy.h"
#include "SensorsWire.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SNS_SMMU_STREAM_A = 0,
    SNS_SMMU_STREAM_B = 1,
};

enum {
    SNS_SMMU_OK = 0,
    SNS_SMMU_ERR_GEOMETRY = -1,
    SNS_SMMU_ERR_MULTIPLE = -2,
    SNS_SMMU_ERR_MASKED = -3,
    SNS_SMMU_ERR_NO_RESOURCE = -4,
    SNS_SMMU_ERR_READ = -5,
};

typedef struct SensorsSmmuStream {
    UINT16 sid;
    UINT16 mask;
    BOOL   found;        /* an existing valid SMR matched this stream */
    BOOL   keep;         /* the matched entry already bypasses (S2CR bypass or M=0+VA64) */
    BOOL   needsBypass;  /* plan only; this client never issues the writes */
    INT32  error;        /* SNS_SMMU_* */
    UINT32 slot, smr, s2cr, bank;
} SensorsSmmuStream;

typedef struct SensorsSurvey {
    BOOL   valid;
    BOOL   arenaValid;
    UINT64 arenaPa, arenaSize;
    BOOL   smmuValid;
    UINT32 idr[3];
    UINT32 smrGroups, cbBanks, tablePages;
    SensorsSmmuStream stream[SNS_SMMU_STREAM_COUNT];
    BOOL   packPresent;
    BOOL   packValid;
    UINT32 packEntries, packSize;
    INT32  guardState;
    INT32  guardReason;
    UINT32 blockedWrites; /* always 0: this driver writes nothing */
} SensorsSurvey;

enum {
    SNS_CH_LIGHT = 0,
    SNS_CH_ACCEL = 1,
    SNS_CH_COUNT = 2,
};

typedef struct SensorsSnsChannel {
    BOOL    suidSent;
    BOOL    suidFound;
    SnsSuid suid;
    BOOL    attrSent;
    BOOL    attrDone;
    BOOL    unsupported;
    BOOL    enabled;
} SensorsSnsChannel;

enum {
    SNS_SNS_OFF = 0,
    SNS_SNS_WAIT_GUARD = 1,
    SNS_SNS_SUID = 2,
    SNS_SNS_ATTR = 3,
    SNS_SNS_STREAMING = 4,
    SNS_SNS_FAILED = 5,
};

typedef struct SensorsState {
    INT32  stage;          /* configured ladder target (FEATURE_SW_SENSORS) */
    INT32  step;           /* bring-up step actually reached (0..3) */
    INT32  guardState;     /* SNS_GUARD_* */
    INT32  guardReason;    /* SNS_GUARD_REASON_* */
    BOOL   guardLatched;
    BOOL   packValid;
    UINT32 packEntries;
    UINT32 packSize;
    BOOL   smmuValid;
    BOOL   smmuKeep[SNS_SMMU_STREAM_COUNT];
    UINT32 rateHz;
    BOOL   healthSeen;
    BOOL   healthy;
    BOOL   lightValid;
    UINT32 milliLux;
    BOOL   targetValid;
    UINT32 lightTargetPermille;
    INT32  edge;           /* SNS_EDGE_* or -1 */
    INT32  rotation;       /* degrees or -1 */
    UINT32 seq;
    INT32  snsState;       /* SNS_SNS_* */
    BOOL   attached, hall, locked, asleep;
    UINT32 requests, refused, failures;
    UINT32 rpcCalls, rpcOpens, rpcReads, rpcRefused, rpcMissing;
    UINT32 snsSent, snsReceived;
    UINT64 updatedMs;
} SensorsState;

/* Platform injection (all non-owning; zero IOKit in the core). */
typedef struct SensorsPlatformOps {
    VOID *ctx;
    UINT64 (*nowMs)(VOID *ctx);                /* monotonic milliseconds */
    const volatile UINT8 *smmuBase;            /* mapped Apps SMMU window (read-only) */
    UINT32 smmuSize;
    const UINT8 *pack;                         /* runtime pack buffer, never bundled */
    UINT32 packSize;
    UINT64 arenaPa;                            /* 0 -> SNS_ARENA_BASE */
    UINT64 arenaSize;                          /* 0 -> SNS_ARENA_SIZE */
    BOOL (*snsSend)(VOID *ctx, const UINT8 *data, UINT32 length);
} SensorsPlatformOps;

/* ---- Exported C ABI --------------------------------------------------------------- */
BOOL  sensors_init(VOID);
VOID  sensors_reset(VOID);                     /* clears the boot-latched strike */
VOID  sensors_bind_ops(const SensorsPlatformOps *ops);
VOID  sensors_configure_guard(const SnsGovernorConfig *cfg); /* before init */

DriverStage sensors_stage(VOID);
INT32 sensors_bringup_step(VOID);
const CHAR8 *sensors_stage_name(INT32 step);

BOOL  sensors_survey(SensorsSurvey *out);
BOOL  sensors_get_survey(SensorsSurvey *out);

/* Feed one ADSP health snapshot (read-only observation; any unusable snapshot
 * latches OFF immediately). */
BOOL  sensors_set_health(const AdspHealthSnapshot *health);
VOID  sensors_set_conditions(BOOL keyboardAttached, BOOL hallClosed, BOOL locked);
VOID  sensors_set_sleep(BOOL asleep);
BOOL  sensors_poll(VOID);
BOOL  sensors_get_state(SensorsState *out);
UINT32 sensors_rate_hz(VOID);

/* Feed one QMI report frame received for service 400 (0x190). Returns >= 0 when
 * parsed, -1 on malformed input. */
INT32 sensors_sns_receive(const UINT8 *data, UINT32 length);

/* Serve one FastRPC apps_std local call blob (read-only). Returns an SNS_RPC_*
 * status and the answer-blob length (0 when the result is an error, which is
 * answered at once so the DSP's listener thread never hangs). */
INT32 sensors_rpc_dispatch(const UINT8 *blob, UINT32 length, UINT32 sc,
                           UINT8 *answer, UINT32 answerCapacity, UINT32 *answerLength);

#ifdef __cplusplus
}
#endif
#endif /* SENSORS_DRIVER_H */
