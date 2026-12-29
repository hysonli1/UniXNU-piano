/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IoSmmuPgtable.h — ARM SMMU stage-1 page-table builder, 4 KiB and 16 KiB granules.
 *
 * Builds AArch64 VMSAv8-64 stage-1 translation tables for an SMMU-500 context bank:
 *   4 KiB granule : 3 levels (L1 1 GiB blocks not used, L2 2 MiB blocks, L3 4 KiB pages),
 *                   input VA 32..39 bits (T0SZ = 64 - vaBits), 512-entry tables (4 KiB).
 *   16 KiB granule: 2 levels (L2 32 MiB blocks, L3 16 KiB pages), input VA 32..36 bits,
 *                   2048-entry tables (16 KiB), TTBCR.TG0 = 2.
 * Leaf attributes are caller-supplied (IO_SMMU_ATTR_NORMAL is the usual Normal-WB inner-
 * shareable read/write AF set); table/block/page descriptor type bits are added here.
 *
 * Table memory comes from a caller allocator (no heap here). Every table is tracked by
 * (PA, VA) so walks and unmap can resolve child tables without a PA->VA mapping service.
 * The allocator must return zeroed, granule-aligned memory.
 */
#pragma once
#ifndef IO_SMMU_PGTABLE_H
#define IO_SMMU_PGTABLE_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IO_SMMU_GRANULE_4K     0u
#define IO_SMMU_GRANULE_16K    1u
#define IO_SMMU_MAX_TABLES     96u
#define IO_SMMU_MAX_VA_BITS    39u
#define IO_SMMU_PA_MASK        0x0000FFFFFFFFF000ULL

#define IO_SMMU_DESC_TABLE     3u
#define IO_SMMU_DESC_BLOCK     1u
#define IO_SMMU_DESC_PAGE      3u
#define IO_SMMU_DESC_VALID     1u

/* Piano UFS-proven stage-1 leaf attributes: AF (0x400) | SH inner (0x300) |
 * AP_RW unprivileged (0x40) | AttrIndx 0 (MAIR0 byte 0 = 0xFF, Normal WB). Page = 0x743,
 * block = 0x741; the low two bits are added by the mapper. */
#define IO_SMMU_ATTR_NORMAL    ((UINT32)0x00000740u)

typedef struct IoSmmuAlloc {
    VOID *ctx;
    /* Returns a zeroed table of `granuleBytes` at granule-aligned PA and its CPU VA. */
    INT32 (*allocPage)(VOID *ctx, UINT32 granule, UINT32 granuleBytes, UINT64 *outPa, VOID **outVa);
    VOID  (*freePage)(VOID *ctx, UINT32 granule, UINT32 granuleBytes, UINT64 pa, VOID *va);
} IoSmmuAlloc;

typedef struct IoSmmuPgtable {
    UINT32 granule;         /* IO_SMMU_GRANULE_4K / _16K */
    UINT32 vaBits;          /* 32..39 (4K) or 32..36 (16K) */
    UINT32 startLevel;      /* 1 (4K) or 2 (16K) */
    UINT32 indexBits;       /* 9 or 11 */
    UINT32 indexMask;       /* (1 << indexBits) - 1 */
    UINT32 tableBytes;      /* 4096 or 16384 */
    UINT32 tableCount;
    UINT64 rootPa;
    VOID  *rootVa;
    UINT64 tablePa[IO_SMMU_MAX_TABLES];
    VOID  *tableVa[IO_SMMU_MAX_TABLES];
    IoSmmuAlloc alloc;
    UINT32 mappedPages;
    UINT32 mappedBlocks;
} IoSmmuPgtable;

/* Initialises the table for `granule` and `vaBits`; allocates the root table via `alloc`.
 * Fails with QCOM_ERR_UNSUPPORTED for an unsupported granule/vaBits combination. */
INT32 IoSmmuPgtableInit(IoSmmuPgtable *pt, UINT32 granule, UINT32 vaBits, const IoSmmuAlloc *alloc);

/* Maps [va, va+size) to [pa, pa+size). Uses the largest legal block at L2 when va, pa and
 * size permit, otherwise 4 KiB/16 KiB pages. Rejects unaligned/overflowing/overlapping
 * (already-valid) ranges without partially changing the tree. */
INT32 IoSmmuMap(IoSmmuPgtable *pt, UINT64 va, UINT64 pa, UINT64 size, UINT32 attr);

/* Unmaps a range previously mapped by IoSmmuMap (every granule in the range must be mapped).
 * Table pages are retained until destroy. */
INT32 IoSmmuUnmap(IoSmmuPgtable *pt, UINT64 va, UINT64 size);

/* Walks `va` and returns its output address and leaf attributes. */
INT32 IoSmmuTranslate(const IoSmmuPgtable *pt, UINT64 va, UINT64 *outPa, UINT32 *outAttr);

/* Frees every table page through the allocator and clears the descriptor. */
VOID IoSmmuPgtableDestroy(IoSmmuPgtable *pt);

#ifdef __cplusplus
}
#endif
#endif /* IO_SMMU_PGTABLE_H */
