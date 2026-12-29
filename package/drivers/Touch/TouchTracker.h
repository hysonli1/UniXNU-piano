/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchTracker.h — portable 8-slot multi-touch tracker (integer only, no allocation).
 *
 * Rules (UPSTREAM PianoTouch/TouchTrack.h; TOUCH-002 adaptive EMA):
 *   - matching: each frame, the pairs (contact, point) within gatePx of where the contact
 *     was heading (its last position plus its last per-frame motion), nearest first, each
 *     contact and point once;
 *   - hysteresis: only a point at the threshold (strong) starts a contact, which counts
 *     after `confirm` frames in a row (or at once when its first peak reaches fastPeak);
 *     a contact it already follows continues on a weaker point (lowPercent) and ends
 *     after `hold` frames in a row without one, or at the first frame without one once
 *     it was last seen liftMs ago;
 *   - its position moves only when it moved more than jitterPx; TOUCH-002 adaptive EMA:
 *     at or below smoothSlowPx (6 px) 6/16, 6..19 px linear ramp 6/16 -> 15/16, at or
 *     past smoothFastPx (20 px) raw follow with zero lag;
 *   - palm rejection: a point whose blob has palmNodes nodes or more, or palmPeaks peaks
 *     or more, is a palm.  A palm never starts a contact; a contact whose point turns
 *     into one is a palm until it lifts (sticky); a new contact inside a recent palm's
 *     bounding box (palm zones, palmLingerMs after the palm was last seen there) is a
 *     palm too;
 *   - monotonic timestamp guard: a frame whose nowMs is older than the last accepted
 *     frame is rejected before any state changes (no underflowed durations).
 * IDs run 1..255 (0 is none), never two alike at once.  All scratch (pairs, notes) lives
 * in the caller-owned TouchTracker; no heap, no libc, no FP, no static constructors.
 */
#pragma once
#ifndef PIANO_TOUCH_TRACKER_H
#define PIANO_TOUCH_TRACKER_H

#include "types.h"
#include "TouchMatrix.h"

