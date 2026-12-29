/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Zero-allocation, read-only FAT32 + FAT16 reader for a firmware/boot volume.
 *
 * The block device is addressed in 4 KiB units: read_blocks(context, lba4k, count4k, dst)
 * fills count4k * 4096 bytes, which is what a partition-read callback on a 4 KiB device
 * naturally has. Logical sectors of 512, 1024, 2048 or 4096 bytes and clusters of up to
 * 64 KiB are handled by mapping every volume byte range onto those 4 KiB blocks, so the
 * same reader serves a FAT16 firmware image (4096-byte sectors) and a FAT32 card image.
 *
 * Supported: 8.3 short names, long file names (ASCII subset), subdirectories such as
 * "image/app.mdt", FAT16 fixed root and FAT32 cluster-chain root. Not supported: FAT12,
 * writes, allocation, fragmentation repair. The reader never allocates and never logs.
 *
 * This unit is pure: no IOKit, no MMIO, no globals; the host test compiles it directly and
 * the caller passes its own block-read callback. */
#ifndef CORE_COMMON_FAT_FS_H
#define CORE_COMMON_FAT_FS_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FATFS_BLOCK_BYTES      4096u
#define FATFS_MAX_SECTOR_BYTES 4096u
#define FATFS_MAX_NAME         128u
#define FATFS_MAX_PATH         128u
#define FATFS_EOC              0xffffffffu

/* Reads count4k blocks of 4096 bytes at 4 KiB LBA lba4k into dst; 0 on success. */
typedef INT32 (*FatReadBlocksFn)(void *context, UINT64 lba4k, UINT32 count4k, UINT8 *dst);

enum {
    FatOk = 0,
    FatBadArg = -1,
    FatIoError = -2,
    FatNotFound = -3,
    FatBadFormat = -4,
    FatRange = -5,
};

typedef struct {
    FatReadBlocksFn read_blocks;
    void *context;
    UINT64 part_first_lba;   /* 4 KiB LBA of the volume start */
    UINT64 part_blocks;      /* 4 KiB blocks of the volume */
    UINT32 fat_type;         /* 16 or 32 */
    UINT32 bytes_per_sector; /* logical sector of the BPB */
    UINT32 sectors_per_cluster;
    UINT32 cluster_bytes;
    UINT64 fat_offset_bytes; /* first FAT */
    UINT64 fat_size_bytes;   /* one FAT */
    UINT64 root_offset_bytes;/* FAT16 fixed root directory */
    UINT32 root_size_bytes;
    UINT64 data_offset_bytes;
    UINT32 root_cluster;     /* FAT32 root directory cluster */
    UINT32 cluster_limit;    /* one past the last valid cluster number */
    UINT32 total_clusters;
    UINT8 *scratch;                          /* points to scratch_buf; avoids 4 KiB stack frames */
    UINT8  scratch_buf[FATFS_BLOCK_BYTES];
} FatVolume;

typedef struct {
    UINT32 first_cluster;
    UINT32 size;
    UINT8 attr;             /* 0x10 = directory, 0x08 = volume label */
} FatFile;

/* Directory visitor: return 1 to stop the walk. The name is the long name when the
 * entry has one, else the formatted 8.3 name. */
typedef INT32 (*FatVisitor)(void *context, const CHAR8 *name, const FatFile *file);

/* Mounts the volume that starts at part_first_lba (4 KiB units) and is part_blocks long. */
INT32 fatfs_mount(FatVolume *vol, FatReadBlocksFn read_blocks, void *context,
                     UINT64 part_first_lba, UINT64 part_blocks);

/* Locates a file or directory by case-insensitive path ("image/app.mdt", "/image"). */
INT32 fatfs_find_path(const FatVolume *vol, const CHAR8 *path, FatFile *out);

/* Reads length bytes of an opened file at offset (the range must lie inside the file). */
INT32 fatfs_read_file(const FatVolume *vol, const FatFile *file,
                         UINT64 offset, void *dst, BYTES length);

/* Walks the entries of a directory; path may be null or "/" for the root. */
INT32 fatfs_list_dir(const FatVolume *vol, const CHAR8 *path,
                        FatVisitor visitor, void *context);

#ifdef __cplusplus
}
#endif

#endif /* PIANO_FAT_FS_H */
