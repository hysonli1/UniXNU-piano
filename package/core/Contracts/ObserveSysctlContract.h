/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ObserveSysctlContract.h — root-only read-only 64 KiB bounded snapshot formatter (L2.5). */
#pragma once
#ifndef PIANO_OBSERVE_SYSCTL_CONTRACT_H
#define PIANO_OBSERVE_SYSCTL_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_OBSERVE_MAX_BYTES ((UINT32)65536u)

typedef struct PianoObserveText {
    CHAR8 *buf;
    UINT32 cap;
    UINT32 len;
    BOOL   overflowed;
} PianoObserveText;

static inline VOID pianoObserveInit(PianoObserveText *t, CHAR8 *buf, UINT32 cap)
{
    if (t == 0) {
        return;
    }
    t->buf = buf;
    t->cap = cap;
    t->len = 0u;
    t->overflowed = (BOOL)0;
    if (buf != 0 && cap > 0u) {
        buf[0] = 0;
    }
}

static inline BOOL pianoObserveOverflowed(const PianoObserveText *t)
{
    return (t != 0 && t->overflowed) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL pianoObserveAccessAllowed(BOOL isRoot, BOOL isWrite)
{
    if (isWrite) {
        return (BOOL)0;
    }
    return isRoot ? (BOOL)1 : (BOOL)0;
}

static inline VOID pianoObserveAppendChar(PianoObserveText *t, CHAR8 ch)
{
    if (t == 0 || t->buf == 0 || t->cap == 0u) {
        return;
    }
    if (t->len + 1u >= t->cap) {
        t->overflowed = (BOOL)1;
        return;
    }
    t->buf[t->len++] = ch;
    t->buf[t->len] = 0;
}

static inline VOID pianoObserveAppendStr(PianoObserveText *t, const CHAR8 *s)
{
    UINT32 i = 0u;
    if (t == 0 || s == 0) {
        return;
    }
    while (s[i] != 0) {
        pianoObserveAppendChar(t, s[i++]);
    }
}

static inline VOID pianoObserveAppendU64(PianoObserveText *t, UINT64 v)
{
    CHAR8 digits[24];
    UINT32 n = 0u;
    if (v == 0u) {
        pianoObserveAppendChar(t, '0');
        return;
    }
    while (v != 0u && n < 24u) {
        digits[n++] = (CHAR8)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        pianoObserveAppendChar(t, digits[--n]);
    }
}

static inline VOID pianoObserveAppendI64(PianoObserveText *t, INT64 v)
{
    UINT64 mag;
    if (v < 0) {
        pianoObserveAppendChar(t, '-');
        mag = (UINT64)(-(v + 1)) + 1u;
    } else {
        mag = (UINT64)v;
    }
    pianoObserveAppendU64(t, mag);
}

static inline VOID pianoObserveAppendKv(PianoObserveText *t, const CHAR8 *key, INT64 val)
{
    pianoObserveAppendStr(t, key);
    pianoObserveAppendChar(t, '=');
    pianoObserveAppendI64(t, val);
    pianoObserveAppendChar(t, '\n');
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_OBSERVE_SYSCTL_CONTRACT_H */
