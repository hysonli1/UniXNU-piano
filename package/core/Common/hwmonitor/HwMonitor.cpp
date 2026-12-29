/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HwMonitor.cpp — L0 Plan C+ lock-free SeqLock telemetry bus (zero heap, zero static ctors). */
#include "types.h"
#include "HwMonitor.h"

namespace {

HwMonSlot     gSlots[HWMON_MAX_SLOTS];
HwMonIdentity gIdentity;
BOOL          gInitialized;
UINT8         gWriteLock;

VOID LockWrite(VOID)
{
    while (__atomic_test_and_set(&gWriteLock, __ATOMIC_ACQUIRE)) {
    }
}

VOID UnlockWrite(VOID)
{
    __atomic_clear(&gWriteLock, __ATOMIC_RELEASE);
}

BOOL ReadSlot(UINT32 idx, HwMonSlot *out)
{
    const HwMonSlot *s = &gSlots[idx];
    for (UINT32 attempt = 0u; attempt < 8u; ++attempt) {
        const UINT32 s1 = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        const HwMonSlot snap = *s;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const UINT32 s2 = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
        if (s1 == s2) {
            *out = snap;
            return snap.valid;
        }
    }
    return (BOOL)0;
}

VOID CopyStr(CHAR8 *dst, UINT32 cap, const CHAR8 *src)
{
    if (dst == 0 || cap == 0u) {
        return;
    }
    UINT32 i = 0u;
    if (src != 0) {
        while (src[i] != 0 && i + 1u < cap) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = 0;
}

BOOL StrEq(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    UINT32 i = 0u;
    while (a[i] != 0 && b[i] != 0) {
        if (a[i] != b[i]) {
            return (BOOL)0;
        }
        ++i;
    }
    return (a[i] == 0 && b[i] == 0) ? (BOOL)1 : (BOOL)0;
}

VOID ZeroSlots(VOID)
{
    UINT8 *p = reinterpret_cast<UINT8 *>(gSlots);
    for (UINTN i = 0u; i < sizeof(gSlots); ++i) {
        p[i] = 0u;
    }
}

VOID AppendChar(CHAR8 *buf, UINT32 cap, UINT32 *len, BOOL *overflow, CHAR8 ch)
{
    if (*len + 1u >= cap) {
        if (overflow != 0) {
            *overflow = (BOOL)1;
        }
        return;
    }
    buf[(*len)++] = ch;
    buf[*len] = 0;
}

VOID AppendStr(CHAR8 *buf, UINT32 cap, UINT32 *len, BOOL *overflow, const CHAR8 *s)
{
    UINT32 i = 0u;
    if (s == 0) {
        return;
    }
    while (s[i] != 0) {
        AppendChar(buf, cap, len, overflow, s[i++]);
    }
}

VOID AppendI64(CHAR8 *buf, UINT32 cap, UINT32 *len, BOOL *overflow, INT64 v)
{
    UINT64 mag;
    if (v < 0) {
        AppendChar(buf, cap, len, overflow, '-');
        mag = (UINT64)(-(v + 1)) + 1u;
    } else {
        mag = (UINT64)v;
    }
    CHAR8 d[24];
    UINT32 n = 0u;
    if (mag == 0u) {
        AppendChar(buf, cap, len, overflow, '0');
        return;
    }
    while (mag != 0u && n < 24u) {
        d[n++] = (CHAR8)('0' + (mag % 10u));
        mag /= 10u;
    }
    while (n > 0u) {
        AppendChar(buf, cap, len, overflow, d[--n]);
    }
}

INT32 FindSlot(const CHAR8 *key, BOOL allowAlloc)
{
    INT32 freeIdx = -1;
    for (UINT32 i = 0u; i < HWMON_MAX_SLOTS; ++i) {
        if (gSlots[i].key[0] != 0 && StrEq(gSlots[i].key, key)) {
            return (INT32)i;
        }
        if (gSlots[i].key[0] == 0 && freeIdx < 0) {
            freeIdx = (INT32)i;
        }
    }
    return allowAlloc ? freeIdx : -1;
}

} /* namespace */

extern "C" {

VOID hw_mon_init(VOID)
{
    if (!gInitialized) {
        ZeroSlots();
        gInitialized = (BOOL)1;
    }
}

VOID hw_mon_reset_for_test(VOID)
{
    ZeroSlots();
    CopyStr(gIdentity.board, HWMON_ID_MAX, "");
    CopyStr(gIdentity.soc, HWMON_ID_MAX, "");
    CopyStr(gIdentity.cpuModel, HWMON_ID_MAX, "");
    gIdentity.cpuCount = 0u;
    gWriteLock = 0u;
    gInitialized = (BOOL)1;
}

VOID hw_mon_set_platform_identity(const CHAR8 *board, const CHAR8 *soc,
                                  const CHAR8 *cpuModel, UINT32 cpuCount)
{
    CopyStr(gIdentity.board, HWMON_ID_MAX, board);
    CopyStr(gIdentity.soc, HWMON_ID_MAX, soc);
    CopyStr(gIdentity.cpuModel, HWMON_ID_MAX, cpuModel);
    gIdentity.cpuCount = cpuCount;
}

const HwMonIdentity *hw_mon_get_identity(VOID)
{
    return &gIdentity;
}

BOOL hw_mon_publish(const CHAR8 *key, INT64 value, HwMonUnit unit, UINT64 nowContinuousUs)
{
    if (key == 0 || key[0] == 0) {
        return (BOOL)0;
    }
    hw_mon_init();
    LockWrite();
    const INT32 idx = FindSlot(key, (BOOL)1);
    if (idx < 0) {
        UnlockWrite();
        return (BOOL)0;
    }
    HwMonSlot *s = &gSlots[idx];
    const UINT32 seq0 = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, seq0 + 1u, __ATOMIC_RELAXED); /* odd: writing */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    CopyStr(s->key, HWMON_KEY_MAX, key);
    s->value = value;
    s->unit = unit;
    s->updatedContinuousUs = nowContinuousUs;
    s->valid = (BOOL)1;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&s->seq, seq0 + 2u, __ATOMIC_RELAXED); /* even: stable */
    UnlockWrite();
    return (BOOL)1;
}

