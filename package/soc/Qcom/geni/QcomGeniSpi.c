/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniSpi.c — single-shot FIFO-mode GENI SPI master. */
#include "types.h"
#include "QcomGeniSpi.h"

static VOID SpiDelay(const QcomGeniSpi *spi, UINT32 us)
{
    if (spi->delayUs != 0 && us != 0u) {
        spi->delayUs(spi->delayCtx, us);
    }
}

INT32 qcom_geni_spi_read_info(const QcomGeniIo *se, QcomGeniSpiInfo *out)
{
    if (se == 0 || se->rd == 0 || se->wr == 0 || out == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)out;
    for (UINTN n = 0; n < sizeof(*out); ++n) {
        p[n] = 0u;
    }
    out->fwRevision = qcomGeniSeRd(se, SE_GENI_FW_REVISION);
    out->protocol = qcomGeniSeProtoFromRevision(out->fwRevision);
    out->ifDisable = qcomGeniSeRd(se, SE_GENI_IF_DISABLE);
    out->hwParam0 = qcomGeniSeRd(se, SE_GENI_HW_PARAM_0);
    out->hwParam1 = qcomGeniSeRd(se, SE_GENI_HW_PARAM_1);
    out->txFifoDepth = qcom_geni_se_fifo_depth(out->hwParam0,
                          (UINT32)QCOM_GENI_FIFO_DEPTH_MASK << QCOM_GENI_FIFO_DEPTH_SHIFT);
    out->fifoWidthBits = (out->hwParam0 >> QCOM_GENI_FIFO_WIDTH_SHIFT) & QCOM_GENI_FIFO_WIDTH_MASK;
    return QCOM_OK;
}

INT32 qcom_geni_spi_init(QcomGeniSpi *spi, const QcomGeniIo *se,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx)
{
    if (spi == 0 || se == 0 || se->rd == 0 || se->wr == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)spi;
    for (UINTN n = 0; n < sizeof(*spi); ++n) {
        p[n] = 0u;
    }
    spi->se = *se;
    spi->delayUs = delayUs;
    spi->delayCtx = delayCtx;
    spi->pollLimit = 1000000u;
    INT32 rc = qcom_geni_spi_read_info(&spi->se, &spi->info);
    if (rc != QCOM_OK) {
        return rc;
    }
    if (spi->info.protocol != QCOM_GENI_PROTO_SPI) {
        return QCOM_ERR_PROTOCOL;
    }
    if ((spi->info.ifDisable & 1u) != 0u) {
        return QCOM_ERR_UNSUPPORTED; /* FIFO interface disabled: GPI DMA owns the engine */
    }
    if (spi->info.txFifoDepth < 4u || spi->info.fifoWidthBits != 32u) {
        return QCOM_ERR_NODEV;
    }
    qcom_geni_se_irq_clear(&spi->se);
    qcom_geni_se_io_init(&spi->se, QCOM_GENI_IRQ_M_EN | QCOM_GENI_IRQ_S_EN |
                                   QCOM_GENI_IRQ_DMA_TX_EN | QCOM_GENI_IRQ_DMA_RX_EN);
    qcom_geni_se_select_fifo(&spi->se, QCOM_GENI_PROTO_SPI);
    qcomGeniSeWr(&spi->se, SE_GENI_M_IRQ_EN, QCOM_GENI_M_COMMON_IRQ_EN);
    qcomGeniSeWr(&spi->se, SE_GENI_S_IRQ_EN, QCOM_GENI_S_COMMON_IRQ_EN);
    qcomGeniSeWr(&spi->se, SE_SPI_LOOPBACK, 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_DEMUX_SEL, 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_CPHA, 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_CPOL, 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_DEMUX_OUTPUT_INV, 0u);
    qcomGeniSeWr(&spi->se, SE_GENI_RX_WATERMARK_REG, spi->info.txFifoDepth - 3u);
    qcomGeniSeWr(&spi->se, SE_GENI_RX_RFR_WATERMARK_REG, spi->info.txFifoDepth - 2u);
    qcom_geni_se_config_packing(&spi->se, 8u, 4u, (BOOL)1);
    return QCOM_OK;
}

INT32 qcom_geni_spi_setup(QcomGeniSpi *spi, UINT32 mode, UINT32 chipSelect)
{
    if (spi == 0 || chipSelect > 15u) {
        return QCOM_ERR_ARG;
    }
    spi->mode = mode;
    spi->chipSelect = chipSelect;
    qcomGeniSeWr(&spi->se, SE_SPI_LOOPBACK, (mode & QCOM_GENI_SPI_LOOP) ? QCOM_GENI_SPI_LOOPBACK_ENABLE : 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_DEMUX_SEL, chipSelect);
    qcomGeniSeWr(&spi->se, SE_SPI_CPHA, (mode & QCOM_GENI_SPI_CPHA) ? QCOM_GENI_SPI_CPHA_BIT : 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_CPOL, (mode & QCOM_GENI_SPI_CPOL) ? QCOM_GENI_SPI_CPOL_BIT : 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_DEMUX_OUTPUT_INV,
                 (mode & QCOM_GENI_SPI_CS_HIGH) ? ((UINT32)1u << chipSelect) : 0u);
    qcomGeniSeWr(&spi->se, SE_SPI_TRANS_CFG,
                 qcomGeniSeRd(&spi->se, SE_SPI_TRANS_CFG) & ~QCOM_GENI_SPI_CS_TOGGLE);
    return QCOM_OK;
}

