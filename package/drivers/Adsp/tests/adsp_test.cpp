/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* adsp_test.cpp — comprehensive portable host tests for package/drivers/Adsp (ASan/UBSan). */
#include "types.h"
#include "AdspDriver.h"
#include "AdspQrtr.h"
#include "AdspPmicGlink.h"
#include "AdspContract.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

#include <cstdio>
#include <cstring>

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

/* ---- Helpers ---------------------------------------------------------------------------- */
static void putLe16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
}

static void putLe32(UINT8 *p, UINT32 v)
{
    putLe16(p, v);
    putLe16(p + 2u, v >> 16);
}

static UINT32 getLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static UINT16 getLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}

/* ---- Fake hardware windows (all static .bss to avoid stack bloat) ----------------------- */
static constexpr UINT32 kFakeSmemSize   = 0x20000u;
static constexpr UINT32 kPartAdspOff    = 0x01000u;
static constexpr UINT32 kPartAdspSize   = 0x14000u;
static constexpr UINT32 kPartGlobalOff  = 0x16000u;
static constexpr UINT32 kPartGlobalSize = 0x02000u;
static constexpr UINT32 kPartOtherOff   = 0x18000u;
static constexpr UINT32 kPartOtherSize  = 0x02000u;
static constexpr UINT32 kGlinkFifoBytes = 16384u;

static UINT8  gFakeSmem[kFakeSmemSize];
static UINT8  gFakeTcsr[0x4000];
static UINT8  gFakeAoss[0x400];
static UINT8  gFakeCmdDb[0x2000];
static UINT32 gFakeIpccRegs[0x100];
static UINT32 gFakeIpccQueue[32];
static UINT32 gFakeIpccQHead = 0u;
static UINT32 gFakeIpccQTail = 0u;
static UINT32 gFakeIpccWrites = 0u;
static UINT32 gFakeIpccSends = 0u;
static UINT32 gFakeIpccLastSend = 0u;
static UINT32 gFakeIpccReads = 0u;

struct RscVoteLog {
    UINT32 addr;
    UINT32 data;
};
static UINT32     gFakeRscRegs[0x2000 / 4u];
static UINT32     gFakeRscWrites = 0u;
static UINT32     gFakeRscReads = 0u;
static UINT32     gFakeRscTriggers = 0u;
static RscVoteLog gFakeRscVotes[32];
static UINT32     gFakeRscVoteCount = 0u;

static UINT64 gFakeNowUs = 1000000ULL;
static UINT32 gFakeAossWrites = 0u;
static CHAR8  gCapturedQmpMsg[QCOM_QMP_MESSAGE + 1u];

static UINT8 gFakeDtbElf[1024];
static UINT8 gFakeAdspElf[1024];

struct PasEventLog {
    UINT32 pasId;
    UINT32 cmd;
    BOOL   mappedAtAuth;
};
static BOOL        gPasMapped = FALSE;
static UINT64      gPasMappedPa = 0u;
static UINT32      gPasMapCount = 0u;
static UINT32      gPasUnmapCount = 0u;
static UINT32      gPasAuthCount = 0u;
static UINT32      gPasShutdownCount = 0u;
static UINT32      gPasLoadSegs = 0u;
static UINT32      gPasZeroCalls = 0u;
static PasEventLog gPasEvents[32];
static UINT32      gPasEventCount = 0u;

/* Remote peer GLINK loopback */
static QcomGlink         gPeerGlink;
static QcomGlinkChannel *gPeerIpcrtr = 0;
static QcomGlinkChannel *gPeerPmic = 0;
static UINT8             gPeerIpcrtrBuf[8 * ADSP_MAX_MESSAGE];
static UINT8             gPeerPmicBuf[8 * ADSP_MAX_MESSAGE];
static BOOL              gPeerAutoHandshake = FALSE;
static BOOL              gPeerSetReadyOnAuth = FALSE;
static BOOL              gPeerSetFatalOnReady = FALSE;
static UINT32            gPeerRxPmicCount = 0u;
static UINT8             gPeerLastPmic[ADSP_MAX_MESSAGE];
static UINT32            gPeerLastPmicLen = 0u;
static UINT32            gPeerRxQrtrCount = 0u;
static UINT8             gPeerLastQrtr[ADSP_MAX_MESSAGE];
static UINT32            gPeerLastQrtrLen = 0u;

static UINT32 gSmemDescOff = 0u;
static UINT32 gSmemTxOff = 0u;
static UINT32 gSmemRxOff = 0u;
static UINT32 gSmemInOff = 0u;

/* ---- Fake SMEM builders ----------------------------------------------------------------- */
static void smemInitPartition(UINT32 off, UINT32 size, UINT16 h0, UINT16 h1, UINT32 magic)
{
    putLe32(gFakeSmem + off + 0u, magic);
    putLe32(gFakeSmem + off + 4u, (UINT32)h0 | ((UINT32)h1 << 16));
    putLe32(gFakeSmem + off + 8u, size);
    putLe32(gFakeSmem + off + 12u, 32u);   /* freeUncached */
    putLe32(gFakeSmem + off + 16u, size);  /* freeCached */
}

static UINT32 smemAddItem(UINT32 partOff, UINT16 item, const void *data, UINT32 len)
{
    const UINT32 at = getLe32(gFakeSmem + partOff + 12u);
    const UINT32 aligned = (len + 7u) & ~7u;
    putLe32(gFakeSmem + partOff + at + 0u, 0xA5A5u | ((UINT32)item << 16));
    putLe32(gFakeSmem + partOff + at + 4u, aligned);
    putLe32(gFakeSmem + partOff + at + 8u, aligned - len);
    putLe32(gFakeSmem + partOff + at + 12u, 0u);
    if (data != 0 && len != 0u) {
        std::memcpy(gFakeSmem + partOff + at + 16u, data, len);
    }
    putLe32(gFakeSmem + partOff + 12u, at + 16u + aligned);
    return partOff + at + 16u;
}

static void initFakeSmp2pIn(UINT32 absOff, UINT32 slaveBits)
{
    volatile UINT32 *p = reinterpret_cast<volatile UINT32 *>(gFakeSmem + absOff);
    std::memset(gFakeSmem + absOff, 0, QCOM_SMP2P_ITEM_BYTES);
    p[0] = QCOM_SMP2P_MAGIC;
    p[1] = QCOM_SMP2P_VERSION | (QCOM_SMP2P_FEATURE_SSR_ACK << 8);
    p[2] = (UINT32)ADSP_SMEM_REMOTE_PID | ((UINT32)QCOM_SMEM_HOST_APPS << 16);
    p[3] = QCOM_SMP2P_MAX_ENTRIES | (1u << 16);
    p[4] = 0u;
    const CHAR8 name[] = "slave-kernel";
    std::memcpy(gFakeSmem + absOff + 20u, name, sizeof(name));
    p[9] = slaveBits;
}

static void setFakeSmp2pInBits(UINT32 slaveBits)
{
    volatile UINT32 *p = reinterpret_cast<volatile UINT32 *>(gFakeSmem + gSmemInOff);
    p[9] = slaveBits;
}

