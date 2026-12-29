/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomRpmh.cpp — SM8750 RPMh command-db parser and APPS RSC DRV TCS driver.
 * See QcomRpmh.h for the register layout and the transaction contract. */
#include "types.h"
#include "QcomRpmh.h"

namespace {

inline UINT16 Rd16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | (UINT16)((UINT16)p[1] << 8));
}

inline UINT32 Rd32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

VOID ZeroBytes(VOID *p, UINTN n)
{
    UINT8 *b = (UINT8 *)p;
    for (UINTN i = 0; i < n; ++i) {
        b[i] = 0;
    }
}

BOOL InRange(UINT64 at, UINT64 len, UINT64 size)
{
    return (at <= size && len <= size - at) ? (BOOL)1 : (BOOL)0;
}

UINT32 StrLen8(const CHAR8 *s)
{
    UINT32 n = 0;
    while (s != 0 && s[n] != '\0' && n <= QCOM_RPMH_CMD_DB_NAME_BYTES) {
        ++n;
    }
    return n;
}

/* Compares one 8-byte, NUL-padded cmd-db name against a C string (<= 8 chars). */
BOOL NameMatches(const UINT8 *entry, const CHAR8 *name)
{
    if (entry == 0 || name == 0) {
        return (BOOL)0;
    }
    /* Bound the name by its own NUL first: a short string literal must not be indexed
     * past its terminator when the 8-byte entry field is longer than the name. */
    UINT32 len = 0;
    while (len < QCOM_RPMH_CMD_DB_NAME_BYTES && name[len] != '\0') {
        ++len;
    }
    for (UINT32 i = 0; i < QCOM_RPMH_CMD_DB_NAME_BYTES; ++i) {
        const UINT8 want = (i < len) ? (UINT8)name[i] : (UINT8)0;
        if (entry[i] != want) {
            return (BOOL)0;
        }
    }
    return (BOOL)1;
}

inline UINT32 TcsBase(UINT32 rscBase, const QcomRpmhTcsLayout *l, UINT32 slot)
{
    (VOID)l;
    return rscBase + QCOM_SOC_APPS_RSC_TCS_OFFSET + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
}

/* Writes a register and checks the readback (a gated-off TCS reads 0). */
INT32 WriteChecked(const QcomRegIo *io, UINT32 offset, UINT32 value)
{
    for (UINT32 i = 0; i < 4u; ++i) {
        io->wr32(io->ctx, offset, value);
        if (io->rd32(io->ctx, offset) == value) {
            return QCOM_OK;
        }
        if (io->udelay != 0) {
            io->udelay(io->ctx, 1u);
        }
    }
    return QCOM_ERR_IO;
}

/* Software + hardware slot acquisition. Only reads until a quiet slot is found, so a
 * fully busy RSC is refused without touching any register. */
INT32 AcquireQuietTcs(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *l,
                      QcomRpmhPool *pool, UINT32 *outSlot)
{
    const UINT32 tcsBlock = rscBase + QCOM_SOC_APPS_RSC_TCS_OFFSET;
    const UINT32 irqStatus = io->rd32(io->ctx, tcsBlock + QCOM_RPMH_DRV_IRQ_STATUS);
    for (UINT32 tries = 0; tries < pool->tcsCount; ++tries) {
        UINT32 slot = 0;
        if (qcomRpmhPoolAcquire(pool, &slot) != QCOM_OK) {
            return QCOM_ERR_BUSY;
        }
        const UINT32 base = TcsBase(rscBase, l, slot);
        const UINT32 control = io->rd32(io->ctx, base + l->control);
        const UINT32 enable = io->rd32(io->ctx, base + l->enable);
        const UINT32 wait = io->rd32(io->ctx, base + l->waitForCmpl);
        const UINT32 status = io->rd32(io->ctx, base + l->status);
        if ((control == 0u) && (enable == 0u) && (wait == 0u) && (status == 0u) &&
            ((irqStatus & ((UINT32)1u << slot)) == 0u)) {
            *outSlot = slot;
            return QCOM_OK;
        }
        qcomRpmhPoolRelease(pool, slot);
    }
    return QCOM_ERR_BUSY;
}

