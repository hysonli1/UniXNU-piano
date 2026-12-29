/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyService.cpp — L4 Policy, dual-boot BootMailbox, and root-only observe service.
 *
 * Zero IOKit, zero heap allocation, zero static constructors, zero static SYSCTL_* macros.
 * The 64 KiB observe snapshot buffer lives in zero-initialized .bss (never on the stack).
 */
#include "types.h"
#include "PolicyService.h"
#include "PolicyEngine.h"
#include "BootMailbox.h"
#include "Board/BoardIdentity.h"
#include "time/ArchTimer.h"

namespace {

using pianopolicy::BootMailbox;
using pianopolicy::PolicyEngine;

struct PolicyServiceState {
    PolicyEngine             engine;
    BootMailbox              mailbox;
    const PolicyPlatformOps *ops;
    DriverStage              policyStage;
    DriverStage              mailboxStage;
    UINT32                   observeReadCount;
    UINT32                   observeDeniedCount;
    BOOL                     initialized;
};

/* Zero-initialized .bss storage: zero static constructors, well within 2048 B stack budget. */
static PolicyServiceState gPolicy;
static CHAR8 gObserveBuf[OBSERVE_TEXT_MAX_BYTES];

UINT64 PolicyNowUs()
{
    if (gPolicy.ops != 0 && gPolicy.ops->nowContinuousUs != 0) {
        return gPolicy.ops->nowContinuousUs(gPolicy.ops->ctx);
    }
    return archTimerNowUs();
}

UINT64 PolicyNowMs()
{
    if (gPolicy.ops != 0 && gPolicy.ops->nowMs != 0) {
        return gPolicy.ops->nowMs(gPolicy.ops->ctx);
    }
    return archTimerNowMs();
}

VOID EnsureTelemetryIdentity()
{
    TelemetrySnapshot snap;
    if (telemetryReadSnapshot(&snap) == FALSE || snap.identityValid == FALSE) {
        telemetryInitIdentity(BOARD_NAME, BOARD_SOC_NAME, BOARD_CPU_COUNT);
    }
}

VOID ResetCoreState(BOOL clearOps)
{
    const PolicyPlatformOps *savedOps = clearOps ? 0 : gPolicy.ops;
    UINT8 *bytes = reinterpret_cast<UINT8 *>(&gPolicy);
    for (UINTN i = 0u; i < sizeof(gPolicy); ++i) {
        bytes[i] = 0u;
    }
    gPolicy.engine.reset();
    gPolicy.mailbox.reset();
    gPolicy.ops = savedOps;
    gPolicy.policyStage = DRV_STAGE_INERT;
    gPolicy.mailboxStage = DRV_STAGE_INERT;
    gPolicy.initialized = FALSE;
}

} /* namespace */

