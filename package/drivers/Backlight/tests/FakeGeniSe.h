/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* FakeGeniSe.h — host-test-only minimal QUPv3 GENI SE register responder and KTZ8866
 * register model.
 *
 * The responder implements just enough of the GENI engine to drive QcomGeniI2c:
 *   - FW_REVISION reports the I2C protocol id;
 *   - a write to M_CMD0 raises M_CMD_DONE_EN in the IRQ status;
 *   - the first M_IRQ_STATUS read completes the command (TX FIFO -> chip register write,
 *     stop-stretch latches the register address, RX read fills RX_FIFO from the chip);
 *   - M_IRQ_CLEAR clears the status word.
 * The chip model accepts ONLY register writes 0x04, 0x05 and 0x08 and records any other
 * write (notably LCD bias 0x09..0x0E) in `forbiddenWrites` / `biasWrites` instead of
 * applying it. Nothing here is production code and nothing here is shipped.
 */
#pragma once
#ifndef PIANO_BACKLIGHT_FAKE_GENI_SE_H
#define PIANO_BACKLIGHT_FAKE_GENI_SE_H

#include "types.h"
#include "geni/QcomGeniSe.h"
#include "geni/QcomGeniI2c.h"

#define FAKE_GENI_SE_WORDS 0x1000u
#define FAKE_KTZ_LOG       64u

struct FakeKtzChip {
    UINT8  reg[0x16];
    UINT32 reads;
    UINT32 writes;
    UINT32 forbiddenWrites; /* writes outside {0x04, 0x05, 0x08} */
    UINT32 biasWrites;      /* subset of forbiddenWrites: 0x09..0x0E */
    UINT32 msbWithoutLsb;   /* 0x05 write not preceded on this IC by 0x04 */
    UINT8  lastWriteReg;
    UINT32 writeLogCount;
    UINT8  writeLogReg[FAKE_KTZ_LOG];
    UINT8  writeLogVal[FAKE_KTZ_LOG];
    UINT8  initialSinks;
    BOOL   present;
    BOOL   failWrites;
};

struct FakeGeniSe {
    UINT32 regs[FAKE_GENI_SE_WORDS];
    FakeKtzChip *chip;
    UINT8  address;
    UINT32 addressErrors;
    UINT32 commands;
    UINT32 cmd;
    UINT32 irq;
    UINT8  fifo[8];
    UINT32 fifoCount;
    UINT8  latchedReg;
    UINT8  rxByte;
    BOOL   completed;
};

static inline VOID fakeZeroBytes(VOID *dst, UINTN len)
{
    UINT8 *bytes = (UINT8 *)dst;
    for (UINTN i = 0u; i < len; ++i) {
        bytes[i] = 0u;
    }
}

static inline VOID fakeKtzInit(FakeKtzChip *chip, UINT8 cfg1, UINT8 en, UINT16 code)
{
    if (chip == 0) {
        return;
    }
    fakeZeroBytes(chip, sizeof(*chip));
    chip->reg[0x01] = 0x21u;              /* KTZ8866 device id */
    chip->reg[0x02] = cfg1;               /* BL_CFG1 (bit 3: 1 linear, 0 exponential) */
    chip->reg[0x04] = (UINT8)(code & 7u);
    chip->reg[0x05] = (UINT8)(code >> 3);
    chip->reg[0x08] = en;
    chip->reg[0x09] = 0x8Fu;              /* LCD bias: read-only, never written */
    chip->reg[0x0F] = 0x01u;              /* latched fault flag, cleared by reading */
    chip->reg[0x11] = 0x03u;
    chip->reg[0x14] = 0x33u;
    chip->reg[0x15] = 0xD9u;
    chip->initialSinks = (UINT8)(en & 0x3Fu);
    chip->present = TRUE;
    chip->failWrites = FALSE;
}

static inline VOID fakeKtzWrite(FakeKtzChip *chip, UINT8 reg, UINT8 value)
{
    if (chip == 0) {
        return;
    }
    if (chip->writeLogCount < FAKE_KTZ_LOG) {
        chip->writeLogReg[chip->writeLogCount] = reg;
        chip->writeLogVal[chip->writeLogCount] = value;
    }
    chip->writeLogCount++;
    if (!(reg == 0x04u || reg == 0x05u || reg == 0x08u)) {
        chip->forbiddenWrites++;
        if (reg >= 0x09u && reg <= 0x0Eu) {
            chip->biasWrites++;
        }
        return;
    }
    if (reg == 0x05u && chip->lastWriteReg != 0x04u) {
        chip->msbWithoutLsb++;
    }
    chip->lastWriteReg = reg;
    if (chip->present == FALSE || chip->failWrites != FALSE) {
        return;
    }
    chip->reg[reg] = value;
    chip->writes++;
}

