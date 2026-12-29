/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ufs_storage_test.cpp — host tests for L3 UfsStorage.
 *
 * Covers:
 *   - STORAGE-001 geometry, batching thresholds, Auto-Hibern8 detection, cache-then-FUA.
 *   - 31+1 slot pool exhaustion and recovery slot availability (counts 1..32).
 *   - STORAGE-002 snapshot-before-give regression (single + repeated multi-completion).
 *   - Dual-boot LUN0 GPT parser (valid/corrupted geometry, CRC-32) and UfsWriteGuard.
 *   - Full C ABI: stages 0/1/2/3, publish modes 0/1/2, write switch, explicit windows.
 */
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsStorageInternal.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "ufs/QcomUfsHc.h"
#include "QcomSocConfig.h"
#include "UfsHwAdapter.h"
#include "arbiter/QcomBusArbiter.h"

#include <stdio.h>
#include <string.h>

using namespace piano::ufs;

static int gChecks = 0;
static int gFailures = 0;

static void checkFailed(const char *file, int line, const char *expr)
{
    ++gFailures;
    printf("FAIL %s:%d: %s\n", file, line, expr);
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++gChecks;                                                               \
        if (!(cond)) {                                                           \
            checkFailed(__FILE__, __LINE__, #cond);                              \
        }                                                                        \
    } while (0)

#define CHECK_EQ_U64(actual, expected)                                           \
    do {                                                                         \
        ++gChecks;                                                               \
        const UINT64 a_ = (UINT64)(actual);                                      \
        const UINT64 e_ = (UINT64)(expected);                                    \
        if (a_ != e_) {                                                          \
            ++gFailures;                                                         \
            printf("FAIL %s:%d: %s = %llu, expected %llu\n", __FILE__, __LINE__, \
                   #actual, (unsigned long long)a_, (unsigned long long)e_);     \
        }                                                                        \
    } while (0)

/* ---------------------------------------------------------------------------------------
 * Synthetic 4 KiB LUN0 GPT image (built in memory; no binary fixtures).
 * --------------------------------------------------------------------------------------- */
static const UINT32 kImageBlocks = 2048u;
static UINT8 gImage[kImageBlocks * 4096u];
static UINT8 gScratch[kUfsGptScratchBytes];
static UfsGptLayout gLayout;
static UfsWriteGuard gGuard;

struct TestPartition {
    const char *name;
    UINT64 first;
    UINT64 last;
};

static const TestPartition kParts[] = {
    {"boot_a", 10u, 29u},
    {"super", 30u, 99u},
    {"persist", 100u, 129u},
    {"windows", 130u, 199u},
    {"macos_apfs", 200u, 599u},
    {"userdata", 600u, 2038u},
};

static const TestPartition kPartsNoMac[] = {
    {"boot_a", 10u, 29u},
    {"super", 30u, 99u},
    {"persist", 100u, 129u},
    {"windows", 130u, 199u},
    {"userdata", 200u, 2038u},
};

static void putLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static void putLe64(UINT8 *p, UINT64 v)
{
    putLe32(p, (UINT32)v);
    putLe32(p + 4, (UINT32)(v >> 32));
}

static void buildGpt(UINT8 *img, UINT32 blocks, const TestPartition *parts, UINT32 nparts)
{
    memset(img, 0, (size_t)blocks * 4096u);
    UINT8 *hdr = img + 4096u;
    UINT8 *entries = img + 2u * 4096u;
    const UINT32 count = 128u;
    const UINT32 entryBytes = count * 128u;
    const UINT64 entriesLba = 2u;
    const UINT64 entryBlocks = entryBytes / 4096u;
    const UINT64 firstUsable = entriesLba + entryBlocks;
    const UINT64 lastUsable = (UINT64)blocks - 10u;
    const UINT64 backupLba = (UINT64)blocks - 1u;

    for (UINT32 i = 0u; i < nparts && i < count; ++i) {
        UINT8 *e = entries + i * 128u;
        for (UINT32 b = 0u; b < 16u; ++b) {
            e[b] = (UINT8)(0xA0u + i); /* non-zero type GUID */
        }
        putLe64(e + 32, parts[i].first);
        putLe64(e + 40, parts[i].last);
        const UINT32 len = (UINT32)strlen(parts[i].name);
        for (UINT32 c = 0u; c < 36u; ++c) {
            e[56u + 2u * c] = (c < len) ? (UINT8)parts[i].name[c] : 0u;
            e[57u + 2u * c] = 0u;
        }
    }

    memcpy(hdr, "EFI PART", 8u);
    putLe32(hdr + 8, 0x00010000u);
    putLe32(hdr + 12, 92u);
    putLe32(hdr + 16, 0u);
    putLe32(hdr + 20, 0u);
    putLe64(hdr + 24, 1u);
    putLe64(hdr + 32, backupLba);
    putLe64(hdr + 40, firstUsable);
    putLe64(hdr + 48, lastUsable);
    for (UINT32 b = 0u; b < 16u; ++b) {
        hdr[56u + b] = (UINT8)(0x10u + b);
    }
    putLe64(hdr + 72, entriesLba);
    putLe32(hdr + 80, count);
    putLe32(hdr + 84, 128u);
    putLe32(hdr + 88, ufsCrc32(entries, entryBytes));
    putLe32(hdr + 16, ufsGptHeaderCrc(hdr, 92u));
}

static void fixHeaderCrc(UINT8 *img)
{
    UINT8 *hdr = img + 4096u;
    const UINT32 headerSize = ufsLe32(hdr + 12);
    putLe32(hdr + 16, 0u);
    putLe32(hdr + 16, ufsGptHeaderCrc(hdr, headerSize));
}

static void fixEntriesCrc(UINT8 *img)
{
    UINT8 *hdr = img + 4096u;
    putLe32(hdr + 88, ufsCrc32(img + 2u * 4096u, 128u * 128u));
    fixHeaderCrc(img);
}

struct FakeDisk {
    UINT8 *image;
    UINT32 blocks;
    UINT32 readCalls;
    BOOL fail;
};

static BOOL fakeRead4k(VOID *ctx, UINT32 lun, UINT64 lba, UINT32 blocks, UINT8 *buf)
{
    FakeDisk *d = (FakeDisk *)ctx;
    ++d->readCalls;
    if (d->fail || lun != 0u || buf == 0 || blocks == 0u) {
        return (BOOL)0;
    }
    if (lba >= (UINT64)d->blocks || (UINT64)blocks > (UINT64)d->blocks - lba) {
        return (BOOL)0;
    }
    memcpy(buf, d->image + (size_t)lba * 4096u, (size_t)blocks * 4096u);
    return (BOOL)1;
}

static void dummyCallback(VOID *ctx, INT32 status, UINT32 ocs, BOOL live)
{
    (void)ctx;
    (void)status;
    (void)ocs;
    (void)live;
}

/* ---------------------------------------------------------------------------------------
 * STORAGE-001: geometry, batch chunking, Auto-Hibern8, cache-then-FUA.
 * --------------------------------------------------------------------------------------- */
static void testGeometryAndPolicy()
{
    static_assert(kMaxPrds == 256u, "256 PRDT entries");
    static_assert(kUcdStride == 8192u, "UCD stride 8 KiB");
    static_assert(kDataOffset == 12288u, "data offset 12 KiB");
    static_assert(kUtrdSize == 32u, "UTRD is 32 bytes");
    static_assert(kPrdtOffset == 512u, "PRDT at UCD+512");
    static_assert(kPrdEntrySize == 16u, "PRD entry is 16 bytes");
    static_assert(kSectorBytes == 4096u, "4 KiB sectors");
    static_assert(kPrdtOffset + kMaxPrds * kPrdEntrySize <= kUcdStride, "PRDT fits UCD");
    static_assert(kDataOffset >= kUcdStride, "data after UCD");
    static_assert(kUcdStride % 4096u == 0u && kDataOffset % 4096u == 0u, "4K aligned");
    static_assert(kPrdtOffset % 16u == 0u && kUtrdSize % 32u == 0u, "descriptor alignment");

    CHECK_EQ_U64(ufsBatchChunkBlocks(0u), 0u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(1u), 1u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(256u), 256u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(257u), 128u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(1024u), 128u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(1025u), 256u);
    CHECK_EQ_U64(ufsBatchChunkBlocks(2048u), 256u);

    /* Auto-Hibern8 unexpected UHES|UHXS (0x60) detector. */
    CHECK(ufsAutoHibern8Error(0x60u, TRUE, FALSE) == TRUE);
    CHECK(ufsAutoHibern8Error(0x20u, TRUE, FALSE) == TRUE);
    CHECK(ufsAutoHibern8Error(0x40u, TRUE, FALSE) == TRUE);
    CHECK(ufsAutoHibern8Error(0x60u, TRUE, TRUE) == FALSE);
    CHECK(ufsAutoHibern8Error(0x60u, FALSE, FALSE) == FALSE);
    CHECK(ufsAutoHibern8Error(kUfsIrqUtrcs, TRUE, FALSE) == FALSE);
    CHECK(ufsAutoHibern8Error(kUfsIrqFatal, TRUE, FALSE) == FALSE);

    /* Cache-then-FUA: new-page writes never set FUA; flush drains the LUN first. */
    const UfsWritePolicy normal = ufsWritePolicy(FALSE);
    CHECK(normal.fua == FALSE);
    CHECK(normal.syncCacheFirst == FALSE);
    const UfsWritePolicy flush = ufsWritePolicy(TRUE);
    CHECK(flush.fua == TRUE);
    CHECK(flush.syncCacheFirst == TRUE);

    UINT8 cdb[10];
    ufsBuildSyncCache10Cdb(cdb);
    CHECK(cdb[0] == kUfsScsiSynchronizeCache10);
    for (UINT32 i = 1u; i < 10u; ++i) {
        CHECK(cdb[i] == 0u);
    }
    ufsBuildRw10Cdb(cdb, TRUE, normal.fua, 0x00123456u, 0x0040u);
    CHECK(cdb[0] == kUfsScsiWrite10);
    CHECK(cdb[1] == 0u);
    CHECK(cdb[2] == 0x00u && cdb[3] == 0x12u && cdb[4] == 0x34u && cdb[5] == 0x56u);
    CHECK(cdb[7] == 0x00u && cdb[8] == 0x40u);
    ufsBuildRw10Cdb(cdb, TRUE, flush.fua, 0x00123456u, 0x0040u);
    CHECK(cdb[0] == kUfsScsiWrite10);
    CHECK((cdb[1] & kUfsCdbFuaBit) != 0u);
    ufsBuildRw10Cdb(cdb, FALSE, TRUE, 0x00123456u, 0x0040u);
    CHECK(cdb[0] == kUfsScsiRead10);
    CHECK((cdb[1] & kUfsCdbFuaBit) == 0u); /* FUA only on writes */
}

/* ---------------------------------------------------------------------------------------
 * 31+1 slot pool and engine exhaustion.
 * --------------------------------------------------------------------------------------- */
static void testSlotPool()
{
    UfsSlotPool pool;
    pool.init(32u);
    CHECK(pool.totalCount() == 32u);
    CHECK(pool.poolCount() == 31u);
    CHECK(pool.recoverySlot == 31u);
    CHECK(pool.freeCount() == 31u);
    CHECK(pool.isIdle() == TRUE);
    CHECK(pool.isRecoverySlot(31u) == TRUE);
    CHECK(pool.isRecoverySlot(0u) == FALSE);

    UINT32 slots[32];
    for (UINT32 i = 0u; i < 31u; ++i) {
        const INT32 s = pool.tryAlloc();
        CHECK(s >= 0);
        CHECK((UINT32)s == i);
        slots[i] = (UINT32)s;
    }
    CHECK(pool.freeCount() == 0u);
    CHECK(pool.tryAlloc() == -1); /* all 31 data slots held */
    CHECK(pool.isIdle() == FALSE);
    CHECK(pool.recoverySlot == 31u);
    CHECK(pool.isRecoverySlot(31u) == TRUE);
    CHECK(pool.tryTakeRecovery() == 31); /* recovery slot still available */
    CHECK(pool.tryTakeRecovery() == -1);
    CHECK(pool.give(31u) == FALSE); /* recovery slot is not in the normal pool */
    CHECK(pool.giveRecovery() == TRUE);
    CHECK(pool.giveRecovery() == FALSE);
    CHECK(pool.give(slots[0]) == TRUE);
    CHECK(pool.give(slots[0]) == FALSE);
    CHECK(pool.tryAlloc() == (INT32)slots[0]);

    /* Batch allocation is atomic all-or-nothing. */
    pool.init(32u);
    UINT32 batch[8];
    CHECK(pool.tryAllocBatch(0u, batch) == FALSE);
    CHECK(pool.tryAllocBatch(8u, batch) == TRUE);
    for (UINT32 i = 0u; i < 8u; ++i) {
        CHECK(batch[i] == i);
    }
    CHECK(pool.freeCount() == 23u);
    CHECK(pool.tryAllocBatch(24u, batch) == FALSE);
    CHECK(pool.freeCount() == 23u);
    CHECK(pool.tryAllocBatch(8u, batch) == TRUE);
    CHECK(pool.busy == 16u);
    CHECK(pool.peak == 16u);

    /* Counts 1..32 are all handled cleanly. */
    for (UINT32 n = 1u; n <= 32u; ++n) {
        pool.init(n);
        CHECK(pool.totalCount() == n);
        CHECK(pool.poolCount() == ((n > 1u) ? (n - 1u) : 1u));
        const UINT32 dataSlots = pool.poolCount();
        for (UINT32 i = 0u; i < dataSlots; ++i) {
            CHECK(pool.tryAlloc() >= 0);
        }
        CHECK(pool.tryAlloc() == -1);
        if (n > 1u) {
            CHECK(pool.recoverySlot == n - 1u);
            CHECK(pool.tryTakeRecovery() == (INT32)(n - 1u));
            CHECK(pool.giveRecovery() == TRUE);
        } else {
            CHECK(pool.recoverySlot == 0u);
            CHECK(pool.give(0u) == TRUE);
            CHECK(pool.tryTakeRecovery() == 0);
            CHECK(pool.giveRecovery() == TRUE);
        }
    }

    /* Engine: 31 submits fill 0..30; the 32nd fails; the recovery slot still works. */
    static UfsAsyncEngine engine;
    engine.init(32u);
    for (UINT32 i = 0u; i < 31u; ++i) {
        CHECK(engine.submit(dummyCallback, 0, i, 0u, 1000u) == (INT32)i);
    }
    CHECK(engine.activeCount() == 31u);
    CHECK(engine.outstandingMask() == 0x7FFFFFFFu);
    CHECK(engine.submit(dummyCallback, 0, 31u, 0u, 1000u) == -1);
    CHECK(engine.submitRecovery(dummyCallback, 0, 31u, 0u, 1000u) == 31);
    CHECK(engine.submitRecovery(dummyCallback, 0, 30u, 0u, 1000u) == -1);
    CHECK(engine.outstandingMask() == 0xFFFFFFFFu);
    CHECK(engine.slotActive(31u) == TRUE);
    CHECK(engine.complete(31u, kUfsAsyncOk, 0u, FALSE) == TRUE);
    CHECK(engine.slotActive(31u) == FALSE);
    CHECK(engine.activeCount() == 31u);
    CHECK(engine.submit(dummyCallback, 0, 31u, 0u, 1000u) == -1); /* still exhausted */
    CHECK(engine.pool().recoveryHeld == FALSE);
    CHECK(engine.complete(0u, kUfsAsyncOk, 0u, FALSE) == TRUE);
    CHECK(engine.activeCount() == 30u);
    CHECK(engine.submit(dummyCallback, 0, 0u, 0u, 1000u) == 0);

    /* Caller-held slots via tryAllocBatch + submitHeldSlot. */
    engine.init(32u);
    UINT32 held[4];
    CHECK(engine.pool().tryAllocBatch(4u, held) == TRUE);
    for (UINT32 i = 0u; i < 4u; ++i) {
        CHECK(held[i] == i);
        CHECK(engine.submitHeldSlot(held[i], dummyCallback, 0, held[i], 0u, 1000u) == TRUE);
    }
    CHECK(engine.activeCount() == 4u);
    CHECK(engine.submitHeldSlot(0u, dummyCallback, 0, 0u, 0u, 1000u) == FALSE); /* already active */
    CHECK(engine.completeMask(0x0Fu, kUfsAsyncOk, 0u, FALSE) == 4u);
    CHECK(engine.activeCount() == 0u);
    CHECK(engine.pool().isIdle() == TRUE);
}

/* ---------------------------------------------------------------------------------------
 * STORAGE-002: snapshot callback+ctx BEFORE giving the slot back.
 * --------------------------------------------------------------------------------------- */
struct SnapCtx {
    UfsAsyncEngine *engine;
    UINT32 slot;
    int id;
    int deliveredId;
    INT32 deliveredStatus;
    UINT32 deliveredOcs;
    BOOL deliveredLive;
    SnapCtx *next;
    int reallocSlot;
    int reallocCalls;
};

static void snapCallback(VOID *ctx, INT32 status, UINT32 ocs, BOOL live)
{
    SnapCtx *c = (SnapCtx *)ctx;
    c->deliveredId = c->id;
    c->deliveredStatus = status;
    c->deliveredOcs = ocs;
    c->deliveredLive = live;
    if (c->next != 0) {
        /* Immediately re-allocate the just-freed slot and overwrite its cb/ctx while
         * this delivery is still running (the STORAGE-002 use-after-give hazard). */
        c->next->deliveredId = -1;
        c->reallocSlot = c->engine->submit(snapCallback, c->next, c->slot, 0u, 1000u);
        ++c->reallocCalls;
    }
}

static void testStorage002Single()
{
    static UfsAsyncEngine engine;
    static SnapCtx first;
    static SnapCtx second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));

    engine.init(32u);
    first.engine = &engine;
    first.slot = 0u;
    first.id = 7;
    first.next = &second;
    second.engine = &engine;
    second.slot = 0u;
    second.id = 8;
    second.next = 0;

    CHECK(engine.submit(snapCallback, &first, 0u, 0u, 1000u) == 0);
    for (UINT32 i = 1u; i < 31u; ++i) {
        CHECK(engine.submit(dummyCallback, 0, i, 0u, 1000u) == (INT32)i);
    }
    CHECK(engine.activeCount() == 31u);

    CHECK(engine.complete(0u, kUfsAsyncOk, 0u, FALSE) == TRUE);
    /* Delivered callback saw its own snapshotted ctx, not the re-submitted one. */
    CHECK(first.deliveredId == 7);
    CHECK(first.deliveredStatus == kUfsAsyncOk);
    CHECK(first.deliveredOcs == 0u);
    CHECK(first.deliveredLive == FALSE);
    CHECK(first.reallocCalls == 1);
    CHECK(first.reallocSlot == 0); /* the just-freed slot was immediately reclaimed */
    CHECK(engine.slotActive(0u) == TRUE);
    CHECK(engine.slotState(0u)->cb == snapCallback);
    CHECK(engine.slotState(0u)->ctx == &second);
    CHECK(engine.activeCount() == 31u);
    CHECK(engine.completedCount() == 1u);

    /* Second delivery still reaches the second ctx (the first delivery did not
     * corrupt the slot state it re-allocated). */
    CHECK(engine.complete(0u, kUfsAsyncIoError, kUfsOcsInvalid, TRUE) == TRUE);
    CHECK(second.deliveredId == 8);
    CHECK(second.deliveredStatus == kUfsAsyncIoError);
    CHECK(second.deliveredOcs == kUfsOcsInvalid);
    CHECK(second.deliveredLive == TRUE);
    CHECK(second.reallocCalls == 0);
    CHECK(engine.slotActive(0u) == FALSE);
    CHECK(engine.activeCount() == 30u);
    CHECK(engine.completedCount() == 2u);
}

