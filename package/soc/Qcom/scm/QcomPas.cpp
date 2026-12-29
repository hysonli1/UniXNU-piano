/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomPas.cpp — PAS load/shutdown lifecycle (see QcomPas.h). */
#include "types.h"
#include "QcomPas.h"

namespace {

typedef struct QcomPasBufferReader {
    const UINT8 *data;
    UINT64 size;
} QcomPasBufferReader;

INT32 PasBufferRead(VOID *ctx, UINT64 offset, VOID *to, BYTES length)
{
    const QcomPasBufferReader *r = (const QcomPasBufferReader *)ctx;
    if (r == 0 || r->data == 0 || to == 0 || offset > r->size || (UINT64)length > r->size - offset) {
        return QCOM_ERR_IO;
    }
    const UINT8 *src = r->data + offset;
    UINT8 *dst = (UINT8 *)to;
    for (BYTES i = 0; i < length; ++i) {
        dst[i] = src[i];
    }
    return QCOM_OK;
}

} /* namespace */

extern "C" {

INT32 qcomPasLoad(const QcomPasRequest *request, const QcomPasOps *ops, QcomPasResult *out)
{
    if (request == 0 || ops == 0 || out == 0 || request->image == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); ++i) {
        zp[i] = 0u;
    }
    const QcomMdtImage *image = request->image;
    if (image->count == 0u || image->count > QCOM_MDT_MAX_SEGMENTS) {
        return QCOM_ERR_PROTOCOL;
    }
    INT32 rc = qcom_mdt_check_carveout(image, request->carveoutPa, request->carveoutSize);
    if (rc != QcomMdtOk) {
        return rc;
    }
    if (ops->map == 0 || ops->unmap == 0 || ops->load == 0 || ops->zero == 0) {
        return QCOM_ERR_ARG;
    }

    /* Build the authentication metadata before touching the carveout. */
    if (request->metadataVa == 0 || request->metadataCapacity == 0u) {
        return QCOM_ERR_ARG;
    }
    UINT64 metaLen = 0;
    if (request->mdtBuffer != 0) {
        metaLen = qcom_mdt_metadata_size(image);
        if (metaLen == 0u || metaLen > request->metadataCapacity) {
            return QCOM_ERR_RANGE;
        }
        rc = qcom_mdt_metadata_buffer(image, request->mdtBuffer, request->mdtBufferSize,
                                      (UINT8 *)request->metadataVa, request->metadataCapacity);
    } else {
        if (request->mdtRead == 0) {
            return QCOM_ERR_ARG;
        }
        metaLen = qcom_mdt_metadata_size(image);
        if (metaLen == 0u || metaLen > request->metadataCapacity) {
            return QCOM_ERR_RANGE;
        }
        rc = qcom_mdt_metadata(image, request->mdtRead, request->mdtCtx,
                               (UINT8 *)request->metadataVa, request->metadataCapacity);
    }
    if (rc != QcomMdtOk) {
        return rc;
    }
    out->metadataBytes = metaLen;

    rc = ops->map(ops->ctx, request->carveoutPa, request->carveoutSize);
    if (rc != QCOM_OK) {
        return rc;
    }

    QcomScmResult scm;
    rc = qcomScmPasInitImage(request->pasId, request->metadataPa, &scm);
    if (rc == QCOM_OK) {
        out->steps++;
    } else {
        ops->unmap(ops->ctx, request->carveoutPa, request->carveoutSize);
        return rc;
    }

    /* Split images read pieces through the caller's mdtRead; monolithic images read them
     * from the in-memory buffer through a small reader adapter. */
    QcomPasBufferReader bufferReader;
    QcomMdtReadFn pieceRead = request->mdtRead;
    VOID *pieceReadCtx = request->mdtCtx;
    if (request->mdtBuffer != 0) {
        bufferReader.data = (const UINT8 *)request->mdtBuffer;
        bufferReader.size = request->mdtBufferSize;
        pieceRead = PasBufferRead;
        pieceReadCtx = &bufferReader;
    }

    /* Copy every loadable piece, zero its bss tail, clean the cache. */
    const UINT32 pieces = qcom_mdt_piece_count(image);
    for (UINT32 index = 0; index < pieces && rc == QCOM_OK; ++index) {
        QcomMdtPiece piece;
        rc = qcom_mdt_piece_layout(image, index, &piece);
        if (rc != QcomMdtOk) {
            break;
        }
        if (!piece.loadable) {
            continue;
        }
        const UINT64 dstPa = request->carveoutPa + piece.offset;
        rc = ops->load(ops->ctx, index, dstPa, piece.file_size, 0u, pieceRead, pieceReadCtx);
        if (rc != QCOM_OK) {
            break;
        }
        if (piece.memory_size > piece.file_size) {
            rc = ops->zero(ops->ctx, dstPa + piece.file_size, piece.memory_size - piece.file_size);
            if (rc != QCOM_OK) {
                break;
            }
        }
        if (ops->clean != 0) {
            ops->clean(ops->ctx, dstPa, piece.memory_size);
        }
        out->segmentsLoaded++;
        out->bytesLoaded += (UINT32)piece.file_size;
    }
    if (rc != QCOM_OK) {
        ops->unmap(ops->ctx, request->carveoutPa, request->carveoutSize);
        return rc;
    }

    rc = qcomScmPasMemSetup(request->pasId, request->carveoutPa, image->aligned_span, &scm);
    if (rc != QCOM_OK) {
        ops->unmap(ops->ctx, request->carveoutPa, request->carveoutSize);
        return rc;
    }
    out->steps++;

    /* Red line: the carveout must be unmapped before the monitor locks it on AUTH_AND_RESET. */
    ops->unmap(ops->ctx, request->carveoutPa, request->carveoutSize);
    out->unmappedBeforeAuth = (BOOL)1;

    rc = qcomScmPasAuthAndReset(request->pasId, &scm);
    if (rc != QCOM_OK) {
        return rc;
    }
    out->steps++;
    out->authIssued = (BOOL)1;
    return QCOM_OK;
}

INT32 qcomPasShutdown(UINT32 pasId, QcomPasResult *out)
{
    QcomScmResult scm;
    const INT32 rc = qcomScmPasShutdown(pasId, &scm);
    if (out != 0) {
        out->steps = (rc == QCOM_OK) ? 1u : 0u;
        out->authIssued = (BOOL)0;
    }
    return rc;
}

} /* extern "C" */
