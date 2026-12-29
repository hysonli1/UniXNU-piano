/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomTlmm.cpp — SM8750 TLMM / LPI-TLMM pin controller core. */
#include "types.h"
#include "QcomTlmm.h"

namespace {

inline BOOL PadInRange(const QcomTlmm *tlmm, UINT32 gpio)
{
    if (tlmm == 0 || gpio >= tlmm->gpioCount || gpio >= QCOM_TLMM_MAX_GPIOS) {
        return (BOOL)0;
    }
    const UINT64 end = (UINT64)gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_INTR_STATUS + 4u;
    return (end <= (UINT64)tlmm->size) ? (BOOL)1 : (BOOL)0;
}

inline BOOL PadReserved(const QcomTlmm *tlmm, UINT32 gpio)
{
    return ((tlmm->reserved[gpio / 32u] & ((UINT32)1u << (gpio % 32u))) != 0u) ? (BOOL)1 : (BOOL)0;
}

inline UINT32 PadBase(UINT32 gpio)
{
    return gpio * QCOM_TLMM_STRIDE;
}

inline BOOL IoValid(const QcomTlmm *tlmm)
{
    return (tlmm != 0 && qcomRegIoValid(&tlmm->io)) ? (BOOL)1 : (BOOL)0;
}

/* Range + reserved guard for a mutating operation. */
INT32 GuardWrite(const QcomTlmm *tlmm, UINT32 gpio)
{
    if (!IoValid(tlmm) || !PadInRange(tlmm, gpio)) {
        return QCOM_ERR_RANGE;
    }
    if (PadReserved(tlmm, gpio)) {
        return QCOM_ERR_BUSY;
    }
    return QCOM_OK;
}

INT32 ReadWriteVerify(const QcomTlmm *tlmm, UINT32 offset, UINT32 value,
                      UINT32 mask, UINT32 expect)
{
    tlmm->io.wr32(tlmm->io.ctx, offset, value);
    if ((tlmm->io.rd32(tlmm->io.ctx, offset) & mask) != (expect & mask)) {
        return QCOM_ERR_IO;
    }
    return QCOM_OK;
}

} /* namespace */