static void initFakeHardware(BOOL seedAllItems, BOOL seedCrash, const CHAR8 *crashText)
{
    std::memset(gFakeSmem, 0, sizeof(gFakeSmem));
    std::memset(gFakeTcsr, 0, sizeof(gFakeTcsr));
    std::memset(gFakeAoss, 0, sizeof(gFakeAoss));
    std::memset(gFakeCmdDb, 0, sizeof(gFakeCmdDb));
    std::memset(gFakeIpccRegs, 0, sizeof(gFakeIpccRegs));
    std::memset(gFakeIpccQueue, 0, sizeof(gFakeIpccQueue));
    std::memset(gFakeRscRegs, 0, sizeof(gFakeRscRegs));
    std::memset(gFakeRscVotes, 0, sizeof(gFakeRscVotes));
    std::memset(gCapturedQmpMsg, 0, sizeof(gCapturedQmpMsg));
    std::memset(gPasEvents, 0, sizeof(gPasEvents));
    gFakeIpccQHead = 0u;
    gFakeIpccQTail = 0u;
    gFakeIpccWrites = 0u;
    gFakeIpccSends = 0u;
    gFakeIpccLastSend = 0u;
    gFakeIpccReads = 0u;
    gFakeRscWrites = 0u;
    gFakeRscReads = 0u;
    gFakeRscTriggers = 0u;
    gFakeRscVoteCount = 0u;
    gFakeAossWrites = 0u;
    gFakeNowUs = 1000000ULL;
    gPasMapped = FALSE;
    gPasMappedPa = 0u;
    gPasMapCount = 0u;
    gPasUnmapCount = 0u;
    gPasAuthCount = 0u;
    gPasShutdownCount = 0u;
    gPasLoadSegs = 0u;
    gPasZeroCalls = 0u;
    gPasEventCount = 0u;
    gPeerAutoHandshake = FALSE;
    gPeerSetReadyOnAuth = FALSE;
    gPeerSetFatalOnReady = FALSE;
    gPeerRxPmicCount = 0u;
    gPeerRxQrtrCount = 0u;
    gPeerIpcrtr = 0;
    gPeerPmic = 0;
    gSmemDescOff = 0u;
    gSmemTxOff = 0u;
    gSmemRxOff = 0u;
    gSmemInOff = 0u;

    /* Build SMEM $TOC at size - 0x1000 */
    const UINT32 toc = kFakeSmemSize - 0x1000u;
    putLe32(gFakeSmem + toc + 0u, 0x434F5424u); /* "$TOC" */
    putLe32(gFakeSmem + toc + 4u, 1u);
    putLe32(gFakeSmem + toc + 8u, 3u);

    /* Entry 0: APPS-ADSP (0, 2) */
    UINT32 e0 = toc + 32u + 0u * 48u;
    putLe32(gFakeSmem + e0 + 0u, kPartAdspOff);
    putLe32(gFakeSmem + e0 + 4u, kPartAdspSize);
    putLe32(gFakeSmem + e0 + 12u, (UINT32)QCOM_SMEM_HOST_APPS | ((UINT32)ADSP_SMEM_REMOTE_PID << 16));
    putLe32(gFakeSmem + e0 + 16u, 64u);
    smemInitPartition(kPartAdspOff, kPartAdspSize, QCOM_SMEM_HOST_APPS, ADSP_SMEM_REMOTE_PID, 0x54525024u);

    /* Entry 1: Global (0xFFFE, 0xFFFE) */
    UINT32 e1 = toc + 32u + 1u * 48u;
    putLe32(gFakeSmem + e1 + 0u, kPartGlobalOff);
    putLe32(gFakeSmem + e1 + 4u, kPartGlobalSize);
    putLe32(gFakeSmem + e1 + 12u, (UINT32)QCOM_SMEM_HOST_GLOBAL | ((UINT32)QCOM_SMEM_HOST_GLOBAL << 16));
    putLe32(gFakeSmem + e1 + 16u, 64u);
    smemInitPartition(kPartGlobalOff, kPartGlobalSize, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, 0x54525024u);

    /* Entry 2: Deliberately corrupt/non-ADSP partition (0, 3) — must NEVER be accessed! */
    UINT32 e2 = toc + 32u + 2u * 48u;
    putLe32(gFakeSmem + e2 + 0u, kPartOtherOff);
    putLe32(gFakeSmem + e2 + 4u, kPartOtherSize);
    putLe32(gFakeSmem + e2 + 12u, 0u | (3u << 16));
    putLe32(gFakeSmem + e2 + 16u, 64u);
    smemInitPartition(kPartOtherOff, kPartOtherSize, 0u, 3u, 0xDEADBEEFu);
    /* Put a fake crash string in (0, 3) to prove survey ignores it */
    const CHAR8 decoy[] = "WRONG_PARTITION_DECOY";
    smemAddItem(kPartOtherOff, ADSP_SMEM_ITEM_CRASH_REASON, decoy, sizeof(decoy));

    if (seedAllItems) {
        gSmemInOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_SMP2P_IN, 0, QCOM_SMP2P_ITEM_BYTES);
        initFakeSmp2pIn(gSmemInOff, 0u);
        (void)smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_SMP2P_OUT, 0, QCOM_SMP2P_ITEM_BYTES);
        gSmemDescOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_DESC, 0, 32u);
        gSmemTxOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_TX, 0, kGlinkFifoBytes);
        gSmemRxOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_RX, 0, kGlinkFifoBytes);
    }
    if (seedCrash && crashText != 0) {
        (void)smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_CRASH_REASON,
                          crashText, (UINT32)std::strlen(crashText) + 1u);
    }

    /* AOSS QMP descriptor (valid "MAIL", version 1, box at 0x40, size 0x100) */
    volatile UINT32 *qmp = reinterpret_cast<volatile UINT32 *>(gFakeAoss);
    qmp[0] = QCOM_QMP_MAGIC;
    qmp[1] = QCOM_QMP_VERSION;
    qmp[2] = 0u;
    qmp[13] = 0x100u;
    qmp[14] = 0x40u;

    /* cmd-db with lcx.lvl and lmx.lvl ARC tables */
    putLe32(gFakeCmdDb + 4u, QCOM_RPMH_CMD_DB_MAGIC);
    putLe16(gFakeCmdDb + 8u + 0u, 1u);   /* slave id */
    putLe16(gFakeCmdDb + 8u + 2u, 0u);   /* entry header offset from +144 */
    putLe16(gFakeCmdDb + 8u + 4u, 64u);  /* aux data offset from +144 */
    putLe16(gFakeCmdDb + 8u + 6u, 2u);   /* entry count */

    std::memcpy(gFakeCmdDb + 144u + 0u, "lcx.lvl", 7u);
    putLe32(gFakeCmdDb + 144u + 16u, 0x30040u);
    putLe16(gFakeCmdDb + 144u + 20u, 8u);
    putLe16(gFakeCmdDb + 144u + 22u, 0u);

    std::memcpy(gFakeCmdDb + 144u + 24u, "lmx.lvl", 7u);
    putLe32(gFakeCmdDb + 144u + 40u, 0x30050u);
    putLe16(gFakeCmdDb + 144u + 44u, 8u);
    putLe16(gFakeCmdDb + 144u + 46u, 16u);

    putLe16(gFakeCmdDb + 144u + 64u + 0u, 0u);
    putLe16(gFakeCmdDb + 144u + 64u + 2u, 64u);
    putLe16(gFakeCmdDb + 144u + 64u + 4u, 128u);
    putLe16(gFakeCmdDb + 144u + 64u + 6u, 256u);

    putLe16(gFakeCmdDb + 144u + 80u + 0u, 0u);
    putLe16(gFakeCmdDb + 144u + 80u + 2u, 64u);
    putLe16(gFakeCmdDb + 144u + 80u + 4u, 192u);
    putLe16(gFakeCmdDb + 144u + 80u + 6u, 320u);

    /* RSC DRV2 v3.0, 3 TCS, 4 cmds */
    gFakeRscRegs[QCOM_RPMH_RSC_HW_VERSION >> 2] = 0x00030000u;
    gFakeRscRegs[QCOM_RPMH_RSC_HW_CONFIG >> 2] = (3u << 12) | (4u << 27);
}

