/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchHwAdapter.cpp — QcomGeniSpi / QcomTlmm / FirmwareLoader hardware seam.
 *
 * Every buffer is caller-owned; no heap, no static constructors, no floating point.
 * The SPI path segments a logical transfer into FIFO-window chunks with keepCs set on
 * all but the last chunk, so the GENI engine leaves CS asserted across the whole
 * NT36532E transaction.  GPIO100/GPIO162 and firmware loading are optional TLMM /
 * FirmwareLoader bindings: without TLMM the panel strap reads as unknown (CSOT default).
 */
#include "TouchHwAdapter.h"

namespace {

VOID touchHwZero(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID touchHwDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    for (UINT32 i = 0u; i < us; ++i) {
        volatile UINT32 spin = 0u;
        while (spin < 16u) {
            spin = spin + 1u;
        }
    }
}

VOID touchHwSleep(VOID *ctx, UINT32 ms)
{
    TouchHwAdapter *hw = (TouchHwAdapter *)ctx;

    if (hw != 0 && hw->sleepMs != 0) {
        hw->sleepMs(hw->sleepCtx, ms);
        return;
    }
    while (ms > 0u) {
        --ms;
        volatile UINT32 spin = 0u;
        while (spin < 20000u) {
            spin = spin + 1u;
        }
    }
}

const CHAR8 *touchHwSelectName(TouchHwAdapter *hw, const CHAR8 *boeName, const CHAR8 *csotName)
{
    const INT32 level = touchHwReadGpio100(hw);

    if (level == 1) {
        return (boeName != 0 && boeName[0] != 0) ? boeName : PIANO_TOUCH_FW_BOE_NAME;
    }
    return (csotName != 0 && csotName[0] != 0) ? csotName : PIANO_TOUCH_FW_CSOT_NAME;
}

} /* namespace */

