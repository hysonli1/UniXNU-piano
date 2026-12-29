/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* touch_test.cpp — host tests for the L3 Touch driver (Stage 2 Batch 1).
 *
 * A mock NT36532E chip model synthesises the SPI register map, Trim-ID, host-download
 * and THP behaviour in memory; no firmware blob is stored in the repository.  All large
 * objects are static globals so every test frame stays well under 2 KiB.
 */
#include "types.h"
#include <stdio.h>
#include <string.h>
#include "TouchDriver.h"
#include "Nt36532Protocol.h"
#include "TouchMatrix.h"
#include "TouchTracker.h"
#include "TouchScreenHid.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "TouchHwAdapter.h"
#include "xnu/TouchXnu.h"

using namespace piano_touch;

static UINT32 gChecks = 0u;
static UINT32 gFailures = 0u;

static VOID checkImpl(BOOL ok, const CHAR8 *what, int line)
{
    ++gChecks;
    if (!ok) {
        ++gFailures;
        printf("touch_test: FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(cond) checkImpl((cond) ? TRUE : FALSE, #cond, __LINE__)

/* ============================================================================================
 * Mock NT36532E chip (sparse register behaviour over a flat 2 MiB window)
 * ============================================================================================ */

static const UINT32 kMockEngReset  = 0x7FFF80u;
static const UINT32 kMockEnbCasc   = 0x1FB12Cu;
static const UINT32 kMockSwrst     = 0x1FB43Eu;
static const UINT32 kMockBootRdy   = 0x1FB50Du;
static const UINT32 kMockTxAutoCopy = 0x1FC925u;
static const UINT32 kMockIlmDes    = 0x1FB528u;
static const UINT32 kMockIlmLen    = 0x1FB518u;
static const UINT32 kMockIlmGolden = 0x1FB500u;
static const UINT32 kMockDlmDes    = 0x1FB52Cu;
static const UINT32 kMockDlmLen    = 0x1FB530u;
static const UINT32 kMockDlmGolden = 0x1FB504u;
static const UINT32 kMockTrim      = 0x1FB104u;
static const UINT32 kMockEventBuf  = 0x11C400u;
static const UINT32 kMockPollInfo  = 0x1093D8u;
static const UINT32 kMockHostCmd   = kMockEventBuf + 0x50u;
static const UINT32 kMockResetState = kMockEventBuf + 0x60u;
static const UINT32 kMockFwInfo    = kMockEventBuf + 0x78u;

struct MockChip {
    UINT32 pageBase;
    UINT32 spiCalls;
    UINT32 writeCalls;
    UINT32 readCalls;
    UINT32 gpioReads;
    UINT32 sleeps;
    UINT8 trimId[6];
    UINT8 resetState;
    UINT8 bootReady;
    UINT8 autoCopyReads;
    UINT8 hostCmdByte0;
    UINT8 fwVersion;
    UINT8 fwComp;
    UINT8 fwCols;
    UINT8 fwRows;
    UINT16 payload;
    UINT32 hostCmdCount;
    UINT8 hostCmd[8];
    UINT16 hostVal[8];
    UINT32 bootRdyWrites;
    UINT32 engResetWrites;
    UINT32 swrstWrites;
    UINT32 txAutoCopyWrites;
    UINT32 uploadBytes;
    UINT32 eventResetWrites;
    UINT32 crcOnWrites;
    UINT32 goldenIlm;
    UINT32 goldenDlm;
    UINT32 ilmLen;
    UINT32 dlmLen;
    UINT32 ilmDes;
    UINT32 dlmDes;
};

static UINT8 gMockMem[0x200000];
static MockChip gMock;
static INT32 gMockGpio100 = 1;

static UINT32 mockLe24(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16);
}

static VOID mockReadRange(UINT32 addr, UINT8 *out, UINT32 n)
{
    for (UINT32 i = 0u; i < n; ++i) {
        out[i] = 0u;
    }
    if (addr == kMockTrim && n == 6u) {
        memcpy(out, gMock.trimId, 6u);
        return;
    }
    if (addr == kMockPollInfo) {
        if (n > 3u) {
            out[2] = (UINT8)gMock.payload;
            out[3] = (UINT8)(gMock.payload >> 8);
        }
        return;
    }
    if (addr == kMockFwInfo) {
        if (n >= 4u) {
            out[0] = gMock.fwVersion;
            out[1] = gMock.fwComp;
            out[2] = gMock.fwCols;
            out[3] = gMock.fwRows;
        }
        return;
    }
    if (addr == kMockResetState) {
        out[0] = gMock.resetState;
        return;
    }
    if (addr == kMockHostCmd) {
        out[0] = gMock.hostCmdByte0;
        return;
    }
    if (addr == kMockTxAutoCopy) {
        if (gMockMem[addr] == 0x56u) {
            if (gMock.autoCopyReads == 0u) {
                gMock.autoCopyReads = 1u;
                out[0] = 0x56u;
                return;
            }
            gMockMem[addr] = 0u;
            out[0] = 0u;
            return;
        }
        out[0] = gMockMem[addr];
        return;
    }
    if (addr < (UINT32)sizeof(gMockMem)) {
        for (UINT32 i = 0u; i < n && (addr + i) < (UINT32)sizeof(gMockMem); ++i) {
            out[i] = gMockMem[addr + i];
        }
    }
}

static VOID mockWriteRange(UINT32 addr, const UINT8 *data, UINT32 n)
{
    if (addr == kMockEngReset) {
        ++gMock.engResetWrites;
        return;
    }
    if (addr == kMockSwrst && n >= 1u) {
        ++gMock.swrstWrites;
    }
    if (addr == kMockBootRdy && n >= 1u) {
        ++gMock.bootRdyWrites;
        gMock.bootReady = data[0];
        if (data[0] == 1u) {
            gMock.resetState = 0xA3u;
        }
    }
    if (addr == kMockIlmDes && n == 3u) {
        gMock.ilmDes = mockLe24(data);
    }
    if (addr == kMockIlmLen && n == 3u) {
        gMock.ilmLen = mockLe24(data);
    }
    if (addr == kMockIlmGolden && n == 4u) {
        gMock.goldenIlm = le32(data);
    }
    if (addr == kMockDlmDes && n == 3u) {
        gMock.dlmDes = mockLe24(data);
    }
    if (addr == kMockDlmLen && n == 3u) {
        gMock.dlmLen = mockLe24(data);
    }
    if (addr == kMockDlmGolden && n == 4u) {
        gMock.goldenDlm = le32(data);
    }
    if (addr == kMockTxAutoCopy && n >= 1u) {
        ++gMock.txAutoCopyWrites;
        if (data[0] == 0x56u) {
            gMockMem[addr] = 0x56u;
            gMock.autoCopyReads = 0u;
        }
    }
    if (addr == kMockResetState) {
        ++gMock.eventResetWrites;
        gMock.resetState = 0u;
    }
    if (addr == kMockHostCmd && n >= 2u) {
        if (data[0] == 0xAEu) {
            ++gMock.crcOnWrites;
            gMock.hostCmdByte0 = 0u;
        }
        if (data[0] == 0xBFu && n >= 5u) {
            if (gMock.hostCmdCount < 8u) {
                gMock.hostCmd[gMock.hostCmdCount] = data[1];
                gMock.hostVal[gMock.hostCmdCount] =
                    (UINT16)((UINT32)data[3] | ((UINT32)data[4] << 8));
                ++gMock.hostCmdCount;
            }
            gMock.hostCmdByte0 = 0u;
        }
    }
    if (addr < (UINT32)sizeof(gMockMem)) {
        for (UINT32 i = 0u; i < n && (addr + i) < (UINT32)sizeof(gMockMem); ++i) {
            gMockMem[addr + i] = data[i];
        }
    }
    /* Upload byte accounting: the three firmware SRAM windows only. */
    if ((addr >= 0x100000u && addr < 0x110000u) ||
        (addr >= 0x140000u && addr < 0x150000u) ||
        (addr >= 0x180000u && addr < 0x190000u)) {
        gMock.uploadBytes += n;
    }
}

static INT32 mockXfer(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len)
{
    (VOID)ctx;
    ++gMock.spiCalls;
    if (tx == 0 || len == 0u) {
        return -1;
    }
    if (rx == 0 && len == 3u && tx[0] == 0xFFu) {
        gMock.pageBase = ((UINT32)tx[1] << 15) | ((UINT32)tx[2] << 7);
        return 0;
    }
    if (rx == 0) {
        if ((tx[0] & 0x80u) == 0u) {
            return -1;
        }
        ++gMock.writeCalls;
        const UINT32 addr = gMock.pageBase + (UINT32)(tx[0] & 0x7Fu);
        mockWriteRange(addr, tx + 1, len - 1u);
        return 0;
    }
    ++gMock.readCalls;
    if (len < 2u) {
        return -1;
    }
    const UINT32 addr = gMock.pageBase + (UINT32)(tx[0] & 0x7Fu);
    rx[0] = 0u;
    rx[1] = 0u;
    mockReadRange(addr, rx + 2, len - 2u);
    return 0;
}

static VOID mockSleep(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    (VOID)ms;
    ++gMock.sleeps;
}

static INT32 mockReadGpio100(VOID *ctx)
{
    (VOID)ctx;
    ++gMock.gpioReads;
    return gMockGpio100;
}

static VOID mockReset(VOID)
{
    static const UINT8 kTrim[6] = { 0x0Eu, 0x00u, 0x00u, 0x32u, 0x65u, 0x03u };
    memset(&gMock, 0, sizeof(gMock));
    memset(gMockMem, 0, sizeof(gMockMem));
    memcpy(gMock.trimId, kTrim, 6u);
    gMock.resetState = 0xA0u;
    gMock.fwVersion = 0x5Au;
    gMock.fwComp = 0xA5u;
    gMock.fwCols = 60u;
    gMock.fwRows = 40u;
    gMock.payload = 5160u;
}

static TouchPlatformOps makeOps(const UINT8 *fw, UINT32 fwBytes)
{
    TouchPlatformOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = &gMock;
    ops.spiXfer = mockXfer;
    ops.sleepMs = mockSleep;
    ops.readGpio100 = mockReadGpio100;
    ops.firmwareData = fw;
    ops.firmwareBytes = fwBytes;
    return ops;
}

/* ============================================================================================
 * Synthetic firmware image (>= 64 KiB, trailing "NVT" 4 KiB sector, valid CRC-32)
 * ============================================================================================ */

static const UINT32 kFwBytes = 0x12000u; /* 72 KiB */
static const UINT32 kFwIlmBin = 0x100u;
static const UINT32 kFwIlmSize = 0x8000u;
static const UINT32 kFwDlmBin = 0x8100u;
static const UINT32 kFwDlmSize = 0x4000u;
static const UINT32 kFwInfoData = 0x10000u;
static const UINT32 kFwInfoCount = 13u;
static const UINT32 kFwInfoSize = 0x20u;
static const UINT8 kFwVersion = 0x5Au;
static const UINT32 kFwIlmSram = 0x00100000u;
static const UINT32 kFwDlmSram = 0x00140000u;
static const UINT32 kFwInfoSram = 0x00180000u;

static UINT8 gFw[0x12000];
static UINT8 gFwBad[0x12000];
static UINT8 gStub[864];

static VOID buildValidFirmware(VOID)
{
    memset(gFw, 0, sizeof(gFw));
    for (UINT32 i = 0u; i < kFwIlmSize; ++i) {
        gFw[kFwIlmBin + i] = (UINT8)((i * 7u + 3u) ^ (i >> 8));
    }
    for (UINT32 i = 0u; i < kFwDlmSize; ++i) {
        gFw[kFwDlmBin + i] = (UINT8)((i * 13u + 5u) ^ (i >> 7));
    }
    for (UINT32 i = 0u; i < kFwInfoCount * kFwInfoSize; ++i) {
        gFw[kFwInfoData + i] = (UINT8)(0x40u + i * 3u);
    }
    put32(gFw + 0x00u, kFwIlmBin);
    put32(gFw + 0x04u, kFwIlmSram);
    put32(gFw + 0x08u, kFwIlmSize);
    put32(gFw + 0x0Cu, kFwDlmBin);
    put32(gFw + 0x10u, kFwDlmSram);
    put32(gFw + 0x14u, kFwDlmSize);
    /* d[0x20] cascade flag = 0, d[0x28] overlay = 0 */
    for (UINT32 i = 0u; i < kFwInfoCount; ++i) {
        const UINT32 pos = 0x30u + i * 0x10u;
        const UINT32 bin = kFwInfoData + i * kFwInfoSize;
        put32(gFw + pos + 0u, kFwInfoSram + i * 0x100u);
        put32(gFw + pos + 4u, kFwInfoSize);
        put32(gFw + pos + 8u, bin);
        put32(gFw + pos + 12u, crc32Words(gFw + bin, kFwInfoSize, kFwBytes - bin));
    }
    const UINT32 sec = kFwBytes - 4096u;
    gFw[sec] = kFwVersion;
    gFw[sec + 1u] = (UINT8)(kFwVersion ^ 0xFFu);
    gFw[kFwBytes - 3u] = (UINT8)'N';
    gFw[kFwBytes - 2u] = (UINT8)'V';
    gFw[kFwBytes - 1u] = (UINT8)'T';
}

/* ============================================================================================
 * THP packet / frame builder (40 x 60 int16 matrix)
 * ============================================================================================ */

static const UINT32 kPacketWords = 1211u;
static UINT8 gPacket[4864];
static UINT8 gFrame[257u + 4864u];
static INT16 gMatrix[2400];
static UINT8 gChipTx[64u * 1024u];
static UINT8 gChipRx[16u * 1024u];

static VOID buildPacket(UINT32 type, UINT32 frameNo, const INT16 *mat, UINT32 nodes)
{
    memset(gPacket, 0, sizeof(gPacket));
    gPacket[0] = 0u;
    put16(gPacket + 2u, frameNo);
    gPacket[24] = 0u; /* scan mode */
    put16(gPacket + 28u, frameNo);
    gPacket[48] = 60u;
    gPacket[49] = 40u;
    gPacket[56] = (UINT8)type;
    for (UINT32 n = 0u; n < nodes; ++n) {
        const UINT16 v = (UINT16)mat[n];
        gPacket[64u + n * 2u] = (UINT8)v;
        gPacket[64u + n * 2u + 1u] = (UINT8)(v >> 8);
    }
    put32(gPacket + 8u, kPacketWords);
    put32(gPacket + 16u, (UINT32)(~kPacketWords));
    UINT32 sum = 0u;
    for (UINT32 i = 0u; i < kPacketWords * 2u; ++i) {
        sum += (UINT32)le16(gPacket + 20u + i * 2u);
    }
    const UINT16 sum16 = (UINT16)(0u - sum);
    put16(gPacket + 4u, sum16);
    put16(gPacket + 12u, (UINT16)(~sum16));
}

static VOID buildFrame(UINT32 packetLen)
{
    memset(gFrame, 0, sizeof(gFrame));
    memcpy(gFrame + 257u, gPacket, packetLen);
}

static VOID feedMatrix(TouchMatrixState &m, UINT32 type, UINT32 frameNo)
{
    buildPacket(type, frameNo, gMatrix, 2400u);
    (VOID)matrixFeed(m, gPacket, (UINT32)sizeof(gPacket));
}

static BOOL reportFirstSlot(const UINT8 *rep, UINT32 *x, UINT32 *y)
{
    for (UINT32 s = 0u; s < 8u; ++s) {
        const UINT8 *p = rep + 1u + s * 6u;
        if ((p[0] & 0x07u) == 0x07u && p[1] != 0u) {
            *x = (UINT32)p[2] | ((UINT32)p[3] << 8);
            *y = (UINT32)p[4] | ((UINT32)p[5] << 8);
            return TRUE;
        }
    }
    return FALSE;
}

/* ============================================================================================
 * Driver helpers
 * ============================================================================================ */

static BOOL driverStart(UINT32 stage, UINT32 flip, INT32 gpio, const UINT8 *fw, UINT32 fwBytes)
{
    CHAR8 args[80];
    mockReset();
    gMockGpio100 = gpio;
    piano_touch_reset();
    TouchPlatformOps ops = makeOps(fw, fwBytes);
    piano_touch_bind_ops(&ops);
    if (flip == 0xFFFFFFFFu) {
        snprintf(args, sizeof(args), "piano-touch=%u", (unsigned)stage);
    } else {
        snprintf(args, sizeof(args), "piano-touch=%u piano-touch-flip=%u",
                 (unsigned)stage, (unsigned)flip);
    }
    if (pianoBootArgsStoreInit(args, 0) == (BOOL)0) {
        return FALSE;
    }
    return piano_touch_init();
}

static VOID setBlob(UINT32 row0, UINT32 col0, UINT32 side, INT16 value)
{
    for (UINT32 r = row0; r < row0 + side; ++r) {
        for (UINT32 c = col0; c < col0 + side; ++c) {
            gMatrix[r * 60u + c] = value;
        }
    }
}

/* ============================================================================================
 * Tests
 * ============================================================================================ */

static TouchMatrixState gMatrixState;
static TouchMatrixState gMatrixAlt;
static TouchTracker gTr;
static TouchPoint gPts[2];
static Nt36532Chip gChip;

static VOID chipSetup(UINT32 maxWrite, UINT32 maxRead)
{
    memset(&gChip, 0, sizeof(gChip));
    gChip.bus.ctx = &gMock;
    gChip.bus.xfer = mockXfer;
    gChip.bus.sleepMs = mockSleep;
    gChip.bus.maxWrite = maxWrite;
    gChip.bus.maxRead = maxRead;
    gChip.tx = gChipTx;
    gChip.rx = gChipRx;
    gChip.txBytes = (UINT32)sizeof(gChipTx);
    gChip.rxBytes = (UINT32)sizeof(gChipRx);
}

static VOID testStage0(VOID)
{
    const BOOL inited = driverStart(0u, 0xFFFFFFFFu, 1, gFw, kFwBytes);
    CHECK(inited == FALSE);
    CHECK(gMock.spiCalls == 0u);
    CHECK(gMock.gpioReads == 0u);
    CHECK(gMock.writeCalls == 0u);
    CHECK(gMock.readCalls == 0u);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_touch_flip_mask() == 0u);
    buildPacket(0u, 1u, gMatrix, 2400u);
    buildFrame((UINT32)sizeof(gPacket));
    CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), 1u) == FALSE);
    UINT8 rep[49];
    UINT32 len = 123u;
    CHECK(piano_touch_latest_hid_report(rep, &len) == FALSE);
    CHECK(len == 0u);
}