static void buildSyntheticMdt(UINT8 *buf, UINT32 bufLen)
{
    std::memset(buf, 0, bufLen);
    /* ELF32 header */
    buf[0] = 0x7Fu; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = QCOM_MDT_ELFCLASS32;
    buf[5] = QCOM_MDT_ELFDATA2LSB;
    buf[6] = 1u;
    putLe16(buf + 16u, 2u);
    putLe16(buf + 18u, 0xA4u);
    putLe32(buf + 20u, 1u);
    putLe32(buf + 28u, QCOM_MDT_EHDR32); /* e_phoff */
    putLe16(buf + 40u, QCOM_MDT_EHDR32); /* e_ehsize */
    putLe16(buf + 42u, QCOM_MDT_PHDR32); /* e_phentsize */
    putLe16(buf + 44u, 3u);              /* e_phnum */

    UINT8 *p0 = buf + QCOM_MDT_EHDR32;
    putLe32(p0 + 0u, 0u);  /* PT_NULL header */
    putLe32(p0 + 4u, 0u);
    putLe32(p0 + 16u, QCOM_MDT_EHDR32 + 3u * QCOM_MDT_PHDR32);

    UINT8 *p1 = p0 + QCOM_MDT_PHDR32;
    putLe32(p1 + 0u, 0u);
    putLe32(p1 + 4u, 256u); /* p_offset */
    putLe32(p1 + 16u, 32u); /* p_filesz */
    putLe32(p1 + 24u, QCOM_MDT_TYPE_HASH);

    UINT8 *p2 = p1 + QCOM_MDT_PHDR32;
    putLe32(p2 + 0u, QCOM_MDT_PT_LOAD);
    putLe32(p2 + 4u, 512u);        /* p_offset */
    putLe32(p2 + 12u, 0x10000000u);/* p_paddr */
    putLe32(p2 + 16u, 64u);        /* p_filesz */
    putLe32(p2 + 20u, 128u);       /* p_memsz */
    putLe32(p2 + 24u, QCOM_MDT_RELOCATABLE);

    std::memset(buf + 256u, 0x5Au, 32u);
    std::memset(buf + 512u, 0xA5u, 64u);
}

/* ---- Fake IO callbacks ------------------------------------------------------------------ */
static UINT32 fakeIpccRd(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    gFakeIpccReads++;
    if (offset == QCOM_IPCC_REG_RECV_ID) {
        if (gFakeIpccQHead == gFakeIpccQTail) {
            return QCOM_IPCC_RECV_NONE;
        }
        return gFakeIpccQueue[gFakeIpccQHead % 32u];
    }
    return gFakeIpccRegs[(offset >> 2) & 0xFFu];
}

static VOID fakeIpccWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    gFakeIpccWrites++;
    if (offset == QCOM_IPCC_REG_SEND) {
        gFakeIpccSends++;
        gFakeIpccLastSend = value;
        return;
    }
    if (offset == QCOM_IPCC_REG_RECV_CLEAR) {
        if (gFakeIpccQHead != gFakeIpccQTail) {
            gFakeIpccQHead++;
        }
        return;
    }
    gFakeIpccRegs[(offset >> 2) & 0xFFu] = value;
}

static UINT32 fakeRscRd(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    gFakeRscReads++;
    return gFakeRscRegs[(offset >> 2) & 0x7FFu];
}

static VOID fakeRscWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    gFakeRscWrites++;
    gFakeRscRegs[(offset >> 2) & 0x7FFu] = value;

    const UINT32 tcsBase = QCOM_SOC_APPS_RSC_TCS_OFFSET;
    if (offset >= tcsBase) {
        const UINT32 rel = offset - tcsBase;
        const UINT32 slot = rel / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        const UINT32 soff = rel % QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        if (slot < 3u && soff == 0x24u /* v3 CONTROL */) {
            const UINT32 base = tcsBase + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
            if ((value & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u) {
                gFakeRscTriggers++;
                const UINT32 en = gFakeRscRegs[(base + 0x2Cu) >> 2];
                for (UINT32 c = 0u; c < 4u; ++c) {
                    if ((en & BIT(c)) != 0u) {
                        const UINT32 cmdBase = base + 0x34u + c * 24u;
                        if (gFakeRscVoteCount < 32u) {
                            gFakeRscVotes[gFakeRscVoteCount].addr = gFakeRscRegs[(cmdBase + 4u) >> 2];
                            gFakeRscVotes[gFakeRscVoteCount].data = gFakeRscRegs[(cmdBase + 8u) >> 2];
                            gFakeRscVoteCount++;
                        }
                        gFakeRscRegs[(cmdBase + 12u) >> 2] = QCOM_RPMH_CMD_STATUS_DONE;
                    }
                }
                gFakeRscRegs[(base + 0x28u) >> 2] = 1u; /* TCS_STATUS done */
            } else if (value == 0u) {
                gFakeRscRegs[(base + 0x28u) >> 2] = 0u; /* idle again */
            }
        }
    }
}

static INT64 fakeScmRaw(VOID *ctx, UINT64 fn, UINT64 arginfo, UINT64 a0, UINT64 a1,
                        UINT64 a2, UINT64 x6, UINT64 *outX1, UINT64 *outX6)
{
    (VOID)ctx; (VOID)arginfo; (VOID)a1; (VOID)a2; (VOID)x6;
    const UINT32 cmd = (UINT32)(fn & 0xFFu);
    if (outX1 != 0) *outX1 = 0u;
    if (outX6 != 0) *outX6 = 0u;
    if (gPasEventCount < 32u) {
        gPasEvents[gPasEventCount].pasId = (UINT32)a0;
        gPasEvents[gPasEventCount].cmd = cmd;
        gPasEvents[gPasEventCount].mappedAtAuth = gPasMapped;
        gPasEventCount++;
    }
    if (cmd == QCOM_SCM_PAS_AUTH_AND_RESET) {
        gPasAuthCount++;
        if (gPeerSetReadyOnAuth && (UINT32)a0 == BOARD_PAS_ADSP_ID && gSmemInOff != 0u) {
            setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY);
        }
    } else if (cmd == QCOM_SCM_PAS_SHUTDOWN) {
        gPasShutdownCount++;
    }
    return 0;
}

static INT32 fakePasMap(VOID *ctx, UINT64 pa, UINT64 size)
{
    (VOID)ctx; (VOID)size;
    gPasMapped = TRUE;
    gPasMappedPa = pa;
    gPasMapCount++;
    return QCOM_OK;
}

static VOID fakePasUnmap(VOID *ctx, UINT64 pa, UINT64 size)
{
    (VOID)ctx; (VOID)pa; (VOID)size;
    gPasMapped = FALSE;
    gPasUnmapCount++;
}

static INT32 fakePasLoad(VOID *ctx, UINT32 idx, UINT64 dstPa, UINT64 fileSize,
                         UINT64 fileOff, QcomMdtReadFn readFn, VOID *readCtx)
{
    (VOID)ctx; (VOID)idx; (VOID)dstPa; (VOID)fileSize; (VOID)fileOff;
    (VOID)readFn; (VOID)readCtx;
    gPasLoadSegs++;
    return QCOM_OK;
}

static INT32 fakePasZero(VOID *ctx, UINT64 pa, UINT64 size)
{
    (VOID)ctx; (VOID)pa; (VOID)size;
    gPasZeroCalls++;
    return QCOM_OK;
}

static VOID fakePasClean(VOID *ctx, UINT64 pa, UINT64 size)
{
    (VOID)ctx; (VOID)pa; (VOID)size;
}

static INT32 fakeOpenFirmware(VOID *ctx, BOOL isDtb, AdspFirmwareImageDesc *out)
{
    (VOID)ctx;
    std::memset(out, 0, sizeof(*out));
    if (isDtb) {
        out->mdtBuffer = gFakeDtbElf;
        out->mdtBufferSize = sizeof(gFakeDtbElf);
    } else {
        out->mdtBuffer = gFakeAdspElf;
        out->mdtBufferSize = sizeof(gFakeAdspElf);
    }
    return QCOM_OK;
}

static VOID fakeCloseFirmware(VOID *ctx, VOID *handle)
{
    (VOID)ctx; (VOID)handle;
}

static VOID fakeDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    gFakeNowUs += (UINT64)us;
}

static VOID fakeSleepMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    gFakeNowUs += (UINT64)ms * 1000ULL;
}

