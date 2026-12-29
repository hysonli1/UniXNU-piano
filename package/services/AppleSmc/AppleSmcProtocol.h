/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AppleSmcProtocol.h — freestanding macOS 27.3 AppleSMC KeyData wire codec.
 *
 * powerd / libSMC on macOS 27.3 send an 0x50-byte (80) or 0xA8-byte (168) SMCKeyData
 * structure over selector 2.  Both sizes share the same 0x30-byte header; the 0xA8
 * layout extends the 32-byte payload area to 120 bytes (0x30 + 120 == 0xA8).  The
 * multi-byte fields are stored in little-endian host order on the wire (arm64).
 *
 * Field offsets (verified against refs/tablets/onepluspad-2pro-macos SmcChargeLimit.h
 * and tests/smc.cpp):
 *   0x00 key (U32)        0x04 vers[6]       0x0a reserved0[2]  0x0c pLimit[16]
 *   0x1c dataSize (U32)   0x20 dataType (U32) 0x24 dataAttributes
 *   0x25 reserved1[3]     0x28 result         0x29 status         0x2a data8 (command)
 *   0x2b reserved2        0x2c data32 (U32)   0x30 bytes[32]
 *
 * This codec never allocates, never uses floating point and has no static constructors.
 * Invalid lengths are rejected without reading or writing the buffer; the service maps
 * that to SMC_BRIDGE_RES_BAD_PARAM (0x81). */
#pragma once
#ifndef PIANO_APPLE_SMC_PROTOCOL_H
#define PIANO_APPLE_SMC_PROTOCOL_H

#include "types.h"
#include "SmcBridgeContract.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_SMC_WIRE_SIZE_50      ((UINT32)0x50u) /* 80-byte SMCKeyData (powerd) */
#define PIANO_SMC_WIRE_SIZE_A8      ((UINT32)0xA8u) /* 168-byte SMCKeyData (libSMC) */
#define PIANO_SMC_WIRE_HEADER_SIZE  ((UINT32)0x30u) /* offset of bytes[] */
#define PIANO_SMC_WIRE_PAYLOAD_32   ((UINT32)0x20u) /* 32-byte payload in 0x50 */
#define PIANO_SMC_WIRE_PAYLOAD_120  ((UINT32)0x78u) /* 120-byte payload in 0xA8 */

#define PIANO_SMC_WIRE_OFF_KEY             ((UINT32)0x00u)
#define PIANO_SMC_WIRE_OFF_VERS            ((UINT32)0x04u)
#define PIANO_SMC_WIRE_OFF_RESERVED0       ((UINT32)0x0au)
#define PIANO_SMC_WIRE_OFF_PLIMIT          ((UINT32)0x0cu)
#define PIANO_SMC_WIRE_OFF_DATASIZE        ((UINT32)0x1cu)
#define PIANO_SMC_WIRE_OFF_DATATYPE        ((UINT32)0x20u)
#define PIANO_SMC_WIRE_OFF_DATAATTRIBUTES  ((UINT32)0x24u)
#define PIANO_SMC_WIRE_OFF_RESERVED1       ((UINT32)0x25u)
#define PIANO_SMC_WIRE_OFF_RESULT          ((UINT32)0x28u)
#define PIANO_SMC_WIRE_OFF_STATUS          ((UINT32)0x29u)
#define PIANO_SMC_WIRE_OFF_DATA8           ((UINT32)0x2au)
#define PIANO_SMC_WIRE_OFF_RESERVED2       ((UINT32)0x2bu)
#define PIANO_SMC_WIRE_OFF_DATA32          ((UINT32)0x2cu)
#define PIANO_SMC_WIRE_OFF_BYTES           ((UINT32)0x30u)

