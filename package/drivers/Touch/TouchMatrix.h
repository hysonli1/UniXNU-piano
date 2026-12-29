/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchMatrix.h — portable 40 x 60 integer-only THP matrix decoder (piano 3200 x 2136).
 *
 * Steps (UPSTREAM: Project-SunUEFI PianoTouchMatrix.c, itself an integer port of the
 * piano Linux touch-view reader; TOUCH-002 connected-domain centroid):
 *   - lock onto the dominant non-pen data type over the first 16 frames (pen types
 *     6, 7, 9, 0x1d never lock);
 *   - reference = per-node median of the next 32 frames of that type, or the median of
 *     the >= 4 samples so far when the controller goes quiet first (matrixSettle);
 *   - each later frame: delta = raw - reference, then the per-column median and per-row
 *     median removed (line noise); while no node is near the threshold the reference
 *     follows the raw values by 1/8 (drift);
 *   - peaks: nodes >= lowLevel that no 3 x 3 neighbour beats (ties to the first in scan
 *     order); 8-connected blobs at blobLevel; two peaks two nodes apart without a dip
 *     between them (saddlePercent) merge into one contact;
 *   - a single-peak blob's position is the connected-domain + 4-neighbour fringe centroid
 *     (TOUCH-002: prevents the heavy-press flat-top ~47 px peak-node jitter of the old
 *     3 x 3 centroid); multi-peak blobs use the 3 x 3 widened centroid;
 *   - panel position: X along the 60 columns (3200 px), Y along the 40 rows (2136 px),
 *     linear over the matrix, then flipX / flipY (auto: BOE flipY=0, CSOT flipY=1);
 *   - the single contact: nearest to the last one while touching (within trackPx), else
 *     the strongest point at the threshold.
 *
 * ALL working buffers (samples, reference, delta, label, queue, blobs, candidates and
 * the sort/order scratch) live inside the caller-owned TouchMatrixState.  No heap, no
 * libc, no FP, no static constructors; every function frame stays far below 2 KiB.
 */
#pragma once
#ifndef PIANO_TOUCH_MATRIX_H
#define PIANO_TOUCH_MATRIX_H

#include "types.h"
#include "Nt36532Protocol.h"

