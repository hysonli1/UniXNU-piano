/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightHwAdapter.h — hardware adapter binding the portable BacklightBusOps to two
 * QUPv3 GENI I2C engines (SM8750) and an optional read-only TLMM binding.
 *
 * IC #0: PIANO_BOARD_BUS_HUB_I2C3_BASE (0x0098C000), IC #1: PIANO_BOARD_BUS_SE8_I2C_BASE
 * (0x00880000); both at 7-bit address PIANO_BOARD_I2C_ADDR_KTZ8866 (0x11).
 *
 * Production path (`bind`): each mapped SE window must be at least
 * PIANO_BOARD_BUS_QUP_SE_SIZE (0x4000) and every register access goes through
 * bounds-checked 32-bit volatile MMIO callbacks. The optional TLMM window is read-only:
 * the adapter runs qcomTlmmInit, marks every kPianoReservedGpios entry reserved and reads
 * ONLY GPIO 100 (PIANO_BOARD_PIN_LCD_ID_GPIO) through qcomTlmmGetInput. Its TLMM write
 * callback is deliberately inert, so GPIO 2 (BL_HWEN) can never be written from here.
 *
 * `bindIo` is the same core wiring with caller-provided register I/O; host tests use it
 * with a fake GENI SE responder. Both paths are zero heap, zero static constructors and
 * floating-point free. `writeReg` refuses any register outside {0x04, 0x05, 0x08} as
 * defense in depth on top of the controller's safeWrite() whitelist.
 */
#pragma once
#ifndef PIANO_BACKLIGHT_HW_ADAPTER_H
#define PIANO_BACKLIGHT_HW_ADAPTER_H

#include "types.h"
#include "BacklightDriver.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"
#include "geni/QcomGeniI2c.h"
#include "pinctrl/QcomTlmm.h"

namespace pianobacklight {

constexpr UINT32 kHwIcCount      = 2u;
constexpr UINT32 kHwI2cTimeoutUs = 10000u; /* per GENI I2C transaction */

/* Bounds-checked 32-bit volatile MMIO window. All offsets are byte offsets inside the
 * mapped SE window; unaligned or out-of-window accesses are counted and never reach MMIO. */
struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
};

/* Production binding: mapped SE windows (required, >= 0x4000 each) and an optional mapped
 * TLMM GPIO window (GPIO 0 register block at 0x0F100000). */
struct HwAdapterConfig {
    VOID   *primaryBase;
    UINT32  primarySize;
    VOID   *secondaryBase;
    UINT32  secondarySize;
    VOID   *tlmmBase;
    UINT32  tlmmSize;
    VOID  (*delayUs)(VOID *ctx, UINT32 us);
    VOID   *delayCtx;
};

/* Core binding with caller-provided register I/O (host-test fake GENI SE responder). */
struct HwAdapterIo {
    QcomGeniIo primary;
    QcomGeniIo secondary;
    QcomRegIo  tlmm;      /* optional; rd32/wr32 must both be non-null to bind TLMM */
    UINT32     tlmmSize;  /* TLMM GPIO window size in bytes */
    VOID     (*delayUs)(VOID *ctx, UINT32 us);
    VOID      *delayCtx;
};

class HwAdapter {
public:
    /* Zero all state (including the embedded bus ops). No hardware access. */
    VOID reset();

    /* Bind to mapped hardware windows. Returns FALSE (and leaves the adapter reset) when
     * either SE window is missing or smaller than PIANO_BOARD_BUS_QUP_SE_SIZE, or when the
     * GENI I2C engines refuse initialization. A missing/too-small TLMM window only leaves
     * the panel-strap reader unavailable (readGpio100 returns < 0). */
    BOOL bind(const HwAdapterConfig &config);

    /* Bind to caller-provided register I/O. Same semantics as bind() without the volatile
     * MMIO wrappers (the caller owns register-window bounds checking). */
    BOOL bindIo(const HwAdapterIo &io);

    BOOL bound() const { return bound_; }
    const BacklightBusOps *busOps() const { return &ops_; }

    const QcomGeniIo *seIo(UINT32 ic) const;
    const QcomGeniI2c *i2c(UINT32 ic) const;
    const QcomTlmm *tlmm() const { return &tlmm_; }
    BOOL tlmmReady() const { return tlmmReady_; }

    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;
    UINT32 tlmmReadCount() const { return tlmmReads_; }
    UINT32 tlmmWriteCount() const { return tlmmWrites_; }
    UINT32 lastTlmmReadOffset() const { return tlmmLastRead_; }

private:
    BOOL bindCommon(const HwAdapterIo &io);

    static BOOL ReadRegCallback(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 *outVal);
    static BOOL WriteRegCallback(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 val);
    static VOID DoneCallback(VOID *ctx);
    static INT32 ReadGpio100Callback(VOID *ctx);

    static UINT32 SeMmioRead(VOID *ctx, UINT32 offset);
    static VOID SeMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static UINT32 TlmmRead(VOID *ctx, UINT32 offset);
    static VOID TlmmWrite(VOID *ctx, UINT32 offset, UINT32 value);

    HwMmioWindow seWindow_[kHwIcCount];
    QcomGeniIo   seIo_[kHwIcCount];
    QcomGeniI2c  i2c_[kHwIcCount];
    HwMmioWindow tlmmWindow_;
    QcomRegIo    tlmmIo_;
    QcomTlmm     tlmm_;
    BacklightBusOps ops_;
    UINT32       tlmmReads_;
    UINT32       tlmmWrites_;
    UINT32       tlmmLastRead_;
    BOOL         i2cReady_[kHwIcCount];
    BOOL         tlmmReady_;
    BOOL         bound_;
};

} /* namespace pianobacklight */

#endif /* PIANO_BACKLIGHT_HW_ADAPTER_H */
