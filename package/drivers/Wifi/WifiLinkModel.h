/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiLinkModel.h — freestanding WCN7860 link model: firmware arena + SHA-256 check, MHI /
 * BHI / BHIe boot state machine, and the QMI/CE/WMI passive-scan + association state
 * machine.
 *
 * This is a host-testable *model* of the link software, not a wire-compatible firmware
 * stack yet.  Every hardware access goes through injected callbacks (WifiMhiIo /
 * WifiFirmwareIo); all state is caller-owned POD (.bss), zero heap, zero static ctors,
 * zero floating point.  C11 / C++20 compatible.
 */
#pragma once
#ifndef WIFI_LINK_MODEL_H
#define WIFI_LINK_MODEL_H

#include "types.h"
#include "fs/Sha256.h"
#include "WifiHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. Runtime firmware reader + DMA arena
 * ============================================================================================ */

/* Same callback shape as the L0 FirmwareReader (FirmwareLoader.h); kept local so the
 * link model depends only on types.h + WifiHardware.h and stays freestanding. */
typedef struct WifiFirmwareIo {
    VOID *ctx;
    INT32 (*sizeFn)(VOID *ctx, const CHAR8 *name, UINT32 *outSize);
    INT32 (*readFn)(VOID *ctx, const CHAR8 *name, UINT32 offset, VOID *out, UINT32 maxLen,
                    UINT32 *outLen);
} WifiFirmwareIo;

/* One physically contiguous DMA window supplied by the owner (host: identity-mapped). */
typedef struct WifiDmaArena {
    UINT8  *cpu;
    UINT64  bus;
    UINT32  bytes;
} WifiDmaArena;

/* Bump allocator over WifiDmaArena: every allocation is aligned to its own size rounded up
 * to a power of two (at least 64 bytes; page-aligned from 4 KiB on) and zeroed. */
typedef struct WifiArena {
    UINT8  *va;
    UINT64  bus;
    UINT32  bytes;
    UINT32  used;
    UINT32  allocations;
    UINT32  failures;
} WifiArena;

VOID    wifiArenaInit(WifiArena *a, UINT8 *va, UINT64 bus, UINT32 bytes);
UINT8  *wifiArenaAlloc(WifiArena *a, UINT32 bytes, UINT64 *outBus);

/* ============================================================================================
 * 2. Firmware image verification + load (image/peach/amss20.bin, runtime only)
 * ============================================================================================ */

typedef struct WifiFirmwareImage {
    UINT32 size;         /* total image bytes */
    UINT32 sblBytes;     /* BHI stage: min(size, 512 KiB) */
    UINT32 imageOffset;  /* BHIe stage offset: 0 or sblBytes */
    UINT32 imageBytes;   /* BHIe stage bytes */
    UINT32 segments;     /* ceil(imageBytes / 512 KiB) */
    BOOL   split;        /* ELF magic found at sblBytes */
    BOOL   verified;     /* SHA-256 matched the caller's expected digest */
    UINT8  digest[SHA256_BYTES];
} WifiFirmwareImage;

/* Reads the size and the ELF magic at sblBytes to decide split vs single image. */
BOOL wifiFirmwareInspect(const WifiFirmwareIo *io, WifiFirmwareImage *out);
/* Inspect + SHA-256 over the whole file in `chunkBytes` pieces; verifies using sha256_*. */
BOOL wifiFirmwareVerify(const WifiFirmwareIo *io, const UINT8 expected[SHA256_BYTES],
                        UINT8 *chunk, UINT32 chunkBytes, WifiFirmwareImage *out);
/* Copies the SBL and the BHIe segment table (16-byte little-endian entries: address, size)
 * and the image segments into the arena.  Returns the bus addresses the registers need. */
BOOL wifiFirmwareLoad(const WifiFirmwareIo *io, const WifiFirmwareImage *img,
                      WifiArena *arena, UINT64 *outSblBus, UINT32 *outSblBytes,
                      UINT64 *outTableBus, UINT32 *outTableBytes);

