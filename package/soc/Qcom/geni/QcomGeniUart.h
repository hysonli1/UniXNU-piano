/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniUart.h — QUPv3 GENI UART (FIFO mode), SM8750.
 *
 * Provides the minimal bring-up surface: engine protocol check, FIFO mode, 8N1 framing at a
 * requested baud with the serial clock divider, polled putc/getc, and a TX drain wait.
 * The QUP source clock itself (GCC RCG) and the board pins belong to upper layers.
 */
#pragma once
#ifndef QCOM_GENI_UART_H
#define QCOM_GENI_UART_H

#include "types.h"
#include "QcomGeniSe.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SE_GENI_SER_S_CLK_CFG        0x04Cu
#define SE_GENI_CLK_CTRL_RO          0x060u
#define SE_GENI_S_CMD0_UART          0x630u
#define SE_GENI_S_CMD_CTRL_REG       0x634u
#define SE_GENI_S_IRQ_STATUS         0x640u
#define SE_GENI_IOS                  0x908u
#define SE_UART_LOOPBACK_CFG         0x22Cu
#define SE_UART_TX_TRANS_CFG         0x25Cu
#define SE_UART_TX_WORD_LEN          0x268u
#define SE_UART_TX_STOP_BIT_LEN      0x26Cu
#define SE_UART_TX_TRANS_LEN         0x270u
#define SE_UART_RX_TRANS_CFG         0x280u
#define SE_UART_RX_WORD_LEN          0x28Cu
#define SE_UART_RX_STALE_CNT         0x294u
#define SE_UART_TX_PARITY_CFG        0x2A4u
#define SE_UART_RX_PARITY_CFG        0x2A8u
#define SE_UART_MANUAL_RFR           0x2ACu

#define QCOM_GENI_UART_START_TX      1u
#define QCOM_GENI_UART_START_READ    1u
#define QCOM_GENI_UART_PARAM_RFR_OPEN ((UINT32)1u << 7)
#define QCOM_GENI_UART_SER_CLK_EN    ((UINT32)1u << 0)
#define QCOM_GENI_UART_SER_CLK_DIV_SHIFT 4u
#define QCOM_GENI_UART_SER_CLK_DIV_MASK  0x0FFFu
#define QCOM_GENI_UART_OVERSAMPLING  16u
#define QCOM_GENI_UART_CLK_SEL_SE    0u
#define QCOM_GENI_UART_CTS_MASK       ((UINT32)1u << 1)
#define QCOM_GENI_UART_DATA_BITS_8    8u
#define QCOM_GENI_UART_STOP_BIT_LEN_1 0u
#define QCOM_GENI_UART_RX_STALE_DEFAULT 160u
#define QCOM_GENI_UART_RX_WATERMARK  1u
#define QCOM_GENI_UART_DEFAULT_TIMEOUT_US 20000u
#define QCOM_GENI_UART_S_CMD_ABORT   ((UINT32)1u << 1)
#define QCOM_GENI_UART_S_CMD_CANCEL  ((UINT32)1u << 2)

typedef struct QcomGeniUart {
    QcomGeniIo se;
    UINT32 baud;
    UINT32 serClkHz;
    UINT32 serClkCfg;
    UINT32 txFifoDepth;
    UINT32 rxFifoDepth;
    UINT32 done, failed, timeouts;
    VOID (*delayUs)(VOID *ctx, UINT32 us);
    VOID *delayCtx;
} QcomGeniUart;

INT32 qcom_geni_uart_configure(QcomGeniUart *uart, const QcomGeniIo *se,
                               UINT32 serHz, UINT32 baud,
                               VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx);
INT32 qcom_geni_uart_putc(QcomGeniUart *uart, UINT8 ch, UINT32 timeoutUs);
/* 1 when a byte was read, 0 when the RX FIFO is empty, negative on error. */
INT32 qcom_geni_uart_getc(QcomGeniUart *uart, UINT8 *outChar);
INT32 qcom_geni_uart_flush(QcomGeniUart *uart, UINT32 timeoutUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_GENI_UART_H */
