/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootArgsContract.h — legacy 1023B vs 4 KiB ADT tail boot-args & L3 stage ladder (L2.5). */
#pragma once
#ifndef PIANO_BOOT_ARGS_CONTRACT_H
#define PIANO_BOOT_ARGS_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_LEGACY_BOOTARGS_CAP      ((UINT32)896u)
#define PIANO_LEGACY_BOOTARGS_HARD_MAX ((UINT32)1023u)
#define PIANO_EXTENDED_BOOTARGS_MAX    ((UINT32)4096u)
#define PIANO_ADT_BOOTARGS_PROP        "piano-boot-args"

typedef enum PianoDriverStage {
    PIANO_DRV_STAGE_INERT  = 0, /* default: decline in probe() */
    PIANO_DRV_STAGE_SURVEY = 1, /* read-only hardware survey */
    PIANO_DRV_STAGE_INIT   = 2, /* power/clock/controller init */
    PIANO_DRV_STAGE_ACTIVE = 3, /* full runtime service */
} PianoDriverStage;

/* ---------------------------------------------------------------------------------------
 * Plan A feature switches: stage switches and bounded parameter switches.
 * PianoFeatureSwitches.def is the single source of truth for enum ids, boot-arg keys,
 * module names and defaults/ranges. All stage switches default to 0
 * (PIANO_DRV_STAGE_INERT); U32 switch/param values are parsed as pure decimal only.
 * --------------------------------------------------------------------------------------- */
typedef enum PianoFeatureSwitchId {
#define PIANO_STAGE_SWITCH(enum_id, bootarg_key, module_name, default_stage) enum_id,
#include "PianoFeatureSwitches.def"
#undef PIANO_STAGE_SWITCH
    PIANO_SW_COUNT
} PianoFeatureSwitchId;

typedef enum PianoFeatureParamId {
#define PIANO_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) enum_id,
#include "PianoFeatureSwitches.def"
#undef PIANO_PARAM_SWITCH
    PIANO_PARAM_COUNT
} PianoFeatureParamId;

static inline UINT32 pianoBaStrLen(const CHAR8 *s)
{
    UINT32 n = 0u;
    if (s == 0) {
        return 0u;
    }
    while (s[n] != 0) {
        ++n;
    }
    return n;
}

static inline BOOL pianoBaIsSpace(CHAR8 c)
{
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n') ? (BOOL)1 : (BOOL)0;
}

static inline BOOL pianoBootArgsMerge(const CHAR8 *legacyArgs, const CHAR8 *adtTail,
                                      CHAR8 *outBuf, UINT32 outCap)
{
    UINT32 pos = 0u;
    UINT32 i;
    const CHAR8 *a = (legacyArgs != 0) ? legacyArgs : "";
    const CHAR8 *b = (adtTail != 0) ? adtTail : "";
    const UINT32 la = pianoBaStrLen(a);
    const UINT32 lb = pianoBaStrLen(b);
    const BOOL needSep = (la > 0u && lb > 0u) ? (BOOL)1 : (BOOL)0;
    const UINT32 total = la + (needSep ? 1u : 0u) + lb;

    if (outBuf == 0 || outCap == 0u || total >= outCap) {
        return (BOOL)0;
    }
    for (i = 0u; i < la; ++i) {
        outBuf[pos++] = a[i];
    }
    if (needSep) {
        outBuf[pos++] = ' ';
    }
    for (i = 0u; i < lb; ++i) {
        outBuf[pos++] = b[i];
    }
    outBuf[pos] = 0;
    return (BOOL)1;
}

/* Pure-decimal U32 lookup.
 *
 * The line is a whitespace-separated list of key=value tokens. A token matches only
 * when the key starts at a token boundary and is followed by '=' (so "xpiano-ufs=5"
 * never matches "piano-ufs"). Values must be decimal digits only and fit in 32 bits;
 * "0x2", a bare "key=", overflow and trailing non-whitespace characters are rejected.
 * Invalid matching tokens are skipped; the first valid matching occurrence wins.
 */
static inline BOOL pianoBootArgsParseU32Found(const CHAR8 *line, const CHAR8 *key,
                                              UINT32 *outVal)
{
    const UINT32 klen = pianoBaStrLen(key);
    const CHAR8 *p = line;

    if (line == 0 || key == 0 || klen == 0u || outVal == 0) {
        return (BOOL)0;
    }
    for (;;) {
        UINT32 j = 0u;
        while (pianoBaIsSpace(*p) != (BOOL)0) {
            ++p;
        }
        if (*p == 0) {
            break;
        }
        while (j < klen && p[j] == key[j]) {
            ++j;
        }
        if (j == klen && p[j] == '=') {
            const CHAR8 *q = p + klen + 1u;
            UINT64 value = 0u;
            BOOL any = (BOOL)0;
            BOOL overflow = (BOOL)0;

            while (*q >= '0' && *q <= '9') {
                const UINT32 digit = (UINT32)(*q - '0');
                if (value > (0xFFFFFFFFULL - (UINT64)digit) / 10ULL) {
                    overflow = (BOOL)1;
                    break;
                }
                value = value * 10ULL + (UINT64)digit;
                any = (BOOL)1;
                ++q;
            }
            if (overflow == (BOOL)0 && any != (BOOL)0 &&
                (*q == 0 || pianoBaIsSpace(*q) != (BOOL)0)) {
                *outVal = (UINT32)value;
                return (BOOL)1;
            }
        }
        while (*p != 0 && pianoBaIsSpace(*p) == (BOOL)0) {
            ++p;
        }
    }
    return (BOOL)0;
}

