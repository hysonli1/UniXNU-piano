/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomBitI2c.h — Open-drain bit-bang I2C master over generic callbacks or QcomTlmm (L1).
 *
 * Used on SM8750 (piano) for QUPv3 serial engines whose clocks/DFS tables are not brought
 * up by UEFI (e.g. SE5 BQ27Z561/SC8541, SE6 Nanosic WN8030, SE11 BQ27Z561).  Enforces
 * strict open-drain signalling: a line is either released to the board pull-up (input,
 * pull-up) or driven low (output value 0 written before enabling output) — never driven
 * high.  Supports clock stretching, 9-clock bus recovery, repeated-START writeRead,
 * transfers up to 1024 bytes, and a non-reentrant pre-transaction hook (e.g. SC8541
 * watchdog servicing on shared SE5).
 *
 * Zero heap allocation, zero static constructors, pure C11/C++20, types.h widths only.
 */
#pragma once
#ifndef QCOM_BIT_I2C_H
#define QCOM_BIT_I2C_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "QcomTlmm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_BIT_I2C_DEFAULT_HALF_US     ((UINT32)5u)
#define QCOM_BIT_I2C_DEFAULT_STRETCH_US  ((UINT32)50000u)
#define QCOM_BIT_I2C_DEFAULT_BUS_FREE_US ((UINT32)100u)
#define QCOM_BIT_I2C_MAX_TRANSFER        ((UINT32)1024u)

typedef struct QcomBitI2cIo {
    VOID *ctx;
    VOID (*sdaSet)(VOID *ctx, BOOL release);
    VOID (*sclSet)(VOID *ctx, BOOL release);
    BOOL (*sdaRead)(VOID *ctx);
    BOOL (*sclRead)(VOID *ctx);
    VOID (*delayUs)(VOID *ctx, UINT32 us);
} QcomBitI2cIo;

typedef struct QcomBitI2c {
    QcomBitI2cIo io;
    UINT32       halfUs;
    UINT32       stretchUs;
    UINT32       busFreeUs;
    VOID       (*preHook)(VOID *ctx, struct QcomBitI2c *bus);
    VOID        *preHookCtx;
    BOOL         inHook;
    UINT32       failedByte;
    UINT32       transactions;
    UINT32       recoveries;
    UINT32       errors;
} QcomBitI2c;

typedef struct QcomBitI2cTlmmCtx {
    QcomTlmm *tlmm;
    UINT32    sdaGpio;
    UINT32    sclGpio;
    VOID    (*delayUs)(VOID *ctx, UINT32 us);
    VOID     *delayCtx;
} QcomBitI2cTlmmCtx;

/* Initialise a bit-bang I2C master over caller-supplied open-drain line callbacks.
 * Zero halfUs/stretchUs select the documented defaults; busFreeUs is preserved (0 allowed). */
INT32 qcomBitI2cInit(QcomBitI2c *bus, const QcomBitI2cIo *io,
                     UINT32 halfUs, UINT32 stretchUs, UINT32 busFreeUs);

/* Bind a bit-bang I2C master to two non-reserved, distinct QcomTlmm pads.
 * Side-effect-free on hardware: pins are only touched when a transfer or recovery runs. */
INT32 qcomBitI2cBindTlmm(QcomBitI2c *bus, QcomBitI2cTlmmCtx *tlmmCtx,
                         QcomTlmm *tlmm, UINT32 sdaGpio, UINT32 sclGpio,
                         VOID (*delayUs)(VOID *ctx, UINT32 us), VOID *delayCtx,
                         UINT32 halfUs, UINT32 stretchUs, UINT32 busFreeUs);

/* Register an optional non-reentrant hook invoked before each top-level transaction. */
VOID qcomBitI2cSetPreHook(QcomBitI2c *bus,
                          VOID (*hook)(VOID *ctx, QcomBitI2c *bus), VOID *hookCtx);

/* Issue up to 9 SCL pulses while SDA is held low, honouring clock stretching, then STOP. */
INT32 qcomBitI2cRecover(QcomBitI2c *bus);

/* START, addr7+W, tx[0..txLen-1], STOP. */
INT32 qcomBitI2cWrite(QcomBitI2c *bus, UINT8 addr7, const UINT8 *tx, UINT32 txLen);

/* START, addr7+R, rx[0..rxLen-1] (ACK all but last), STOP. */
INT32 qcomBitI2cRead(QcomBitI2c *bus, UINT8 addr7, UINT8 *rx, UINT32 rxLen);

/* START, addr7+W, tx[0..txLen-1], repeated START, addr7+R, rx[0..rxLen-1], STOP. */
INT32 qcomBitI2cWriteRead(QcomBitI2c *bus, UINT8 addr7,
                          const UINT8 *tx, UINT32 txLen,
                          UINT8 *rx, UINT32 rxLen);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_BIT_I2C_H */
