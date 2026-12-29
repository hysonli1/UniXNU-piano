/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsDualBootGuard.h — Android + macOS dual-boot LUN0 GPT parser and strict write guard.
 *
 * Scope: Android + macOS dual-boot only. There is no Windows boot support; Windows/NTFS
 * partition names are denylisted so a mislabelled or stale partition can never be written.
 *
 * Rules enforced by ufsWriteGuardCheck():
 *   - LUN 0 only; any write to lun != 0 is refused.
 *   - Only when stage == PIANO_DRV_STAGE_ACTIVE (3) and piano-ufs-write=1.
 *   - Never the primary GPT [0, firstUsable-1] or backup GPT [lastUsable+1, backupLba].
 *   - Never a denylisted Android/HyperOS/firmware or Windows/NTFS partition.
 *   - Only strictly inside an explicitly registered macOS window (APFS container or a
 *     validated manifest window) that overlaps no denylisted partition and no GPT area.
 *   - Empty (blocks == 0) and wrapping (lba + blocks < lba) ranges are refused.
 *
 * The GPT parser is read-only and uses a caller-owned scratch buffer of at least
 * kUfsGptScratchBytes (16 KiB); it never allocates that buffer on the stack.
 */
#pragma once
#ifndef PIANO_UFS_DUAL_BOOT_GUARD_H
#define PIANO_UFS_DUAL_BOOT_GUARD_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif
#include "BootArgsContract.h"

