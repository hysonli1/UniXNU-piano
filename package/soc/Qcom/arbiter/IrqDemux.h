/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IrqDemux.h — Layer 1 interrupt attachment, storm guard, and TLMM SPI 208 demux.
 *
 * Kernel builds bind QcomIrqHostOps to armcpu_spi_attach and GICD_ICENABLER; host tests
 * inject mocks so storm guarding and multi-pin summary dispatch are verified without
 * hardware. Zero heap allocation, zero static constructors, pure C ABI.
 */
#pragma once
#ifndef QCOM_IRQ_DEMUX_H
#define QCOM_IRQ_DEMUX_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "../pinctrl/QcomTlmm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_IRQ_TLMM_SUMMARY_SPI   QCOM_SOC_TLMM_GIC_SPI
#define QCOM_IRQ_TLMM_MAX_PINS      ((UINT32)32u)

typedef VOID (*QcomIrqHandlerFn)(VOID *ctx, UINT32 sourceId);

typedef struct QcomIrqHostOps {
    VOID   *ctx;
    INT32  (*attachSpi)(VOID *ctx, UINT32 spi, QcomIrqHandlerFn handler, VOID *handlerCtx);
    VOID   (*disableSpi)(VOID *ctx, UINT32 spi);
    UINT64 (*nowTicks)(VOID *ctx);
} QcomIrqHostOps;

typedef struct QcomIrqLine {
    UINT32            spi;
    UINT32            maxBurst;
    UINT64            windowTicks;
    UINT64            windowStartTick;
    UINT32            burstCount;
    UINT32            totalFires;
    BOOL              attached;
    BOOL              stormTripped;
    QcomIrqHandlerFn  handler;
    VOID             *handlerCtx;
    QcomIrqHostOps    ops;
} QcomIrqLine;

typedef struct QcomTlmmPinSlot {
    BOOL              active;
    BOOL              stormTripped;
    UINT32            gpio;
    UINT32            maxBurst;
    UINT64            windowTicks;
    UINT64            windowStartTick;
    UINT32            burstCount;
    UINT32            totalFires;
    QcomIrqHandlerFn  handler;
    VOID             *handlerCtx;
} QcomTlmmPinSlot;

typedef struct QcomTlmmIrqMux {
    QcomTlmmPinSlot  slots[QCOM_IRQ_TLMM_MAX_PINS];
    UINT32           defaultMaxBurst;
    UINT64           defaultWindowTicks;
    UINT32           dispatches;
    UINT32           unhandled;
    QcomIrqHostOps   ops;
} QcomTlmmIrqMux;

/* ---- per-SPI line + storm guard --------------------------------------------------------- */
VOID  qcomIrqLineInit(QcomIrqLine *line, UINT32 spi, UINT32 maxBurst,
                      UINT64 windowTicks, const QcomIrqHostOps *ops);
INT32 qcomIrqLineAttach(QcomIrqLine *line, QcomIrqHandlerFn handler, VOID *handlerCtx);
/* Invoked on interrupt delivery (by GIC trampoline or host test). Returns TRUE if the
 * handler ran, FALSE if ignored or tripped by the storm guard (which calls disableSpi). */
BOOL  qcomIrqLineFire(QcomIrqLine *line, UINT64 nowTick);

/* ---- TLMM GPIO summary IRQ (SPI 208) demux ---------------------------------------------- */
VOID  qcomIrqTlmmInit(QcomTlmmIrqMux *mux, UINT32 defaultMaxBurst,
                      UINT64 defaultWindowTicks, const QcomIrqHostOps *ops);
INT32 qcomIrqTlmmRegister(QcomTlmmIrqMux *mux, UINT32 gpio,
                          QcomIrqHandlerFn handler, VOID *handlerCtx);
INT32 qcomIrqTlmmUnregister(QcomTlmmIrqMux *mux, UINT32 gpio);
/* Scans INTR_STATUS only for registered pins, write-1-clears handled bits, dispatches
 * handlers, and trips per-pin storm protection. Returns number of pins dispatched. */
UINT32 qcomIrqTlmmDispatch(QcomTlmmIrqMux *mux, QcomTlmm *tlmm, UINT64 nowTick);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_IRQ_DEMUX_H */
