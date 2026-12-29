/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomUfsHc.cpp — SM8750 UFSHCI host-controller register layer. */
#include "types.h"
#include "QcomUfsHc.h"

namespace {

inline BOOL IoValid(const QcomRegIo *io)
{
    return qcomRegIoValid(io);
}

inline UINT32 Rd(const QcomRegIo *io, UINT32 off)
{
    return io->rd32(io->ctx, off);
}

inline VOID Wr(const QcomRegIo *io, UINT32 off, UINT32 value)
{
    io->wr32(io->ctx, off, value);
}

INT32 WaitFor(const QcomRegIo *io, UINT32 off, UINT32 mask, UINT32 want, UINT32 timeoutUs, UINT32 pollUs)
{
    if (pollUs == 0u) {
        pollUs = 1u;
    }
    UINT32 count = timeoutUs / pollUs + 1u;
    if (count > 1000000u) {
        count = 1000000u;
    }
    for (UINT32 i = 0; i < count; ++i) {
        if ((Rd(io, off) & mask) == want) {
            return QCOM_OK;
        }
        if (io->udelay != 0 && i + 1u < count) {
            io->udelay(io->ctx, pollUs);
        }
    }
    return QCOM_ERR_TIMEOUT;
}

} /* namespace */

extern "C" {

INT32 qcomUfsProbe(const QcomRegIo *io, QcomUfsInfo *out)
{
    if (!IoValid(io) || out == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); ++i) {
        zp[i] = 0u;
    }
    out->cap = Rd(io, QCOM_UFS_REG_CAP);
    out->ver = Rd(io, QCOM_UFS_REG_VER);
    out->major = (out->ver >> QCOM_UFS_VER_MAJOR_SHIFT) & 0xFFu;
    out->minor = out->ver & QCOM_UFS_VER_MINOR_MASK;
    out->nutrs = (out->cap & QCOM_UFS_CAP_NUTRS_MASK) + 1u;
    out->hcs = Rd(io, QCOM_UFS_REG_HCS);
    out->hce = Rd(io, QCOM_UFS_REG_HCE);
    for (UINT32 i = 0; i < 5u; ++i) {
        out->uec[i] = Rd(io, QCOM_UFS_REG_UECPA + 4u * i);
    }
    return QCOM_OK;
}

INT32 qcomUfsEnable(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    Wr(io, QCOM_UFS_REG_HCE, QCOM_UFS_HCE_ENABLE);
    const INT32 rc = WaitFor(io, QCOM_UFS_REG_HCS, QCOM_UFS_HCS_READY_MASK, QCOM_UFS_HCS_READY_MASK,
                             timeoutUs, pollUs);
    if (rc != QCOM_OK) {
        return rc;
    }
    return (Rd(io, QCOM_UFS_REG_HCE) & QCOM_UFS_HCE_ENABLE) != 0u ? QCOM_OK : QCOM_ERR_IO;
}

INT32 qcomUfsDisable(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    Wr(io, QCOM_UFS_REG_IE, 0u);
    Wr(io, QCOM_UFS_REG_HCE, 0u);
    return WaitFor(io, QCOM_UFS_REG_HCE, QCOM_UFS_HCE_ENABLE, 0u, timeoutUs, pollUs);
}

INT32 qcomUfsSetListBase(const QcomRegIo *io, UINT64 utrBasePa, UINT64 utmrBasePa)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    Wr(io, QCOM_UFS_REG_UTRLBA, (UINT32)(utrBasePa & 0xFFFFFFFFu));
    Wr(io, QCOM_UFS_REG_UTRLBAU, (UINT32)(utrBasePa >> 32));
    Wr(io, QCOM_UFS_REG_UTMRLBA, (UINT32)(utmrBasePa & 0xFFFFFFFFu));
    Wr(io, QCOM_UFS_REG_UTMRLBAU, (UINT32)(utmrBasePa >> 32));
    return QCOM_OK;
}

INT32 qcomUfsRingDoorbell(const QcomRegIo *io, UINT32 slotMask)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    Wr(io, QCOM_UFS_REG_UTRLDBR, slotMask);
    return QCOM_OK;
}

INT32 qcomUfsAckInterrupts(const QcomRegIo *io, UINT32 bits)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    Wr(io, QCOM_UFS_REG_IS, bits);
    return QCOM_OK;
}

INT32 qcomUfsUicCommand(const QcomRegIo *io, UINT32 opcode, UINT32 attribute, UINT32 selector,
                        UINT32 arg3, UINT32 timeoutUs, UINT32 pollUs, UINT32 *arg3Out)
{
    if (!IoValid(io)) {
        return QCOM_ERR_ARG;
    }
    INT32 rc = WaitFor(io, QCOM_UFS_REG_HCS, QCOM_UFS_HCS_UCRDY, QCOM_UFS_HCS_UCRDY, timeoutUs, pollUs);
    if (rc != QCOM_OK) {
        return rc;
    }
    Wr(io, QCOM_UFS_REG_IS, QCOM_UFS_IS_UCCS);
    Wr(io, QCOM_UFS_REG_UCMDARG1, (attribute & 0xFFFFu) | ((selector & 0xFFFFu) << 16));
    Wr(io, QCOM_UFS_REG_UCMDARG2, 0u);
    Wr(io, QCOM_UFS_REG_UCMDARG3, arg3);
    Wr(io, QCOM_UFS_REG_UICCMD, opcode);
    rc = WaitFor(io, QCOM_UFS_REG_IS, QCOM_UFS_IS_UCCS, QCOM_UFS_IS_UCCS, timeoutUs, pollUs);
    if (rc != QCOM_OK) {
        return rc;
    }
    const UINT32 result = Rd(io, QCOM_UFS_REG_UCMDARG2) & 0xFFu;
    if (arg3Out != 0) {
        *arg3Out = Rd(io, QCOM_UFS_REG_UCMDARG3);
    }
    Wr(io, QCOM_UFS_REG_IS, QCOM_UFS_IS_UCCS);
    return (result == 0u) ? QCOM_OK : QCOM_ERR_IO;
}

INT32 qcomUfsDmeGet(const QcomRegIo *io, UINT32 attribute, UINT32 selector,
                    UINT32 timeoutUs, UINT32 pollUs, UINT32 *outValue)
{
    if (outValue == 0) {
        return QCOM_ERR_ARG;
    }
    return qcomUfsUicCommand(io, QCOM_UFS_UIC_DME_GET, attribute, selector, 0u,
                             timeoutUs == 0u ? QCOM_UFS_TIMEOUT_UIC_US : timeoutUs, pollUs, outValue);
}

INT32 qcomUfsDmeSet(const QcomRegIo *io, UINT32 attribute, UINT32 selector, UINT32 value,
                    UINT32 timeoutUs, UINT32 pollUs)
{
    return qcomUfsUicCommand(io, QCOM_UFS_UIC_DME_SET, attribute, selector, value,
                             timeoutUs == 0u ? QCOM_UFS_TIMEOUT_UIC_US : timeoutUs, pollUs, 0);
}

INT32 qcomUfsLinkStartup(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    return qcomUfsUicCommand(io, QCOM_UFS_UIC_DME_LINK_STARTUP, 0u, 0u, 0u, timeoutUs, pollUs, 0);
}

INT32 qcomUfsHibern8Exit(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs)
{
    return qcomUfsUicCommand(io, QCOM_UFS_UIC_DME_HIBERN8_EXIT, 0u, 0u, 0u, timeoutUs, pollUs, 0);
}

} /* extern "C" */