extern "C" {

BOOL piano_policy_init(VOID)
{
    const DriverStage policyStage = featureGetStage(FEATURE_SW_POLICY);
    const DriverStage mailboxStage = featureGetStage(FEATURE_SW_MAILBOX);

    gPolicy.engine.reset();
    gPolicy.observeReadCount = 0u;
    gPolicy.observeDeniedCount = 0u;
    gPolicy.policyStage = policyStage;
    gPolicy.mailboxStage = mailboxStage;

    /* Stage 0 INERT: return immediately with zero ops or telemetry calls. */
    if (policyStage == DRV_STAGE_INERT) {
        gPolicy.mailbox.reset();
        gPolicy.initialized = FALSE;
        return TRUE;
    }

    /* BootMailbox writes are gated strictly on BOTH switches being ACTIVE and EE0
     * ownership verified via probeSdam2. At stages 1 and 2 mailbox stays read-only. */
    gPolicy.mailbox.init(policyStage, mailboxStage, gPolicy.ops);

    if (policyStage == DRV_STAGE_ACTIVE) {
        EnsureTelemetryIdentity();
    }

    gPolicy.initialized = TRUE;
    return TRUE;
}

VOID piano_policy_reset(VOID)
{
    if (gPolicy.ops != 0 && gPolicy.ops->setWritesAllowed != 0) {
        gPolicy.ops->setWritesAllowed(gPolicy.ops->ctx, FALSE);
    }
    ResetCoreState(FALSE);
    gObserveBuf[0] = '\0';
}

VOID piano_policy_bind_ops(const PolicyPlatformOps *ops)
{
    if (gPolicy.ops != 0 && gPolicy.ops->setWritesAllowed != 0) {
        gPolicy.ops->setWritesAllowed(gPolicy.ops->ctx, FALSE);
    }
    gPolicy.ops = ops;
    if (ops != 0 && ops->setWritesAllowed != 0) {
        ops->setWritesAllowed(ops->ctx, FALSE);
    }
    ResetCoreState(FALSE);
}

DriverStage piano_policy_stage(VOID)
{
    return gPolicy.policyStage;
}

BOOL piano_policy_evaluate(const PolicyInputs *inputs, UINT64 nowMs, PolicyOutputs *out)
{
    if (gPolicy.policyStage != DRV_STAGE_INIT &&
        gPolicy.policyStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }

    PolicyInputs effectiveIn = (inputs != 0) ? *inputs : gPolicy.engine.lastInputs();
    TelemetrySnapshot tsnap;
    if (telemetryReadSnapshot(&tsnap) != FALSE) {
        effectiveIn.acKnown = tsnap.power.sourceKnown;
        effectiveIn.acOnline = tsnap.power.online;
    }

    const UINT64 tsMs = (nowMs != 0u) ? nowMs : PolicyNowMs();
    PolicyOutputs outputs = {};
    gPolicy.engine.evaluate(effectiveIn, tsMs, &outputs);

    if (gPolicy.policyStage == DRV_STAGE_ACTIVE) {
        telemetryPublishDarkIdle(outputs.darkIdleMask, PolicyNowUs());
    }
    if (out != 0) {
        *out = outputs;
    }
    return TRUE;
}

BOOL piano_policy_handle_power_key(UINT32 heldMs, UINT64 nowMs, PolicyOutputs *out)
{
    if (gPolicy.policyStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    const UINT64 tsMs = (nowMs != 0u) ? nowMs : PolicyNowMs();
    gPolicy.engine.handlePowerKey(heldMs, tsMs, out);
    return TRUE;
}

VOID piano_policy_sleep_cancel(VOID)
{
    if (gPolicy.policyStage != DRV_STAGE_INIT &&
        gPolicy.policyStage != DRV_STAGE_ACTIVE) {
        return;
    }
    gPolicy.engine.cancelSleep();
}

BOOL piano_policy_perf_input(UINT32 durationMs, UINT64 nowMs)
{
    if (gPolicy.policyStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    const UINT64 tsMs = (nowMs != 0u) ? nowMs : PolicyNowMs();
    gPolicy.engine.triggerPerfInput(durationMs, tsMs);
    return TRUE;
}

BOOL piano_policy_get_snapshot(PolicySnapshot *out)
{
    if (out == 0) {
        return FALSE;
    }
    out->stage = gPolicy.policyStage;
    out->mailboxStage = gPolicy.mailboxStage;
    out->seenLidOpen = gPolicy.engine.seenLidOpen();
    out->inputs = gPolicy.engine.lastInputs();
    out->outputs = gPolicy.engine.outputs();
    gPolicy.mailbox.snapshot(&out->mailbox);
    out->evalCount = gPolicy.engine.evalCount();
    out->sleepCancelCount = gPolicy.engine.sleepCancelCount();
    out->perfInputCount = gPolicy.engine.perfInputCount();
    out->powerKeyCount = gPolicy.engine.powerKeyCount();
    out->observeReadCount = gPolicy.observeReadCount;
    out->observeDeniedCount = gPolicy.observeDeniedCount;
    return TRUE;
}

DriverStage piano_mailbox_stage(VOID)
{
    return gPolicy.mailboxStage;
}

INT32 piano_mailbox_configure(UINT8 offset, UINT32 installedOsMask)
{
    return gPolicy.mailbox.configure(offset, installedOsMask, gPolicy.ops);
}

INT32 piano_mailbox_read_pending(PianoBootTarget *outTarget, BOOL *outCorrupted)
{
    return gPolicy.mailbox.readPending(gPolicy.ops, outTarget, outCorrupted);
}

INT32 piano_mailbox_request_next(const CallerCreds *creds, PianoBootTarget target)
{
    return gPolicy.mailbox.requestNext(gPolicy.ops, creds, target);
}

INT32 piano_mailbox_clear_pending(const CallerCreds *creds)
{
    return gPolicy.mailbox.clearPending(gPolicy.ops, creds);
}

BOOL piano_mailbox_handle_power_off(VOID)
{
    return gPolicy.mailbox.handleSystemWillPowerOff(gPolicy.ops);
}

BOOL piano_mailbox_get_state(BootMailboxState *out)
{
    if (out == 0) {
        return FALSE;
    }
    gPolicy.mailbox.snapshot(out);
    return TRUE;
}

INT32 piano_observe_read(BOOL isRoot, BOOL isWrite, CHAR8 *outBuf, UINT32 outCap,
                         UINT32 *outLen)
{
    if (outLen != 0) {
        *outLen = 0u;
    }
    if (observeTextAccessAllowed(isRoot, isWrite) == FALSE) {
        gPolicy.observeDeniedCount++;
        return (isWrite != FALSE) ? PIANO_OBSERVE_ERR_RO : PIANO_OBSERVE_ERR_PERM;
    }
    if (gPolicy.policyStage != DRV_STAGE_ACTIVE) {
        return PIANO_OBSERVE_ERR_NOT_READY;
    }

    BOOL overflow = FALSE;
    const UINT32 len = telemetryFormatObserveKv(gObserveBuf, OBSERVE_TEXT_MAX_BYTES,
                                                &overflow);
    if (overflow != FALSE) {
        return PIANO_OBSERVE_ERR_OVERFLOW;
    }

    /* Size-query mode (matches sysctlbyname(name, NULL, &sz, NULL, 0)): report required
     * byte length including the terminating NUL byte. */
    const UINT32 needed = len + 1u;
    if (outLen != 0) {
        *outLen = needed;
    }
    if (outBuf == 0) {
        gPolicy.observeReadCount++;
        return PIANO_OBSERVE_OK;
    }
    if (outCap < needed) {
        return PIANO_OBSERVE_ERR_OVERFLOW;
    }
    for (UINT32 i = 0u; i < len; ++i) {
        outBuf[i] = gObserveBuf[i];
    }
    outBuf[len] = '\0';
    gPolicy.observeReadCount++;
    return PIANO_OBSERVE_OK;
}

} /* extern "C" */