static inline VOID fakeGeniInit(FakeGeniSe *se, FakeKtzChip *chip, UINT8 address)
{
    if (se == 0) {
        return;
    }
    fakeZeroBytes(se, sizeof(*se));
    se->chip = chip;
    se->address = address;
    se->regs[SE_GENI_FW_REVISION >> 2] =
        (UINT32)QCOM_GENI_PROTO_I2C << QCOM_GENI_FW_PROTO_SHIFT;
}

static inline VOID fakeGeniComplete(FakeGeniSe *se)
{
    const UINT32 opcode = (se->cmd >> QCOM_GENI_M_OPCODE_SHIFT) & 0x1Fu;
    const UINT32 addr = (se->cmd >> QCOM_GENI_I2C_ADDRESS_SHIFT) & 0x7Fu;
    const UINT32 txLen = se->regs[SE_GENI_TX_TRANS_LEN >> 2] & QCOM_GENI_TRANS_LEN_MASK;
    const UINT32 rxLen = se->regs[SE_GENI_RX_TRANS_LEN >> 2] & QCOM_GENI_TRANS_LEN_MASK;
    const BOOL stopStretch =
        ((se->cmd & QCOM_GENI_I2C_STOP_STRETCH) != 0u) ? TRUE : FALSE;
    FakeKtzChip *chip = se->chip;

    if (addr != (UINT32)se->address) {
        se->addressErrors++;
    }
    if (opcode == QCOM_GENI_I2C_OP_WRITE) {
        if (stopStretch != FALSE) {
            if (se->fifoCount >= 1u) {
                se->latchedReg = se->fifo[0];
            }
        } else if (txLen == 2u && se->fifoCount >= 2u) {
            fakeKtzWrite(chip, se->fifo[0], se->fifo[1]);
        }
    } else if (opcode == QCOM_GENI_I2C_OP_READ) {
        if (rxLen >= 1u && chip != 0 && se->latchedReg < 0x16u) {
            se->rxByte = chip->reg[se->latchedReg];
            chip->reads++;
            if (se->latchedReg == 0x0Fu) {
                chip->reg[0x0Fu] = 0u;
            }
        }
    }
    se->completed = TRUE;
}

static inline UINT32 fakeGeniRead(VOID *ctx, UINT32 offset)
{
    FakeGeniSe *se = (FakeGeniSe *)ctx;

    if (se == 0 || (offset & 3u) != 0u || offset >= FAKE_GENI_SE_WORDS * 4u) {
        return 0u;
    }
    if (offset == SE_GENI_M_IRQ_STATUS) {
        if (se->irq != 0u && se->completed == FALSE) {
            fakeGeniComplete(se);
        }
        return se->irq;
    }
    if (offset == SE_GENI_RX_FIFO) {
        return (UINT32)se->rxByte;
    }
    return se->regs[offset >> 2];
}

static inline VOID fakeGeniWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    FakeGeniSe *se = (FakeGeniSe *)ctx;

    if (se == 0 || (offset & 3u) != 0u || offset >= FAKE_GENI_SE_WORDS * 4u) {
        return;
    }
    if (offset == SE_GENI_M_CMD0) {
        se->cmd = value;
        se->irq = QCOM_GENI_M_CMD_DONE_EN;
        se->completed = FALSE;
        se->fifoCount = 0u;
        se->commands++;
        return;
    }
    if (offset == SE_GENI_TX_FIFO) {
        if (se->fifoCount < 8u) {
            se->fifo[se->fifoCount++] = (UINT8)(value & 0xFFu);
        }
        return;
    }
    if (offset == SE_GENI_M_IRQ_CLEAR) {
        se->irq &= ~value;
        return;
    }
    se->regs[offset >> 2] = value;
}

#endif /* PIANO_BACKLIGHT_FAKE_GENI_SE_H */