/* ============================================================================================
 * 3. MHI / BHI / BHIe boot state machine
 * ============================================================================================ */

typedef struct WifiMhiIo {
    VOID *ctx;
    UINT32 (*read)(VOID *ctx, UINT32 reg);
    VOID   (*write)(VOID *ctx, UINT32 reg, UINT32 value);
} WifiMhiIo;

/* WifiMhiModel::phase */
#define WIFI_MHI_PHASE_IDLE            ((UINT32)0u)
#define WIFI_MHI_PHASE_RESETTING       ((UINT32)1u)
#define WIFI_MHI_PHASE_SBL_LOADING     ((UINT32)2u)
#define WIFI_MHI_PHASE_WAIT_READY      ((UINT32)3u)
#define WIFI_MHI_PHASE_NEED_CONTEXTS   ((UINT32)4u)
#define WIFI_MHI_PHASE_WAIT_SBL        ((UINT32)5u)
#define WIFI_MHI_PHASE_IMAGE_LOADING   ((UINT32)6u)
#define WIFI_MHI_PHASE_WAIT_MISSION    ((UINT32)7u)
#define WIFI_MHI_PHASE_DONE            ((UINT32)8u)
#define WIFI_MHI_PHASE_FAILED          ((UINT32)9u)

/* WifiMhiModel::error */
#define WIFI_MHI_ERR_NONE              ((UINT32)0u)
#define WIFI_MHI_ERR_LAYOUT            ((UINT32)1u)
#define WIFI_MHI_ERR_NOT_PBL           ((UINT32)2u)
#define WIFI_MHI_ERR_BHI               ((UINT32)3u)
#define WIFI_MHI_ERR_BHIE              ((UINT32)4u)
#define WIFI_MHI_ERR_SYS_ERR           ((UINT32)5u)
#define WIFI_MHI_ERR_TIMEOUT           ((UINT32)6u)
#define WIFI_MHI_ERR_STATE             ((UINT32)7u)
#define WIFI_MHI_ERR_RDDM              ((UINT32)8u)

typedef struct WifiMhiModel {
    WifiMhiIo io;
    UINT32 space;         /* mapped register space bytes (BAR0 size) */
    UINT32 reglen;        /* MHI_REG_LEN (or space) */
    UINT32 bhi;           /* BHI offset inside BAR0 */
    UINT32 bhie;          /* BHIe offset inside BAR0 */
    UINT32 phase;
    UINT32 error;
    UINT32 failedPhase;
    UINT32 ee;            /* last execution-environment word */
    UINT32 state;         /* last MHI state field */
    UINT32 seq;           /* transfer session sequence (never 0) */
    UINT32 errcode;
    UINT32 errdbg[3];
    UINT32 statusBefore;  /* BHI status as found */
    UINT32 statusCleared; /* BHI status after the host wrote 0 */
    BOOL   clearTook;
    UINT64 sblBus;
    UINT64 tableBus;
    UINT32 sblBytes;
    UINT32 tableBytes;
    UINT32 msiVector;
} WifiMhiModel;

/* Reads REGLEN/BHIOFF/BHIEOFF and validates the layout (false = WIFI_MHI_ERR_LAYOUT). */
BOOL   wifiMhiOpen(WifiMhiModel *m, const WifiMhiIo *io, UINT32 spaceBytes);
/* Zeroes BHIe + 0x60..0x78 (receive vector block); returns words written. */
UINT32 wifiMhiClearRxVectors(WifiMhiModel *m);
/* Starts the boot: checks PBL/EDL, clears BHI status, hands over the SBL. */
UINT32 wifiMhiBegin(WifiMhiModel *m, UINT32 msiVector, UINT64 sblBus, UINT32 sblBytes,
                    UINT64 tableBus, UINT32 tableBytes, UINT32 seq);
