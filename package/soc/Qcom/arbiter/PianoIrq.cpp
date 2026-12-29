/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PianoIrq.cpp — Layer 1 interrupt attachment, storm guard, and TLMM SPI 208 demux. */
#include "types.h"
#include "PianoIrq.h"

namespace {

VOID ZeroBytes(VOID *ptr, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(ptr);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

BOOL UpdateStorm(UINT64 nowTick, UINT32 maxBurst, UINT64 windowTicks,
                 UINT64 *windowStart, UINT32 *burstCount, UINT32 *totalFires)
{
    *totalFires += 1u;
    if (maxBurst == 0u || windowTicks == 0u) {
        return (BOOL)0;
    }
    if (*burstCount == 0u || nowTick < *windowStart || (nowTick - *windowStart) >= windowTicks) {
        *windowStart = nowTick;
        *burstCount = 1u;
        return (BOOL)0;
    }
    *burstCount += 1u;
    return (*burstCount > maxBurst) ? (BOOL)1 : (BOOL)0;
}

} /* namespace */

extern "C" {

VOID pianoIrqLineInit(PianoIrqLine *line, UINT32 spi, UINT32 maxBurst,
                      UINT64 windowTicks, const PianoIrqHostOps *ops)
{
    if (line == 0) {
        return;
    }
    ZeroBytes(line, sizeof(*line));
    line->spi = spi;
    line->maxBurst = maxBurst;
    line->windowTicks = windowTicks;
    if (ops != 0) {
        line->ops = *ops;
    }
}

INT32 pianoIrqLineAttach(PianoIrqLine *line, PianoIrqHandlerFn handler, VOID *handlerCtx)
{
    if (line == 0 || handler == 0 || line->ops.attachSpi == 0) {
        return QCOM_ERR_ARG;
    }
    if (line->attached) {
        return QCOM_ERR_BUSY;
    }
    const INT32 rc = line->ops.attachSpi(line->ops.ctx, line->spi, handler, handlerCtx);
    if (rc != QCOM_OK) {
        return rc;
    }
    line->handler = handler;
    line->handlerCtx = handlerCtx;
    line->attached = (BOOL)1;
    line->stormTripped = (BOOL)0;
    return QCOM_OK;
}

BOOL pianoIrqLineFire(PianoIrqLine *line, UINT64 nowTick)
{
    if (line == 0 || !line->attached || line->stormTripped || line->handler == 0) {
        return (BOOL)0;
    }
    if (UpdateStorm(nowTick, line->maxBurst, line->windowTicks,
                    &line->windowStartTick, &line->burstCount, &line->totalFires)) {
        line->stormTripped = (BOOL)1;
        if (line->ops.disableSpi != 0) {
            line->ops.disableSpi(line->ops.ctx, line->spi);
        }
        return (BOOL)0;
    }
    line->handler(line->handlerCtx, line->spi);
    return (BOOL)1;
}

VOID pianoIrqTlmmInit(PianoTlmmIrqMux *mux, UINT32 defaultMaxBurst,
                      UINT64 defaultWindowTicks, const PianoIrqHostOps *ops)
{
    if (mux == 0) {
        return;
    }
    ZeroBytes(mux, sizeof(*mux));
    mux->defaultMaxBurst = defaultMaxBurst;
    mux->defaultWindowTicks = defaultWindowTicks;
    if (ops != 0) {
        mux->ops = *ops;
    }
}

INT32 pianoIrqTlmmRegister(PianoTlmmIrqMux *mux, UINT32 gpio,
                           PianoIrqHandlerFn handler, VOID *handlerCtx)
{
    if (mux == 0 || handler == 0) {
        return QCOM_ERR_ARG;
    }
    if (gpio >= QCOM_TLMM_MAX_GPIOS) {
        return QCOM_ERR_RANGE;
    }
    INT32 freeSlot = -1;
    for (UINT32 i = 0u; i < PIANO_IRQ_TLMM_MAX_PINS; ++i) {
        if (mux->slots[i].active && mux->slots[i].gpio == gpio) {
            return QCOM_ERR_BUSY;
        }
        if (!mux->slots[i].active && freeSlot < 0) {
            freeSlot = (INT32)i;
        }
    }
    if (freeSlot < 0) {
        return QCOM_ERR_BUSY;
    }
    PianoTlmmPinSlot *slot = &mux->slots[freeSlot];
    ZeroBytes(slot, sizeof(*slot));
    slot->active = (BOOL)1;
    slot->gpio = gpio;
    slot->maxBurst = mux->defaultMaxBurst;
    slot->windowTicks = mux->defaultWindowTicks;
    slot->handler = handler;
    slot->handlerCtx = handlerCtx;
    return QCOM_OK;
}

INT32 pianoIrqTlmmUnregister(PianoTlmmIrqMux *mux, UINT32 gpio)
{
    if (mux == 0) {
        return QCOM_ERR_ARG;
    }
    for (UINT32 i = 0u; i < PIANO_IRQ_TLMM_MAX_PINS; ++i) {
        if (mux->slots[i].active && mux->slots[i].gpio == gpio) {
            ZeroBytes(&mux->slots[i], sizeof(mux->slots[i]));
            return QCOM_OK;
        }
    }
    return QCOM_ERR_NODEV;
}

UINT32 pianoIrqTlmmDispatch(PianoTlmmIrqMux *mux, QcomTlmm *tlmm, UINT64 nowTick)
{
    if (mux == 0 || tlmm == 0) {
        return 0u;
    }
    UINT32 dispatched = 0u;
    for (UINT32 i = 0u; i < PIANO_IRQ_TLMM_MAX_PINS; ++i) {
        PianoTlmmPinSlot *slot = &mux->slots[i];
        if (!slot->active || slot->stormTripped || slot->handler == 0) {
            continue;
        }
        UINT32 status = 0u;
        if (qcomTlmmIrqStatus(tlmm, slot->gpio, &status) != QCOM_OK || status == 0u) {
            continue;
        }
        /* Write-1-clear before callback so edge events arriving during dispatch stay pending. */
        (VOID)qcomTlmmIrqClear(tlmm, slot->gpio, status);
        if (UpdateStorm(nowTick, slot->maxBurst, slot->windowTicks,
                        &slot->windowStartTick, &slot->burstCount, &slot->totalFires)) {
            slot->stormTripped = (BOOL)1;
            continue;
        }
        slot->handler(slot->handlerCtx, slot->gpio);
        dispatched += 1u;
    }
    mux->dispatches += dispatched;
    if (dispatched == 0u) {
        mux->unhandled += 1u;
    }
    return dispatched;
}

} /* extern "C" */
