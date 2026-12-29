/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomGeniSpi.h — QUPv3 GENI SPI master, FIFO (PIO) mode, SM8750.
 *
 * Single-shot transfers: one GENI command moves up to (TX FIFO depth) 32-bit words of
 * 8-bit frames, packed four frames per FIFO word (MSB-first within each frame). A larger
 * transfer is segmented by the caller with keepCs; this unit does not do watermark
 * streaming. Register offsets follow the public GENI/SPI map.
 */
#pragma once
#ifndef QCOM_GENI_SPI_H
#define QCOM_GENI_SPI_H

#include "types.h"
#include "QcomGeniSe.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SE_SPI_CPHA                0x224u
#define SE_SPI_LOOPBACK            0x22Cu
#define SE_SPI_CPOL                0x230u
#define SE_SPI_DEMUX_OUTPUT_INV    0x24Cu
#define SE_SPI_DEMUX_SEL           0x250u
#define SE_SPI_TRANS_CFG           0x25Cu
#define SE_SPI_WORD_LEN            0x268u

#define QCOM_GENI_SER_CLK_EN       ((UINT32)1u << 0)
#define QCOM_GENI_CLK_DIV_SHIFT    4u
#define QCOM_GENI_CLK_DIV_MAX      0x0FFFu
#define QCOM_GENI_SPI_WORD_LEN_MIN 4u
#define QCOM_GENI_SPI_CS_TOGGLE    ((UINT32)1u << 1)
#define QCOM_GENI_SPI_CPHA_BIT     ((UINT32)1u << 0)
#define QCOM_GENI_SPI_CPOL_BIT     ((UINT32)1u << 2)
#define QCOM_GENI_SPI_LOOPBACK_ENABLE 1u
#define QCOM_GENI_SPI_M_ERRORS     (QCOM_GENI_M_ERRORS | QCOM_GENI_M_FIFO_ERRORS)
#define QCOM_GENI_SPI_PARAM_FRAGMENTATION ((UINT32)1u << 2)

#define QCOM_GENI_SPI_CPHA         0x01u
#define QCOM_GENI_SPI_CPOL         0x02u
#define QCOM_GENI_SPI_CS_HIGH      0x04u
#define QCOM_GENI_SPI_LSB_FIRST    0x08u
#define QCOM_GENI_SPI_LOOP         0x20u

typedef struct QcomGeniSpiInfo {
    UINT32 fwRevision, protocol, ifDisable, hwParam0, hwParam1;
    UINT32 txFifoDepth, fifoWidthBits;
} QcomGeniSpiInfo;

typedef struct QcomGeniSpi {
    QcomGeniIo se;
    QcomGeniSpiInfo info;
    UINT32 mode, chipSelect;
    UINT32 speedHz;
    UINT32 pollLimit;
    UINT32 lastStatus;
    UINT32 done, failed, timeouts;
    VOID (*delayUs)(VOID *ctx, UINT32 us);
    VOID *delayCtx;
} QcomGeniSpi;

INT32 qcom_geni_spi_read_info(const QcomGeniIo *se, QcomGeniSpiInfo *out);
INT32 qcom_geni_spi_init(QcomGeniSpi *spi, const QcomGeniIo *se,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx);
INT32 qcom_geni_spi_setup(QcomGeniSpi *spi, UINT32 mode, UINT32 chipSelect);
INT32 qcom_geni_spi_set_clock(QcomGeniSpi *spi, UINT32 speedHz, UINT32 srcHz, UINT32 clkSel);
/* One command. len must be 1..(txFifoDepth*4) and 8-bit frames are used. tx and rx may
 * individually be NULL (TX-only / RX-only); keepCs sets the fragmentation parameter. */
INT32 qcom_geni_spi_transfer(QcomGeniSpi *spi, const UINT8 *tx, UINT8 *rx, UINTN len, BOOL keepCs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_GENI_SPI_H */