/* Undoes whatever a partial transaction may have armed and gives the slot back. Safe to
 * call on every exit path after AcquireQuietTcs(). */
VOID FinishTcs(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *l,
               QcomRpmhPool *pool, UINT32 slot, UINT32 irqEnableSaved)
{
    const UINT32 tcsBlock = rscBase + QCOM_SOC_APPS_RSC_TCS_OFFSET;
    const UINT32 base = TcsBase(rscBase, l, slot);
    const UINT32 bit = (UINT32)1u << slot;

    (VOID)WriteChecked(io, base + l->control, QCOM_RPMH_TCS_AMC_ENABLE);
    (VOID)WriteChecked(io, base + l->control, 0u);
    (VOID)WriteChecked(io, base + l->enable, 0u);
    (VOID)WriteChecked(io, base + l->waitForCmpl, 0u);
    io->wr32(io->ctx, tcsBlock + QCOM_RPMH_DRV_IRQ_CLEAR, bit);
    {
        const UINT32 current = io->rd32(io->ctx, tcsBlock + QCOM_RPMH_DRV_IRQ_ENABLE);
        const UINT32 restored = (current & ~bit) | (irqEnableSaved & bit);
        if (restored != current) {
            io->wr32(io->ctx, tcsBlock + QCOM_RPMH_DRV_IRQ_ENABLE, restored);
        }
    }
    qcomRpmhPoolRelease(pool, slot);
}

} /* namespace */