/* 0x50-byte SMCKeyData (80 bytes). */
typedef struct PianoSmcKeyData {
    UINT32 key;              /* 0x00: FourCC as a host-order 32-bit value */
    UINT8  vers[6];          /* 0x04 */
    UINT8  reserved0[2];     /* 0x0a */
    UINT8  pLimit[16];       /* 0x0c: "keyInfo" (key size/type descriptor) */
    UINT32 dataSize;         /* 0x1c: keyInfo.dataSize */
    UINT32 dataType;         /* 0x20: keyInfo.dataType */
    UINT8  dataAttributes;   /* 0x24 */
    UINT8  reserved1[3];     /* 0x25 */
    UINT8  result;           /* 0x28 */
    UINT8  status;           /* 0x29 */
    UINT8  data8;            /* 0x2a: command selector */
    UINT8  reserved2;        /* 0x2b */
    UINT32 data32;           /* 0x2c */
    UINT8  bytes[32];        /* 0x30: payload (low 32 bytes of the 0xA8 payload) */
} PianoSmcKeyData;

/* 0xA8-byte SMCKeyDataV2 (168 bytes): identical 0x30-byte header + 120-byte payload. */
typedef struct PianoSmcKeyDataV2 {
    UINT32 key;              /* 0x00 */
    UINT8  vers[6];          /* 0x04 */
    UINT8  reserved0[2];     /* 0x0a */
    UINT8  pLimit[16];       /* 0x0c */
    UINT32 dataSize;         /* 0x1c */
    UINT32 dataType;         /* 0x20 */
    UINT8  dataAttributes;   /* 0x24 */
    UINT8  reserved1[3];     /* 0x25 */
    UINT8  result;           /* 0x28 */
    UINT8  status;           /* 0x29 */
    UINT8  data8;            /* 0x2a */
    UINT8  reserved2;        /* 0x2b */
    UINT32 data32;           /* 0x2c */
    UINT8  bytes[120];       /* 0x30: full 120-byte payload */
} PianoSmcKeyDataV2;

#if defined(__cplusplus)
#define PIANO_SMC_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define PIANO_SMC_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* Exact 0x50 layout (matches the macOS 27.3 SmcKeyData reference). */
PIANO_SMC_STATIC_ASSERT(sizeof(PianoSmcKeyData) == PIANO_SMC_WIRE_SIZE_50,
                        "AppleSMC 0x50 SMCKeyData size");
PIANO_SMC_STATIC_ASSERT(offsetof(PianoSmcKeyData, key) == 0x00u &&
                        offsetof(PianoSmcKeyData, vers) == 0x04u &&
                        offsetof(PianoSmcKeyData, reserved0) == 0x0au &&
                        offsetof(PianoSmcKeyData, pLimit) == 0x0cu &&
                        offsetof(PianoSmcKeyData, dataSize) == 0x1cu &&
                        offsetof(PianoSmcKeyData, dataType) == 0x20u &&
                        offsetof(PianoSmcKeyData, dataAttributes) == 0x24u &&
                        offsetof(PianoSmcKeyData, reserved1) == 0x25u &&
                        offsetof(PianoSmcKeyData, result) == 0x28u &&
                        offsetof(PianoSmcKeyData, status) == 0x29u &&
                        offsetof(PianoSmcKeyData, data8) == 0x2au &&
                        offsetof(PianoSmcKeyData, reserved2) == 0x2bu &&
                        offsetof(PianoSmcKeyData, data32) == 0x2cu &&
                        offsetof(PianoSmcKeyData, bytes) == 0x30u,
                        "AppleSMC 0x50 SMCKeyData layout");
PIANO_SMC_STATIC_ASSERT(offsetof(PianoSmcKeyData, bytes) + 120u == PIANO_SMC_WIRE_SIZE_A8,
                        "AppleSMC 0xA8 SMCKeyData size");
PIANO_SMC_STATIC_ASSERT(PIANO_SMC_WIRE_HEADER_SIZE + PIANO_SMC_WIRE_PAYLOAD_32 ==
                        PIANO_SMC_WIRE_SIZE_50,
                        "AppleSMC 0x50 payload extent");
PIANO_SMC_STATIC_ASSERT(PIANO_SMC_WIRE_HEADER_SIZE + PIANO_SMC_WIRE_PAYLOAD_120 ==
                        PIANO_SMC_WIRE_SIZE_A8,
                        "AppleSMC 0xA8 payload extent");

/* Exact 0xA8 layout (same header, 120-byte payload). */
PIANO_SMC_STATIC_ASSERT(sizeof(PianoSmcKeyDataV2) == PIANO_SMC_WIRE_SIZE_A8,
                        "AppleSMC 0xA8 SMCKeyDataV2 size");