INT32 qcom_geni_spi_set_clock(QcomGeniSpi *spi, UINT32 speedHz, UINT32 srcHz, UINT32 clkSel)
{
    if (spi == 0 || speedHz == 0u || srcHz == 0u || clkSel > 7u) {
        return QCOM_ERR_ARG;
    }
    /* QUPv3 divide: div = ceil(srcHz / speedHz); the engine halves it for the wire clock. */
    UINT64 div = ((UINT64)srcHz + (UINT64)speedHz - 1u) / (UINT64)speedHz;
    if (div == 0u) {
        div = 1u;
    }
    if (div > QCOM_GENI_CLK_DIV_MAX) {
        return QCOM_ERR_RANGE;
    }
    qcomGeniSeWr(&spi->se, SE_GENI_CLK_SEL, clkSel);
    qcomGeniSeWr(&spi->se, SE_GENI_SER_M_CLK_CFG,
                 ((UINT32)div << QCOM_GENI_CLK_DIV_SHIFT) | QCOM_GENI_SER_CLK_EN);
    spi->speedHz = speedHz;
    return QCOM_OK;
}

INT32 qcom_geni_spi_transfer(QcomGeniSpi *spi, const UINT8 *tx, UINT8 *rx, UINTN len, BOOL keepCs)
{
    if (spi == 0 || len == 0u || len > QCOM_GENI_TRANS_LEN_MASK || (tx == 0 && rx == 0)) {
        return QCOM_ERR_ARG;
    }
    const UINT32 maxBytes = spi->info.txFifoDepth * 4u;
    if (len > (UINTN)maxBytes) {
        return QCOM_ERR_RANGE; /* caller segments large transfers */
    }
    UINT32 op = 0u;
    qcomGeniSeWr(&spi->se, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    if (tx != 0) {
        op |= QCOM_GENI_M_CMD_TX_ONLY;
        qcomGeniSeWr(&spi->se, SE_GENI_TX_TRANS_LEN, (UINT32)len);
    }
    if (rx != 0) {
        op |= QCOM_GENI_M_CMD_RX_ONLY;
        qcomGeniSeWr(&spi->se, SE_GENI_RX_TRANS_LEN, (UINT32)len);
    }
    if (op == (QCOM_GENI_M_CMD_TX_ONLY | QCOM_GENI_M_CMD_RX_ONLY)) {
        op = QCOM_GENI_M_CMD_TX_RX;
    }
    qcomGeniSeWr(&spi->se, SE_GENI_M_CMD0,
                 (op << QCOM_GENI_M_OPCODE_SHIFT) |
                 (keepCs ? QCOM_GENI_SPI_PARAM_FRAGMENTATION : 0u));
    if (tx != 0) {
        for (UINTN off = 0; off < len; off += 4u) {
            UINT32 word = 0u;
            for (UINTN j = 0; j < 4u && (off + j) < len; ++j) {
                word |= (UINT32)tx[off + j] << (8u * j);
            }
            qcomGeniSeWr(&spi->se, SE_GENI_TX_FIFO, word);
        }
    }
    INT32 rc = QCOM_ERR_TIMEOUT;
    for (UINT32 n = 0; n < spi->pollLimit; ++n) {
        const UINT32 st = qcomGeniSeRd(&spi->se, SE_GENI_M_IRQ_STATUS);
        if (st == 0u) {
            SpiDelay(spi, 1u);
            continue;
        }
        qcomGeniSeWr(&spi->se, SE_GENI_M_IRQ_CLEAR, st);
        spi->lastStatus = st;
        if ((st & QCOM_GENI_SPI_M_ERRORS) != 0u) {
            spi->failed++;
            rc = QCOM_ERR_IO;
            break;
        }
        if ((st & QCOM_GENI_M_CMD_DONE_EN) != 0u) {
            if (rx != 0) {
                const UINT32 rxst = qcomGeniSeRd(&spi->se, SE_GENI_RX_FIFO_STATUS);
                const UINT32 words = rxst & QCOM_GENI_RX_FIFO_WC_MASK;
                for (UINTN off = 0; off < len; off += 4u) {
                    const UINT32 word = ((UINTN)(off / 4u) < (UINTN)words) ?
                                        qcomGeniSeRd(&spi->se, SE_GENI_RX_FIFO) : 0u;
                    for (UINTN j = 0; j < 4u && (off + j) < len; ++j) {
                        rx[off + j] = (UINT8)((word >> (8u * j)) & 0xFFu);
                    }
                }
            }
            spi->done++;
            rc = QCOM_OK;
            break;
        }
    }
    if (rc == QCOM_ERR_TIMEOUT) {
        spi->timeouts++;
        qcomGeniSeWr(&spi->se, SE_GENI_M_CMD_CTRL_REG, QCOM_GENI_M_CMD_CANCEL);
    }
    return rc;
}