static void testStorage002Multi()
{
    static UfsAsyncEngine engine;
    static SnapCtx chain[4][4];
    memset(chain, 0, sizeof(chain));
    engine.init(32u);

    for (UINT32 s = 0u; s < 4u; ++s) {
        for (UINT32 r = 0u; r < 4u; ++r) {
            chain[r][s].engine = &engine;
            chain[r][s].slot = s;
            chain[r][s].id = (int)(r * 100u + s);
            chain[r][s].next = (r + 1u < 4u) ? &chain[r + 1u][s] : 0;
        }
        CHECK(engine.submit(snapCallback, &chain[0][s], s, 0u, 1000u) == (INT32)s);
    }

    for (UINT32 r = 0u; r < 4u; ++r) {
        CHECK(engine.completeMask(0x0Fu, kUfsAsyncOk, 0u, FALSE) == 4u);
        for (UINT32 s = 0u; s < 4u; ++s) {
            CHECK(chain[r][s].deliveredId == (int)(r * 100u + s));
            if (r + 1u < 4u) {
                CHECK(chain[r][s].reallocCalls == 1);
                CHECK(chain[r][s].reallocSlot == (int)s);
                CHECK(chain[r][s].next->deliveredId == -1);
                CHECK(engine.slotActive(s) == TRUE);
                CHECK(engine.slotState(s)->ctx == &chain[r + 1u][s]);
            } else {
                CHECK(chain[r][s].reallocCalls == 0);
                CHECK(engine.slotActive(s) == FALSE);
            }
        }
        CHECK(engine.activeCount() == ((r + 1u < 4u) ? 4u : 0u));
    }
    CHECK(engine.completedCount() == 16u);
}