namespace piano_touch {

constexpr UINT32 kTrackMaxTracks   = 8u;
constexpr UINT32 kTrackMaxPalmZones = 4u;
constexpr UINT32 kTrackMaxPairs    = kTrackMaxTracks * kMatrixMaxPoints;
constexpr INT32 kTrackPalmZoneMargin = 2; /* nodes around a palm's blob still the palm's */

struct TouchTrackerConfig {
    UINT32 confirm;       /* frames in a row a new contact needs */
    UINT32 hold;          /* frames in a row without it before it ends */
    UINT32 liftMs;        /* or one frame without it once it was last seen this long ago */
    INT32 fastPeak;       /* a first frame this strong counts at once (0: always confirm) */
    INT32 gatePx;         /* the farthest a contact is followed frame to frame */
    INT32 jitterPx;       /* its position changes only past this */
    INT32 smoothSlowPx;   /* at or below this step (frames >= 2): 6/16 EMA */
    INT32 smoothFastPx;   /* 6..19 px ramp 6/16 -> 15/16; at or past 20 px: raw follow */
    UINT32 palmNodes;     /* a blob this large is a palm (0: no palm by size) */
    UINT32 palmPeaks;     /* a blob with this many peaks is a palm (0: no palm by peaks) */
    UINT32 palmLingerMs;  /* a palm zone lasts this long after the palm was last seen */
};

inline TouchTrackerConfig touchTrackerDefaultConfig()
{
    TouchTrackerConfig c;
    c.confirm = 2u;
    c.hold = 3u;
    c.liftMs = 40u;
    c.fastPeak = 400;
    c.gatePx = 400;
    c.jitterPx = 2;
    c.smoothSlowPx = 6;
    c.smoothFastPx = 20;
    c.palmNodes = 48u;
    c.palmPeaks = 3u;
    c.palmLingerMs = 500u;
    return c;
}

enum class TouchTrackState : UINT8 {
    free = 0,
    pending = 1,
    active = 2,
};

struct TouchTrack {
    TouchTrackState state;
    UINT8 id;
    BOOL palm;
    BOOL matched;
    UINT8 seen;
    UINT8 missed;
    INT32 x;      /* panel pixels, jitter filtered: what the gestures see */
    INT32 y;
    INT32 rawX;
    INT32 rawY;
    INT32 vx;
    INT32 vy;
    INT32 peak;
    INT32 maxPeak;
    UINT16 area;
    UINT16 maxArea;
    UINT8 blobPeaks;
    UINT32 frames;   /* frames it was matched in */
    UINT64 downMs;   /* when it became active */
    UINT64 seenMs;   /* when it was last matched */
};

struct TouchPalmZone {
    BOOL live;
    UINT8 r0;
    UINT8 c0;
    UINT8 r1;
    UINT8 c1;
    UINT64 lastMs;
};

enum class TouchTrackNoteKind : UINT8 {
    down = 0,
    up = 1,
    palm = 2,
};

struct TouchTrackNote {
    TouchTrackNoteKind kind;
    UINT8 slot;
    TouchTrack track;
};

struct TouchTrackerPair {
    INT64 d2;
    UINT8 slot;
    UINT8 point;
};

/* Caller-owned state; never stack-allocate one of these. */
struct TouchTracker {
    TouchTrackerConfig cfg;
    TouchTrack t[kTrackMaxTracks];
    TouchPalmZone zones[kTrackMaxPalmZones];
    UINT8 nextId;
    UINT32 downs;
    UINT32 ups;
    UINT32 palms;
    UINT32 palmPoints;
    UINT32 noSlot;
    UINT32 frames;
    TouchTrackNote notes[3u * kTrackMaxTracks];
    TouchTrackerPair pairs[kTrackMaxPairs];
    UINT32 noteCount;
    UINT64 lastMs; /* monotonic timestamp guard */
};

/* Short alias matching the module description ("Tracker struct"). */
using Tracker = TouchTracker;
using TrackConfig = TouchTrackerConfig;

inline VOID trackerReset(TouchTracker &tr, const TouchTrackerConfig &cfg)
{
    touchZeroMemory(&tr, sizeof(tr));
    tr.cfg = cfg;
    tr.nextId = 1u;
    tr.lastMs = 0u;
}

inline UINT32 trackerLive(const TouchTracker &tr)
{
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < kTrackMaxTracks; ++i) {
        if (tr.t[i].state != TouchTrackState::free) {
            ++n;
        }
    }
    return n;
}

inline UINT32 trackerActive(const TouchTracker &tr, BOOL fingersOnly)
{
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < kTrackMaxTracks; ++i) {
        const TouchTrack &k = tr.t[i];
        if (k.state == TouchTrackState::active && (!fingersOnly || !k.palm)) {
            ++n;
        }
    }
    return n;
}