static UINT64 fakeNowContinuousUs(VOID *ctx)
{
    (VOID)ctx;
    return gFakeNowUs;
}

static VOID peerKick(VOID *ctx) { (VOID)ctx; }

static VOID peerIpcrtrRx(VOID *ctx, QcomGlinkChannel *ch, const UINT8 *data, UINT32 len)
{
    (VOID)ctx; (VOID)ch;
    gPeerRxQrtrCount++;
    if (len <= sizeof(gPeerLastQrtr)) {
        std::memcpy(gPeerLastQrtr, data, len);
        gPeerLastQrtrLen = len;
    }
}

static VOID peerPmicRx(VOID *ctx, QcomGlinkChannel *ch, const UINT8 *data, UINT32 len)
{
    (VOID)ctx; (VOID)ch;
    gPeerRxPmicCount++;
    if (len <= sizeof(gPeerLastPmic)) {
        std::memcpy(gPeerLastPmic, data, len);
        gPeerLastPmicLen = len;
    }
}

static void initPeerGlink(void)
{
    QcomGlinkFifo tx, rx;
    const QcomGlinkClient ipcClient = { 0, peerIpcrtrRx };
    const QcomGlinkClient pmicClient = { 0, peerPmicRx };
    qcom_glink_desc_fifos(
        reinterpret_cast<volatile UINT32 *>(gFakeSmem + gSmemDescOff),
        1u, gFakeSmem + gSmemRxOff, kGlinkFifoBytes,
        gFakeSmem + gSmemTxOff, kGlinkFifoBytes, &tx, &rx);
    qcom_glink_init(&gPeerGlink, tx, rx, peerKick, 0);
    gPeerIpcrtr = qcom_glink_channel(&gPeerGlink, "IPCRTR", ADSP_MAX_MESSAGE, 8u,
                                     gPeerIpcrtrBuf, &ipcClient, 0, 1u);
    gPeerPmic = qcom_glink_channel(&gPeerGlink, "PMIC_RTR_ADSP_APPS", ADSP_MAX_MESSAGE, 8u,
                                   gPeerPmicBuf, &pmicClient, 0, 0u);
}

static VOID fakePollHook(VOID *ctx, INT32 step)
{
    (VOID)ctx;
    if (step == ADSP_STEP_LOAD_STATE) {
        volatile UINT32 *qmp = reinterpret_cast<volatile UINT32 *>(gFakeAoss);
        if (qmp[9] == QCOM_QMP_UP && qmp[10] != QCOM_QMP_UP) {
            qmp[10] = QCOM_QMP_UP; /* mcore ack */
            qmp[5] = QCOM_QMP_UP;  /* ucore ch */
        }
        if (qmp[11] == QCOM_QMP_UP && qmp[12] != QCOM_QMP_UP) {
            qmp[12] = QCOM_QMP_UP; /* mcore ch ack */
        }
        const UINT32 boxWord = qmp[14] / 4u;
        if (qmp[boxWord] != 0u) {
            std::memcpy(gCapturedQmpMsg, gFakeAoss + qmp[14] + 4u, QCOM_QMP_MESSAGE);
            gCapturedQmpMsg[QCOM_QMP_MESSAGE] = '\0';
            qmp[boxWord] = 0u; /* consumed */
        }
    } else if (step == ADSP_STEP_READY && gPeerSetFatalOnReady && gSmemInOff != 0u) {
        setFakeSmp2pInBits(ADSP_SMP2P_BIT_FATAL);
    } else if ((step == ADSP_STEP_GLINK || step == ADSP_STEP_CHANNEL_UP) && gPeerAutoHandshake) {
        if (gPeerIpcrtr == 0 && gSmemDescOff != 0u && gSmemTxOff != 0u && gSmemRxOff != 0u) {
            initPeerGlink();
        }
        (void)qcom_glink_poll(&gPeerGlink);
    }
}

static AdspPlatformOps makeOps(void)
{
    AdspPlatformOps ops = {};
    ops.mmio.smemBase = gFakeSmem;
    ops.mmio.smemSize = sizeof(gFakeSmem);
    ops.mmio.tcsrMutexBase = gFakeTcsr;
    ops.mmio.tcsrMutexSize = sizeof(gFakeTcsr);
    ops.mmio.ipccBase = 0;
    ops.mmio.ipccSize = 0;
    ops.mmio.aossQmpBase = gFakeAoss;
    ops.mmio.aossQmpSize = sizeof(gFakeAoss);
    ops.mmio.rscDrv2Base = 0;
    ops.mmio.rscDrv2Size = 0;
    ops.mmio.cmdDbBase = gFakeCmdDb;
    ops.mmio.cmdDbSize = sizeof(gFakeCmdDb);
    ops.mmio.ipccIoOverride = { 0, fakeIpccRd, fakeIpccWr, fakeDelayUs };
    ops.mmio.rscIoOverride = { 0, fakeRscRd, fakeRscWr, fakeDelayUs };
    ops.mmio.delayUs = fakeDelayUs;
    ops.mmio.sleepMs = fakeSleepMs;
    ops.mmio.nowContinuousUs = fakeNowContinuousUs;
    ops.openFirmware = fakeOpenFirmware;
    ops.closeFirmware = fakeCloseFirmware;
    ops.pasOps = { 0, fakePasMap, fakePasUnmap, fakePasLoad, fakePasZero, fakePasClean };
    ops.qmpTimeoutMs = 200u;
    ops.rpmhTimeoutUs = 10000u;
    ops.readyTimeoutMs = 50u;
    ops.glinkTxFifoBytes = kGlinkFifoBytes;
    ops.pollHook = fakePollHook;
    return ops;
}

static void bindFakeScm(void)
{
    QcomScmOps scm = {};
    scm.rawSmc = fakeScmRaw;
    CHECK(qcomScmSetOps(&scm) == QCOM_OK);
}

/* ---- Standalone QRTR / ServLoc / Broker helpers ----------------------------------------- */
struct FakeQrtrTx {
    UINT8  pkts[20][ADSP_QRTR_MAX_PACKET];
    UINT32 lens[20];
    UINT32 keepFreeSeen[20];
    UINT32 count;
    UINT32 queueUsed;
    UINT32 queueCap;
    BOOL   failResume;
};
static FakeQrtrTx gQt;

static INT32 fakeQrtrSend(VOID *ctx, const UINT8 *pkt, UINT32 len, UINT32 keepFree)
{
    FakeQrtrTx *t = static_cast<FakeQrtrTx *>(ctx);
    const UINT32 type = getLe32(pkt + 4u);
    if (t->failResume && type == ADSP_QRTR_RESUME_TX) {
        return -1;
    }
    if (t->queueUsed + keepFree >= t->queueCap) {
        return -1;
    }
    if (t->count < 20u && len <= ADSP_QRTR_MAX_PACKET) {
        std::memcpy(t->pkts[t->count], pkt, len);
        t->lens[t->count] = len;
        t->keepFreeSeen[t->count] = keepFree;
        t->count++;
    }
    t->queueUsed++;
    return 0;
}

static UINT32 buildQrtrPkt(UINT8 *out, UINT32 type, UINT32 srcNode, UINT32 srcPort,
                           UINT32 confirmRx, UINT32 dstNode, UINT32 dstPort,
                           const UINT8 *payload, UINT32 len)
{
    const UINT32 padded = (len + 3u) & ~3u;
    putLe32(out + 0u, ADSP_QRTR_VERSION);
    putLe32(out + 4u, type);
    putLe32(out + 8u, srcNode);
    putLe32(out + 12u, srcPort);
    putLe32(out + 16u, confirmRx);
    putLe32(out + 20u, len);
    putLe32(out + 24u, dstNode);
    putLe32(out + 28u, dstPort);
    for (UINT32 i = 0u; i < padded; ++i) {
        out[32u + i] = (i < len) ? payload[i] : 0u;
    }
    return 32u + padded;
}

