/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightHwAdapter.cpp — QUPv3 GENI I2C + optional read-only TLMM binding for the
 * dual-KTZ8866 backlight controller.
 *
 * Hardware safety:
 *   - The two SE windows are accessed only through 32-bit volatile MMIO callbacks that
 *     reject unaligned and out-of-window offsets before touching memory.
 *   - TLMM is strictly read-only: qcomTlmmInit + qcomTlmmReserve for the board's
 *     firmware-reserved pads, then qcomTlmmGetInput(GPIO 100) for the panel strap. The
 *     TLMM write callback is an inert counter, so GPIO 2 (BL_HWEN) can never be written.
 *   - The BacklightDriver/Ktz8866 controller enforces the {0x04, 0x05, 0x08} whitelist
 *     before calling writeReg; the adapter's writeReg repeats that check as defense in
 *     depth, so no other KTZ8866 register can reach GENI from this path.
 *
 * Zero heap, zero static constructors, no floating point, no IOKit.
 */
#include "types.h"
#include "BacklightHwAdapter.h"

namespace pianobacklight {

namespace {

/* True when [offset, offset + 4) is an aligned 32-bit word inside the window. */
inline BOOL WindowRangeOk(const HwMmioWindow *window, UINT32 offset)
{
    if (window == 0 || window->words == 0) {
        return FALSE;
    }
    if ((offset & 3u) != 0u) {
        return FALSE;
    }
    if (offset > window->sizeBytes || (window->sizeBytes - offset) < 4u) {
        return FALSE;
    }
    return TRUE;
}

} /* namespace */

VOID HwAdapter::reset()
{
    UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
    for (UINTN i = 0u; i < sizeof(HwAdapter); ++i) {
        bytes[i] = 0u;
    }
}

const QcomGeniIo *HwAdapter::seIo(UINT32 ic) const
{
    return (ic < kHwIcCount) ? &seIo_[ic] : 0;
}

const QcomGeniI2c *HwAdapter::i2c(UINT32 ic) const
{
    return (ic < kHwIcCount) ? &i2c_[ic] : 0;
}

UINT32 HwAdapter::outOfRangeReads() const
{
    return seWindow_[0].outOfRangeReads + seWindow_[1].outOfRangeReads +
           tlmmWindow_.outOfRangeReads;
}

UINT32 HwAdapter::outOfRangeWrites() const
{
    return seWindow_[0].outOfRangeWrites + seWindow_[1].outOfRangeWrites +
           tlmmWindow_.outOfRangeWrites;
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    HwAdapterIo io = {};

    reset();
    if (config.primaryBase == 0 || config.primarySize < PIANO_BOARD_BUS_QUP_SE_SIZE) {
        return FALSE;
    }
    if (config.secondaryBase == 0 || config.secondarySize < PIANO_BOARD_BUS_QUP_SE_SIZE) {
        return FALSE;
    }

    seWindow_[0].words = reinterpret_cast<volatile UINT32 *>(config.primaryBase);
    seWindow_[0].sizeBytes = config.primarySize;
    seWindow_[1].words = reinterpret_cast<volatile UINT32 *>(config.secondaryBase);
    seWindow_[1].sizeBytes = config.secondarySize;

    seIo_[0].ctx = &seWindow_[0];
    seIo_[0].rd = &HwAdapter::SeMmioRead;
    seIo_[0].wr = &HwAdapter::SeMmioWrite;
    seIo_[1].ctx = &seWindow_[1];
    seIo_[1].rd = &HwAdapter::SeMmioRead;
    seIo_[1].wr = &HwAdapter::SeMmioWrite;
    io.primary = seIo_[0];
    io.secondary = seIo_[1];

    if (config.tlmmBase != 0 && config.tlmmSize != 0) {
        tlmmWindow_.words = reinterpret_cast<volatile UINT32 *>(config.tlmmBase);
        tlmmWindow_.sizeBytes = config.tlmmSize;
        tlmmIo_.ctx = this;
        tlmmIo_.rd32 = &HwAdapter::TlmmRead;
        tlmmIo_.wr32 = &HwAdapter::TlmmWrite;
        tlmmIo_.udelay = 0;
        io.tlmm = tlmmIo_;
        io.tlmmSize = config.tlmmSize;
    }

    io.delayUs = config.delayUs;
    io.delayCtx = config.delayCtx;
    return bindCommon(io);
}

BOOL HwAdapter::bindIo(const HwAdapterIo &io)
{
    reset();
    return bindCommon(io);
}

BOOL HwAdapter::bindCommon(const HwAdapterIo &io)
{
    if (io.primary.rd == 0 || io.primary.wr == 0 || io.secondary.rd == 0 ||
        io.secondary.wr == 0) {
        reset();
        return FALSE;
    }

    seIo_[0] = io.primary;
    seIo_[1] = io.secondary;
    if (qcom_geni_i2c_init(&i2c_[0], &seIo_[0], PIANO_BOARD_I2C_ADDR_KTZ8866,
                           io.delayUs, io.delayCtx) != QCOM_OK) {
        reset();
        return FALSE;
    }
    i2cReady_[0] = TRUE;
    if (qcom_geni_i2c_init(&i2c_[1], &seIo_[1], PIANO_BOARD_I2C_ADDR_KTZ8866,
                           io.delayUs, io.delayCtx) != QCOM_OK) {
        reset();
        return FALSE;
    }
    i2cReady_[1] = TRUE;

    /* Optional read-only TLMM: enough pads to reach GPIO 100 and both register callbacks. */
    if (io.tlmm.rd32 != 0 && io.tlmm.wr32 != 0 &&
        io.tlmmSize >= (PIANO_BOARD_PIN_LCD_ID_GPIO + 1u) * PIANO_BOARD_TLMM_GPIO_STRIDE) {
        UINT32 gpioCount = io.tlmmSize / PIANO_BOARD_TLMM_GPIO_STRIDE;
        if (gpioCount > PIANO_BOARD_TLMM_GPIO_COUNT) {
            gpioCount = PIANO_BOARD_TLMM_GPIO_COUNT;
        }
        tlmmIo_ = io.tlmm;
        if (qcomTlmmInit(&tlmm_, &tlmmIo_, (UINT32)PIANO_BOARD_TLMM_GPIO_BASE,
                         io.tlmmSize, gpioCount) == QCOM_OK) {
            BOOL ok = TRUE;
            for (UINT32 i = 0u; i < PIANO_BOARD_RESERVED_GPIO_COUNT; ++i) {
                if (qcomTlmmReserve(&tlmm_, kPianoReservedGpios[i]) != QCOM_OK) {
                    ok = FALSE;
                    break;
                }
            }
            tlmmReady_ = ok;
        }
    }

    ops_.ctx = this;
    ops_.readReg = &HwAdapter::ReadRegCallback;
    ops_.writeReg = &HwAdapter::WriteRegCallback;
    ops_.done = &HwAdapter::DoneCallback;
    ops_.readGpio100 = &HwAdapter::ReadGpio100Callback;
    bound_ = TRUE;
    return TRUE;
}

/* ---- BacklightBusOps callbacks --------------------------------------------------------- */

BOOL HwAdapter::ReadRegCallback(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 *outVal)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0 || icIndex >= kHwIcCount || outVal == 0 ||
        self->i2cReady_[icIndex] == FALSE) {
        return FALSE;
    }
    return (qcom_geni_i2c_read_reg(&self->i2c_[icIndex], reg, outVal,
                                   kHwI2cTimeoutUs) == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::WriteRegCallback(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 val)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0 || icIndex >= kHwIcCount || self->i2cReady_[icIndex] == FALSE) {
        return FALSE;
    }
    /* Defense in depth: the controller's safeWrite() already enforces this whitelist, but
     * the bus callback refuses every other register (LCD bias 0x09..0x0E, config, FLAG,
     * options/PWM/ramps/current) before a GENI transaction can be issued. */
    if (reg != 0x04u && reg != 0x05u && reg != 0x08u) {
        return FALSE;
    }
    return (qcom_geni_i2c_write_reg(&self->i2c_[icIndex], reg, val,
                                    kHwI2cTimeoutUs) == QCOM_OK) ? TRUE : FALSE;
}

