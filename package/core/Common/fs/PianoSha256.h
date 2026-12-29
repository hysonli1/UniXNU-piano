/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PianoSha256.h — freestanding FIPS 180-4 SHA-256 for firmware verification (L0).
 * Zero heap allocation, zero static constructors, small stack frame (< 512 B). */
#ifndef PIANO_SHA256_H
#define PIANO_SHA256_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_SHA256_BYTES ((UINT32)32u)
#define PIANO_SHA256_BLOCK ((UINT32)64u)

typedef struct PianoSha256Ctx {
    UINT32 state[8];
    UINT64 totalBits;
    UINT32 bufLen;
    UINT8  buf[PIANO_SHA256_BLOCK];
} PianoSha256Ctx;

VOID piano_sha256_init(PianoSha256Ctx *ctx);
VOID piano_sha256_update(PianoSha256Ctx *ctx, const VOID *data, BYTES len);
VOID piano_sha256_final(PianoSha256Ctx *ctx, UINT8 out[PIANO_SHA256_BYTES]);
VOID piano_sha256_buffer(const VOID *data, BYTES len, UINT8 out[PIANO_SHA256_BYTES]);
/* Constant-time digest comparison (XOR fold across all 32 bytes). */
BOOL piano_sha256_equals(const UINT8 a[PIANO_SHA256_BYTES],
                         const UINT8 b[PIANO_SHA256_BYTES]);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_SHA256_H */
