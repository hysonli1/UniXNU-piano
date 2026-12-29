/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A very thin firmware-file reader: two callbacks and two ready-made adapters.
 *
 * Callers that load or hand out firmware blobs by name ("app.mdt", "app.b00",
 * "modem.mbn", ...) should not care where the bytes live: a FAT volume, a carveout, a
 * static table of images built into the tree. PianoFirmwareReader is that seam and holds
 * nothing but a context pointer and two functions, so it can be passed by value, kept in
 * a driver's own state, or handed to a helper as a const pointer.
 *
 *   size(ctx, name, &size)                  how big the blob is
 *   read(ctx, name, offset, out, maxLen, &outLen)
 *                                           up to maxLen bytes at offset; *outLen is what
 *                                           the blob actually had there (a short tail is
 *                                           not an error, an offset past the end is)
 *
 * Two adapters are provided, both zero-allocation and header-only:
 *   PianoFirmwareFatCtx  looks names up in a mounted PianoFatVolume under a directory prefix
 *                       ("image" -> "image/app.mdt"), so a firmware partition reader is one
 *                       line of wiring on top of FatFs.
 *   PianoFirmwareMemCtx  serves names from a static {name, data, size} table (built-in
 *                       images, and the host tests).
 *
 * Lookups are case-insensitive in both adapters (the FAT rule), names are never
 * truncated, and a path that would not fit PIANO_FW_MAX_PATH is refused with
 * PIANO_FW_ERR_RANGE instead of being silently shortened.
 *
 * Pure C: no allocation, no I/O of its own, no globals, no logging; every entry point is
 * `static inline`, so including this from a `.c` unit and from the kernel C++ adds no
 * symbol and no static constructor. */
#ifndef CORE_COMMON_FIRMWARE_LOADER_H
#define CORE_COMMON_FIRMWARE_LOADER_H

#include "types.h"
#include "fs/FatFs.h"
#include "fs/Sha256.h"

/* Status codes: 0 on success, negative otherwise. */
#define FW_LDR_OK             0
#define FW_LDR_ERR_ARG     (-1) /* null/bad argument, or a directory instead of a file */
#define FW_LDR_ERR_NOT_FOUND (-2) /* no such entry */
#define FW_LDR_ERR_IO      (-3) /* the backing store failed */
#define FW_LDR_ERR_RANGE   (-4) /* offset past the end, or a path that does not fit */
#define FW_LDR_ERR_HASH    (-5) /* SHA-256 verification failed */

typedef enum FirmwareSourceKind {
    FW_LDR_SRC_MEM   = 0,
    FW_LDR_SRC_FAT   = 1,
    FW_LDR_SRC_ADDON = 2,
    FW_LDR_SRC_VFS   = 3,
} FirmwareSourceKind;

#define FW_LDR_MAX_NAME   FATFS_MAX_NAME
#define FW_LDR_MAX_PATH   FATFS_MAX_PATH
/* Canonical firmware directory on the macos_esp FAT32 volume. */
#define FW_LDR_ESP_DIR    "firmware/piano"

/* Reads up to maxLen bytes of name at offset into out; *outLen receives the byte count
 * actually available there (0..maxLen). */
typedef INT32 (*FirmwareReadFn)(VOID *context, const CHAR8 *name, UINT32 offset,
                                    VOID *out, UINT32 maxLen, UINT32 *outLen);

/* Reports the blob's size in bytes. */
typedef INT32 (*FirmwareSizeFn)(VOID *context, const CHAR8 *name, UINT32 *outSize);

typedef struct {
    VOID              *context;
    FirmwareReadFn read;
    FirmwareSizeFn size;
} FirmwareReader;

static inline INT32 fwLoaderSize(const FirmwareReader *reader, const CHAR8 *name,
                                     UINT32 *outSize)
{
    if (reader == 0 || reader->size == 0 || name == 0 || name[0] == 0 || outSize == 0) {
        return FW_LDR_ERR_ARG;
    }
    *outSize = 0u;
    return reader->size(reader->context, name, outSize);
}

static inline INT32 fwLoaderRead(const FirmwareReader *reader, const CHAR8 *name,
                                     UINT32 offset, VOID *out, UINT32 maxLen,
                                     UINT32 *outLen)
{
    if (reader == 0 || reader->read == 0 || name == 0 || name[0] == 0 || outLen == 0) {
        return FW_LDR_ERR_ARG;
    }
    if (out == 0 && maxLen != 0u) {
        return FW_LDR_ERR_ARG;
    }
    *outLen = 0u;
    return reader->read(reader->context, name, offset, out, maxLen, outLen);
}

/* ------------------------------------------------------------- name helpers */

