/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomSmem.c — SM8750 SMEM partition/item engine (plain 32-bit aligned accesses). */
#include "types.h"
#include "QcomSmem.h"
#include "../QcomSocConfig.h"

#define SMEM_TOC_MAGIC     0x434F5424u /* "$TOC" */
#define SMEM_PART_MAGIC    0x54525024u /* "$PRT" */
#define SMEM_CANARY        0xA5A5u
#define SMEM_TOC_HEADER    32u
#define SMEM_TOC_ENTRY     48u
#define SMEM_PART_HEADER   32u
#define SMEM_ITEM_ENTRY    16u

UINT32 qcom_smem_read32(const QcomSmem *smem, UINT32 offset)
{
    return *(volatile UINT32 *)(smem->base + offset);
}

VOID qcom_smem_write32(const QcomSmem *smem, UINT32 offset, UINT32 value)
{
    *(volatile UINT32 *)(smem->base + offset) = value;
#if defined(__aarch64__) && defined(KERNEL)
    __asm__ volatile("dmb oshst" ::: "memory");
#endif
}

static UINT32 Rd(const QcomSmem *s, UINT32 at)
{
    return qcom_smem_read32(s, at);
}

static BOOL Fits(UINT64 at, UINT64 length, UINT64 size)
{
    return (at <= size && length <= size - at) ? (BOOL)1 : (BOOL)0;
}

static UINT32 AlignUp32(UINT32 value, UINT32 to)
{
    return (value + to - 1u) & ~(to - 1u);
}

INT32 qcom_smem_partition(const QcomSmem *smem, UINT16 host, UINT16 remote, QcomSmemPartition *out)
{
    if (smem == 0 || smem->base == 0 || out == 0 || smem->size < 0x2000u || (smem->size & 0xFFFu) != 0u) {
        return QcomSmemNoTable;
    }
    const UINT32 toc = smem->size - 0x1000u;
    if (Rd(smem, toc) != SMEM_TOC_MAGIC || Rd(smem, toc + 4u) != 1u) {
        return QcomSmemNoTable;
    }
    const UINT32 count = Rd(smem, toc + 8u);
    if (count > (0x1000u - SMEM_TOC_HEADER) / SMEM_TOC_ENTRY) {
        return QcomSmemNoTable;
    }
    for (UINT32 i = 0; i < count; ++i) {
        const UINT32 e = toc + SMEM_TOC_HEADER + i * SMEM_TOC_ENTRY;
        const UINT32 offset = Rd(smem, e);
        const UINT32 size = Rd(smem, e + 4u);
        const UINT32 hosts = Rd(smem, e + 12u);
        const UINT32 cacheline = Rd(smem, e + 16u);
        const UINT16 h0 = (UINT16)hosts;
        const UINT16 h1 = (UINT16)(hosts >> 16);
        if (offset == 0u || size == 0u) {
            continue;
        }
        if (!((h0 == host && h1 == remote) || (h0 == remote && h1 == host))) {
            continue;
        }
        if (!Fits(offset, size, toc) || size < SMEM_PART_HEADER + 2u * SMEM_ITEM_ENTRY || (offset & 7u) != 0u) {
            return QcomSmemBadPartition;
        }
        if ((cacheline & (cacheline - 1u)) != 0u) {
            return QcomSmemBadPartition;
        }
        if (Rd(smem, offset) != SMEM_PART_MAGIC || Rd(smem, offset + 4u) != hosts ||
            Rd(smem, offset + 8u) != size) {
            return QcomSmemBadPartition;
        }
        const UINT32 freeUncached = Rd(smem, offset + 12u);
        const UINT32 freeCached = Rd(smem, offset + 16u);
        if (freeUncached < SMEM_PART_HEADER || freeUncached > freeCached || freeCached > size) {
            return QcomSmemBadPartition;
        }
        out->offset = offset;
        out->size = size;
        out->cacheline = (cacheline != 0u) ? cacheline : 8u;
        out->host0 = h0;
        out->host1 = h1;
        return QcomSmemOk;
    }
    return QcomSmemNoPartition;
}

/* Walks the uncached list; returns the offset (relative to the partition) where it ends,
 * or the item's entry when found. */
static INT32 WalkUncached(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item,
                          UINT32 *atOut, BOOL *found)
{
    const UINT32 end = Rd(smem, p->offset + 12u);
    UINT32 at = SMEM_PART_HEADER;
    *found = (BOOL)0;
    while (at < end) {
        if (!Fits(at, SMEM_ITEM_ENTRY, end)) {
            return QcomSmemCorrupt;
        }
        const UINT32 w0 = Rd(smem, p->offset + at);
        const UINT32 size = Rd(smem, p->offset + at + 4u);
        const UINT32 pads = Rd(smem, p->offset + at + 8u);
        if ((w0 & 0xFFFFu) != SMEM_CANARY) {
            return QcomSmemCorrupt;
        }
        const UINT32 paddingHeader = pads >> 16;
        if ((UINT64)at + SMEM_ITEM_ENTRY + paddingHeader + size > end) {
            return QcomSmemCorrupt;
        }
        if ((w0 >> 16) == item) {
            *found = (BOOL)1;
            *atOut = at;
            return QcomSmemOk;
        }
        at += SMEM_ITEM_ENTRY + paddingHeader + size;
    }
    if (at != end) {
        return QcomSmemCorrupt;
    }
    *atOut = at;
    return QcomSmemOk;
}