BOOL hw_mon_withdraw(const CHAR8 *key)
{
    if (key == 0 || key[0] == 0) {
        return (BOOL)0;
    }
    LockWrite();
    const INT32 idx = FindSlot(key, (BOOL)0);
    if (idx < 0) {
        UnlockWrite();
        return (BOOL)0;
    }
    HwMonSlot *s = &gSlots[idx];
    const UINT32 seq0 = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, seq0 + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    s->valid = (BOOL)0;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&s->seq, seq0 + 2u, __ATOMIC_RELAXED);
    UnlockWrite();
    return (BOOL)1;
}

BOOL hw_mon_read(const CHAR8 *key, HwMonSlot *out)
{
    if (key == 0 || key[0] == 0 || out == 0) {
        return (BOOL)0;
    }
    const INT32 idx = FindSlot(key, (BOOL)0);
    if (idx < 0) {
        return (BOOL)0;
    }
    return ReadSlot((UINT32)idx, out);
}

UINT32 hw_mon_format_kv(CHAR8 *outBuf, UINT32 cap, BOOL *outOverflow)
{
    UINT32 len = 0u;
    if (outOverflow != 0) {
        *outOverflow = (BOOL)0;
    }
    if (outBuf == 0 || cap == 0u) {
        if (outOverflow != 0) {
            *outOverflow = (BOOL)1;
        }
        return 0u;
    }
    outBuf[0] = 0;
    for (UINT32 i = 0u; i < HWMON_MAX_SLOTS; ++i) {
        HwMonSlot snap;
        if (!ReadSlot(i, &snap) || snap.key[0] == 0) {
            continue;
        }
        AppendStr(outBuf, cap, &len, outOverflow, snap.key);
        AppendChar(outBuf, cap, &len, outOverflow, '=');
        AppendI64(outBuf, cap, &len, outOverflow, snap.value);
        AppendChar(outBuf, cap, &len, outOverflow, '\n');
    }
    return len;
}

BOOL hw_mon_handle_command(const CHAR8 *cmd, HwMonEmitFn emit, VOID *ctx)
{
    if (cmd == 0 || emit == 0) {
        return (BOOL)0;
    }
    if (StrEq(cmd, "hwmon.help")) {
        emit(ctx, "hwmon.status | hwmon.dump | hwmon.help\n");
        return (BOOL)1;
    }
    if (StrEq(cmd, "hwmon.status")) {
        CHAR8 line[128];
        UINT32 len = 0u;
        BOOL ovf = (BOOL)0;
        UINT32 active = 0u;
        for (UINT32 i = 0u; i < HWMON_MAX_SLOTS; ++i) {
            HwMonSlot snap;
            if (ReadSlot(i, &snap) && snap.key[0] != 0) {
                ++active;
            }
        }
        line[0] = 0;
        AppendStr(line, sizeof(line), &len, &ovf, "board=");
        AppendStr(line, sizeof(line), &len, &ovf, gIdentity.board[0] ? gIdentity.board : "unknown");
        AppendStr(line, sizeof(line), &len, &ovf, " soc=");
        AppendStr(line, sizeof(line), &len, &ovf, gIdentity.soc[0] ? gIdentity.soc : "unknown");
        AppendStr(line, sizeof(line), &len, &ovf, " active=");
        AppendI64(line, sizeof(line), &len, &ovf, (INT64)active);
        AppendChar(line, sizeof(line), &len, &ovf, '\n');
        emit(ctx, line);
        return (BOOL)1;
    }
    if (StrEq(cmd, "hwmon.dump")) {
        CHAR8 buf[1024];
        BOOL ovf = (BOOL)0;
        (VOID)hw_mon_format_kv(buf, sizeof(buf), &ovf);
        emit(ctx, buf);
        if (ovf) {
            emit(ctx, "<truncated>\n");
        }
        return (BOOL)1;
    }
    return (BOOL)0;
}

} /* extern "C" */
