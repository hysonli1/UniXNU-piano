/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomAppsSmmu.cpp — Apps SMMU context-bank takeover and stream-match guard. */
#include "types.h"
#include "QcomAppsSmmu.h"

namespace {

inline UINT32 AddressBits(UINT32 code)
{
    switch (code & 0xFu) {
    case 0u: return 32u;
    case 1u: return 36u;
    case 2u: return 40u;
    case 3u: return 42u;
    case 4u: return 44u;
    case 5u: return 48u;
    default: return 0u;
    }
}

inline BOOL IoValid(const QcomAppsSmmu *smmu)
{
    return (smmu != 0 && qcomRegIoValid(&smmu->io)) ? (BOOL)1 : (BOOL)0;
}

inline UINT32 Rd(const QcomAppsSmmu *s, UINT32 off)
{
    return s->io.rd32(s->io.ctx, off);
}

inline VOID Wr(const QcomAppsSmmu *s, UINT32 off, UINT32 value)
{
    s->io.wr32(s->io.ctx, off, value);
}

inline BOOL BitSet(const UINT32 *map, UINT32 bit)
{
    return ((map[bit / 32u] & ((UINT32)1u << (bit % 32u))) != 0u) ? (BOOL)1 : (BOOL)0;
}

inline VOID SetBit(UINT32 *map, UINT32 bit)
{
    map[bit / 32u] |= (UINT32)1u << (bit % 32u);
}

inline VOID ClearBit(UINT32 *map, UINT32 bit)
{
    map[bit / 32u] &= ~((UINT32)1u << (bit % 32u));
}

INT32 WriteVerify(const QcomAppsSmmu *s, UINT32 off, UINT32 value)
{
    Wr(s, off, value);
    return (Rd(s, off) == value) ? QCOM_OK : QCOM_ERR_IO;
}

/* Per-context TLBIALL + TLBSYNC + status poll. */
INT32 TlbSync(const QcomAppsSmmu *s, UINT32 cb, UINT32 timeoutUs, UINT32 *outStatus)
{
    Wr(s, cb + QCOM_SMMU_CB_TLBIALL, 0xFFFFFFFFu);
    Wr(s, cb + QCOM_SMMU_CB_TLBSYNC, 0xFFFFFFFFu);
    UINT32 status = 0;
    const UINT32 limit = (timeoutUs == 0u) ? 1u : timeoutUs;
    for (UINT32 i = 0; i < limit; ++i) {
        status = Rd(s, cb + QCOM_SMMU_CB_TLBSTATUS);
        if ((status & 1u) == 0u) {
            if (outStatus != 0) {
                *outStatus = status;
            }
            return QCOM_OK;
        }
        if (s->io.udelay != 0) {
            s->io.udelay(s->io.ctx, 1u);
        }
    }
    if (outStatus != 0) {
        *outStatus = status;
    }
    return QCOM_ERR_TIMEOUT;
}

} /* namespace */

extern "C" {

INT32 qcomAppsSmmuInit(QcomAppsSmmu *smmu, const QcomRegIo *io)
{
    if (smmu == 0 || !qcomRegIoValid(io)) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)smmu;
    for (UINTN i = 0; i < sizeof(*smmu); ++i) {
        zp[i] = 0u;
    }
    smmu->io = *io;
    QcomSmmuInfo *info = &smmu->info;
    info->idr0 = Rd(smmu, QCOM_SMMU_REG_IDR0);
    info->idr1 = Rd(smmu, QCOM_SMMU_REG_IDR1);
    info->idr2 = Rd(smmu, QCOM_SMMU_REG_IDR2);
    info->numSmr = info->idr0 & QCOM_SMMU_IDR0_NUMSMR_MASK;
    info->numCb = info->idr1 & QCOM_SMMU_IDR1_NUMCB_MASK;
    info->tablePages = 1u << (((info->idr1 >> 28) & 7u) + 1u);
    info->exids = ((info->idr0 & QCOM_SMMU_IDR0_EXIDS) != 0u) ? (BOOL)1 : (BOOL)0;
    info->sidMask = info->exids ? 0xFFFFu : 0x7FFFu;
    info->s1Supported = ((info->idr0 & QCOM_SMMU_IDR0_S1TS) != 0u) ? (BOOL)1 : (BOOL)0;
    info->ptfs4k = ((info->idr2 & QCOM_SMMU_IDR2_PTFS4K) != 0u) ? (BOOL)1 : (BOOL)0;
    info->iasBits = AddressBits(info->idr2 & 0xFu);
    if (!info->s1Supported || !info->ptfs4k ||
        (info->idr1 & ((UINT32)1u << 31)) != 0u || /* 64 KiB page tables are not supported here */
        info->numSmr == 0u || info->numSmr > QCOM_SMMU_MAX_SMR ||
        info->numCb < 2u || info->numCb > QCOM_SMMU_MAX_CB ||
        info->tablePages > QCOM_SMMU_MAX_TABLES_PAGES ||
        (info->tablePages + info->numCb) * 0x1000u > QCOM_SOC_APPS_SMMU_SIZE ||
        info->iasBits < 32u || info->iasBits > 48u) {
        return QCOM_ERR_UNSUPPORTED;
    }
    return QCOM_OK;
}