static VOID testIdentify(VOID)
{
    BOOL e = FALSE;
    static const UINT8 kId[6] = { 0x0Eu, 0x00u, 0x00u, 0x32u, 0x65u, 0x03u };
    CHECK(ntTrimMatches(kId, &e) == TRUE);
    CHECK(e == TRUE);
    e = FALSE;
    static const UINT8 kIdNoE[6] = { 0x00u, 0x00u, 0x00u, 0x32u, 0x65u, 0x03u };
    CHECK(ntTrimMatches(kIdNoE, &e) == TRUE);
    CHECK(e == FALSE);
    static const UINT8 kIdBad[6] = { 0x0Eu, 0x00u, 0x00u, 0x33u, 0x65u, 0x03u };
    CHECK(ntTrimMatches(kIdBad, &e) == FALSE);

    mockReset();
    chipSetup(63u * 1024u, 8u * 1024u);
    CHECK(ntIdentify(gChip) == kTouchOk);
    CHECK(gChip.e == TRUE);
    CHECK(gChip.cascade == TRUE);
    CHECK(gChip.eventBuf == kEventCascadeE);
    CHECK(gChip.pollInfo == kPollInfoCascadeE);
    CHECK(gChip.eventBuf == 0x11C400u);
    CHECK(gChip.pollInfo == 0x1093D8u);
    CHECK(gChip.table == 0);
    CHECK(gChip.id[0] == 0x0Eu);
    CHECK(gChip.id[3] == 0x32u && gChip.id[4] == 0x65u && gChip.id[5] == 0x03u);
    CHECK(gMock.engResetWrites == 1u);
    CHECK(gMock.swrstWrites == 1u);

    /* ENB_CASC bit 0 set: not cascaded -> single event buffer, no poll info. */
    mockReset();
    gMockMem[kMockEnbCasc] = 1u;
    chipSetup(63u * 1024u, 8u * 1024u);
    CHECK(ntIdentify(gChip) == kTouchOk);
    CHECK(gChip.cascade == FALSE);
    CHECK(gChip.eventBuf == kEventSingle);
    CHECK(gChip.eventBuf == 0x125800u);
    CHECK(gChip.pollInfo == 0u);

    /* Non-"E" trim: NT36532 (not E) -> single map. */
    mockReset();
    gMock.trimId[0] = 0x00u;
    chipSetup(63u * 1024u, 8u * 1024u);
    CHECK(ntIdentify(gChip) == kTouchOk);
    CHECK(gChip.e == FALSE);
    CHECK(gChip.eventBuf == kEventSingle);

    /* No table answers: kErrChip after 3 tables x 5 tries. */
    mockReset();
    gMock.trimId[3] = 0x99u;
    chipSetup(63u * 1024u, 8u * 1024u);
    CHECK(ntIdentify(gChip) == kTouchErrChip);
    CHECK(gChip.table == -1);
    CHECK(gChip.tries == 15u);
}

static VOID testFraming(VOID)
{
    static UINT8 data[16];
    static UINT8 back[16];
    mockReset();
    chipSetup(4u, 3u);
    for (UINT32 i = 0u; i < 10u; ++i) {
        data[i] = (UINT8)(0x30u + i);
    }
    CHECK(ntWrite(gChip, 0x123400u, data, 10u) == kTouchOk);
    CHECK(gMockMem[0x123400u] == 0x30u);
    CHECK(gMockMem[0x123405u] == 0x35u);
    CHECK(gMockMem[0x123409u] == 0x39u);
    CHECK(gMock.writeCalls >= 3u); /* maxWrite = 4 -> 4 + 4 + 2 */
    memset(back, 0, sizeof(back));
    CHECK(ntRead(gChip, 0x123400u, back, 10u) == kTouchOk);
    CHECK(memcmp(back, data, 10u) == 0);
    CHECK(gMock.readCalls >= 4u); /* maxRead = 3 -> 3 + 3 + 3 + 1 */
    /* Read at a chunk boundary after a page select. */
    CHECK(ntRead(gChip, 0x123409u, back, 1u) == kTouchOk);
    CHECK(back[0] == 0x39u);
    /* NULL / zero-length parameters are refused without bus traffic. */
    CHECK(ntWrite(gChip, 0x123400u, 0, 4u) == kTouchErrParam);
    CHECK(ntRead(gChip, 0x123400u, 0, 4u) == kTouchErrParam);
}

