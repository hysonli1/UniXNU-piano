/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomPcieRc.cpp — SM8750 PCIe0 root complex register sequences. */
#include "types.h"
#include "QcomPcieRc.h"

namespace {

inline BOOL IoValid(const QcomPcieIo *io)
{
    return (io != 0 && io->rd32 != 0 && io->wr32 != 0) ? (BOOL)1 : (BOOL)0;
}

inline UINT32 Rd(const QcomPcieIo *io, UINT32 win, UINT32 off)
{
    return io->rd32(io->ctx, win, off);
}

inline VOID Wr(const QcomPcieIo *io, UINT32 win, UINT32 off, UINT32 value)
{
    io->wr32(io->ctx, win, off, value);
}

INT32 WaitFor(const QcomPcieIo *io, UINT32 win, UINT32 off, UINT32 mask, UINT32 want,
              UINT32 timeoutUs, UINT32 pollUs, UINT32 *outLast)
{
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    UINT32 v = 0;
    for (UINT32 i = 0; i < count; ++i) {
        v = Rd(io, win, off);
        if ((v & mask) == want) {
            if (outLast != 0) {
                *outLast = v;
            }
            return QCOM_OK;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    if (outLast != 0) {
        *outLast = v;
    }
    return QCOM_ERR_TIMEOUT;
}

} /* namespace */

extern "C" {

INT32 qcomPcieProbe(const QcomPcieIo *io, QcomPcieInfo *out)
{
    if (!IoValid(io) || out == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); ++i) {
        zp[i] = 0u;
    }
    out->deviceType = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_DEVICE_TYPE);
    out->dbiId = Rd(io, QCOM_PCIE_WIN_DBI, QCOM_PCIE_DBI_ID);
    out->ltssm = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_LTSSM);
    out->portDebug0 = Rd(io, QCOM_PCIE_WIN_DBI, QCOM_PCIE_DBI_PORT_DEBUG0);
    out->portDebug1 = Rd(io, QCOM_PCIE_WIN_DBI, QCOM_PCIE_DBI_PORT_DEBUG1);
    out->pcsStatus1 = Rd(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_STATUS1);
    out->linkUp = (((out->ltssm & QCOM_PCIE_PARF_LTSSM_MASK) == QCOM_PCIE_PARF_LTSSM_L0) ||
                   ((out->portDebug1 & QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP) != 0u)) ? (BOOL)1 : (BOOL)0;
    return ((out->deviceType & 0xFFFFu) == QCOM_PCIE_PARF_DEVICE_TYPE_RC) ? QCOM_OK : QCOM_ERR_UNSUPPORTED;
}

INT32 qcomPciePhyInit(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    /* Release PCS soft reset, program power-down = 3 (powered) and start = 3. */
    UINT32 v = Rd(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_SW_RESET);
    Wr(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_SW_RESET, v & ~1u);
    Wr(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_POWER_DOWN, 3u);
    Wr(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_START, 3u);
    /* PHYSTATUS (bit6 of PCS_STATUS1) is set while the PHY is not ready. */
    return WaitFor(io, QCOM_PCIE_WIN_PHY, QCOM_PCIE_PHY_PCS_STATUS1,
                   QCOM_PCIE_PHY_PCS_PHYSTATUS, 0u, timeoutUs, pollUs, 0);
}

INT32 qcomPcieWaitLink(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs, QcomPcieInfo *out)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    const UINT32 ltssm = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_LTSSM);
    Wr(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_LTSSM, ltssm | QCOM_PCIE_PARF_LTSSM_ENABLE);
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    for (UINT32 i = 0; i < count; ++i) {
        const UINT32 state = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_LTSSM);
        const UINT32 debug1 = Rd(io, QCOM_PCIE_WIN_DBI, QCOM_PCIE_DBI_PORT_DEBUG1);
        if (out != 0) {
            out->ltssm = state;
            out->portDebug1 = debug1;
            out->linkUp = (((state & QCOM_PCIE_PARF_LTSSM_MASK) == QCOM_PCIE_PARF_LTSSM_L0) ||
                           ((debug1 & QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP) != 0u)) ? (BOOL)1 : (BOOL)0;
        }
        if ((state & QCOM_PCIE_PARF_LTSSM_MASK) == QCOM_PCIE_PARF_LTSSM_L0 ||
            (debug1 & QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP) != 0u) {
            return QCOM_OK;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return QCOM_ERR_TIMEOUT;
}