UINT32 qcomAppsSmmuCbOffset(const QcomAppsSmmu *smmu, UINT32 bank)
{
    if (smmu == 0) {
        return 0u;
    }
    return (smmu->info.tablePages + bank) * 0x1000u;
}

INT32 qcomAppsSmmuAttachDomain(QcomAppsSmmu *smmu, UINT32 bank, const IoSmmuPgtable *pt)
{
    if (!IoValid(smmu) || pt == 0 || pt->rootVa == 0 || bank >= smmu->info.numCb ||
        pt->granule > IO_SMMU_GRANULE_16K || pt->vaBits < 32u || pt->vaBits > smmu->info.iasBits) {
        return QCOM_ERR_ARG;
    }
    const UINT32 cb = qcomAppsSmmuCbOffset(smmu, bank);
    const UINT32 sctlrBefore = Rd(smmu, cb + QCOM_SMMU_CB_SCTLR);
    if ((sctlrBefore & 1u) != 0u) {
        return QCOM_ERR_BUSY; /* a firmware translation is live: never modify it */
    }
    INT32 rc = WriteVerify(smmu, QCOM_SMMU_REG_CBA2R_BASE + 4u * bank, QCOM_SMMU_CBA2R_VA64);
    if (rc == QCOM_OK) {
        rc = WriteVerify(smmu, QCOM_SMMU_REG_CBAR_BASE + 4u * bank, QCOM_SMMU_CBAR_S1_COHERENT);
    }
    if (rc != QCOM_OK) {
        return rc;
    }
    Wr(smmu, cb + QCOM_SMMU_CB_SCTLR, 0u);
    Wr(smmu, cb + QCOM_SMMU_CB_TTBCR2, ((smmu->info.idr2 >> 4) & 7u) | (7u << 15));
    const UINT32 ttbr0Lo = (UINT32)(pt->rootPa & 0xFFFFFFFFu);
    const UINT32 ttbr0Hi = (UINT32)((pt->rootPa >> 32) & 0xFFFFu) | ((bank & 0xFFu) << 16);
    const UINT32 ttbr1Hi = (bank & 0xFFu) << 16;
    Wr(smmu, cb + QCOM_SMMU_CB_TTBR0, ttbr0Lo);
    Wr(smmu, cb + QCOM_SMMU_CB_TTBR0HI, ttbr0Hi);
    Wr(smmu, cb + QCOM_SMMU_CB_TTBR1, 0u);
    Wr(smmu, cb + QCOM_SMMU_CB_TTBR1HI, ttbr1Hi);
    const UINT32 tg0 = (pt->granule == IO_SMMU_GRANULE_16K) ? 2u : 0u;
    const UINT32 ttbcr = (64u - pt->vaBits) | (1u << 8) | (1u << 10) | (tg0 << 14) | (1u << 23);
    Wr(smmu, cb + QCOM_SMMU_CB_TTBCR, ttbcr);
    Wr(smmu, cb + QCOM_SMMU_CB_MAIR0, QCOM_SMMU_CB_MAIR0_DEFAULT);
    Wr(smmu, cb + QCOM_SMMU_CB_MAIR1, 0u);
    (VOID)WriteVerify(smmu, cb + QCOM_SMMU_CB_FSR, Rd(smmu, cb + QCOM_SMMU_CB_FSR)); /* clear stale FSR */

    UINT32 tlbStatus = 0;
    rc = TlbSync(smmu, cb, 100000u, &tlbStatus);
    if (rc != QCOM_OK) {
        return rc;
    }
    rc = WriteVerify(smmu, cb + QCOM_SMMU_CB_SCTLR, QCOM_SMMU_CB_SCTLR_ENABLE);
    if (rc != QCOM_OK) {
        Wr(smmu, cb + QCOM_SMMU_CB_SCTLR, 0u);
        return rc;
    }
    if (Rd(smmu, cb + QCOM_SMMU_CB_TTBR0) != ttbr0Lo ||
        Rd(smmu, cb + QCOM_SMMU_CB_TTBR0HI) != ttbr0Hi ||
        Rd(smmu, cb + QCOM_SMMU_CB_TTBCR) != ttbcr) {
        Wr(smmu, cb + QCOM_SMMU_CB_SCTLR, 0u);
        return QCOM_ERR_IO;
    }
    SetBit(smmu->ownedCb, bank);
    return QCOM_OK;
}