VOID HwAdapter::DoneCallback(VOID *ctx)
{
    (VOID)ctx; /* single-shot GENI transactions already release the bus */
}

INT32 HwAdapter::ReadGpio100Callback(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    BOOL level = FALSE;

    if (self == 0 || self->tlmmReady_ == FALSE) {
        return -1;
    }
    if (qcomTlmmGetInput(&self->tlmm_, PIANO_BOARD_PIN_LCD_ID_GPIO, &level) != QCOM_OK) {
        return -1;
    }
    return (level != FALSE) ? 1 : 0;
}

/* ---- bounds-checked volatile MMIO ------------------------------------------------------ */

UINT32 HwAdapter::SeMmioRead(VOID *ctx, UINT32 offset)
{
    HwMmioWindow *window = reinterpret_cast<HwMmioWindow *>(ctx);

    if (window == 0) {
        return 0u;
    }
    if (WindowRangeOk(window, offset) == FALSE) {
        window->outOfRangeReads++;
        return 0u;
    }
    return window->words[offset >> 2];
}

VOID HwAdapter::SeMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwMmioWindow *window = reinterpret_cast<HwMmioWindow *>(ctx);

    if (window == 0) {
        return;
    }
    if (WindowRangeOk(window, offset) == FALSE) {
        window->outOfRangeWrites++;
        return;
    }
    window->words[offset >> 2] = value;
}

UINT32 HwAdapter::TlmmRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0) {
        return 0u;
    }
    self->tlmmReads_++;
    self->tlmmLastRead_ = offset;
    if (WindowRangeOk(&self->tlmmWindow_, offset) == FALSE) {
        self->tlmmWindow_.outOfRangeReads++;
        return 0u;
    }
    return self->tlmmWindow_.words[offset >> 2];
}

VOID HwAdapter::TlmmWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    (VOID)offset;
    (VOID)value;
    if (self == 0) {
        return;
    }
    /* Deliberately inert: the backlight adapter owns no pin configuration. GPIO 2
     * (BL_HWEN) must never be written, so even a stray qcomTlmmSet* call is swallowed. */
    self->tlmmWrites_++;
}

} /* namespace pianobacklight */