extern "C" {

INT32 touchHwInit(TouchHwAdapter *hw, const QcomGeniIo *seIo,
                  const QcomRegIo *tlmmIo, UINT32 tlmmBase, UINT32 tlmmSize,
                  UINT32 tlmmGpioCount)
{
    if (hw == 0) {
        return QCOM_ERR_ARG;
    }
    touchHwZero(hw, sizeof(*hw));
    if (seIo == 0 || seIo->rd == 0 || seIo->wr == 0) {
        return QCOM_ERR_ARG;
    }

    INT32 rc = qcom_geni_spi_init(&hw->spi, seIo, &touchHwDelayUs, hw);
    if (rc != QCOM_OK) {
        return rc;
    }
    rc = qcom_geni_spi_setup(&hw->spi, PIANO_TOUCH_SPI_MODE, PIANO_TOUCH_SPI_CHIP_SELECT);
    if (rc != QCOM_OK) {
        return rc;
    }
    rc = qcom_geni_spi_set_clock(&hw->spi, PIANO_TOUCH_SPI_SPEED_HZ,
                                 PIANO_TOUCH_SPI_SRC_HZ, PIANO_TOUCH_SPI_CLK_SEL);
    if (rc != QCOM_OK) {
        return rc;
    }
    if (hw->spi.info.txFifoDepth == 0u) {
        hw->spi.info.txFifoDepth = QCOM_GENI_FIFO_DEFAULT_DEPTH;
    }
    hw->spiReady = TRUE;

    if (tlmmIo != 0) {
        if (qcomRegIoValid(tlmmIo) == 0 || tlmmGpioCount == 0u || tlmmSize == 0u) {
            return QCOM_ERR_ARG;
        }
        rc = qcomTlmmInit(&hw->tlmm, tlmmIo, tlmmBase, tlmmSize, tlmmGpioCount);
        if (rc != QCOM_OK) {
            return rc;
        }
        /* The Board firmware-reserved pads are never owned by this driver. */
        for (UINT32 i = 0u; i < (UINT32)ARRAY_SIZE(kPianoReservedGpios); ++i) {
            (VOID)qcomTlmmReserve(&hw->tlmm, kPianoReservedGpios[i]);
        }
        hw->tlmmReady = TRUE;
    }
    return QCOM_OK;
}

VOID touchHwReset(TouchHwAdapter *hw)
{
    if (hw != 0) {
        touchHwZero(hw, sizeof(*hw));
    }
}

VOID touchHwSetSleep(TouchHwAdapter *hw, TouchHwSleepFn fn, VOID *ctx)
{
    if (hw == 0) {
        return;
    }
    hw->sleepMs = fn;
    hw->sleepCtx = ctx;
}

INT32 touchHwSpiXfer(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len)
{
    TouchHwAdapter *hw = (TouchHwAdapter *)ctx;

    if (hw == 0 || hw->spiReady == FALSE || len == 0u || (tx == 0 && rx == 0)) {
        return -1;
    }
    UINT32 words = hw->spi.info.txFifoDepth;
    if (words == 0u) {
        /* Defensive fallback: QcomGeniSpi rejects any length when the depth reads zero. */
        words = QCOM_GENI_FIFO_DEFAULT_DEPTH;
        hw->spi.info.txFifoDepth = words;
    }
    UINT32 chunk = words * 4u;
    if (chunk == 0u) {
        chunk = QCOM_GENI_FIFO_DEFAULT_DEPTH * 4u;
    }

    UINT32 done = 0u;
    while (done < len) {
        UINT32 n = len - done;
        if (n > chunk) {
            n = chunk;
        }
        const BOOL keepCs = ((done + n) < len) ? TRUE : FALSE;
        const INT32 rc = qcom_geni_spi_transfer(&hw->spi, tx != 0 ? tx + done : 0,
                                                rx != 0 ? rx + done : 0, (UINTN)n, keepCs);
        if (rc != QCOM_OK) {
            return rc;
        }
        done += n;
    }
    return 0;
}

INT32 touchHwReadGpio100(VOID *ctx)
{
    TouchHwAdapter *hw = (TouchHwAdapter *)ctx;

    if (hw == 0 || hw->tlmmReady == FALSE) {
        return -1;
    }
    BOOL level = (BOOL)0;
    if (qcomTlmmGetInput(&hw->tlmm, PIANO_BOARD_PIN_LCD_ID_GPIO, &level) != QCOM_OK) {
        return -1;
    }
    return level ? 1 : 0;
}

BOOL touchHwIrqStatus(TouchHwAdapter *hw, UINT32 *outStatus)
{
    if (hw == 0 || hw->tlmmReady == FALSE || outStatus == 0) {
        return FALSE;
    }
    UINT32 status = 0u;
    if (qcomTlmmIrqStatus(&hw->tlmm, PIANO_BOARD_PIN_TOUCH_IRQ_GPIO, &status) != QCOM_OK) {
        return FALSE;
    }
    *outStatus = status;
    return TRUE;
}

BOOL touchHwIrqClear(TouchHwAdapter *hw, UINT32 bits)
{
    if (hw == 0 || hw->tlmmReady == FALSE) {
        return FALSE;
    }
    return (qcomTlmmIrqClear(&hw->tlmm, PIANO_BOARD_PIN_TOUCH_IRQ_GPIO, bits) == QCOM_OK)
               ? TRUE
               : FALSE;
}

VOID touchHwBindOps(TouchHwAdapter *hw, TouchPlatformOps *outOps)
{
    if (outOps == 0) {
        return;
    }
    touchHwZero(outOps, sizeof(*outOps));
    if (hw == 0) {
        return;
    }
    outOps->ctx = hw;
    outOps->spiXfer = &touchHwSpiXfer;
    outOps->sleepMs = &touchHwSleep;
    outOps->readGpio100 = (hw->tlmmReady != FALSE) ? &touchHwReadGpio100 : 0;
    outOps->nowMs = 0;
    outOps->firmwareData = 0;
    outOps->firmwareBytes = 0u;
    outOps->maxWrite = 0u; /* driver default: 63 KiB */
    outOps->maxRead = 0u;  /* driver default: 8 KiB */
}

const CHAR8 *touchHwFirmwareName(TouchHwAdapter *hw)
{
    const INT32 level = touchHwReadGpio100(hw);
    return (level == 1) ? PIANO_TOUCH_FW_BOE_NAME : PIANO_TOUCH_FW_CSOT_NAME;
}

const CHAR8 *touchHwFirmwarePath(TouchHwAdapter *hw)
{
    const INT32 level = touchHwReadGpio100(hw);
    return (level == 1) ? PIANO_TOUCH_FW_BOE_PATH : PIANO_TOUCH_FW_CSOT_PATH;
}

INT32 touchHwLoadFirmware(TouchHwAdapter *hw, const PianoFirmwareReader *reader,
                          const CHAR8 *boeName, const CHAR8 *csotName,
                          UINT8 *buffer, UINT32 capacity, UINT32 *outBytes,
                          const UINT8 *expectedSha256)
{
    if (hw == 0 || reader == 0 || buffer == 0 || outBytes == 0) {
        return PIANO_FW_ERR_ARG;
    }
    *outBytes = 0u;

    const CHAR8 *name = touchHwSelectName(hw, boeName, csotName);
    if (expectedSha256 != 0) {
        UINT8 chunk[256];
        const INT32 vrc = pianoFirmwareVerifySha256(reader, name, expectedSha256, chunk,
                                                     (UINT32)sizeof(chunk));
        if (vrc != PIANO_FW_OK) {
            return vrc;
        }
    }

    UINT32 size = 0u;
    INT32 rc = pianoFirmwareSize(reader, name, &size);
    if (rc != PIANO_FW_OK) {
        return rc;
    }
    if (size == 0u || size > capacity || size > PIANO_TOUCH_FW_MAX_BYTES) {
        return PIANO_FW_ERR_RANGE;
    }

    UINT32 offset = 0u;
    while (offset < size) {
        UINT32 want = size - offset;
        if (want > 0x00010000u) {
            want = 0x00010000u;
        }
        UINT32 got = 0u;
        rc = pianoFirmwareRead(reader, name, offset, buffer + offset, want, &got);
        if (rc != PIANO_FW_OK) {
            return rc;
        }
        if (got == 0u) {
            return PIANO_FW_ERR_IO;
        }
        offset += got;
    }
    *outBytes = offset;
    return PIANO_FW_OK;
}

} /* extern "C" */
