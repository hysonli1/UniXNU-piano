/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomAppsSmmu.h — SM8750 Apps SMMU (0x15000000, 0x100000; "qcom,sm8750-smmu-500")
 * context-bank takeover, stream-match ownership guard and local TLB maintenance.
 *
 * Register facts verified on the piano SM8750 firmware / UFS bring-up:
 *   IDR0 @0x20, IDR1 @0x24, IDR2 @0x28, SMR @0x800 + 4*slot, S2CR @0xC00 + 4*slot,
 *   CBAR @0x1000 + 4*bank, CBA2R @0x1800 + 4*bank.
 *   Stream-match table pages before the context banks: pages = 1 << (((IDR1 >> 28) & 7) + 1);
 *   context-bank n registers start at (pages + n) * 0x1000 (not a fixed half-page layout).
 *   Context-bank offsets: SCTLR 0x0, TTBCR2 0x10, TTBR0 0x20, TTBR0Hi 0x24, TTBR1 0x28,
 *   TTBR1Hi 0x2C, TTBCR 0x30, MAIR0 0x38, FSR 0x58, S1_TLBIALL 0x618, TLBSYNC 0x7F0,
 *   TLBSTATUS 0x7F4.
 *
 * Guards (all enforced here):
 *   - a stream-match slot may only be programmed when no valid SMR overlaps its SID range;
 *     an existing overlapping stream that is not byte-for-byte ours is refused (protected);
 *   - a context bank whose SCTLR.M is already set (firmware translation) is never modified;
 *   - S2CR is written before SMR; release clears SMR first and restores S2CR to fault;
 *   - TLB maintenance is per-context (S1_TLBIALL + TLB sync on that bank), never global.
 */
#pragma once
#ifndef QCOM_APPS_SMMU_H
#define QCOM_APPS_SMMU_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "IoSmmuPgtable.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SMMU_REG_SC0            0x0000u
#define QCOM_SMMU_REG_IDR0           0x0020u
#define QCOM_SMMU_REG_IDR1           0x0024u
#define QCOM_SMMU_REG_IDR2           0x0028u
#define QCOM_SMMU_REG_GFSR           0x0048u
#define QCOM_SMMU_REG_SMR_BASE       0x0800u
#define QCOM_SMMU_REG_S2CR_BASE      0x0C00u
#define QCOM_SMMU_REG_CBAR_BASE      0x1000u
#define QCOM_SMMU_REG_CBA2R_BASE     0x1800u

#define QCOM_SMMU_CB_SCTLR           0x0000u
#define QCOM_SMMU_CB_TTBCR2          0x0010u
#define QCOM_SMMU_CB_TTBR0           0x0020u
#define QCOM_SMMU_CB_TTBR0HI         0x0024u
#define QCOM_SMMU_CB_TTBR1           0x0028u
#define QCOM_SMMU_CB_TTBR1HI         0x002Cu
#define QCOM_SMMU_CB_TTBCR           0x0030u
#define QCOM_SMMU_CB_MAIR0           0x0038u
#define QCOM_SMMU_CB_MAIR1           0x003Cu
#define QCOM_SMMU_CB_FSR             0x0058u
#define QCOM_SMMU_CB_TLBIALL         0x0618u
#define QCOM_SMMU_CB_TLBSYNC         0x07F0u
#define QCOM_SMMU_CB_TLBSTATUS       0x07F4u

#define QCOM_SMMU_SMR_VALID          ((UINT32)1u << 31)
#define QCOM_SMMU_SMR_MASK_SHIFT      16u
#define QCOM_SMMU_SMR_SID_MASK        0xFFFFu
#define QCOM_SMMU_S2CR_TYPE_SHIFT     16u
#define QCOM_SMMU_S2CR_TYPE_MASK      ((UINT32)3u << 16)
#define QCOM_SMMU_S2CR_FAULT          ((UINT32)2u << 16)
#define QCOM_SMMU_S2CR_CBNDX_MASK     0xFFu
#define QCOM_SMMU_IDR0_NUMSMR_MASK    0xFFu
#define QCOM_SMMU_IDR0_EXIDS          ((UINT32)1u << 8)
#define QCOM_SMMU_IDR0_S1TS           ((UINT32)1u << 30)
#define QCOM_SMMU_IDR1_NUMCB_MASK     0xFFu
#define QCOM_SMMU_IDR2_PTFS4K         ((UINT32)1u << 12)
#define QCOM_SMMU_MAX_SMR             128u
#define QCOM_SMMU_MAX_CB              128u
#define QCOM_SMMU_MAX_TABLES_PAGES    128u

