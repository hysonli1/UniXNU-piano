/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomSmem.h — Qualcomm shared memory (SMEM) reader/allocator for SM8750.
 *
 * SMEM @ 0x81D00000 (0x200000). The region ends with a "$TOC" table of contents describing
 * the private partitions two processors share. A partition ("$PRT") holds 32-bit aligned
 * items: uncached ones grow up from the partition header and are listed in file order;
 * cached ones grow down from the partition end and each entry sits at the end of its
 * cache-line slot. All accesses are aligned 32-bit, so the same code runs over a device
 * mapping.
 *
 * Allocation must run with the SMEM hardware mutex held (TCSR mutex 3 @ 0x01F43000 on
 * SM8750); qcom_smem_hw_lock()/unlock() are the register-level helpers for that. This unit
 * waits for nothing.
 */
#ifndef QCOM_SMEM_H
#define QCOM_SMEM_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SMEM_HOST_APPS   0u
#define QCOM_SMEM_HOST_GLOBAL 0xFFFEu

typedef struct {
    volatile UINT8 *base;
    UINT32 size;
} QcomSmem;

typedef struct {
    UINT32 offset;   /* partition header, relative to the SMEM base */
    UINT32 size;
    UINT32 cacheline;
    UINT16 host0, host1;
} QcomSmemPartition;

enum {
    QcomSmemOk = 0,
    QcomSmemNoTable = -1,
    QcomSmemNoPartition = -2,
    QcomSmemBadPartition = -3,
    QcomSmemCorrupt = -4,
    QcomSmemExists = -5,
    QcomSmemNoSpace = -6,
    QcomSmemMissing = -7,
};

/* The partition shared by two hosts (pass QCOM_SMEM_HOST_GLOBAL twice for the global one).
 * The partition header is validated against the TOC before it is returned. */
INT32 qcom_smem_partition(const QcomSmem *smem, UINT16 host, UINT16 remote, QcomSmemPartition *out);

/* Offset of the item's data from the SMEM base and its usable size (the padding tail of
 * the item is already subtracted). QcomSmemMissing when the item does not exist. */
INT32 qcom_smem_find(const QcomSmem *smem, const QcomSmemPartition *partition,
                     UINT16 item, UINT32 *offset, UINT32 *size);

/* Allocates an uncached item of size bytes (rounded up to 8). QcomSmemExists when it is
 * already there. Caller holds the SMEM hardware mutex. */
INT32 qcom_smem_alloc(const QcomSmem *smem, const QcomSmemPartition *partition,
                      UINT16 item, UINT32 size);

UINT32 qcom_smem_read32(const QcomSmem *smem, UINT32 offset);
VOID qcom_smem_write32(const QcomSmem *smem, UINT32 offset, UINT32 value);

/* TCSR hardware mutex helpers. `tcsr` points at the TCSR_MUTEX window base (0x01F40000);
 * SMEM uses mutex index 3 (0x01F43000). Bit 0 is the lock: write 1 to take it and read it
 * back; write 0 to release. `tries` bounds the busy-poll. */
BOOL qcom_smem_hw_lock(volatile UINT8 *tcsr, UINT32 index, UINT32 tries);
VOID qcom_smem_hw_unlock(volatile UINT8 *tcsr, UINT32 index);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_SMEM_H */