/* ---------------------------------------------------------------------------------------
 * GPT parser.
 * --------------------------------------------------------------------------------------- */
static void testGptParser()
{
    FakeDisk disk;
    memset(&disk, 0, sizeof(disk));
    disk.image = gImage;
    disk.blocks = kImageBlocks;
    buildGpt(gImage, kImageBlocks, kParts, 6u);

    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == TRUE);
    CHECK(gLayout.valid == TRUE);
    CHECK(gLayout.headerSize == 92u);
    CHECK(gLayout.entryCount == 128u);
    CHECK(gLayout.entrySize == 128u);
    CHECK(gLayout.partitionCount == 6u);
    CHECK(gLayout.entriesLba == 2u);
    CHECK(gLayout.firstUsable == 6u);
    CHECK(gLayout.lastUsable == (UINT64)kImageBlocks - 10u);
    CHECK(gLayout.backupLba == (UINT64)kImageBlocks - 1u);
    CHECK(disk.readCalls == 2u); /* header + entries */

    const UfsGptPartition *p = ufsGptFindPartition(&gLayout, "macos_apfs");
    CHECK(p != 0);
    if (p != 0) {
        CHECK(p->firstLba == 200u);
        CHECK(p->lastLba == 599u);
    }
    p = ufsGptFindPartition(&gLayout, "BOOT_A"); /* case-insensitive exact match */
    CHECK(p != 0);
    if (p != 0) {
        CHECK(p->firstLba == 10u);
        CHECK(p->lastLba == 29u);
    }
    CHECK(ufsGptFindPartition(&gLayout, "boot") == 0); /* exact, not prefix */
    CHECK(ufsGptFindPartition(&gLayout, "macos_apf") == 0);

    CHECK(ufsPartitionNameDenied("boot_a") == TRUE);
    CHECK(ufsPartitionNameDenied("BOOT_A") == TRUE);
    CHECK(ufsPartitionNameDenied("windows") == TRUE);
    CHECK(ufsPartitionNameDenied("msftdata") == TRUE);
    CHECK(ufsPartitionNameDenied("win") == TRUE);
    CHECK(ufsPartitionNameDenied("macos_apfs") == FALSE);
    CHECK(ufsPartitionNameDenied("userdata") == FALSE);
    CHECK(ufsPartitionNameDenied(0) == FALSE);

    /* A read failure fails closed. */
    disk.fail = TRUE;
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);
    CHECK(gLayout.valid == FALSE);
    disk.fail = FALSE;

    /* Corrupted header CRC: data byte changed without updating the CRC. */
    buildGpt(gImage, kImageBlocks, kParts, 6u);
    gImage[4096u + 60u] ^= 0xFFu;
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);
    CHECK(gLayout.valid == FALSE);

    /* Corrupted header CRC field. */
    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(gImage + 4096u + 16u, ufsLe32(gImage + 4096u + 16u) ^ 1u);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    /* Corrupted entries CRC. */
    buildGpt(gImage, kImageBlocks, kParts, 6u);
    gImage[2u * 4096u + 5u] ^= 0x01u;
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    /* Header field validation (CRC recomputed so each check is reached). */
    UINT8 *hdr = gImage + 4096u;

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    gImage[4096u] = 'X';
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 8, 0x00010001u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 12, 91u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 12, 4097u);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 20, 1u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 24, 2u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 84, 64u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 80, 0u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe32(hdr + 80, 129u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 72, 1u);
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 40, 5u); /* firstUsable < entriesLba + entryBlocks */
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 48, 3u); /* lastUsable < firstUsable */
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 32, (UINT64)kImageBlocks - 10u); /* backup == lastUsable */
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 32, (UINT64)kImageBlocks - 6u); /* backup - lastUsable == 4, not > 4 */
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(hdr + 32, 0x100000000ULL); /* > READ(10) reach */
    fixHeaderCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    /* Partition bounds and overlap validation. */
    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(gImage + 2u * 4096u + 40u, (UINT64)kImageBlocks - 9u); /* last > lastUsable */
    fixEntriesCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(gImage + 2u * 4096u + 32u, 5u); /* first < firstUsable */
    fixEntriesCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);

    buildGpt(gImage, kImageBlocks, kParts, 6u);
    putLe64(gImage + 2u * 4096u + 128u + 32u, 25u); /* super starts inside boot_a */
    fixEntriesCrc(gImage);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == FALSE);
}

