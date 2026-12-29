/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchHwAdapter.h — hardware seam for the NT36532E touch driver (L3 Touch).
 *
 * Binds TouchPlatformOps to the real platform blocks through the reusable Qcom layers:
 *   - qupv3_se2_spi GENI SPI master (0x00A88000, CS0, mode 0, 19.2 MHz) with keep-CS
 *     chunking across FIFO windows so one logical NT36532E transfer stays chip-select-
 *     framed from the controller's point of view;
 *   - optional TLMM (GPIO100 panel strap, GPIO162 IRQ status / write-1-clear), with the
 *     Board firmware-reserved pads marked reserved before any access;
 *   - external firmware through Common/fs/FirmwareLoader.h into a caller-owned buffer.
 *
 * No firmware is embedded here.  Zero heap, zero static constructors, zero floating
 * point, no IOKit/STL/libc headers: host tests and the XNU wrapper share this file.
 */
#pragma once
#ifndef PIANO_TOUCH_HW_ADAPTER_H
#define PIANO_TOUCH_HW_ADAPTER_H

#include "types.h"
#include "TouchDriver.h"
#include "BusMap.h"
#include "PinMap.h"
#include "geni/QcomGeniSpi.h"
#include "pinctrl/QcomTlmm.h"
#include "fs/FirmwareLoader.h"

/* Canonical external firmware locations on the ESP FAT32 volume (never embedded). */
#define PIANO_TOUCH_FW_BOE_PATH    PIANO_FW_ESP_DIR "/nt36532_boe.bin"
#define PIANO_TOUCH_FW_CSOT_PATH   PIANO_FW_ESP_DIR "/nt36532_csot.bin"
#define PIANO_TOUCH_FW_BOE_NAME    "nt36532_boe.bin"
#define PIANO_TOUCH_FW_CSOT_NAME   "nt36532_csot.bin"
#define PIANO_TOUCH_FW_MAX_BYTES   ((UINT32)0x00100000u) /* NT36532E image ceiling */

/* QUPv3 SE2 SPI facts (same values as Nt36532Protocol.h's kTouchSpi*). */
#define PIANO_TOUCH_SPI_SE_BASE        ((UINT32)PIANO_BOARD_BUS_SE2_SPI_BASE)
#define PIANO_TOUCH_SPI_WINDOW_BYTES   ((UINT32)PIANO_BOARD_BUS_QUP_SE_SIZE)
#define PIANO_TOUCH_SPI_SPEED_HZ       ((UINT32)19200000u)
#define PIANO_TOUCH_SPI_SRC_HZ         ((UINT32)100000000u)
#define PIANO_TOUCH_SPI_CLK_SEL        ((UINT32)0u)
#define PIANO_TOUCH_SPI_CHIP_SELECT    ((UINT32)0u)
#define PIANO_TOUCH_SPI_MODE           ((UINT32)0u)

/* The Board TLMM window starts at the controller (0x0F000000); QcomTlmm pad offsets
 * start at the GPIO control block (0x0F100000).  A full-window mapping is shifted by
 * this amount before it is handed to QcomTlmm. */
#define PIANO_TOUCH_TLMM_GPIO_OFFSET   ((UINT32)(PIANO_BOARD_TLMM_GPIO_BASE - PIANO_BOARD_TLMM_BASE))
#define PIANO_TOUCH_TLMM_GPIO_COUNT    ((UINT32)PIANO_BOARD_TLMM_GPIO_COUNT)

typedef VOID (*TouchHwSleepFn)(VOID *ctx, UINT32 ms);

typedef struct TouchHwAdapter {
    QcomGeniSpi spi;
    QcomTlmm tlmm;
    BOOL spiReady;
    BOOL tlmmReady;
    TouchHwSleepFn sleepMs;
    VOID *sleepCtx;
} TouchHwAdapter;

#ifdef __cplusplus
extern "C" {
#endif

/* Bind the adapter to an already-mapped SE2 window through seIo and to an optional
 * TLMM GPIO window through tlmmIo (tlmmBase/tlmmSize/tlmmGpioCount describe that
 * window; pass tlmmIo == NULL for "no TLMM").  All register access is callback-only. */
INT32 touchHwInit(TouchHwAdapter *hw, const QcomGeniIo *seIo,
                  const QcomRegIo *tlmmIo, UINT32 tlmmBase, UINT32 tlmmSize,
                  UINT32 tlmmGpioCount);
VOID touchHwReset(TouchHwAdapter *hw);
/* Optional blocking sleep used for the protocol's inter-command delays.  When unset the
 * adapter spins; the XNU wrapper installs IOSleep here. */
VOID touchHwSetSleep(TouchHwAdapter *hw, TouchHwSleepFn fn, VOID *ctx);

/* TouchPlatformOps callbacks.  touchHwSpiXfer() segments arbitrary lengths into
 * GENI FIFO-sized keep-CS chunks (txFifoDepth * 4 bytes; 16 words when zero). */
INT32 touchHwSpiXfer(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len);
INT32 touchHwReadGpio100(VOID *ctx);

/* GPIO162 helpers for the interrupt owner: read INTR_STATUS, write-1-clear bits. */
BOOL touchHwIrqStatus(TouchHwAdapter *hw, UINT32 *outStatus);
BOOL touchHwIrqClear(TouchHwAdapter *hw, UINT32 bits);

/* Fill *outOps with callbacks bound to hw.  firmwareData/firmwareBytes are left zero:
 * the caller binds the (injected or externally loaded) image. */
VOID touchHwBindOps(TouchHwAdapter *hw, TouchPlatformOps *outOps);

/* Firmware selection from the GPIO100 strap: 1 = BOE, 0 = CSOT (unknown -> CSOT, which
 * matches the driver's auto flip default).  Name is the bare reader name; path is the
 * canonical ESP path. */
const CHAR8 *touchHwFirmwareName(TouchHwAdapter *hw);
const CHAR8 *touchHwFirmwarePath(TouchHwAdapter *hw);

/* Load the strap-selected image from reader into the caller's buffer (capacity bytes).
 * boeName/csotName are optional overrides (for example DT firmware-boe/firmware-csot
 * properties); NULL selects the canonical bare names.  expectedSha256, when non-NULL,
 * must match the streamed file (pianoFirmwareVerifySha256).  On success *outBytes is
 * the image size; on failure it is 0.  No allocation happens here. */
INT32 touchHwLoadFirmware(TouchHwAdapter *hw, const PianoFirmwareReader *reader,
                          const CHAR8 *boeName, const CHAR8 *csotName,
                          UINT8 *buffer, UINT32 capacity, UINT32 *outBytes,
                          const UINT8 *expectedSha256);

#ifdef __cplusplus
}
#endif

#endif /* PIANO_TOUCH_HW_ADAPTER_H */