INT32 qcomPcieIatuProgram(const QcomPcieIo *io, UINT32 index, UINT32 type,
                          UINT64 cpuBase, UINT32 cpuSize, UINT64 pciTarget)
{
    if (!IoValid(io) || index >= QCOM_PCIE_ATU_MAX_REGIONS || cpuSize == 0u) {
        return QCOM_ERR_ARG;
    }
    if ((type & ~0x1Fu) != 0u) {
        return QCOM_ERR_ARG;
    }
    const UINT64 limit = cpuBase + (UINT64)cpuSize - 1u;
    if (limit < cpuBase) {
        return QCOM_ERR_RANGE;
    }
    const UINT32 base = index * QCOM_PCIE_ATU_REGION_STRIDE;
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_CTRL2, 0u);
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_CTRL1, type);
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_BASE_LO, (UINT32)(cpuBase & 0xFFFFFFFFu));
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_BASE_HI, (UINT32)(cpuBase >> 32));
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_LIMIT, (UINT32)(limit & 0xFFFFFFFFu));
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_TARGET_LO, (UINT32)(pciTarget & 0xFFFFFFFFu));
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_TARGET_HI, (UINT32)(pciTarget >> 32));
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_UPPER_LIMIT, 0u);
    Wr(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_CTRL2, QCOM_PCIE_ATU_CTRL2_ENABLE);
    return (Rd(io, QCOM_PCIE_WIN_ATU, base + QCOM_PCIE_ATU_CTRL2) & QCOM_PCIE_ATU_CTRL2_ENABLE) != 0u ?
           QCOM_OK : QCOM_ERR_IO;
}

INT32 qcomPcieBdfSidBypass(const QcomPcieIo *io, BOOL bypass)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    UINT32 v = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_BDF_TO_SID_CFG);
    if (bypass) {
        v |= QCOM_PCIE_PARF_BDF_TO_SID_BYPASS;
    } else {
        v &= ~QCOM_PCIE_PARF_BDF_TO_SID_BYPASS;
    }
    Wr(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_BDF_TO_SID_CFG, v);
    v = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_BDF_TO_SID_CFG);
    return (((v & QCOM_PCIE_PARF_BDF_TO_SID_BYPASS) != 0u) == (bypass != (BOOL)0)) ? QCOM_OK : QCOM_ERR_IO;
}

UINT32 qcomPcieBdfSidHash(UINT16 requesterId)
{
    const UINT8 bytes[2] = {(UINT8)(requesterId >> 8), (UINT8)(requesterId & 0xFFu)};
    UINT8 crc = 0u;
    for (UINT32 i = 0; i < 2u; ++i) {
        crc ^= bytes[i];
        for (UINT32 bit = 0; bit < 8u; ++bit) {
            crc = ((crc & 0x80u) != 0u) ? (UINT8)(((UINT32)crc << 1) ^ 0x07u) : (UINT8)((UINT32)crc << 1);
        }
    }
    return (UINT32)crc;
}

INT32 qcomPciePmeTurnOff(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    const UINT32 ctrl = Rd(io, QCOM_PCIE_WIN_ELBI, QCOM_PCIE_ELBI_SYS_CTRL_OFF);
    Wr(io, QCOM_PCIE_WIN_ELBI, QCOM_PCIE_ELBI_SYS_CTRL_OFF, ctrl | QCOM_PCIE_ELBI_PME_TURN_OFF);
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    for (UINT32 i = 0; i < count; ++i) {
        const UINT32 state = Rd(io, QCOM_PCIE_WIN_PARF, QCOM_PCIE_PARF_LTSSM) & QCOM_PCIE_PARF_LTSSM_MASK;
        if (state == 0x15u || state <= 0x06u) {
            return QCOM_OK;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return QCOM_ERR_TIMEOUT;
}

} /* extern "C" */