/* ---------------------------------------------------------------------------------------
 * Write guard.
 * --------------------------------------------------------------------------------------- */
static void installLayoutIntoGuard()
{
    ufsWriteGuardInit(&gGuard);
    gGuard.gpt = gLayout;
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_ACTIVE, TRUE);
}

static void testWriteGuard()
{
    FakeDisk disk;
    memset(&disk, 0, sizeof(disk));
    disk.image = gImage;
    disk.blocks = kImageBlocks;
    buildGpt(gImage, kImageBlocks, kParts, 6u);
    CHECK(ufsGptParse(fakeRead4k, &disk, gScratch, &gLayout) == TRUE);

    /* No window registered: even macos_apfs is denied. */
    installLayoutIntoGuard();
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "macos_apfs") == TRUE);
    CHECK(gGuard.windowCount == 1u);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "MACOS_APFS") == FALSE); /* duplicate */
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "does_not_exist") == FALSE);

    /* Strictly inside the whitelisted window. */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 200u, 1u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 201u, 398u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 200u, 400u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 599u, 1u) == TRUE);

    /* Boundary / outside-window writes. */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 199u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 199u, 2u) == FALSE); /* partially overlaps */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 599u, 2u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 600u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 200u, 401u) == FALSE);

    /* LUN != 0 is always refused. */
    CHECK(ufsWriteGuardCheck(&gGuard, 1u, 300u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 2u, 200u, 1u) == FALSE);

    /* Denylisted partitions (not in the window, and never registerable). */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 10u, 1u) == FALSE);  /* boot_a */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 30u, 1u) == FALSE);  /* super */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 100u, 1u) == FALSE); /* persist */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 130u, 1u) == FALSE); /* windows */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 130u, 70u) == FALSE);

    /* Primary GPT [0, firstUsable-1] and backup GPT [lastUsable+1, backupLba]. */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 0u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 1u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 2u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 0u, 6u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 5u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 5u, 2u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 2038u, 1u) == FALSE); /* userdata, no window */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 2039u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 2039u, 5u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 2047u, 1u) == FALSE);

    /* Empty and overflowing ranges. */
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 0u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 0xFFFFFFFFFFFFFFFFULL, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 0xFFFFFFFFFFFFFFFFULL, 2u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 0xFFFFFFFFFFFFFFFEULL, 2u) == FALSE);

    /* Stage and write-switch gates. */
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_INERT, TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_SURVEY, TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_INIT, TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_ACTIVE, FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
    ufsWriteGuardSetGates(&gGuard, PIANO_DRV_STAGE_ACTIVE, TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == TRUE);

    /* Invalid / missing GPT never authorizes. */
    {
        static UfsWriteGuard invalid;
        ufsWriteGuardInit(&invalid);
        ufsWriteGuardSetGates(&invalid, PIANO_DRV_STAGE_ACTIVE, TRUE);
        CHECK(ufsWriteGuardRegisterWindowByName(&invalid, "macos_apfs") == FALSE);
        CHECK(ufsWriteGuardRegisterWindowRange(&invalid, "macos_root", 650u, 700u) == FALSE);
        CHECK(ufsWriteGuardCheck(&invalid, 0u, 300u, 1u) == FALSE);
    }

    /* Explicit manifest window inside a non-denylisted partition (userdata). */
    installLayoutIntoGuard();
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_root", 650u, 700u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 650u, 1u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 700u, 1u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 650u, 51u) == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 649u, 1u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 700u, 2u) == FALSE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 600u, 1u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_root", 650u, 700u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_root2", 700u, 750u) == FALSE);

    /* Windows overlapping denylisted partitions / spanning partitions / GPT areas. */
    installLayoutIntoGuard();
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_bad", 190u, 210u) == FALSE); /* windows + macos_apfs */
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_bad", 20u, 40u) == FALSE);   /* boot_a + super */
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_boot", 10u, 29u) == FALSE);  /* inside boot_a */
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_gpt", 0u, 10u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_gpt", 2039u, 2040u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowRange(&gGuard, "macos_rev", 300u, 200u) == FALSE);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "boot_a") == FALSE);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "persist") == FALSE);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "windows") == FALSE);
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "super") == FALSE);
    CHECK(gGuard.windowCount == 0u);

    /* Write-check defense in depth: a window that overlaps a denylisted partition
     * (GPT mutated after registration) is refused at write time. */
    installLayoutIntoGuard();
    CHECK(ufsWriteGuardRegisterWindowByName(&gGuard, "macos_apfs") == TRUE);
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == TRUE);
    {
        const UINT32 savedCount = gGuard.gpt.partitionCount;
        UfsGptPartition *extra = &gGuard.gpt.partitions[savedCount];
        memset(extra, 0, sizeof(*extra));
        extra->name[0] = 'p'; extra->name[1] = 'e'; extra->name[2] = 'r';
        extra->name[3] = 's'; extra->name[4] = 'i'; extra->name[5] = 's';
        extra->name[6] = 't'; extra->name[7] = 0;
        extra->firstLba = 200u;
        extra->lastLba = 599u;
        gGuard.gpt.partitionCount = savedCount + 1u;
        CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
        gGuard.gpt.partitionCount = savedCount;
        CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == TRUE);
    }

    /* Mutating the window's container to a denied name also refuses at write time. */
    gGuard.gpt.partitions[4].name[0] = 'b';
    gGuard.gpt.partitions[4].name[1] = 'o';
    gGuard.gpt.partitions[4].name[2] = 'o';
    gGuard.gpt.partitions[4].name[3] = 't';
    gGuard.gpt.partitions[4].name[4] = 0;
    CHECK(ufsWriteGuardCheck(&gGuard, 0u, 300u, 1u) == FALSE);
}