/* CBAR: stage-1 context, stage-2 bypass MemAttr 0xF Normal WB, BPSHCFG 3 (NSH), so coherent
 * stage-1 Normal-WB attributes are not overridden on the bypass path. */
#define QCOM_SMMU_CBAR_S1_COHERENT    ((UINT32)(1u << 16) | (0xFu << 12) | (3u << 8))
#define QCOM_SMMU_CBAR_VA64_BYPASS    0x00010000u
#define QCOM_SMMU_CBA2R_VA64          1u

#define QCOM_SMMU_CB_SCTLR_ENABLE     0x67u  /* M | TRE | AFE | CFRE | CFIE */
#define QCOM_SMMU_CB_MAIR0_DEFAULT    0x000444FFu

typedef struct QcomSmmuInfo {
    UINT32 idr0, idr1, idr2;
    UINT32 numSmr;       /* stream-match slots (<= QCOM_SMMU_MAX_SMR) */
    UINT32 numCb;        /* context banks 2..128 */
    UINT32 tablePages;   /* SMR/S2CR table pages before the CBs (1..128) */
    UINT32 iasBits;      /* input address size from IDR2.IAS encoding */
    UINT32 sidMask;      /* valid SID bits (0xFFFF with EXIDS, else 0x7FFF) */
    BOOL   exids;
    BOOL   s1Supported;
    BOOL   ptfs4k;
} QcomSmmuInfo;

typedef struct QcomAppsSmmu {
    QcomRegIo io;
    QcomSmmuInfo info;
    UINT32 ownedSmr[QCOM_SMMU_MAX_SMR / 32u]; /* slots this module owns */
    UINT32 ownedCb[QCOM_SMMU_MAX_CB / 32u];   /* banks this module enabled */
} QcomAppsSmmu;

/* Reads and validates IDR0/1/2: stage-1 AArch64, 4 KiB page tables, geometry within the
 * 0x100000 window. */
INT32 qcomAppsSmmuInit(QcomAppsSmmu *smmu, const QcomRegIo *io);

/* Context-bank register offset (inside the SMMU window) for `bank`. */
UINT32 qcomAppsSmmuCbOffset(const QcomAppsSmmu *smmu, UINT32 bank);

/* Programs a stage-1 context bank for the page table `pt` and enables translation
 * (SCTLR = 0x67) after a per-context TLBI. Refuses (QCOM_ERR_BUSY) if the bank already has
 * SCTLR.M set, i.e. a firmware translation is live. CBAR/CBA2R are programmed to the coherent
 * stage-1 format (CBA2R.VA64 = 1) as part of the takeover. */
INT32 qcomAppsSmmuAttachDomain(QcomAppsSmmu *smmu, UINT32 bank, const IoSmmuPgtable *pt);

/* Claims a stream-match slot for `sid`/`mask` -> `bank`. Refuses overlapping valid SMRs not
 * identical to this mapping, a bank not attached by AttachDomain, or an SID outside the SID
 * mask width.
 * Writes S2CR first, then SMR; verifies readback; on failure restores SMR=0. */
INT32 qcomAppsSmmuTakeStream(QcomAppsSmmu *smmu, UINT16 sid, UINT16 mask, UINT32 bank,
                             UINT32 *outSlot);

/* Releases a slot previously taken by this module: SMR=0 first, then S2CR=fault. */
INT32 qcomAppsSmmuReleaseStream(QcomAppsSmmu *smmu, UINT32 slot);

/* Per-context TLBIALL + TLBSYNC + status poll (never the global TLBIALLNSNH). */
INT32 qcomAppsSmmuTlbInvalidate(QcomAppsSmmu *smmu, UINT32 bank, UINT32 timeoutUs, UINT32 *outStatus);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_APPS_SMMU_H */