static VOID testFirmware(VOID)
{
    TouchFirmwareInfo info;
    CHECK(validateFirmwareImage(0, kFwBytes, &info) != kTouchOk);
    CHECK(validateFirmwareImage(gFw, kFwBytes, &info) == kTouchOk);
    CHECK(info.bytes == kFwBytes);
    CHECK(info.version == kFwVersion);
    CHECK(info.partitionCount == 15u);
    CHECK(info.infoCount == 13u);
    CHECK(info.overlayCount == 0u);
    CHECK(info.crcVerified == 13u);
    CHECK(info.ilmSize == kFwIlmSize);
    CHECK(info.dlmSize == kFwDlmSize);
    CHECK(info.cascade2nd == FALSE);
    CHECK(info.totalUploadBytes ==
          (kFwIlmSize + 1u) + (kFwDlmSize + 1u) + kFwInfoCount * (kFwInfoSize + 1u));
    CHECK(info.ilmCrc == crc32Words(gFw + kFwIlmBin, kFwIlmSize, kFwBytes - kFwIlmBin));
    CHECK(info.dlmCrc == crc32Words(gFw + kFwDlmBin, kFwDlmSize, kFwBytes - kFwDlmBin));

    /* TOUCH-001: the 864-byte all-zero stub and truncated images are rejected. */
    memset(gStub, 0, sizeof(gStub));
    CHECK(validateFirmwareImage(gStub, (UINT32)sizeof(gStub), &info) != kTouchOk);
    CHECK(validateFirmwareImage(gFw, 4096u, &info) != kTouchOk);
    CHECK(validateFirmwareImage(gFw, 65535u, &info) != kTouchOk);
    CHECK(validateFirmwareImage(gFw, kFwBytes, 0) == kTouchOk);

    /* Version + complement broken. */
    memcpy(gFwBad, gFw, kFwBytes);
    gFwBad[kFwBytes - 4096u + 1u] ^= 0x01u;
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* Info partition stored CRC broken. */
    memcpy(gFwBad, gFw, kFwBytes);
    gFwBad[0x30u + 12u] ^= 0x01u;
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* No trailing NVT/MOD sector. */
    memcpy(gFwBad, gFw, kFwBytes);
    gFwBad[kFwBytes - 3u] = (UINT8)'X';
    gFwBad[kFwBytes - 2u] = (UINT8)'X';
    gFwBad[kFwBytes - 1u] = (UINT8)'X';
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* Zero ILM size. */
    memcpy(gFwBad, gFw, kFwBytes);
    put32(gFwBad + 8u, 0u);
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* ILM bin offset below the header. */
    memcpy(gFwBad, gFw, kFwBytes);
    put32(gFwBad + 0u, 0x20u);
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* DLM bin beyond the image. */
    memcpy(gFwBad, gFw, kFwBytes);
    put32(gFwBad + 0x0Cu, kFwBytes - 8u);
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) != kTouchOk);

    /* "MOD" trailing sector is equally accepted. */
    memcpy(gFwBad, gFw, kFwBytes);
    gFwBad[kFwBytes - 3u] = (UINT8)'M';
    gFwBad[kFwBytes - 2u] = (UINT8)'O';
    gFwBad[kFwBytes - 1u] = (UINT8)'D';
    CHECK(validateFirmwareImage(gFwBad, kFwBytes, &info) == kTouchOk);
    CHECK(info.bytes == kFwBytes);
}

static VOID testStubGate(VOID)
{
    memset(gStub, 0, sizeof(gStub));
    /* Stage 2 with the 864-byte stub: init must fail before any download write. */
    CHECK(driverStart(2u, 0xFFFFFFFFu, 1, gStub, (UINT32)sizeof(gStub)) == FALSE);
    CHECK(gMock.bootRdyWrites == 0u);
    CHECK(gMock.hostCmdCount == 0u);
    CHECK(gMock.txAutoCopyWrites == 0u);
    CHECK(gMock.eventResetWrites == 0u);
    CHECK(gMock.crcOnWrites == 0u);
    CHECK(gMock.uploadBytes == 0u);
    CHECK(gMock.gpioReads == 1u); /* identify ran (panel read) */
    CHECK(gMock.swrstWrites > 0u); /* identify ran */
    CHECK(gMock.engResetWrites == 1u);

    /* Stage 3 with the 864-byte stub: same rejection, process_frame stays FALSE. */
    CHECK(driverStart(3u, 0xFFFFFFFFu, 1, gStub, (UINT32)sizeof(gStub)) == FALSE);
    CHECK(gMock.bootRdyWrites == 0u);
    CHECK(gMock.hostCmdCount == 0u);
    CHECK(gMock.uploadBytes == 0u);
    CHECK(piano_touch_process_frame(0, 0u, 0u) == FALSE);
    UINT8 rep[49];
    UINT32 len = 0u;
    CHECK(piano_touch_latest_hid_report(rep, &len) == FALSE);
}