/* ---------------------------------------------------------------------------------------
 * Full C ABI driver test with a fake UFSHCI register file and a synthetic GPT disk.
 * --------------------------------------------------------------------------------------- */
struct FakeRegs {
    UINT32 regs[0x3000u / 4u];
    UINT32 reads;
    UINT32 writes;
};

static UINT32 fakeRd32(VOID *ctx, UINT32 offset)
{
    FakeRegs *r = (FakeRegs *)ctx;
    ++r->reads;
    if (offset >= 0x3000u) {
        return 0u;
    }
    return r->regs[offset >> 2];
}

static VOID fakeWr32(VOID *ctx, UINT32 offset, UINT32 value)
{
    FakeRegs *r = (FakeRegs *)ctx;
    ++r->writes;
    if (offset >= 0x3000u) {
        return;
    }
    r->regs[offset >> 2] = value;
}

struct FakePlatform {
    FakeRegs regs;
    FakeDisk disk;
    UINT32 setListBaseCalls;
    UINT32 enableIrqCalls;
    UINT32 read4kCalls;
    UINT64 lastUtrBase;
    UINT64 lastUtmrBase;
    UINT32 lastIntid;
    BOOL setListBaseOk;
    BOOL enableIrqOk;
};

static BOOL fakePlatformRead4k(VOID *ctx, UINT32 lun, UINT64 lba, UINT32 blocks, UINT8 *buf)
{
    FakePlatform *p = (FakePlatform *)ctx;
    ++p->read4kCalls;
    return fakeRead4k(&p->disk, lun, lba, blocks, buf);
}

static BOOL fakeSetListBase(VOID *ctx, UINT64 utrBasePa, UINT64 utmrBasePa)
{
    FakePlatform *p = (FakePlatform *)ctx;
    ++p->setListBaseCalls;
    p->lastUtrBase = utrBasePa;
    p->lastUtmrBase = utmrBasePa;
    return p->setListBaseOk;
}

static BOOL fakeEnableIrq(VOID *ctx, UINT32 intid)
{
    FakePlatform *p = (FakePlatform *)ctx;
    ++p->enableIrqCalls;
    p->lastIntid = intid;
    return p->enableIrqOk;
}

static void platformInit(FakePlatform *p, const TestPartition *parts, UINT32 nparts)
{
    memset(p, 0, sizeof(*p));
    p->regs.regs[QCOM_UFS_REG_CAP >> 2] = 31u; /* NUTRS=31 -> 32 transfer slots */
    p->regs.regs[QCOM_UFS_REG_VER >> 2] = 0x00000400u;
    p->regs.regs[QCOM_UFS_REG_HCS >> 2] = 0x0000000Fu;
    p->regs.regs[QCOM_UFS_REG_HCE >> 2] = 0u;
    p->disk.image = gImage;
    p->disk.blocks = kImageBlocks;
    p->setListBaseOk = TRUE;
    p->enableIrqOk = TRUE;
    buildGpt(gImage, kImageBlocks, parts, nparts);
}

static void platformOpsInit(FakePlatform *p, UfsPlatformOps *ops, BOOL withRead4k,
                            BOOL withListBase, BOOL withIrq)
{
    memset(ops, 0, sizeof(*ops));
    ops->hcIo.ctx = &p->regs;
    ops->hcIo.rd32 = fakeRd32;
    ops->hcIo.wr32 = fakeWr32;
    ops->read4k = withRead4k ? fakePlatformRead4k : 0;
    ops->setListBase = withListBase ? fakeSetListBase : 0;
    ops->enableIrq = withIrq ? fakeEnableIrq : 0;
    ops->utrBasePa = 0x80000000ULL;
    ops->utmrBasePa = 0x80010000ULL;
    ops->timeoutUs = 1000u;
    ops->pollUs = 1u;
    ops->userCtx = p;
    ops->macosWindowName = "macos_apfs";
}

