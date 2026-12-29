/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PianoSha256.c — freestanding FIPS 180-4 SHA-256 implementation (L0). */
#include "types.h"
#include "PianoSha256.h"

static const UINT32 kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static UINT32 Rotr32(UINT32 x, UINT32 n)
{
    return (x >> n) | (x << (32u - n));
}

static UINT32 LoadBe32(const UINT8 *p)
{
    return ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) |
           ((UINT32)p[2] << 8)  |  (UINT32)p[3];
}

static VOID StoreBe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v >> 24);
    p[1] = (UINT8)(v >> 16);
    p[2] = (UINT8)(v >> 8);
    p[3] = (UINT8)v;
}

static VOID Sha256Compress(UINT32 state[8], const UINT8 block[64])
{
    UINT32 w[64];
    UINT32 i;
    UINT32 a, b, c, d, e, f, g, h;

    for (i = 0u; i < 16u; ++i) {
        w[i] = LoadBe32(block + i * 4u);
    }
    for (i = 16u; i < 64u; ++i) {
        const UINT32 s0 = Rotr32(w[i - 15u], 7u) ^ Rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        const UINT32 s1 = Rotr32(w[i - 2u], 17u) ^ Rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    f = state[5];
    g = state[6];
    h = state[7];
    for (i = 0u; i < 64u; ++i) {
        const UINT32 S1 = Rotr32(e, 6u) ^ Rotr32(e, 11u) ^ Rotr32(e, 25u);
        const UINT32 ch = (e & f) ^ ((~e) & g);
        const UINT32 temp1 = h + S1 + ch + kSha256K[i] + w[i];
        const UINT32 S0 = Rotr32(a, 2u) ^ Rotr32(a, 13u) ^ Rotr32(a, 22u);
        const UINT32 maj = (a & b) ^ (a & c) ^ (b & c);
        const UINT32 temp2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

VOID piano_sha256_init(PianoSha256Ctx *ctx)
{
    if (ctx == 0) {
        return;
    }
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->totalBits = 0u;
    ctx->bufLen = 0u;
}

VOID piano_sha256_update(PianoSha256Ctx *ctx, const VOID *data, BYTES len)
{
    const UINT8 *src = (const UINT8 *)data;
    BYTES pos = 0u;

    if (ctx == 0 || (src == 0 && len != 0u)) {
        return;
    }
    ctx->totalBits += (UINT64)len * 8u;
    while (pos < len) {
        const UINT32 space = PIANO_SHA256_BLOCK - ctx->bufLen;
        const UINT32 take = ((len - pos) < (BYTES)space) ? (UINT32)(len - pos) : space;
        UINT32 i;
        for (i = 0u; i < take; ++i) {
            ctx->buf[ctx->bufLen + i] = src[pos + i];
        }
        ctx->bufLen += take;
        pos += take;
        if (ctx->bufLen == PIANO_SHA256_BLOCK) {
            Sha256Compress(ctx->state, ctx->buf);
            ctx->bufLen = 0u;
        }
    }
}

VOID piano_sha256_final(PianoSha256Ctx *ctx, UINT8 out[PIANO_SHA256_BYTES])
{
    UINT32 i;
    if (ctx == 0 || out == 0 || ctx->bufLen >= PIANO_SHA256_BLOCK) {
        return;
    }
    ctx->buf[ctx->bufLen++] = 0x80u;
    if (ctx->bufLen > 56u) {
        while (ctx->bufLen < PIANO_SHA256_BLOCK) {
            ctx->buf[ctx->bufLen++] = 0u;
        }
        Sha256Compress(ctx->state, ctx->buf);
        ctx->bufLen = 0u;
    }
    while (ctx->bufLen < 56u) {
        ctx->buf[ctx->bufLen++] = 0u;
    }
    StoreBe32(ctx->buf + 56u, (UINT32)(ctx->totalBits >> 32));
    StoreBe32(ctx->buf + 60u, (UINT32)(ctx->totalBits & 0xFFFFFFFFu));
    Sha256Compress(ctx->state, ctx->buf);
    for (i = 0u; i < 8u; ++i) {
        StoreBe32(out + i * 4u, ctx->state[i]);
    }
}

VOID piano_sha256_buffer(const VOID *data, BYTES len, UINT8 out[PIANO_SHA256_BYTES])
{
    PianoSha256Ctx ctx;
    piano_sha256_init(&ctx);
    piano_sha256_update(&ctx, data, len);
    piano_sha256_final(&ctx, out);
}

BOOL piano_sha256_equals(const UINT8 a[PIANO_SHA256_BYTES],
                         const UINT8 b[PIANO_SHA256_BYTES])
{
    UINT8 diff = 0u;
    UINT32 i;
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    for (i = 0u; i < PIANO_SHA256_BYTES; ++i) {
        diff |= (UINT8)(a[i] ^ b[i]);
    }
    return (diff == 0u) ? (BOOL)1 : (BOOL)0;
}
