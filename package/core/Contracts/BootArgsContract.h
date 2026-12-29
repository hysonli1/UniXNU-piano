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

static inline UINT32 pianoBootArgsParseU32(const CHAR8 *line, const CHAR8 *key,
                                           UINT32 defaultVal)
{
    const UINT32 klen = pianoBaStrLen(key);
    UINT32 i = 0u;
    if (line == 0 || key == 0 || klen == 0u) {
        return defaultVal;
    }
    while (line[i] != 0) {
        while (line[i] == ' ' || line[i] == '\t') {
            ++i;
        }
        if (line[i] == 0) {
            break;
        }
        UINT32 j = 0u;
        while (j < klen && line[i + j] == key[j]) {
            ++j;
        }
        if (j == klen && line[i + j] == '=') {
            UINT32 p = i + j + 1u;
            UINT32 val = 0u;
            BOOL any = (BOOL)0;
            while (line[p] >= '0' && line[p] <= '9') {
                val = val * 10u + (UINT32)(line[p] - '0');
                any = (BOOL)1;
                ++p;
            }
            if (any && (line[p] == 0 || line[p] == ' ' || line[p] == '\t')) {
                return val;
            }
        }
        while (line[i] != 0 && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
    }
    return defaultVal;
}

static inline PianoDriverStage pianoDriverDefaultStage(const CHAR8 *driverName)
{
    (VOID)driverName;
    return PIANO_DRV_STAGE_INERT;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_BOOT_ARGS_CONTRACT_H */