/* Advances the phase from the device's registers; returns the (new) phase. */
UINT32 wifiMhiStep(WifiMhiModel *m);
/* Called by the owner after it programmed the 32 KiB context arrays at NEED_CONTEXTS. */
UINT32 wifiMhiContextsDone(WifiMhiModel *m);
/* Owner's deadline expired: fails the boot unless idle/done/failed. */
UINT32 wifiMhiTimedOut(WifiMhiModel *m);
UINT32 wifiMhiReadEe(WifiMhiModel *m);
UINT32 wifiMhiReadState(WifiMhiModel *m);
const CHAR8 *wifiMhiPhaseName(UINT32 phase);
const CHAR8 *wifiMhiErrorName(UINT32 error);

/* MHI context arrays: channel contexts @0, event contexts @0x2000, command context @0x3000,
 * rings @0x4000 (each ring aligned to its own length). */
typedef struct WifiMhiContexts {
    UINT8  *va;
    UINT64  bus;
    UINT32  bytes;
    UINT64  eventBus[2];
    UINT32  eventBytes[2];
    UINT64  commandBus;
    UINT32  commandBytes;
    UINT64  acked[2];
    UINT32  writes;
    UINT32  acks;
} WifiMhiContexts;

BOOL wifiMhiContextsPlan(WifiMhiContexts *c, UINT8 *va, UINT64 bus, UINT32 bytes);
VOID wifiMhiContextsProgram(WifiMhiContexts *c, const WifiMhiIo *io, UINT32 reglen);

/* ============================================================================================
 * 4. Copy-engine ring model (3 rings per pipe reduced to one descriptor ring)
 * ============================================================================================ */

typedef struct WifiCeRing {
    UINT32 head;
    UINT32 tail;
    UINT32 pending;
    UINT32 completed;
    UINT32 submitted;
    UINT32 bytes;
} WifiCeRing;

VOID wifiCeRingInit(WifiCeRing *ring);
BOOL wifiCeRingSubmit(WifiCeRing *ring, UINT32 bytes);
BOOL wifiCeRingComplete(WifiCeRing *ring);
UINT32 wifiCeRingPending(const WifiCeRing *ring);

/* ============================================================================================
 * 5. QMI / WMI link state machine: passive scan + association
 *
 * Message envelope (little endian, 32-byte header):
 *   [0] magic 0x49464957 ("WIFI")   [1] version 1
 *   [2] kind (event kind or request op)   [3] seq
 *   [4] status / arg0   [5] count / arg1   [6] arg0   [7] arg1
 * A SCAN_DONE event carries `count` 60-byte entries after the header.
 * ============================================================================================ */

/* WifiLinkModel::phase */
#define WIFI_LINK_PHASE_OFFLINE       ((UINT32)0u)
#define WIFI_LINK_PHASE_MHI_BOOT      ((UINT32)1u)
#define WIFI_LINK_PHASE_MHI_READY     ((UINT32)2u) /* waiting for QMI service ready */
#define WIFI_LINK_PHASE_READY         ((UINT32)3u)
#define WIFI_LINK_PHASE_SCANNING      ((UINT32)4u)
#define WIFI_LINK_PHASE_ASSOCIATING   ((UINT32)5u)
#define WIFI_LINK_PHASE_ASSOCIATED    ((UINT32)6u)
#define WIFI_LINK_PHASE_FAILED        ((UINT32)7u)

/* WifiLinkModel::error */
#define WIFI_LINK_ERR_NONE            ((UINT32)0u)
#define WIFI_LINK_ERR_TIMEOUT         ((UINT32)1u)
#define WIFI_LINK_ERR_STATE           ((UINT32)2u)
#define WIFI_LINK_ERR_SCAN            ((UINT32)3u)
#define WIFI_LINK_ERR_ASSOC           ((UINT32)4u)
#define WIFI_LINK_ERR_PROTOCOL        ((UINT32)5u)

#define WIFI_MSG_KIND_QMI_READY       ((UINT32)0x0100u)
#define WIFI_MSG_KIND_SCAN_DONE       ((UINT32)0x0101u)
#define WIFI_MSG_KIND_ASSOC_DONE      ((UINT32)0x0102u)
#define WIFI_MSG_KIND_DISCONNECTED    ((UINT32)0x0103u)
#define WIFI_MSG_KIND_ERROR           ((UINT32)0x0104u)

