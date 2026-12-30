/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsPolicy.cpp — integer-only DSP governor, ALS curve and orientation/rotation. */
#include "SensorsPolicy.h"

namespace {

inline UINT32 absDiff(UINT32 a, UINT32 b)
{
    return (a > b) ? (a - b) : (b - a);
}

inline INT64 abs64(INT64 v)
{
    return (v < 0) ? -v : v;
}

inline INT64 clamp64(INT64 v, INT64 lo, INT64 hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} /* namespace */

extern "C" {

/* =====================================================================================
 * Governor
 * ===================================================================================== */

VOID snsGovernorDefaults(SnsGovernorConfig *cfg)
{
    if (cfg == 0) {
        return;
    }
    cfg->settleMs = 20000u;
    cfg->backoffFirstMs = 1000u;
    cfg->backoffMaxMs = 64000u;
    cfg->bucket = 8u;
    cfg->refillPerSec = 4u;
    cfg->allowWithoutCharger = (BOOL)0;
}

VOID snsGovernorInit(SnsGovernor *g, const SnsGovernorConfig *cfg)
{
    if (g == 0) {
        return;
    }
    snsGovernorDefaults(&g->cfg);
    if (cfg != 0) {
        g->cfg = *cfg;
    }
    if (g->cfg.backoffFirstMs == 0u) {
        g->cfg.backoffFirstMs = 1u;
    }
    if (g->cfg.backoffMaxMs < g->cfg.backoffFirstMs) {
        g->cfg.backoffMaxMs = g->cfg.backoffFirstMs;
    }
    if (g->cfg.bucket == 0u) {
        g->cfg.bucket = 1u;
    }
    g->state = SNS_GUARD_WAIT;
    g->reason = SNS_GUARD_REASON_NONE;
    g->latched = (BOOL)0;
    g->baselineSet = (BOOL)0;
    g->chargerGen0 = 0u;
    g->linkGen0 = 0u;
    g->upSeen = (BOOL)0;
    g->upSince = 0u;
    g->started = (BOOL)0;
    g->backoffUntil = 0u;
    g->backoffMs = 0u;
    g->tokensMilli = g->cfg.bucket * 1000u;
    g->refillAt = 0u;
    g->requests = 0u;
    g->refused = 0u;
    g->failures = 0u;
}

VOID snsGovernorStrike(SnsGovernor *g, INT32 reason)
{
    if (g == 0) {
        return;
    }
    if (g->latched != (BOOL)0) {
        return;
    }
    g->latched = (BOOL)1;
    g->state = SNS_GUARD_OFF;
    g->reason = reason;
}

INT32 snsGovernorObserve(SnsGovernor *g, const AdspHealthSnapshot *health, UINT64 nowMs)
{
    BOOL chargerOk;
    if (g == 0) {
        return SNS_GUARD_OFF;
    }
    if (g->latched != (BOOL)0) {
        return SNS_GUARD_OFF;
    }
    /* Single strike: ANY unusable health report ends the boot for this client. */
    if (health == 0 || adspHealthIsUsable(health) == (BOOL)0) {
        INT32 reason = (health != 0 && health->crashReason[0] != '\0')
                           ? SNS_GUARD_REASON_CRASH : SNS_GUARD_REASON_FATAL;
        snsGovernorStrike(g, reason);
        return SNS_GUARD_OFF;
    }
    if (g->baselineSet == (BOOL)0) {
        g->chargerGen0 = health->chargerGeneration;
        g->linkGen0 = health->linkGeneration;
        g->baselineSet = (BOOL)1;
    } else if (health->chargerGeneration != g->chargerGen0 ||
               health->linkGeneration != g->linkGen0) {
        snsGovernorStrike(g, SNS_GUARD_REASON_GENERATION);
        return SNS_GUARD_OFF;
    }
    chargerOk = (health->chargerPdState == ADSP_CHARGER_PD_UP) ? (BOOL)1 : (BOOL)0;
    if (g->cfg.allowWithoutCharger == (BOOL)0) {
        if (chargerOk == (BOOL)0) {
            /* Charger-first admission; a charger domain that drops after we started
             * is DSP trouble and latches OFF. */
            if (g->started != (BOOL)0) {
                snsGovernorStrike(g, SNS_GUARD_REASON_CHARGER);
                return SNS_GUARD_OFF;
            }
            g->upSeen = (BOOL)0;
            if (g->state == SNS_GUARD_BACKOFF && nowMs < g->backoffUntil) {
                return g->state;
            }
            g->state = SNS_GUARD_WAIT;
            return SNS_GUARD_WAIT;
        }
        if (g->upSeen == (BOOL)0 || nowMs < g->upSince) {
            g->upSeen = (BOOL)1;
            g->upSince = nowMs;
        }
        if (g->started == (BOOL)0 && (nowMs - g->upSince) < (UINT64)g->cfg.settleMs) {
            if (g->state == SNS_GUARD_BACKOFF && nowMs < g->backoffUntil) {
                return g->state;
            }
            g->state = SNS_GUARD_WAIT;
            return SNS_GUARD_WAIT;
        }
    }
    if (g->state == SNS_GUARD_BACKOFF && nowMs < g->backoffUntil) {
        return SNS_GUARD_BACKOFF;
    }
    g->state = SNS_GUARD_RUN;
    g->started = (BOOL)1;
    if (g->refillAt == 0u) {
        g->refillAt = nowMs;
    }
    return SNS_GUARD_RUN;
}

BOOL snsGovernorMayRequest(SnsGovernor *g, UINT64 nowMs)
{
    UINT64 cap;
    if (g == 0 || g->state != SNS_GUARD_RUN) {
        if (g != 0) {
            ++g->refused;
        }
        return (BOOL)0;
    }
    cap = (UINT64)g->cfg.bucket * 1000ull;
    if (nowMs > g->refillAt) {
        const UINT64 elapsed = nowMs - g->refillAt;
        const UINT64 add = elapsed * (UINT64)g->cfg.refillPerSec;
        UINT64 tokens = (UINT64)g->tokensMilli + add;
        if (tokens > cap) {
            tokens = cap;
        }
        g->tokensMilli = (UINT32)tokens;
        g->refillAt = nowMs;
    } else if (nowMs < g->refillAt) {
        g->refillAt = nowMs;
    }
    if (g->tokensMilli < 1000u) {
        ++g->refused;
        return (BOOL)0;
    }
    g->tokensMilli -= 1000u;
    ++g->requests;
    return (BOOL)1;
}

VOID snsGovernorResult(SnsGovernor *g, BOOL ok, UINT64 nowMs)
{
    if (g == 0 || g->latched != (BOOL)0) {
        return;
    }
    if (ok != (BOOL)0) {
        g->backoffMs = 0u;
        if (g->state == SNS_GUARD_BACKOFF) {
            g->state = SNS_GUARD_RUN;
        }
        return;
    }
    ++g->failures;
    if (g->state == SNS_GUARD_OFF || g->state == SNS_GUARD_WAIT) {
        return;
    }
    if (g->backoffMs == 0u) {
        g->backoffMs = g->cfg.backoffFirstMs;
    } else if (g->backoffMs <= g->cfg.backoffMaxMs / 2u) {
        g->backoffMs *= 2u;
    } else {
        g->backoffMs = g->cfg.backoffMaxMs;
    }
    if (g->backoffMs > g->cfg.backoffMaxMs) {
        g->backoffMs = g->cfg.backoffMaxMs;
    }
    g->backoffUntil = nowMs + (UINT64)g->backoffMs;
    g->state = SNS_GUARD_BACKOFF;
}

VOID snsGovernorDisable(SnsGovernor *g)
{
    snsGovernorStrike(g, SNS_GUARD_REASON_DISABLED);
}

BOOL snsGovernorServeFiles(const SnsGovernor *g)
{
    if (g == 0) {
        return (BOOL)0;
    }
    return (g->state != SNS_GUARD_OFF) ? (BOOL)1 : (BOOL)0;
}

const CHAR8 *snsGuardStateName(INT32 state)
{
    switch (state) {
    case SNS_GUARD_WAIT: return "wait";
    case SNS_GUARD_RUN: return "run";
    case SNS_GUARD_BACKOFF: return "backoff";
    case SNS_GUARD_OFF: return "off";
    default: return "?";
    }
}

const CHAR8 *snsGuardReasonName(INT32 reason)
{
    switch (reason) {
    case SNS_GUARD_REASON_NONE: return "none";
    case SNS_GUARD_REASON_FATAL: return "fatal";
    case SNS_GUARD_REASON_CRASH: return "crash";
    case SNS_GUARD_REASON_CHARGER: return "charger";
    case SNS_GUARD_REASON_GENERATION: return "generation";
    case SNS_GUARD_REASON_LINK: return "link";
    case SNS_GUARD_REASON_FILES: return "files";
    case SNS_GUARD_REASON_DISABLED: return "disabled";
    default: return "?";
    }
}

/* =====================================================================================
 * Integer IEEE-754 helpers and axis maps
 * ===================================================================================== */

UINT32 snsRateBits(UINT32 hz)
{
    UINT32 p = 0u;
    UINT32 t;
    UINT32 exp;
    UINT32 mant;
    if (hz == 0u) {
        return 0u;
    }
    t = hz;
    while (t > 1u && p < 31u) {
        t >>= 1;
        ++p;
    }
    exp = 127u + p;
    mant = (hz << (23u - p)) & 0x7FFFFFu;
    return (exp << 23) | mant;
}

static INT64 floatScale(UINT32 bits, INT64 num, INT64 den, INT32 shift, INT64 lo,
                        INT64 hi)
{
    const UINT32 exponent = (bits >> 23) & 0xFFu;
    const UINT32 fraction = bits & 0x7FFFFFu;
    const BOOL negative = ((bits >> 31) != 0u) ^ (num < 0);
    UINT64 mant;
    INT32 power;
    UINT64 magNum;
    UINT64 product;
    UINT64 result;
    if (den <= 0) {
        return clamp64(0, lo, hi);
    }
    if (exponent == 0xFFu) {
        if (fraction != 0u) {
            return clamp64(0, lo, hi); /* NaN -> 0 */
        }
        return negative ? lo : hi; /* infinity saturates */
    }
    mant = (exponent != 0u) ? (0x800000u | (UINT64)fraction) : (UINT64)fraction;
    power = ((exponent != 0u) ? ((INT32)exponent - 150) : -149) + shift;
    magNum = (num < 0) ? ((UINT64)0 - (UINT64)num) : (UINT64)num;
    if (mant == 0u || magNum == 0u) {
        return clamp64(0, lo, hi);
    }
    product = mant * magNum;
    if (power >= 0) {
        if (power > 62 || product > (0x7FFFFFFFFFFFFFFFull >> power)) {
            return negative ? lo : hi;
        }
        product <<= power;
        result = (product + (UINT64)den / 2u) / (UINT64)den;
    } else {
        INT32 k = -power;
        UINT64 divisor;
        if (k > 62) {
            return clamp64(0, lo, hi);
        }
        if (k > 31) {
            const INT32 drop = k - 31;
            product = (product + ((UINT64)1u << (drop - 1))) >> drop;
            k = 31;
        }
        divisor = (UINT64)den << k;
        result = (product + divisor / 2u) / divisor;
    }
    if (result > 0x7FFFFFFFFFFFFFFFull) {
        return negative ? lo : hi;
    }
    {
        const INT64 value = negative ? -(INT64)result : (INT64)result;
        return clamp64(value, lo, hi);
    }
}

INT32 snsFloatToMilli(UINT32 bits)
{
    return (INT32)floatScale(bits, 1000, 1, 0, -2147483647LL - 1, 2147483647LL);
}

INT32 snsAccelToFixed16(UINT32 bits)
{
    return (INT32)floatScale(bits, -100000, 980665, 16, -2147483647LL - 1, 2147483647LL);
}

VOID snsAxesIdentity(SnsAxes *a)
{
    if (a == 0) {
        return;
    }
    for (UINT32 i = 0u; i < 3u; ++i) {
        a->src[i] = (UINT8)i;
        a->neg[i] = 0u;
    }
}

BOOL snsAxesValid(const SnsAxes *a)
{
    UINT32 seen = 0u;
    if (a == 0) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i < 3u; ++i) {
        if (a->src[i] > 2u || a->neg[i] > 1u) {
            return (BOOL)0;
        }
        seen |= 1u << a->src[i];
    }
    return (seen == 7u) ? (BOOL)1 : (BOOL)0;
}

VOID snsAxesApply(const SnsAxes *a, const INT32 in[3], INT32 out[3])
{
    if (a == 0 || in == 0 || out == 0) {
        return;
    }
    for (UINT32 i = 0u; i < 3u; ++i) {
        const INT32 v = in[a->src[i] % 3u];
        if (a->neg[i] != 0u) {
            out[i] = (v == (-2147483647 - 1)) ? 2147483647 : -v;
        } else {
            out[i] = v;
        }
    }
}

BOOL snsAxesParse(const CHAR8 *text, SnsAxes *accel, SnsAxes *gyro, SnsAxes *mag)
{
    SnsAxes maps[3];
    BOOL given[3] = { (BOOL)0, (BOOL)0, (BOOL)0 };
    UINT32 at = 0u;
    if (text == 0) {
        return (BOOL)0;
    }
    snsAxesIdentity(&maps[0]);
    snsAxesIdentity(&maps[1]);
    snsAxesIdentity(&maps[2]);
    while (text[at] != '\0') {
        const CHAR8 which = text[at++];
        INT32 k;
        SnsAxes m;
        if (which == 'a') {
            k = 0;
        } else if (which == 'g') {
            k = 1;
        } else if (which == 'm') {
            k = 2;
        } else {
            return (BOOL)0;
        }
        if (given[k] != (BOOL)0) {
            return (BOOL)0;
        }
        snsAxesIdentity(&m);
        for (UINT32 i = 0u; i < 3u; ++i) {
            const CHAR8 sign = text[at];
            const CHAR8 axis = (sign != '\0') ? text[at + 1u] : '\0';
            if ((sign != '+' && sign != '-') || axis < 'x' || axis > 'z') {
                return (BOOL)0;
            }
            m.neg[i] = (sign == '-') ? 1u : 0u;
            m.src[i] = (UINT8)(axis - 'x');
            at += 2u;
        }
        if (snsAxesValid(&m) == (BOOL)0) {
            return (BOOL)0;
        }
        maps[k] = m;
        given[k] = (BOOL)1;
        if (text[at] == ',' || text[at] == '.') {
            ++at;
            if (text[at] == '\0') {
                return (BOOL)0;
            }
        } else if (text[at] != '\0') {
            return (BOOL)0;
        }
    }
    if (given[0] == (BOOL)0 && given[1] == (BOOL)0 && given[2] == (BOOL)0) {
        return (BOOL)0;
    }
    if (accel != 0) {
        *accel = maps[0];
    }
    if (gyro != 0) {
        *gyro = maps[1];
    }
    if (mag != 0) {
        *mag = maps[2];
    }
    return (BOOL)1;
}

VOID snsAxesText(const SnsAxes *a, CHAR8 out[7])
{
    if (a == 0 || out == 0) {
        return;
    }
    for (UINT32 i = 0u; i < 3u; ++i) {
        out[2u * i] = (a->neg[i] != 0u) ? '-' : '+';
        out[2u * i + 1u] = (CHAR8)('x' + (a->src[i] % 3u));
    }
    out[6] = '\0';
}

/* =====================================================================================
 * Ambient light
 * ===================================================================================== */

const SnsCurvePoint kSnsAlsCurve[] = {
    { 0u, 40u },     { 5u, 60u },     { 20u, 110u },   { 50u, 170u },
    { 100u, 240u },  { 200u, 320u },  { 400u, 420u },  { 800u, 540u },
    { 1500u, 660u }, { 3000u, 800u }, { 6000u, 920u }, { 10000u, 1000u },
};
const UINT32 kSnsAlsCurveCount = (UINT32)(sizeof(kSnsAlsCurve) / sizeof(kSnsAlsCurve[0]));

UINT32 snsAlsCurvePermille(UINT32 lux)
{
    const UINT32 n = kSnsAlsCurveCount;
    if (lux <= kSnsAlsCurve[0].lux) {
        return kSnsAlsCurve[0].permille;
    }
    for (UINT32 i = 1u; i < n; ++i) {
        const SnsCurvePoint a = kSnsAlsCurve[i - 1u];
        const SnsCurvePoint b = kSnsAlsCurve[i];
        if (lux <= b.lux) {
            const UINT64 span = (UINT64)(b.lux - a.lux);
            const UINT64 at = (UINT64)(lux - a.lux);
            const UINT64 delta = (b.permille > a.permille) ? (b.permille - a.permille)
                                                         : (a.permille - b.permille);
            UINT64 interp = (delta * at + span / 2u) / span;
            return (b.permille > a.permille) ? (a.permille + (UINT32)interp)
                                              : (a.permille - (UINT32)interp);
        }
    }
    return kSnsAlsCurve[n - 1u].permille;
}

UINT32 snsAlsEndLux(VOID)
{
    return kSnsAlsCurve[kSnsAlsCurveCount - 1u].lux;
}

VOID snsAlsInit(SnsAls *a)
{
    if (a == 0) {
        return;
    }
    a->has = (BOOL)0;
    a->goal = 0u;
    a->smoothQ16 = 0u;
    a->published = 0xFFFFFFFFu;
    a->lastMs = 0u;
    a->publishedMs = 0u;
}

INT32 snsAlsStep(SnsAls *a, BOOL haveSample, INT32 milliLux, UINT64 nowMs)
{
    UINT32 value;
    if (a == 0) {
        return -1;
    }
    if (haveSample != (BOOL)0) {
        const UINT32 lux = (milliLux <= 0)
                               ? 0u
                               : (UINT32)(((INT64)milliLux + 500) / 1000);
        const UINT32 target = snsAlsCurvePermille(lux);
        if (a->has == (BOOL)0) {
            a->has = (BOOL)1;
            a->goal = target;
            a->smoothQ16 = target << 16;
            a->lastMs = nowMs;
            a->publishedMs = nowMs;
            a->published = target;
            return (INT32)target;
        }
        if (lux == 0u || lux >= snsAlsEndLux() || absDiff(target, a->goal) >= SNS_ALS_HYSTERESIS) {
            a->goal = target;
        }
    }
    if (a->has == (BOOL)0) {
        return -1;
    }
    if (nowMs > a->lastMs) {
        UINT64 dt = nowMs - a->lastMs;
        const UINT64 tau = ((a->goal << 16) > a->smoothQ16) ? SNS_ALS_UP_MS : SNS_ALS_DOWN_MS;
        INT64 alpha;
        INT64 gap;
        INT64 next;
        if (dt > 60000u) {
            dt = 60000u;
        }
        alpha = (INT64)((dt << 16) / (tau + dt));
        gap = ((INT64)((UINT64)a->goal << 16)) - (INT64)a->smoothQ16;
        next = (INT64)a->smoothQ16 + (gap * alpha) / 65536;
        if (abs64(((INT64)((UINT64)a->goal << 16)) - next) < (2 << 16)) {
            next = (INT64)((UINT64)a->goal << 16);
        }
        if (next < 0) {
            next = 0;
        }
        if (next > (INT64)((UINT64)1000u << 16)) {
            next = (INT64)((UINT64)1000u << 16);
        }
        a->smoothQ16 = (UINT32)next;
        a->lastMs = nowMs;
    }
    value = (a->smoothQ16 + 0x8000u) >> 16;
    if (value == a->published) {
        return -1;
    }
    if (nowMs < a->publishedMs || (nowMs - a->publishedMs) < SNS_ALS_PUBLISH_MS) {
        return -1;
    }
    if (absDiff(value, a->published) < SNS_ALS_STEP && value != a->goal) {
        return -1;
    }
    a->published = value;
    a->publishedMs = nowMs;
    return (INT32)value;
}

/* =====================================================================================
 * Orientation and rotation
 * ===================================================================================== */

#define SNS_ORIENT_ONE ((INT64)1 << 16)
#define SNS_ORIENT_TOP ((INT64)8 << 16)

VOID snsOrientInit(SnsOrient *o)
{
    if (o == 0) {
        return;
    }
    o->state = SNS_STATE_UNKNOWN;
    o->candidate = SNS_STATE_UNKNOWN;
    o->since = 0u;
    o->edge = SNS_EDGE_NONE;
}

INT32 snsOrientEdgeOf(INT32 state)
{
    switch (state) {
    case SNS_STATE_PORTRAIT: return SNS_EDGE_TOP;
    case SNS_STATE_LANDSCAPE_LEFT: return SNS_EDGE_LEFT;
    case SNS_STATE_UPSIDE_DOWN: return SNS_EDGE_BOTTOM;
    case SNS_STATE_LANDSCAPE_RIGHT: return SNS_EDGE_RIGHT;
    default: return SNS_EDGE_NONE;
    }
}

const CHAR8 *snsEdgeName(INT32 edge)
{
    switch (edge) {
    case SNS_EDGE_TOP: return "top";
    case SNS_EDGE_LEFT: return "left";
    case SNS_EDGE_BOTTOM: return "bottom";
    case SNS_EDGE_RIGHT: return "right";
    default: return "none";
    }
}

static INT32 orientClassify(const SnsOrient *o, INT64 x, INT64 y, INT64 z)
{
    const INT64 ax = abs64(x);
    const INT64 ay = abs64(y);
    const INT64 az = abs64(z);
    INT64 length;
    INT32 leading;
    if (ax > SNS_ORIENT_TOP || ay > SNS_ORIENT_TOP || az > SNS_ORIENT_TOP) {
        return o->state;
    }
    length = x * x + y * y + z * z;
    if (length * 100 < 36 * (SNS_ORIENT_ONE * SNS_ORIENT_ONE) ||
        length * 100 > 196 * (SNS_ORIENT_ONE * SNS_ORIENT_ONE)) {
        return o->state;
    }
    if (az * az * 100 >= 72 * length) {
        return (z < 0) ? SNS_STATE_FACE_UP : SNS_STATE_FACE_DOWN;
    }
    if ((ax * ax + ay * ay) * 100 < 16 * length) {
        return o->state; /* neither flat nor upright enough */
    }
    {
        const INT32 portrait = (y < 0) ? SNS_STATE_PORTRAIT : SNS_STATE_UPSIDE_DOWN;
        const INT32 landscape = (x < 0) ? SNS_STATE_LANDSCAPE_LEFT
                                        : SNS_STATE_LANDSCAPE_RIGHT;
        leading = (ay >= ax) ? portrait : landscape;
        if (leading == o->state) {
            return leading;
        }
        if (ay >= ax) {
            if (ay * 10 >= ax * 13) {
                return leading;
            }
        } else {
            if (ax * 10 >= ay * 13) {
                return leading;
            }
        }
    }
    return o->state;
}

INT32 snsOrientUpdateAt(SnsOrient *o, INT32 x, INT32 y, INT32 z, UINT64 nowMs,
                        UINT64 holdMs)
{
    INT32 shown;
    if (o == 0) {
        return -1;
    }
    shown = orientClassify(o, x, y, z);
    if (shown == o->state) {
        o->candidate = shown;
        return -1;
    }
    if (shown != o->candidate || nowMs < o->since) {
        o->candidate = shown;
        o->since = nowMs;
        return -1;
    }
    if ((nowMs - o->since) < holdMs) {
        return -1;
    }
    o->state = shown;
    return shown;
}

INT32 snsOrientUpdate(SnsOrient *o, INT32 x, INT32 y, INT32 z, UINT64 nowMs)
{
    return snsOrientUpdateAt(o, x, y, z, nowMs, SNS_ORIENT_HOLD_MS);
}

INT32 snsOrientSample(SnsOrient *o, const SnsAxes *axes, const UINT32 bits[3],
                      UINT64 nowMs)
{
    INT32 in[3];
    INT32 out[3];
    INT32 shown;
    INT32 edge;
    if (o == 0 || axes == 0 || bits == 0) {
        return -1;
    }
    for (UINT32 i = 0u; i < 3u; ++i) {
        if ((bits[i] & 0x7F800000u) == 0x7F800000u) {
            o->candidate = o->state;
            return -1;
        }
        in[i] = snsAccelToFixed16(bits[i]);
    }
    snsAxesApply(axes, in, out);
    shown = snsOrientUpdate(o, out[0], out[1], out[2], nowMs);
    if (shown < 0) {
        return -1;
    }
    edge = snsOrientEdgeOf(shown);
    if (edge < 0) {
        return -1; /* flat / face-up / face-down keep the previous edge */
    }
    if (o->edge == edge) {
        return -1;
    }
    o->edge = edge;
    return edge;
}

VOID snsRotationDefaults(SnsRotationConfig *cfg)
{
    if (cfg == 0) {
        return;
    }
    cfg->degrees[SNS_EDGE_TOP] = 0u;
    cfg->degrees[SNS_EDGE_LEFT] = 90u;
    cfg->degrees[SNS_EDGE_BOTTOM] = 180u;
    cfg->degrees[SNS_EDGE_RIGHT] = 270u;
    cfg->settleMs = 600u;
    cfg->minIntervalMs = 1000u;
}

VOID snsRotationInit(SnsRotation *r)
{
    if (r == 0) {
        return;
    }
    r->rotation = -1;
    r->edge = SNS_EDGE_NONE;
    r->edgeSince = 0u;
    r->changedMs = 0u;
}

INT32 snsRotationStep(SnsRotation *r, const SnsRotationConfig *cfg, INT32 edge,
                      BOOL attached, BOOL hallClosed, BOOL locked, UINT64 nowMs)
{
    INT32 want;
    if (r == 0 || cfg == 0) {
        return -1;
    }
    if (attached != (BOOL)0 || hallClosed != (BOOL)0) {
        /* Keyboard cover attached or hall closed: hold the normal landscape. */
        r->edge = SNS_EDGE_NONE;
        if (r->rotation == 0) {
            return -1;
        }
        r->rotation = 0;
        r->changedMs = nowMs;
        return 0;
    }
    if (edge < SNS_EDGE_TOP || edge > SNS_EDGE_RIGHT) {
        r->edge = SNS_EDGE_NONE;
        return -1;
    }
    if (edge != r->edge) {
        r->edge = edge;
        r->edgeSince = nowMs;
        return -1;
    }
    if (locked != (BOOL)0) {
        return -1;
    }
    if (nowMs < r->edgeSince || (nowMs - r->edgeSince) < (UINT64)cfg->settleMs) {
        return -1;
    }
    want = cfg->degrees[edge];
    if (want == r->rotation) {
        return -1;
    }
    if (r->rotation >= 0 && (nowMs < r->changedMs ||
                             (nowMs - r->changedMs) < (UINT64)cfg->minIntervalMs)) {
        return -1;
    }
    r->rotation = want;
    r->changedMs = nowMs;
    return want;
}

} /* extern "C" */
