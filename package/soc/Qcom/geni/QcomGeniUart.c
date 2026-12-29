/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniUart.c — QUPv3 GENI UART (FIFO mode) minimal polled driver. */
#include "types.h"
#include "QcomGeniUart.h"

static VOID UartDelay(const QcomGeniUart *u, UINT32 us)
{
    if (u->delayUs != 0 && us != 0u) {
        u->delayUs(u->delayCtx, us);
    }
}

static INT32 UartWaitDone(QcomGeniUart *u, UINT32 timeoutUs)
{
    const UINT32 limit = (timeoutUs == 0u) ? 1u : timeoutUs;
    for (UINT32 n = 0; n < limit; ++n) {
        const UINT32 st = qcomGeniSeRd(&u->se, SE_GENI_M_IRQ_STATUS);
        if (st != 0u) {
            qcomGeniSeWr(&u->se, SE_GENI_M_IRQ_CLEAR, st);
            if ((st & (QCOM_GENI_M_ERRORS | QCOM_GENI_M_FIFO_ERRORS)) != 0u) {
                u->failed++;
                return QCOM_ERR_IO;
            }
            if ((st & QCOM_GENI_M_CMD_DONE_EN) != 0u) {
                u->done++;
                return QCOM_OK;
            }
        }
        UartDelay(u, 1u);
    }
    u->timeouts++;
    qcomGeniSeWr(&u->se, SE_GENI_M_CMD_CTRL_REG, QCOM_GENI_M_CMD_CANCEL);
    return QCOM_ERR_TIMEOUT;
}

INT32 qcom_geni_uart_configure(QcomGeniUart *u, const QcomGeniIo *se, UINT32 serHz, UINT32 baud,
                               VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx)
{
    if (u == 0 || se == 0 || se->rd == 0 || se->wr == 0 || serHz == 0u || baud == 0u) {
        return QCOM_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)u;
    for (UINTN n = 0; n < sizeof(*u); ++n) {
        p[n] = 0u;
    }
    u->se = *se;
    u->delayUs = delayUs;
    u->delayCtx = delayCtx;
    if (qcom_geni_se_get_proto(&u->se) != QCOM_GENI_PROTO_UART) {
        return QCOM_ERR_PROTOCOL;
    }
    const UINT64 want = (UINT64)baud * QCOM_GENI_UART_OVERSAMPLING;
    UINT64 div = ((UINT64)serHz + want / 2u) / want;
    if (div == 0u) {
        div = 1u;
    }
    if (div > QCOM_GENI_UART_SER_CLK_DIV_MASK) {
        return QCOM_ERR_RANGE;
    }
    const UINT32 clkCfg = QCOM_GENI_UART_SER_CLK_EN | ((UINT32)div << QCOM_GENI_UART_SER_CLK_DIV_SHIFT);
    u->baud = baud;
    u->serClkHz = serHz;
    u->serClkCfg = clkCfg;
    u->txFifoDepth = qcom_geni_se_get_tx_fifo_depth(&u->se);
    u->rxFifoDepth = qcom_geni_se_get_rx_fifo_depth(&u->se);

    qcom_geni_se_irq_clear(&u->se);
    qcom_geni_se_io_init(&u->se, QCOM_GENI_IRQ_M_EN);
    qcom_geni_se_select_fifo(&u->se, QCOM_GENI_PROTO_UART);
    qcom_geni_se_config_packing(&u->se, 8u, 4u, (BOOL)0);

    qcomGeniSeWr(&u->se, SE_UART_LOOPBACK_CFG, 0u);
    qcomGeniSeWr(&u->se, SE_UART_TX_TRANS_CFG, QCOM_GENI_UART_CTS_MASK);
    qcomGeniSeWr(&u->se, SE_UART_TX_PARITY_CFG, 0u);
    qcomGeniSeWr(&u->se, SE_UART_RX_TRANS_CFG, 0u);
    qcomGeniSeWr(&u->se, SE_UART_RX_PARITY_CFG, 0u);
    qcomGeniSeWr(&u->se, SE_UART_TX_WORD_LEN, QCOM_GENI_UART_DATA_BITS_8);
    qcomGeniSeWr(&u->se, SE_UART_RX_WORD_LEN, QCOM_GENI_UART_DATA_BITS_8);
    qcomGeniSeWr(&u->se, SE_UART_TX_STOP_BIT_LEN, QCOM_GENI_UART_STOP_BIT_LEN_1);
    qcomGeniSeWr(&u->se, SE_UART_RX_STALE_CNT, QCOM_GENI_UART_RX_STALE_DEFAULT);
    qcomGeniSeWr(&u->se, SE_GENI_RX_WATERMARK_REG, QCOM_GENI_UART_RX_WATERMARK);
    qcomGeniSeWr(&u->se, SE_GENI_RX_RFR_WATERMARK_REG, (u->rxFifoDepth > 0u) ? (u->rxFifoDepth - 1u) : 0u);
    qcomGeniSeWr(&u->se, SE_UART_MANUAL_RFR, 0u);
    qcomGeniSeWr(&u->se, SE_GENI_SER_M_CLK_CFG, clkCfg);
    qcomGeniSeWr(&u->se, SE_GENI_SER_S_CLK_CFG, clkCfg);
    qcomGeniSeWr(&u->se, SE_GENI_CLK_SEL, QCOM_GENI_UART_CLK_SEL_SE);
    qcomGeniSeWr(&u->se, SE_GENI_M_IRQ_EN, QCOM_GENI_M_CMD_DONE_EN | QCOM_GENI_M_ERRORS);
    qcomGeniSeWr(&u->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);

    if (qcomGeniSeRd(&u->se, SE_GENI_SER_M_CLK_CFG) != clkCfg ||
        qcomGeniSeRd(&u->se, SE_GENI_SER_S_CLK_CFG) != clkCfg) {
        return QCOM_ERR_IO;
    }
    return QCOM_OK;
}

