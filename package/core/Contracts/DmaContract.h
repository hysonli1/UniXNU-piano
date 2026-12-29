/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* DmaContract.h — 16 KiB CPU vs 4 KiB device/SMMU hybrid page-size contract (L2.5). */
#pragma once
#ifndef CORE_CONTRACTS_DMA_CONTRACT_H
#define CORE_CONTRACTS_DMA_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DMA_CPU_PAGE_SIZE           ((UINT32)16384u)
#define DMA_DEV_PAGE_SIZE           ((UINT32)4096u)
#define DMA_DEV_PAGES_PER_CPU_PAGE  (DMA_CPU_PAGE_SIZE / DMA_DEV_PAGE_SIZE)

typedef enum DmaCoherency {
    DMA_CONTRACT_NONCOHERENT   = 0,
    DMA_CONTRACT_COHERENT_SMMU = 1,
} DmaCoherency;

typedef struct DmaSpan {
    UINT64            physAddr;
    UINT64            iovaAddr;
    UINT64            bytes;
    DmaCoherency coherency;
} DmaSpan;

static inline UINT64 dmaContractAlignUp(UINT64 value, UINT64 align)
{
    if (align == 0u) {
        return value;
    }
    return (value + (align - 1u)) & ~(align - 1u);
}

static inline UINT64 dmaContractCpuAlignUp(UINT64 bytes)
{
    return dmaContractAlignUp(bytes, (UINT64)DMA_CPU_PAGE_SIZE);
}

static inline UINT64 dmaContractDevAlignUp(UINT64 bytes)
{
    return dmaContractAlignUp(bytes, (UINT64)DMA_DEV_PAGE_SIZE);
}

static inline UINT64 dmaContractDevPageCount(UINT64 bytes)
{
    return dmaContractDevAlignUp(bytes) / (UINT64)DMA_DEV_PAGE_SIZE;
}

static inline BOOL dmaContractSpanValid(const DmaSpan *span)
{
    if (span == 0 || span->bytes == 0u) {
        return (BOOL)0;
    }
    if ((span->physAddr & (UINT64)(DMA_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    if ((span->iovaAddr & (UINT64)(DMA_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    if ((span->bytes & (UINT64)(DMA_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_DMA_CONTRACT_H */