#define WIFI_MSG_OP_SCAN              ((UINT32)0x0001u)
#define WIFI_MSG_OP_ASSOC             ((UINT32)0x0002u)
#define WIFI_MSG_OP_DISCONNECT        ((UINT32)0x0003u)

#define WIFI_MSG_MAGIC                ((UINT32)0x49464957u)
#define WIFI_MSG_VERSION              ((UINT32)1u)
#define WIFI_MSG_HEADER_WORDS         ((UINT32)8u)
#define WIFI_MSG_HEADER_BYTES         ((UINT32)(8u * 4u))
#define WIFI_SCAN_ENTRY_BYTES         ((UINT32)60u)

typedef struct WifiScanEntry {
    UINT32 band;          /* 0 = 2.4 GHz, 1 = 5 GHz */
    UINT32 channel;
    INT32  rssi;
    UINT32 capabilities;  /* security capability bits */
    UINT32 ssidLen;
    UINT8  ssid[WIFI_LINK_SSID_MAX];
    UINT8  bssid[6];
} WifiScanEntry;

typedef struct WifiLinkModel {
    UINT32 phase;
    UINT32 error;
    UINT32 seq;
    UINT32 qmiReady;
    WifiCeRing txRing;
    WifiCeRing rxRing;
    UINT8  txMsg[WIFI_LINK_MSG_MAX];
    UINT32 txLen;
    UINT32 txKind;
    UINT32 txSeq;
    UINT32 scanSeq;
    UINT32 scanBandMask;
    UINT32 scanCount;
    UINT32 scanTotal;
    WifiScanEntry scan[WIFI_LINK_SCAN_MAX];
    UINT32 assocIndex;
    UINT32 assocSeq;
    BOOL   associated;
    UINT32 aid;
    UINT32 channel;
    UINT32 band;
    UINT64 scanDeadlineMs;
    UINT64 assocDeadlineMs;
    UINT32 scansRequested;
    UINT32 scansCompleted;
    UINT32 assocsRequested;
    UINT32 assocsCompleted;
    UINT32 disconnects;
    UINT32 errors;
    UINT32 events;
    UINT32 lastEventKind;
    UINT32 lastEventStatus;
} WifiLinkModel;

VOID wifiLinkInit(WifiLinkModel *m);
VOID wifiLinkReset(WifiLinkModel *m);
BOOL wifiLinkMhiReady(WifiLinkModel *m, UINT64 nowMs);
BOOL wifiLinkQmiReady(WifiLinkModel *m, UINT64 nowMs);
BOOL wifiLinkRequestScan(WifiLinkModel *m, UINT32 bandMask, UINT64 nowMs, UINT64 timeoutMs);
BOOL wifiLinkRequestAssociate(WifiLinkModel *m, UINT32 entryIndex, UINT64 nowMs,
                              UINT64 timeoutMs);
VOID wifiLinkDisconnect(WifiLinkModel *m);
BOOL wifiLinkPoll(WifiLinkModel *m, UINT64 nowMs);
BOOL wifiLinkFeedMessage(WifiLinkModel *m, const UINT8 *msg, UINT32 len);
/* Builds an event envelope (kind + optional scan entries) for the firmware side of the
 * model / host tests.  Returns the byte length written, or 0 on a short buffer. */
UINT32 wifiLinkBuildEvent(UINT8 *buf, UINT32 cap, UINT32 kind, UINT32 seq, UINT32 status,
                          UINT32 arg0, UINT32 arg1, const WifiScanEntry *entries,
                          UINT32 count);
const CHAR8 *wifiLinkPhaseName(UINT32 phase);
const CHAR8 *wifiLinkErrorName(UINT32 error);

#ifdef __cplusplus
}
#endif
#endif /* WIFI_LINK_MODEL_H */
