/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchDriver.h — L3 Touch driver public ABI (C11-clean, C++20-compatible).
 *
 * NT36532E on qupv3_se2_spi (0x00A88000, CS0, 19.2 MHz, mode 0), GPIO162 IRQ, GPIO100
 * panel ID.  Stage ladder (PIANO_SW_TOUCH / piano-touch, default 0 = INERT):
 *   0 INERT   : init declines immediately, zero SPI/GPIO/I2C/MMIO traffic
 *   1 SURVEY  : read-only GPIO100 panel variant + Trim-ID identify only
 *   2 INIT    : identify + TOUCH-001 firmware validation + host download + calibration
 *               check + host commands; no HID frame processing
 *   3 ACTIVE  : full IRQ-first THP frame -> matrix -> tracker -> 49-byte HID report
 *
 * The platform injects TouchPlatformOps (no weak_import, no heap, no MMIO of its own).
 */
#pragma once
#ifndef PIANO_TOUCH_DRIVER_H
#define PIANO_TOUCH_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TouchPlatformOps {
    VOID *ctx;
    /* One chip-select-framed full-duplex SPI transfer; rx null = TX only; 0 = done. */
    INT32 (*spiXfer)(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len);
    /* Sleep in milliseconds. */
    VOID (*sleepMs)(VOID *ctx, UINT32 ms);
    /* Optional read-only GPIO100 panel-ID level (1 = BOE, 0 = CSOT, other = unknown). */
    INT32 (*readGpio100)(VOID *ctx);
    /* Optional continuous monotonic clock in milliseconds. */
    UINT64 (*nowMs)(VOID *ctx);
    /* Injected firmware image (validated by TOUCH-001; never copied or written to flash). */
    const UINT8 *firmwareData;
    UINT32 firmwareBytes;
    /* SPI transfer limits; 0 selects the driver default (63 KiB write / 8 KiB read). */
    UINT32 maxWrite;
    UINT32 maxRead;
} TouchPlatformOps;

/* Stage 0 returns FALSE (declines the probe) without touching any platform callback.
 * Stage 1 returns TRUE when the trim ID identifies an NT36532E.
 * Stage 2/3 return TRUE only after a validated TOUCH-001 image downloads, the reset
 * state reaches calibrated (0xa3) and the host commands are accepted. */
BOOL piano_touch_init(VOID);
/* Zero all driver state, including the bound ops and the cached HID report. */
VOID piano_touch_reset(VOID);
/* Copy the platform ops into the driver (NULL clears the binding). */
VOID piano_touch_bind_ops(const TouchPlatformOps *ops);

PianoDriverStage piano_touch_stage(VOID);
UINT32 piano_touch_native_mode(VOID);   /* piano-touch-native: 0..2 */
UINT32 piano_touch_flip_mask(VOID);     /* resolved flip bits: bit0 X, bit1 Y */
PianoPanelVariant piano_touch_panel_variant(VOID);

/* thpBlock: one 257-byte transport block (byte 0 zero prefix, bytes 1..256 transport)
 * followed by the THP packet at offset 257.  blockLen is the total byte count.
 * Stage != ACTIVE, a short block, a backwards timestamp, a bad checksum or a malformed
 * packet return FALSE; a recognized handshake (0x77), watchdog (0xfd/0xfe) or data
 * frame returns TRUE.  A watchdog cancels contacts and re-arms matrix learning. */
BOOL piano_touch_process_frame(const UINT8 *thpBlock, UINT32 blockLen, UINT64 nowMs);
/* Copy the latest 49-byte HID report (report ID 1).  FALSE (and *outLen = 0) when the
 * driver is not ACTIVE.  *outLen is set to 49 on success. */
BOOL piano_touch_latest_hid_report(UINT8 outReport[49], UINT32 *outLen);

#ifdef __cplusplus
}
#endif

#endif /* PIANO_TOUCH_DRIVER_H */