extern "C" {

INT32 qcomTlmmInit(QcomTlmm *tlmm, const QcomRegIo *io, UINT32 base, UINT32 size, UINT32 gpioCount)
{
    if (tlmm == 0 || !qcomRegIoValid(io) || gpioCount == 0u || gpioCount > QCOM_TLMM_MAX_GPIOS) {
        return QCOM_ERR_ARG;
    }
    if ((UINT64)gpioCount * QCOM_TLMM_STRIDE > (UINT64)size) {
        return QCOM_ERR_RANGE;
    }
    tlmm->io = *io;
    tlmm->base = base;
    tlmm->size = size;
    tlmm->gpioCount = gpioCount;
    for (UINT32 i = 0; i < QCOM_TLMM_RSVD_WORDS; ++i) {
        tlmm->reserved[i] = 0u;
    }
    return QCOM_OK;
}

INT32 qcomTlmmReserve(QcomTlmm *tlmm, UINT32 gpio)
{
    if (!IoValid(tlmm) || !PadInRange(tlmm, gpio)) {
        return QCOM_ERR_RANGE;
    }
    tlmm->reserved[gpio / 32u] |= (UINT32)1u << (gpio % 32u);
    return QCOM_OK;
}

BOOL qcomTlmmIsReserved(const QcomTlmm *tlmm, UINT32 gpio)
{
    if (!PadInRange(tlmm, gpio)) {
        return (BOOL)0;
    }
    return PadReserved(tlmm, gpio);
}

INT32 qcomTlmmSetCfg(QcomTlmm *tlmm, UINT32 gpio, UINT32 pull, UINT32 function,
                     UINT32 drive, BOOL outputEnable)
{
    if (pull > QCOM_TLMM_PULL_MASK || function > QCOM_TLMM_FUNC_MASK || drive > QCOM_TLMM_DRV_MASK) {
        return QCOM_ERR_ARG;
    }
    const INT32 guard = GuardWrite(tlmm, gpio);
    if (guard != QCOM_OK) {
        return guard;
    }
    const UINT32 reg = PadBase(gpio) + QCOM_TLMM_REG_CFG;
    const UINT32 old = tlmm->io.rd32(tlmm->io.ctx, reg);
    UINT32 fields = (pull & QCOM_TLMM_PULL_MASK) |
                    ((function & QCOM_TLMM_FUNC_MASK) << QCOM_TLMM_FUNC_SHIFT) |
                    ((drive & QCOM_TLMM_DRV_MASK) << QCOM_TLMM_DRV_SHIFT);
    if (outputEnable) {
        fields |= QCOM_TLMM_OE_BIT;
    }
    const UINT32 value = (old & ~QCOM_TLMM_CFG_WRITE_MASK) | fields;
    return ReadWriteVerify(tlmm, reg, value, QCOM_TLMM_CFG_WRITE_MASK, fields);
}

INT32 qcomTlmmGetCfg(QcomTlmm *tlmm, UINT32 gpio, UINT32 *outCfg)
{
    if (!IoValid(tlmm) || !PadInRange(tlmm, gpio) || outCfg == 0) {
        return QCOM_ERR_ARG;
    }
    *outCfg = tlmm->io.rd32(tlmm->io.ctx, PadBase(gpio) + QCOM_TLMM_REG_CFG);
    return QCOM_OK;
}

INT32 qcomTlmmSetOutput(QcomTlmm *tlmm, UINT32 gpio, BOOL level)
{
    const INT32 guard = GuardWrite(tlmm, gpio);
    if (guard != QCOM_OK) {
        return guard;
    }
    const UINT32 reg = PadBase(gpio) + QCOM_TLMM_REG_IO;
    UINT32 value = tlmm->io.rd32(tlmm->io.ctx, reg);
    if (level) {
        value |= QCOM_TLMM_IO_OUT;
    } else {
        value &= ~QCOM_TLMM_IO_OUT;
    }
    return ReadWriteVerify(tlmm, reg, value, QCOM_TLMM_IO_OUT, level ? QCOM_TLMM_IO_OUT : 0u);
}

INT32 qcomTlmmGetInput(QcomTlmm *tlmm, UINT32 gpio, BOOL *outLevel)
{
    if (!IoValid(tlmm) || !PadInRange(tlmm, gpio) || outLevel == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 value = tlmm->io.rd32(tlmm->io.ctx, PadBase(gpio) + QCOM_TLMM_REG_IO);
    *outLevel = ((value & QCOM_TLMM_IO_IN) != 0u) ? (BOOL)1 : (BOOL)0;
    return QCOM_OK;
}

INT32 qcomTlmmIrqConfig(QcomTlmm *tlmm, UINT32 gpio, UINT32 cfg)
{
    const INT32 guard = GuardWrite(tlmm, gpio);
    if (guard != QCOM_OK) {
        return guard;
    }
    const UINT32 reg = PadBase(gpio) + QCOM_TLMM_REG_INTR_CFG;
    return ReadWriteVerify(tlmm, reg, cfg, 0xFFFFFFFFu, cfg);
}

INT32 qcomTlmmIrqStatus(QcomTlmm *tlmm, UINT32 gpio, UINT32 *outStatus)
{
    if (!IoValid(tlmm) || !PadInRange(tlmm, gpio) || outStatus == 0) {
        return QCOM_ERR_ARG;
    }
    if (PadReserved(tlmm, gpio)) {
        return QCOM_ERR_BUSY;
    }
    *outStatus = tlmm->io.rd32(tlmm->io.ctx, PadBase(gpio) + QCOM_TLMM_REG_INTR_STATUS);
    return QCOM_OK;
}

INT32 qcomTlmmIrqClear(QcomTlmm *tlmm, UINT32 gpio, UINT32 bits)
{
    const INT32 guard = GuardWrite(tlmm, gpio);
    if (guard != QCOM_OK) {
        return guard;
    }
    const UINT32 reg = PadBase(gpio) + QCOM_TLMM_REG_INTR_STATUS;
    tlmm->io.wr32(tlmm->io.ctx, reg, bits);
    if ((tlmm->io.rd32(tlmm->io.ctx, reg) & bits) != 0u) {
        return QCOM_ERR_IO;
    }
    return QCOM_OK;
}

INT32 qcomTlmmClaimGpio(QcomTlmm *tlmm, UINT32 gpio)
{
    const INT32 guard = GuardWrite(tlmm, gpio);
    if (guard != QCOM_OK) {
        return guard;
    }
    const UINT32 reg = PadBase(gpio) + QCOM_TLMM_REG_CFG;
    const UINT32 old = tlmm->io.rd32(tlmm->io.ctx, reg);
    if ((old & QCOM_TLMM_EGPIO_PRESENT) == 0u) {
        return QCOM_ERR_UNSUPPORTED;
    }
    return ReadWriteVerify(tlmm, reg, old | QCOM_TLMM_EGPIO_ENABLE,
                           QCOM_TLMM_EGPIO_ENABLE, QCOM_TLMM_EGPIO_ENABLE);
}

} /* extern "C" */
