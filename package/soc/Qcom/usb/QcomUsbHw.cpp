/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomUsbHw.cpp — SM8750 USB0 DWC3 / M31 eUSB2 / QMP combo PHY / GCC glue. */
#include "types.h"
#include "QcomUsbHw.h"

namespace {

typedef struct QcomUsbM31Step {
    UINT32 offset;
    UINT32 value;
    UINT32 delayUs;
    BOOL   isDelay;
} QcomUsbM31Step;

const QcomUsbM31Step kM31Init[] = {
    {0x94u, 2u, 0u, (BOOL)0}, {0x50u, 2u, 0u, (BOOL)0}, {0u, 0u, 10u, (BOOL)1},
    {0x154u, 1u, 0u, (BOOL)0}, {0xB8u, 1u, 0u, (BOOL)0}, {0x54u, 0x69u, 0u, (BOOL)0},
    {0x16Cu, 0u, 0u, (BOOL)0}, {0x17Cu, 7u, 0u, (BOOL)0}, {0x168u, 0u, 0u, (BOOL)0},
    {0x15Cu, 0u, 0u, (BOOL)0}, {0x64u, 0xFu, 0u, (BOOL)0}, {0x64u, 0xFu, 0u, (BOOL)0},
    {0x3Cu, 1u, 0u, (BOOL)0}, {0x54u, 0x6Bu, 0u, (BOOL)0}, {0x54u, 0x6Bu, 0u, (BOOL)0},
    {0x50u, 0u, 0u, (BOOL)0}, {0x64u, 7u, 0u, (BOOL)0}, {0x94u, 0u, 0u, (BOOL)0},
    {0u, 0u, 20u, (BOOL)1},
};

inline BOOL IoValid(const QcomRegIo *io)
{
    return qcomRegIoValid(io);
}

INT32 Poll(const QcomRegIo *io, UINT32 off, UINT32 mask, UINT32 want, UINT32 timeoutUs, UINT32 pollUs)
{
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    for (UINT32 i = 0; i < count; ++i) {
        if ((io->rd32(io->ctx, off) & mask) == want) {
            return QCOM_OK;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return QCOM_ERR_TIMEOUT;
}

INT32 RmwVerify(const QcomRegIo *io, UINT32 off, UINT32 clearMask, UINT32 setMask)
{
    UINT32 v = io->rd32(io->ctx, off);
    v = (v & ~clearMask) | setMask;
    io->wr32(io->ctx, off, v);
    const UINT32 now = io->rd32(io->ctx, off);
    return ((now & setMask) == setMask) ? QCOM_OK : QCOM_ERR_IO;
}

} /* namespace */

extern "C" {

INT32 qcomUsbDwc3Probe(const QcomRegIo *io, UINT32 *outId, BOOL *outKnown)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    const UINT32 id = io->rd32(io->ctx, QCOM_USB_DWC3_GSNPSID);
    if (outId != 0) {
        *outId = id;
    }
    if (outKnown != 0) {
        *outKnown = (((id & 0xFFFFu) == QCOM_SOC_USB0_DWC3_CORE_ID) ||
                     (id == QCOM_SOC_USB0_DWC3_CORE_ID)) ? (BOOL)1 : (BOOL)0;
    }
    return QCOM_OK;
}

INT32 qcomUsbDwc3Init(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    UINT32 id = 0;
    BOOL known = (BOOL)0;
    INT32 rc = qcomUsbDwc3Probe(io, &id, &known);
    if (rc != QCOM_OK) {
        return rc;
    }
    /* Core soft reset: set CORESOFTRESET (the bit self-clears, so do not verify it set),
     * then wait for it to read back clear. */
    {
        const UINT32 gctl = io->rd32(io->ctx, QCOM_USB_DWC3_GCTL);
        io->wr32(io->ctx, QCOM_USB_DWC3_GCTL, gctl | QCOM_USB_DWC3_GCTL_CORESOFTRESET);
        rc = Poll(io, QCOM_USB_DWC3_GCTL, QCOM_USB_DWC3_GCTL_CORESOFTRESET, 0u, timeoutUs, pollUs);
    }
    if (rc != QCOM_OK) {
        return rc;
    }
    /* QSCRATCH: clear the UTMI mux clear bit before selecting the UTMI/PIPE clock path. */
    rc = RmwVerify(io, QCOM_USB_QSCRATCH_GENERAL_CFG, QCOM_USB_QS_GCFG_UTMI_MUX_CLEAR,
                   QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_SEL | QCOM_USB_QS_GCFG_PIPE3_PHYSTATUS_SW);
    if (rc == QCOM_OK) {
        const UINT32 now = io->rd32(io->ctx, QCOM_USB_QSCRATCH_GENERAL_CFG);
        if ((now & QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_DIS) != 0u) {
            io->wr32(io->ctx, QCOM_USB_QSCRATCH_GENERAL_CFG, now & ~QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_DIS);
        }
    }
    return rc;
}

INT32 qcomUsbM31Init(const QcomRegIo *io)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    for (UINT32 i = 0; i < (UINT32)ARRAY_SIZE(kM31Init); ++i) {
        const QcomUsbM31Step *s = &kM31Init[i];
        if (s->isDelay) {
            if (io->udelay != 0) {
                io->udelay(io->ctx, s->delayUs);
            }
        } else {
            io->wr32(io->ctx, s->offset, s->value);
        }
    }
    return QCOM_OK;
}

INT32 qcomUsbQmpComboInit(const QcomRegIo *io, BOOL fourLane, BOOL reverse,
                          UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    /* Common init (Linux qmp_combo_com_init order): power-down bit, reset override, typec
     * select, mode, release resets, drop SWI/SW reset, start PCS. */
    INT32 rc = RmwVerify(io, QCOM_USB_QMP_COM_POWER_DOWN, 0u, 1u);
    if (rc == QCOM_OK) {
        rc = RmwVerify(io, QCOM_USB_QMP_COM_RESET_OVERRIDE, 0u, 0x3Fu);
    }
    if (rc == QCOM_OK) {
        io->wr32(io->ctx, QCOM_USB_QMP_COM_TYPEC, 2u | (reverse ? 1u : 0u));
        io->wr32(io->ctx, QCOM_USB_QMP_COM_MODE,
                 fourLane ? QCOM_USB_QMP_MODE_DP : (QCOM_USB_QMP_MODE_DP | QCOM_USB_QMP_MODE_USB3));
        /* Release the DP (USB3 too unless fourLane) resets: DP bits 1:0, USB3 bits 3:2. */
        rc = RmwVerify(io, QCOM_USB_QMP_COM_RESET_OVERRIDE,
                       fourLane ? 0x03u : 0x0Fu, 0u);
    }
    if (rc == QCOM_OK) {
        rc = RmwVerify(io, QCOM_USB_QMP_COM_SWI, 0x03u, 0u);
    }
    if (rc == QCOM_OK) {
        rc = RmwVerify(io, QCOM_USB_QMP_COM_SW_RESET, 0x01u, 0u);
    }
    if (rc == QCOM_OK) {
        rc = RmwVerify(io, QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_POWER_DOWN, 0u, 1u);
    }
    if (rc == QCOM_OK) {
        io->wr32(io->ctx, QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_START, 3u);
    }
    if (rc == QCOM_OK) {
        rc = Poll(io, QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_STATUS1,
                  QCOM_USB_QMP_PCS_PHYSTATUS, 0u, timeoutUs, pollUs);
    }
    return rc;
}

INT32 qcomUsbPhyClockInit(const QcomRegIo *gcc, const QcomRegIo *tcsr,
                          UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(gcc) || !IoValid(tcsr)) {
        return QCOM_ERR_ARG;
    }
    /* Enable both TCSR clock references (USB2 ref, USB3 ref). */
    UINT32 v = tcsr->rd32(tcsr->ctx, QCOM_USB_TCSR_USB2_CLKREF);
    tcsr->wr32(tcsr->ctx, QCOM_USB_TCSR_USB2_CLKREF, v | 1u);
    v = tcsr->rd32(tcsr->ctx, QCOM_USB_TCSR_USB3_CLKREF);
    tcsr->wr32(tcsr->ctx, QCOM_USB_TCSR_USB3_CLKREF, v | 1u);

    INT32 rc = qcomClkGdscSet(gcc, QCOM_USB_GCC_PHY_GDSC, (BOOL)1, timeoutUs, pollUs, 0) ?
               QCOM_OK : QCOM_ERR_TIMEOUT;
    static const UINT32 kClocks[] = {
        QCOM_USB_GCC_MASTER_CLK, QCOM_USB_GCC_SLEEP_CLK, QCOM_USB_GCC_MOCK_UTMI_CLK,
        QCOM_USB_GCC_PHY_AUX_CLK, QCOM_USB_GCC_PHY_COM_AUX_CLK, QCOM_USB_GCC_PHY_PIPE_CLK,
        QCOM_USB_GCC_CFG_NOC_AXI, QCOM_USB_GCC_AGGRE_AXI,
    };
    for (UINT32 i = 0; rc == QCOM_OK && i < (UINT32)ARRAY_SIZE(kClocks); ++i) {
        if (!qcomClkEnableBranch(gcc, kClocks[i], (BOOL)1, timeoutUs, pollUs, 0)) {
            rc = QCOM_ERR_TIMEOUT;
        }
    }
    return rc;
}

} /* extern "C" */
