/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomTlmm.h — SM8750 TLMM / LPI-TLMM pin controller (register geometry + RMW guard).
 *
 * Firmware-verified bases:
 *   TLMM     @ 0x0F000000 (0x202000 bytes; per-pad stride 0x1000; GIC SPI 0xD0 = 208)
 *   LPI TLMM @ 0x07760000 (LPI window length / pad count TBD-LIGHTUP, same per-pad layout)
 *
 * Per-pad register block (pinctrl-msm layout):
 *   +0x0 CFG   pull [1:0] (0 none, 1 down, 2 keeper, 3 up), function [5:2],
 *              drive [8:6] ((field + 1) * 2 mA), output enable [9],
 *              EGPIO present [11], EGPIO enable [12], I2C pull [13]
 *   +0x4 IO    input level [0], output value [1]
 *   +0x8 INTR_CFG (raw word interface here; bitfield decode belongs to the IRQ owner)
 *   +0xC INTR_STATUS (write-1-clear)
 *
 * Every CFG write is a read-modify-write that masks ONLY QCOM_TLMM_CFG_WRITE_MASK; bits
 * 10..12 and 31:14 (reserved / EGPIO-present / platform residue) survive untouched. A pad
 * that names EGPIO-present but is not yet claimed to the AP has EGPIO_ENABLE set only via
 * qcomTlmmClaimGpio(), never as a side effect of a mux change.
 *
 * Reserved-pin guard: a QcomTlmm instance carries a reserved bitmap (up to 512 pads).
 * A reserved pad refuses config, output, IRQ and claim operations with QCOM_ERR_BUSY; the
 * board layer marks firmware-critical pads (console UART, PMIC always-on lines, ...) with
 * qcomTlmmReserve() before any driver touches them.
 */
#pragma once
#ifndef QCOM_TLMM_H
#define QCOM_TLMM_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_TLMM_STRIDE               QCOM_SOC_TLMM_GPIO_STRIDE
#define QCOM_TLMM_MAX_GPIOS            512u
#define QCOM_TLMM_RSVD_WORDS           (QCOM_TLMM_MAX_GPIOS / 32u)

#define QCOM_TLMM_REG_CFG              0x0000u
#define QCOM_TLMM_REG_IO               0x0004u
#define QCOM_TLMM_REG_INTR_CFG         0x0008u
#define QCOM_TLMM_REG_INTR_STATUS      0x000Cu

#define QCOM_TLMM_PULL_NONE            0u
#define QCOM_TLMM_PULL_DOWN            1u
#define QCOM_TLMM_PULL_KEEPER          2u
#define QCOM_TLMM_PULL_UP              3u
#define QCOM_TLMM_PULL_MASK            0x03u
#define QCOM_TLMM_FUNC_SHIFT           2u
#define QCOM_TLMM_FUNC_MASK            0x0Fu
#define QCOM_TLMM_DRV_SHIFT            6u
#define QCOM_TLMM_DRV_MASK             0x07u
#define QCOM_TLMM_OE_BIT               ((UINT32)1u << 9)
#define QCOM_TLMM_EGPIO_PRESENT        ((UINT32)1u << 11)
#define QCOM_TLMM_EGPIO_ENABLE         ((UINT32)1u << 12)
#define QCOM_TLMM_I2C_PULL             ((UINT32)1u << 13)

/* Fields this unit is allowed to rewrite: pull, function, drive, output enable, I2C pull. */
#define QCOM_TLMM_CFG_WRITE_MASK       ((QCOM_TLMM_PULL_MASK) | (QCOM_TLMM_FUNC_MASK << QCOM_TLMM_FUNC_SHIFT) | \
                                        (QCOM_TLMM_DRV_MASK << QCOM_TLMM_DRV_SHIFT) | QCOM_TLMM_OE_BIT | QCOM_TLMM_I2C_PULL)

#define QCOM_TLMM_IO_IN                ((UINT32)1u << 0)
#define QCOM_TLMM_IO_OUT               ((UINT32)1u << 1)

typedef struct QcomTlmm {
    QcomRegIo io;
    UINT32    base;       /* informational; callbacks are already bound to this window */
    UINT32    size;
    UINT32    gpioCount;
    UINT32    reserved[QCOM_TLMM_RSVD_WORDS];
} QcomTlmm;

/* Binds a controller instance. `gpioCount` must be <= QCOM_TLMM_MAX_GPIOS and the window
 * must cover gpioCount * 0x1000 bytes. Clears the reserved bitmap. */
INT32 qcomTlmmInit(QcomTlmm *tlmm, const QcomRegIo *io, UINT32 base, UINT32 size, UINT32 gpioCount);

/* Marks a pad reserved (idempotent; QCOM_ERR_RANGE for an out-of-range pad). */
INT32 qcomTlmmReserve(QcomTlmm *tlmm, UINT32 gpio);
BOOL  qcomTlmmIsReserved(const QcomTlmm *tlmm, UINT32 gpio);

/* Programs pull (QCOM_TLMM_PULL_*), function, drive field (0..7 => 2..16 mA) and output
 * enable. RMW: all non-mask bits of CFG are preserved. Refuses reserved pads. */
INT32 qcomTlmmSetCfg(QcomTlmm *tlmm, UINT32 gpio, UINT32 pull, UINT32 function,
                     UINT32 drive, BOOL outputEnable);
INT32 qcomTlmmGetCfg(QcomTlmm *tlmm, UINT32 gpio, UINT32 *outCfg);

/* Sets/clears the output bit in the IO register (RMW, input bit preserved). */
INT32 qcomTlmmSetOutput(QcomTlmm *tlmm, UINT32 gpio, BOOL level);
INT32 qcomTlmmGetInput(QcomTlmm *tlmm, UINT32 gpio, BOOL *outLevel);

/* Raw word access to the pad's interrupt config / status registers. IRQ_STATUS is
 * write-1-clear. Reserved pads refuse these too. */
INT32 qcomTlmmIrqConfig(QcomTlmm *tlmm, UINT32 gpio, UINT32 cfg);
INT32 qcomTlmmIrqStatus(QcomTlmm *tlmm, UINT32 gpio, UINT32 *outStatus);
INT32 qcomTlmmIrqClear(QcomTlmm *tlmm, UINT32 gpio, UINT32 bits);

/* Sets EGPIO_ENABLE only when EGPIO_PRESENT is set (the AP is allowed to own the pad). */
INT32 qcomTlmmClaimGpio(QcomTlmm *tlmm, UINT32 gpio);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_TLMM_H */
