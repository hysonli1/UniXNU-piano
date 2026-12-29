/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomBitI2c.c — Open-drain bit-bang I2C master over generic callbacks or QcomTlmm (L1). */
#include "types.h"
#include "QcomBitI2c.h"

static BOOL BitI2cIoValid(const QcomBitI2cIo *io)
{
    if (io == 0) {
        return (BOOL)0;
    }
    if (io->sdaSet == 0 || io->sclSet == 0 ||
        io->sdaRead == 0 || io->sclRead == 0) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

static VOID BitI2cDelay(const QcomBitI2c *bus, UINT32 us)
{
    if (bus->io.delayUs != 0 && us != 0u) {
        bus->io.delayUs(bus->io.ctx, us);
    }
}

static VOID BitI2cHalf(const QcomBitI2c *bus)
{
    BitI2cDelay(bus, bus->halfUs);
}

static VOID BitI2cSda(const QcomBitI2c *bus, BOOL release)
{
    bus->io.sdaSet(bus->io.ctx, release);
}

static VOID BitI2cScl(const QcomBitI2c *bus, BOOL release)
{
    bus->io.sclSet(bus->io.ctx, release);
}

static BOOL BitI2cReadSda(const QcomBitI2c *bus)
{
    return bus->io.sdaRead(bus->io.ctx);
}

static BOOL BitI2cReadScl(const QcomBitI2c *bus)
{
    return bus->io.sclRead(bus->io.ctx);
}

/* Release SCL and wait until the line reads high (handles slave clock stretching). */
static BOOL BitI2cSclReleaseHigh(const QcomBitI2c *bus)
{
    UINT32 waited = 0u;

    BitI2cScl(bus, (BOOL)1);
    while (BitI2cReadScl(bus) == (BOOL)0) {
        UINT32 step;
        if (waited >= bus->stretchUs) {
            return (BOOL)0;
        }
        step = (waited < 16u) ? 1u : 10u;
        if (step > (bus->stretchUs - waited)) {
            step = bus->stretchUs - waited;
        }
        BitI2cDelay(bus, step);
        waited += step;
    }
    return (BOOL)1;
}

static BOOL BitI2cStart(const QcomBitI2c *bus)
{
    BitI2cSda(bus, (BOOL)1);
    BitI2cHalf(bus);
    if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
        return (BOOL)0;
    }
    BitI2cHalf(bus);
    BitI2cSda(bus, (BOOL)0);
    BitI2cHalf(bus);
    BitI2cScl(bus, (BOOL)0);
    BitI2cHalf(bus);
    return (BOOL)1;
}

static VOID BitI2cStop(const QcomBitI2c *bus)
{
    BitI2cSda(bus, (BOOL)0);
    BitI2cHalf(bus);
    (VOID)BitI2cSclReleaseHigh(bus);
    BitI2cHalf(bus);
    BitI2cSda(bus, (BOOL)1);
    BitI2cHalf(bus);
}

static INT32 BitI2cWriteByte(const QcomBitI2c *bus, UINT8 value, BOOL *outAck)
{
    UINT32 bit;

    for (bit = 0u; bit < 8u; ++bit) {
        const BOOL release = (((value >> (7u - bit)) & 1u) != 0u) ? (BOOL)1 : (BOOL)0;
        BitI2cSda(bus, release);
        BitI2cHalf(bus);
        if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
            return QCOM_ERR_TIMEOUT;
        }
        BitI2cHalf(bus);
        BitI2cScl(bus, (BOOL)0);
        BitI2cHalf(bus);
    }

    /* Sample ACK bit: slave pulls SDA low for ACK. */
    BitI2cSda(bus, (BOOL)1);
    BitI2cHalf(bus);
    if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
        return QCOM_ERR_TIMEOUT;
    }
    BitI2cHalf(bus);
    *outAck = (BitI2cReadSda(bus) == (BOOL)0) ? (BOOL)1 : (BOOL)0;
    BitI2cScl(bus, (BOOL)0);
    BitI2cHalf(bus);
    return QCOM_OK;
}

