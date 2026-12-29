/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sha256.h — freestanding FIPS 180-4 SHA-256 for firmware verification (L0).
 * Zero heap allocation, zero static constructors, small stack frame (< 512 B). */
#ifndef CORE_COMMON_SHA256_H
#define CORE_COMMON_SHA256_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHA256_BYTES ((UINT32)32u)
#define SHA256_BLOCK ((UINT32)64u)

typedef struct Sha256Ctx {
    UINT32 state[8];
    UINT64 totalBits;
    UINT32 bufLen;
    UINT8  buf[SHA256_BLOCK];
} Sha256Ctx;

VOID sha256_init(Sha256Ctx *ctx);
VOID sha256_update(Sha256Ctx *ctx, const VOID *data, BYTES len);
VOID sha256_final(Sha256Ctx *ctx, UINT8 out[SHA256_BYTES]);
VOID sha256_buffer(const VOID *data, BYTES len, UINT8 out[SHA256_BYTES]);
/* Constant-time digest comparison (XOR fold across all 32 bytes). */
BOOL sha256_equals(const UINT8 a[SHA256_BYTES],
                         const UINT8 b[SHA256_BYTES]);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_SHA256_H */
