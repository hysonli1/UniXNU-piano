/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsHwAdapter.cpp — L3 UfsStorage hardware adapter implementation.
 *
 * Zero heap, zero static constructors, no libc/STL headers. Every access to the mapped
 * UFSHCI window is a bounds- and alignment-checked volatile 32-bit load/store with a
 * compiler barrier on both sides.
 */
#include "types.h"
#include "UfsHwAdapter.h"
#include "DmaContract.h"
#include "arbiter/QcomBusArbiter.h"

namespace piano {
namespace ufs {

namespace {

VOID ZeroRange(VOID *ptr, UINT32 bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    for (UINT32 i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

UINT32 MmioRead32(volatile UINT8 *base, UINT32 offset)
{
    __asm__ volatile("" ::: "memory");
    const UINT32 value = *(volatile UINT32 *)(base + offset);
    __asm__ volatile("" ::: "memory");
    return value;
}

VOID MmioWrite32(volatile UINT8 *base, UINT32 offset, UINT32 value)
{
    __asm__ volatile("" ::: "memory");
    *(volatile UINT32 *)(base + offset) = value;
    __asm__ volatile("" ::: "memory");
}

/* TRUE only when a 4-byte access at `offset` fits inside the mapped window and is aligned. */
BOOL WindowAccessValid(const UfsHwWindow *window, UINT32 offset)
{
    if (window == 0 || window->mmioBase == 0) {
        return (BOOL)0;
    }
    if ((offset & 3u) != 0u) {
        return (BOOL)0;
    }
    if (offset > window->mmioBytes) {
        return (BOOL)0;
    }
    if ((window->mmioBytes - offset) < 4u) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

UINT32 AdapterRead32(VOID *ctx, UINT32 offset)
{
    const UfsHwAdapter *adapter = (const UfsHwAdapter *)ctx;
    if (adapter == 0 || adapter->windowBound == (BOOL)0) {
        return 0u;
    }
    if (WindowAccessValid(&adapter->window, offset) == (BOOL)0) {
        return 0u;
    }
    return MmioRead32(adapter->window.mmioBase, offset);
}

VOID AdapterWrite32(VOID *ctx, UINT32 offset, UINT32 value)
{
    const UfsHwAdapter *adapter = (const UfsHwAdapter *)ctx;
    if (adapter == 0 || adapter->windowBound == (BOOL)0) {
        return;
    }
    if (WindowAccessValid(&adapter->window, offset) == (BOOL)0) {
        return;
    }
    MmioWrite32(adapter->window.mmioBase, offset, value);
}

} /* namespace */

VOID UfsHwAdapter::reset()
{
    ZeroRange(this, (UINT32)sizeof(*this));
}

BOOL UfsHwAdapter::bindWindow(volatile UINT8 *mmioBase, UINT32 mmioBytes, UINT64 physBase)
{
    this->window.mmioBase = 0;
    this->window.mmioBytes = 0u;
    this->window.physBase = 0u;
    this->windowBound = (BOOL)0;

    if (mmioBase == 0 || mmioBytes < (UINT32)QCOM_SOC_UFS_MEM_SIZE) {
        return (BOOL)0;
    }
    if (physBase != (UINT64)QCOM_SOC_UFS_MEM_BASE) {
        return (BOOL)0;
    }

    this->window.mmioBase = mmioBase;
    this->window.mmioBytes = mmioBytes;
    this->window.physBase = physBase;
    this->windowBound = (BOOL)1;
    return (BOOL)1;
}

BOOL UfsHwAdapter::bindDma(const UfsHwDmaSpan *utrSpan, const UfsHwDmaSpan *utmrSpan)
{
    ZeroRange(&this->utr, (UINT32)sizeof(this->utr));
    ZeroRange(&this->utmr, (UINT32)sizeof(this->utmr));
    this->dmaBound = (BOOL)0;

    if (ufsHwDmaSpanAllowed(utrSpan) == (BOOL)0 || ufsHwDmaSpanAllowed(utmrSpan) == (BOOL)0) {
        return (BOOL)0;
    }

    this->utr = *utrSpan;
    this->utmr = *utmrSpan;
    this->dmaBound = (BOOL)1;
    return (BOOL)1;
}

BOOL UfsHwAdapter::fillPlatformOps(UfsPlatformOps *ops)
{
    if (ops == 0 || this->windowBound == (BOOL)0) {
        return (BOOL)0;
    }

    ZeroRange(ops, (UINT32)sizeof(*ops));
    ops->hcIo.ctx = (VOID *)this;
    ops->hcIo.rd32 = &AdapterRead32;
    ops->hcIo.wr32 = &AdapterWrite32;
    ops->hcIo.udelay = 0;
    if (this->dmaBound != (BOOL)0) {
        ops->utrBasePa = this->utr.physBase;
        ops->utmrBasePa = this->utmr.physBase;
    }
    ops->userCtx = (VOID *)this;
    return (BOOL)1;
}

BOOL ufsHwSidBankAllowed(UINT16 sid, UINT32 bankIndex)
{
    if (sid != (UINT16)QCOM_ARBITER_PIANO_UFS_SID) {
        return (BOOL)0;
    }
    return qcomArbiterUfsBankAllowed(QCOM_ARBITER_PIANO_UFS_SID, bankIndex);
}

BOOL ufsHwDmaSpanAllowed(const UfsHwDmaSpan *span)
{
    if (span == 0) {
        return (BOOL)0;
    }
    DmaSpan dma;
    dma.physAddr = span->physBase;
    dma.iovaAddr = span->iovaBase;
    dma.bytes = span->bytes;
    dma.coherency = DMA_CONTRACT_NONCOHERENT;
    return dmaContractSpanValid(&dma);
}

} /* namespace ufs */
} /* namespace piano */
