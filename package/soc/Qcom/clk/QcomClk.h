/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomClk.h — SM8750 clock primitives: GCC/DISPCC/GPUCC/VIDEOCC branch votes, branch
 * enable with halt polling, and GDSC power-up/down.
 *
 * Scope (deliberately narrow, matching what bring-up needs before any OS clock framework):
 *   qcomClkGccVoteSet()    rd | bits -> wr -> readback on a shared, SET-ONLY vote register.
 *   qcomClkEnableBranch()   write CLK_ENABLE, then poll until the branch is running
 *                           (CLK_OFF clear, NOC FSM ON, or a hardware-gated acknowledge).
 *   qcomClkGdscSet()        SW_COLLAPSE + PWR_ON only.
 *
 * Red lines:
 *   - no interface clears a vote bit: vote registers are shared by every driver whose
 *     branch they gate, so an AND-clear would switch off a neighbour's clock;
 *   - branch/GDSC writes happen only for callers that were handed the authority to do so
 *     (display and camera branches must never be collapsed from a peripheral probe);
 *   - every function is pure over caller-supplied QcomRegIo callbacks; no mapping, no lock.
 */
#pragma once
#ifndef QCOM_CLK_H
#define QCOM_CLK_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "SunClkTable.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_CLK_CBCR_ENABLE         ((UINT32)1u << 0)
#define QCOM_CLK_CBCR_HWCG_ACK       ((UINT32)1u << 1)
#define QCOM_CLK_CBCR_CLK_OFF        ((UINT32)1u << 31)
#define QCOM_CLK_CBCR_NOC_FSM_MASK   ((UINT32)0x70000000u)
#define QCOM_CLK_CBCR_NOC_FSM_ON     ((UINT32)0x20000000u)

#define QCOM_CLK_GDSCR_SW_COLLAPSE   ((UINT32)1u << 0)
#define QCOM_CLK_GDSCR_PWR_ON        ((UINT32)1u << 31)

/* OR `bits` into the vote register at `voteRegOff` (relative to the bound controller).
 * `bits == 0` is refused. After the store the register is read back; TRUE only when every
 * requested bit is visible. `outReadback` (optional) receives the post-write value. */
BOOL qcomClkGccVoteSet(const QcomRegIo *io, UINT32 voteRegOff, UINT32 bits, UINT32 *outReadback);

/* True when a branch CBCR word reports the branch running. A hardware-gated branch may
 * report CLK_OFF while it is idle; with hwcgOk (or the HWCG ack bit) that still counts as
 * running. Also recognises NOC FSM status 0x2 in bits 30:28. */
BOOL qcomClkBranchRunning(UINT32 cbcrValue, BOOL hwcgOk);

/* Enables the branch at `cbcrOff` and polls for running within `timeoutUs` (pollUs between
 * reads). `hwcgOk` as above. `outLast` (optional) gets the last CBCR value read. */
BOOL qcomClkEnableBranch(const QcomRegIo *io, UINT32 cbcrOff, BOOL hwcgOk,
                         UINT32 timeoutUs, UINT32 pollUs, UINT32 *outLast);

/* Powers a GDSC up (enable TRUE: clear SW_COLLAPSE, wait PWR_ON) or down (set SW_COLLAPSE,
 * wait PWR_ON clear). Only SW_COLLAPSE bit 0 is ever written; no clamp/retain/hw-control. */
BOOL qcomClkGdscSet(const QcomRegIo *io, UINT32 gdscrOff, BOOL enable,
                    UINT32 timeoutUs, UINT32 pollUs, UINT32 *outLast);

/* Applies a table entry: VOTE -> qcomClkGccVoteSet, BRANCH -> qcomClkEnableBranch,
 * GDSC -> qcomClkGdscSet (enable = TRUE). Table offsets are relative to the controller
 * base, so the caller binds QcomRegIo to that controller. A placeholder entry
 * (verified == FALSE) is refused with QCOM_ERR_UNSUPPORTED and writes nothing. */
INT32 qcomSunClockEnable(const QcomRegIo *io, const QcomSunClock *clock,
                         UINT32 timeoutUs, UINT32 pollUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_CLK_H */