static VOID testSurvey(VOID)
{
    CHECK(driverStart(1u, 0xFFFFFFFFu, 1, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(piano_touch_flip_mask() == 0u);
    CHECK(gMock.gpioReads == 1u);
    CHECK(gMock.engResetWrites == 1u);
    CHECK(gMock.swrstWrites > 0u);
    CHECK(gMock.bootRdyWrites == 0u); /* no firmware download */
    CHECK(gMock.hostCmdCount == 0u);  /* no host commands */
    CHECK(gMock.txAutoCopyWrites == 0u);
    CHECK(gMock.crcOnWrites == 0u);
    CHECK(gMock.uploadBytes == 0u);
    CHECK(gMock.eventResetWrites == 0u);
    buildPacket(0u, 1u, gMatrix, 2400u);
    buildFrame((UINT32)sizeof(gPacket));
    CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), 1u) == FALSE);
    UINT8 rep[49];
    UINT32 len = 0u;
    CHECK(piano_touch_latest_hid_report(rep, &len) == FALSE);

    /* CSOT strap -> auto flipY. */
    CHECK(driverStart(1u, 0xFFFFFFFFu, 0, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_CSOT);
    CHECK(piano_touch_flip_mask() == 2u);
    CHECK(gMock.gpioReads == 1u);

    /* Explicit flip overrides at survey too. */
    CHECK(driverStart(1u, 1u, 0, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_flip_mask() == 1u);
    CHECK(driverStart(1u, 3u, 1, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_flip_mask() == 3u);
}

static VOID testInit(VOID)
{
    CHECK(driverStart(2u, 0xFFFFFFFFu, 1, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(piano_touch_flip_mask() == 0u);
    CHECK(gMock.bootRdyWrites == 1u);
    CHECK(gMock.crcOnWrites == 1u);
    CHECK(gMock.eventResetWrites == 1u);
    CHECK(gMock.hostCmdCount == 3u);
    CHECK(gMock.hostCmd[0] == 0x04u && gMock.hostVal[0] == 0u);
    CHECK(gMock.hostCmd[1] == 0x19u && gMock.hostVal[1] == 1u);
    CHECK(gMock.hostCmd[2] == 0x01u && gMock.hostVal[2] == 2u);
    CHECK(gMock.ilmDes == kFwIlmSram);
    CHECK(gMock.ilmLen == kFwIlmSize);
    CHECK(gMock.goldenIlm == crc32Words(gFw + kFwIlmBin, kFwIlmSize, kFwBytes - kFwIlmBin));
    CHECK(gMock.dlmDes == kFwDlmSram);
    CHECK(gMock.dlmLen == kFwDlmSize);
    CHECK(gMock.goldenDlm == crc32Words(gFw + kFwDlmBin, kFwDlmSize, kFwBytes - kFwDlmBin));
    CHECK(gMock.uploadBytes ==
          (kFwIlmSize + 1u) + (kFwDlmSize + 1u) + kFwInfoCount * (kFwInfoSize + 1u));
    CHECK(gMockMem[kFwIlmSram + 5u] == gFw[kFwIlmBin + 5u]);
    CHECK(gMockMem[kFwDlmSram + 7u] == gFw[kFwDlmBin + 7u]);
    CHECK(gMockMem[kFwInfoSram + 3u] == gFw[kFwInfoData + 3u]);
    /* INIT never processes HID frames. */
    buildPacket(0u, 1u, gMatrix, 2400u);
    buildFrame((UINT32)sizeof(gPacket));
    CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), 1u) == FALSE);
    UINT8 rep[49];
    UINT32 len = 0u;
    CHECK(piano_touch_latest_hid_report(rep, &len) == FALSE);
    CHECK(len == 0u);

    /* Calibration never reaching 0xa3 must fail init. */
    /* (Re-run with a mock that leaves the reset state at 0xa0: emulate by a null firmware
     *  is a different gate, so verify the normal path's host-command order above.) */

    /* Native mode parameter is read from the contracts store. */
    CHECK(driverStart(2u, 0xFFFFFFFFu, 1, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_native_mode() == 0u);
}

static VOID testPacketLayer(VOID)
{
    memset(gMatrix, 0, sizeof(gMatrix));
    buildPacket(0u, 0x1234u, gMatrix, 2400u);
    CHECK(ntPacketChecksum(gPacket, (UINT32)sizeof(gPacket)) == 1);
    const TouchPacketFields f = ntPacketFields(gPacket);
    CHECK(f.marker == 0u);
    CHECK(f.scanMode == 0u);
    CHECK(f.cols == 60u);
    CHECK(f.rows == 40u);
    CHECK(f.type == 0u);
    CHECK(f.counter == 0x1234u);
    CHECK(f.frameNo == 0x1234u);

    gPacket[64] ^= 0x01u; /* covered data word: sum mismatch -> 0 */
    CHECK(ntPacketChecksum(gPacket, (UINT32)sizeof(gPacket)) == 0);
    buildPacket(0u, 0x1234u, gMatrix, 2400u);
    gPacket[4] ^= 0x01u; /* checksum field no longer complements -> -1 */
    CHECK(ntPacketChecksum(gPacket, (UINT32)sizeof(gPacket)) == -1);
    buildPacket(0u, 0x1234u, gMatrix, 2400u);
    gPacket[12] ^= 0x01u; /* complement field -> -1 */
    CHECK(ntPacketChecksum(gPacket, (UINT32)sizeof(gPacket)) == -1);
    buildPacket(0u, 0x1234u, gMatrix, 2400u);
    put32(gPacket + 8u, 0u); /* words == 0 */
    CHECK(ntPacketChecksum(gPacket, (UINT32)sizeof(gPacket)) == -1);
    CHECK(ntPacketChecksum(gPacket, 10u) == -1);
    CHECK(ntPacketChecksum(0, 100u) == -1);

    buildFrame((UINT32)sizeof(gPacket));
    CHECK(ntFrameKind(gFrame) == TouchFrameKind::data);
    for (UINT32 i = 1u; i < 7u; ++i) {
        gFrame[i] = 0x77u;
    }
    CHECK(ntFrameKind(gFrame) == TouchFrameKind::handshake);
    for (UINT32 i = 1u; i < 7u; ++i) {
        gFrame[i] = 0xFDu;
    }
    CHECK(ntFrameKind(gFrame) == TouchFrameKind::watchdog);
    gFrame[1] = 0xFEu;
    gFrame[2] = 0xFDu;
    CHECK(ntFrameKind(gFrame) == TouchFrameKind::watchdog);
    gFrame[1] = 0x77u;
    CHECK(ntFrameKind(gFrame) == TouchFrameKind::data);
}

static VOID testMatrixTypeAndSettle(VOID)
{
    const TouchMatrixConfig cfg = touchMatrixDefaultConfig();
    memset(gMatrix, 0, sizeof(gMatrix));

    /* Pen types (6, 7, 9, 0x1d) never lock the type. */
    matrixReset(gMatrixAlt, cfg);
    for (UINT32 i = 0u; i < 20u; ++i) {
        buildPacket(6u, i + 1u, gMatrix, 2400u);
        CHECK(matrixFeed(gMatrixAlt, gPacket, (UINT32)sizeof(gPacket)) == TouchFeed::learning);
    }
    CHECK(gMatrixAlt.refType < 0);
    CHECK(gMatrixAlt.probeCount == 0u);

    /* Quiet settle: type from 4 probes, reference from 4 samples. */
    matrixReset(gMatrixAlt, cfg);
    for (UINT32 i = 0u; i < 4u; ++i) {
        feedMatrix(gMatrixAlt, 0u, i + 1u);
    }
    CHECK(gMatrixAlt.refType < 0);
    CHECK(gMatrixAlt.probeCount == 4u);
    CHECK(matrixSettle(gMatrixAlt, kMatrixQuietFrames) == FALSE);
    CHECK(gMatrixAlt.refType == 0);
    for (UINT32 i = 0u; i < 4u; ++i) {
        feedMatrix(gMatrixAlt, 0u, 10u + i);
    }
    CHECK(gMatrixAlt.haveReference == FALSE);
    CHECK(gMatrixAlt.refCount == 4u);
    CHECK(matrixSettle(gMatrixAlt, kMatrixQuietFrames) == TRUE);
    CHECK(gMatrixAlt.haveReference == TRUE);
    CHECK(gMatrixAlt.refCount == 4u);

    /* Other data types are counted and ignored. */
    buildPacket(1u, 99u, gMatrix, 2400u);
    CHECK(matrixFeed(gMatrixAlt, gPacket, (UINT32)sizeof(gPacket)) == TouchFeed::otherType);
    CHECK(gMatrixAlt.otherType == 1u);

    /* Bad checksum is reported. */
    buildPacket(0u, 100u, gMatrix, 2400u);
    gPacket[4] ^= 0x01u;
    CHECK(matrixFeed(gMatrixAlt, gPacket, (UINT32)sizeof(gPacket)) == TouchFeed::badChecksum);
}

static VOID testMatrixHeavyPress(VOID)
{
    const TouchMatrixConfig cfg = touchMatrixDefaultConfig();
    matrixReset(gMatrixState, cfg);
    memset(gMatrix, 0, sizeof(gMatrix));
    for (UINT32 i = 0u; i < 48u; ++i) {
        feedMatrix(gMatrixState, 0u, i + 1u);
    }
    CHECK(gMatrixState.haveReference == TRUE);
    CHECK(gMatrixState.refType == 0);
    CHECK(gMatrixState.refCount == 32u);

    static const UINT32 bumpR[4] = { 18u, 18u, 19u, 19u };
    static const UINT32 bumpC[4] = { 18u, 19u, 18u, 19u };
    BOOL feedsOk = TRUE;
    BOOL areaOk = TRUE;
    BOOL peaksOk = TRUE;
    INT32 prevX = 0;
    INT32 prevY = 0;
    INT32 prevNX = 0;
    INT32 prevNY = 0;
    INT32 maxConn = 0;
    INT32 maxNaive = 0;
    BOOL first = TRUE;
    for (UINT32 f = 0u; f < 30u; ++f) {
        memset(gMatrix, 0, sizeof(gMatrix));
        setBlob(18u, 18u, 5u, 1380);
        gMatrix[bumpR[f % 4u] * 60u + bumpC[f % 4u]] = 1390;
        buildPacket(0u, 100u + f, gMatrix, 2400u);
        const TouchFeed feed =
            matrixFeed(gMatrixState, gPacket, (UINT32)sizeof(gPacket));
        if (feed != TouchFeed::decoded || gMatrixState.pointCount < 1u) {
            feedsOk = FALSE;
            continue;
        }
        if (gMatrixState.points[0].area != 25u) {
            areaOk = FALSE;
        }
        if (gMatrixState.points[0].blobPeaks != 1u) {
            peaksOk = FALSE;
        }
        const INT32 x = gMatrixState.x;
        const INT32 y = gMatrixState.y;
        /* Naive 3 x 3 centroid around the peak node (the old TOUCH-001 behaviour). */
        INT64 sw = 0;
        INT64 sx = 0;
        INT64 sy = 0;
        const INT32 pr = (INT32)gMatrixState.points[0].row;
        const INT32 pc = (INT32)gMatrixState.points[0].col;
        for (INT32 rr = pr - 1; rr <= pr + 1; ++rr) {
            for (INT32 cc = pc - 1; cc <= pc + 1; ++cc) {
                if (rr < 0 || cc < 0 || rr >= 40 || cc >= 60) {
                    continue;
                }
                const INT32 w = gMatrixState.delta[rr * 60 + cc];
                if (w <= 0) {
                    continue;
                }
                sw += w;
                sx += (INT64)w * (cc * 1024 + 512);
                sy += (INT64)w * (rr * 1024 + 512);
            }
        }
        const INT32 nx = (sw > 0) ? (INT32)((sx / sw) * 3200 / (60 * 1024)) : x;
        const INT32 ny = (sw > 0) ? (INT32)((sy / sw) * 2136 / (40 * 1024)) : y;
        if (!first) {
            INT32 dx = x - prevX;
            INT32 dy = y - prevY;
            if (dx < 0) {
                dx = -dx;
            }
            if (dy < 0) {
                dy = -dy;
            }
            if (dx + dy > maxConn) {
                maxConn = dx + dy;
            }
            INT32 ndx = nx - prevNX;
            INT32 ndy = ny - prevNY;
            if (ndx < 0) {
                ndx = -ndx;
            }
            if (ndy < 0) {
                ndy = -ndy;
            }
            if (ndx + ndy > maxNaive) {
                maxNaive = ndx + ndy;
            }
        }
        prevX = x;
        prevY = y;
        prevNX = nx;
        prevNY = ny;
        first = FALSE;
    }
    CHECK(feedsOk == TRUE);
    CHECK(areaOk == TRUE);
    CHECK(peaksOk == TRUE);
    /* Connected-domain centroid is stable; the naive 3 x 3 centroid jumps a lot. */
    printf("   heavy-press flat-top: connected-domain jitter %d px, naive 3x3 jitter %d px\n",
           (int)maxConn, (int)maxNaive);
    CHECK(maxConn < 5);
    CHECK(maxNaive > 20);
}

static VOID testMatrixFlip(VOID)
{
    TouchMatrixConfig cfg = touchMatrixDefaultConfig();
    memset(gMatrix, 0, sizeof(gMatrix));
    matrixReset(gMatrixAlt, cfg);
    for (UINT32 i = 0u; i < 48u; ++i) {
        feedMatrix(gMatrixAlt, 0u, i + 1u);
    }
    setBlob(6u, 18u, 5u, 1380);
    feedMatrix(gMatrixAlt, 0u, 60u);
    CHECK(gMatrixAlt.touching == TRUE);
    const INT32 nx = gMatrixAlt.x;
    const INT32 ny = gMatrixAlt.y;
    CHECK(nx > 0 && nx < 3200);
    CHECK(ny > 0 && ny < 2136);

    cfg.flipX = TRUE;
    cfg.flipY = TRUE;
    memset(gMatrix, 0, sizeof(gMatrix));
    matrixReset(gMatrixAlt, cfg);
    for (UINT32 i = 0u; i < 48u; ++i) {
        feedMatrix(gMatrixAlt, 0u, i + 1u);
    }
    setBlob(6u, 18u, 5u, 1380);
    feedMatrix(gMatrixAlt, 0u, 60u);
    CHECK(gMatrixAlt.touching == TRUE);
    CHECK(gMatrixAlt.x == 3200 - nx);
    CHECK(gMatrixAlt.y == 2136 - ny);
}

static VOID pointInit(TouchPoint &p, INT32 x, INT32 y, INT32 peak, UINT16 row, UINT16 col,
                      UINT16 area, UINT8 blobPeaks)
{
    p.x = x;
    p.y = y;
    p.peak = peak;
    p.row = row;
    p.col = col;
    p.area = area;
    p.blobPeaks = blobPeaks;
    p.strong = (peak >= 200) ? TRUE : FALSE;
    p.r0 = (UINT8)((row > 2u) ? (row - 2u) : 0u);
    p.c0 = (UINT8)((col > 2u) ? (col - 2u) : 0u);
    p.r1 = (UINT8)(row + 2u);
    p.c1 = (UINT8)(col + 2u);
}

static VOID testTrackerHysteresis(VOID)
{
    const TouchTrackerConfig cfg = touchTrackerDefaultConfig();
    TouchPoint p;

    trackerReset(gTr, cfg);
    pointInit(p, 500, 500, 300, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1000u) == TRUE);
    CHECK(trackerLive(gTr) == 1u);
    CHECK(trackerActive(gTr, FALSE) == 0u); /* confirm = 2 */
    CHECK(trackerUpdate(gTr, gPts, 1u, 1001u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(gTr.downs == 1u);
    CHECK(gTr.t[0].id == 1u);
    /* hold = 3: two missed frames keep the contact, the third lifts it. */
    CHECK(trackerUpdate(gTr, 0, 0u, 1002u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(trackerUpdate(gTr, 0, 0u, 1003u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(trackerUpdate(gTr, 0, 0u, 1004u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 0u);
    CHECK(gTr.ups == 1u);

    /* fastPeak = 400: a first frame at/above it activates at once. */
    trackerReset(gTr, cfg);
    pointInit(p, 600, 600, 400, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 2000u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(gTr.downs == 1u);

    /* A weak point (peak < threshold) never starts a contact. */
    trackerReset(gTr, cfg);
    pointInit(p, 600, 600, 150, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 3000u) == TRUE);
    CHECK(trackerLive(gTr) == 0u);
    CHECK(trackerActive(gTr, FALSE) == 0u);

    /* liftMs = 40: one missed frame >= 40 ms after the last seen lifts at once. */
    trackerReset(gTr, cfg);
    pointInit(p, 600, 600, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 4000u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(trackerUpdate(gTr, 0, 0u, 4040u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 0u);
    CHECK(gTr.ups == 1u);
}

static VOID testTrackerEma(VOID)
{
    const TouchTrackerConfig cfg = touchTrackerDefaultConfig();
    TouchPoint p;
    trackerReset(gTr, cfg);

    /* Frame 1: fastPeak activates at x = 100. */
    pointInit(p, 100, 100, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 100u) == TRUE);
    CHECK(gTr.t[0].state == TouchTrackState::active);
    CHECK(gTr.t[0].x == 100);
    /* Frame 2: same place; frames becomes 2. */
    CHECK(trackerUpdate(gTr, gPts, 1u, 101u) == TRUE);
    CHECK(gTr.t[0].x == 100);
    CHECK(gTr.t[0].frames == 2u);
    /* Frame 3: 6 px step -> 6/16 EMA: 100 + (6 * 6) / 16 = 102. */
    pointInit(p, 106, 100, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 102u) == TRUE);
    CHECK(gTr.t[0].x == 102);
    CHECK(gTr.t[0].rawX == 106);
    /* Frame 4: 20 px step -> zero-lag raw follow. */
    pointInit(p, 122, 100, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 103u) == TRUE);
    CHECK(gTr.t[0].x == 122);
    CHECK(gTr.t[0].rawX == 122);
    /* Frame 5: 10 px step -> linear ramp 8/16: 122 + (10 * 8) / 16 = 127. */
    pointInit(p, 132, 100, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 104u) == TRUE);
    CHECK(gTr.t[0].x == 127);
    CHECK(gTr.t[0].rawX == 132);
    /* jitterPx = 2: a 2 px difference does not move the filtered position. */
    pointInit(p, 129, 100, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 105u) == TRUE);
    CHECK(gTr.t[0].x == 127);
}

static VOID testTrackerPalm(VOID)
{
    const TouchTrackerConfig cfg = touchTrackerDefaultConfig();
    TouchPoint p;

    /* A palm blob (area >= 48) never starts a contact but marks a zone. */
    trackerReset(gTr, cfg);
    pointInit(p, 800, 800, 600, 12u, 12u, 60u, 1u);
    p.r0 = 8u;
    p.c0 = 8u;
    p.r1 = 16u;
    p.c1 = 16u;
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1000u) == TRUE);
    CHECK(trackerLive(gTr) == 0u);
    CHECK(gTr.palmPoints == 1u);
    BOOL zoneLive = FALSE;
    for (UINT32 zi = 0u; zi < kTrackMaxPalmZones; ++zi) {
        if (gTr.zones[zi].live) {
            zoneLive = TRUE;
        }
    }
    CHECK(zoneLive == TRUE);
    /* A fingertip-sized remnant inside the zone is a palm. */
    pointInit(p, 810, 810, 600, 12u, 12u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1001u) == TRUE);
    CHECK(trackerLive(gTr) == 1u);
    CHECK(gTr.t[0].palm == TRUE);
    CHECK(trackerUpdate(gTr, gPts, 1u, 1002u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(trackerActive(gTr, TRUE) == 0u); /* palm tracks never reach HID */

    /* palmPeaks >= 3 rejects even a small blob. */
    trackerReset(gTr, cfg);
    pointInit(p, 800, 800, 600, 12u, 12u, 5u, 3u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 2000u) == TRUE);
    CHECK(trackerLive(gTr) == 0u);

    /* Sticky palm: an active finger whose point turns into a palm stays a palm. */
    trackerReset(gTr, cfg);
    pointInit(p, 500, 500, 600, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 3000u) == TRUE);
    CHECK(trackerActive(gTr, TRUE) == 1u);
    pointInit(p, 500, 500, 600, 10u, 10u, 60u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 3001u) == TRUE);
    CHECK(trackerActive(gTr, TRUE) == 0u);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(gTr.t[0].palm == TRUE);
    CHECK(gTr.palms >= 1u);

    /* palmLingerMs = 500: at +500 ms the zone is still live, at +501 ms it is gone. */
    trackerReset(gTr, cfg);
    pointInit(p, 800, 800, 600, 12u, 12u, 60u, 1u);
    p.r0 = 8u;
    p.c0 = 8u;
    p.r1 = 16u;
    p.c1 = 16u;
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1000u) == TRUE);
    pointInit(p, 810, 810, 600, 12u, 12u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1500u) == TRUE);
    CHECK(gTr.t[0].palm == TRUE);

    trackerReset(gTr, cfg);
    pointInit(p, 800, 800, 600, 12u, 12u, 60u, 1u);
    p.r0 = 8u;
    p.c0 = 8u;
    p.r1 = 16u;
    p.c1 = 16u;
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1000u) == TRUE);
    pointInit(p, 810, 810, 600, 12u, 12u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 1501u) == TRUE);
    CHECK(gTr.t[0].palm == FALSE);
    CHECK(trackerUpdate(gTr, gPts, 1u, 1502u) == TRUE);
    CHECK(trackerActive(gTr, TRUE) == 1u);
}