static UINT32 buildQrtrCtrl(UINT8 *out, UINT32 cmd, UINT32 srcNode,
                            UINT32 w0, UINT32 w1, UINT32 w2, UINT32 w3)
{
    UINT8 body[20];
    putLe32(body + 0u, cmd);
    putLe32(body + 4u, w0);
    putLe32(body + 8u, w1);
    putLe32(body + 12u, w2);
    putLe32(body + 16u, w3);
    return buildQrtrPkt(out, cmd, srcNode, ADSP_QRTR_PORT_CTRL, 0u,
                        ADSP_QRTR_LOCAL_NODE, ADSP_QRTR_PORT_CTRL, body, sizeof(body));
}

struct BrokerCbLog {
    UINT32         serverCalls;
    UINT32         rxCalls;
    QrtrServerInfo lastServer;
    UINT32         lastPort;
    UINT8          lastData[64];
    UINT32         lastLen;
};
static BrokerCbLog gBrokerLog;

static VOID brokerOnServer(VOID *ctx, UINT32 localPort, const QrtrServerInfo *info)
{
    BrokerCbLog *l = static_cast<BrokerCbLog *>(ctx);
    l->serverCalls++;
    l->lastPort = localPort;
    l->lastServer = *info;
}

static VOID brokerOnRx(VOID *ctx, UINT32 localPort, UINT32 srcNode, UINT32 srcPort,
                       const UINT8 *data, UINT32 len)
{
    BrokerCbLog *l = static_cast<BrokerCbLog *>(ctx);
    (VOID)srcNode; (VOID)srcPort;
    l->rxCalls++;
    l->lastPort = localPort;
    l->lastLen = len;
    if (len <= sizeof(l->lastData)) {
        std::memcpy(l->lastData, data, len);
    }
}

/* ---- Tests ------------------------------------------------------------------------------ */
static void testStage0Inert(void)
{
    initFakeHardware(TRUE, FALSE, 0);
    AdspPlatformOps ops = makeOps();
    CHECK(bootArgsStoreInit("piano-adsp=0", "") == TRUE);
    adsp_bind_ops(&ops);
    CHECK(adsp_init() == TRUE);
    CHECK(adsp_stage() == DRV_STAGE_INERT);
    CHECK(adsp_bringup_step() == ADSP_STEP_NONE);
    CHECK(gFakeIpccReads == 0u && gFakeIpccWrites == 0u);
    CHECK(gFakeRscReads == 0u && gFakeRscWrites == 0u);
    CHECK(gPasAuthCount == 0u);
}

static void testStage1ReadOnlySurvey(void)
{
    /* Test normal survey + bounded crash string (> 79 chars truncated safely). */
    CHAR8 longCrash[128];
    for (UINT32 i = 0u; i < 100u; ++i) longCrash[i] = (CHAR8)('A' + (i % 26u));
    longCrash[100] = '\0';

    initFakeHardware(TRUE, TRUE, longCrash);
    setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_HANDOVER);
    AdspPlatformOps ops = makeOps();
    CHECK(bootArgsStoreInit("piano-adsp=1", "") == TRUE);
    adsp_bind_ops(&ops);
    CHECK(adsp_init() == TRUE);
    CHECK(adsp_stage() == DRV_STAGE_SURVEY);
    CHECK(gFakeIpccWrites == 0u && gFakeRscWrites == 0u && gFakeAossWrites == 0u);

    AdspSurvey s = {};
    CHECK(adsp_survey(&s) == TRUE);
    CHECK(s.valid == TRUE);
    CHECK(s.smemPartRc == QcomSmemOk);
    CHECK(s.globalPartFound == TRUE);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_GLOBAL_PART) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_IN) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_OUT) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_GLINK_DESC) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_GLINK_TX) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_GLINK_RX) != 0u);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_CRASH) != 0u);
    CHECK(s.slaveFound == TRUE && s.slaveBits == (ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_HANDOVER));
    CHECK(s.qmpProbeRc == 0 && s.qmp.magic == QCOM_QMP_MAGIC);
    CHECK(s.rscProbeRc == QCOM_OK && s.rsc.hwMajor == 3u && s.rsc.ntcs == 3u);
    CHECK(std::strlen(s.crashReason) == ADSP_HEALTH_CRASH_MAX - 1u);
    CHECK(s.crashReason[ADSP_HEALTH_CRASH_MAX - 1u] == '\0');
    CHECK(std::strncmp(s.crashReason, longCrash, ADSP_HEALTH_CRASH_MAX - 1u) == 0);
    CHECK(s.blockedWrites == 0u);
    CHECK(gFakeIpccWrites == 0u && gFakeRscWrites == 0u);

    /* Ensure bogus partition (0, 3) decoy crash string is NEVER read. */
    initFakeHardware(TRUE, FALSE, 0);
    adsp_bind_ops(&ops);
    CHECK(adsp_init() == TRUE);
    CHECK(adsp_survey(&s) == TRUE);
    CHECK((s.itemMask & ADSP_SURVEY_ITEM_CRASH) == 0u);
    CHECK(s.crashReason[0] == '\0');
    CHECK(gFakeIpccWrites == 0u && gFakeRscWrites == 0u);
}

static void testStopParamExactHalts(void)
{
    const UINT32 stops[] = { 1u, 6u, 8u, 12u, 17u, 19u };
    for (UINT32 i = 0u; i < ARRAY_SIZE(stops); ++i) {
        const UINT32 st = stops[i];
        CHAR8 args[64];
        std::snprintf(args, sizeof(args), "piano-adsp=2 piano-adsp-stop=%u", st);

        initFakeHardware(TRUE, FALSE, 0);
        gPeerSetReadyOnAuth = TRUE;
        AdspPlatformOps ops = makeOps();
        CHECK(bootArgsStoreInit(args, "") == TRUE);
        adsp_bind_ops(&ops);
        CHECK(adsp_init() == TRUE);
        CHECK(adsp_bringup_step() == (INT32)(st - 1u));

        if (st == 12u) {
            AdspPasSummary ps = {};
            CHECK(adsp_get_pas_results(&ps) == TRUE);
            CHECK(ps.dtbResult.unmappedBeforeAuth == TRUE);
            CHECK(ps.dtbResult.authIssued == FALSE);
            CHECK(gPasMapped == FALSE && gPasAuthCount == 0u);
        } else if (st == 17u) {
            AdspPasSummary ps = {};
            CHECK(adsp_get_pas_results(&ps) == TRUE);
            CHECK(ps.dtbLoaded == TRUE && ps.dtbResult.unmappedBeforeAuth == TRUE);
            CHECK(ps.adspResult.unmappedBeforeAuth == TRUE && ps.adspResult.authIssued == FALSE);
            CHECK(gPasMapped == FALSE && gPasAuthCount == 1u);
        }
    }
}