INT32 qcom_smem_find(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item,
                     UINT32 *offset, UINT32 *size)
{
    if (smem == 0 || smem->base == 0 || p == 0 || offset == 0 || size == 0) {
        return QcomSmemCorrupt;
    }
    UINT32 at = 0;
    BOOL found = (BOOL)0;
    INT32 rc = WalkUncached(smem, p, item, &at, &found);
    if (rc != QcomSmemOk) {
        return rc;
    }
    if (found) {
        const UINT32 bytes = Rd(smem, p->offset + at + 4u);
        const UINT32 pads = Rd(smem, p->offset + at + 8u);
        if ((pads & 0xFFFFu) > bytes) {
            return QcomSmemCorrupt;
        }
        *offset = p->offset + at + SMEM_ITEM_ENTRY + (pads >> 16);
        *size = bytes - (pads & 0xFFFFu);
        return QcomSmemOk;
    }
    /* Cached items: each entry sits at the end of its cache-line slot, data right below it. */
    const UINT32 header = AlignUp32(SMEM_ITEM_ENTRY, p->cacheline);
    const UINT32 last = Rd(smem, p->offset + 16u);
    if (p->size < header) {
        return QcomSmemCorrupt;
    }
    UINT32 e = p->size - header;
    while (e > last) {
        const UINT32 w0 = Rd(smem, p->offset + e);
        const UINT32 bytes = Rd(smem, p->offset + e + 4u);
        const UINT32 pads = Rd(smem, p->offset + e + 8u);
        if ((w0 & 0xFFFFu) != SMEM_CANARY || bytes > e || (pads & 0xFFFFu) > bytes) {
            return QcomSmemCorrupt;
        }
        if ((w0 >> 16) == item) {
            *offset = p->offset + e - bytes;
            *size = bytes - (pads & 0xFFFFu);
            return QcomSmemOk;
        }
        if (e < bytes + header) {
            return QcomSmemCorrupt;
        }
        e -= bytes + header;
    }
    return QcomSmemMissing;
}

INT32 qcom_smem_alloc(const QcomSmem *smem, const QcomSmemPartition *p, UINT16 item, UINT32 size)
{
    if (smem == 0 || smem->base == 0 || p == 0) {
        return QcomSmemCorrupt;
    }
    UINT32 at = 0;
    BOOL found = (BOOL)0;
    INT32 rc = WalkUncached(smem, p, item, &at, &found);
    if (rc != QcomSmemOk) {
        return rc;
    }
    if (found) {
        return QcomSmemExists;
    }
    UINT32 offset = 0, bytes = 0;
    if (qcom_smem_find(smem, p, item, &offset, &bytes) == QcomSmemOk) {
        return QcomSmemExists;
    }
    const UINT32 aligned = AlignUp32(size, 8u);
    const UINT32 need = SMEM_ITEM_ENTRY + aligned;
    if (size == 0u || aligned < size || (UINT64)at + need > Rd(smem, p->offset + 16u)) {
        return QcomSmemNoSpace;
    }
    qcom_smem_write32(smem, p->offset + at, SMEM_CANARY | ((UINT32)item << 16));
    qcom_smem_write32(smem, p->offset + at + 4u, aligned);
    qcom_smem_write32(smem, p->offset + at + 8u, aligned - size);
    qcom_smem_write32(smem, p->offset + at + 12u, 0u);
    for (UINT32 i = 0; i < aligned; i += 4u) {
        qcom_smem_write32(smem, p->offset + at + SMEM_ITEM_ENTRY + i, 0u);
    }
    /* The entry is complete before the free mark moves over it. */
    qcom_smem_write32(smem, p->offset + 12u, at + need);
    return QcomSmemOk;
}

BOOL qcom_smem_hw_lock(volatile UINT8 *tcsr, UINT32 index, UINT32 tries)
{
    if (tcsr == 0 || index >= 32u) {
        return (BOOL)0;
    }
    volatile UINT32 *word = (volatile UINT32 *)(tcsr + index * QCOM_SOC_TCSR_MUTEX_STRIDE);
    for (UINT32 i = 0; i < tries; ++i) {
        if ((*word & 1u) == 0u) {
            *word = 1u;
#if defined(__aarch64__) && defined(KERNEL)
            __asm__ volatile("dmb oshst" ::: "memory");
#endif
            if ((*word & 1u) != 0u) {
                return (BOOL)1;
            }
        }
    }
    return (BOOL)0;
}

VOID qcom_smem_hw_unlock(volatile UINT8 *tcsr, UINT32 index)
{
    if (tcsr == 0 || index >= 32u) {
        return;
    }
    volatile UINT32 *word = (volatile UINT32 *)(tcsr + index * QCOM_SOC_TCSR_MUTEX_STRIDE);
    *word = 0u;
#if defined(__aarch64__) && defined(KERNEL)
    __asm__ volatile("dmb oshst" ::: "memory");
#endif
}