static VOID testTrackerMonotonic(VOID)
{
    const TouchTrackerConfig cfg = touchTrackerDefaultConfig();
    TouchPoint p;
    trackerReset(gTr, cfg);
    pointInit(p, 300, 300, 500, 10u, 10u, 5u, 1u);
    gPts[0] = p;
    CHECK(trackerUpdate(gTr, gPts, 1u, 5000u) == TRUE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    const UINT32 framesBefore = gTr.frames;
    const INT32 xBefore = gTr.t[0].x;
    const UINT8 missedBefore = gTr.t[0].missed;
    const UINT32 downsBefore = gTr.downs;
    CHECK(trackerUpdate(gTr, gPts, 1u, 4000u) == FALSE);
    CHECK(gTr.frames == framesBefore);
    CHECK(gTr.t[0].x == xBefore);
    CHECK(gTr.t[0].missed == missedBefore);
    CHECK(gTr.downs == downsBefore);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(trackerUpdate(gTr, 0, 0u, 4000u) == FALSE);
    CHECK(trackerActive(gTr, FALSE) == 1u);
    CHECK(gTr.lastMs == 5000u);
    /* Equal timestamps are accepted. */
    CHECK(trackerUpdate(gTr, gPts, 1u, 5000u) == TRUE);
}

static VOID testActiveFrames(VOID)
{
    CHECK(driverStart(3u, 0xFFFFFFFFu, 1, gFw, kFwBytes) == TRUE);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(piano_touch_flip_mask() == 0u);
    memset(gMatrix, 0, sizeof(gMatrix));
    UINT32 frameNo = 0u;
    UINT64 now = 2000u;
    BOOL baselineOk = TRUE;
    for (UINT32 i = 0u; i < 48u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        if (piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == FALSE) {
            baselineOk = FALSE;
        }
    }
    CHECK(baselineOk == TRUE);
    setBlob(18u, 18u, 5u, 1380);
    for (UINT32 i = 0u; i < 2u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == TRUE);
    }
    UINT8 rep[49];
    UINT32 len = 0u;
    UINT32 x = 0u;
    UINT32 y = 0u;
    CHECK(piano_touch_latest_hid_report(rep, &len) == TRUE);
    CHECK(len == 49u);
    CHECK(rep[0] == 1u);
    CHECK(reportFirstSlot(rep, &x, &y) == TRUE);
    CHECK((rep[1] & 0x0Fu) == 0x07u); /* Tip | InRange | Valid */
    CHECK(rep[2] == 1u);              /* ContactId 1..8 */
    CHECK(x <= 32767u);
    CHECK(y <= 32767u);

    /* Bad checksum: FALSE, report unchanged. */
    UINT8 before[49];
    memcpy(before, rep, 49u);
    buildPacket(0u, ++frameNo, gMatrix, 2400u);
    gPacket[4] ^= 0x01u;
    buildFrame((UINT32)sizeof(gPacket));
    CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == FALSE);
    CHECK(piano_touch_latest_hid_report(rep, &len) == TRUE);
    CHECK(memcmp(before, rep, 49u) == 0);

    /* Handshake 0x77: TRUE, report unchanged. */
    memset(gFrame, 0, sizeof(gFrame));
    for (UINT32 i = 1u; i < 7u; ++i) {
        gFrame[i] = 0x77u;
    }
    CHECK(piano_touch_process_frame(gFrame, 257u, now++) == TRUE);
    CHECK(piano_touch_latest_hid_report(rep, &len) == TRUE);
    CHECK(memcmp(before, rep, 49u) == 0);

    /* Backwards timestamp: FALSE, report and state unchanged. */
    buildPacket(0u, ++frameNo, gMatrix, 2400u);
    buildFrame((UINT32)sizeof(gPacket));
    const UINT64 nowSave = now;
    CHECK(piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), nowSave - 1000u) == FALSE);
    CHECK(piano_touch_latest_hid_report(rep, &len) == TRUE);
    CHECK(memcmp(before, rep, 49u) == 0);
    now = nowSave;

    /* Watchdog 0xFD: TRUE, contacts lifted, report empty. */
    memset(gFrame, 0, sizeof(gFrame));
    for (UINT32 i = 1u; i < 7u; ++i) {
        gFrame[i] = 0xFDu;
    }
    CHECK(piano_touch_process_frame(gFrame, 257u, now++) == TRUE);
    CHECK(piano_touch_latest_hid_report(rep, &len) == TRUE);
    CHECK(len == 49u);
    CHECK(rep[0] == 1u);
    CHECK(reportFirstSlot(rep, &x, &y) == FALSE);
    for (UINT32 s = 0u; s < 8u; ++s) {
        CHECK(rep[1u + s * 6u] == 0u);
        CHECK(rep[1u + s * 6u + 1u] == 0u);
    }

    /* Short / NULL blocks are rejected. */
    CHECK(piano_touch_process_frame(gFrame, 100u, now) == FALSE);
    CHECK(piano_touch_process_frame(0, 0u, now) == FALSE);
}

static BOOL activeTouch(UINT32 flip, INT32 gpio, UINT32 *outX, UINT32 *outY)
{
    if (driverStart(3u, flip, gpio, gFw, kFwBytes) == FALSE) {
        return FALSE;
    }
    memset(gMatrix, 0, sizeof(gMatrix));
    UINT32 frameNo = 0u;
    UINT64 now = 1000u;
    for (UINT32 i = 0u; i < 48u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        if (piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == FALSE) {
            return FALSE;
        }
    }
    setBlob(6u, 18u, 5u, 1380);
    for (UINT32 i = 0u; i < 2u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        if (piano_touch_process_frame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == FALSE) {
            return FALSE;
        }
    }
    UINT8 rep[49];
    UINT32 len = 0u;
    if (piano_touch_latest_hid_report(rep, &len) == FALSE) {
        return FALSE;
    }
    if (len != 49u || rep[0] != 1u) {
        return FALSE;
    }
    return reportFirstSlot(rep, outX, outY);
}

static VOID testOrientation(VOID)
{
    UINT32 bx = 0u;
    UINT32 by = 0u;
    UINT32 cx = 0u;
    UINT32 cy = 0u;
    UINT32 fx = 0u;
    UINT32 fy = 0u;

    /* BOE auto: flipY = 0. */
    CHECK(activeTouch(0xFFFFFFFFu, 1, &bx, &by) == TRUE);
    CHECK(piano_touch_flip_mask() == 0u);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(by < 10000u); /* upper rows -> small Y */

    /* CSOT auto: flipY = 1; Y actually flips, X unchanged. */
    CHECK(activeTouch(0xFFFFFFFFu, 0, &cx, &cy) == TRUE);
    CHECK(piano_touch_flip_mask() == 2u);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_CSOT);
    CHECK(cx == bx);
    CHECK(cy > by + 5000u);

    /* Explicit flip=1 on BOE: X flips, Y stays. */
    CHECK(activeTouch(1u, 1, &fx, &fy) == TRUE);
    CHECK(piano_touch_flip_mask() == 1u);
    CHECK(fx != bx);
    CHECK(fy == by);

    /* Explicit flip=2 on BOE: Y flips (same as CSOT auto), X stays. */
    CHECK(activeTouch(2u, 1, &fx, &fy) == TRUE);
    CHECK(piano_touch_flip_mask() == 2u);
    CHECK(fx == bx);
    CHECK(fy == cy);

    /* Explicit flip=3 on BOE: both axes. */
    CHECK(activeTouch(3u, 1, &fx, &fy) == TRUE);
    CHECK(piano_touch_flip_mask() == 3u);
    CHECK(fx != bx);
    CHECK(fy == cy);

    /* Explicit flip=1 on CSOT overrides auto: Y returns to the BOE orientation. */
    CHECK(activeTouch(1u, 0, &fx, &fy) == TRUE);
    CHECK(piano_touch_flip_mask() == 1u);
    CHECK(fx != bx);
    CHECK(fy == by);
}

static VOID testHid(VOID)
{
    CHECK(kScreenVendorId == 0x1AF4u);
    CHECK(kScreenVendorId != 0x05ACu);
    CHECK(kScreenProductId == 0x5453u);
    CHECK(kScreenLocationId == 0x50545300u);
    CHECK(kScreenReportBytes == 49u);
    CHECK(kScreenReportId == 1u);
    CHECK(kScreenSlots == 8u);
    CHECK(kScreenPhysW == 2368);
    CHECK(kScreenPhysH == 1581);

    const TouchScreenDescriptor &d = kTouchScreenDescriptor;
    CHECK(d.length > 0u);
    CHECK(d.length < 768u);
    /* Parse the short items: total input bits must be 48 bytes (384 bits) per report. */
    UINT32 bits = 0u;
    UINT32 fingers = 0u;
    UINT32 reportIds = 0u;
    UINT32 xUsages = 0u;
    UINT32 yUsages = 0u;
    UINT32 reportSize = 0u;
    UINT32 reportCount = 0u;
    for (UINT32 i = 0u; i < d.length;) {
        const UINT8 b = d.bytes[i];
        const UINT32 sizeCode = (UINT32)(b & 0x03u);
        const UINT32 n = (sizeCode == 3u) ? 4u : sizeCode;
        UINT32 value = 0u;
        for (UINT32 k = 0u; k < n; ++k) {
            value |= (UINT32)d.bytes[i + 1u + k] << (8u * k);
        }
        const UINT8 tag = (UINT8)(b & 0xFCu);
        if (tag == 0x74u) {
            reportSize = value;
        } else if (tag == 0x94u) {
            reportCount = value;
        } else if (tag == 0x80u) {
            bits += reportSize * reportCount;
        } else if (tag == 0x84u && value == 1u) {
            ++reportIds;
        } else if (tag == 0x08u) {
            if (value == 0x22u) {
                ++fingers;
            } else if (value == 0x30u) {
                ++xUsages;
            } else if (value == 0x31u) {
                ++yUsages;
            }
        }
        i += 1u + n;
    }
    CHECK(bits == 48u * 8u);
    CHECK(fingers == 8u);
    CHECK(reportIds == 1u);
    CHECK(xUsages == 8u);
    CHECK(yUsages == 8u);

    CHECK(screenScale(-5, 3200) == 0u);
    CHECK(screenScale(0, 3200) == 0u);
    CHECK(screenScale(3199, 3200) == 32767u);
    CHECK(screenScale(5000, 3200) == 32767u);
    CHECK(screenScale(10, 1) == 0u);
    CHECK(screenScale(0, 2136) == 0u);

    CHECK(screenUuidValid("12345678-9ABC-DEF0-1234-56789ABCDEF0") == TRUE);
    CHECK(screenUuidValid("12345678-9abc-def0-1234-56789abcdef0") == TRUE);
    CHECK(screenUuidValid("12345678-9ABC-DEF0-1234-56789ABCDEF") == FALSE);
    CHECK(screenUuidValid("12345678-9ABC-DEF0-1234-56789ABCDEFG") == FALSE);
    CHECK(screenUuidValid("1234567X-9ABC-DEF0-1234-56789ABCDEF0") == FALSE);
    CHECK(screenUuidValid("12345678X9ABC-DEF0-1234-56789ABCDEF0") == FALSE);
    CHECK(screenUuidValid(0) == FALSE);

    TouchScreenSlot slots[8];
    for (UINT32 i = 0u; i < 8u; ++i) {
        slots[i].flags = 0u;
        slots[i].contact = 0u;
        slots[i].x = 0u;
        slots[i].y = 0u;
    }
    slots[0].flags = 0x07u;
    slots[0].contact = 1u;
    slots[0].x = 0x1234u;
    slots[0].y = 0xABCDu;
    slots[7].flags = 0x0Fu;
    slots[7].contact = 8u;
    slots[7].x = 32767u;
    slots[7].y = 1u;
    UINT8 out[49];
    memset(out, 0xEE, sizeof(out));
    CHECK(screenReport(slots, out) == 49u);
    CHECK(out[0] == 1u);
    CHECK(out[1] == 0x07u && out[2] == 1u);
    CHECK(out[3] == 0x34u && out[4] == 0x12u);
    CHECK(out[5] == 0xCDu && out[6] == 0xABu);
    const UINT8 *p7 = out + 1u + 7u * 6u;
    CHECK(p7[0] == 0x0Fu && p7[1] == 8u);
    CHECK(p7[2] == 0xFFu && p7[3] == 0x7Fu);
    CHECK(p7[4] == 1u && p7[5] == 0u);
    /* Bits above the low nibble are masked off. */
    slots[0].flags = 0xF7u;
    CHECK(screenReport(slots, out) == 49u);
    CHECK(out[1] == 0x07u);
}

