/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomDpuScanout.cpp — DPU scanout snapshot / flip. */
#include "types.h"
#include "QcomDpuScanout.h"

namespace {

inline BOOL IoValid(const QcomRegIo *io)
{
    return qcomRegIoValid(io);
}

inline BOOL CtlValid(UINT32 ctlIndex)
{
    return (ctlIndex < QCOM_DPU_CTL_COUNT) ? (BOOL)1 : (BOOL)0;
}

inline UINT32 CtlOffset(UINT32 ctlIndex, UINT32 reg)
{
    return QCOM_DPU_CTL_BASE + ctlIndex * QCOM_DPU_CTL_STRIDE + reg;
}

inline UINT32 IntfOffset(UINT32 intfIndex, UINT32 reg)
{
    return QCOM_DPU_INTF_BASE + intfIndex * QCOM_DPU_INTF_STRIDE + reg;
}

INT32 ReadFrameCount(const QcomRegIo *io, UINT32 intfIndex, UINT32 *out)
{
    if (!IoValid(io) || out == 0 || intfIndex >= QCOM_DPU_INTF_COUNT) {
        return QCOM_ERR_ARG;
    }
    *out = io->rd32(io->ctx, IntfOffset(intfIndex, QCOM_DPU_INTF_FRAME_COUNT));
    return QCOM_OK;
}

} /* namespace */

extern "C" {

INT32 qcomDpuProbeSnapshot(const QcomRegIo *io, UINT32 ctlIndex, QcomDpuSnapshot *out)
{
    if (!IoValid(io) || out == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); ++i) {
        zp[i] = 0u;
    }
    if (!CtlValid(ctlIndex)) {
        return QCOM_ERR_ARG;
    }
    const UINT32 vigBase[2] = {QCOM_DPU_VIG0_OFF, QCOM_DPU_VIG1_OFF};
    for (UINT32 i = 0; i < 2u; ++i) {
        out->vigSz[i] = io->rd32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC_SIZE);
        out->vigXy[i] = io->rd32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC_XY);
        out->vigAddr[i] = io->rd32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC0_ADDR);
        out->vigStride[i] = io->rd32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC_YSTRIDE0);
        out->intfEn[i] = io->rd32(io->ctx, IntfOffset(i + 1u, QCOM_DPU_INTF_EN));
        out->intfStatus[i] = io->rd32(io->ctx, IntfOffset(i + 1u, QCOM_DPU_INTF_STATUS));
        out->intfFrameCount[i] = io->rd32(io->ctx, IntfOffset(i + 1u, QCOM_DPU_INTF_FRAME_COUNT));
    }
    out->ctlFlush = io->rd32(io->ctx, CtlOffset(ctlIndex, QCOM_DPU_CTL_FLUSH));
    out->ctlIntfMaster = io->rd32(io->ctx, CtlOffset(ctlIndex, QCOM_DPU_CTL_INTF_MASTER));

    const UINT32 width = out->vigSz[0] & QCOM_DPU_SSPP_SIZE_WIDTH_MASK;
    out->halfLineBytes = width * QCOM_DPU_PIXEL_BYTES;
    const UINT32 vig1SrcX = (out->vigXy[1] >> QCOM_DPU_SSPP_XY_X_SHIFT) & 0xFFFFu;
    if ((out->vigAddr[1] == out->vigAddr[0] + out->halfLineBytes && vig1SrcX == 0u) ||
        (out->vigAddr[1] == out->vigAddr[0] && vig1SrcX != 0u)) {
        out->splitPipe = (BOOL)1;
        out->vigAddrOff[0] = 0u;
        out->vigAddrOff[1] = out->halfLineBytes;
    } else {
        out->splitPipe = (BOOL)0;
        out->vigAddrOff[0] = 0u;
        out->vigAddrOff[1] = 0u;
    }
    out->valid = (BOOL)1;
    return QCOM_OK;
}

INT32 qcomDpuFlipDualVig(const QcomRegIo *io, UINT32 ctlIndex, UINT32 iova,
                         UINT32 strideBytes, const UINT32 vigAddrOff[2], UINT32 intfFlushMask)
{
    if (!IoValid(io) || vigAddrOff == 0 || !CtlValid(ctlIndex) || intfFlushMask == 0u) {
        return QCOM_ERR_ARG;
    }
    UINT32 addr[2];
    for (UINT32 i = 0; i < 2u; ++i) {
        const UINT64 sum = (UINT64)iova + (UINT64)vigAddrOff[i];
        if (sum > 0xFFFFFFFFULL) {
            return QCOM_ERR_RANGE;
        }
        addr[i] = (UINT32)sum;
    }
    const UINT32 vigBase[2] = {QCOM_DPU_VIG0_OFF, QCOM_DPU_VIG1_OFF};
    for (UINT32 i = 0; i < 2u; ++i) {
        io->wr32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC0_ADDR, addr[i]);
        io->wr32(io->ctx, vigBase[i] + QCOM_DPU_SSPP_SRC_YSTRIDE0, strideBytes & QCOM_DPU_SSPP_YSTRIDE_MASK);
    }
    io->wr32(io->ctx, CtlOffset(ctlIndex, QCOM_DPU_CTL_INTF_FLUSH), intfFlushMask);
    io->wr32(io->ctx, CtlOffset(ctlIndex, QCOM_DPU_CTL_FLUSH),
             QCOM_DPU_CTL_FLUSH_INTF | QCOM_DPU_CTL_FLUSH_VIG0_VIG1);
    return QCOM_OK;
}

INT32 qcomDpuReadFrameCount(const QcomRegIo *io, UINT32 intfIndex, UINT32 *outFrameCount)
{
    return ReadFrameCount(io, intfIndex, outFrameCount);
}

INT32 qcomDpuReadCtlFlush(const QcomRegIo *io, UINT32 ctlIndex, UINT32 *outFlush)
{
    if (!IoValid(io) || outFlush == 0 || !CtlValid(ctlIndex)) {
        return QCOM_ERR_ARG;
    }
    *outFlush = io->rd32(io->ctx, CtlOffset(ctlIndex, QCOM_DPU_CTL_FLUSH));
    return QCOM_OK;
}

INT32 qcomDpuReadVig0Addr(const QcomRegIo *io, UINT32 *outIova)
{
    if (!IoValid(io) || outIova == 0) {
        return QCOM_ERR_ARG;
    }
    *outIova = io->rd32(io->ctx, QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC0_ADDR);
    return QCOM_OK;
}

} /* extern "C" */