static INT32 BitI2cReadByte(const QcomBitI2c *bus, BOOL sendAck, UINT8 *outValue)
{
    UINT32 bit;
    UINT8 value = 0u;

    BitI2cSda(bus, (BOOL)1);
    for (bit = 0u; bit < 8u; ++bit) {
        BitI2cHalf(bus);
        if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
            return QCOM_ERR_TIMEOUT;
        }
        BitI2cHalf(bus);
        value = (UINT8)((value << 1) | (BitI2cReadSda(bus) ? 1u : 0u));
        BitI2cScl(bus, (BOOL)0);
        BitI2cHalf(bus);
    }

    /* Master ACK (drive low) or NACK (release high). */
    BitI2cSda(bus, sendAck ? (BOOL)0 : (BOOL)1);
    BitI2cHalf(bus);
    if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
        BitI2cSda(bus, (BOOL)1);
        return QCOM_ERR_TIMEOUT;
    }
    BitI2cHalf(bus);
    BitI2cScl(bus, (BOOL)0);
    BitI2cHalf(bus);
    BitI2cSda(bus, (BOOL)1);
    *outValue = value;
    return QCOM_OK;
}

static VOID BitI2cTlmmSet(QcomTlmm *tlmm, UINT32 gpio, BOOL release)
{
    if (tlmm == 0) {
        return;
    }
    if (release != (BOOL)0) {
        /* Release to board pull-up (input mode, output disabled). */
        (VOID)qcomTlmmSetCfg(tlmm, gpio, QCOM_TLMM_PULL_UP, 0u, 0u, (BOOL)0);
    } else {
        /* Drive low strictly open-drain: latch output=0 before enabling output driver. */
        if (qcomTlmmSetOutput(tlmm, gpio, (BOOL)0) == QCOM_OK) {
            (VOID)qcomTlmmSetCfg(tlmm, gpio, QCOM_TLMM_PULL_NONE, 0u, 0u, (BOOL)1);
        }
    }
}

static VOID BitI2cTlmmSdaSet(VOID *ctx, BOOL release)
{
    QcomBitI2cTlmmCtx *tc = (QcomBitI2cTlmmCtx *)ctx;
    BitI2cTlmmSet(tc->tlmm, tc->sdaGpio, release);
}

static VOID BitI2cTlmmSclSet(VOID *ctx, BOOL release)
{
    QcomBitI2cTlmmCtx *tc = (QcomBitI2cTlmmCtx *)ctx;
    BitI2cTlmmSet(tc->tlmm, tc->sclGpio, release);
}

static BOOL BitI2cTlmmSdaRead(VOID *ctx)
{
    QcomBitI2cTlmmCtx *tc = (QcomBitI2cTlmmCtx *)ctx;
    BOOL level = (BOOL)0;
    if (qcomTlmmGetInput(tc->tlmm, tc->sdaGpio, &level) != QCOM_OK) {
        return (BOOL)0;
    }
    return level;
}

static BOOL BitI2cTlmmSclRead(VOID *ctx)
{
    QcomBitI2cTlmmCtx *tc = (QcomBitI2cTlmmCtx *)ctx;
    BOOL level = (BOOL)0;
    if (qcomTlmmGetInput(tc->tlmm, tc->sclGpio, &level) != QCOM_OK) {
        return (BOOL)0;
    }
    return level;
}

static VOID BitI2cTlmmDelayUs(VOID *ctx, UINT32 us)
{
    QcomBitI2cTlmmCtx *tc = (QcomBitI2cTlmmCtx *)ctx;
    if (tc->delayUs != 0 && us != 0u) {
        tc->delayUs(tc->delayCtx, us);
    }
}

INT32 qcomBitI2cInit(QcomBitI2c *bus, const QcomBitI2cIo *io,
                     UINT32 halfUs, UINT32 stretchUs, UINT32 busFreeUs)
{
    UINT8 *p;
    UINTN i;

    if (bus == 0 || BitI2cIoValid(io) == (BOOL)0) {
        return QCOM_ERR_ARG;
    }
    p = (UINT8 *)bus;
    for (i = 0u; i < sizeof(*bus); ++i) {
        p[i] = 0u;
    }
    bus->io = *io;
    bus->halfUs = (halfUs != 0u) ? halfUs : QCOM_BIT_I2C_DEFAULT_HALF_US;
    bus->stretchUs = (stretchUs != 0u) ? stretchUs : QCOM_BIT_I2C_DEFAULT_STRETCH_US;
    bus->busFreeUs = busFreeUs;
    return QCOM_OK;
}