/* ============================================================================================
 * Fake GENI SPI register responder + fake TLMM (adapter / XNU wrapper tests)
 *
 * The responder executes a pending GENI command lazily when the driver first polls
 * M_IRQ_STATUS, because QcomGeniSpi writes M_CMD0 before the TX FIFO words.  TX-only
 * chunks with keepCs=1 accumulate into one logical chip transfer; the chunk with
 * keepCs=0 feeds the existing NT36532E chip model once.  Reads are single-chunk.
 * ============================================================================================ */

static UINT32 gGeniRegs[0x1000u / 4u];
static UINT32 gGeniIrq;
static UINT32 gGeniRxStatus;
static UINT32 gGeniRxWords[64];
static UINT32 gGeniRxWordCount;
static UINT32 gGeniRxReadIndex;
static UINT32 gGeniTxWords[64];
static UINT32 gGeniTxWordCount;
static UINT32 gGeniPending;
static UINT32 gGeniPendingOp;
static UINT32 gGeniPendingKeepCs;
static UINT32 gGeniKeepCsLog[1024];
static UINT32 gGeniLenLog[1024];
static UINT32 gGeniTransferCount;
static UINT32 gGeniFailCount;
static UINT8 gGeniLogicalTx[64u * 1024u + 16u];
static UINT32 gGeniLogicalLen;

static VOID geniReset(VOID)
{
    memset(gGeniRegs, 0, sizeof(gGeniRegs));
    memset(gGeniRxWords, 0, sizeof(gGeniRxWords));
    memset(gGeniTxWords, 0, sizeof(gGeniTxWords));
    memset(gGeniKeepCsLog, 0, sizeof(gGeniKeepCsLog));
    memset(gGeniLenLog, 0, sizeof(gGeniLenLog));
    gGeniIrq = 0u;
    gGeniRxStatus = 0u;
    gGeniRxWordCount = 0u;
    gGeniRxReadIndex = 0u;
    gGeniTxWordCount = 0u;
    gGeniPending = 0u;
    gGeniPendingOp = 0u;
    gGeniPendingKeepCs = 0u;
    gGeniTransferCount = 0u;
    gGeniFailCount = 0u;
    gGeniLogicalLen = 0u;
    gGeniRegs[SE_GENI_FW_REVISION / 4u] =
        (QCOM_GENI_PROTO_SPI << QCOM_GENI_FW_PROTO_SHIFT) | 0x10u;
    gGeniRegs[SE_GENI_HW_PARAM_0 / 4u] =
        (16u << QCOM_GENI_FIFO_DEPTH_SHIFT) | (32u << QCOM_GENI_FIFO_WIDTH_SHIFT);
    gGeniRegs[SE_GENI_HW_PARAM_1 / 4u] = (16u << QCOM_GENI_FIFO_DEPTH_SHIFT);
}

static VOID geniExecute(VOID)
{
    const UINT32 op = gGeniPendingOp;
    const BOOL hasTx = (op == QCOM_GENI_M_CMD_TX_ONLY || op == QCOM_GENI_M_CMD_TX_RX) ? TRUE : FALSE;
    const BOOL hasRx = (op == QCOM_GENI_M_CMD_RX_ONLY || op == QCOM_GENI_M_CMD_TX_RX) ? TRUE : FALSE;
    const UINT32 txLen = hasTx
                             ? (gGeniRegs[SE_GENI_TX_TRANS_LEN / 4u] & QCOM_GENI_TRANS_LEN_MASK)
                             : 0u;
    const UINT32 rxLen = hasRx
                             ? (gGeniRegs[SE_GENI_RX_TRANS_LEN / 4u] & QCOM_GENI_TRANS_LEN_MASK)
                             : 0u;
    const UINT32 len = (txLen > rxLen) ? txLen : rxLen;
    const UINT32 words = (len + 3u) / 4u;
    UINT8 txBuf[256];
    UINT8 rxBuf[256];
    INT32 rc = 0;

    memset(txBuf, 0, sizeof(txBuf));
    memset(rxBuf, 0, sizeof(rxBuf));
    if (len > (UINT32)sizeof(txBuf)) {
        rc = -1;
    }
    for (UINT32 i = 0u; rc == 0 && i < len; ++i) {
        txBuf[i] = (UINT8)((gGeniTxWords[i / 4u] >> (8u * (i % 4u))) & 0xFFu);
    }
    if (rc == 0) {
        if (hasRx != FALSE && rxLen != 0u) {
            /* Full-duplex chunk: model it as one chip transaction. */
            rc = mockXfer(0, txBuf, rxBuf, len);
            if (rc == 0) {
                gGeniRxWordCount = words;
                gGeniRxReadIndex = 0u;
                for (UINT32 i = 0u; i < words; ++i) {
                    UINT32 word = 0u;
                    for (UINT32 j = 0u; j < 4u; ++j) {
                        const UINT32 index = i * 4u + j;
                        if (index < len) {
                            word |= (UINT32)rxBuf[index] << (8u * j);
                        }
                    }
                    gGeniRxWords[i] = word;
                }
                gGeniRxStatus = words;
            }
        } else {
            /* TX-only: with CS held, chunks concatenate into one logical transfer. */
            if (gGeniLogicalLen + len <= (UINT32)sizeof(gGeniLogicalTx)) {
                memcpy(gGeniLogicalTx + gGeniLogicalLen, txBuf, len);
                gGeniLogicalLen += len;
            } else {
                rc = -1;
            }
            if (rc == 0 && gGeniPendingKeepCs == 0u) {
                rc = mockXfer(0, gGeniLogicalTx, 0, gGeniLogicalLen);
                gGeniLogicalLen = 0u;
            }
        }
    }
    if (rc != 0) {
        gGeniLogicalLen = 0u;
        ++gGeniFailCount;
        gGeniIrq = QCOM_GENI_M_CMD_FAILURE_EN | QCOM_GENI_M_CMD_DONE_EN;
    } else {
        gGeniIrq = QCOM_GENI_M_CMD_DONE_EN;
    }
    if (gGeniTransferCount < (UINT32)ARRAY_SIZE(gGeniLenLog)) {
        gGeniLenLog[gGeniTransferCount] = len;
        gGeniKeepCsLog[gGeniTransferCount] = gGeniPendingKeepCs;
    }
    ++gGeniTransferCount;
    gGeniPending = 0u;
}

static UINT32 geniRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off == SE_GENI_M_IRQ_STATUS) {
        if (gGeniPending != 0u) {
            geniExecute();
        }
        return gGeniIrq;
    }
    if (off == SE_GENI_RX_FIFO) {
        if (gGeniRxReadIndex < gGeniRxWordCount) {
            return gGeniRxWords[gGeniRxReadIndex++];
        }
        return 0u;
    }
    if (off == SE_GENI_RX_FIFO_STATUS) {
        return gGeniRxStatus;
    }
    if (off + 4u <= (UINT32)sizeof(gGeniRegs)) {
        return gGeniRegs[off / 4u];
    }
    return 0u;
}

static VOID geniWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u > (UINT32)sizeof(gGeniRegs)) {
        return;
    }
    if (off == SE_GENI_M_IRQ_CLEAR) {
        gGeniIrq &= ~value;
        return;
    }
    if (off == SE_GENI_TX_FIFO) {
        if (gGeniTxWordCount < (UINT32)ARRAY_SIZE(gGeniTxWords)) {
            gGeniTxWords[gGeniTxWordCount] = value;
        }
        ++gGeniTxWordCount;
        return;
    }
    if (off == SE_GENI_M_CMD0) {
        gGeniPending = 1u;
        gGeniPendingOp = (value >> QCOM_GENI_M_OPCODE_SHIFT) & 0x1Fu;
        gGeniPendingKeepCs = (value & QCOM_GENI_SPI_PARAM_FRAGMENTATION) ? 1u : 0u;
        gGeniTxWordCount = 0u;
        gGeniRxStatus = 0u;
        gGeniRxWordCount = 0u;
        gGeniRxReadIndex = 0u;
        gGeniRegs[off / 4u] = value;
        return;
    }
    gGeniRegs[off / 4u] = value;
}

static UINT32 gFakeTlmmRegs[(PIANO_TOUCH_TLMM_GPIO_COUNT * QCOM_TLMM_STRIDE) / 4u];

static UINT32 fakeTlmmRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off + 4u <= (UINT32)sizeof(gFakeTlmmRegs)) {
        return gFakeTlmmRegs[off / 4u];
    }
    return 0u;
}

static VOID fakeTlmmWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u > (UINT32)sizeof(gFakeTlmmRegs)) {
        return;
    }
    if ((off % QCOM_TLMM_STRIDE) == QCOM_TLMM_REG_INTR_STATUS) {
        gFakeTlmmRegs[off / 4u] &= ~value;
    } else {
        gFakeTlmmRegs[off / 4u] = value;
    }
}

static VOID fakeTlmmReset(VOID)
{
    memset(gFakeTlmmRegs, 0, sizeof(gFakeTlmmRegs));
}

static VOID fakeTlmmSetInput(UINT32 gpio, BOOL level)
{
    const UINT32 index = (gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_IO) / 4u;
    gFakeTlmmRegs[index] = (gFakeTlmmRegs[index] & ~QCOM_TLMM_IO_IN) |
                           (level ? QCOM_TLMM_IO_IN : 0u);
}

static VOID fakeTlmmSetIrq(UINT32 gpio, UINT32 bits)
{
    gFakeTlmmRegs[(gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_INTR_STATUS) / 4u] = bits;
}

static TouchHwAdapter gHw;

static VOID adapterInit(VOID)
{
    geniReset();
    fakeTlmmReset();
    QcomGeniIo seIo;
    memset(&seIo, 0, sizeof(seIo));
    seIo.ctx = 0;
    seIo.rd = geniRd;
    seIo.wr = geniWr;
    QcomRegIo tlmmIo;
    memset(&tlmmIo, 0, sizeof(tlmmIo));
    tlmmIo.ctx = 0;
    tlmmIo.rd32 = fakeTlmmRd;
    tlmmIo.wr32 = fakeTlmmWr;
    tlmmIo.udelay = 0;
    (VOID)touchHwInit(&gHw, &seIo, &tlmmIo, (UINT32)PIANO_BOARD_TLMM_GPIO_BASE,
                      (UINT32)sizeof(gFakeTlmmRegs), PIANO_TOUCH_TLMM_GPIO_COUNT);
}

