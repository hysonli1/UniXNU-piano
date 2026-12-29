/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniI2c.h — block-mode I2C master on a QUPv3 GENI serial engine (SM8750).
 *
 * Single-shot FIFO transfers: a register write is one 2-byte write {reg, value}; a register
 * read is a 1-byte write {reg} holding the stop condition (stop-stretch), then a 1-byte read.
 * Multi-byte helpers issue one GENI command per phase and are limited to what fits in the
 * TX/RX FIFO (the caller segments larger transfers).
 *
 * The serial clock source / RCG / bus pins belong to upper layers; this unit only programs
 * the engine-side FIFO mode, packing and the command words. No allocation, no globals.
 */
#pragma once
#ifndef QCOM_GENI_I2C_H
#define QCOM_GENI_I2C_H

#include "types.h"
#include "QcomGeniSe.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_GENI_I2C_M_GP_IRQ          ((UINT32)0x3Fu << 9)
#define QCOM_GENI_I2C_M_ERRORS \
    (QCOM_GENI_M_CMD_OVERRUN_EN | QCOM_GENI_M_ILLEGAL_CMD_EN | QCOM_GENI_M_CMD_FAILURE_EN | QCOM_GENI_I2C_M_GP_IRQ)
#define QCOM_GENI_I2C_M_IRQ_WANTED \
    (QCOM_GENI_M_CMD_DONE_EN | QCOM_GENI_I2C_M_ERRORS | QCOM_GENI_M_CMD_CANCEL_EN | \
     QCOM_GENI_M_CMD_ABORT_EN | QCOM_GENI_M_TX_FIFO_WATERMARK_EN \
     | QCOM_GENI_M_RX_FIFO_WATERMARK_EN | QCOM_GENI_M_RX_FIFO_LAST_EN)
#define QCOM_GENI_I2C_OP_WRITE          1u
#define QCOM_GENI_I2C_OP_READ           2u
#define QCOM_GENI_I2C_STOP_STRETCH      ((UINT32)1u << 2)
#define QCOM_GENI_I2C_ADDRESS_SHIFT     9u
#define QCOM_GENI_I2C_MAX_CMD_BYTES     8u
#define QCOM_GENI_I2C_MAX_READ_BYTES    4u

typedef struct QcomGeniI2c {
    QcomGeniIo se;
    UINT8  address;
    UINT32 done, failed, timeouts;
    UINT32 lastStatus;
    VOID (*delayUs)(VOID *ctx, UINT32 us); /* optional */
    VOID  *delayCtx;
} QcomGeniI2c;

/* Checks the engine's protocol is I2C, applies QUP defaults, selects FIFO mode with 8-bit
 * unpacked packing and enables the I2C interrupt set. Returns QCOM_OK or an error. */
INT32 qcom_geni_i2c_init(QcomGeniI2c *i2c, const QcomGeniIo *se, UINT8 address,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx);

INT32 qcom_geni_i2c_write_reg(QcomGeniI2c *i2c, UINT8 reg, UINT8 value, UINT32 timeoutUs);
INT32 qcom_geni_i2c_read_reg(QcomGeniI2c *i2c, UINT8 reg, UINT8 *outValue, UINT32 timeoutUs);
INT32 qcom_geni_i2c_write_bytes(QcomGeniI2c *i2c, UINT8 reg, const UINT8 *data, UINT32 len, UINT32 timeoutUs);
INT32 qcom_geni_i2c_read_bytes(QcomGeniI2c *i2c, UINT8 reg, UINT8 *dst, UINT32 len, UINT32 timeoutUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_GENI_I2C_H */