INT32 qcom_geni_uart_putc(QcomGeniUart *u, UINT8 ch, UINT32 timeoutUs)
{
    if (u == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 used = qcomGeniSeRd(&u->se, SE_GENI_TX_FIFO_STATUS) & QCOM_GENI_TX_FIFO_WC_MASK;
    if (u->txFifoDepth != 0u && used >= u->txFifoDepth) {
        return QCOM_ERR_BUSY;
    }
    qcomGeniSeWr(&u->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    qcomGeniSeWr(&u->se, SE_GENI_TX_TRANS_LEN, 1u);
    qcomGeniSeWr(&u->se, SE_GENI_M_CMD0, QCOM_GENI_UART_START_TX << QCOM_GENI_M_OPCODE_SHIFT);
    qcomGeniSeWr(&u->se, SE_GENI_TX_FIFO, (UINT32)ch);
    return UartWaitDone(u, (timeoutUs == 0u) ? QCOM_GENI_UART_DEFAULT_TIMEOUT_US : timeoutUs);
}

INT32 qcom_geni_uart_getc(QcomGeniUart *u, UINT8 *outChar)
{
    if (u == 0 || outChar == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 rxst = qcomGeniSeRd(&u->se, SE_GENI_RX_FIFO_STATUS);
    if ((rxst & QCOM_GENI_RX_FIFO_WC_MASK) == 0u) {
        return 0;
    }
    *outChar = (UINT8)(qcomGeniSeRd(&u->se, SE_GENI_RX_FIFO) & 0xFFu);
    return 1;
}

INT32 qcom_geni_uart_flush(QcomGeniUart *u, UINT32 timeoutUs)
{
    if (u == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 limit = (timeoutUs == 0u) ? QCOM_GENI_UART_DEFAULT_TIMEOUT_US : timeoutUs;
    for (UINT32 n = 0; n < limit; ++n) {
        const UINT32 tx = qcomGeniSeRd(&u->se, SE_GENI_TX_FIFO_STATUS) & QCOM_GENI_TX_FIFO_WC_MASK;
        const UINT32 status = qcomGeniSeRd(&u->se, SE_GENI_STATUS);
        if (tx == 0u && (status & ((UINT32)1u << 0)) == 0u) {
            return QCOM_OK;
        }
        UartDelay(u, 1u);
    }
    return QCOM_ERR_TIMEOUT;
}