static void testFullBringupPasHandoverAndGlink(void)
{
    initFakeHardware(TRUE, FALSE, 0);
    gPeerSetReadyOnAuth = TRUE;
    gPeerAutoHandshake = TRUE;
    AdspPlatformOps ops = makeOps();
    CHECK(bootArgsStoreInit("piano-adsp=2", "") == TRUE);
    adsp_bind_ops(&ops);

    /* Register 4 spare client channels (total 6 with IPCRTR + PMIC_RTR_ADSP_APPS). */
    static UINT8 chBufs[4][4 * 128];
    AdspChannelHandle *h[4];
    for (UINT32 i = 0u; i < 4u; ++i) {
        CHAR8 name[16];
        std::snprintf(name, sizeof(name), "client_%u", i);
        h[i] = adsp_register_channel(name, 128u, 4u, chBufs[i], TRUE, 0, 0);
        CHECK(h[i] != 0);
    }
    /* Duplicate name and 5th client (7th total) must be refused. */
    CHECK(adsp_register_channel("client_0", 128u, 4u, chBufs[0], TRUE, 0, 0) == 0);
    CHECK(adsp_register_channel("client_4", 128u, 4u, chBufs[0], TRUE, 0, 0) == 0);

    CHECK(adsp_init() == TRUE);
    CHECK(adsp_bringup_step() == ADSP_STEP_CHANNEL_UP);
    CHECK(std::strcmp(gCapturedQmpMsg, ADSP_QMP_LOAD_STATE_MSG) == 0);

    /* Verify PAS 36 + PAS 1 unmappedBeforeAuth == TRUE. */
    AdspPasSummary ps = {};
    CHECK(adsp_get_pas_results(&ps) == TRUE);
    CHECK(ps.dtbLoaded == TRUE && ps.dtbResult.unmappedBeforeAuth == TRUE &&
          ps.dtbResult.authIssued == TRUE);
    CHECK(ps.adspLoaded == TRUE && ps.adspResult.unmappedBeforeAuth == TRUE &&
          ps.adspResult.authIssued == TRUE);
    CHECK(gPasAuthCount == 2u);
    for (UINT32 i = 0u; i < gPasEventCount; ++i) {
        if (gPasEvents[i].cmd == QCOM_SCM_PAS_AUTH_AND_RESET) {
            CHECK(gPasEvents[i].mappedAtAuth == FALSE);
        }
    }
    CHECK(ps.proxyVotesHeld == TRUE && ps.handoverDropped == FALSE);
    CHECK(gFakeRscVoteCount == 2u);
    CHECK(gFakeRscVotes[0].addr == 0x30040u && gFakeRscVotes[0].data == 3u);
    CHECK(gFakeRscVotes[1].addr == 0x30050u && gFakeRscVotes[1].data == 3u);

    /* HANDOVER drops lcx/lmx proxy votes to 0 ONCE. */
    setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_HANDOVER);
    CHECK(adsp_poll() == TRUE);
    CHECK(adsp_get_pas_results(&ps) == TRUE);
    CHECK(ps.proxyVotesHeld == FALSE && ps.handoverDropped == TRUE && ps.proxyDropCount == 1u);
    CHECK(gFakeRscVoteCount == 4u);
    CHECK(gFakeRscVotes[2].addr == 0x30040u && gFakeRscVotes[2].data == 0u);
    CHECK(gFakeRscVotes[3].addr == 0x30050u && gFakeRscVotes[3].data == 0u);

    /* Repeated HANDOVER must NOT re-drop votes. */
    setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY);
    CHECK(adsp_poll() == TRUE);
    setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_HANDOVER);
    CHECK(adsp_poll() == TRUE);
    CHECK(adsp_get_pas_results(&ps) == TRUE);
    CHECK(ps.proxyDropCount == 1u && gFakeRscVoteCount == 4u);

    /* Complete QRTR HELLO over GLINK loopback so Health reports dspUp == TRUE. */
    UINT8 hello[64];
    const UINT32 hlen = buildQrtrCtrl(hello, ADSP_QRTR_HELLO, 5u, 0u, 0u, 0u, 0u);
    for (UINT32 round = 0u; round < 6u; ++round) {
        CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
        CHECK(adsp_poll() == TRUE);
    }
    CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
    CHECK(qcom_glink_send(&gPeerGlink, gPeerIpcrtr, hello, hlen) == QcomGlinkOk);
    CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
    CHECK(adsp_poll() == TRUE);
    CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
    CHECK(gPeerRxQrtrCount >= 1u);

    AdspHealthSnapshot health = {};
    CHECK(adsp_get_health(&health) == TRUE);
    CHECK(health.dspUp == TRUE);
    CHECK(adspHealthIsUsable(&health) == TRUE);
}

static void testQrtrServLocAndBroker(void)
{
    static AdspQrtr q;
    static AdspQrtrBroker broker;
    std::memset(&gQt, 0, sizeof(gQt));
    std::memset(&gBrokerLog, 0, sizeof(gBrokerLog));
    gQt.queueCap = 6u;

    adspQrtrInit(&q, ADSP_QRTR_LOCAL_NODE, fakeQrtrSend, &gQt);
    adspQrtrBrokerInit(&broker, &q);
    CHECK(adspQrtrEnableServLoc(&q, 0, 0u) == 0);
    CHECK(adspQrtrStart(&q) == 0);

    UINT8 pkt[256];
    /* Peer HELLO from node 7 */
    UINT32 n = buildQrtrCtrl(pkt, ADSP_QRTR_HELLO, 7u, 0u, 0u, 0u, 0u);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    CHECK(q.helloReceived == TRUE && q.remoteNode == 7u);

    /* Deferred RESUME_TX when send refuses it */
    gQt.queueUsed = 0u;
    gQt.count = 0u;
    gQt.failResume = TRUE;
    const UINT8 payload[5] = { 1u, 2u, 3u, 4u, 5u };
    n = buildQrtrPkt(pkt, ADSP_QRTR_DATA, 7u, 99u, 1u, ADSP_QRTR_LOCAL_NODE, 20u, payload, 5u);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    CHECK(q.rxConfirms == 1u && q.resumesDeferred == 1u && adspQrtrPendingResumeCount(&q) == 1u);
    CHECK(adspQrtrPoll(&q) == -1);
    gQt.failResume = FALSE;
    CHECK(adspQrtrPoll(&q) == 1);
    CHECK(adspQrtrPendingResumeCount(&q) == 0u && q.resumesSent == 1u);
    CHECK(getLe32(gQt.pkts[0] + 4u) == ADSP_QRTR_RESUME_TX);
    CHECK(getLe32(gQt.pkts[0] + 32u + 4u) == ADSP_QRTR_LOCAL_NODE);
    CHECK(getLe32(gQt.pkts[0] + 32u + 8u) == 20u);

    /* QMI Service Locator GET_DOMAIN_LIST (0x21) for "tms/servreg" and "avs/audio" */
    gQt.queueUsed = 0u;
    gQt.count = 0u;
    UINT8 req[64];
    const CHAR8 svcName[] = "tms/servreg";
    UINT32 at = adspQmiAppendTlv(req, ADSP_QMI_HEADER_BYTES, sizeof(req), 0x01u, svcName, 11u);
    adspQmiWriteHeader(req, ADSP_QMI_REQUEST, 0x12u, ADSP_SERVLOC_GET_DOMAIN_LIST, at);
    n = buildQrtrPkt(pkt, ADSP_QRTR_DATA, 7u, 300u, 0u, ADSP_QRTR_LOCAL_NODE,
                     ADSP_QRTR_SERVLOC_PORT, req, at);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    CHECK(q.servLocRequests == 1u && q.servLocAnswers == 1u && gQt.count == 1u);

    AdspQmiMessage resp;
    CHECK(adspQmiParse(gQt.pkts[0] + 32u, getLe32(gQt.pkts[0] + 20u), &resp) == 0);
    CHECK(resp.type == ADSP_QMI_RESPONSE && resp.msgId == ADSP_SERVLOC_GET_DOMAIN_LIST &&
          resp.txn == 0x12u);
    UINT32 sz = 0u;
    const UINT8 *totalTlv = adspQmiFindTlv(&resp, 0x10u, &sz);
    CHECK(totalTlv != 0 && sz == 2u && getLe16(totalTlv) == 6u);

    /* Also check avs/audio returns audio_pd (1 domain). */
    UINT8 outResp[256];
    const CHAR8 audioSvc[] = "avs/audio";
    at = adspQmiAppendTlv(req, ADSP_QMI_HEADER_BYTES, sizeof(req), 0x01u, audioSvc, 9u);
    adspQmiWriteHeader(req, ADSP_QMI_REQUEST, 0x34u, ADSP_SERVLOC_GET_DOMAIN_LIST, at);
    UINT32 outCount = 0u;
    const UINT32 respLen = adspServLocAnswer(adspServLocDefaultDomains(&outCount), outCount,
                                             req, at, outResp, sizeof(outResp));
    CHECK(respLen > 0u && adspQmiParse(outResp, respLen, &resp) == 0);
    totalTlv = adspQmiFindTlv(&resp, 0x10u, &sz);
    CHECK(totalTlv != 0 && getLe16(totalTlv) == 1u);

    /* 8-slot client port broker: unique non-reused IDs >= 16, 9th refused, reserved share */
    const AdspQrtrClientCallbacks cb = { brokerOnServer, brokerOnRx };
    INT32 ports[8];
    for (UINT32 i = 0u; i < 8u; ++i) {
        ports[i] = adspQrtrBrokerOpen(&broker, &q, 0x100u + i, QRTR_PORT_ANY, &cb, &gBrokerLog);
        CHECK(ports[i] >= (INT32)QRTR_FIRST_CLIENT_PORT);
    }
    CHECK(adspQrtrBrokerOpen(&broker, &q, 0x200u, QRTR_PORT_ANY, &cb, &gBrokerLog) == -1);
    CHECK(adspQrtrBrokerOpenCount(&broker) == 8u);

    /* Close slot 0 and reopen: new port number MUST NOT reuse ports[0]. */
    gQt.queueUsed = 0u;
    gQt.count = 0u;
    adspQrtrBrokerClose(&broker, &q, (UINT32)ports[0]);
    CHECK(gQt.count == 1u && getLe32(gQt.pkts[0] + 4u) == ADSP_QRTR_DEL_CLIENT);
    const INT32 reopened = adspQrtrBrokerOpen(&broker, &q, 0x100u, QRTR_PORT_ANY, &cb, &gBrokerLog);
    CHECK(reopened >= (INT32)QRTR_FIRST_CLIENT_PORT && reopened != ports[0]);

    /* NEW_SERVER -> server info up + generation++ */
    n = buildQrtrCtrl(pkt, ADSP_QRTR_NEW_SERVER, 7u, 0x100u, 0x123u, 7u, 55u);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    CHECK(adspQrtrPoll(&q) >= 0);
    QrtrServerInfo sinfo = {};
    CHECK(adspQrtrBrokerServer(&broker, (UINT32)reopened, &sinfo) == 0);
    CHECK(sinfo.up == TRUE && sinfo.node == 7u && sinfo.port == 55u && sinfo.generation == 1u);

    /* Reserved queue share: cap=6, keepFree=4 => max 2 client sends, driver still sends! */
    gQt.queueUsed = 0u;
    gQt.queueCap = 6u;
    gQt.count = 0u;
    const UINT8 msg[4] = { 0xDEu, 0xADu, 0xBEu, 0xEFu };
    CHECK(adspQrtrBrokerSend(&broker, &q, (UINT32)reopened, 7u, 55u, msg, 4u) == 0);
    CHECK(adspQrtrBrokerSend(&broker, &q, (UINT32)reopened, 7u, 55u, msg, 4u) == 0);
    CHECK(adspQrtrBrokerSend(&broker, &q, (UINT32)reopened, 7u, 55u, msg, 4u) == -1);
    CHECK(adspQrtrSendDataKeep(&q, 1u, 7u, 55u, msg, 4u, 0u) == 0); /* driver share works! */

    /* Closed port suppresses all subsequent callbacks */
    const UINT32 rxBefore = gBrokerLog.rxCalls;
    const UINT32 srvBefore = gBrokerLog.serverCalls;
    adspQrtrBrokerClose(&broker, &q, (UINT32)reopened);
    n = buildQrtrPkt(pkt, ADSP_QRTR_DATA, 7u, 55u, 0u, ADSP_QRTR_LOCAL_NODE,
                     (UINT32)reopened, msg, 4u);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    n = buildQrtrCtrl(pkt, ADSP_QRTR_DEL_SERVER, 7u, 0x100u, 0x123u, 7u, 55u);
    CHECK(adspQrtrReceive(&q, pkt, n) == 0);
    (void)adspQrtrPoll(&q);
    CHECK(gBrokerLog.rxCalls == rxBefore && gBrokerLog.serverCalls == srvBefore);
}

