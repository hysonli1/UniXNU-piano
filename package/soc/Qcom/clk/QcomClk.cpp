/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomClk.cpp — SM8750 clock vote / branch / GDSC primitives. */
#include "types.h"
#include "QcomClk.h"

namespace {

inline BOOL IoValid(const QcomRegIo *io)
{
    return qcomRegIoValid(io);
}

inline BOOL NamesEqual(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    UINT32 i = 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return (BOOL)0;
        }
        ++i;
    }
    return (a[i] == b[i]) ? (BOOL)1 : (BOOL)0;
}

inline UINT32 PollCount(UINT32 timeoutUs, UINT32 pollUs)
{
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    return count;
}

VOID Delay(const QcomRegIo *io, UINT32 us)
{
    if (io->udelay != 0 && us != 0u) {
        io->udelay(io->ctx, us);
    }
}

} /* namespace */

extern "C" {

BOOL qcomClkGccVoteSet(const QcomRegIo *io, UINT32 voteRegOff, UINT32 bits, UINT32 *outReadback)
{
    if (!IoValid(io) || bits == 0u) {
        return (BOOL)0;
    }
    const UINT32 old = io->rd32(io->ctx, voteRegOff);
    const UINT32 wanted = old | bits;
    io->wr32(io->ctx, voteRegOff, wanted);
    const UINT32 now = io->rd32(io->ctx, voteRegOff);
    if (outReadback != 0) {
        *outReadback = now;
    }
    return ((now & bits) == bits) ? (BOOL)1 : (BOOL)0;
}

BOOL qcomClkBranchRunning(UINT32 cbcrValue, BOOL hwcgOk)
{
    if ((cbcrValue & QCOM_CLK_CBCR_CLK_OFF) == 0u) {
        return (BOOL)1;
    }
    if ((cbcrValue & QCOM_CLK_CBCR_NOC_FSM_MASK) == QCOM_CLK_CBCR_NOC_FSM_ON) {
        return (BOOL)1;
    }
    if (hwcgOk && (cbcrValue & QCOM_CLK_CBCR_HWCG_ACK) != 0u) {
        return (BOOL)1;
    }
    return (BOOL)0;
}

BOOL qcomClkEnableBranch(const QcomRegIo *io, UINT32 cbcrOff, BOOL hwcgOk,
                         UINT32 timeoutUs, UINT32 pollUs, UINT32 *outLast)
{
    if (!IoValid(io)) {
        if (outLast != 0) {
            *outLast = 0u;
        }
        return (BOOL)0;
    }
    UINT32 value = io->rd32(io->ctx, cbcrOff);
    if ((value & QCOM_CLK_CBCR_ENABLE) == 0u) {
        io->wr32(io->ctx, cbcrOff, value | QCOM_CLK_CBCR_ENABLE);
    }
    const UINT32 polls = PollCount(timeoutUs, pollUs);
    const UINT32 step = (pollUs == 0u) ? 1u : pollUs;
    for (UINT32 i = 0; i < polls; ++i) {
        value = io->rd32(io->ctx, cbcrOff);
        if (outLast != 0) {
            *outLast = value;
        }
        if (qcomClkBranchRunning(value, hwcgOk)) {
            return (BOOL)1;
        }
        if (i + 1u < polls) {
            Delay(io, step);
        }
    }
    return (BOOL)0;
}

BOOL qcomClkGdscSet(const QcomRegIo *io, UINT32 gdscrOff, BOOL enable,
                    UINT32 timeoutUs, UINT32 pollUs, UINT32 *outLast)
{
    if (!IoValid(io)) {
        if (outLast != 0) {
            *outLast = 0u;
        }
        return (BOOL)0;
    }
    UINT32 value = io->rd32(io->ctx, gdscrOff);
    if (enable) {
        value &= ~QCOM_CLK_GDSCR_SW_COLLAPSE;
    } else {
        value |= QCOM_CLK_GDSCR_SW_COLLAPSE;
    }
    io->wr32(io->ctx, gdscrOff, value);

    const UINT32 polls = PollCount(timeoutUs, pollUs);
    const UINT32 step = (pollUs == 0u) ? 1u : pollUs;
    for (UINT32 i = 0; i < polls; ++i) {
        value = io->rd32(io->ctx, gdscrOff);
        if (outLast != 0) {
            *outLast = value;
        }
        const BOOL powered = ((value & QCOM_CLK_GDSCR_PWR_ON) != 0u) ? (BOOL)1 : (BOOL)0;
        if (powered == enable) {
            return (BOOL)1;
        }
        if (i + 1u < polls) {
            Delay(io, step);
        }
    }
    return (BOOL)0;
}

const QcomSunClock *qcomSunClockFind(const CHAR8 *name)
{
    if (name == 0) {
        return 0;
    }
    for (UINT32 i = 0; i < QCOM_SUN_CLOCK_COUNT; ++i) {
        if (NamesEqual(kQcomSunClockTable[i].name, name)) {
            return &kQcomSunClockTable[i];
        }
    }
    return 0;
}

INT32 qcomSunClockEnable(const QcomRegIo *io, const QcomSunClock *clock,
                         UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io) || clock == 0) {
        return QCOM_ERR_ARG;
    }
    if (!clock->verified || clock->controller >= (UINT32)QCOM_CLK_CTRL_COUNT) {
        return QCOM_ERR_UNSUPPORTED;
    }
    switch (clock->kind) {
    case QCOM_SUN_CLK_KIND_VOTE:
        if (clock->voteBitMask == 0u) {
            return QCOM_ERR_ARG;
        }
        return qcomClkGccVoteSet(io, clock->offset, clock->voteBitMask, 0) ?
               QCOM_OK : QCOM_ERR_IO;
    case QCOM_SUN_CLK_KIND_BRANCH:
        return qcomClkEnableBranch(io, clock->offset, clock->hwcgOk, timeoutUs, pollUs, 0) ?
               QCOM_OK : QCOM_ERR_TIMEOUT;
    case QCOM_SUN_CLK_KIND_GDSC:
        return qcomClkGdscSet(io, clock->offset, (BOOL)1, timeoutUs, pollUs, 0) ?
               QCOM_OK : QCOM_ERR_TIMEOUT;
    default:
        return QCOM_ERR_UNSUPPORTED;
    }
}

} /* extern "C" */