PIANO_SMC_STATIC_ASSERT(offsetof(PianoSmcKeyDataV2, key) == 0x00u &&
                        offsetof(PianoSmcKeyDataV2, dataSize) == 0x1cu &&
                        offsetof(PianoSmcKeyDataV2, dataType) == 0x20u &&
                        offsetof(PianoSmcKeyDataV2, result) == 0x28u &&
                        offsetof(PianoSmcKeyDataV2, data8) == 0x2au &&
                        offsetof(PianoSmcKeyDataV2, data32) == 0x2cu &&
                        offsetof(PianoSmcKeyDataV2, bytes) == 0x30u &&
                        offsetof(PianoSmcKeyDataV2, bytes) + PIANO_SMC_WIRE_PAYLOAD_120 ==
                            PIANO_SMC_WIRE_SIZE_A8,
                        "AppleSMC 0xA8 SMCKeyDataV2 layout");

/* Little-endian field accessors (macOS arm64 wire order). */
static inline UINT32 pianoSmcLoadLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) |
           ((UINT32)p[3] << 24);
}

static inline VOID pianoSmcStoreLe32(UINT8 *p, UINT32 value)
{
    p[0] = (UINT8)(value & 0xFFu);
    p[1] = (UINT8)((value >> 8) & 0xFFu);
    p[2] = (UINT8)((value >> 16) & 0xFFu);
    p[3] = (UINT8)((value >> 24) & 0xFFu);
}

/* TRUE only for the two macOS 27.3 KeyData sizes (0x50 or 0xA8). */
static inline BOOL pianoSmcWireSizeValid(UINT32 size)
{
    return (size == PIANO_SMC_WIRE_SIZE_50 || size == PIANO_SMC_WIRE_SIZE_A8)
               ? (BOOL)1
               : (BOOL)0;
}

/* Input and output buffers must describe the same KeyData format. */
static inline BOOL pianoSmcWireSizeMatches(UINT32 inLen, UINT32 outLen)
{
    return (inLen == outLen && pianoSmcWireSizeValid(inLen) != (BOOL)0) ? (BOOL)1
                                                                        : (BOOL)0;
}

static inline VOID pianoSmcWireClearBytes(UINT8 *buf, UINT32 len)
{
    UINT32 i;

    if (buf == 0) {
        return;
    }
    for (i = 0u; i < len; ++i) {
        buf[i] = 0u;
    }
}

static inline VOID pianoSmcKeyDataClear(PianoSmcKeyData *data)
{
    UINT32 i;

    if (data == 0) {
        return;
    }
    data->key = 0u;
    for (i = 0u; i < 6u; ++i) {
        data->vers[i] = 0u;
    }
    data->reserved0[0] = 0u;
    data->reserved0[1] = 0u;
    for (i = 0u; i < 16u; ++i) {
        data->pLimit[i] = 0u;
    }
    data->dataSize = 0u;
    data->dataType = 0u;
    data->dataAttributes = 0u;
    data->reserved1[0] = 0u;
    data->reserved1[1] = 0u;
    data->reserved1[2] = 0u;
    data->result = 0u;
    data->status = 0u;
    data->data8 = 0u;
    data->reserved2 = 0u;
    data->data32 = 0u;
    for (i = 0u; i < 32u; ++i) {
        data->bytes[i] = 0u;
    }
}

/* Decode the 0x50 header view from a 0x50- or 0xA8-byte wire buffer.
 * Returns FALSE (and leaves *out zeroed) for any other length. */
