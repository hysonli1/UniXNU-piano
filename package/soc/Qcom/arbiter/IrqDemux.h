/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IrqDemux.h — Layer 1 interrupt attachment, storm guard, and TLMM SPI 208 demux.
 *
 * Kernel builds bind PianoIrqHostOps to armcpu_spi_attach and GICD_ICENABLER; host tests
 * inject mocks so storm guarding and multi-pin summary dispatch are verified without
 * hardware. Zero heap allocation, zero static constructors, pure C ABI.
 */
#pragma once
#ifndef PIANO_IRQ_H
#define PIANO_IRQ_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "../pinctrl/QcomTlmm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_IRQ_TLMM_SUMMARY_SPI  QCOM_SOC_TLMM_GIC_SPI
#define PIANO_IRQ_TLMM_MAX_PINS     ((UINT32)32u)

typedef VOID (*PianoIrqHandlerFn)(VOID *ctx, UINT32 sourceId);

typedef struct PianoIrqHostOps {
    VOID   *ctx;
    INT32  (*attachSpi)(VOID *ctx, UINT32 spi, PianoIrqHandlerFn handler, VOID *handlerCtx);
    VOID   (*disableSpi)(VOID *ctx, UINT32 spi);
    UINT64 (*nowTicks)(VOID *ctx);
} PianoIrqHostOps;

typedef struct PianoIrqLine {
    UINT32            spi;
    UINT32            maxBurst;
    UINT64            windowTicks;
    UINT64            windowStartTick;
    UINT32            burstCount;
    UINT32            totalFires;
    BOOL              attached;
    BOOL              stormTripped;
    PianoIrqHandlerFn handler;
    VOID             *handlerCtx;
    PianoIrqHostOps   ops;
} PianoIrqLine;

typedef struct PianoTlmmPinSlot {
    BOOL              active;
    BOOL              stormTripped;
    UINT32            gpio;
    UINT32            maxBurst;
    UINT64            windowTicks;
    UINT64            windowStartTick;
    UINT32            burstCount;
    UINT32            totalFires;
    PianoIrqHandlerFn handler;
    VOID             *handlerCtx;
} PianoTlmmPinSlot;

typedef struct PianoTlmmIrqMux {
    PianoTlmmPinSlot slots[PIANO_IRQ_TLMM_MAX_PINS];
    UINT32           defaultMaxBurst;
    UINT64           defaultWindowTicks;
    UINT32           dispatches;
    UINT32           unhandled;
    PianoIrqHostOps  ops;
} PianoTlmmIrqMux;

/* ---- per-SPI line + storm guard --------------------------------------------------------- */
VOID  pianoIrqLineInit(PianoIrqLine *line, UINT32 spi, UINT32 maxBurst,
                       UINT64 windowTicks, const PianoIrqHostOps *ops);
INT32 pianoIrqLineAttach(PianoIrqLine *line, PianoIrqHandlerFn handler, VOID *handlerCtx);
/* Invoked on interrupt delivery (by GIC trampoline or host test). Returns TRUE if the
 * handler ran, FALSE if ignored or tripped by the storm guard (which calls disableSpi). */
BOOL  pianoIrqLineFire(PianoIrqLine *line, UINT64 nowTick);

/* ---- TLMM GPIO summary IRQ (SPI 208) demux ---------------------------------------------- */
VOID  pianoIrqTlmmInit(PianoTlmmIrqMux *mux, UINT32 defaultMaxBurst,
                       UINT64 defaultWindowTicks, const PianoIrqHostOps *ops);
INT32 pianoIrqTlmmRegister(PianoTlmmIrqMux *mux, UINT32 gpio,
                           PianoIrqHandlerFn handler, VOID *handlerCtx);
INT32 pianoIrqTlmmUnregister(PianoTlmmIrqMux *mux, UINT32 gpio);
/* Scans INTR_STATUS only for registered pins, write-1-clears handled bits, dispatches
 * handlers, and trips per-pin storm protection. Returns number of pins dispatched. */
UINT32 pianoIrqTlmmDispatch(PianoTlmmIrqMux *mux, QcomTlmm *tlmm, UINT64 nowTick);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_IRQ_H */