INT32 qcomAppsSmmuTakeStream(QcomAppsSmmu *smmu, UINT16 sid, UINT16 mask, UINT32 bank, UINT32 *outSlot)
{
    if (!IoValid(smmu) || outSlot == 0 || bank >= smmu->info.numCb) {
        return QCOM_ERR_ARG;
    }
    if ((((UINT32)sid & ~smmu->info.sidMask) != 0u) || (((UINT32)mask & ~smmu->info.sidMask) != 0u)) {
        return QCOM_ERR_RANGE;
    }
    /* A stream may only select a context bank this unit attached (translation enabled and
     * owned); a bank still under firmware control is never hijacked. */
    if (!BitSet(smmu->ownedCb, bank)) {
        return QCOM_ERR_BUSY;
    }
    UINT32 freeSlot = 0xFFFFFFFFu;
    UINT32 exactSlot = 0xFFFFFFFFu;
    for (UINT32 i = 0; i < smmu->info.numSmr; ++i) {
        const UINT32 smr = Rd(smmu, QCOM_SMMU_REG_SMR_BASE + 4u * i);
        if ((smr & QCOM_SMMU_SMR_VALID) == 0u) {
            if (freeSlot == 0xFFFFFFFFu) {
                freeSlot = i;
            }
            continue;
        }
        const UINT32 s2cr = Rd(smmu, QCOM_SMMU_REG_S2CR_BASE + 4u * i);
        const UINT32 esid = smr & QCOM_SMMU_SMR_SID_MASK;
        const UINT32 emask = (smr >> QCOM_SMMU_SMR_MASK_SHIFT) & 0x7FFFu;
        if ((((esid ^ (UINT32)sid) & ~(emask | (UINT32)mask)) & smmu->info.sidMask) == 0u) {
            const BOOL ours = (esid == (UINT32)sid && emask == ((UINT32)mask & 0x7FFFu) &&
                               (s2cr & QCOM_SMMU_S2CR_TYPE_MASK) == 0u &&
                               (s2cr & QCOM_SMMU_S2CR_CBNDX_MASK) == bank) ? (BOOL)1 : (BOOL)0;
            if (!ours) {
                return QCOM_ERR_BUSY; /* protected overlapping stream */
            }
            exactSlot = i;
        }
    }
    if (exactSlot != 0xFFFFFFFFu) {
        SetBit(smmu->ownedSmr, exactSlot);
        *outSlot = exactSlot;
        return QCOM_OK;
    }
    if (freeSlot == 0xFFFFFFFFu) {
        return QCOM_ERR_BUSY;
    }
    /* S2CR first (points at the context bank), then SMR valid. */
    INT32 rc = WriteVerify(smmu, QCOM_SMMU_REG_S2CR_BASE + 4u * freeSlot, bank & QCOM_SMMU_S2CR_CBNDX_MASK);
    if (rc != QCOM_OK) {
        return rc;
    }
    const UINT32 smrValue = QCOM_SMMU_SMR_VALID |
                            ((UINT32)mask << QCOM_SMMU_SMR_MASK_SHIFT) |
                            ((UINT32)sid & QCOM_SMMU_SMR_SID_MASK);
    rc = WriteVerify(smmu, QCOM_SMMU_REG_SMR_BASE + 4u * freeSlot, smrValue);
    if (rc != QCOM_OK) {
        Wr(smmu, QCOM_SMMU_REG_SMR_BASE + 4u * freeSlot, 0u);
        Wr(smmu, QCOM_SMMU_REG_S2CR_BASE + 4u * freeSlot, QCOM_SMMU_S2CR_FAULT);
        return rc;
    }
    SetBit(smmu->ownedSmr, freeSlot);
    *outSlot = freeSlot;
    return QCOM_OK;
}

INT32 qcomAppsSmmuReleaseStream(QcomAppsSmmu *smmu, UINT32 slot)
{
    if (!IoValid(smmu) || slot >= smmu->info.numSmr) {
        return QCOM_ERR_ARG;
    }
    if (!BitSet(smmu->ownedSmr, slot)) {
        return QCOM_ERR_PERM;
    }
    INT32 rc = WriteVerify(smmu, QCOM_SMMU_REG_SMR_BASE + 4u * slot, 0u);
    if (rc == QCOM_OK) {
        rc = WriteVerify(smmu, QCOM_SMMU_REG_S2CR_BASE + 4u * slot, QCOM_SMMU_S2CR_FAULT);
    }
    if (rc == QCOM_OK) {
        ClearBit(smmu->ownedSmr, slot);
    }
    return rc;
}

INT32 qcomAppsSmmuTlbInvalidate(QcomAppsSmmu *smmu, UINT32 bank, UINT32 timeoutUs, UINT32 *outStatus)
{
    if (!IoValid(smmu) || bank >= smmu->info.numCb) {
        return QCOM_ERR_ARG;
    }
    return TlbSync(smmu, qcomAppsSmmuCbOffset(smmu, bank), timeoutUs, outStatus);
}

} /* extern "C" */