struct FakePmicTx {
    UINT32 count;
    UINT8  frames[8][64];
    UINT32 lens[8];
};
static FakePmicTx gPt;
static BOOL gGatePortEvents = FALSE;
static UINT32 gPortCbCount = 0u;
static UsbcPortEvent gLastCbEv;

static INT32 fakePmicSend(VOID *ctx, const UINT8 *data, UINT32 len)
{
    FakePmicTx *t = static_cast<FakePmicTx *>(ctx);
    if (t->count < 8u && len <= 64u) {
        std::memcpy(t->frames[t->count], data, len);
        t->lens[t->count] = len;
        t->count++;
    }
    return 0;
}

static BOOL fakePortCb(VOID *ctx, const UsbcPortEvent *ev)
{
    (VOID)ctx;
    gPortCbCount++;
    gLastCbEv = *ev;
    return gGatePortEvents;
}

static void testPmicGlinkAltModeUcsiServReg(void)
{
    AdspPmicGlink pmic;
    std::memset(&gPt, 0, sizeof(gPt));
    gPortCbCount = 0u;
    gGatePortEvents = TRUE;
    gFakeNowUs = 5000000ULL;

    adspPmicGlinkInit(&pmic, fakePmicSend, &gPt, fakeNowContinuousUs, 0);
    adspPmicGlinkSetPortCallback(&pmic, fakePortCb, 0);

    /* AltMode notification (0x800C, type 2, opcode (0xFF01<<16)|0x16, 32B) */
    UINT8 pan[32] = {};
    putLe32(pan + 0u, ADSP_PMIC_OWNER_ALTMODE);
    putLe32(pan + 4u, ADSP_PMIC_TYPE_NOTIFY);
    putLe32(pan + 8u, ((UINT32)ADSP_ALTMODE_SVID_DP << 16) | ADSP_ALTMODE_OP_NOTIFY);
    pan[12] = 0u; /* connectorId */
    pan[13] = 1u; /* reverse orientation */
    pan[14] = 3u; /* USB + DP 2-lane */
    pan[20] = 0x44u; /* pinAssign=4 (D), HPD bit6=1 */
    CHECK(adspPmicGlinkHandleMessage(&pmic, pan, sizeof(pan)) == 1);
    CHECK(gPortCbCount == 1u && gPt.count == 0u); /* ACK gated! */
    CHECK(gLastCbEv.orientation == USBC_ORIENT_REVERSE &&
          gLastCbEv.muxMode == USBC_MUX_USB_DP_2LANE &&
          gLastCbEv.pinAssign == 4u && gLastCbEv.hpdAsserted == TRUE &&
          gLastCbEv.altModeActive == TRUE && gLastCbEv.generation == 1u);
    /* Explicit portDone() releases ACK. */
    adspPmicGlinkPortDone(&pmic);
    CHECK(gPt.count == 1u && gPt.lens[0] == ADSP_ALTMODE_REQ_BYTES);
    CHECK(getLe32(gPt.frames[0] + 0u) == ADSP_PMIC_OWNER_ALTMODE &&
          getLe32(gPt.frames[0] + 12u) == ADSP_ALTMODE_CMD_ACK);

    /* Response frame (type=1) with opcode 0x16 must be rejected. */
    putLe32(pan + 4u, ADSP_PMIC_TYPE_REQ_RESP);
    CHECK(adspPmicGlinkHandleMessage(&pmic, pan, sizeof(pan)) == -1);

    /* UCSI 0x800B GET_CONNECTOR_STATUS response: connected PD sink without PDOs -> 0/0 truthful */
    UINT8 ucsi[ADSP_UCSI_RESP_V1_BYTES] = {};
    putLe32(ucsi + 0u, ADSP_PMIC_OWNER_UCSI);
    putLe32(ucsi + 4u, ADSP_PMIC_TYPE_REQ_RESP);
    putLe32(ucsi + 8u, ADSP_UCSI_OP_READ);
    UINT8 *mb = ucsi + 12u;
    putLe16(mb + 0u, 0x0110u); /* UCSI 1.1 */
    putLe32(mb + 4u, ADSP_UCSI_CCI_CMD_COMPLETE | (9u << 8));
    mb[8] = ADSP_UCSI_CMD_GET_CONN_STATUS;
    mb[10] = 1u; /* connector 1 -> id 0 */
    const UINT32 flags = (3u << 16) | BIT(19) | (1u << 29); /* PD, connected, DFP partner -> DEVICE */
    const UINT32 rdo = (2u << 28) | (200u << 10) | 200u;    /* obj 2, 2A */
    putLe32(mb + 16u, flags);
    putLe32(mb + 20u, rdo);
    CHECK(adspPmicGlinkHandleMessage(&pmic, ucsi, sizeof(ucsi)) == 1);
    UsbcConnectorSnapshot snap = {};
    CHECK(adspPmicGlinkGetUsbcSnapshot(&pmic, &snap) == TRUE);
    CHECK(snap.valid == TRUE && snap.connected == TRUE && snap.role == USBC_ROLE_DEVICE &&
          snap.orientation == USBC_ORIENT_REVERSE && snap.sourcingVbus == FALSE &&
          snap.contractMv == 0u && snap.contractMa == 0u &&
          snap.updatedContinuousUs == 5000000ULL);

    /* With verified source PDOs (5V/3A, 9V/3A) -> decodes 9000 mV, 2000 mA via 0x800A compat alias! */
    const UINT32 pdos[2] = { (100u << 10) | 300u, (180u << 10) | 300u };
    adspPmicGlinkSetSourcePdos(&pmic, pdos, 2u);
    putLe32(ucsi + 0u, ADSP_PMIC_OWNER_BATTMGR);
    gFakeNowUs = 5002000ULL;
    CHECK(adspPmicGlinkHandleMessage(&pmic, ucsi, sizeof(ucsi)) == 1);
    CHECK(adspPmicGlinkGetUsbcSnapshot(&pmic, &snap) == TRUE);
    CHECK(snap.contractMv == 9000u && snap.contractMa == 2000u &&
          snap.generation == 2u && snap.updatedContinuousUs == 5002000ULL);

    /* Unrelated 0x800A MCA read response (opcode 0x01) is ignored. */
    UINT8 mca[32] = {};
    putLe32(mca + 0u, ADSP_PMIC_OWNER_BATTMGR);
    putLe32(mca + 4u, ADSP_PMIC_TYPE_REQ_RESP);
    putLe32(mca + 8u, 0x01u);
    CHECK(adspPmicGlinkHandleMessage(&pmic, mca, sizeof(mca)) == 0);

    /* ServReg STATE_UPDATED -> ADSP_CHARGER_PD_UP increments chargerGeneration & builds SET_ACK */
    UINT8 ind[64] = {};
    UINT8 ack[64] = {};
    UINT32 upVal = ADSP_CHARGER_PD_UP;
    UINT16 indTxn = 7u;
    UINT32 at = ADSP_QMI_HEADER_BYTES;
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x01u, &upVal, 4u);
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x02u, ADSP_SERVREG_CHARGER_PD_PATH,
                          (UINT16)std::strlen(ADSP_SERVREG_CHARGER_PD_PATH));
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x03u, &indTxn, 2u);
    adspQmiWriteHeader(ind, ADSP_QMI_INDICATION, 1u, ADSP_SERVREG_MSG_STATE_UPDATED, at);
    const INT32 ackLen = adspPmicGlinkHandleServReg(&pmic, ind, at, ack, sizeof(ack));
    CHECK(ackLen > 0 && pmic.chargerPdState == ADSP_CHARGER_PD_UP &&
          pmic.chargerGeneration == 1u);

    /* DOWN invalidates UCSI snapshot. */
    UINT32 downVal = ADSP_SERVREG_STATE_DOWN;
    at = ADSP_QMI_HEADER_BYTES;
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x01u, &downVal, 4u);
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x02u, ADSP_SERVREG_CHARGER_PD_PATH,
                          (UINT16)std::strlen(ADSP_SERVREG_CHARGER_PD_PATH));
    at = adspQmiAppendTlv(ind, at, sizeof(ind), 0x03u, &indTxn, 2u);
    adspQmiWriteHeader(ind, ADSP_QMI_INDICATION, 2u, ADSP_SERVREG_MSG_STATE_UPDATED, at);
    CHECK(adspPmicGlinkHandleServReg(&pmic, ind, at, ack, sizeof(ack)) > 0);
    CHECK(pmic.chargerPdState == ADSP_SERVREG_STATE_DOWN);
    CHECK(adspPmicGlinkGetUsbcSnapshot(&pmic, &snap) == FALSE);
}

