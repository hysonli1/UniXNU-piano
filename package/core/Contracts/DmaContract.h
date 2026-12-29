/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* DmaContract.h — 16 KiB CPU vs 4 KiB device/SMMU hybrid page-size contract (L2.5). */
#pragma once
#ifndef PIANO_DMA_CONTRACT_H
#define PIANO_DMA_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_CPU_PAGE_SIZE           ((UINT32)16384u)
#define PIANO_DEV_PAGE_SIZE           ((UINT32)4096u)
#define PIANO_DEV_PAGES_PER_CPU_PAGE  (PIANO_CPU_PAGE_SIZE / PIANO_DEV_PAGE_SIZE)

typedef enum PianoDmaCoherency {
    PIANO_DMA_NONCOHERENT   = 0,
    PIANO_DMA_COHERENT_SMMU = 1,
} PianoDmaCoherency;

typedef struct PianoDmaSpan {
    UINT64            physAddr;
    UINT64            iovaAddr;
    UINT64            bytes;
    PianoDmaCoherency coherency;
} PianoDmaSpan;

static inline UINT64 pianoDmaAlignUp(UINT64 value, UINT64 align)
{
    if (align == 0u) {
        return value;
    }
    return (value + (align - 1u)) & ~(align - 1u);
}

static inline UINT64 pianoDmaCpuAlignUp(UINT64 bytes)
{
    return pianoDmaAlignUp(bytes, (UINT64)PIANO_CPU_PAGE_SIZE);
}

static inline UINT64 pianoDmaDevAlignUp(UINT64 bytes)
{
    return pianoDmaAlignUp(bytes, (UINT64)PIANO_DEV_PAGE_SIZE);
}

static inline UINT64 pianoDmaDevPageCount(UINT64 bytes)
{
    return pianoDmaDevAlignUp(bytes) / (UINT64)PIANO_DEV_PAGE_SIZE;
}

static inline BOOL pianoDmaSpanValid(const PianoDmaSpan *span)
{
    if (span == 0 || span->bytes == 0u) {
        return (BOOL)0;
    }
    if ((span->physAddr & (UINT64)(PIANO_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    if ((span->iovaAddr & (UINT64)(PIANO_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    if ((span->bytes & (UINT64)(PIANO_DEV_PAGE_SIZE - 1u)) != 0u) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_DMA_CONTRACT_H */