INT32 qcomBitI2cBindTlmm(QcomBitI2c *bus, QcomBitI2cTlmmCtx *tlmmCtx,
                         QcomTlmm *tlmm, UINT32 sdaGpio, UINT32 sclGpio,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx,
                         UINT32 halfUs, UINT32 stretchUs, UINT32 busFreeUs)
{
    QcomBitI2cIo io;

    if (bus == 0 || tlmmCtx == 0 || tlmm == 0 || !qcomRegIoValid(&tlmm->io)) {
        return QCOM_ERR_ARG;
    }
    if (sdaGpio == sclGpio || sdaGpio >= tlmm->gpioCount || sclGpio >= tlmm->gpioCount) {
        return QCOM_ERR_ARG;
    }
    if (qcomTlmmIsReserved(tlmm, sdaGpio) != (BOOL)0 ||
        qcomTlmmIsReserved(tlmm, sclGpio) != (BOOL)0) {
        return QCOM_ERR_BUSY;
    }

    tlmmCtx->tlmm = tlmm;
    tlmmCtx->sdaGpio = sdaGpio;
    tlmmCtx->sclGpio = sclGpio;
    tlmmCtx->delayUs = delayUs;
    tlmmCtx->delayCtx = delayCtx;

    io.ctx = tlmmCtx;
    io.sdaSet = BitI2cTlmmSdaSet;
    io.sclSet = BitI2cTlmmSclSet;
    io.sdaRead = BitI2cTlmmSdaRead;
    io.sclRead = BitI2cTlmmSclRead;
    io.delayUs = (delayUs != 0) ? BitI2cTlmmDelayUs : 0;

    return qcomBitI2cInit(bus, &io, halfUs, stretchUs, busFreeUs);
}

VOID qcomBitI2cSetPreHook(QcomBitI2c *bus,
                          VOID (*hook)(VOID *ctx, QcomBitI2c *bus), VOID *hookCtx)
{
    if (bus == 0) {
        return;
    }
    bus->preHook = hook;
    bus->preHookCtx = hookCtx;
}

INT32 qcomBitI2cRecover(QcomBitI2c *bus)
{
    UINT32 i;

    if (bus == 0 || BitI2cIoValid(&bus->io) == (BOOL)0) {
        return QCOM_ERR_ARG;
    }
    bus->recoveries++;
    BitI2cSda(bus, (BOOL)1);
    if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
        bus->errors++;
        return QCOM_ERR_TIMEOUT;
    }
    BitI2cHalf(bus);
    for (i = 0u; i < 9u && BitI2cReadSda(bus) == (BOOL)0; ++i) {
        BitI2cScl(bus, (BOOL)0);
        BitI2cHalf(bus);
        if (BitI2cSclReleaseHigh(bus) == (BOOL)0) {
            bus->errors++;
            return QCOM_ERR_TIMEOUT;
        }
        BitI2cHalf(bus);
    }
    BitI2cStop(bus);
    if (BitI2cReadSda(bus) == (BOOL)0 || BitI2cReadScl(bus) == (BOOL)0) {
        bus->errors++;
        return QCOM_ERR_BUSY;
    }
    return QCOM_OK;
}

