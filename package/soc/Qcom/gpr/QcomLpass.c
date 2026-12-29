/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomLpass.c — SoundWire master bring-up primitives. */
#include "types.h"
#include "QcomLpassRegs.h"

INT32 qcomSwrmReset(const QcomRegIo *io)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    io->wr32(io->ctx, QCOM_SWRM_COMP_SW_RESET, 0u);
    io->wr32(io->ctx, QCOM_SWRM_COMP_SW_RESET, 1u);
    io->wr32(io->ctx, QCOM_SWRM_COMP_SW_RESET, 0u);
    return QCOM_OK;
}

INT32 qcomSwrmEnable(const QcomRegIo *io, BOOL enable)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    UINT32 cfg = io->rd32(io->ctx, QCOM_SWRM_COMP_CFG);
    if (enable) {
        cfg |= QCOM_SWRM_COMP_CFG_ENABLE | QCOM_SWRM_COMP_CFG_IRQ_LEVEL;
    } else {
        cfg &= ~QCOM_SWRM_COMP_CFG_ENABLE;
    }
    io->wr32(io->ctx, QCOM_SWRM_COMP_CFG, cfg);
    return QCOM_OK;
}
