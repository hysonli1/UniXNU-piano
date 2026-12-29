/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomIpcc.c — SM8750 IPCC doorbell primitives. */
#include "types.h"
#include "QcomIpcc.h"

INT32 qcomIpccInit(const QcomRegIo *io)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    UINT32 cfg = io->rd32(io->ctx, QCOM_IPCC_REG_CFG);
    cfg &= ~QCOM_IPCC_CFG_CLEAR_ON_READ;
    io->wr32(io->ctx, QCOM_IPCC_REG_CFG, cfg);
    if ((io->rd32(io->ctx, QCOM_IPCC_REG_CFG) & QCOM_IPCC_CFG_CLEAR_ON_READ) != 0u) {
        return QCOM_ERR_IO;
    }
    return QCOM_OK;
}

INT32 qcomIpccEnable(const QcomRegIo *io, UINT32 client, UINT32 signal)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    io->wr32(io->ctx, QCOM_IPCC_REG_RECV_ENABLE, qcomIpccDoorbellId(client, signal));
    return QCOM_OK;
}

INT32 qcomIpccDisable(const QcomRegIo *io, UINT32 client, UINT32 signal)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    io->wr32(io->ctx, QCOM_IPCC_REG_RECV_DISABLE, qcomIpccDoorbellId(client, signal));
    return QCOM_OK;
}

INT32 qcomIpccSend(const QcomRegIo *io, UINT32 client, UINT32 signal)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    io->wr32(io->ctx, QCOM_IPCC_REG_SEND, qcomIpccDoorbellId(client, signal));
    return QCOM_OK;
}

INT32 qcomIpccReceive(const QcomRegIo *io, UINT32 *outId)
{
    if (!qcomRegIoValid(io) || outId == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 id = io->rd32(io->ctx, QCOM_IPCC_REG_RECV_ID);
    *outId = id;
    return (id == QCOM_IPCC_RECV_NONE) ? 0 : 1;
}

INT32 qcomIpccClear(const QcomRegIo *io, UINT32 id)
{
    if (!qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    io->wr32(io->ctx, QCOM_IPCC_REG_RECV_CLEAR, id);
    return QCOM_OK;
}

INT32 qcomIpccDrain(const QcomRegIo *io, UINT32 *ids, UINT32 max, UINT32 *outCount)
{
    if (!qcomRegIoValid(io) || ids == 0 || outCount == 0) {
        return QCOM_ERR_ARG;
    }
    *outCount = 0u;
    while (*outCount < max) {
        UINT32 id = QCOM_IPCC_RECV_NONE;
        const INT32 r = qcomIpccReceive(io, &id);
        if (r < 0) {
            return r;
        }
        if (r == 0) {
            break;
        }
        ids[*outCount] = id;
        (*outCount)++;
        io->wr32(io->ctx, QCOM_IPCC_REG_RECV_CLEAR, id);
    }
    return (INT32)*outCount;
}