static INT32 BitI2cRun(QcomBitI2c *bus, UINT8 addr7,
                       const UINT8 *tx, UINT32 txLen,
                       UINT8 *rx, UINT32 rxLen)
{
    UINT32 i;
    INT32 rc;
    BOOL acked = (BOOL)0;

    if (bus == 0 || BitI2cIoValid(&bus->io) == (BOOL)0 || addr7 > 0x7Fu) {
        return QCOM_ERR_ARG;
    }
    if (txLen == 0u && rxLen == 0u) {
        return QCOM_ERR_ARG;
    }
    if (txLen > QCOM_BIT_I2C_MAX_TRANSFER || rxLen > QCOM_BIT_I2C_MAX_TRANSFER) {
        return QCOM_ERR_ARG;
    }
    if ((txLen > 0u && tx == 0) || (rxLen > 0u && rx == 0)) {
        return QCOM_ERR_ARG;
    }

    if (bus->preHook != 0 && bus->inHook == (BOOL)0) {
        bus->inHook = (BOOL)1;
        bus->preHook(bus->preHookCtx, bus);
        bus->inHook = (BOOL)0;
    }

    bus->failedByte = 0u;
    if (BitI2cReadSda(bus) == (BOOL)0 || BitI2cReadScl(bus) == (BOOL)0) {
        rc = qcomBitI2cRecover(bus);
        if (rc != QCOM_OK) {
            return rc;
        }
    }

    if (txLen > 0u) {
        if (BitI2cStart(bus) == (BOOL)0) {
            BitI2cStop(bus);
            bus->errors++;
            return QCOM_ERR_TIMEOUT;
        }
        rc = BitI2cWriteByte(bus, (UINT8)((addr7 << 1) | 0u), &acked);
        if (rc != QCOM_OK) {
            BitI2cStop(bus);
            bus->errors++;
            return rc;
        }
        if (acked == (BOOL)0) {
            BitI2cStop(bus);
            bus->errors++;
            return QCOM_ERR_NODEV;
        }
        for (i = 0u; i < txLen; ++i) {
            rc = BitI2cWriteByte(bus, tx[i], &acked);
            if (rc != QCOM_OK) {
                bus->failedByte = i;
                BitI2cStop(bus);
                bus->errors++;
                return rc;
            }
            if (acked == (BOOL)0) {
                bus->failedByte = i;
                BitI2cStop(bus);
                bus->errors++;
                return QCOM_ERR_IO;
            }
        }
    }

    if (rxLen > 0u) {
        if (BitI2cStart(bus) == (BOOL)0) {
            BitI2cStop(bus);
            bus->errors++;
            return QCOM_ERR_TIMEOUT;
        }
        rc = BitI2cWriteByte(bus, (UINT8)((addr7 << 1) | 1u), &acked);
        if (rc != QCOM_OK) {
            BitI2cStop(bus);
            bus->errors++;
            return rc;
        }
        if (acked == (BOOL)0) {
            BitI2cStop(bus);
            bus->errors++;
            return QCOM_ERR_NODEV;
        }
        for (i = 0u; i < rxLen; ++i) {
            const BOOL sendAck = (i + 1u < rxLen) ? (BOOL)1 : (BOOL)0;
            rc = BitI2cReadByte(bus, sendAck, &rx[i]);
            if (rc != QCOM_OK) {
                bus->failedByte = i;
                BitI2cStop(bus);
                bus->errors++;
                return rc;
            }
        }
    }

    BitI2cStop(bus);
    BitI2cDelay(bus, bus->busFreeUs);
    bus->transactions++;
    return QCOM_OK;
}

INT32 qcomBitI2cWrite(QcomBitI2c *bus, UINT8 addr7, const UINT8 *tx, UINT32 txLen)
{
    if (txLen == 0u || tx == 0) {
        return QCOM_ERR_ARG;
    }
    return BitI2cRun(bus, addr7, tx, txLen, 0, 0u);
}

INT32 qcomBitI2cRead(QcomBitI2c *bus, UINT8 addr7, UINT8 *rx, UINT32 rxLen)
{
    if (rxLen == 0u || rx == 0) {
        return QCOM_ERR_ARG;
    }
    return BitI2cRun(bus, addr7, 0, 0u, rx, rxLen);
}

INT32 qcomBitI2cWriteRead(QcomBitI2c *bus, UINT8 addr7,
                          const UINT8 *tx, UINT32 txLen,
                          UINT8 *rx, UINT32 rxLen)
{
    if (txLen == 0u || tx == 0 || rxLen == 0u || rx == 0) {
        return QCOM_ERR_ARG;
    }
    return BitI2cRun(bus, addr7, tx, txLen, rx, rxLen);
}