namespace tracker_detail {

inline VOID note(TouchTracker &tr, TouchTrackNoteKind kind, UINT32 slot)
{
    if (tr.noteCount < (UINT32)(sizeof(tr.notes) / sizeof(tr.notes[0]))) {
        tr.notes[tr.noteCount].kind = kind;
        tr.notes[tr.noteCount].slot = (UINT8)slot;
        tr.notes[tr.noteCount].track = tr.t[slot];
        ++tr.noteCount;
    }
}

inline BOOL palmPoint(const TouchTrackerConfig &c, const TouchPoint &p)
{
    if (c.palmNodes != 0u && (UINT32)p.area >= c.palmNodes) {
        return TRUE;
    }
    if (c.palmPeaks != 0u && (UINT32)p.blobPeaks >= c.palmPeaks) {
        return TRUE;
    }
    return FALSE;
}

inline UINT8 widen(INT32 v)
{
    return (UINT8)((v < 0) ? 0 : (v > 255 ? 255 : v));
}

inline BOOL overlaps(const TouchPalmZone &z, UINT8 r0, UINT8 c0, UINT8 r1, UINT8 c1)
{
    return (z.live && r0 <= z.r1 && r1 >= z.r0 && c0 <= z.c1 && c1 >= z.c0) ? TRUE : FALSE;
}

/* A palm's blob (widened by the margin) joins the zone it overlaps, else takes a free
 * one, else the oldest. */
inline VOID palmZone(TouchTracker &tr, const TouchPoint &p, UINT64 now)
{
    const UINT8 r0 = widen((INT32)p.r0 - kTrackPalmZoneMargin);
    const UINT8 c0 = widen((INT32)p.c0 - kTrackPalmZoneMargin);
    const UINT8 r1 = widen((INT32)p.r1 + kTrackPalmZoneMargin);
    const UINT8 c1 = widen((INT32)p.c1 + kTrackPalmZoneMargin);
    TouchPalmZone *z = 0;
    for (UINT32 i = 0u; i < kTrackMaxPalmZones; ++i) {
        if (overlaps(tr.zones[i], r0, c0, r1, c1)) {
            z = &tr.zones[i];
            break;
        }
    }
    if (z != 0) {
        if (r0 < z->r0) {
            z->r0 = r0;
        }
        if (c0 < z->c0) {
            z->c0 = c0;
        }
        if (r1 > z->r1) {
            z->r1 = r1;
        }
        if (c1 > z->c1) {
            z->c1 = c1;
        }
        z->lastMs = now;
        return;
    }
    for (UINT32 i = 0u; i < kTrackMaxPalmZones; ++i) {
        TouchPalmZone &k = tr.zones[i];
        if (!k.live || z == 0 || (z->live && k.lastMs < z->lastMs)) {
            z = &k;
        }
    }
    if (z == 0) {
        return;
    }
    z->live = TRUE;
    z->r0 = r0;
    z->c0 = c0;
    z->r1 = r1;
    z->c1 = c1;
    z->lastMs = now;
}

inline BOOL inPalmZone(const TouchTracker &tr, const TouchPoint &p)
{
    for (UINT32 i = 0u; i < kTrackMaxPalmZones; ++i) {
        const TouchPalmZone &z = tr.zones[i];
        if (z.live && p.row >= z.r0 && p.row <= z.r1 && p.col >= z.c0 && p.col <= z.c1) {
            return TRUE;
        }
    }
    return FALSE;
}

inline UINT8 newId(TouchTracker &tr)
{
    for (;;) {
        const UINT8 id = tr.nextId;
        tr.nextId = (UINT8)((tr.nextId == 255u) ? 1u : (tr.nextId + 1u));
        BOOL used = FALSE;
        for (UINT32 i = 0u; i < kTrackMaxTracks; ++i) {
            if (tr.t[i].state != TouchTrackState::free && tr.t[i].id == id) {
                used = TRUE;
            }
        }
        if (!used) {
            return id;
        }
    }
}

inline VOID activate(TouchTracker &tr, UINT32 slot, UINT64 now)
{
    TouchTrack &k = tr.t[slot];
    k.state = TouchTrackState::active;
    k.downMs = now;
    ++tr.downs;
    note(tr, TouchTrackNoteKind::down, slot);
}

inline INT32 absolute(INT32 v)
{
    return (v < 0) ? -v : v;
}

} /* namespace tracker_detail */

/* One decoded frame: its points (TouchMatrixState::points, pointCount) at nowMs.
 * FALSE (and no state change) when nowMs is older than the last accepted frame. */