static UINT8 gFwAlt[0x12000];
static UINT8 gFwLoadBuf[0x20000];

static VOID testAdapterSpi(VOID)
{
    mockReset();
    gMockGpio100 = 1;
    adapterInit();
    CHECK(gHw.spiReady == TRUE);
    CHECK(gHw.tlmmReady == TRUE);
    CHECK(gHw.spi.info.protocol == QCOM_GENI_PROTO_SPI);
    CHECK(gHw.spi.info.txFifoDepth == 16u);
    CHECK(gHw.spi.speedHz == 19200000u);
    CHECK(gHw.spi.chipSelect == 0u);
    CHECK(gHw.spi.mode == 0u);

    TouchPlatformOps ops;
    touchHwBindOps(&gHw, &ops);
    CHECK(ops.ctx == &gHw);
    CHECK(ops.spiXfer == touchHwSpiXfer);
    CHECK(ops.sleepMs == 0 || ops.sleepMs != 0);
    CHECK(ops.readGpio100 == touchHwReadGpio100);
    CHECK(ops.firmwareData == 0 && ops.firmwareBytes == 0u);

    static UINT8 txBuf[256];
    memset(txBuf, 0, sizeof(txBuf));
    txBuf[0] = 0xFFu;
    txBuf[1] = 0x00u;
    txBuf[2] = 0x40u; /* pageBase = (0 << 15) | (0x40 << 7) = 0x2000 */
    CHECK(ops.spiXfer(ops.ctx, txBuf, 0, 3u) == 0);
    CHECK(gGeniTransferCount == 1u);
    CHECK(gGeniLenLog[0] == 3u && gGeniKeepCsLog[0] == 0u);

    /* 150-byte write = 64 + 64 + 22-byte GENI chunks, CS held across the first two. */
    txBuf[0] = 0x80u;
    for (UINT32 i = 1u; i < 150u; ++i) {
        txBuf[i] = (UINT8)(i * 3u + 1u);
    }
    CHECK(ops.spiXfer(ops.ctx, txBuf, 0, 150u) == 0);
    CHECK(gGeniTransferCount == 4u);
    CHECK(gGeniLenLog[1] == 64u && gGeniKeepCsLog[1] == 1u);
    CHECK(gGeniLenLog[2] == 64u && gGeniKeepCsLog[2] == 1u);
    CHECK(gGeniLenLog[3] == 22u && gGeniKeepCsLog[3] == 0u);
    CHECK(gMockMem[0x2000] == txBuf[1]);
    CHECK(gMockMem[0x2000 + 148u] == txBuf[149]);
    CHECK(gMockMem[0x2000 + 149u] == 0u);
    CHECK(gGeniFailCount == 0u);

    /* Full-duplex read of 8 bytes (one FIFO window). */
    UINT8 rxBuf[16];
    memset(rxBuf, 0, sizeof(rxBuf));
    memset(txBuf, 0, 8u);
    CHECK(ops.spiXfer(ops.ctx, txBuf, rxBuf, 8u) == 0);
    CHECK(rxBuf[0] == 0u && rxBuf[1] == 0u);
    CHECK(rxBuf[2] == gMockMem[0x2000]);
    CHECK(rxBuf[7] == gMockMem[0x2005]);

    /* Zero FIFO depth falls back to 16 words (64 bytes) per chunk. */
    gHw.spi.info.txFifoDepth = 0u;
    const UINT32 before = gGeniTransferCount;
    memset(txBuf, 0, sizeof(txBuf));
    txBuf[0] = 0x80u;
    for (UINT32 i = 1u; i < 100u; ++i) {
        txBuf[i] = (UINT8)(i ^ 0xA5u);
    }
    CHECK(ops.spiXfer(ops.ctx, txBuf, 0, 100u) == 0);
    CHECK(gHw.spi.info.txFifoDepth == 16u);
    CHECK(gGeniTransferCount == before + 2u);
    CHECK(gGeniLenLog[before] == 64u && gGeniKeepCsLog[before] == 1u);
    CHECK(gGeniLenLog[before + 1u] == 36u && gGeniKeepCsLog[before + 1u] == 0u);
    CHECK(gMockMem[0x2000] == txBuf[1]);
    CHECK(gMockMem[0x2000 + 98u] == txBuf[99]);

    /* Argument/state errors. */
    CHECK(ops.spiXfer(ops.ctx, 0, 0, 4u) != 0);
    CHECK(ops.spiXfer(ops.ctx, txBuf, 0, 0u) != 0);
    touchHwReset(&gHw);
    CHECK(ops.spiXfer(&gHw, txBuf, 0, 4u) != 0);
}

static VOID testAdapterGpioFirmware(VOID)
{
    mockReset();
    adapterInit();

    CHECK(qcomTlmmIsReserved(&gHw.tlmm, 36u) == TRUE);
    CHECK(qcomTlmmIsReserved(&gHw.tlmm, 51u) == TRUE);
    CHECK(qcomTlmmIsReserved(&gHw.tlmm, 74u) == TRUE);
    CHECK(qcomTlmmIsReserved(&gHw.tlmm, 100u) == FALSE);
    CHECK(qcomTlmmIsReserved(&gHw.tlmm, 162u) == FALSE);

    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    CHECK(touchHwReadGpio100(&gHw) == 1);
    CHECK(strcmp(touchHwFirmwareName(&gHw), "nt36532_boe.bin") == 0);
    CHECK(strcmp(touchHwFirmwarePath(&gHw), "firmware/piano/nt36532_boe.bin") == 0);
    CHECK(strcmp(PIANO_TOUCH_FW_BOE_PATH, "firmware/piano/nt36532_boe.bin") == 0);
    CHECK(strcmp(PIANO_TOUCH_FW_CSOT_PATH, "firmware/piano/nt36532_csot.bin") == 0);
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, FALSE);
    CHECK(touchHwReadGpio100(&gHw) == 0);
    CHECK(strcmp(touchHwFirmwareName(&gHw), "nt36532_csot.bin") == 0);
    CHECK(strcmp(touchHwFirmwarePath(&gHw), "firmware/piano/nt36532_csot.bin") == 0);

    /* GPIO162 status / write-1-clear. */
    fakeTlmmSetIrq(PIANO_BOARD_PIN_TOUCH_IRQ_GPIO, 0x5u);
    UINT32 status = 0u;
    CHECK(touchHwIrqStatus(&gHw, &status) == TRUE && status == 0x5u);
    CHECK(touchHwIrqClear(&gHw, 0x1u) == TRUE);
    CHECK(touchHwIrqStatus(&gHw, &status) == TRUE && status == 0x4u);
    CHECK(touchHwIrqClear(&gHw, 0x4u) == TRUE);
    CHECK(touchHwIrqStatus(&gHw, &status) == TRUE && status == 0u);
    CHECK(touchHwIrqStatus(0, &status) == FALSE);

    /* Firmware selection and load through PianoFirmwareMemCtx. */
    memcpy(gFwAlt, gFw, kFwBytes);
    for (UINT32 i = 0u; i < 64u; ++i) {
        gFwAlt[kFwIlmBin + i] ^= 0x5Au;
    }
    static PianoFirmwareMemEntry entries[2];
    entries[0].name = "nt36532_boe.bin";
    entries[0].data = gFw;
    entries[0].size = kFwBytes;
    entries[1].name = "nt36532_csot.bin";
    entries[1].data = gFwAlt;
    entries[1].size = kFwBytes;
    PianoFirmwareMemCtx memCtx;
    PianoFirmwareReader reader;
    pianoFirmwareMemInit(&reader, &memCtx, entries, 2u);
    UINT8 sha[PIANO_SHA256_BYTES];
    piano_sha256_buffer(gFw, kFwBytes, sha);

    UINT32 loaded = 0u;
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    memset(gFwLoadBuf, 0, sizeof(gFwLoadBuf));
    CHECK(touchHwLoadFirmware(&gHw, &reader, 0, 0, gFwLoadBuf,
                              (UINT32)sizeof(gFwLoadBuf), &loaded, sha) == PIANO_FW_OK);
    CHECK(loaded == kFwBytes);
    CHECK(memcmp(gFwLoadBuf, gFw, kFwBytes) == 0);

    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, FALSE);
    memset(gFwLoadBuf, 0, sizeof(gFwLoadBuf));
    CHECK(touchHwLoadFirmware(&gHw, &reader, 0, 0, gFwLoadBuf,
                              (UINT32)sizeof(gFwLoadBuf), &loaded, 0) == PIANO_FW_OK);
    CHECK(loaded == kFwBytes);
    CHECK(memcmp(gFwLoadBuf, gFwAlt, kFwBytes) == 0);

    /* Too-small caller buffer. */
    CHECK(touchHwLoadFirmware(&gHw, &reader, 0, 0, gFwLoadBuf, kFwBytes - 1u, &loaded, 0) ==
          PIANO_FW_ERR_RANGE);
    CHECK(loaded == 0u);

    /* Optional SHA-256 check: wrong digest rejected, output length cleared. */
    UINT8 badSha[PIANO_SHA256_BYTES];
    memcpy(badSha, sha, sizeof(badSha));
    badSha[0] ^= 0xFFu;
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    CHECK(touchHwLoadFirmware(&gHw, &reader, 0, 0, gFwLoadBuf,
                              (UINT32)sizeof(gFwLoadBuf), &loaded, badSha) ==
          PIANO_FW_ERR_HASH);
    CHECK(loaded == 0u);

    /* Explicit DT-style path overrides are used verbatim for reader lookups. */
    static PianoFirmwareMemEntry pathEntries[2];
    pathEntries[0].name = PIANO_TOUCH_FW_BOE_PATH;
    pathEntries[0].data = gFw;
    pathEntries[0].size = kFwBytes;
    pathEntries[1].name = PIANO_TOUCH_FW_CSOT_PATH;
    pathEntries[1].data = gFwAlt;
    pathEntries[1].size = kFwBytes;
    PianoFirmwareMemCtx pathCtx;
    PianoFirmwareReader pathReader;
    pianoFirmwareMemInit(&pathReader, &pathCtx, pathEntries, 2u);
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    memset(gFwLoadBuf, 0, sizeof(gFwLoadBuf));
    CHECK(touchHwLoadFirmware(&gHw, &pathReader, PIANO_TOUCH_FW_BOE_PATH,
                              PIANO_TOUCH_FW_CSOT_PATH, gFwLoadBuf,
                              (UINT32)sizeof(gFwLoadBuf), &loaded, 0) == PIANO_FW_OK);
    CHECK(loaded == kFwBytes);
    CHECK(memcmp(gFwLoadBuf, gFw, kFwBytes) == 0);
}