extern "C" {

INT32 qcomRpmhCmdDbParse(const UINT8 *db, UINTN size, const CHAR8 *name, QcomRpmhResource *out)
{
    if (db == 0 || name == 0 || out == 0) {
        return QCOM_ERR_ARG;
    }
    ZeroBytes(out, sizeof(*out));
    if (StrLen8(name) > QCOM_RPMH_CMD_DB_NAME_BYTES || StrLen8(name) == 0u) {
        return QCOM_ERR_ARG;
    }
    if (size < QCOM_RPMH_CMD_DB_HEADER || Rd32(db + 4u) != QCOM_RPMH_CMD_DB_MAGIC) {
        return QCOM_ERR_NODEV;
    }

    for (UINT32 s = 0; s < QCOM_RPMH_CMD_DB_SLAVES; ++s) {
        const UINT8 *slave = db + 8u + (UINTN)(QCOM_RPMH_CMD_DB_SLAVE_BYTES * s);
        if (Rd16(slave) == 0u) {
            break;
        }
        const UINT64 heads = (UINT64)QCOM_RPMH_CMD_DB_HEADER + Rd16(slave + 2u);
        const UINT64 data = (UINT64)QCOM_RPMH_CMD_DB_HEADER + Rd16(slave + 4u);
        const UINT32 entries = Rd16(slave + 6u);
        if (!InRange(heads, (UINT64)entries * QCOM_RPMH_CMD_DB_ENTRY_BYTES, size)) {
            return QCOM_ERR_PROTOCOL;
        }
        for (UINT32 e = 0; e < entries; ++e) {
            const UINT8 *entry = db + heads + (UINT64)e * QCOM_RPMH_CMD_DB_ENTRY_BYTES;
            if (!NameMatches(entry, name)) {
                continue;
            }
            const UINT32 address = Rd32(entry + 16u);
            const UINT32 auxLen = Rd16(entry + 20u);
            const UINT64 auxAt = data + Rd16(entry + 22u);
            if (address == 0u || !InRange(auxAt, auxLen, size)) {
                return QCOM_ERR_PROTOCOL;
            }
            out->address = address;
            out->priority0 = Rd32(entry + 8u);
            out->priority1 = Rd32(entry + 12u);
            for (UINT32 i = 0; i < QCOM_RPMH_CMD_DB_NAME_BYTES && name[i] != '\0'; ++i) {
                out->name[i] = name[i];
            }
            for (UINT64 l = 0; (l + 2u) <= auxLen && out->levelCount < QCOM_RPMH_CMD_DB_MAX_LEVELS; l += 2u) {
                const UINT16 level = Rd16(db + auxAt + l);
                if (out->levelCount != 0u && level == 0u) {
                    break; /* zero padding ends the table; level 0 itself is legal first */
                }
                out->levels[out->levelCount++] = level;
            }
            out->valid = (BOOL)1;
            return QCOM_OK;
        }
    }
    return QCOM_ERR_NODEV;
}

INT32 qcomRpmhLevelIndex(const QcomRpmhResource *res, UINT32 voteLevel,
                         UINT32 *outIndex, BOOL *outExact)
{
    if (res == 0 || outIndex == 0) {
        return QCOM_ERR_ARG;
    }
    if (!res->valid || res->levelCount == 0u || res->levelCount > QCOM_RPMH_CMD_DB_MAX_LEVELS) {
        return QCOM_ERR_PROTOCOL;
    }
    if (voteLevel == 0u) {
        *outIndex = 0u;
        if (outExact != 0) {
            *outExact = (BOOL)1;
        }
        return QCOM_OK;
    }
    for (UINT32 i = 0; i < res->levelCount; ++i) {
        if ((UINT32)res->levels[i] >= voteLevel) {
            *outIndex = i;
            if (outExact != 0) {
                *outExact = ((UINT32)res->levels[i] == voteLevel) ? (BOOL)1 : (BOOL)0;
            }
            return QCOM_OK;
        }
    }
    return QCOM_ERR_RANGE;
}

INT32 qcomRpmhRscProbe(const QcomRegIo *io, UINT32 rscBase, QcomRpmhRscInfo *out)
{
    if (!qcomRegIoValid(io) || out == 0) {
        return QCOM_ERR_ARG;
    }
    const UINT32 hw = io->rd32(io->ctx, rscBase + QCOM_RPMH_RSC_HW_VERSION);
    const UINT32 cfg = io->rd32(io->ctx, rscBase + QCOM_RPMH_RSC_HW_CONFIG);
    out->hwVersion = hw;
    out->hwMajor = (hw >> QCOM_RPMH_HW_MAJOR_SHIFT) & QCOM_RPMH_HW_MAJOR_MASK;
    out->ntcs = (cfg >> QCOM_RPMH_CONFIG_NTCS_SHIFT) & QCOM_RPMH_CONFIG_NTCS_MASK;
    out->ncmd = (cfg >> QCOM_RPMH_CONFIG_NCMD_SHIFT) & QCOM_RPMH_CONFIG_NCMD_MASK;
    if ((out->hwMajor != 2u && out->hwMajor != 3u) || out->ntcs < 3u || out->ntcs > 16u ||
        out->ncmd < 1u || out->ncmd > 16u) {
        return QCOM_ERR_PROTOCOL;
    }
    return QCOM_OK;
}

INT32 qcomRpmhLayout(UINT32 hwMajor, UINT32 ncmd, QcomRpmhTcsLayout *out)
{
    if (out == 0) {
        return QCOM_ERR_ARG;
    }
    ZeroBytes(out, sizeof(*out));
    out->hwMajor = hwMajor;
    if (ncmd == 0u) {
        ncmd = 1u;
    }
    out->maxCmds = (ncmd > QCOM_RPMH_TCS_MAX_CMDS) ? QCOM_RPMH_TCS_MAX_CMDS : ncmd;
    if (hwMajor == 2u) {
        out->waitForCmpl = 0x10u;
        out->control = 0x14u;
        out->status = 0x18u;
        out->enable = 0x1Cu;
        out->cmdMsgId = 0x30u;
        out->cmdAddr = 0x34u;
        out->cmdData = 0x38u;
        out->cmdStatus = 0x3Cu;
        out->msgStride = 20u;
    } else if (hwMajor == 3u) {
        out->waitForCmpl = 0x20u;
        out->control = 0x24u;
        out->status = 0x28u;
        out->enable = 0x2Cu;
        out->cmdMsgId = 0x34u;
        out->cmdAddr = 0x38u;
        out->cmdData = 0x3Cu;
        out->cmdStatus = 0x40u;
        out->msgStride = 24u;
    } else {
        return QCOM_ERR_UNSUPPORTED;
    }
    return QCOM_OK;
}

VOID qcomRpmhPoolInit(QcomRpmhPool *pool, UINT32 tcsCount)
{
    if (pool == 0) {
        return;
    }
    pool->usedMask = 0u;
    pool->poisonedMask = 0u;
    pool->next = 0u;
    pool->tcsCount = (tcsCount == 0u) ? 1u : ((tcsCount > QCOM_RPMH_TCS_MAX_CMDS) ? QCOM_RPMH_TCS_MAX_CMDS : tcsCount);
}

INT32 qcomRpmhPoolAcquire(QcomRpmhPool *pool, UINT32 *outTcs)
{
    if (pool == 0 || outTcs == 0 || pool->tcsCount == 0u || pool->tcsCount > QCOM_RPMH_TCS_MAX_CMDS) {
        return QCOM_ERR_ARG;
    }
    for (UINT32 i = 0; i < pool->tcsCount; ++i) {
        const UINT32 slot = (pool->next + i) % pool->tcsCount;
        const UINT32 bit = (UINT32)1u << slot;
        if (((pool->usedMask | pool->poisonedMask) & bit) == 0u) {
            pool->usedMask |= bit;
            pool->next = (slot + 1u) % pool->tcsCount;
            *outTcs = slot;
            return QCOM_OK;
        }
    }
    return QCOM_ERR_BUSY;
}

VOID qcomRpmhPoolRelease(QcomRpmhPool *pool, UINT32 tcs)
{
    if (pool == 0 || tcs >= pool->tcsCount || tcs >= QCOM_RPMH_TCS_MAX_CMDS) {
        return;
    }
    pool->usedMask &= ~((UINT32)1u << tcs);
}

VOID qcomRpmhPoolPoison(QcomRpmhPool *pool, UINT32 tcs)
{
    if (pool == 0 || tcs >= pool->tcsCount || tcs >= QCOM_RPMH_TCS_MAX_CMDS) {
        return;
    }
    const UINT32 bit = (UINT32)1u << tcs;
    pool->poisonedMask |= bit;
    pool->usedMask &= ~bit;
}

UINT32 qcomRpmhPoolPoisonedMask(const QcomRpmhPool *pool)
{
    return (pool == 0) ? 0u : pool->poisonedMask;
}

INT32 qcomRpmhSendActive(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *layout,
                         QcomRpmhPool *pool, const QcomRpmhCmd *cmds, UINT32 count,
                         UINT32 timeoutUs, UINT32 pollUs, QcomRpmhResult *out)
{
    if (!qcomRegIoValid(io) || layout == 0 || pool == 0 || cmds == 0 || out == 0 || count == 0u) {
        return QCOM_ERR_ARG;
    }
    ZeroBytes(out, sizeof(*out));
    if (count > layout->maxCmds || layout->maxCmds == 0u) {
        return QCOM_ERR_ARG;
    }
    for (UINT32 i = 0; i < count; ++i) {
        if (cmds[i].addr == 0u) {
            return QCOM_ERR_ARG;
        }
    }
    if (layout->hwMajor != 2u && layout->hwMajor != 3u) {
        return QCOM_ERR_UNSUPPORTED;
    }
    const UINT32 hw = io->rd32(io->ctx, rscBase + QCOM_RPMH_RSC_HW_VERSION);
    const UINT32 major = (hw >> QCOM_RPMH_HW_MAJOR_SHIFT) & QCOM_RPMH_HW_MAJOR_MASK;
    if (major != layout->hwMajor) {
        return QCOM_ERR_UNSUPPORTED;
    }
    if (pollUs == 0u) {
        pollUs = 1u;
    }

    UINT32 slot = 0;
    const INT32 acquired = AcquireQuietTcs(io, rscBase, layout, pool, &slot);
    if (acquired != QCOM_OK) {
        return acquired;
    }

    const UINT32 tcsBlock = rscBase + QCOM_SOC_APPS_RSC_TCS_OFFSET;
    const UINT32 base = TcsBase(rscBase, layout, slot);
    const UINT32 bit = (UINT32)1u << slot;
    const UINT32 irqEnableSaved = io->rd32(io->ctx, tcsBlock + QCOM_RPMH_DRV_IRQ_ENABLE);
    INT32 rc = QCOM_OK;

    /* Mask this TCS's completion interrupt; every other bit is preserved. */
    rc = WriteChecked(io, tcsBlock + QCOM_RPMH_DRV_IRQ_ENABLE, irqEnableSaved & ~bit);

    /* Program commands: msgid 0x10108 = write, response required, 8-byte message. */
    for (UINT32 i = 0; i < count && rc == QCOM_OK; ++i) {
        const UINT32 cmdbase = base + layout->cmdMsgId + i * layout->msgStride;
        rc = WriteChecked(io, cmdbase, QCOM_RPMH_CMD_MSGID_DEFAULT);
        if (rc == QCOM_OK) {
            rc = WriteChecked(io, cmdbase + (layout->cmdAddr - layout->cmdMsgId), cmds[i].addr);
        }
        if (rc == QCOM_OK) {
            rc = WriteChecked(io, cmdbase + (layout->cmdData - layout->cmdMsgId), cmds[i].data);
        }
    }

    UINT32 waitMask = 0u;
    for (UINT32 i = 0; i < count; ++i) {
        if (cmds[i].waitForCompletion) {
            waitMask |= (UINT32)1u << i;
        }
    }
    const UINT32 enableMask = (count >= 16u) ? 0xFFFFu : (((UINT32)1u << count) - 1u);
    if (rc == QCOM_OK) {
        rc = WriteChecked(io, base + layout->waitForCmpl, waitMask);
    }
    if (rc == QCOM_OK) {
        rc = WriteChecked(io, base + layout->enable, enableMask);
    }
    if (rc == QCOM_OK) {
        rc = WriteChecked(io, base + layout->control, QCOM_RPMH_TCS_AMC_ENABLE);
    }

    if (rc == QCOM_OK) {
        /* AMC enable and trigger must be two separate stores. The trigger store is
         * intentionally not read back: hardware consumes the trigger bit. */
        io->wr32(io->ctx, base + layout->control, QCOM_RPMH_TCS_AMC_ENABLE | QCOM_RPMH_TCS_AMC_TRIGGER);
        out->triggered = (BOOL)1;
        out->tcs = slot;
        out->hwVersion = hw;
        out->commands = count;

        /* Completion: TCS_STATUS == 1 and every command status word reports DONE. */
        for (UINT32 elapsed = 0;; elapsed += pollUs) {
            const UINT32 status = io->rd32(io->ctx, base + layout->status);
            BOOL done = (status == 1u) ? (BOOL)1 : (BOOL)0;
            for (UINT32 i = 0; i < count; ++i) {
                const UINT32 cs = io->rd32(io->ctx, base + layout->cmdMsgId + i * layout->msgStride +
                                           (layout->cmdStatus - layout->cmdMsgId));
                out->commandStatus[i] = cs;
                if (cs == QCOM_RPMH_CMD_STATUS_INVALID ||
                    (cs & QCOM_RPMH_CMD_STATUS_DONE) != QCOM_RPMH_CMD_STATUS_DONE) {
                    done = (BOOL)0;
                }
            }
            out->statusWord = status;
            if (done) {
                rc = QCOM_OK;
                break;
            }
            if (elapsed >= timeoutUs) {
                rc = QCOM_ERR_TIMEOUT;
                break;
            }
            if (io->udelay != 0) {
                io->udelay(io->ctx, pollUs);
            }
        }
    }

    if (rc == QCOM_ERR_TIMEOUT) {
        /* Never clear or reuse a TCS whose hardware completion timed out. */
        qcomRpmhPoolPoison(pool, slot);
    } else {
        FinishTcs(io, rscBase, layout, pool, slot, irqEnableSaved);
    }
    return rc;
}

INT32 qcomRpmhVoteArc(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *layout,
                      QcomRpmhPool *pool, const QcomRpmhResource *res, UINT32 voteLevel,
                      UINT32 timeoutUs, UINT32 pollUs, QcomRpmhResult *out)
{
    UINT32 index = 0;
    if (res == 0 || !res->valid) {
        return QCOM_ERR_ARG;
    }
    const INT32 lrc = qcomRpmhLevelIndex(res, voteLevel, &index, 0);
    if (lrc != QCOM_OK) {
        return lrc;
    }
    QcomRpmhCmd cmd;
    cmd.addr = res->address;
    cmd.data = index;
    cmd.waitForCompletion = (BOOL)1;
    return qcomRpmhSendActive(io, rscBase, layout, pool, &cmd, 1u, timeoutUs, pollUs, out);
}

} /* extern "C" */
