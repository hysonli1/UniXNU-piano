/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniSe.h — QUPv3 GENI serial engine shared core for SM8750.
 *
 * One GENI serial engine window is 16 KiB (QUPv3). This header is the single copy of the
 * register offsets, FIFO/protocol identification words, QUP bring-up defaults, FIFO-mode
 * selection, packing vectors and master-command cancel/abort doorbells that the I2C, SPI
 * and UART protocol drivers build on. Register offsets follow the public QUPv3 GENI
 * engine specification; nothing here is SoC-base-specific (the SE bases live in
 * ../QcomSocConfig.h).
 *
 * Pure C, no libc, no globals, no static constructors. All access is through QcomGeniIo.
 */
#pragma once
#ifndef QCOM_GENI_SE_H
#define QCOM_GENI_SE_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- register window: byte offsets from the SE base ------------------------------------ */
#define SE_GENI_FORCE_DEFAULT        0x020u
#define SE_GENI_OUTPUT_CTRL          0x024u
#define SE_GENI_CGC_CTRL             0x028u
#define SE_GENI_STATUS               0x040u
#define SE_GENI_SER_M_CLK_CFG        0x048u
#define SE_GENI_IF_DISABLE           0x064u
#define SE_GENI_FW_REVISION          0x068u
#define SE_GENI_CLK_SEL              0x07Cu
#define SE_GENI_BYTE_GRAN            0x254u
#define SE_GENI_DMA_MODE_EN          0x258u
#define SE_GENI_TX_PACKING_CFG0      0x260u
#define SE_GENI_TX_PACKING_CFG1      0x264u
#define SE_GENI_TX_TRANS_LEN         0x26Cu
#define SE_GENI_RX_TRANS_LEN         0x270u
#define SE_I2C_SCL_COUNTERS          0x278u
#define SE_GENI_RX_PACKING_CFG0      0x284u
#define SE_GENI_RX_PACKING_CFG1      0x288u
#define SE_GENI_M_CMD0               0x600u
#define SE_GENI_M_CMD_CTRL_REG       0x604u
#define SE_GENI_M_IRQ_STATUS         0x610u
#define SE_GENI_M_IRQ_EN             0x614u
#define SE_GENI_M_IRQ_CLEAR          0x618u
#define SE_GENI_S_CMD0               0x640u
#define SE_GENI_S_IRQ_EN             0x644u
#define SE_GENI_S_IRQ_CLEAR          0x648u
#define SE_GENI_TX_FIFO              0x700u
#define SE_GENI_RX_FIFO              0x780u
#define SE_GENI_TX_FIFO_STATUS       0x800u
#define SE_GENI_RX_FIFO_STATUS       0x804u
#define SE_GENI_TX_WATERMARK_REG     0x80Cu
#define SE_GENI_RX_WATERMARK_REG     0x810u
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814u
#define SE_GSI_EVENT_EN              0xE18u
#define SE_IRQ_EN                    0xE1Cu
#define SE_GENI_HW_PARAM_0           0xE24u
#define SE_GENI_HW_PARAM_1           0xE28u
#define SE_DMA_GENERAL_CFG           0xE30u

#define QCOM_GENI_FW_PROTO_SHIFT     8u
#define QCOM_GENI_PROTO_NONE         0u
#define QCOM_GENI_PROTO_SPI          1u
#define QCOM_GENI_PROTO_UART         2u
#define QCOM_GENI_PROTO_I2C          3u

#define QCOM_GENI_FIFO_DEPTH_SHIFT   16u
#define QCOM_GENI_FIFO_DEPTH_MASK    0x3Fu
#define QCOM_GENI_FIFO_DEPTH_WIDE_MASK 0xFFu
#define QCOM_GENI_FIFO_WIDTH_SHIFT   24u
#define QCOM_GENI_FIFO_WIDTH_MASK    0x3Fu
#define QCOM_GENI_FIFO_DEFAULT_DEPTH 16u

