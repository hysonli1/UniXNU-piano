/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchDriver.cpp — L3 Touch driver for the piano NT36532E (Stage 2 Batch 1).
 *
 * Everything lives in one static zero-initialised .bss TouchDriverState: no heap, no
 * static C++ constructors, no libc/STL, no floating point, no MMIO of its own.  All
 * platform I/O goes through the injected TouchPlatformOps, and stage 0 (INERT) never
 * calls any of them.  Every function frame stays well under 2 KiB.
 */
#include "types.h"
#include "TouchDriver.h"
#include "Nt36532Protocol.h"
#include "TouchMatrix.h"
#include "TouchTracker.h"
#include "TouchScreenHid.h"

namespace {

constexpr UINT32 kTouchTxBytes = 63u * 1024u + 1u;
constexpr UINT32 kTouchRxBytes = 8u * 1024u + 2u;
constexpr UINT32 kTouchReportBytes = 49u;
constexpr UINT32 kTouchDefaultMaxWrite = 63u * 1024u;
constexpr UINT32 kTouchDefaultMaxRead = 8u * 1024u;

struct TouchDriverState {
    TouchPlatformOps ops;
    BOOL opsBound;
    PianoDriverStage stage;
    UINT32 nativeMode;
    UINT32 flipArg;
    UINT32 flipMask;
    PianoPanelVariant panel;
    BOOL initialized;
    BOOL identified;
    BOOL firmwareValid;
    BOOL downloaded;
    BOOL calibrated;
    piano_touch::Nt36532Chip chip;
    piano_touch::TouchFirmwareImage image;
    piano_touch::TouchFirmwareInfo firmware;
    piano_touch::TouchMatrixState matrix;
    piano_touch::TouchTracker tracker;
    UINT8 tx[kTouchTxBytes];
    UINT8 rx[kTouchRxBytes];
    UINT8 latestReport[kTouchReportBytes];
    UINT32 reportLen;
    UINT64 lastNowMs;
    BOOL haveNow;
    /* IRQ-first service / diagnostic counters. */
    UINT32 spiCalls;
    UINT32 gpioReads;
    UINT32 framesOk;
    UINT32 framesBad;
    UINT32 framesHandshake;
    UINT32 framesWatchdog;
    UINT32 irqFrames;
    UINT32 downloads;
    UINT32 lastFrameNo;
};

TouchDriverState gTouch;

/* Counters are maintained by wrapping the injected ops so the driver keeps IRQ-first
 * service evidence without owning any bus. */
INT32 touchSpiXfer(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len)
{
    ++gTouch.spiCalls;
    return gTouch.ops.spiXfer(ctx, tx, rx, len);
}

VOID touchSleepMs(VOID *ctx, UINT32 ms)
{
    if (gTouch.ops.sleepMs != 0) {
        gTouch.ops.sleepMs(ctx, ms);
    }
}

INT32 touchReadGpio100(VOID *ctx)
{
    ++gTouch.gpioReads;
    if (gTouch.ops.readGpio100 == 0) {
        return -1;
    }
    return gTouch.ops.readGpio100(ctx);
}

VOID touchZero(VOID *p, UINTN bytes)
{
    UINT8 *b = (UINT8 *)p;
    for (UINTN i = 0; i < bytes; ++i) {
        b[i] = 0u;
    }
}

VOID touchConfigureChip(piano_touch::Nt36532Chip &chip)
{
    chip.bus.ctx = gTouch.ops.ctx;
    chip.bus.xfer = &touchSpiXfer;
    chip.bus.sleepMs = &touchSleepMs;
    UINT32 maxWrite = (gTouch.ops.maxWrite != 0u) ? gTouch.ops.maxWrite : kTouchDefaultMaxWrite;
    if (maxWrite > kTouchTxBytes - 1u) {
        maxWrite = kTouchTxBytes - 1u;
    }
    UINT32 maxRead = (gTouch.ops.maxRead != 0u) ? gTouch.ops.maxRead : kTouchDefaultMaxRead;
    if (maxRead > kTouchRxBytes - 2u) {
        maxRead = kTouchRxBytes - 2u;
    }
    chip.bus.maxWrite = maxWrite;
    chip.bus.maxRead = maxRead;
    chip.tx = gTouch.tx;
    chip.rx = gTouch.rx;
    chip.txBytes = kTouchTxBytes;
    chip.rxBytes = kTouchRxBytes;
}

VOID touchEmptyReport(VOID)
{
    piano_touch::TouchScreenSlot slots[piano_touch::kScreenSlots];
    for (UINT32 i = 0u; i < piano_touch::kScreenSlots; ++i) {
        slots[i].flags = 0u;
        slots[i].contact = 0u;
        slots[i].x = 0u;
        slots[i].y = 0u;
    }
    piano_touch::screenReport(slots, gTouch.latestReport);
    gTouch.reportLen = kTouchReportBytes;
}

VOID touchPublishReport(const piano_touch::TouchTracker &tr)
{
    piano_touch::TouchScreenSlot slots[piano_touch::kScreenSlots];
    for (UINT32 i = 0u; i < piano_touch::kScreenSlots; ++i) {
        slots[i].flags = 0u;
        slots[i].contact = 0u;
        slots[i].x = 0u;
        slots[i].y = 0u;
    }
    UINT32 out = 0u;
    for (UINT32 s = 0u; s < piano_touch::kTrackMaxTracks && out < piano_touch::kScreenSlots; ++s) {
        const piano_touch::TouchTrack &t = tr.t[s];
        if (t.state != piano_touch::TouchTrackState::active || t.palm) {
            continue;
        }
        slots[out].flags = (UINT8)(piano_touch::kSlotTip | piano_touch::kSlotInRange |
                                   piano_touch::kSlotValid);
        slots[out].contact = (UINT8)(out + 1u); /* 1..8, 0 = empty */
        slots[out].x = piano_touch::screenScale(t.x, piano_touch::kMatrixPanelW);
        slots[out].y = piano_touch::screenScale(t.y, piano_touch::kMatrixPanelH);
        ++out;
    }
    piano_touch::screenReport(slots, gTouch.latestReport);
    gTouch.reportLen = kTouchReportBytes;
}

VOID touchMatrixConfig(piano_touch::TouchMatrixConfig &cfg)
{
    cfg = piano_touch::touchMatrixDefaultConfig();
    cfg.flipX = ((gTouch.flipMask & 1u) != 0u) ? TRUE : FALSE;
    cfg.flipY = ((gTouch.flipMask & 2u) != 0u) ? TRUE : FALSE;
}

} /* namespace */

