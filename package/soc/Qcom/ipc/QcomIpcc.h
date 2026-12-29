/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomIpcc.h — SM8750 IPCC (inter-processor doorbell controller), base 0x00406000.
 *
 * Firmware-verified: mailbox@406000, GIC SPI 229 (INTID 261), one 4 KiB window. Register
 * layout (Linux drivers/mailbox/qcom-ipcc.c, SM8750):
 *   +0x08 CFG, +0x0C SEND, +0x10 RECV_ID, +0x14 RECV_ENABLE, +0x18 RECV_DISABLE, +0x1C RECV_CLEAR
 * A doorbell id is (client << 16) | signal. Reading RECV_ID returns 0xFFFFFFFF when empty.
 * RECV_ID is read-clear only when CFG bit 0 is set; firmware bring-up clears that bit so
 * clears are explicit via RECV_CLEAR.
 *
 * Known clients/signals used by this SoC layer: AOP client 0, LPASS client 3; GLINK QMP
 * signal 0, SMP2P signal 2 (board protocols pass their own ids to the same primitives).
 */
#pragma once
#ifndef QCOM_IPCC_H
#define QCOM_IPCC_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_IPCC_REG_CFG            0x0008u
#define QCOM_IPCC_REG_SEND           0x000Cu
#define QCOM_IPCC_REG_RECV_ID        0x0010u
#define QCOM_IPCC_REG_RECV_ENABLE    0x0014u
#define QCOM_IPCC_REG_RECV_DISABLE   0x0018u
#define QCOM_IPCC_REG_RECV_CLEAR     0x001Cu
#define QCOM_IPCC_CFG_CLEAR_ON_READ  ((UINT32)1u << 0)
#define QCOM_IPCC_RECV_NONE          0xFFFFFFFFu

#define QCOM_IPCC_CLIENT_AOP         0u
#define QCOM_IPCC_CLIENT_LPASS       3u
#define QCOM_IPCC_SIGNAL_GLINK_QMP   0u
#define QCOM_IPCC_SIGNAL_SMP2P       2u

static inline UINT32 qcomIpccDoorbellId(UINT32 client, UINT32 signal)
{
    return (client << 16) | (signal & 0xFFFFu);
}

/* Clears CFG.CLEAR_ON_READ (explicit clears) and verifies the readback. */
INT32 qcomIpccInit(const QcomRegIo *io);
INT32 qcomIpccEnable(const QcomRegIo *io, UINT32 client, UINT32 signal);
INT32 qcomIpccDisable(const QcomRegIo *io, UINT32 client, UINT32 signal);
INT32 qcomIpccSend(const QcomRegIo *io, UINT32 client, UINT32 signal);

/* 1 when a doorbell id was returned in *outId, 0 when RECV_ID was empty, <0 on error. */
INT32 qcomIpccReceive(const QcomRegIo *io, UINT32 *outId);
INT32 qcomIpccClear(const QcomRegIo *io, UINT32 id);

/* Drains up to `max` pending ids, reading and clearing each. Returns the number drained
 * (zero when empty) or a negative error; *outCount receives how many were stored. */
INT32 qcomIpccDrain(const QcomRegIo *io, UINT32 *ids, UINT32 max, UINT32 *outCount);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_IPCC_H */