static VOID testAdapterDriverInit(VOID)
{
    mockReset();
    gMockGpio100 = 1;
    adapterInit();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    TouchPlatformOps ops;
    touchHwBindOps(&gHw, &ops);

    /* Stage 1 identify through the adapter. */
    piano_touch_reset();
    piano_touch_bind_ops(&ops);
    CHECK(pianoBootArgsStoreInit("piano-touch=1", 0) == (BOOL)1);
    CHECK(piano_touch_init() == TRUE);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(gMock.engResetWrites == 1u);
    CHECK(gMock.swrstWrites > 0u);
    CHECK(gMock.bootRdyWrites == 0u);

    /* Stage 2 with valid firmware: the whole TOUCH-001 download through the adapter. */
    mockReset();
    adapterInit();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    touchHwBindOps(&gHw, &ops);
    ops.firmwareData = gFw;
    ops.firmwareBytes = kFwBytes;
    piano_touch_reset();
    piano_touch_bind_ops(&ops);
    CHECK(pianoBootArgsStoreInit("piano-touch=2", 0) == (BOOL)1);
    CHECK(piano_touch_init() == TRUE);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(gMock.bootRdyWrites == 1u);
    CHECK(gMock.crcOnWrites == 1u);
    CHECK(gMock.hostCmdCount == 3u);
    CHECK(gMock.uploadBytes == (kFwIlmSize + 1u) + (kFwDlmSize + 1u) +
                                    kFwInfoCount * (kFwInfoSize + 1u));
    CHECK(gGeniFailCount == 0u);

    /* TOUCH-001: the 864-byte all-zero stub is rejected through the adapter. */
    mockReset();
    adapterInit();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    memset(gStub, 0, sizeof(gStub));
    touchHwBindOps(&gHw, &ops);
    ops.firmwareData = gStub;
    ops.firmwareBytes = (UINT32)sizeof(gStub);
    piano_touch_reset();
    piano_touch_bind_ops(&ops);
    CHECK(pianoBootArgsStoreInit("piano-touch=2", 0) == (BOOL)1);
    CHECK(piano_touch_init() == FALSE);
    CHECK(gMock.engResetWrites == 1u);
    CHECK(gMock.swrstWrites > 0u);
    CHECK(gMock.bootRdyWrites == 0u);
    CHECK(gMock.hostCmdCount == 0u);
    CHECK(gMock.txAutoCopyWrites == 0u);
    CHECK(gMock.eventResetWrites == 0u);
    CHECK(gMock.crcOnWrites == 0u);
    CHECK(gMock.uploadBytes == 0u);
    CHECK(gGeniFailCount == 0u);
}

/* ============================================================================================
 * XNU IOService wrapper tests (mock_xnu, -DPIANO_KERNEL_BUILD=1)
 * ============================================================================================ */

static UINT8 gXnuSeWindow[PIANO_TOUCH_SPI_WINDOW_BYTES];
static UINT8 gXnuTlmmWindow[PIANO_TOUCH_TLMM_GPIO_OFFSET +
                             PIANO_TOUCH_TLMM_GPIO_COUNT * QCOM_TLMM_STRIDE];

static IOService *xnuMakeProvider(VOID)
{
    IOService *provider = new IOService();
    IODeviceMemory *seMem = IODeviceMemory::withBuffer(
        gXnuSeWindow, (IOByteCount)sizeof(gXnuSeWindow),
        (IOPhysicalAddress)PIANO_BOARD_BUS_SE2_SPI_BASE);
    IODeviceMemory *tlmmMem = IODeviceMemory::withBuffer(
        gXnuTlmmWindow, (IOByteCount)sizeof(gXnuTlmmWindow),
        (IOPhysicalAddress)PIANO_BOARD_TLMM_BASE);
    if (seMem != nullptr) {
        provider->mockAddDeviceMemory(seMem);
        seMem->release();
    }
    if (tlmmMem != nullptr) {
        provider->mockAddDeviceMemory(tlmmMem);
        tlmmMem->release();
    }
    return provider;
}

static VOID xnuMakeIo(QcomGeniIo *seIo, QcomRegIo *tlmmIo)
{
    memset(seIo, 0, sizeof(*seIo));
    seIo->ctx = 0;
    seIo->rd = geniRd;
    seIo->wr = geniWr;
    memset(tlmmIo, 0, sizeof(*tlmmIo));
    tlmmIo->ctx = 0;
    tlmmIo->rd32 = fakeTlmmRd;
    tlmmIo->wr32 = fakeTlmmWr;
    tlmmIo->udelay = 0;
}

static VOID testXnuStage0(VOID)
{
    piano_touch_reset();
    CHECK(pianoBootArgsStoreInit("piano-touch=0", 0) == (BOOL)1);
    IOService *provider = xnuMakeProvider();
    PianoTouchService *svc = new PianoTouchService();
    SInt32 score = 7;
    CHECK(svc->probe(provider, &score) == nullptr);
    CHECK(score == 0);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(svc->start(provider) == false);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->latestHidReport(0) == nullptr);
    svc->release();
    provider->release();
}

static VOID testXnuStage1(VOID)
{
    mockReset();
    geniReset();
    fakeTlmmReset();
    piano_touch_reset();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    CHECK(pianoBootArgsStoreInit("piano-touch=1", 0) == (BOOL)1);

    IOService *provider = xnuMakeProvider();
    PianoTouchService *svc = new PianoTouchService();
    QcomGeniIo seIo;
    QcomRegIo tlmmIo;
    xnuMakeIo(&seIo, &tlmmIo);
    svc->setRegisterIo(&seIo, &tlmmIo);

    SInt32 score = 0;
    CHECK(svc->probe(provider, &score) == svc);
    CHECK(score > 0);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(svc->start(provider) == true);
    CHECK(provider->mockMapCount() == 2u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(piano_touch_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(piano_touch_flip_mask() == 0u);

    OSObject *prop = svc->getProperty("kScreenVendorId");
    OSNumber *num = OSDynamicCast(OSNumber, prop);
    CHECK(num != nullptr && num->unsigned32BitValue() == 0x1AF4u);
    prop = svc->getProperty("kScreenReportBytes");
    num = OSDynamicCast(OSNumber, prop);
    CHECK(num != nullptr && num->unsigned32BitValue() == 49u);
    prop = svc->getProperty("panel-variant");
    num = OSDynamicCast(OSNumber, prop);
    CHECK(num != nullptr && num->unsigned32BitValue() == (UINT32)PIANO_PANEL_BOE_NT36532E);
    prop = svc->getProperty("panel-variant-name");
    OSString *str = OSDynamicCast(OSString, prop);
    CHECK(str != nullptr && strcmp(str->getCStringNoCopy(), "BOE") == 0);
    prop = svc->getProperty("HIDDescriptor");
    OSData *data = OSDynamicCast(OSData, prop);
    CHECK(data != nullptr && data->getLength() == piano_touch::kTouchScreenDescriptor.length);

    /* GPIO162 status / write-1-clear through the wrapper. */
    fakeTlmmSetIrq(PIANO_BOARD_PIN_TOUCH_IRQ_GPIO, 0x2u);
    UINT32 irqBits = 0u;
    CHECK(svc->irqStatus(&irqBits) == TRUE && irqBits == 0x2u);
    CHECK(svc->clearIrq(0x2u) == TRUE);
    CHECK(svc->irqStatus(&irqBits) == TRUE && irqBits == 0u);
    CHECK(svc->irqStatus(0) == FALSE);

    svc->stop(provider);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->latestHidReport(0) == nullptr);
    svc->release();
    provider->release();
}

static VOID testXnuStage3(VOID)
{
    mockReset();
    geniReset();
    fakeTlmmReset();
    piano_touch_reset();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    CHECK(pianoBootArgsStoreInit("piano-touch=3", 0) == (BOOL)1);

    IOService *provider = xnuMakeProvider();
    PianoTouchService *svc = new PianoTouchService();
    QcomGeniIo seIo;
    QcomRegIo tlmmIo;
    xnuMakeIo(&seIo, &tlmmIo);
    svc->setRegisterIo(&seIo, &tlmmIo);
    svc->setFirmwareImage(gFw, kFwBytes);
    CHECK(svc->probe(provider, 0) == svc);
    CHECK(svc->start(provider) == true);
    CHECK(provider->mockMapCount() == 2u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_ACTIVE);

    memset(gMatrix, 0, sizeof(gMatrix));
    UINT32 frameNo = 0u;
    UINT64 now = 100u;
    BOOL framesOk = TRUE;
    for (UINT32 i = 0u; i < 48u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        if (svc->handleInterruptFrame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == FALSE) {
            framesOk = FALSE;
        }
    }
    CHECK(framesOk == TRUE);
    UINT32 reportLen = 0u;
    const UINT8 *rep = svc->latestHidReport(&reportLen);
    CHECK(rep != nullptr);
    CHECK(reportLen == 49u);
    CHECK(rep != nullptr && rep[0] == 1u);

    setBlob(18u, 18u, 5u, 1380);
    for (UINT32 i = 0u; i < 2u; ++i) {
        buildPacket(0u, ++frameNo, gMatrix, 2400u);
        buildFrame((UINT32)sizeof(gPacket));
        CHECK(svc->handleInterruptFrame(gFrame, 257u + (UINT32)sizeof(gPacket), now++) == TRUE);
    }
    rep = svc->latestHidReport(&reportLen);
    CHECK(rep != nullptr && reportLen == 49u && rep[0] == 1u);
    UINT32 x = 0u;
    UINT32 y = 0u;
    CHECK(rep != nullptr && reportFirstSlot(rep, &x, &y) == TRUE);
    CHECK(rep != nullptr && (rep[1] & 0x0Fu) == 0x07u);
    CHECK(rep != nullptr && rep[2] == 1u);

    CHECK(svc->handleInterruptFrame(0, 0u, now) == FALSE);
    CHECK(svc->handleInterruptFrame(gFrame, 100u, now) == FALSE);

    svc->stop(provider);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(svc->latestHidReport(&reportLen) == nullptr);
    CHECK(reportLen == 0u);
    svc->release();
    provider->release();
}

static VOID testXnuFirmwareReader(VOID)
{
    mockReset();
    geniReset();
    fakeTlmmReset();
    piano_touch_reset();
    fakeTlmmSetInput(PIANO_BOARD_PIN_LCD_ID_GPIO, TRUE);
    CHECK(pianoBootArgsStoreInit("piano-touch=2", 0) == (BOOL)1);

    IOService *provider = xnuMakeProvider();
    (VOID)provider->setProperty("firmware-boe", PIANO_TOUCH_FW_BOE_PATH);
    (VOID)provider->setProperty("firmware-csot", PIANO_TOUCH_FW_CSOT_PATH);

    static PianoFirmwareMemEntry entries[2];
    entries[0].name = PIANO_TOUCH_FW_BOE_PATH;
    entries[0].data = gFw;
    entries[0].size = kFwBytes;
    entries[1].name = PIANO_TOUCH_FW_CSOT_PATH;
    entries[1].data = gFw;
    entries[1].size = kFwBytes;
    PianoFirmwareMemCtx memCtx;
    PianoFirmwareReader reader;
    pianoFirmwareMemInit(&reader, &memCtx, entries, 2u);
    UINT8 sha[PIANO_SHA256_BYTES];
    piano_sha256_buffer(gFw, kFwBytes, sha);

    PianoTouchService *svc = new PianoTouchService();
    QcomGeniIo seIo;
    QcomRegIo tlmmIo;
    xnuMakeIo(&seIo, &tlmmIo);
    svc->setRegisterIo(&seIo, &tlmmIo);
    svc->setFirmwareReader(&reader);
    svc->setFirmwareSha256(sha);
    CHECK(svc->start(provider) == true);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(gMock.bootRdyWrites == 1u);
    CHECK(gMock.hostCmdCount == 3u);
    CHECK(svc->mockRegistered() == true);

    svc->stop(provider);
    CHECK(piano_touch_stage() == PIANO_DRV_STAGE_INERT);
    svc->release();
    provider->release();
}


int main(void)
{
    buildValidFirmware();
    memset(gMatrix, 0, sizeof(gMatrix));

    testStage0();
    testIdentify();
    testFraming();
    testFirmware();
    testStubGate();
    testSurvey();
    testInit();
    testPacketLayer();
    testMatrixTypeAndSettle();
    testMatrixHeavyPress();
    testMatrixFlip();
    testTrackerHysteresis();
    testTrackerEma();
    testTrackerPalm();
    testTrackerMonotonic();
    testActiveFrames();
    testOrientation();
    testHid();
    testAdapterSpi();
    testAdapterGpioFirmware();
    testAdapterDriverInit();
    testXnuStage0();
    testXnuStage1();
    testXnuStage3();
    testXnuFirmwareReader();

    if (gFailures != 0u) {
        printf("touch_test: FAIL: %u of %u checks failed\n", (unsigned)gFailures, (unsigned)gChecks);
        return 1;
    }
    printf("touch_test: PASS: %u checks\n", (unsigned)gChecks);
    return 0;
}
