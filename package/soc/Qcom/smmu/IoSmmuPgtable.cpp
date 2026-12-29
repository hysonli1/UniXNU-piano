/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IoSmmuPgtable.cpp — stage-1 4 KiB / 16 KiB page-table builder. */
#include "types.h"
#include "IoSmmuPgtable.h"

namespace {

inline UINT32 LevelShift(const IoSmmuPgtable *pt, UINT32 level)
{
    if (pt->granule == IO_SMMU_GRANULE_16K) {
        return 14u + 11u * (3u - level);
    }
    return 12u + 9u * (3u - level);
}

inline UINT32 GranuleBytes(const IoSmmuPgtable *pt)
{
    return (pt->granule == IO_SMMU_GRANULE_16K) ? 0x4000u : 0x1000u;
}

inline UINT64 *TableByPa(const IoSmmuPgtable *pt, UINT64 pa)
{
    for (UINT32 i = 0; i < pt->tableCount && i < IO_SMMU_MAX_TABLES; ++i) {
        if (pt->tablePa[i] == pa) {
            return (UINT64 *)pt->tableVa[i];
        }
    }
    return 0;
}

/* Allocates one zeroed table and records its PA/VA. */
INT32 AllocTable(IoSmmuPgtable *pt, UINT64 *outPa, UINT64 **outVa)
{
    if (pt->tableCount >= IO_SMMU_MAX_TABLES) {
        return QCOM_ERR_RANGE;
    }
    UINT64 pa = 0;
    VOID *va = 0;
    const INT32 rc = pt->alloc.allocPage(pt->alloc.ctx, pt->granule, pt->tableBytes, &pa, &va);
    if (rc != QCOM_OK || va == 0 || (pa & (pt->tableBytes - 1u)) != 0u) {
        return QCOM_ERR_IO;
    }
    UINT8 *bytes = (UINT8 *)va;
    for (UINT32 i = 0; i < pt->tableBytes; ++i) {
        bytes[i] = 0u;
    }
    pt->tablePa[pt->tableCount] = pa;
    pt->tableVa[pt->tableCount] = va;
    pt->tableCount++;
    *outPa = pa;
    *outVa = (UINT64 *)va;
    return QCOM_OK;
}

/* Ensures a table at `level` exists along `va`'s path and returns its VA. Creates missing
 * tables (tables descriptors only). Fails when a block/page already occupies the path. */
INT32 EnsureTable(IoSmmuPgtable *pt, UINT32 level, UINT64 va, UINT64 **outTable)
{
    UINT64 *table = (UINT64 *)pt->rootVa;
    for (UINT32 l = pt->startLevel; l < level; ++l) {
        const UINT32 idx = (UINT32)((va >> LevelShift(pt, l)) & pt->indexMask);
        const UINT64 desc = table[idx];
        if ((desc & 1u) == 0u) {
            UINT64 childPa = 0;
            UINT64 *childVa = 0;
            const INT32 rc = AllocTable(pt, &childPa, &childVa);
            if (rc != QCOM_OK) {
                return rc;
            }
            table[idx] = (childPa & IO_SMMU_PA_MASK) | IO_SMMU_DESC_TABLE;
            table = childVa;
        } else if ((desc & 3u) == IO_SMMU_DESC_TABLE) {
            table = TableByPa(pt, desc & IO_SMMU_PA_MASK);
            if (table == 0) {
                return QCOM_ERR_STATE;
            }
        } else {
            return QCOM_ERR_STATE; /* a block or page already sits in the path */
        }
    }
    *outTable = table;
    return QCOM_OK;
}

/* Walks `va` to its leaf. Returns a pointer to the leaf descriptor and the covered size. */
INT32 FindLeaf(const IoSmmuPgtable *pt, UINT64 va, UINT64 **outLeaf, UINT32 *outLeafSize)
{
    if (pt->rootVa == 0) {
        return QCOM_ERR_STATE;
    }
    UINT32 level = pt->startLevel;
    UINT64 *table = (UINT64 *)pt->rootVa;
    for (;;) {
        const UINT32 idx = (UINT32)((va >> LevelShift(pt, level)) & pt->indexMask);
        const UINT64 desc = table[idx];
        if ((desc & 1u) == 0u) {
            return QCOM_ERR_NODEV;
        }
        if (level == 3u) {
            if ((desc & 3u) != IO_SMMU_DESC_PAGE) {
                return QCOM_ERR_STATE;
            }
            *outLeaf = &table[idx];
            *outLeafSize = GranuleBytes(pt);
            return QCOM_OK;
        }
        if ((desc & 3u) == IO_SMMU_DESC_BLOCK) {
            *outLeaf = &table[idx];
            *outLeafSize = (UINT32)(1u << LevelShift(pt, level));
            return QCOM_OK;
        }
        if ((desc & 3u) != IO_SMMU_DESC_TABLE) {
            return QCOM_ERR_STATE;
        }
        table = TableByPa(pt, desc & IO_SMMU_PA_MASK);
        if (table == 0) {
            return QCOM_ERR_STATE;
        }
        ++level;
    }
}

inline UINT64 LeafValue(UINT64 pa, UINT32 attr, UINT64 descType)
{
    return (pa & IO_SMMU_PA_MASK) | (UINT64)(attr & ~3u) | descType;
}

} /* namespace */

