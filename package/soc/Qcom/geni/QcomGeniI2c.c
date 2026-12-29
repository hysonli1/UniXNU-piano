/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniI2c.c — single-shot GENI I2C master transactions. */
#include "types.h"
#include "QcomGeniI2c.h"

static UINT32 I2cCmdWord(const QcomGeniI2c *i2c, UINT32 opcode, BOOL stopStretch)
{
    return (opcode << QCOM_GENI_M_OPCODE_SHIFT) |
           ((UINT32)i2c->address << QCOM_GENI_I2C_ADDRESS_SHIFT) |
           (stopStretch ? QCOM_GENI_I2C_STOP_STRETCH : 0u);
}

static VOID I2cDelay(const QcomGeniI2c *i2c, UINT32 us)
{
    if (i2c->delayUs != 0 && us != 0u) {
        i2c->delayUs(i2c->delayCtx, us);
    }
}

/* Polls the master interrupt latch until M_CMD_DONE, an error, or the budget expires. */
static INT32 I2cWaitDone(QcomGeniI2c *i2c, UINT32 timeoutUs)
{
    const UINT32 limit = (timeoutUs == 0u) ? 1u : timeoutUs;
    for (UINT32 n = 0; n < limit; ++n) {
        const UINT32 st = qcomGeniSeRd(&i2c->se, SE_GENI_M_IRQ_STATUS);
        if (st != 0u) {
            qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_CLEAR, st);
            i2c->lastStatus = st;
            if ((st & QCOM_GENI_I2C_M_ERRORS) != 0u) {
                i2c->failed++;
                return QCOM_ERR_IO;
            }
            if ((st & QCOM_GENI_M_CMD_DONE_EN) != 0u) {
                i2c->done++;
                return QCOM_OK;
            }
        }
        I2cDelay(i2c, 1u);
    }
    i2c->timeouts++;
    qcomGeniSeWr(&i2c->se, SE_GENI_M_CMD_CTRL_REG, QCOM_GENI_M_CMD_CANCEL);
    return QCOM_ERR_TIMEOUT;
}

INT32 qcom_geni_i2c_init(QcomGeniI2c *i2c, const QcomGeniIo *se, UINT8 address,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx)
{
    if (i2c == 0 || se == 0 || se->rd == 0 || se->wr == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)i2c;
    for (UINTN n = 0; n < sizeof(*i2c); ++n) {
        p[n] = 0u;
    }
    i2c->se = *se;
    i2c->address = address;
    i2c->delayUs = delayUs;
    i2c->delayCtx = delayCtx;
    if (qcom_geni_se_get_proto(&i2c->se) != QCOM_GENI_PROTO_I2C) {
        return QCOM_ERR_PROTOCOL;
    }
    qcom_geni_se_irq_clear(&i2c->se);
    qcom_geni_se_io_init(&i2c->se, QCOM_GENI_IRQ_M_EN);
    qcom_geni_se_select_fifo(&i2c->se, QCOM_GENI_PROTO_I2C);
    qcom_geni_se_config_packing(&i2c->se, 8u, 1u, (BOOL)0);
    qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_EN, QCOM_GENI_I2C_M_IRQ_WANTED);
    qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    return QCOM_OK;
}

INT32 qcom_geni_i2c_write_bytes(QcomGeniI2c *i2c, UINT8 reg, const UINT8 *data, UINT32 len, UINT32 timeoutUs)
{
    if (i2c == 0 || data == 0 || len == 0u || len > QCOM_GENI_I2C_MAX_CMD_BYTES) {
        return QCOM_ERR_ARG;
    }
    const UINT32 total = len + 1u;
    qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    qcomGeniSeWr(&i2c->se, SE_GENI_TX_TRANS_LEN, total);
    qcomGeniSeWr(&i2c->se, SE_GENI_RX_TRANS_LEN, 0u);
    qcomGeniSeWr(&i2c->se, SE_GENI_M_CMD0, I2cCmdWord(i2c, QCOM_GENI_I2C_OP_WRITE, (BOOL)0));
    qcomGeniSeWr(&i2c->se, SE_GENI_TX_FIFO, (UINT32)reg);
    for (UINT32 n = 0; n < len; ++n) {
        qcomGeniSeWr(&i2c->se, SE_GENI_TX_FIFO, (UINT32)data[n]);
    }
    return I2cWaitDone(i2c, timeoutUs);
}

INT32 qcom_geni_i2c_write_reg(QcomGeniI2c *i2c, UINT8 reg, UINT8 value, UINT32 timeoutUs)
{
    return qcom_geni_i2c_write_bytes(i2c, reg, &value, 1u, timeoutUs);
}

INT32 qcom_geni_i2c_read_bytes(QcomGeniI2c *i2c, UINT8 reg, UINT8 *dst, UINT32 len, UINT32 timeoutUs)
{
    if (i2c == 0 || dst == 0 || len == 0u || len > QCOM_GENI_I2C_MAX_READ_BYTES) {
        return QCOM_ERR_ARG;
    }
    /* Phase 1: write the register address, holding the stop condition. */
    qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    qcomGeniSeWr(&i2c->se, SE_GENI_TX_TRANS_LEN, 1u);
    qcomGeniSeWr(&i2c->se, SE_GENI_RX_TRANS_LEN, 0u);
    qcomGeniSeWr(&i2c->se, SE_GENI_M_CMD0, I2cCmdWord(i2c, QCOM_GENI_I2C_OP_WRITE, (BOOL)1));
    qcomGeniSeWr(&i2c->se, SE_GENI_TX_FIFO, (UINT32)reg);
    const INT32 wrc = I2cWaitDone(i2c, timeoutUs);
    if (wrc != QCOM_OK) {
        return wrc;
    }
    /* Phase 2: read `len` bytes. */
    qcomGeniSeWr(&i2c->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    qcomGeniSeWr(&i2c->se, SE_GENI_RX_TRANS_LEN, len);
    qcomGeniSeWr(&i2c->se, SE_GENI_RX_WATERMARK_REG, 1u);
    qcomGeniSeWr(&i2c->se, SE_GENI_M_CMD0, I2cCmdWord(i2c, QCOM_GENI_I2C_OP_READ, (BOOL)0));
    const INT32 rrc = I2cWaitDone(i2c, timeoutUs);
    if (rrc != QCOM_OK) {
        return rrc;
    }
    for (UINT32 n = 0; n < len; ++n) {
        dst[n] = (UINT8)(qcomGeniSeRd(&i2c->se, SE_GENI_RX_FIFO) & 0xFFu);
    }
    return QCOM_OK;
}

INT32 qcom_geni_i2c_read_reg(QcomGeniI2c *i2c, UINT8 reg, UINT8 *outValue, UINT32 timeoutUs)
{
    if (outValue == 0) {
        return QCOM_ERR_ARG;
    }
    return qcom_geni_i2c_read_bytes(i2c, reg, outValue, 1u, timeoutUs);
}