static void setArgs(const char *line)
{
    pianoBootArgsStoreReset();
    (void)pianoBootArgsStoreInit(line, "");
}

static void startDriver(FakePlatform *platform, UfsPlatformOps *ops)
{
    (void)platform;
    piano_ufs_storage_reset();
    piano_ufs_storage_bind_ops(ops);
    piano_ufs_storage_start();
}

static void testDriverStage0()
{
    FakePlatform platform;
    UfsPlatformOps ops;

    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(piano_ufs_storage_publish_mode() == PIANO_STORAGE_RAM_VOLATILE);
    CHECK(platform.regs.reads == 0u);
    CHECK(platform.regs.writes == 0u);
    CHECK(platform.read4kCalls == 0u);
    CHECK(platform.setListBaseCalls == 0u);
    CHECK(platform.enableIrqCalls == 0u);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);

    /* Explicit piano-ufs=0 with every other switch set: still zero MMIO/callbacks. */
    setArgs("piano-ufs=0 piano-ufs-mode=2 piano-ufs-write=1");
    piano_ufs_storage_start();
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_ufs_storage_publish_mode() == PIANO_STORAGE_RAM_VOLATILE);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(platform.regs.reads == 0u && platform.regs.writes == 0u);
    CHECK(platform.read4kCalls == 0u && platform.setListBaseCalls == 0u &&
          platform.enableIrqCalls == 0u);

    /* Out-of-range stage (> ACTIVE) falls back to INERT per the contract. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=4 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(platform.regs.reads == 0u && platform.regs.writes == 0u);
    CHECK(platform.read4kCalls == 0u && platform.enableIrqCalls == 0u);
}

static void testDriverStage1()
{
    FakePlatform platform;
    UfsPlatformOps ops;

    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(platform.regs.reads > 0u);
    CHECK(platform.regs.writes == 0u); /* read-only survey */
    CHECK(platform.read4kCalls >= 2u);  /* GPT header + entries */
    CHECK(platform.setListBaseCalls == 0u);
    CHECK(platform.enableIrqCalls == 0u);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 10u, 1u) == FALSE);

    const UfsDriverState *st = ufsStorageStateForTest();
    CHECK(st->probeOk == TRUE);
    CHECK(st->gptOk == TRUE);
    CHECK(st->guard.gpt.partitionCount == 6u);
    CHECK(st->guard.gpt.valid == TRUE);
    CHECK(st->windowOk == FALSE);
    CHECK(st->guard.windowCount == 0u);
    CHECK(st->guard.gpt.firstUsable == 6u);
    CHECK(st->guard.gpt.backupLba == (UINT64)kImageBlocks - 1u);
}

static void testDriverStage2()
{
    FakePlatform platform;
    UfsPlatformOps ops;

    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=2");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(platform.regs.writes > 0u); /* HCE enable */
    CHECK(platform.setListBaseCalls == 1u);
    CHECK(platform.lastUtrBase == 0x80000000ULL);
    CHECK(platform.lastUtmrBase == 0x80010000ULL);
    CHECK(platform.enableIrqCalls == 1u);
    CHECK(platform.lastIntid == 297u);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 10u, 1u) == FALSE);

    const UfsDriverState *st = ufsStorageStateForTest();
    CHECK(st->gicIntid == 297u);
    CHECK(st->gicSpi == 265u);
    CHECK(st->nutrs == 32u);
    CHECK(st->engine.slotCount() == 32u);
    CHECK(st->engine.pool().poolCount() == 31u);
    CHECK(st->engine.pool().recoverySlot == 31u);
    CHECK(st->engine.pool().freeCount() == 31u);
    CHECK(st->windowOk == FALSE);
    CHECK(st->guard.windowCount == 0u);

    /* Without setListBase callback, the driver programs the list base directly. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, FALSE, FALSE);
    setArgs("piano-ufs=2");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(platform.regs.regs[QCOM_UFS_REG_HCE >> 2] == 1u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTRLBA >> 2] == 0x80000000u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTRLBAU >> 2] == 0u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTMRLBA >> 2] == 0x80010000u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTMRLBAU >> 2] == 0u);

    /* Zero list bases: nothing is programmed. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    ops.utrBasePa = 0u;
    ops.utmrBasePa = 0u;
    setArgs("piano-ufs=2");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(platform.setListBaseCalls == 0u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTRLBA >> 2] == 0u);
    CHECK(platform.regs.regs[QCOM_UFS_REG_UTMRLBA >> 2] == 0u);
}

static void testDriverStage3()
{
    FakePlatform platform;
    UfsPlatformOps ops;

    /* All three publication modes at ACTIVE with the write switch on. */
    for (UINT32 mode = 0u; mode <= 2u; ++mode) {
        platformInit(&platform, kParts, 6u);
        platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
        char args[128];
        snprintf(args, sizeof(args), "piano-ufs=3 piano-ufs-mode=%u piano-ufs-write=1", mode);
        setArgs(args);
        startDriver(&platform, &ops);
        CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
        CHECK(piano_ufs_storage_publish_mode() == (PianoStoragePublishMode)mode);
        CHECK(piano_ufs_storage_write_enabled() == TRUE);

        const UfsDriverState *st = ufsStorageStateForTest();
        CHECK(st->windowOk == TRUE);
        CHECK(st->guard.windowCount == 1u);
        CHECK(st->engine.slotCount() == 32u);
        CHECK(st->engine.pool().poolCount() == 31u);
        CHECK(platform.enableIrqCalls == 1u && platform.lastIntid == 297u);
        CHECK(platform.setListBaseCalls == 1u);
        CHECK(platform.regs.writes > 0u);

        /* Strictly inside macos_apfs [200, 599] succeeds. */
        CHECK(piano_ufs_storage_check_write(0u, 200u, 1u) == TRUE);
        CHECK(piano_ufs_storage_check_write(0u, 200u, 400u) == TRUE);
        CHECK(piano_ufs_storage_check_write(0u, 599u, 1u) == TRUE);
        CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == TRUE);

        /* Boundaries and outside. */
        CHECK(piano_ufs_storage_check_write(0u, 199u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 199u, 2u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 599u, 2u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 600u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 200u, 401u) == FALSE);

        /* Denylisted partitions and LUN != 0. */
        CHECK(piano_ufs_storage_check_write(0u, 10u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 30u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 100u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 130u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(1u, 300u, 1u) == FALSE);

        /* Primary GPT, backup GPT, empty and overflowing ranges. */
        CHECK(piano_ufs_storage_check_write(0u, 0u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 1u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 2u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 0u, 6u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 5u, 2u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 2039u, 5u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 2047u, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 300u, 0u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 0xFFFFFFFFFFFFFFFFULL, 1u) == FALSE);
        CHECK(piano_ufs_storage_check_write(0u, 0xFFFFFFFFFFFFFFFFULL, 2u) == FALSE);
    }

    /* Stage 3 with piano-ufs-write=0 (or absent): window registers, writes denied. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=0");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(ufsStorageStateForTest()->windowOk == TRUE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);

    setArgs("piano-ufs=3");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);

    /* Explicit manifest window inside userdata [650, 700]. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    ops.macosWindowName = "macos_root";
    ops.macosWindowFirstLba = 650u;
    ops.macosWindowLastLba = 700u;
    setArgs("piano-ufs=3 piano-ufs-mode=1 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->windowOk == TRUE);
    CHECK(piano_ufs_storage_check_write(0u, 650u, 1u) == TRUE);
    CHECK(piano_ufs_storage_check_write(0u, 650u, 51u) == TRUE);
    CHECK(piano_ufs_storage_check_write(0u, 649u, 1u) == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 700u, 2u) == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 600u, 1u) == FALSE);

    /* Explicit window overlapping a denylisted partition: registration refused. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    ops.macosWindowName = "macos_bad";
    ops.macosWindowFirstLba = 20u; /* spans boot_a [10,29] and super [30,99] */
    ops.macosWindowLastLba = 40u;
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_ufs_storage_write_enabled() == TRUE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(ufsStorageStateForTest()->guard.windowCount == 0u);
    CHECK(piano_ufs_storage_check_write(0u, 25u, 1u) == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 35u, 1u) == FALSE);

    /* Explicit window inside the denylisted boot_a partition: refused. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    ops.macosWindowName = "macos_boot";
    ops.macosWindowFirstLba = 10u;
    ops.macosWindowLastLba = 29u;
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 10u, 1u) == FALSE);

    /* Default window name is denylisted (boot_a): refused. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    ops.macosWindowName = "boot_a";
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 10u, 1u) == FALSE);

    /* GPT without macos_apfs: no window, all writes denied. */
    platformInit(&platform, kPartsNoMac, 5u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->gptOk == TRUE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 200u, 1u) == FALSE);

    /* No read4k: no GPT, no window, all writes denied. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, FALSE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->gptOk == FALSE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);

    /* Corrupted GPT at stage 3: fail closed. */
    platformInit(&platform, kParts, 6u);
    gImage[4096u + 60u] ^= 0xFFu; /* header CRC no longer matches */
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->gptOk == FALSE);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);

    /* Reset is software-only: back to INERT, zero new MMIO/callback traffic. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=1");
    startDriver(&platform, &ops);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == TRUE);
    const UINT32 writesBefore = platform.regs.writes;
    const UINT32 readsBefore = platform.regs.reads;
    const UINT32 read4kBefore = platform.read4kCalls;
    const UINT32 listBaseBefore = platform.setListBaseCalls;
    const UINT32 irqBefore = platform.enableIrqCalls;
    piano_ufs_storage_reset();
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(piano_ufs_storage_publish_mode() == PIANO_STORAGE_RAM_VOLATILE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);
    CHECK(platform.regs.writes == writesBefore);
    CHECK(platform.regs.reads == readsBefore);
    CHECK(platform.read4kCalls == read4kBefore);
    CHECK(platform.setListBaseCalls == listBaseBefore);
    CHECK(platform.enableIrqCalls == irqBefore);

    /* bind_ops(NULL) then start: no platform access, SURVEY still reports the stage. */
    piano_ufs_storage_bind_ops(0);
    setArgs("piano-ufs=1");
    piano_ufs_storage_start();
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(ufsStorageStateForTest()->probeOk == FALSE);
    CHECK(ufsStorageStateForTest()->gptOk == FALSE);
    CHECK(platform.regs.writes == writesBefore);
    CHECK(platform.regs.reads == readsBefore);
    CHECK(platform.read4kCalls == read4kBefore);
}