/* ---- QUP defaults / interrupt bits ------------------------------------------------------ */
#define QCOM_GENI_FORCE_DEFAULT_BIT  1u
#define QCOM_GENI_DEFAULT_CGC_EN     0x7Fu
#define QCOM_GENI_DEFAULT_IO_OUTPUT  0x7Fu
#define QCOM_GENI_DMA_RX_CGC_ON      ((UINT32)1u << 0)
#define QCOM_GENI_DMA_TX_CGC_ON      ((UINT32)1u << 1)
#define QCOM_GENI_DMA_AHB_SLV_CGC_ON ((UINT32)1u << 2)
#define QCOM_GENI_AHB_SEC_SLV_CGC_ON ((UINT32)1u << 3)
#define QCOM_GENI_IRQ_DMA_RX_EN      ((UINT32)1u << 0)
#define QCOM_GENI_IRQ_DMA_TX_EN      ((UINT32)1u << 1)
#define QCOM_GENI_IRQ_M_EN           ((UINT32)1u << 2)
#define QCOM_GENI_IRQ_S_EN           ((UINT32)1u << 3)
#define QCOM_GENI_IRQ_DMA_EN         (QCOM_GENI_IRQ_DMA_RX_EN | QCOM_GENI_IRQ_DMA_TX_EN)
#define QCOM_GENI_DMA_MODE_EN_BIT    ((UINT32)1u << 0)

#define QCOM_GENI_M_CMD_DONE_EN             ((UINT32)1u << 0)
#define QCOM_GENI_M_CMD_OVERRUN_EN          ((UINT32)1u << 1)
#define QCOM_GENI_M_ILLEGAL_CMD_EN          ((UINT32)1u << 2)
#define QCOM_GENI_M_CMD_FAILURE_EN          ((UINT32)1u << 3)
#define QCOM_GENI_M_CMD_CANCEL_EN           ((UINT32)1u << 4)
#define QCOM_GENI_M_CMD_ABORT_EN            ((UINT32)1u << 5)
#define QCOM_GENI_M_IO_DATA_DEASSERT_EN     ((UINT32)1u << 22)
#define QCOM_GENI_M_IO_DATA_ASSERT_EN       ((UINT32)1u << 23)
#define QCOM_GENI_M_RX_FIFO_RD_ERR_EN       ((UINT32)1u << 24)
#define QCOM_GENI_M_RX_FIFO_WR_ERR_EN       ((UINT32)1u << 25)
#define QCOM_GENI_M_RX_FIFO_WATERMARK_EN    ((UINT32)1u << 26)
#define QCOM_GENI_M_RX_FIFO_LAST_EN         ((UINT32)1u << 27)
#define QCOM_GENI_M_TX_FIFO_RD_ERR_EN       ((UINT32)1u << 28)
#define QCOM_GENI_M_TX_FIFO_WR_ERR_EN       ((UINT32)1u << 29)
#define QCOM_GENI_M_TX_FIFO_WATERMARK_EN    ((UINT32)1u << 30)
#define QCOM_GENI_M_FIFO_ERRORS \
    (QCOM_GENI_M_RX_FIFO_RD_ERR_EN | QCOM_GENI_M_RX_FIFO_WR_ERR_EN | \
     QCOM_GENI_M_TX_FIFO_RD_ERR_EN | QCOM_GENI_M_TX_FIFO_WR_ERR_EN)
#define QCOM_GENI_M_ERRORS \
    (QCOM_GENI_M_CMD_OVERRUN_EN | QCOM_GENI_M_ILLEGAL_CMD_EN | QCOM_GENI_M_CMD_FAILURE_EN)
#define QCOM_GENI_M_COMMON_IRQ_EN \
    (0x7Eu | QCOM_GENI_M_IO_DATA_DEASSERT_EN | QCOM_GENI_M_IO_DATA_ASSERT_EN | QCOM_GENI_M_FIFO_ERRORS)
#define QCOM_GENI_S_COMMON_IRQ_EN (0x3Eu | 0x3E00u | ((UINT32)1u << 24) | ((UINT32)1u << 25))
#define QCOM_GENI_M_FIFO_IRQ_EN \
    (QCOM_GENI_M_CMD_DONE_EN | QCOM_GENI_M_TX_FIFO_WATERMARK_EN | \
     QCOM_GENI_M_RX_FIFO_WATERMARK_EN | QCOM_GENI_M_RX_FIFO_LAST_EN)