static inline UINT32 pianoBootArgsParseU32(const CHAR8 *line, const CHAR8 *key,
                                           UINT32 defaultVal)
{
    UINT32 value = 0u;
    if (pianoBootArgsParseU32Found(line, key, &value) != (BOOL)0) {
        return value;
    }
    return defaultVal;
}

/* Plan A U64 lookup: pure decimal OR 0x/0X-prefixed hex (1..16 hex digits), overflow
 * checked against 2^64-1. Whitespace/token/key rules match the U32 parser above: the
 * key must sit at a token boundary, and bare "key=", bare "0x", trailing junk and
 * overflowing values are rejected. The first valid matching occurrence wins. Because
 * the merged store places legacyArgs before adtTail, an ESP (unixnu.toml) value
 * therefore overrides the ADT default. A matching token with an invalid value is
 * skipped, so a later valid occurrence still applies.
 */
static inline BOOL pianoBootArgsParseU64Found(const CHAR8 *line, const CHAR8 *key,
                                              UINT64 *outVal)
{
    const UINT32 klen = pianoBaStrLen(key);
    const CHAR8 *p = line;

    if (line == 0 || key == 0 || klen == 0u || outVal == 0) {
        return (BOOL)0;
    }
    for (;;) {
        UINT32 j = 0u;
        while (pianoBaIsSpace(*p) != (BOOL)0) {
            ++p;
        }
        if (*p == 0) {
            break;
        }
        while (j < klen && p[j] == key[j]) {
            ++j;
        }
        if (j == klen && p[j] == '=') {
            const CHAR8 *q = p + klen + 1u;
            UINT64 value = 0u;
            BOOL any = (BOOL)0;
            BOOL overflow = (BOOL)0;

            if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
                q += 2;
                while ((*q >= '0' && *q <= '9') ||
                       (*q >= 'a' && *q <= 'f') ||
                       (*q >= 'A' && *q <= 'F')) {
                    UINT32 nibble;
                    if (*q >= '0' && *q <= '9') {
                        nibble = (UINT32)(*q - '0');
                    } else if (*q >= 'a' && *q <= 'f') {
                        nibble = (UINT32)(*q - 'a') + 10u;
                    } else {
                        nibble = (UINT32)(*q - 'A') + 10u;
                    }
                    if ((value >> 60) != 0u) {
                        overflow = (BOOL)1;
                        break;
                    }
                    value = (value << 4) | (UINT64)nibble;
                    any = (BOOL)1;
                    ++q;
                }
            } else {
                while (*q >= '0' && *q <= '9') {
                    const UINT32 digit = (UINT32)(*q - '0');
                    if (value > (0xFFFFFFFFFFFFFFFFULL - (UINT64)digit) / 10ULL) {
                        overflow = (BOOL)1;
                        break;
                    }
                    value = value * 10ULL + (UINT64)digit;
                    any = (BOOL)1;
                    ++q;
                }
            }
            if (overflow == (BOOL)0 && any != (BOOL)0 &&
                (*q == 0 || pianoBaIsSpace(*q) != (BOOL)0)) {
                *outVal = value;
                return (BOOL)1;
            }
        }
        while (*p != 0 && pianoBaIsSpace(*p) == (BOOL)0) {
            ++p;
        }
    }
    return (BOOL)0;
}

static inline PianoDriverStage pianoDriverDefaultStage(const CHAR8 *driverName)
{
    (VOID)driverName;
    return PIANO_DRV_STAGE_INERT;
}

/* ---------------------------------------------------------------------------------------
 * Plan A unified merged 4 KiB boot-args store (legacy ESP args + ADT tail).
 * Implemented in PianoContracts.c. Zero heap: the store is a static .bss buffer.
 * --------------------------------------------------------------------------------------- */

/* Merge legacyArgs + " " + adtTail into the store. Returns TRUE on success. On failure
 * (merged length >= PIANO_EXTENDED_BOOTARGS_MAX + 1) the store is cleared, so every
 * switch safely falls back to its default. */
BOOL pianoBootArgsStoreInit(const CHAR8 *legacyArgs, const CHAR8 *adtTail);
/* Clear the store: the merged line becomes "" and every switch returns its default. */
VOID pianoBootArgsStoreReset(VOID);
/* NUL-terminated merged line; "" before init and after reset. */
const CHAR8 *pianoBootArgsStoreLine(VOID);
/* Plan A U64 lookup (decimal or 0x/0X hex) over the merged store. */
BOOL pianoBootArgsLookupU64(const CHAR8 *key, UINT64 *outVal);

/* Stage switch value; absent, invalid or out-of-range -> PIANO_DRV_STAGE_INERT (0). */
PianoDriverStage pianoFeatureGetStage(PianoFeatureSwitchId id);
/* Bounded parameter value; absent or outside [min,max] -> the .def default. */
UINT32 pianoFeatureGetParam(PianoFeatureParamId id);
/* Boot-arg key for an id; "" for an invalid id. */
const CHAR8 *pianoFeatureSwitchKey(PianoFeatureSwitchId id);
const CHAR8 *pianoFeatureParamKey(PianoFeatureParamId id);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_BOOT_ARGS_CONTRACT_H */