static inline BOOL pianoSmcWireDecode(const UINT8 *inBuf, UINT32 inLen,
                                      PianoSmcKeyData *out)
{
    UINT32 i;

    if (inBuf == 0 || out == 0 || pianoSmcWireSizeValid(inLen) == (BOOL)0) {
        return (BOOL)0;
    }
    pianoSmcKeyDataClear(out);
    out->key = pianoSmcLoadLe32(inBuf + PIANO_SMC_WIRE_OFF_KEY);
    for (i = 0u; i < 6u; ++i) {
        out->vers[i] = inBuf[PIANO_SMC_WIRE_OFF_VERS + i];
    }
    out->reserved0[0] = inBuf[PIANO_SMC_WIRE_OFF_RESERVED0 + 0u];
    out->reserved0[1] = inBuf[PIANO_SMC_WIRE_OFF_RESERVED0 + 1u];
    for (i = 0u; i < 16u; ++i) {
        out->pLimit[i] = inBuf[PIANO_SMC_WIRE_OFF_PLIMIT + i];
    }
    out->dataSize = pianoSmcLoadLe32(inBuf + PIANO_SMC_WIRE_OFF_DATASIZE);
    out->dataType = pianoSmcLoadLe32(inBuf + PIANO_SMC_WIRE_OFF_DATATYPE);
    out->dataAttributes = inBuf[PIANO_SMC_WIRE_OFF_DATAATTRIBUTES];
    out->reserved1[0] = inBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 0u];
    out->reserved1[1] = inBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 1u];
    out->reserved1[2] = inBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 2u];
    out->result = inBuf[PIANO_SMC_WIRE_OFF_RESULT];
    out->status = inBuf[PIANO_SMC_WIRE_OFF_STATUS];
    out->data8 = inBuf[PIANO_SMC_WIRE_OFF_DATA8];
    out->reserved2 = inBuf[PIANO_SMC_WIRE_OFF_RESERVED2];
    out->data32 = pianoSmcLoadLe32(inBuf + PIANO_SMC_WIRE_OFF_DATA32);
    for (i = 0u; i < 32u; ++i) {
        out->bytes[i] = inBuf[PIANO_SMC_WIRE_OFF_BYTES + i];
    }
    return (BOOL)1;
}

/* Encode a 0x50 header view into a 0x50- or 0xA8-byte wire buffer.
 * The whole output buffer is zeroed first, so bytes 0x50..0xA7 of the 0xA8 format
 * are always zero.  Returns FALSE for an invalid output length. */
static inline BOOL pianoSmcWireEncode(UINT8 *outBuf, UINT32 outLen,
                                      const PianoSmcKeyData *in)
{
    UINT32 i;

    if (outBuf == 0 || in == 0 || pianoSmcWireSizeValid(outLen) == (BOOL)0) {
        return (BOOL)0;
    }
    pianoSmcWireClearBytes(outBuf, outLen);
    pianoSmcStoreLe32(outBuf + PIANO_SMC_WIRE_OFF_KEY, in->key);
    for (i = 0u; i < 6u; ++i) {
        outBuf[PIANO_SMC_WIRE_OFF_VERS + i] = in->vers[i];
    }
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED0 + 0u] = in->reserved0[0];
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED0 + 1u] = in->reserved0[1];
    for (i = 0u; i < 16u; ++i) {
        outBuf[PIANO_SMC_WIRE_OFF_PLIMIT + i] = in->pLimit[i];
    }
    pianoSmcStoreLe32(outBuf + PIANO_SMC_WIRE_OFF_DATASIZE, in->dataSize);
    pianoSmcStoreLe32(outBuf + PIANO_SMC_WIRE_OFF_DATATYPE, in->dataType);
    outBuf[PIANO_SMC_WIRE_OFF_DATAATTRIBUTES] = in->dataAttributes;
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 0u] = in->reserved1[0];
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 1u] = in->reserved1[1];
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED1 + 2u] = in->reserved1[2];
    outBuf[PIANO_SMC_WIRE_OFF_RESULT] = in->result;
    outBuf[PIANO_SMC_WIRE_OFF_STATUS] = in->status;
    outBuf[PIANO_SMC_WIRE_OFF_DATA8] = in->data8;
    outBuf[PIANO_SMC_WIRE_OFF_RESERVED2] = in->reserved2;
    pianoSmcStoreLe32(outBuf + PIANO_SMC_WIRE_OFF_DATA32, in->data32);
    for (i = 0u; i < 32u; ++i) {
        outBuf[PIANO_SMC_WIRE_OFF_BYTES + i] = in->bytes[i];
    }
    return (BOOL)1;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_APPLE_SMC_PROTOCOL_H */