/* ---------------------------------------------------------------------------------------
 * UfsHwAdapter: mapped UFSHCI window MMIO bounds/alignment, SMMU SID/bank allowance and
 * the 4 KiB device-page DMA span contract (16 KiB CPU pages).
 * --------------------------------------------------------------------------------------- */
struct FakeHwWindow {
    UINT8 bytes[0x3000u];
};
static FakeHwWindow gHwWindow;

static void testHwAdapter()
{
    UfsHwAdapter adapter;
    adapter.reset();
    CHECK(adapter.windowBound == FALSE);
    CHECK(adapter.dmaBound == FALSE);
    memset(&gHwWindow, 0, sizeof(gHwWindow));

    UfsPlatformOps ops;
    memset(&ops, 0xAA, sizeof(ops));
    CHECK(adapter.fillPlatformOps(&ops) == FALSE); /* unbound window refused */

    /* Window validation: NULL, short, wrong physical base. */
    CHECK(adapter.bindWindow(0, (UINT32)QCOM_SOC_UFS_MEM_SIZE, QCOM_SOC_UFS_MEM_BASE) == FALSE);
    CHECK(adapter.bindWindow(gHwWindow.bytes, (UINT32)(QCOM_SOC_UFS_MEM_SIZE - 4u),
                             QCOM_SOC_UFS_MEM_BASE) == FALSE);
    CHECK(adapter.bindWindow(gHwWindow.bytes, (UINT32)QCOM_SOC_UFS_MEM_SIZE,
                             QCOM_SOC_UFS_MEM_BASE + 0x1000u) == FALSE);
    CHECK(adapter.windowBound == FALSE);

    CHECK(adapter.bindWindow(gHwWindow.bytes, (UINT32)QCOM_SOC_UFS_MEM_SIZE,
                             QCOM_SOC_UFS_MEM_BASE) == TRUE);
    CHECK(adapter.windowBound == TRUE);
    CHECK(adapter.window.physBase == QCOM_SOC_UFS_MEM_BASE);
    CHECK(adapter.window.mmioBytes == (UINT32)QCOM_SOC_UFS_MEM_SIZE);

    CHECK(adapter.fillPlatformOps(&ops) == TRUE);
    CHECK(ops.hcIo.rd32 != 0 && ops.hcIo.wr32 != 0);
    CHECK(ops.hcIo.ctx == (VOID *)&adapter);
    CHECK(ops.utrBasePa == 0u && ops.utmrBasePa == 0u);

    /* Valid aligned 32-bit accesses. */
    ops.hcIo.wr32(ops.hcIo.ctx, QCOM_UFS_REG_HCE, 0x12345678u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE) == 0x12345678u);
    ops.hcIo.wr32(ops.hcIo.ctx, 0x2FFCu, 0xA5A5A5A5u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, 0x2FFCu) == 0xA5A5A5A5u);

    /* Misaligned offsets: read returns 0, write is a no-op. */
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE + 1u) == 0u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE + 2u) == 0u);
    ops.hcIo.wr32(ops.hcIo.ctx, QCOM_UFS_REG_HCE + 1u, 0xFFFFFFFFu);
    ops.hcIo.wr32(ops.hcIo.ctx, QCOM_UFS_REG_HCE + 2u, 0u);
    ops.hcIo.wr32(ops.hcIo.ctx, QCOM_UFS_REG_HCE + 3u, 0u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE) == 0x12345678u);

    /* Out-of-bounds offsets: read returns 0, write is a no-op. */
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, (UINT32)QCOM_SOC_UFS_MEM_SIZE) == 0u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, (UINT32)QCOM_SOC_UFS_MEM_SIZE - 2u) == 0u);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, 0xFFFFFFFFu) == 0u);
    ops.hcIo.wr32(ops.hcIo.ctx, (UINT32)QCOM_SOC_UFS_MEM_SIZE, 0xDEADBEEFu);
    ops.hcIo.wr32(ops.hcIo.ctx, 0xFFFFFFFFu, 0xDEADBEEFu);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, 0x2FFCu) == 0xA5A5A5A5u);

    /* Reset unbinds: stale callbacks become safe no-ops. */
    const UINT32 hceBefore = ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE);
    adapter.reset();
    CHECK(adapter.windowBound == FALSE);
    CHECK(ops.hcIo.rd32(ops.hcIo.ctx, QCOM_UFS_REG_HCE) == 0u);
    ops.hcIo.wr32(ops.hcIo.ctx, QCOM_UFS_REG_HCE, 0xFFFFFFFFu);
    UINT32 hceRaw = 0u;
    memcpy(&hceRaw, gHwWindow.bytes + QCOM_UFS_REG_HCE, sizeof(hceRaw));
    CHECK(hceRaw == hceBefore);

    /* SMMU SID 0x60 is allowed on banks 0/1 only; every other SID/bank is refused. */
    CHECK(qcomArbiterUfsBankAllowed(QCOM_ARBITER_PIANO_UFS_SID,
                                    QCOM_ARBITER_PIANO_UFS_BANK_0) == TRUE);
    CHECK(qcomArbiterUfsBankAllowed(QCOM_ARBITER_PIANO_UFS_SID,
                                    QCOM_ARBITER_PIANO_UFS_BANK_1) == TRUE);
    CHECK(qcomArbiterUfsBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, 2u) == FALSE);
    CHECK(qcomArbiterUfsBankAllowed(0x61u, QCOM_ARBITER_PIANO_UFS_BANK_0) == FALSE);
    CHECK(ufsHwSidBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, 0u) == TRUE);
    CHECK(ufsHwSidBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, 1u) == TRUE);
    CHECK(ufsHwSidBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, 2u) == FALSE);
    CHECK(ufsHwSidBankAllowed(0x5Fu, 0u) == FALSE);
    CHECK(ufsHwSidBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, 0xFFFFFFFFu) == FALSE);

    /* 4 KiB device-page DMA spans: valid even when not 16 KiB CPU-page aligned. */
    UfsHwDmaSpan utr;
    utr.physBase = 0x80004000ULL;
    utr.iovaBase = 0x80004000ULL;
    utr.bytes = 0x4000ULL;
    UfsHwDmaSpan utmr;
    utmr.physBase = 0x8000C000ULL;
    utmr.iovaBase = 0x8000C000ULL;
    utmr.bytes = 0x2000ULL;
    CHECK(ufsHwDmaSpanAllowed(&utr) == TRUE);
    CHECK(ufsHwDmaSpanAllowed(&utmr) == TRUE);
    CHECK(ufsHwDmaSpanAllowed(0) == FALSE);

    UfsHwDmaSpan bad = utr;
    bad.physBase = 0x80004100ULL;
    CHECK(ufsHwDmaSpanAllowed(&bad) == FALSE);
    bad = utr;
    bad.iovaBase = 0x80004080ULL;
    CHECK(ufsHwDmaSpanAllowed(&bad) == FALSE);
    bad = utr;
    bad.bytes = 0x1000ULL + 16u;
    CHECK(ufsHwDmaSpanAllowed(&bad) == FALSE);
    bad = utr;
    bad.bytes = 0u;
    CHECK(ufsHwDmaSpanAllowed(&bad) == FALSE);

    /* Both UTRL/UTMRL spans must pass; the physical bases feed UfsPlatformOps. */
    UfsHwAdapter dmaAdapter;
    dmaAdapter.reset();
    CHECK(dmaAdapter.bindDma(&utr, &utmr) == TRUE);
    CHECK(dmaAdapter.dmaBound == TRUE);
    CHECK(dmaAdapter.bindWindow(gHwWindow.bytes, (UINT32)QCOM_SOC_UFS_MEM_SIZE,
                                QCOM_SOC_UFS_MEM_BASE) == TRUE);
    UfsPlatformOps dops;
    memset(&dops, 0xAA, sizeof(dops));
    CHECK(dmaAdapter.fillPlatformOps(&dops) == TRUE);
    CHECK(dops.utrBasePa == utr.physBase);
    CHECK(dops.utmrBasePa == utmr.physBase);

    UfsHwDmaSpan badUtmr = utmr;
    badUtmr.physBase = 0x8000C100ULL;
    CHECK(dmaAdapter.bindDma(&utr, &badUtmr) == FALSE);
    CHECK(dmaAdapter.dmaBound == FALSE);
    CHECK(dmaAdapter.utr.physBase == 0u && dmaAdapter.utmr.physBase == 0u);
    CHECK(dmaAdapter.fillPlatformOps(&dops) == TRUE);
    CHECK(dops.utrBasePa == 0u && dops.utmrBasePa == 0u);
}