extern "C" {

INT32 IoSmmuPgtableInit(IoSmmuPgtable *pt, UINT32 granule, UINT32 vaBits, const IoSmmuAlloc *alloc)
{
    if (pt == 0 || alloc == 0 || alloc->allocPage == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)pt;
    for (UINTN i = 0; i < sizeof(*pt); ++i) {
        zp[i] = 0u;
    }
    if (granule == IO_SMMU_GRANULE_4K && vaBits >= 32u && vaBits <= 39u) {
        pt->startLevel = 1u;
        pt->indexBits = 9u;
        pt->tableBytes = 0x1000u;
    } else if (granule == IO_SMMU_GRANULE_16K && vaBits >= 32u && vaBits <= 36u) {
        pt->startLevel = 2u;
        pt->indexBits = 11u;
        pt->tableBytes = 0x4000u;
    } else {
        return QCOM_ERR_UNSUPPORTED;
    }
    pt->granule = granule;
    pt->vaBits = vaBits;
    pt->indexMask = (1u << pt->indexBits) - 1u;
    pt->alloc = *alloc;
    UINT64 rootPa = 0;
    UINT64 *rootVa = 0;
    const INT32 rc = AllocTable(pt, &rootPa, &rootVa);
    if (rc != QCOM_OK) {
        return rc;
    }
    pt->rootPa = rootPa;
    pt->rootVa = rootVa;
    return QCOM_OK;
}

INT32 IoSmmuMap(IoSmmuPgtable *pt, UINT64 va, UINT64 pa, UINT64 size, UINT32 attr)
{
    if (pt == 0 || pt->rootVa == 0 || size == 0u || (attr & 3u) != 0u) {
        return QCOM_ERR_ARG;
    }
    const UINT64 granule = GranuleBytes(pt);
    const UINT64 vaLimit = (UINT64)1u << pt->vaBits;
    if ((va & (granule - 1u)) != 0u || (pa & (granule - 1u)) != 0u || (size & (granule - 1u)) != 0u ||
        va >= vaLimit || size > vaLimit - va) {
        return QCOM_ERR_ARG;
    }
    const UINT64 blockSize = (UINT64)1u << LevelShift(pt, 2u);
    const UINT64 blockMask = blockSize - 1u;

    /* Pass 1: build every required table and verify no leaf is already valid. */
    for (UINT64 off = 0; off < size;) {
        const UINT64 cur = va + off;
        const UINT64 rem = size - off;
        const BOOL useBlock = (((cur | pa) & blockMask) == 0u && rem >= blockSize) ? (BOOL)1 : (BOOL)0;
        UINT64 *table = 0;
        INT32 rc = EnsureTable(pt, useBlock ? 2u : 3u, cur, &table);
        if (rc != QCOM_OK) {
            return rc;
        }
        const UINT32 level = useBlock ? 2u : 3u;
        const UINT32 idx = (UINT32)((cur >> LevelShift(pt, level)) & pt->indexMask);
        if ((table[idx] & 1u) != 0u) {
            return QCOM_ERR_BUSY; /* already mapped: refuse rather than overwrite */
        }
        off += useBlock ? blockSize : granule;
    }
    /* Pass 2: commit leaf descriptors only (no allocation can fail now). */
    for (UINT64 off = 0; off < size;) {
        const UINT64 cur = va + off;
        const UINT64 dst = pa + off;
        const UINT64 rem = size - off;
        const BOOL useBlock = (((cur | pa) & blockMask) == 0u && rem >= blockSize) ? (BOOL)1 : (BOOL)0;
        UINT64 *table = 0;
        (VOID)EnsureTable(pt, useBlock ? 2u : 3u, cur, &table);
        const UINT32 level = useBlock ? 2u : 3u;
        const UINT32 idx = (UINT32)((cur >> LevelShift(pt, level)) & pt->indexMask);
        table[idx] = LeafValue(dst, attr, useBlock ? IO_SMMU_DESC_BLOCK : IO_SMMU_DESC_PAGE);
        if (useBlock) {
            pt->mappedBlocks++;
            off += blockSize;
        } else {
            pt->mappedPages++;
            off += granule;
        }
    }
    return QCOM_OK;
}

INT32 IoSmmuUnmap(IoSmmuPgtable *pt, UINT64 va, UINT64 size)
{
    if (pt == 0 || pt->rootVa == 0 || size == 0u) {
        return QCOM_ERR_ARG;
    }
    const UINT64 granule = GranuleBytes(pt);
    if ((va & (granule - 1u)) != 0u || (size & (granule - 1u)) != 0u) {
        return QCOM_ERR_ARG;
    }
    UINT64 off = 0;
    while (off < size) {
        const UINT64 cur = va + off;
        UINT64 *leaf = 0;
        UINT32 leafSize = 0;
        const INT32 rc = FindLeaf(pt, cur, &leaf, &leafSize);
        if (rc != QCOM_OK) {
            return rc;
        }
        const UINT64 rem = size - off;
        if ((cur & ((UINT64)leafSize - 1u)) != 0u || (UINT64)leafSize > rem) {
            return QCOM_ERR_STATE; /* a block must be unmapped as a whole */
        }
        const BOOL wasBlock = (leafSize > granule) ? (BOOL)1 : (BOOL)0;
        *leaf = 0u;
        if (wasBlock) {
            if (pt->mappedBlocks > 0u) {
                pt->mappedBlocks--;
            }
        } else if (pt->mappedPages > 0u) {
            pt->mappedPages--;
        }
        off += leafSize;
    }
    return QCOM_OK;
}

INT32 IoSmmuTranslate(const IoSmmuPgtable *pt, UINT64 va, UINT64 *outPa, UINT32 *outAttr)
{
    if (pt == 0 || pt->rootVa == 0 || outPa == 0) {
        return QCOM_ERR_ARG;
    }
    if ((va >> pt->vaBits) != 0u) {
        return QCOM_ERR_ARG;
    }
    UINT64 *leaf = 0;
    UINT32 leafSize = 0;
    const INT32 rc = FindLeaf(pt, va, &leaf, &leafSize);
    if (rc != QCOM_OK) {
        return rc;
    }
    const UINT64 desc = *leaf;
    *outPa = (desc & IO_SMMU_PA_MASK) | (va & ((UINT64)leafSize - 1u));
    if (outAttr != 0) {
        *outAttr = (UINT32)(desc & 0xFFFu);
    }
    return QCOM_OK;
}

VOID IoSmmuPgtableDestroy(IoSmmuPgtable *pt)
{
    if (pt == 0) {
        return;
    }
    if (pt->alloc.freePage != 0) {
        for (UINT32 i = 0; i < pt->tableCount && i < IO_SMMU_MAX_TABLES; ++i) {
            pt->alloc.freePage(pt->alloc.ctx, pt->granule, pt->tableBytes,
                               pt->tablePa[i], pt->tableVa[i]);
        }
    }
    pt->tableCount = 0u;
    pt->rootVa = 0;
    pt->rootPa = 0u;
    pt->mappedPages = 0u;
    pt->mappedBlocks = 0u;
}

} /* extern "C" */