namespace piano {
namespace ufs {

/* ---------------------------------------------------------------------------------------
 * 4 KiB-sector GPT geometry (LUN 0).
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT32 kUfsGptSectorBytes = 4096u;
inline constexpr UINT32 kUfsGptEntrySize = 128u;
inline constexpr UINT32 kUfsGptMaxEntries = 128u;
inline constexpr UINT32 kUfsGptScratchBytes = kUfsGptMaxEntries * kUfsGptEntrySize; /* 16 KiB */
inline constexpr UINT32 kUfsGptNameChars = 36u; /* UTF-16LE code units in a GPT name */
inline constexpr UINT32 kUfsGptNameCap = 40u;   /* ASCII buffer incl. NUL */

/* 4 KiB-block reader: returns TRUE when the whole range was read. `lun` is always 0 for
 * the GPT parser. The buffer receives `blocks * 4096` bytes. */
using UfsRead4kFn = BOOL (*)(VOID *ctx, UINT32 lun, UINT64 lba, UINT32 blocks, UINT8 *buf);

struct UfsGptPartition {
    CHAR8 name[kUfsGptNameCap];
    UINT64 firstLba; /* inclusive */
    UINT64 lastLba;  /* inclusive */
};

struct UfsGptLayout {
    BOOL valid;
    UINT32 headerSize;
    UINT32 headerCrc;
    UINT32 entriesCrc;
    UINT32 entryCount;
    UINT32 entrySize;
    UINT32 partitionCount;
    UINT64 entriesLba;
    UINT64 firstUsable;
    UINT64 lastUsable;
    UINT64 backupLba;
    UfsGptPartition partitions[kUfsGptMaxEntries];
};

inline UINT32 ufsLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

inline UINT64 ufsLe64(const UINT8 *p)
{
    return (UINT64)ufsLe32(p) | ((UINT64)ufsLe32(p + 4) << 32);
}

/* Reflected IEEE CRC-32 (polynomial 0xEDB88320), the GPT checksum. */
inline UINT32 ufsCrc32(const UINT8 *data, UINT32 bytes)
{
    UINT32 crc = 0xFFFFFFFFu;
    for (UINT32 i = 0u; i < bytes; ++i) {
        crc ^= (UINT32)data[i];
        for (UINT32 bit = 0u; bit < 8u; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* GPT header CRC-32: the CRC field itself (bytes 16..19) is treated as zero. */
inline UINT32 ufsGptHeaderCrc(const UINT8 *header, UINT32 headerSize)
{
    UINT32 crc = 0xFFFFFFFFu;
    for (UINT32 i = 0u; i < headerSize; ++i) {
        const UINT8 b = (i >= 16u && i < 20u) ? 0u : header[i];
        crc ^= (UINT32)b;
        for (UINT32 bit = 0u; bit < 8u; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

inline CHAR8 ufsAsciiLower(CHAR8 c)
{
    return (c >= 'A' && c <= 'Z') ? (CHAR8)(c - 'A' + 'a') : c;
}

inline BOOL ufsNameEqualIgnoreCase(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < 256u; ++i) {
        const CHAR8 ca = ufsAsciiLower(a[i]);
        const CHAR8 cb = ufsAsciiLower(b[i]);
        if (ca != cb) {
            return (BOOL)0;
        }
        if (ca == 0) {
            return (BOOL)1;
        }
    }
    return (BOOL)0;
}

/* Android/HyperOS/firmware and Windows/NTFS partition names that may never be written. */
inline constexpr const CHAR8 *const kUfsDeniedPartitionNames[] = {
    "xbl", "xbl_a", "xbl_b", "xbl_config", "abl", "boot", "boot_a", "boot_b",
    "init_boot", "vendor_boot", "dtbo", "vbmeta", "super", "persist", "modemst1",
    "modemst2", "fsg", "fsc", "misc", "metadata", "frp", "cust", "rescue", "efs",
    "win", "windows", "esp_win", "msftdata",
};
inline constexpr UINT32 kUfsDeniedPartitionCount =
    (UINT32)(sizeof(kUfsDeniedPartitionNames) / sizeof(kUfsDeniedPartitionNames[0]));

inline BOOL ufsPartitionNameDenied(const CHAR8 *name)
{
    if (name == 0) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < kUfsDeniedPartitionCount; ++i) {
        if (ufsNameEqualIgnoreCase(name, kUfsDeniedPartitionNames[i]) != (BOOL)0) {
            return (BOOL)1;
        }
    }
    return (BOOL)0;
}

/* Decode the 36 UTF-16LE code units at entry offset 56 to ASCII. Non-ASCII code units
 * become '?' so a weird name can never masquerade as an allowlisted one. */
inline VOID ufsDecodeUtf16LeName(const UINT8 *entry, CHAR8 *out, UINT32 outCap)
{
    if (out == 0 || outCap == 0u) {
        return;
    }
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < kUfsGptNameChars && (n + 1u) < outCap; ++i) {
        const UINT16 unit =
            (UINT16)((UINT16)entry[56u + 2u * i] | ((UINT16)entry[57u + 2u * i] << 8));
        if (unit == 0u) {
            break;
        }
        out[n++] = (unit < 0x80u) ? (CHAR8)unit : (CHAR8)'?';
    }
    out[n] = 0;
}

/* ---------------------------------------------------------------------------------------
 * Primary GPT parser (read-only). `scratch` must point to at least kUfsGptScratchBytes
 * (16 KiB) of caller-owned storage. On failure `out` is left zeroed (valid == FALSE).
 * --------------------------------------------------------------------------------------- */
inline BOOL ufsGptParse(UfsRead4kFn read4k, VOID *ctx, UINT8 *scratch, UfsGptLayout *out)
{
    if (read4k == 0 || scratch == 0 || out == 0) {
        return (BOOL)0;
    }
    {
        UINT8 *zero = (UINT8 *)out;
        for (UINT32 i = 0u; i < (UINT32)sizeof(*out); ++i) {
            zero[i] = 0u;
        }
    }
    if (read4k(ctx, 0u, 1u, 1u, scratch) == (BOOL)0) {
        return (BOOL)0;
    }

    /* "EFI PART" signature, revision 0x00010000, header size 92..4096, reserved 0. */
    if (scratch[0] != 'E' || scratch[1] != 'F' || scratch[2] != 'I' || scratch[3] != ' ' ||
        scratch[4] != 'P' || scratch[5] != 'A' || scratch[6] != 'R' || scratch[7] != 'T') {
        return (BOOL)0;
    }
    const UINT32 revision = ufsLe32(scratch + 8);
    const UINT32 headerSize = ufsLe32(scratch + 12);
    const UINT32 headerCrc = ufsLe32(scratch + 16);
    const UINT32 reserved = ufsLe32(scratch + 20);
    const UINT64 myLba = ufsLe64(scratch + 24);
    const UINT64 backupLba = ufsLe64(scratch + 32);
    const UINT64 firstUsable = ufsLe64(scratch + 40);
    const UINT64 lastUsable = ufsLe64(scratch + 48);
    const UINT64 entriesLba = ufsLe64(scratch + 72);
    const UINT32 entryCount = ufsLe32(scratch + 80);
    const UINT32 entrySize = ufsLe32(scratch + 84);
    const UINT32 entriesCrc = ufsLe32(scratch + 88);

    if (revision != 0x00010000u) {
        return (BOOL)0;
    }
    if (headerSize < 92u || headerSize > 4096u) {
        return (BOOL)0;
    }
    if (reserved != 0u) {
        return (BOOL)0;
    }
    if (myLba != 1u) {
        return (BOOL)0;
    }
    if (entrySize != kUfsGptEntrySize) {
        return (BOOL)0;
    }
    if (entryCount == 0u || entryCount > kUfsGptMaxEntries) {
        return (BOOL)0;
    }
    if (ufsGptHeaderCrc(scratch, headerSize) != headerCrc) {
        return (BOOL)0;
    }

    const UINT64 entryBytes = (UINT64)entryCount * (UINT64)entrySize;
    const UINT64 entryBlocks = (entryBytes + (UINT64)kUfsGptSectorBytes - 1u) /
                               (UINT64)kUfsGptSectorBytes;
    /* The parser reads with READ(10)-reachable LBAs and needs room for the entries array. */
    if (entriesLba < 2u) {
        return (BOOL)0;
    }
    if (entriesLba > 0xFFFFFFFFULL - entryBlocks) {
        return (BOOL)0;
    }
    if (firstUsable < entriesLba + entryBlocks) {
        return (BOOL)0;
    }
    if (lastUsable < firstUsable) {
        return (BOOL)0;
    }
    if (backupLba <= lastUsable) {
        return (BOOL)0;
    }
    if (backupLba - lastUsable <= entryBlocks) {
        return (BOOL)0;
    }
    if (backupLba > 0xFFFFFFFFULL) {
        return (BOOL)0;
    }

    if (read4k(ctx, 0u, entriesLba, (UINT32)entryBlocks, scratch) == (BOOL)0) {
        return (BOOL)0;
    }
    if (ufsCrc32(scratch, (UINT32)entryBytes) != entriesCrc) {
        return (BOOL)0;
    }

    UINT32 count = 0u;
    for (UINT32 i = 0u; i < entryCount; ++i) {
        const UINT8 *entry = scratch + (UINT32)((UINT64)i * (UINT64)entrySize);
        BOOL used = FALSE;
        for (UINT32 b = 0u; b < 16u; ++b) {
            if (entry[b] != 0u) {
                used = TRUE;
                break;
            }
        }
        if (!used) {
            continue;
        }
        const UINT64 first = ufsLe64(entry + 32);
        const UINT64 last = ufsLe64(entry + 40);
        if (first < firstUsable || last < first || last > lastUsable) {
            return (BOOL)0;
        }
        for (UINT32 j = 0u; j < count; ++j) {
            const UfsGptPartition *other = &out->partitions[j];
            if (first <= other->lastLba && other->firstLba <= last) {
                return (BOOL)0;
            }
        }
        UfsGptPartition *p = &out->partitions[count];
        ufsDecodeUtf16LeName(entry, p->name, (UINT32)sizeof(p->name));
        p->firstLba = first;
        p->lastLba = last;
        ++count;
    }

    out->headerSize = headerSize;
    out->headerCrc = headerCrc;
    out->entriesCrc = entriesCrc;
    out->entryCount = entryCount;
    out->entrySize = entrySize;
    out->entriesLba = entriesLba;
    out->firstUsable = firstUsable;
    out->lastUsable = lastUsable;
    out->backupLba = backupLba;
    out->partitionCount = count;
    out->valid = TRUE;
    return (BOOL)1;
}

inline const UfsGptPartition *ufsGptFindPartition(const UfsGptLayout *gpt, const CHAR8 *name)
{
    if (gpt == 0 || gpt->valid == (BOOL)0 || name == 0) {
        return 0;
    }
    for (UINT32 i = 0u; i < gpt->partitionCount && i < kUfsGptMaxEntries; ++i) {
        if (ufsNameEqualIgnoreCase(gpt->partitions[i].name, name) != (BOOL)0) {
            return &gpt->partitions[i];
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------------------
 * Strict write-authorization engine.
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT32 kUfsMaxWriteWindows = 4u;

struct UfsWriteWindow {
    CHAR8 name[kUfsGptNameCap];
    UINT64 firstLba;      /* inclusive */
    UINT64 lastLba;       /* inclusive */
    UINT32 containerIndex; /* partition that contains the window */
    BOOL validated;
};

struct UfsWriteGuard {
    PianoDriverStage stage;
    BOOL writeSwitchEnabled;
    UINT32 windowCount;
    UfsWriteWindow windows[kUfsMaxWriteWindows];
    UfsGptLayout gpt;
};

inline VOID ufsWriteGuardInit(UfsWriteGuard *g)
{
    if (g == 0) {
        return;
    }
    UINT8 *zero = (UINT8 *)g;
    for (UINT32 i = 0u; i < (UINT32)sizeof(*g); ++i) {
        zero[i] = 0u;
    }
}

/* Runtime gates: only stage == ACTIVE with the explicit write switch enabled may pass. */
inline VOID ufsWriteGuardSetGates(UfsWriteGuard *g, PianoDriverStage stage,
                                  BOOL writeSwitchEnabled)
{
    if (g == 0) {
        return;
    }
    g->stage = stage;
    g->writeSwitchEnabled = writeSwitchEnabled;
}

inline VOID ufsWriteGuardClearWindows(UfsWriteGuard *g)
{
    if (g == 0) {
        return;
    }
    for (UINT32 i = 0u; i < kUfsMaxWriteWindows; ++i) {
        g->windows[i].name[0] = 0;
        g->windows[i].firstLba = 0u;
        g->windows[i].lastLba = 0u;
        g->windows[i].containerIndex = 0u;
        g->windows[i].validated = FALSE;
    }
    g->windowCount = 0u;
}

/* TRUE when [firstLba, lastLba] overlaps any denylisted partition in the installed GPT. */
inline BOOL ufsWriteWindowOverlapsDenied(const UfsWriteGuard *g, UINT64 firstLba, UINT64 lastLba)
{
    if (g == 0) {
        return (BOOL)1;
    }
    for (UINT32 i = 0u; i < g->gpt.partitionCount && i < kUfsGptMaxEntries; ++i) {
        const UfsGptPartition *p = &g->gpt.partitions[i];
        if (ufsPartitionNameDenied(p->name) == (BOOL)0) {
            continue;
        }
        if (firstLba <= p->lastLba && p->firstLba <= lastLba) {
            return (BOOL)1;
        }
    }
    return (BOOL)0;
}

/* Re-validate a registered window against the installed GPT (defense in depth at write time). */
inline BOOL ufsWriteWindowAllowed(const UfsWriteGuard *g, const UfsWriteWindow *w)
{
    if (g == 0 || w == 0 || w->validated == (BOOL)0 || g->gpt.valid == (BOOL)0) {
        return (BOOL)0;
    }
    if (w->lastLba < w->firstLba) {
        return (BOOL)0;
    }
    /* Never overlap the primary or backup GPT areas. */
    if (w->firstLba < g->gpt.firstUsable || w->lastLba > g->gpt.lastUsable) {
        return (BOOL)0;
    }
    if (w->containerIndex >= g->gpt.partitionCount) {
        return (BOOL)0;
    }
    const UfsGptPartition *container = &g->gpt.partitions[w->containerIndex];
    if (ufsPartitionNameDenied(container->name) != (BOOL)0 ||
        ufsPartitionNameDenied(w->name) != (BOOL)0) {
        return (BOOL)0;
    }
    if (w->firstLba < container->firstLba || w->lastLba > container->lastLba) {
        return (BOOL)0;
    }
    if (ufsWriteWindowOverlapsDenied(g, w->firstLba, w->lastLba) != (BOOL)0) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < g->gpt.partitionCount && i < kUfsGptMaxEntries; ++i) {
        if (i == w->containerIndex) {
            continue;
        }
        const UfsGptPartition *p = &g->gpt.partitions[i];
        if (w->firstLba <= p->lastLba && p->firstLba <= w->lastLba) {
            return (BOOL)0;
        }
    }
    return (BOOL)1;
}

/* Register an explicit window [firstLba, lastLba] (inclusive, 4 KiB LBAs) on LUN 0.
 * The window must lie inside exactly one used, non-denylisted partition, inside the
 * usable LBA range (so it cannot touch either GPT copy), and must not overlap any
 * denylisted partition or any other registered window. */
inline BOOL ufsWriteGuardRegisterWindowRange(UfsWriteGuard *g, const CHAR8 *name, UINT64 firstLba,
                                             UINT64 lastLba)
{
    if (g == 0 || g->gpt.valid == (BOOL)0 || name == 0 || name[0] == 0) {
        return (BOOL)0;
    }
    if (ufsPartitionNameDenied(name) != (BOOL)0) {
        return (BOOL)0;
    }
    if (lastLba < firstLba) {
        return (BOOL)0;
    }
    if (firstLba < g->gpt.firstUsable || lastLba > g->gpt.lastUsable) {
        return (BOOL)0;
    }
    UINT32 container = 0xFFFFFFFFu;
    for (UINT32 i = 0u; i < g->gpt.partitionCount && i < kUfsGptMaxEntries; ++i) {
        const UfsGptPartition *p = &g->gpt.partitions[i];
        if (firstLba >= p->firstLba && lastLba <= p->lastLba) {
            if (container != 0xFFFFFFFFu) {
                return (BOOL)0;
            }
            container = i;
        }
    }
    if (container == 0xFFFFFFFFu) {
        return (BOOL)0;
    }
    if (ufsPartitionNameDenied(g->gpt.partitions[container].name) != (BOOL)0) {
        return (BOOL)0;
    }
    if (ufsWriteWindowOverlapsDenied(g, firstLba, lastLba) != (BOOL)0) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < g->gpt.partitionCount && i < kUfsGptMaxEntries; ++i) {
        if (i == container) {
            continue;
        }
        const UfsGptPartition *p = &g->gpt.partitions[i];
        if (firstLba <= p->lastLba && p->firstLba <= lastLba) {
            return (BOOL)0;
        }
    }
    if (g->windowCount >= kUfsMaxWriteWindows) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < g->windowCount; ++i) {
        const UfsWriteWindow *w = &g->windows[i];
        if (ufsNameEqualIgnoreCase(w->name, name) != (BOOL)0) {
            return (BOOL)0;
        }
        if (firstLba <= w->lastLba && w->firstLba <= lastLba) {
            return (BOOL)0;
        }
    }
    UfsWriteWindow *w = &g->windows[g->windowCount];
    UINT32 n = 0u;
    while (name[n] != 0 && (n + 1u) < kUfsGptNameCap) {
        w->name[n] = name[n];
        ++n;
    }
    w->name[n] = 0;
    w->firstLba = firstLba;
    w->lastLba = lastLba;
    w->containerIndex = container;
    w->validated = TRUE;
    ++g->windowCount;
    return (BOOL)1;
}

/* Register a whole GPT partition (case-insensitive exact name match) as a write window. */
inline BOOL ufsWriteGuardRegisterWindowByName(UfsWriteGuard *g, const CHAR8 *partitionName)
{
    if (g == 0 || g->gpt.valid == (BOOL)0 || partitionName == 0) {
        return (BOOL)0;
    }
    if (ufsPartitionNameDenied(partitionName) != (BOOL)0) {
        return (BOOL)0;
    }
    const UfsGptPartition *p = ufsGptFindPartition(&g->gpt, partitionName);
    if (p == 0) {
        return (BOOL)0;
    }
    return ufsWriteGuardRegisterWindowRange(g, p->name, p->firstLba, p->lastLba);
}

/* The single write-authorization decision. */
inline BOOL ufsWriteGuardCheck(const UfsWriteGuard *g, UINT32 lun, UINT64 lba, UINT32 blocks)
{
    if (g == 0) {
        return (BOOL)0;
    }
    if (lun != 0u) {
        return (BOOL)0;
    }
    if (g->stage != PIANO_DRV_STAGE_ACTIVE || g->writeSwitchEnabled == (BOOL)0) {
        return (BOOL)0;
    }
    if (blocks == 0u) {
        return (BOOL)0;
    }
    if (g->gpt.valid == (BOOL)0) {
        return (BOOL)0;
    }
    /* Overflow: lba + blocks wraps around 2^64. */
    if (lba > 0xFFFFFFFFFFFFFFFFULL - (UINT64)blocks) {
        return (BOOL)0;
    }
    const UINT64 end = lba + (UINT64)blocks - 1ULL; /* inclusive */
    /* Primary GPT [0, firstUsable-1] and backup GPT [lastUsable+1, backupLba]. */
    if (lba < g->gpt.firstUsable) {
        return (BOOL)0;
    }
    if (end > g->gpt.lastUsable) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < g->windowCount && i < kUfsMaxWriteWindows; ++i) {
        const UfsWriteWindow *w = &g->windows[i];
        if (lba >= w->firstLba && end <= w->lastLba) {
            return ufsWriteWindowAllowed(g, w);
        }
    }
    return (BOOL)0;
}

} /* namespace ufs */
} /* namespace piano */

#endif /* PIANO_UFS_DUAL_BOOT_GUARD_H */