/* Unified lifecycle ABI: piano_ufs_storage_init() return semantics. */
static void testInitAbi()
{
    FakePlatform platform;
    UfsPlatformOps ops;

    /* Stage 0: TRUE with zero MMIO / platform callbacks. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("");
    piano_ufs_storage_reset();
    piano_ufs_storage_bind_ops(&ops);
    CHECK(piano_ufs_storage_init() == TRUE);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(platform.regs.reads == 0u && platform.regs.writes == 0u);
    CHECK(platform.read4kCalls == 0u && platform.setListBaseCalls == 0u &&
          platform.enableIrqCalls == 0u);

    /* Stage 1 with a valid register window: TRUE when probeOk. */
    setArgs("piano-ufs=1");
    piano_ufs_storage_bind_ops(&ops);
    CHECK(piano_ufs_storage_init() == TRUE);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(ufsStorageStateForTest()->probeOk == TRUE);
    CHECK(platform.regs.reads > 0u && platform.regs.writes == 0u);

    /* Stage 1 without bound ops: probe fails, init returns FALSE. */
    piano_ufs_storage_bind_ops(0);
    CHECK(piano_ufs_storage_init() == FALSE);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(ufsStorageStateForTest()->probeOk == FALSE);

    /* Stage 3 with a valid window: TRUE (probeOk) and the write guard is armed. */
    platformInit(&platform, kParts, 6u);
    platformOpsInit(&platform, &ops, TRUE, TRUE, TRUE);
    setArgs("piano-ufs=3 piano-ufs-write=1");
    piano_ufs_storage_bind_ops(&ops);
    CHECK(piano_ufs_storage_init() == TRUE);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(ufsStorageStateForTest()->probeOk == TRUE);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == TRUE);
}

int main()
{
    testGeometryAndPolicy();
    testSlotPool();
    testStorage002Single();
    testStorage002Multi();
    testGptParser();
    testWriteGuard();
    testHwAdapter();
    testInitAbi();
    testDriverStage0();
    testDriverStage1();
    testDriverStage2();
    testDriverStage3();

    if (gFailures != 0) {
        printf("ufs_storage_test: FAIL: %d failure(s) in %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("ufs_storage_test: PASS: %d checks\n", gChecks);
    return 0;
}
