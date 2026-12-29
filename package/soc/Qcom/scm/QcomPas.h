/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomPas.h — Peripheral Authentication Service (PAS) lifecycle for SM8750 remote processors.
 *
 * Sequence (Linux qcom_mdt_load + qcom_scm_pas_*):
 *   1. qcom_mdt_check_carveout() against the caller's carveout
 *   2. map the carveout
 *   3. build the authentication metadata (header + hash segment) and call PAS_INIT_IMAGE
 *   4. for every loadable PT_LOAD piece: copy from the firmware file, zero p_memsz - p_filesz
 *   5. PAS_MEM_SETUP with the page-aligned span
 *   6. unmap the carveout (red line: the monitor locks the region on AUTH_AND_RESET)
 *   7. PAS_AUTH_AND_RESET
 *
 * Board policy (which carveout, which firmware) is passed in a QcomPasRequest; this file
 * owns no address and no file path. All memory operations are callbacks so PAS can run on
 * the host against a fake carveout and a fake SCM backend.
 */
#pragma once
#ifndef QCOM_PAS_H
#define QCOM_PAS_H

#include "types.h"
#include "QcomMdt.h"
#include "QcomScm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct QcomPasOps {
    VOID *ctx;
    INT32 (*map)(VOID *ctx, UINT64 pa, UINT64 size);
    VOID  (*unmap)(VOID *ctx, UINT64 pa, UINT64 size);
    /* Copies `fileSize` bytes of segment `index` from the firmware file into the carveout
     * at `dstPa`. The callback calls readFn(readCtx, fileOffset, ...) for the bytes. */
    INT32 (*load)(VOID *ctx, UINT32 index, UINT64 dstPa, UINT64 fileSize,
                  UINT64 fileOffset, QcomMdtReadFn readFn, VOID *readCtx);
    INT32 (*zero)(VOID *ctx, UINT64 pa, UINT64 size);
    VOID  (*clean)(VOID *ctx, UINT64 pa, UINT64 size);
} QcomPasOps;

typedef struct QcomPasRequest {
    UINT32 pasId;
    UINT64 carveoutPa;
    UINT64 carveoutSize;
    const QcomMdtImage *image;
    QcomMdtReadFn mdtRead;      /* split firmware reader */
    VOID *mdtCtx;
    const VOID *mdtBuffer;      /* monolithic image buffer (when mdtRead is NULL) */
    UINT64 mdtBufferSize;
    VOID *metadataVa;           /* caller-owned metadata buffer */
    UINT64 metadataPa;
    UINT64 metadataCapacity;
} QcomPasRequest;

typedef struct QcomPasResult {
    UINT32 segmentsLoaded;      /* loadable pieces copied */
    UINT32 bytesLoaded;
    UINT32 steps;               /* PAS calls that reached the monitor */
    UINT64 metadataBytes;
    BOOL   authIssued;
    BOOL   unmappedBeforeAuth;
} QcomPasResult;

/* Runs the full load sequence. Returns QCOM_OK only when every step, including the final
 * AUTH_AND_RESET, succeeded. */
INT32 qcomPasLoad(const QcomPasRequest *request, const QcomPasOps *ops, QcomPasResult *out);

/* Sends PAS_SHUTDOWN for an already loaded subsystem. */
INT32 qcomPasShutdown(UINT32 pasId, QcomPasResult *out);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_PAS_H */
