/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsHwAdapter.h — L3 UfsStorage host-compilable hardware adapter.
 *
 * Binds a mapped UFSHCI register window into a QcomRegIo (offset bounds + 4-byte
 * alignment checked, compiler barriers around the volatile 32-bit accesses), validates
 * the piano UFS SMMU SID/bank allowance through QcomBusArbiter, and validates the
 * UTRL/UTMRL DMA spans against the 4 KiB device-page contract (even with 16 KiB CPU
 * pages).
 *
 * C++20, zero heap, zero static constructors. No IOKit/XNU headers: the XNU IOService
 * wrapper in xnu/ owns the mapping and calls this adapter.
 */
#pragma once
#ifndef PIANO_UFS_HW_ADAPTER_H
#define PIANO_UFS_HW_ADAPTER_H

#include "types.h"
#include "QcomSocConfig.h"
#include "UfsStorageDriver.h"

/* QcomSocConfig.h spells the UFSHCI window UFS_HC_BASE/SIZE; keep the UFS_MEM_* contract
 * names available to the adapter and its callers without editing the L1 header. */
#ifndef QCOM_SOC_UFS_MEM_BASE
#define QCOM_SOC_UFS_MEM_BASE QCOM_SOC_UFS_HC_BASE
#endif
#ifndef QCOM_SOC_UFS_MEM_SIZE
#define QCOM_SOC_UFS_MEM_SIZE QCOM_SOC_UFS_HC_SIZE
#endif

namespace piano {
namespace ufs {

/* A mapped UFSHCI register window (the 0x3000 UFS_HC range). */
struct UfsHwWindow {
    volatile UINT8 *mmioBase;
    UINT32 mmioBytes;
    UINT64 physBase;
};

/* One UTRL/UTMRL DMA span: 4 KiB device-page aligned physical + IOVA addresses. */
struct UfsHwDmaSpan {
    UINT64 physBase;
    UINT64 iovaBase;
    UINT64 bytes;
};

/* Zero-initializable adapter state; call reset() before reuse. */
struct UfsHwAdapter {
    UfsHwWindow window;
    UfsHwDmaSpan utr;
    UfsHwDmaSpan utmr;
    BOOL windowBound;
    BOOL dmaBound;

    VOID reset();
    /* Bind the mapped register window. FALSE for a NULL/short window or wrong phys base. */
    BOOL bindWindow(volatile UINT8 *mmioBase, UINT32 mmioBytes, UINT64 physBase);
    /* Validate + record both list-base spans. Both must satisfy the 4 KiB DMA contract. */
    BOOL bindDma(const UfsHwDmaSpan *utrSpan, const UfsHwDmaSpan *utmrSpan);
    /* Fill a zeroed UfsPlatformOps with hcIo over this adapter (and the DMA bases). */
    BOOL fillPlatformOps(UfsPlatformOps *ops);
};

/* qcomArbiterUfsBankAllowed() wrapper: only piano UFS SID 0x60 on SMMU bank 0 or 1. */
BOOL ufsHwSidBankAllowed(UINT16 sid, UINT32 bankIndex);
/* pianoDmaSpanValid() wrapper for one UTRL/UTMRL span (4 KiB device-page alignment). */
BOOL ufsHwDmaSpanAllowed(const UfsHwDmaSpan *span);

} /* namespace ufs */
} /* namespace piano */

#endif /* PIANO_UFS_HW_ADAPTER_H */