inline BOOL trackerUpdate(TouchTracker &tr, const TouchPoint *pts, UINT32 n, UINT64 nowMs)
{
    using namespace tracker_detail;
    if (nowMs < tr.lastMs) {
        return FALSE; /* backwards timestamp: reject cleanly, no underflow */
    }
    tr.lastMs = nowMs;
    tr.noteCount = 0u;
    ++tr.frames;
    if (n > kMatrixMaxPoints) {
        n = kMatrixMaxPoints;
    }
    BOOL palm[kMatrixMaxPoints];
    BOOL used[kMatrixMaxPoints];
    for (UINT32 j = 0u; j < n; ++j) {
        palm[j] = palmPoint(tr.cfg, pts[j]);
        used[j] = FALSE;
        if (palm[j]) {
            ++tr.palmPoints;
            palmZone(tr, pts[j], nowMs);
        }
    }
    for (UINT32 i = 0u; i < kTrackMaxPalmZones; ++i) {
        TouchPalmZone &z = tr.zones[i];
        if (z.live && (nowMs - z.lastMs) > (UINT64)tr.cfg.palmLingerMs) {
            z.live = FALSE;
        }
    }

    /* The pairs within the gate, nearest first. */
    TouchTrackerPair *pairs = tr.pairs;
    UINT32 np = 0u;
    for (UINT32 s = 0u; s < kTrackMaxTracks; ++s) {
        TouchTrack &k = tr.t[s];
        k.matched = FALSE;
        if (k.state == TouchTrackState::free) {
            continue;
        }
        const INT32 steps = (INT32)k.missed + 1;
        const INT64 px = (INT64)k.rawX + (INT64)k.vx * steps;
        const INT64 py = (INT64)k.rawY + (INT64)k.vy * steps;
        const INT64 gate = (INT64)tr.cfg.gatePx * steps;
        for (UINT32 j = 0u; j < n; ++j) {
            if (k.state == TouchTrackState::pending && !pts[j].strong) {
                continue;
            }
            const INT64 dx = (INT64)pts[j].x - px;
            const INT64 dy = (INT64)pts[j].y - py;
            const INT64 d2 = dx * dx + dy * dy;
            if (d2 > gate * gate) {
                continue;
            }
            UINT32 at = np++;
            while (at > 0u && pairs[at - 1u].d2 > d2) {
                pairs[at] = pairs[at - 1u];
                --at;
            }
            pairs[at].d2 = d2;
            pairs[at].slot = (UINT8)s;
            pairs[at].point = (UINT8)j;
        }
    }
    for (UINT32 q = 0u; q < np; ++q) {
        TouchTrack &k = tr.t[pairs[q].slot];
        const UINT32 j = pairs[q].point;
        if (k.matched || used[j]) {
            continue;
        }
        k.matched = TRUE;
        used[j] = TRUE;
        const TouchPoint &p = pts[j];
        const INT32 steps = (INT32)k.missed + 1;
        k.vx = (p.x - k.rawX) / steps;
        k.vy = (p.y - k.rawY) / steps;
        k.rawX = p.x;
        k.rawY = p.y;
        const INT32 dx = absolute(p.x - k.x);
        const INT32 dy = absolute(p.y - k.y);
        if (dx > tr.cfg.jitterPx || dy > tr.cfg.jitterPx) {
            const INT32 step = (dx > dy) ? dx : dy;
            const INT32 rate = step / steps;
            if (k.frames >= 2u && rate < tr.cfg.smoothFastPx) {
                const INT32 span = tr.cfg.smoothFastPx - tr.cfg.smoothSlowPx;
                const INT32 num = (rate <= tr.cfg.smoothSlowPx || span <= 0)
                                      ? 6
                                      : 6 + (10 * (rate - tr.cfg.smoothSlowPx)) / span;
                k.x = k.x + (INT32)(((INT64)(p.x - k.x) * num) / 16);
                k.y = k.y + (INT32)(((INT64)(p.y - k.y) * num) / 16);
            } else {
                k.x = p.x;
                k.y = p.y;
            }
        }
        k.peak = p.peak;
        if (p.peak > k.maxPeak) {
            k.maxPeak = p.peak;
        }
        k.area = p.area;
        if (p.area > k.maxArea) {
            k.maxArea = p.area;
        }
        k.blobPeaks = p.blobPeaks;
        k.missed = 0u;
        k.seenMs = nowMs;
        ++k.frames;
        if (palm[j] && !k.palm) {
            k.palm = TRUE;
            ++tr.palms;
            if (k.state == TouchTrackState::active) {
                note(tr, TouchTrackNoteKind::palm, pairs[q].slot);
            }
        }
        if (k.state == TouchTrackState::pending) {
            ++k.seen;
            if ((UINT32)k.seen >= tr.cfg.confirm) {
                activate(tr, pairs[q].slot, nowMs);
            }
        }
    }

    /* Contacts without a point: a pending one was noise; an active one coasts at its
     * place for hold - 1 frames, then ends. */
    for (UINT32 s = 0u; s < kTrackMaxTracks; ++s) {
        TouchTrack &k = tr.t[s];
        if (k.state == TouchTrackState::free || k.matched) {
            continue;
        }
        if (k.state == TouchTrackState::pending) {
            touchZeroMemory(&k, sizeof(k));
            continue;
        }
        ++k.missed;
        if ((UINT32)k.missed < tr.cfg.hold &&
            !(tr.cfg.liftMs != 0u && (nowMs - k.seenMs) >= (UINT64)tr.cfg.liftMs)) {
            continue;
        }
        ++tr.ups;
        note(tr, TouchTrackNoteKind::up, s);
        touchZeroMemory(&k, sizeof(k));
    }

    /* Points without a contact: a strong one starts one, a palm never (it only marks its
     * zone); inside a palm zone it is the palm's. */
    for (UINT32 j = 0u; j < n; ++j) {
        if (used[j] || !pts[j].strong || palm[j]) {
            continue;
        }
        UINT32 s = 0u;
        while (s < kTrackMaxTracks && tr.t[s].state != TouchTrackState::free) {
            ++s;
        }
        if (s == kTrackMaxTracks) {
            ++tr.noSlot;
            continue;
        }
        TouchTrack &k = tr.t[s];
        touchZeroMemory(&k, sizeof(k));
        k.state = TouchTrackState::pending;
        k.id = newId(tr);
        k.palm = inPalmZone(tr, pts[j]);
        if (k.palm) {
            ++tr.palms;
        }
        k.seen = 1u;
        k.x = pts[j].x;
        k.rawX = pts[j].x;
        k.y = pts[j].y;
        k.rawY = pts[j].y;
        k.peak = pts[j].peak;
        k.maxPeak = pts[j].peak;
        k.area = pts[j].area;
        k.maxArea = pts[j].area;
        k.blobPeaks = pts[j].blobPeaks;
        k.frames = 1u;
        k.seenMs = nowMs;
        k.matched = TRUE;
        if (tr.cfg.confirm <= 1u ||
            (tr.cfg.fastPeak > 0 && pts[j].peak >= tr.cfg.fastPeak)) {
            activate(tr, s, nowMs);
        }
    }
    return TRUE;
}

/* Frames lost (a transport error, a re-download): every contact ends at once. */
inline VOID trackerCancel(TouchTracker &tr)
{
    tr.noteCount = 0u;
    for (UINT32 s = 0u; s < kTrackMaxTracks; ++s) {
        TouchTrack &k = tr.t[s];
        if (k.state == TouchTrackState::active) {
            ++tr.ups;
            tracker_detail::note(tr, TouchTrackNoteKind::up, s);
        }
        touchZeroMemory(&k, sizeof(k));
    }
    for (UINT32 i = 0u; i < kTrackMaxPalmZones; ++i) {
        tr.zones[i].live = FALSE;
    }
}

} /* namespace piano_touch */

#endif /* PIANO_TOUCH_TRACKER_H */
