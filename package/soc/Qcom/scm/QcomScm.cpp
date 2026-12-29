/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomScm.cpp — serialised SIP SCM calls: INTERRUPTED continuation, V2_EBUSY backoff,
 * PAS call wrappers. The `smc #0` instruction itself is injected through QcomScmOps; an
 * AArch64 bare-metal default is compiled when QCOM_SCM_BARE_METAL is defined. */
#include "types.h"
#include "QcomScm.h"

#if defined(__aarch64__) && defined(QCOM_SCM_BARE_METAL)
#define QCOM_SCM_HAVE_ASM_DEFAULT 1
#endif

namespace {

/* Zero-initialised module state: no constructor is emitted for these PODs. */
QcomScmOps g_ops;
volatile UINT32 g_opsSet = 0u;
volatile UINT32 g_busy = 0u;

#if defined(QCOM_SCM_HAVE_ASM_DEFAULT)
INT64 ScmAsmRaw(VOID *ctx, UINT64 fn, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2,
                UINT64 x6, UINT64 *outX1, UINT64 *outX6)
{
    register UINT64 r0 __asm__("x0") = fn;
    register UINT64 r1 __asm__("x1") = arginfo;
    register UINT64 r2 __asm__("x2") = a0;
    register UINT64 r3 __asm__("x3") = a1;
    register UINT64 r4 __asm__("x4") = a2;
    register UINT64 r5 __asm__("x5") = 0u;
    register UINT64 r6 __asm__("x6") = x6;
    register UINT64 r7 __asm__("x7") = 0u;
    (VOID)ctx;
    __asm__ volatile("smc #0"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    if (outX1 != 0) {
        *outX1 = r1;
    }
    if (outX6 != 0) {
        *outX6 = r6;
    }
    return (INT64)r0;
}
#endif

VOID DefaultSleep(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    (VOID)ms;
    /* Bare-metal default has no timer abstraction here; the caller injects one for waits. */
}

#if defined(QCOM_SCM_HAVE_ASM_DEFAULT)
const QcomScmOps kDefaultOps = {ScmAsmRaw, DefaultSleep, 0, 0, 0};
#else
const QcomScmOps kDefaultOps = {0, DefaultSleep, 0, 0, 0};
#endif

inline const QcomScmOps *ActiveOps(void)
{
    return (g_opsSet != 0u) ? &g_ops : &kDefaultOps;
}

BOOL Acquire(void)
{
    for (UINT32 i = 0; i < QCOM_SCM_LOCK_SPINS; ++i) {
        UINT32 expected = 0u;
        if (__atomic_compare_exchange_n(&g_busy, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return (BOOL)1;
        }
        const QcomScmOps *ops = ActiveOps();
        if (ops->sleepMs == 0) {
            return (BOOL)0;
        }
        ops->sleepMs(ops->ctx, QCOM_SCM_LOCK_DELAY_MS);
    }
    return (BOOL)0;
}

VOID Release(void)
{
    __atomic_store_n(&g_busy, 0u, __ATOMIC_RELEASE);
}

INT32 PasCall(UINT32 cmd, const UINT64 *args, UINT32 nargs, QcomScmResult *out)
{
    return qcomScmCall(QCOM_SCM_SVC_PIL, cmd,
                       qcomScmArgs3(nargs, QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL), args, nargs, out);
}

} /* namespace */

extern "C" {

INT32 qcomScmSetOps(const QcomScmOps *ops)
{
    if (ops == 0) {
        g_opsSet = 0u;
        return QCOM_OK;
    }
    if (ops->rawSmc == 0) {
        return QCOM_ERR_ARG;
    }
    g_ops = *ops;
    g_opsSet = 1u;
    return QCOM_OK;
}

INT32 qcomScmCall(UINT32 svc, UINT32 cmd, UINT32 arginfo, const UINT64 *args, UINT32 nargs,
                  QcomScmResult *out)
{
    if (out == 0 || nargs > 3u || (nargs != 0u && args == 0)) {
        return QCOM_ERR_ARG;
    }
    out->status = 0;
    out->value = 0;
    out->resumes = 0u;
    out->busyRetries = 0u;
    const QcomScmOps *ops = ActiveOps();
    if (ops->rawSmc == 0) {
        return QCOM_ERR_NODEV;
    }
    if (!Acquire()) {
        return QCOM_ERR_BUSY;
    }
    const UINT64 fn = qcomScmFn(svc, cmd);
    const UINT64 a0 = (nargs > 0u) ? args[0] : 0u;
    const UINT64 a1 = (nargs > 1u) ? args[1] : 0u;
    const UINT64 a2 = (nargs > 2u) ? args[2] : 0u;
    UINT64 fnNow = fn;
    UINT64 arginfoNow = arginfo;
    UINT64 cookie = 0u;
    INT32 rc = QCOM_OK;

    for (;;) {
        BOOL wasEnabled = (BOOL)1;
        if (ops->irqDisable != 0) {
            wasEnabled = ops->irqDisable(ops->ctx);
        }
        if (ops->irqRestore != 0 && ops->irqDisable == 0) {
            /* nothing to restore */
        }
        UINT64 x1 = 0u, x6 = 0u;
        const INT64 x0 = ops->rawSmc(ops->ctx, fnNow, arginfoNow, a0, a1, a2, cookie, &x1, &x6);
        if (ops->irqRestore != 0) {
            ops->irqRestore(ops->ctx, wasEnabled);
        }
        out->status = x0;
        out->value = x1;

        if (x0 == QCOM_SCM_INTERRUPTED) {
            out->resumes++;
            if (out->resumes > QCOM_SCM_RESUME_LIMIT) {
                rc = QCOM_ERR_TIMEOUT;
                break;
            }
            fnNow = 1u;
            arginfoNow = 0u;
            cookie = x6;
            continue;
        }
        if (x0 == QCOM_SCM_V2_EBUSY) {
            if (out->busyRetries >= QCOM_SCM_BUSY_LIMIT) {
                rc = QCOM_OK; /* result carries the monitor's EBUSY */
                break;
            }
            out->busyRetries++;
            if (ops->sleepMs == 0) {
                rc = QCOM_ERR_TIMEOUT;
                break;
            }
            /* Backoff with interrupts ENABLED (the restore above already ran). */
            ops->sleepMs(ops->ctx, QCOM_SCM_BUSY_DELAY_MS);
            fnNow = fn;
            arginfoNow = arginfo;
            cookie = 0u;
            continue;
        }
        break;
    }
    Release();
    return rc;
}

INT32 qcomScmPasInitImage(UINT32 pasId, UINT64 metadataPa, QcomScmResult *out)
{
    const UINT64 args[2] = {metadataPa, (UINT64)pasId};
    const INT32 rc = PasCall(QCOM_SCM_PAS_INIT_IMAGE, args, 2u, out);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (out->status == 0 && out->value == 0u) ? QCOM_OK : QCOM_SCM_EFAIL;
}

INT32 qcomScmPasMemSetup(UINT32 pasId, UINT64 pa, UINT64 bytes, QcomScmResult *out)
{
    const UINT64 args[3] = {(UINT64)pasId, pa, bytes};
    const INT32 rc = PasCall(QCOM_SCM_PAS_MEM_SETUP, args, 3u, out);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (out->status == 0 && out->value == 0u) ? QCOM_OK : QCOM_SCM_EFAIL;
}

INT32 qcomScmPasAuthAndReset(UINT32 pasId, QcomScmResult *out)
{
    const UINT64 args[1] = {(UINT64)pasId};
    const INT32 rc = PasCall(QCOM_SCM_PAS_AUTH_AND_RESET, args, 1u, out);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (out->status == 0 && out->value == 0u) ? QCOM_OK : QCOM_SCM_EFAIL;
}

INT32 qcomScmPasShutdown(UINT32 pasId, QcomScmResult *out)
{
    const UINT64 args[1] = {(UINT64)pasId};
    const INT32 rc = PasCall(QCOM_SCM_PAS_SHUTDOWN, args, 1u, out);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (out->status == 0 && out->value == 0u) ? QCOM_OK : QCOM_SCM_EFAIL;
}

INT32 qcomScmPasIsSupported(UINT32 pasId, QcomScmResult *out)
{
    const UINT64 args[1] = {(UINT64)pasId};
    const INT32 rc = PasCall(QCOM_SCM_PAS_IS_SUPPORTED, args, 1u, out);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (out->status == 0) ? QCOM_OK : QCOM_SCM_EFAIL;
}

} /* extern "C" */