namespace piano_touch {

constexpr UINT32 kMatrixMaxNodes     = 4096u;
constexpr UINT32 kMatrixRefFrames    = 32u;
constexpr UINT32 kMatrixProbeFrames  = 16u;
constexpr UINT32 kMatrixMaxPoints    = 16u;
constexpr UINT32 kMatrixMaxCandidates = 64u;
constexpr UINT32 kMatrixBlobPoints   = 4u;
constexpr UINT32 kMatrixQuietFrames  = 4u;   /* matrixSettle: fewest frames for type/ref */
constexpr UINT32 kMatrixMaxBlobs     = 254u; /* labels 1..254; 255 collects the overflow */
constexpr INT32 kMatrixPanelW        = (INT32)PIANO_BOARD_DISPLAY_WIDTH;  /* 3200 */
constexpr INT32 kMatrixPanelH        = (INT32)PIANO_BOARD_DISPLAY_HEIGHT; /* 2136 */

struct TouchMatrixConfig {
    INT32 threshold;
    INT32 trackPx;
    INT32 lowPercent;     /* points down to this share of threshold (continuing contacts) */
    INT32 blobPercent;    /* a blob: connected nodes at this share of the threshold */
    INT32 saddlePercent;  /* two peaks two nodes apart: one contact unless the dip is below */
    BOOL flipX;
    BOOL flipY;
};

inline TouchMatrixConfig touchMatrixDefaultConfig()
{
    TouchMatrixConfig c;
    c.threshold = 200;
    c.trackPx = 400;
    c.lowPercent = 60;
    c.blobPercent = 50;
    c.saddlePercent = 80;
    c.flipX = FALSE;
    c.flipY = FALSE;
    return c;
}

inline INT32 touchLowLevel(const TouchMatrixConfig &c)
{
    INT32 v = c.threshold * c.lowPercent / 100;
    if (v < 1) {
        v = 1;
    } else if (v > c.threshold) {
        v = c.threshold;
    }
    return v;
}

inline INT32 touchBlobLevel(const TouchMatrixConfig &c)
{
    INT32 v = c.threshold * c.blobPercent / 100;
    return (v < 1) ? 1 : v;
}

enum class TouchFeed : UINT8 {
    badChecksum = 0,
    skipped = 1,
    learning = 2,
    otherType = 3,
    decoded = 4,
};

/* One contact of the last decoded frame (TouchTracker.h's input). */
struct TouchPoint {
    INT32 x;          /* panel pixels, as the single contact's */
    INT32 y;
    INT32 peak;       /* the peak's delta */
    UINT16 row;       /* the peak's node */
    UINT16 col;
    UINT16 area;      /* nodes of its blob (0xffff at most) */
    UINT8 blobPeaks;  /* peaks in that blob (after the saddle merge) */
    BOOL strong;      /* peak >= threshold: may start a contact */
    UINT8 r0;
    UINT8 c0;
    UINT8 r1;
    UINT8 c1;
};

struct TouchBlob {
    UINT16 area;
    UINT8 peaks;
    UINT8 taken;
    UINT8 r0;
    UINT8 c0;
    UINT8 r1;
    UINT8 c1;
};

struct TouchMatrixCandidate {
    INT32 r;
    INT32 c;
    INT32 v;
    BOOL dropped;
};

struct TouchCentroidWindow {
    INT32 r0;
    INT32 r1;
    INT32 c0;
    INT32 c1;
};

/* Caller-owned state: zero-initialised .bss in the driver, static globals in the host
 * tests.  Never stack-allocate one of these. */
struct TouchMatrixState {
    TouchMatrixConfig cfg;
    INT32 refType;
    UINT32 probeCount;
    UINT32 probeTypes[256];
    UINT32 refCount;
    UINT32 rows;
    UINT32 cols;
    UINT32 nodes;
    BOOL haveReference;
    INT16 samples[kMatrixRefFrames][kMatrixMaxNodes];
    INT32 reference[kMatrixMaxNodes];
    INT32 delta[kMatrixMaxNodes];
    INT32 maxDelta;
    INT32 peaks;
    BOOL touching;
    INT32 x;
    INT32 y;
    UINT32 frames;
    UINT32 badChecksum;
    UINT32 skipped;
    UINT32 otherType;
    UINT16 lastFrameNo;
    TouchPoint points[kMatrixMaxPoints];
    UINT32 pointCount;
    UINT32 blobCount;
    UINT32 blobNodes;
    UINT32 merged;
    TouchBlob blobs[kMatrixMaxBlobs + 2u];
    UINT8 label[kMatrixMaxNodes];
    UINT16 queue[kMatrixMaxNodes];
    TouchMatrixCandidate cand[kMatrixMaxCandidates];
    /* scratch (kept here so no function frame carries a large array) */
    INT32 line[256];
    UINT8 order[kMatrixMaxCandidates];
};

inline VOID touchSort(INT32 *v, UINT32 n)
{
    for (UINT32 i = 1u; i < n; ++i) {
        const INT32 x = v[i];
        UINT32 j = i;
        while (j > 0u && v[j - 1u] > x) {
            v[j] = v[j - 1u];
            --j;
        }
        v[j] = x;
    }
}

inline VOID matrixLockType(TouchMatrixState &m)
{
    for (UINT32 n = 0u; n < 256u; ++n) {
        if (m.refType < 0 || m.probeTypes[n] > m.probeTypes[(UINT32)m.refType]) {
            m.refType = (INT32)n;
        }
    }
}

inline VOID matrixFormReference(TouchMatrixState &m)
{
    for (UINT32 n = 0u; n < m.nodes; ++n) {
        for (UINT32 k = 0u; k < m.refCount; ++k) {
            m.line[k] = m.samples[k][n];
        }
        touchSort(m.line, m.refCount);
        m.reference[n] = m.line[m.refCount / 2u];
    }
    m.haveReference = TRUE;
}

inline VOID matrixReset(TouchMatrixState &m, const TouchMatrixConfig &cfg)
{
    touchZeroMemory(&m, sizeof(m));
    m.cfg = cfg;
    m.refType = -1;
}

inline BOOL inBlobOrFringe(const UINT8 *label, INT32 rows, INT32 cols, UINT8 id, INT32 rr, INT32 cc)
{
    /* Foreign-label guard: a node labelled with another blob is NOT part of this fringe. */
    const UINT8 cur = label[rr * cols + cc];
    if (cur != 0u) {
        return (cur == id) ? TRUE : FALSE;
    }
    if (rr > 0 && label[(rr - 1) * cols + cc] == id) {
        return TRUE;
    }
    if (rr + 1 < rows && label[(rr + 1) * cols + cc] == id) {
        return TRUE;
    }
    if (cc > 0 && label[rr * cols + cc - 1] == id) {
        return TRUE;
    }
    if (cc + 1 < cols && label[rr * cols + cc + 1] == id) {
        return TRUE;
    }
    return FALSE;
}

/* The centroid window around a peak at (r, c): its 3 x 3 nodes, widened on each axis by
 * one node toward the strictly stronger neighbour when the node beyond is at most half
 * of that neighbour (this contact's own tail, not the flank of another one beside it). */
inline TouchCentroidWindow touchCentroidWindow(const INT32 *delta, INT32 rows, INT32 cols,
                                               INT32 r, INT32 c)
{
    TouchCentroidWindow w;
    w.r0 = r - 1;
    w.r1 = r + 1;
    w.c0 = c - 1;
    w.c1 = c + 1;
    if (c > 0 && c + 1 < cols) {
        const INT32 left = delta[r * cols + (c - 1)];
        const INT32 right = delta[r * cols + (c + 1)];
        if (right > left && c + 2 < cols &&
            2 * (INT64)delta[r * cols + (c + 2)] <= (INT64)right) {
            w.c1 = c + 2;
        } else if (left > right && c >= 2 &&
                   2 * (INT64)delta[r * cols + (c - 2)] <= (INT64)left) {
            w.c0 = c - 2;
        }
    }
    if (r > 0 && r + 1 < rows) {
        const INT32 up = delta[(r - 1) * cols + c];
        const INT32 down = delta[(r + 1) * cols + c];
        if (down > up && r + 2 < rows &&
            2 * (INT64)delta[(r + 2) * cols + c] <= (INT64)down) {
            w.r1 = r + 2;
        } else if (up > down && r >= 2 &&
                   2 * (INT64)delta[(r - 2) * cols + c] <= (INT64)up) {
            w.r0 = r - 2;
        }
    }
    if (w.r0 < 0) {
        w.r0 = 0;
    }
    if (w.c0 < 0) {
        w.c0 = 0;
    }
    if (w.r1 >= rows) {
        w.r1 = rows - 1;
    }
    if (w.c1 >= cols) {
        w.c1 = cols - 1;
    }
    return w;
}

inline INT32 touchClampTo(INT64 v, INT32 size)
{
    return (INT32)(v < 0 ? 0 : (v >= (INT64)size ? (INT64)(size - 1) : v));
}

/* 1/1024-node position -> panel pixels, then the configured orientation. */
inline VOID matrixToPanel(const TouchMatrixState &m, INT64 px, INT64 py, INT32 *x, INT32 *y)
{
    INT64 u = px * (INT64)kMatrixPanelW / ((INT64)m.cols * 1024);
    INT64 v = py * (INT64)kMatrixPanelH / ((INT64)m.rows * 1024);
    if (m.cfg.flipX) {
        u = (INT64)kMatrixPanelW - u;
    }
    if (m.cfg.flipY) {
        v = (INT64)kMatrixPanelH - v;
    }
    *x = touchClampTo(u, kMatrixPanelW);
    *y = touchClampTo(v, kMatrixPanelH);
}

/* p: the THP packet (frame + kTouchTransportBytes), len its bytes.  decoded: touching /
 * x / y / points are this frame's. */
inline TouchFeed matrixFeed(TouchMatrixState &m, const UINT8 *p, UINT32 len)
{
    if (len < 64u) {
        ++m.skipped;
        return TouchFeed::skipped;
    }
    if (ntPacketChecksum(p, len) <= 0) {
        ++m.badChecksum;
        return TouchFeed::badChecksum;
    }
    const UINT32 coveredEnd = 20u + le32(p + 8u) * 4u; /* bounded by len in ntPacketChecksum */
    if (coveredEnd < 64u) {
        ++m.skipped;
        return TouchFeed::skipped;
    }
    const UINT32 type = p[56];
    const UINT32 cols = p[48];
    const UINT32 rows = p[49];
    const UINT32 nodes = rows * cols;
    if (nodes == 0u || nodes > kMatrixMaxNodes || 64u + nodes * 2u > coveredEnd ||
        rows > 256u || cols > 256u) {
        ++m.skipped;
        return TouchFeed::skipped;
    }
    m.lastFrameNo = le16(p + 28u);
    if (m.refType < 0) {
        if (type == 6u || type == 7u || type == 9u || type == 0x1Du) {
            return TouchFeed::learning;
        }
        ++m.probeTypes[type];
        if (++m.probeCount < kMatrixProbeFrames) {
            return TouchFeed::learning;
        }
        matrixLockType(m);
        return TouchFeed::learning;
    }
    if ((INT32)type != m.refType) {
        ++m.otherType;
        return TouchFeed::otherType;
    }
    if (!m.haveReference) {
        if (m.refCount == 0u) {
            m.rows = rows;
            m.cols = cols;
            m.nodes = nodes;
        }
        if (rows != m.rows || cols != m.cols) {
            ++m.skipped;
            return TouchFeed::skipped;
        }
        for (UINT32 n = 0u; n < nodes; ++n) {
            m.samples[m.refCount][n] = (INT16)le16(p + 64u + n * 2u);
        }
        if (++m.refCount >= kMatrixRefFrames) {
            matrixFormReference(m);
        }
        return TouchFeed::learning;
    }
    if (rows != m.rows || cols != m.cols) {
        ++m.skipped;
        return TouchFeed::skipped;
    }
    for (UINT32 n = 0u; n < nodes; ++n) {
        m.delta[n] = (INT32)(INT16)le16(p + 64u + n * 2u) - m.reference[n];
    }
    /* Per-column median, then per-row median: line noise. */
    for (UINT32 c = 0u; c < cols; ++c) {
        for (UINT32 r = 0u; r < rows; ++r) {
            m.line[r] = m.delta[r * cols + c];
        }
        touchSort(m.line, rows);
        const INT32 common = m.line[rows / 2u];
        for (UINT32 r = 0u; r < rows; ++r) {
            m.delta[r * cols + c] -= common;
        }
    }
    for (UINT32 r = 0u; r < rows; ++r) {
        for (UINT32 c = 0u; c < cols; ++c) {
            m.line[c] = m.delta[r * cols + c];
        }
        touchSort(m.line, cols);
        const INT32 common = m.line[cols / 2u];
        for (UINT32 c = 0u; c < cols; ++c) {
            m.delta[r * cols + c] -= common;
        }
    }
    m.maxDelta = 0;
    for (UINT32 n = 0u; n < nodes; ++n) {
        if (m.delta[n] > m.maxDelta) {
            m.maxDelta = m.delta[n];
        }
    }
    if (m.maxDelta < m.cfg.threshold / 2) {
        for (UINT32 n = 0u; n < nodes; ++n) {
            const INT16 raw = (INT16)le16(p + 64u + n * 2u);
            m.reference[n] += ((INT32)raw - m.reference[n]) / 8;
        }
    }

    const INT32 R = (INT32)rows;
    const INT32 C = (INT32)cols;
    const INT32 low = touchLowLevel(m.cfg);
    const INT32 level = touchBlobLevel(m.cfg);

    /* Blobs: the 8-connected nodes at blobLevel, labelled in scan order (BFS in m.queue). */
    m.blobCount = 0u;
    m.blobNodes = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].area = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].peaks = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].taken = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].r0 = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].c0 = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].r1 = 0u;
    m.blobs[kMatrixMaxBlobs + 1u].c1 = 0u;
    for (UINT32 n = 0u; n < nodes; ++n) {
        m.label[n] = 0u;
    }
    for (UINT32 n = 0u; n < nodes; ++n) {
        if (m.label[n] != 0u || m.delta[n] < level) {
            continue;
        }
        const UINT8 id = (m.blobCount < kMatrixMaxBlobs) ? (UINT8)(++m.blobCount)
                                                         : (UINT8)(kMatrixMaxBlobs + 1u);
        TouchBlob &b = m.blobs[id];
        if (id <= kMatrixMaxBlobs || b.area == 0u) {
            b.area = 0u;
            b.peaks = 0u;
            b.taken = 0u;
            b.r0 = (UINT8)(n / cols);
            b.c0 = (UINT8)(n % cols);
            b.r1 = (UINT8)(n / cols);
            b.c1 = (UINT8)(n % cols);
        }
        UINT32 head = 0u;
        UINT32 tail = 0u;
        m.label[n] = id;
        m.queue[tail++] = (UINT16)n;
        while (head < tail) {
            const UINT32 node = m.queue[head++];
            const INT32 r = (INT32)(node / cols);
            const INT32 c = (INT32)(node % cols);
            if (b.area < 0xFFFFu) {
                ++b.area;
            }
            ++m.blobNodes;
            if (r < (INT32)b.r0) {
                b.r0 = (UINT8)r;
            }
            if (r > (INT32)b.r1) {
                b.r1 = (UINT8)r;
            }
            if (c < (INT32)b.c0) {
                b.c0 = (UINT8)c;
            }
            if (c > (INT32)b.c1) {
                b.c1 = (UINT8)c;
            }
            for (INT32 dr = -1; dr <= 1; ++dr) {
                for (INT32 dc = -1; dc <= 1; ++dc) {
                    const INT32 rr = r + dr;
                    const INT32 cc = c + dc;
                    if (rr < 0 || cc < 0 || rr >= R || cc >= C) {
                        continue;
                    }
                    const UINT32 at = (UINT32)(rr * C + cc);
                    if (m.label[at] != 0u || m.delta[at] < level) {
                        continue;
                    }
                    m.label[at] = id;
                    m.queue[tail++] = (UINT16)at;
                }
            }
        }
    }

    /* Peaks: nodes at the low level that no 3 x 3 neighbour beats (ties to the first in
     * scan order). */
    TouchMatrixCandidate *cand = m.cand;
    UINT32 nc = 0u;
    for (INT32 r = 0; r < R; ++r) {
        for (INT32 c = 0; c < C; ++c) {
            const INT32 v = m.delta[r * C + c];
            if (v < low) {
                continue;
            }
            BOOL peak = TRUE;
            for (INT32 dr = -1; dr <= 1 && peak; ++dr) {
                for (INT32 dc = -1; dc <= 1; ++dc) {
                    const INT32 rr = r + dr;
                    const INT32 cc = c + dc;
                    if ((dr == 0 && dc == 0) || rr < 0 || cc < 0 || rr >= R || cc >= C) {
                        continue;
                    }
                    const INT32 w = m.delta[rr * C + cc];
                    if (w > v || (w == v && (dr < 0 || (dr == 0 && dc < 0)))) {
                        peak = FALSE;
                        break;
                    }
                }
            }
            if (peak && nc < kMatrixMaxCandidates) {
                cand[nc].r = r;
                cand[nc].c = c;
                cand[nc].v = v;
                cand[nc].dropped = FALSE;
                ++nc;
            }
        }
    }

    /* Two peaks two nodes apart without a dip between them are one contact (the weaker
     * goes; m.merged counts them). */
    for (UINT32 i = 0u; i < nc; ++i) {
        for (UINT32 j = i + 1u; j < nc && !cand[i].dropped; ++j) {
            if (cand[j].dropped) {
                continue;
            }
            const INT32 dr = cand[j].r - cand[i].r;
            const INT32 dc = cand[j].c - cand[i].c;
            const INT32 ar = (dr < 0) ? -dr : dr;
            const INT32 ac = (dc < 0) ? -dc : dc;
            if ((ar > ac ? ar : ac) != 2) {
                continue;
            }
            /* The nodes between them: the middle row (two rows apart) or both rows (one
             * apart), the same for the columns. */
            const INT32 rA = (ar == 2) ? (cand[i].r + dr / 2) : cand[i].r;
            const INT32 rB = (ar == 2) ? rA : cand[j].r;
            const INT32 cA = (ac == 2) ? (cand[i].c + dc / 2) : cand[i].c;
            const INT32 cB = (ac == 2) ? cA : cand[j].c;
            const INT32 rs[2] = { rA, rB };
            const INT32 cs[2] = { cA, cB };
            INT32 between = -2147483647 - 1;
            for (UINT32 a = 0u; a < 2u; ++a) {
                for (UINT32 b2 = 0u; b2 < 2u; ++b2) {
                    const INT32 r = rs[a];
                    const INT32 c = cs[b2];
                    if (!(r == cand[i].r && c == cand[i].c) &&
                        !(r == cand[j].r && c == cand[j].c) &&
                        m.delta[r * C + c] > between) {
                        between = m.delta[r * C + c];
                    }
                }
            }
            const INT32 weaker = (cand[i].v < cand[j].v) ? cand[i].v : cand[j].v;
            if ((INT64)between * 100 < (INT64)m.cfg.saddlePercent * weaker) {
                continue;
            }
            if (cand[j].v > cand[i].v) {
                cand[i].dropped = TRUE;
            } else {
                cand[j].dropped = TRUE;
            }
            ++m.merged;
        }
    }
    for (UINT32 i = 0u; i < nc; ++i) {
        const UINT8 id = m.label[cand[i].r * C + cand[i].c];
        if (!cand[i].dropped && id != 0u && m.blobs[id].peaks < 0xFFu) {
            ++m.blobs[id].peaks;
        }
    }

    /* The strongest first (stable insertion sort of indices), at most kMatrixBlobPoints
     * per blob. */
    UINT32 no = 0u;
    for (UINT32 i = 0u; i < nc; ++i) {
        if (cand[i].dropped) {
            continue;
        }
        UINT32 k = no++;
        while (k > 0u && cand[m.order[k - 1u]].v < cand[i].v) {
            m.order[k] = m.order[k - 1u];
            --k;
        }
        m.order[k] = (UINT8)i;
    }

    UINT32 count = 0u;
    UINT32 strong = 0u;
    for (UINT32 k = 0u; k < no && count < kMatrixMaxPoints; ++k) {
        const TouchMatrixCandidate &cd = cand[m.order[k]];
        const INT32 r = cd.r;
        const INT32 c = cd.c;
        const INT32 v = cd.v;
        const UINT8 id = m.label[r * C + c];
        if (id != 0u && (UINT32)m.blobs[id].taken >= kMatrixBlobPoints) {
            continue;
        }
        const BOOL wholeBlob =
            (id != 0u && id <= kMatrixMaxBlobs && (UINT32)m.blobs[id].peaks == 1u) ? TRUE : FALSE;
        INT64 sw = 0;
        INT64 sx = 0;
        INT64 sy = 0;
        if (wholeBlob) {
            /* TOUCH-002: connected-domain + 4-neighbour fringe centroid. */
            const TouchBlob &blob = m.blobs[id];
            const INT32 r0 = (blob.r0 > 0u) ? (INT32)blob.r0 - 1 : 0;
            const INT32 r1 = ((INT32)blob.r1 + 1 < R) ? (INT32)blob.r1 + 1 : R - 1;
            const INT32 c0 = (blob.c0 > 0u) ? (INT32)blob.c0 - 1 : 0;
            const INT32 c1 = ((INT32)blob.c1 + 1 < C) ? (INT32)blob.c1 + 1 : C - 1;
            for (INT32 rr = r0; rr <= r1; ++rr) {
                for (INT32 cc = c0; cc <= c1; ++cc) {
                    if (!inBlobOrFringe(m.label, R, C, id, rr, cc)) {
                        continue;
                    }
                    const INT32 w = m.delta[rr * C + cc];
                    if (w <= 0) {
                        continue;
                    }
                    sw += w;
                    sx += (INT64)w * (cc * 1024 + 512);
                    sy += (INT64)w * (rr * 1024 + 512);
                }
            }
        } else {
            const TouchCentroidWindow win = touchCentroidWindow(m.delta, R, C, r, c);
            for (INT32 rr = win.r0; rr <= win.r1; ++rr) {
                for (INT32 cc = win.c0; cc <= win.c1; ++cc) {
                    const INT32 w = m.delta[rr * C + cc];
                    if (w <= 0) {
                        continue;
                    }
                    sw += w;
                    sx += (INT64)w * (cc * 1024 + 512);
                    sy += (INT64)w * (rr * 1024 + 512);
                }
            }
        }
        if (sw <= 0) {
            continue;
        }
        if (id != 0u) {
            ++m.blobs[id].taken;
        }
        const INT64 px = sx / sw;
        const INT64 py = sy / sw;
        TouchPoint &mp = m.points[count];
        matrixToPanel(m, px, py, &mp.x, &mp.y);
        mp.peak = v;
        mp.row = (UINT16)r;
        mp.col = (UINT16)c;
        mp.strong = (v >= m.cfg.threshold) ? TRUE : FALSE;
        TouchBlob b;
        if (id != 0u) {
            b = m.blobs[id];
        } else {
            b.area = 1u;
            b.peaks = 1u;
            b.taken = 0u;
            b.r0 = (UINT8)r;
            b.c0 = (UINT8)c;
            b.r1 = (UINT8)r;
            b.c1 = (UINT8)c;
        }
        mp.area = b.area;
        mp.blobPeaks = b.peaks;
        mp.r0 = b.r0;
        mp.c0 = b.c0;
        mp.r1 = b.r1;
        mp.c1 = b.c1;
        ++count;
        if (mp.strong) {
            ++strong;
        }
    }
    m.pointCount = count;
    ++m.frames;
    m.peaks = (INT32)strong;

    /* The single contact: of the points at the threshold, the nearest to the last one
     * while touching, else the strongest. */
    if (strong == 0u) {
        m.touching = FALSE;
        return TouchFeed::decoded;
    }
    INT32 bestX = 0;
    INT32 bestY = 0;
    INT32 bestPeak = -1;
    BOOL found = FALSE;
    INT64 bestD = (INT64)m.cfg.trackPx * (INT64)m.cfg.trackPx;
    for (UINT32 i = 0u; i < count; ++i) {
        if (!m.points[i].strong) {
            continue;
        }
        const INT32 x = m.points[i].x;
        const INT32 y = m.points[i].y;
        if (m.touching) {
            const INT64 dx = (INT64)x - (INT64)m.x;
            const INT64 dy = (INT64)y - (INT64)m.y;
            const INT64 d = dx * dx + dy * dy;
            if (d < bestD) {
                bestD = d;
                bestX = x;
                bestY = y;
                found = TRUE;
            }
        } else if (m.points[i].peak > bestPeak) {
            bestPeak = m.points[i].peak;
            bestX = x;
            bestY = y;
            found = TRUE;
        }
    }
    if (!found) {
        for (UINT32 i = 0u; i < count; ++i) {
            if (m.points[i].strong && m.points[i].peak > bestPeak) {
                bestPeak = m.points[i].peak;
                bestX = m.points[i].x;
                bestY = m.points[i].y;
                found = TRUE;
            }
        }
    }
    m.touching = found;
    m.x = bestX;
    m.y = bestY;
    return TouchFeed::decoded;
}

/* Quiet settle: when the controller has gone quiet before the 16 probe and 32
 * reference frames came, lock the most frequent type of at least minFrames probed so
 * far and form the reference from the at least minFrames samples so far.  True once
 * there is a reference. */
inline BOOL matrixSettle(TouchMatrixState &m, UINT32 minFrames = kMatrixQuietFrames)
{
    if (m.haveReference) {
        return TRUE;
    }
    if (minFrames < 1u) {
        minFrames = 1u;
    }
    if (m.refType < 0) {
        if (m.probeCount >= minFrames) {
            matrixLockType(m);
        }
        return FALSE; /* the samples come with the next frames */
    }
    if (m.refCount < minFrames) {
        return FALSE;
    }
    matrixFormReference(m);
    return TRUE;
}

} /* namespace piano_touch */

#endif /* PIANO_TOUCH_MATRIX_H */
