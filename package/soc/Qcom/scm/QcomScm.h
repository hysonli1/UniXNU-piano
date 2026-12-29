/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomScm.h — Qualcomm SIP SCM transport for SM8750: one serialised window around a
 * single `smc #0`, INTERRUPTED continuation and V2_EBUSY backoff, plus the PAS wrappers.
 *
 * Function ids: SMC64 | SiP owner | service << 8 | command.
 *   PIL service 0x02: INIT_IMAGE 0x01, MEM_SETUP 0x02, AUTH_AND_RESET 0x05, SHUTDOWN 0x06,
 *                     IS_SUPPORTED 0x07
 *   Results: INTERRUPTED (x0 == 1) resumes with x0 = 1 and the cookie in x6; V2_EBUSY
 *            (x0 == -12) backs off 30 ms with interrupts enabled and retries (20 attempts).
 *
 * The raw SMC instruction is injected through QcomScmOps. On a bare-metal AArch64 build
 * (QCOM_SCM_BARE_METAL) a default inline-asm backend is provided; on the host the default
 * is absent and an un-injected call fails with QCOM_ERR_NODEV instead of pretending.
 *
 * Zero static constructors: module state is a zero-initialised ops copy and one busy word.
 */
#pragma once
#ifndef QCOM_SCM_H
#define QCOM_SCM_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SCM_SMC64                ((UINT64)1u << 30)
#define QCOM_SCM_OWNER_SIP            ((UINT64)2u << 24)
#define QCOM_SCM_SVC_PIL              0x02u
#define QCOM_SCM_SVC_MP               0x0Cu
#define QCOM_SCM_PAS_INIT_IMAGE       0x01u
#define QCOM_SCM_PAS_MEM_SETUP        0x02u
#define QCOM_SCM_PAS_AUTH_RESET       0x05u
#define QCOM_SCM_PAS_AUTH_AND_RESET   QCOM_SCM_PAS_AUTH_RESET
#define QCOM_SCM_PAS_SHUTDOWN         0x06u
#define QCOM_SCM_PAS_IS_SUPPORTED     0x07u
#define QCOM_SCM_MP_ASSIGN            0x16u

#define QCOM_SCM_VMID_HLOS            0x03u
#define QCOM_SCM_VMID_SSC_Q6          0x05u
#define QCOM_SCM_VMID_ADSP_Q6         0x06u
#define QCOM_SCM_VMID_MSS_MSA         0x0Fu
#define QCOM_SCM_VMID_ADSP_HEAP       0x25u

#define QCOM_SCM_VAL                  0u
#define QCOM_SCM_RO                   1u
#define QCOM_SCM_RW                   2u

#define QCOM_SCM_INTERRUPTED          1
#define QCOM_SCM_V2_EBUSY             (-12)
#define QCOM_SCM_EFAIL                (-1)
#define QCOM_SCM_RESUME_LIMIT         1000u
#define QCOM_SCM_BUSY_LIMIT           20u
#define QCOM_SCM_BUSY_DELAY_MS        30u
#define QCOM_SCM_LOCK_SPINS           1000u
#define QCOM_SCM_LOCK_DELAY_MS        1u

#define QCOM_SCM_PAS_ID_ADSP          1u
#define QCOM_SCM_PAS_ID_VENUS         9u
#define QCOM_SCM_PAS_ID_GPU           13u

static inline UINT64 qcomScmFn(UINT32 svc, UINT32 cmd)
{
    return QCOM_SCM_SMC64 | QCOM_SCM_OWNER_SIP | ((UINT64)(svc & 0xFFu) << 8) | (UINT64)(cmd & 0xFFu);
}

static inline UINT32 qcomScmArgs3(UINT32 count, UINT32 t0, UINT32 t1, UINT32 t2)
{
    return (count & 0xFu) | ((t0 & 3u) << 4) | ((t1 & 3u) << 6) | ((t2 & 3u) << 8);
}

/* rawSmc performs exactly one `smc #0`: x0 = fn, x1 = arginfo, x2..x4 = a0..a2, x6 = x6;
 * returns x0 and reports x1/x6 through the out pointers. */
typedef INT64 (*QcomScmRawFn)(VOID *ctx, UINT64 fn, UINT64 arginfo, UINT64 a0, UINT64 a1,
                              UINT64 a2, UINT64 x6, UINT64 *outX1, UINT64 *outX6);
typedef VOID  (*QcomScmSleepFn)(VOID *ctx, UINT32 ms);
typedef BOOL  (*QcomScmIrqDisableFn)(VOID *ctx);
typedef VOID  (*QcomScmIrqRestoreFn)(VOID *ctx, BOOL previousWasEnabled);

typedef struct QcomScmOps {
    QcomScmRawFn        rawSmc;
    QcomScmSleepFn      sleepMs;
    QcomScmIrqDisableFn irqDisable;
    QcomScmIrqRestoreFn irqRestore;
    VOID               *ctx;
} QcomScmOps;

typedef struct QcomScmResult {
    INT64  status;        /* x0 of the last call */
    UINT64 value;         /* x1 / out value of the last call */
    UINT32 resumes;       /* INTERRUPTED continuations */
    UINT32 busyRetries;   /* V2_EBUSY backoffs */
} QcomScmResult;

/* Installs (copies) an ops table; NULL restores the build default. */
INT32 qcomScmSetOps(const QcomScmOps *ops);

/* One SIP call. args may be NULL when nargs == 0; nargs <= 3. Returns QCOM_OK when an
 * SMC reached the monitor (result->status may still be an error), QCOM_ERR_NODEV with no
 * backend, QCOM_ERR_BUSY when the global lock timed out, QCOM_ERR_ARG for bad args,
 * QCOM_ERR_TIMEOUT when INTERRUPTED resumed more than QCOM_SCM_RESUME_LIMIT times. */
INT32 qcomScmCall(UINT32 svc, UINT32 cmd, UINT32 arginfo, const UINT64 *args, UINT32 nargs,
                  QcomScmResult *out);

/* PAS wrappers. Success requires both x0 and x1 to be zero. */
INT32 qcomScmPasInitImage(UINT32 pasId, UINT64 metadataPa, QcomScmResult *out);
INT32 qcomScmPasMemSetup(UINT32 pasId, UINT64 pa, UINT64 bytes, QcomScmResult *out);
INT32 qcomScmPasAuthAndReset(UINT32 pasId, QcomScmResult *out);
INT32 qcomScmPasShutdown(UINT32 pasId, QcomScmResult *out);
INT32 qcomScmPasIsSupported(UINT32 pasId, QcomScmResult *out);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_SCM_H */