static void testFailClosedFatalAndSleep(void)
{
    initFakeHardware(TRUE, TRUE, "subsystem_fatal_lpass_test");
    gPeerSetReadyOnAuth = TRUE;
    gPeerAutoHandshake = TRUE;
    AdspPlatformOps ops = makeOps();
    CHECK(bootArgsStoreInit("piano-adsp=3", "") == TRUE);
    adsp_bind_ops(&ops);
    CHECK(adsp_init() == TRUE);

    /* Sleep enter/exit toggles ADSP_QUIET_SLEEP and drops proxy votes. */
    CHECK(adsp_sleep_enter(100u) == 0);
    AdspHealthSnapshot h = {};
    CHECK(adsp_get_health(&h) == TRUE);
    CHECK((h.quietMask & ADSP_QUIET_SLEEP) != 0u);
    AdspPasSummary ps = {};
    CHECK(adsp_get_pas_results(&ps) == TRUE);
    CHECK(ps.proxyVotesHeld == FALSE);
    adsp_sleep_exit();
    CHECK(adsp_get_health(&h) == TRUE);
    CHECK((h.quietMask & ADSP_QUIET_SLEEP) == 0u);

    /* Trigger fatal SMP2P bit -> fail-closed latch + crash reason item 423 + no auto-restart. */
    setFakeSmp2pInBits(ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_FATAL);
    CHECK(adsp_poll() == FALSE);
    CHECK(adsp_get_health(&h) == TRUE);
    CHECK(h.fatal == TRUE && h.fatalReports == 1u && h.dspUp == FALSE && h.linkGeneration >= 1u);
    CHECK((h.quietMask & ADSP_QUIET_FATAL) != 0u);
    CHECK(std::strcmp(h.crashReason, "subsystem_fatal_lpass_test") == 0);
    CHECK(adspHealthIsUsable(&h) == FALSE);

    /* Auto-restart refused! */
    CHECK(adsp_init() == FALSE);
    CHECK(adsp_get_health(&h) == TRUE);
    CHECK(h.fatal == TRUE && h.fatalReports == 1u);
    CHECK(adspHealthIsUsable(&h) == FALSE);

    /* Sleep exit preserves ADSP_QUIET_FATAL. */
    CHECK(adsp_sleep_enter(100u) == 0);
    adsp_sleep_exit();
    CHECK(adsp_get_health(&h) == TRUE);
    CHECK((h.quietMask & ADSP_QUIET_SLEEP) == 0u && (h.quietMask & ADSP_QUIET_FATAL) != 0u);
}

int main(void)
{
    buildSyntheticMdt(gFakeDtbElf, sizeof(gFakeDtbElf));
    buildSyntheticMdt(gFakeAdspElf, sizeof(gFakeAdspElf));
    bindFakeScm();

    testStage0Inert();
    testStage1ReadOnlySurvey();
    testStopParamExactHalts();
    testFullBringupPasHandoverAndGlink();
    testQrtrServLocAndBroker();
    testPmicGlinkAltModeUcsiServReg();
    testFailClosedFatalAndSleep();

    adsp_reset();
    adsp_bind_ops(0);
    qcomScmSetOps(0);

    if (gFailures != 0) {
        std::fprintf(stderr, "adsp_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("adsp_test: PASS: %d checks\n", gChecks);
    return 0;
}