extern "C" {

VOID piano_touch_reset(VOID)
{
    touchZero(&gTouch, sizeof(gTouch));
}

VOID piano_touch_bind_ops(const TouchPlatformOps *ops)
{
    if (ops == 0) {
        touchZero(&gTouch.ops, sizeof(gTouch.ops));
        gTouch.opsBound = FALSE;
        return;
    }
    gTouch.ops = *ops;
    gTouch.opsBound = TRUE;
}

PianoDriverStage piano_touch_stage(VOID)
{
    return gTouch.stage;
}

UINT32 piano_touch_native_mode(VOID)
{
    return gTouch.nativeMode;
}

UINT32 piano_touch_flip_mask(VOID)
{
    return gTouch.flipMask;
}

PianoPanelVariant piano_touch_panel_variant(VOID)
{
    return gTouch.panel;
}

BOOL piano_touch_init(VOID)
{
    TouchPlatformOps savedOps = gTouch.ops;
    const BOOL savedBound = gTouch.opsBound;
    touchZero(&gTouch, sizeof(gTouch));
    gTouch.ops = savedOps;
    gTouch.opsBound = savedBound;

    const PianoDriverStage stage = pianoFeatureGetStage(PIANO_SW_TOUCH);
    gTouch.stage = stage;
    gTouch.nativeMode = pianoFeatureGetParam(PIANO_PARAM_TOUCH_NATIVE);
    gTouch.flipArg = pianoFeatureGetParam(PIANO_PARAM_TOUCH_FLIP);

    /* Stage 0: inert.  No SPI, no GPIO, no sleep, no host command. */
    if (stage == PIANO_DRV_STAGE_INERT) {
        return FALSE;
    }
    if (!gTouch.opsBound || gTouch.ops.spiXfer == 0) {
        return FALSE;
    }

    /* Read-only GPIO100 panel strap (1 = BOE, 0 = CSOT, other = unknown). */
    gTouch.panel = PIANO_PANEL_UNKNOWN;
    if (gTouch.ops.readGpio100 != 0) {
        const INT32 level = touchReadGpio100(gTouch.ops.ctx);
        gTouch.panel = pianoPanelFromGpio100(level);
    }

    /* piano-touch-flip: 0 = auto (BOE -> flipY 0, CSOT -> flipY 1, unknown assumes CSOT),
     * 1/2/3 explicit bits (bit 0 X, bit 1 Y). */
    if (gTouch.flipArg == 0u) {
        gTouch.flipMask = (gTouch.panel == PIANO_PANEL_BOE_NT36532E) ? 0u : 2u;
    } else {
        gTouch.flipMask = gTouch.flipArg & 3u;
    }

    touchConfigureChip(gTouch.chip);

    /* Trim-ID identify (engine reset + 3 hardware tables). */
    if (piano_touch::ntIdentify(gTouch.chip) != piano_touch::kTouchOk) {
        return FALSE;
    }
    gTouch.identified = TRUE;

    if (stage == PIANO_DRV_STAGE_SURVEY) {
        gTouch.initialized = TRUE;
        return TRUE;
    }

    /* TOUCH-001: the 864-byte stub and any truncated image are rejected before a single
     * download byte is written. */
    if (gTouch.ops.firmwareData == 0) {
        return FALSE;
    }
    if (piano_touch::validateFirmwareImage(gTouch.ops.firmwareData, gTouch.ops.firmwareBytes,
                                           &gTouch.firmware) != piano_touch::kTouchOk) {
        return FALSE;
    }
    gTouch.firmwareValid = TRUE;
    if (piano_touch::parseImage(gTouch.ops.firmwareData, gTouch.ops.firmwareBytes,
                                gTouch.image) != piano_touch::kTouchOk) {
        return FALSE;
    }
    if (piano_touch::ntDownload(gTouch.chip, gTouch.image, gTouch.ops.firmwareData,
                                gTouch.ops.firmwareBytes) != piano_touch::kTouchOk) {
        return FALSE;
    }
    gTouch.downloaded = TRUE;
    ++gTouch.downloads;

    /* Start: payload length, firmware info, calibration wait (0xa3), then the three
     * host commands (stylus off, idle baseline update, operating mode 2). */
    if (piano_touch::ntStart(gTouch.chip, TRUE, 2u, TRUE) != piano_touch::kTouchOk) {
        return FALSE;
    }
    gTouch.calibrated = (gTouch.chip.calibrated != 0u) ? TRUE : FALSE;
    if (!gTouch.calibrated) {
        return FALSE;
    }

    if (stage == PIANO_DRV_STAGE_INIT) {
        gTouch.initialized = TRUE;
        return TRUE;
    }

    /* ACTIVE: arm the matrix and tracker, publish an empty report (ID 1). */
    piano_touch::TouchMatrixConfig mcfg;
    touchMatrixConfig(mcfg);
    piano_touch::matrixReset(gTouch.matrix, mcfg);
    piano_touch::TouchTrackerConfig tcfg = piano_touch::touchTrackerDefaultConfig();
    piano_touch::trackerReset(gTouch.tracker, tcfg);
    touchEmptyReport();
    gTouch.initialized = TRUE;
    return TRUE;
}

BOOL piano_touch_process_frame(const UINT8 *thpBlock, UINT32 blockLen, UINT64 nowMs)
{
    if (gTouch.stage != PIANO_DRV_STAGE_ACTIVE || !gTouch.initialized) {
        return FALSE;
    }
    if (thpBlock == 0 || blockLen < piano_touch::kTouchTransportBytes) {
        return FALSE;
    }
    if (gTouch.haveNow && nowMs < gTouch.lastNowMs) {
        return FALSE; /* backwards timestamp: reject without corrupting state */
    }

    const piano_touch::TouchFrameKind kind = piano_touch::ntFrameKind(thpBlock);
    if (kind == piano_touch::TouchFrameKind::handshake) {
        gTouch.lastNowMs = nowMs;
        gTouch.haveNow = TRUE;
        ++gTouch.framesHandshake;
        ++gTouch.irqFrames;
        return TRUE;
    }
    if (kind == piano_touch::TouchFrameKind::watchdog) {
        /* The controller restarted its touch MCU: lift contacts and re-arm learning. */
        gTouch.lastNowMs = nowMs;
        gTouch.haveNow = TRUE;
        ++gTouch.framesWatchdog;
        ++gTouch.irqFrames;
        piano_touch::trackerCancel(gTouch.tracker);
        piano_touch::TouchMatrixConfig mcfg;
        touchMatrixConfig(mcfg);
        piano_touch::matrixReset(gTouch.matrix, mcfg);
        touchEmptyReport();
        return TRUE;
    }

    const UINT32 packetLen = blockLen - piano_touch::kTouchTransportBytes;
    const UINT8 *packet = thpBlock + piano_touch::kTouchTransportBytes;
    const piano_touch::TouchFeed feed = piano_touch::matrixFeed(gTouch.matrix, packet, packetLen);
    if (feed == piano_touch::TouchFeed::badChecksum) {
        ++gTouch.framesBad;
        return FALSE;
    }
    if (feed == piano_touch::TouchFeed::skipped) {
        return FALSE;
    }
    gTouch.lastNowMs = nowMs;
    gTouch.haveNow = TRUE;
    ++gTouch.framesOk;
    ++gTouch.irqFrames;
    if (feed == piano_touch::TouchFeed::decoded) {
        (void)piano_touch::trackerUpdate(gTouch.tracker, gTouch.matrix.points,
                                         gTouch.matrix.pointCount, nowMs);
        gTouch.lastFrameNo = gTouch.matrix.lastFrameNo;
        touchPublishReport(gTouch.tracker);
    }
    return TRUE;
}

BOOL piano_touch_latest_hid_report(UINT8 outReport[49], UINT32 *outLen)
{
    if (outLen != 0) {
        *outLen = 0u;
    }
    if (outReport == 0) {
        return FALSE;
    }
    if (gTouch.stage != PIANO_DRV_STAGE_ACTIVE || !gTouch.initialized) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < kTouchReportBytes; ++i) {
        outReport[i] = gTouch.latestReport[i];
    }
    if (outLen != 0) {
        *outLen = gTouch.reportLen;
    }
    return TRUE;
}

} /* extern "C" */
