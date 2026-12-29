/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomDpuScanout.h — SM8750 DPU scanout snapshot and bonded Dual-DSI flip handoff.
 *
 * Reads the bootloader-left scanout state (VIG0/VIG1 SRC_SIZE/SRC_XY/SRC0_ADDR/SRC_YSTRIDE0,
 * CTL0 FLUSH/INTF_MASTER, INTF1/INTF2 enable/status/frame count) and performs the atomic
 * two-pipe flip: both VIG address/stride writes, then CTL_INTF_FLUSH naming INTF1/INTF2,
 * then CTL_FLUSH = INTF flush | VIG0 | VIG1. All registers come from QcomDpuRegs.h and are
 * addressed through caller-bound QcomRegIo callbacks (the MDP window).
 */
#pragma once
#ifndef QCOM_DPU_SCANOUT_H
#define QCOM_DPU_SCANOUT_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "QcomDpuRegs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct QcomDpuSnapshot {
    UINT32 vigSz[2];
    UINT32 vigXy[2];
    UINT32 vigAddr[2];
    UINT32 vigStride[2];
    UINT32 ctlFlush;
    UINT32 ctlIntfMaster;
    UINT32 intfEn[2];
    UINT32 intfStatus[2];
    UINT32 intfFrameCount[2];
    UINT32 halfLineBytes;   /* resolved half-line offset of the bonded pair */
    UINT32 vigAddrOff[2];   /* {0, halfLineBytes} for a dual-pipe panel, else {0,0} */
    BOOL   splitPipe;       /* VIG1 carries the right half of VIG0's surface */
    BOOL   valid;
} QcomDpuSnapshot;

/* Probes CTL `ctlIndex` (0..5), VIG0/VIG1 and INTF1/INTF2. */
INT32 qcomDpuProbeSnapshot(const QcomRegIo *io, UINT32 ctlIndex, QcomDpuSnapshot *out);

/* Atomic two-pipe flip. `intfFlushMask` names the INTFs in CTL_INTF_FLUSH (0x06 for the
 * bonded DSI0+DSI1 pair). Writes VIG0/VIG1 SRC0_ADDR = iova + vigAddrOff[i] and
 * SRC_YSTRIDE0 for both, CTL_INTF_FLUSH = mask, then CTL_FLUSH = INTF | VIG0 | VIG1.
 * Refuses NULL offsets, ctlIndex out of range, or 32-bit address wrap. */
INT32 qcomDpuFlipDualVig(const QcomRegIo *io, UINT32 ctlIndex, UINT32 iova,
                         UINT32 strideBytes, const UINT32 vigAddrOff[2], UINT32 intfFlushMask);

INT32 qcomDpuReadFrameCount(const QcomRegIo *io, UINT32 intfIndex, UINT32 *outFrameCount);
INT32 qcomDpuReadCtlFlush(const QcomRegIo *io, UINT32 ctlIndex, UINT32 *outFlush);
INT32 qcomDpuReadVig0Addr(const QcomRegIo *io, UINT32 *outIova);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_DPU_SCANOUT_H */