static inline CHAR8 fwLoaderLower(CHAR8 c)
{
    return (c >= 'A' && c <= 'Z') ? (CHAR8)(c + ('a' - 'A')) : c;
}

/* ASCII case-insensitive equality, the rule both adapters look names up by. */
static inline BOOL fwLoaderNameEqual(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    while (*a != 0 && *b != 0) {
        if (fwLoaderLower(*a) != fwLoaderLower(*b)) {
            return 0;
        }
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

/* --------------------------------------------------------------- FAT adapter */

typedef struct {
    const FatVolume *volume;
    const CHAR8         *dirPrefix; /* "image"; 0 or "" for the volume root */
} FirmwareFatCtx;

/* Resolves name to a directory entry, joining dirPrefix/name without ever truncating. */
static inline INT32 fwLoaderFatFind(const FirmwareFatCtx *ctx, const CHAR8 *name,
                                        FatFile *out)
{
    CHAR8  path[FW_LDR_MAX_PATH];
    UINT32 at = 0u, i;
    INT32  rc;

    if (ctx == 0 || ctx->volume == 0 || name == 0 || name[0] == 0 || out == 0) {
        return FW_LDR_ERR_ARG;
    }
    if (name[0] == '/') {
        return FW_LDR_ERR_ARG; /* the prefix says where to look, not the caller */
    }
    if (ctx->dirPrefix != 0) {
        for (i = 0u; ctx->dirPrefix[i] != 0; ++i) {
            if (at + 2u >= FW_LDR_MAX_PATH) {
                return FW_LDR_ERR_RANGE;
            }
            path[at++] = ctx->dirPrefix[i];
        }
        if (at != 0u && path[at - 1u] != '/') {
            path[at++] = '/';
        }
    }
    for (i = 0u; name[i] != 0; ++i) {
        if (at + 1u >= FW_LDR_MAX_PATH) {
            return FW_LDR_ERR_RANGE;
        }
        path[at++] = name[i];
    }
    path[at] = 0;
    rc = fatfs_find_path(ctx->volume, path, out);
    if (rc == FatOk) {
        return FW_LDR_OK;
    }
    return (rc == FatNotFound) ? FW_LDR_ERR_NOT_FOUND : FW_LDR_ERR_IO;
}

static inline INT32 fwLoaderFatSize(VOID *context, const CHAR8 *name, UINT32 *outSize)
{
    FatFile file;
    INT32       rc;

    if (outSize == 0) {
        return FW_LDR_ERR_ARG;
    }
    *outSize = 0u;
    rc = fwLoaderFatFind((const FirmwareFatCtx *)context, name, &file);
    if (rc != FW_LDR_OK) {
        return rc;
    }
    if ((file.attr & 0x10u) != 0u) {
        return FW_LDR_ERR_ARG; /* a directory has no bytes to hand out */
    }
    *outSize = file.size;
    return FW_LDR_OK;
}

static inline INT32 fwLoaderFatRead(VOID *context, const CHAR8 *name, UINT32 offset,
                                        VOID *out, UINT32 maxLen, UINT32 *outLen)
{
    const FirmwareFatCtx *ctx = (const FirmwareFatCtx *)context;
    FatFile file;
    UINT32      want;
    INT32       rc;

    if (outLen == 0) {
        return FW_LDR_ERR_ARG;
    }
    *outLen = 0u;
    if (out == 0 && maxLen != 0u) {
        return FW_LDR_ERR_ARG;
    }
    rc = fwLoaderFatFind(ctx, name, &file);
    if (rc != FW_LDR_OK) {
        return rc;
    }
    if ((file.attr & 0x10u) != 0u) {
        return FW_LDR_ERR_ARG;
    }
    if (offset > file.size) {
        return FW_LDR_ERR_RANGE;
    }
    want = file.size - offset;
    if (want > maxLen) {
        want = maxLen;
    }
    if (want == 0u) {
        return FW_LDR_OK;
    }
    rc = fatfs_read_file(ctx->volume, &file, (UINT64)offset, out, (BYTES)want);
    if (rc != FatOk) {
        return (rc == FatRange) ? FW_LDR_ERR_RANGE : FW_LDR_ERR_IO;
    }
    *outLen = want;
    return FW_LDR_OK;
}

static inline VOID fwLoaderFatInit(FirmwareReader *reader, FirmwareFatCtx *context,
                                       const FatVolume *volume, const CHAR8 *dirPrefix)
{
    if (reader == 0) {
        return;
    }
    if (context != 0) {
        context->volume = volume;
        context->dirPrefix = dirPrefix;
    }
    reader->context = context;
    reader->read = fwLoaderFatRead;
    reader->size = fwLoaderFatSize;
}

/* ----------------------------------------------------- in-memory table adapter */

/* One blob: a name and its bytes. The table is static storage supplied by the caller. */
typedef struct {
    const CHAR8 *name;
    const UINT8 *data;
    UINT32       size;
} FirmwareMemEntry;

typedef struct {
    const FirmwareMemEntry *entries;
    UINT32                      count;
} FirmwareMemCtx;

static inline const FirmwareMemEntry *fwLoaderMemFind(const FirmwareMemCtx *ctx,
                                                             const CHAR8 *name)
{
    UINT32 i;

    if (ctx == 0 || ctx->entries == 0 || name == 0 || name[0] == 0) {
        return 0;
    }
    for (i = 0u; i < ctx->count; ++i) {
        if (fwLoaderNameEqual(ctx->entries[i].name, name)) {
            return &ctx->entries[i];
        }
    }
    return 0;
}

static inline INT32 fwLoaderMemSize(VOID *context, const CHAR8 *name, UINT32 *outSize)
{
    const FirmwareMemEntry *entry = fwLoaderMemFind((const FirmwareMemCtx *)context,
                                                            name);

    if (outSize == 0) {
        return FW_LDR_ERR_ARG;
    }
    *outSize = 0u;
    if (entry == 0) {
        return FW_LDR_ERR_NOT_FOUND;
    }
    *outSize = entry->size;
    return FW_LDR_OK;
}

static inline INT32 fwLoaderMemRead(VOID *context, const CHAR8 *name, UINT32 offset,
                                        VOID *out, UINT32 maxLen, UINT32 *outLen)
{
    const FirmwareMemEntry *entry = fwLoaderMemFind((const FirmwareMemCtx *)context,
                                                            name);
    UINT8 *dst = (UINT8 *)out;
    UINT32 want, i;

    if (outLen == 0) {
        return FW_LDR_ERR_ARG;
    }
    *outLen = 0u;
    if (out == 0 && maxLen != 0u) {
        return FW_LDR_ERR_ARG;
    }
    if (entry == 0) {
        return FW_LDR_ERR_NOT_FOUND;
    }
    if (offset > entry->size) {
        return FW_LDR_ERR_RANGE;
    }
    want = entry->size - offset;
    if (want > maxLen) {
        want = maxLen;
    }
    for (i = 0u; i < want; ++i) {
        dst[i] = entry->data[offset + i];
    }
    *outLen = want;
    return FW_LDR_OK;
}

static inline VOID fwLoaderMemInit(FirmwareReader *reader, FirmwareMemCtx *context,
                                       const FirmwareMemEntry *entries, UINT32 count)
{
    if (reader == 0) {
        return;
    }
    if (context != 0) {
        context->entries = entries;
        context->count = (entries != 0) ? count : 0u;
    }
    reader->context = context;
    reader->read = fwLoaderMemRead;
    reader->size = fwLoaderMemSize;
}

/* ------------------------------------------------ split-image / UFS FAT glue */
/* Shared helpers for Qualcomm split-image firmware on UFS FAT32 partitions
 * (modem_a / modem / modem_b -> image/<stem>.mdt + image/<stem>.b00..b99).
 *
 * Formats "<stem>.bNN" using DECIMAL two-digit program-header indices (%02d, matching
 * mdt_loader.c and the firmware shipped on modem_a). Rejects index >= 100 or insufficient cap. */
static inline BOOL fwLoaderFormatSegmentPath(const CHAR8 *stem, UINT32 index,
                                                 CHAR8 *out, UINT32 cap)
{
    UINT32 len = 0u;

    if (stem == 0 || out == 0 || index >= 100u) {
        return 0;
    }
    while (stem[len] != 0) {
        if (len + 5u >= cap) {
            return 0;
        }
        out[len] = stem[len];
        ++len;
    }
    if (len == 0u || len + 5u > cap) {
        return 0;
    }
    out[len + 0u] = '.';
    out[len + 1u] = 'b';
    out[len + 2u] = (CHAR8)('0' + (index / 10u) % 10u);
    out[len + 3u] = (CHAR8)('0' + index % 10u);
    out[len + 4u] = 0;
    return 1;
}

/* Copies `len` bytes from a FAT file at `offset` into `dst` (which may be a write-combined
 * carveout mapping) through a caller-supplied bounce buffer so no piece size overflows the
 * kernel stack. */
static inline INT32 fwLoaderCopyFileChunked(const FatVolume *volume,
                                                const FatFile *file, UINT64 offset,
                                                UINT8 *dst, UINT64 len,
                                                UINT8 *chunkBuf, UINT32 chunkBytes)
{
    UINT64 done = 0u;

    if (volume == 0 || file == 0 || dst == 0 || chunkBuf == 0 || chunkBytes == 0u) {
        return FW_LDR_ERR_ARG;
    }
    while (done < len) {
        UINT32 take = (UINT32)((len - done > (UINT64)chunkBytes) ? (UINT64)chunkBytes
                                                                 : (len - done));
        if (fatfs_read_file(volume, file, offset + done, chunkBuf, (BYTES)take) != FatOk) {
            return FW_LDR_ERR_IO;
        }
        __builtin_memcpy(dst + done, chunkBuf, take);
        done += take;
    }
    return FW_LDR_OK;
}

/* Streams `name` through caller-supplied `chunkBuf` and verifies its SHA-256 digest. */
static inline INT32 fwLoaderVerifySha256(const FirmwareReader *reader,
                                              const CHAR8 *name,
                                              const UINT8 expected[SHA256_BYTES],
                                              UINT8 *chunkBuf, UINT32 chunkBytes)
{
    Sha256Ctx ctx;
    UINT8 digest[SHA256_BYTES];
    UINT32 totalSize = 0u;
    UINT32 offset = 0u;
    INT32 rc;

    if (reader == 0 || name == 0 || expected == 0 || chunkBuf == 0 || chunkBytes == 0u) {
        return FW_LDR_ERR_ARG;
    }
    rc = fwLoaderSize(reader, name, &totalSize);
    if (rc != FW_LDR_OK) {
        return rc;
    }
    sha256_init(&ctx);
    while (offset < totalSize) {
        UINT32 got = 0u;
        UINT32 want = totalSize - offset;
        if (want > chunkBytes) {
            want = chunkBytes;
        }
        rc = fwLoaderRead(reader, name, offset, chunkBuf, want, &got);
        if (rc != FW_LDR_OK) {
            return rc;
        }
        if (got == 0u) {
            return FW_LDR_ERR_IO;
        }
        sha256_update(&ctx, chunkBuf, (BYTES)got);
        offset += got;
    }
    sha256_final(&ctx, digest);
    return sha256_equals(digest, expected) ? FW_LDR_OK : FW_LDR_ERR_HASH;
}

#if defined(KERNEL) && !defined(FW_LDR_HOST_TEST)
#ifdef __cplusplus
extern "C" {
#endif
/* Single ABI declaration for package/drivers/UfsDisk's partition reader (weak_import so
 * kernels built without UfsDisk still link cleanly). */
extern INT32 native_ufs_part_find(const CHAR8 *name, UINT32 *lun, UINT64 *first, UINT64 *blocks) __attribute__((weak_import));
extern INT32 native_ufs_part_read(UINT32 lun, UINT64 lba, UINT32 blocks, VOID *dst) __attribute__((weak_import));
#ifdef __cplusplus
}
#endif

typedef struct {
    UINT32 lun;
} FirmwareUfsFatCtx;

static inline INT32 fwLoaderUfsReadBlocks(void *context, UINT64 lba4k, UINT32 count4k,
                                              UINT8 *dst)
{
    const FirmwareUfsFatCtx *ufs = (const FirmwareUfsFatCtx *)context;
    if (!native_ufs_part_read || ufs == 0 || dst == 0) {
        return FatIoError;
    }
    return native_ufs_part_read(ufs->lun, lba4k, count4k, dst) ? 0 : FatIoError;
}

/* Tries candidate UFS partitions (e.g. {"modem_a", "modem", "modem_b"}) in order, mounts the
 * first FAT32 volume containing `probePath`, and fills `probeOut` and optional `chosenPartOut`. */
static inline BOOL fwLoaderUfsMountAndFind(FatVolume *volume, FirmwareUfsFatCtx *ctx,
                                               const CHAR8 *const *parts, UINT32 partCount,
                                               const CHAR8 *probePath, FatFile *probeOut,
                                               const CHAR8 **chosenPartOut)
{
    UINT32 i;

    if (chosenPartOut != 0) *chosenPartOut = 0;
    if (volume == 0 || ctx == 0 || parts == 0 || probePath == 0 || probeOut == 0 ||
        !native_ufs_part_find) {
        return 0;
    }
    for (i = 0u; i < partCount; ++i) {
        UINT32 lun = 0u;
        UINT64 first = 0u;
        UINT64 blocks = 0u;

        if (!parts[i] || !native_ufs_part_find(parts[i], &lun, &first, &blocks) || blocks == 0u) {
            continue;
        }
        ctx->lun = lun;
        if (fatfs_mount(volume, fwLoaderUfsReadBlocks, ctx, first, blocks) != FatOk) {
            continue;
        }
        if (fatfs_find_path(volume, probePath, probeOut) == FatOk) {
            if (chosenPartOut != 0) *chosenPartOut = parts[i];
            return 1;
        }
    }
    return 0;
}
#endif /* KERNEL && !PIANO_FW_HOST_TEST */

#endif /* PIANO_FIRMWARE_LOADER_H */