#define QCOM_GENI_S_CMD_DONE_EN      ((UINT32)1u << 0)
#define QCOM_GENI_M_CMD_CANCEL       ((UINT32)1u << 2)
#define QCOM_GENI_M_CMD_ABORT        ((UINT32)1u << 1)

#define QCOM_GENI_M_OPCODE_SHIFT     27u
#define QCOM_GENI_M_PARAMS_MASK      0x07FFFFFFu
#define QCOM_GENI_M_CMD_TX_ONLY      1u
#define QCOM_GENI_M_CMD_RX_ONLY      2u
#define QCOM_GENI_M_CMD_TX_RX        3u
#define QCOM_GENI_TX_FIFO_WC_MASK    0x0FFFFFFFu
#define QCOM_GENI_RX_FIFO_WC_MASK    0x01FFFFFFu
#define QCOM_GENI_RX_FIFO_LAST       ((UINT32)1u << 31)
#define QCOM_GENI_RX_FIFO_LAST_VALID_SHIFT 28u
#define QCOM_GENI_RX_FIFO_LAST_VALID_MASK  7u
#define QCOM_GENI_TRANS_LEN_MASK     0xFFFFFFu

/* packing vector: {start bit [9:5], direction [4], length-1 [3:1], stop [0]} */
#define QCOM_GENI_PACK_START_SHIFT   5u
#define QCOM_GENI_PACK_DIR_SHIFT     4u
#define QCOM_GENI_PACK_LEN_SHIFT     1u
#define QCOM_GENI_PACK_STOP          ((UINT32)1u << 0)
#define QCOM_GENI_PACK_VECTOR_SHIFT  10u
#define QCOM_GENI_PACK_VECTORS       4u

typedef struct QcomGeniIo {
    VOID *ctx;
    UINT32 (*rd)(VOID *ctx, UINT32 offset);
    VOID (*wr)(VOID *ctx, UINT32 offset, UINT32 value);
} QcomGeniIo;

static inline UINT32 qcomGeniSeRd(const QcomGeniIo *io, UINT32 offset)
{
    return io->rd(io->ctx, offset);
}
static inline VOID qcomGeniSeWr(const QcomGeniIo *io, UINT32 offset, UINT32 value)
{
    io->wr(io->ctx, offset, value);
}
static inline VOID qcomGeniSeRmwSet(const QcomGeniIo *io, UINT32 offset, UINT32 bits)
{
    io->wr(io->ctx, offset, io->rd(io->ctx, offset) | bits);
}
static inline UINT32 qcomGeniSeProtoFromRevision(UINT32 fwRevision)
{
    return (fwRevision >> QCOM_GENI_FW_PROTO_SHIFT) & 0xFFu;
}

/* ---- shared operations (QcomGeniSe.c) -------------------------------------------------- */
UINT32 qcom_geni_se_get_proto(const QcomGeniIo *io);
UINT32 qcom_geni_se_fifo_depth(UINT32 hwParam, UINT32 mask);
UINT32 qcom_geni_se_get_tx_fifo_depth(const QcomGeniIo *io);
UINT32 qcom_geni_se_get_tx_fifo_width(const QcomGeniIo *io);
UINT32 qcom_geni_se_get_rx_fifo_depth(const QcomGeniIo *io);
VOID qcom_geni_se_io_init(const QcomGeniIo *io, UINT32 irqEn);
VOID qcom_geni_se_irq_clear(const QcomGeniIo *io);
VOID qcom_geni_se_select_fifo(const QcomGeniIo *io, UINT32 proto);
VOID qcom_geni_se_config_packing(const QcomGeniIo *io, UINT32 bpw, UINT32 packWords, BOOL msbFirst);
VOID qcom_geni_se_cancel_m_cmd(const QcomGeniIo *io);
VOID qcom_geni_se_abort_m_cmd(const QcomGeniIo *io);

static inline BOOL qcomGeniSeCmdAck(UINT32 status, BOOL abort)
{
    const UINT32 bit = abort ? QCOM_GENI_M_CMD_ABORT_EN : QCOM_GENI_M_CMD_CANCEL_EN;
    return ((status & (bit | QCOM_GENI_M_CMD_DONE_EN)) != 0u) ? (BOOL)1 : (BOOL)0;
}

#ifdef __cplusplus
}
#endif
#endif /* QCOM_GENI_SE_H */
