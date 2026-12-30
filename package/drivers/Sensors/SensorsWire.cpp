/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsWire.cpp — integer-only Protobuf/QMI/SNS and FastRPC read-only file codecs. */
#include "SensorsWire.h"

namespace {

inline UINT32 le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

inline UINT64 le64(const UINT8 *p)
{
    return (UINT64)le32(p) | ((UINT64)le32(p + 4) << 32);
}

inline VOID put32le(UINT8 *p, UINT32 value)
{
    p[0] = (UINT8)value;
    p[1] = (UINT8)(value >> 8);
    p[2] = (UINT8)(value >> 16);
    p[3] = (UINT8)(value >> 24);
}

inline VOID put64le(UINT8 *p, UINT64 value)
{
    put32le(p, (UINT32)value);
    put32le(p + 4, (UINT32)(value >> 32));
}

BOOL bytesEqual(const CHAR8 *a, const CHAR8 *b, UINT32 n)
{
    for (UINT32 i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return (BOOL)0;
        }
    }
    return (BOOL)1;
}

BOOL cstrEqual(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? (BOOL)1 : (BOOL)0;
}

/* ---- text copy for event strings ------------------------------------------------ */
VOID copyText(CHAR8 *to, UINT32 size, const UINT8 *from, UINT32 n)
{
    UINT32 i = 0u;
    if (size == 0u) {
        return;
    }
    for (; i < n && i + 1u < size; ++i) {
        const UINT8 c = from[i];
        to[i] = (c >= 32u && c < 127u) ? (CHAR8)c : (CHAR8)'.';
    }
    to[i] = '\0';
}

} /* namespace */

/* =====================================================================================
 * Protobuf encoder / decoder
 * ===================================================================================== */

extern "C" {

VOID snsPbOutInit(SnsPbOut *out, UINT8 *buf, UINT32 cap)
{
    if (out == 0) {
        return;
    }
    out->buf = buf;
    out->cap = (buf != 0) ? cap : 0u;
    out->len = 0u;
    out->overflow = (BOOL)0;
}

static VOID pbByte(SnsPbOut *out, UINT8 value)
{
    if (out->overflow != (BOOL)0 || out->len >= out->cap || out->buf == 0) {
        out->overflow = (BOOL)1;
        return;
    }
    out->buf[out->len++] = value;
}

static UINT32 pbVarintSize(UINT64 value)
{
    UINT32 n = 1u;
    while (value >= 0x80ull) {
        value >>= 7;
        ++n;
    }
    return n;
}

VOID snsPbVarint(SnsPbOut *out, UINT64 value)
{
    if (out == 0) {
        return;
    }
    while (value >= 0x80ull) {
        pbByte(out, (UINT8)((value & 0x7full) | 0x80ull));
        value >>= 7;
    }
    pbByte(out, (UINT8)value);
}

VOID snsPbTag(SnsPbOut *out, UINT32 field, UINT32 wire)
{
    if (out == 0) {
        return;
    }
    snsPbVarint(out, ((UINT64)field << 3) | ((UINT64)wire & 7u));
}

VOID snsPbPutVarint(SnsPbOut *out, UINT32 field, UINT64 value)
{
    if (out == 0) {
        return;
    }
    snsPbTag(out, field, SNS_PB_VARINT);
    snsPbVarint(out, value);
}

VOID snsPbPutInt(SnsPbOut *out, UINT32 field, INT64 value)
{
    if (out == 0) {
        return;
    }
    snsPbTag(out, field, SNS_PB_VARINT);
    snsPbVarint(out, (UINT64)value);
}

VOID snsPbPutFixed32(SnsPbOut *out, UINT32 field, UINT32 value)
{
    if (out == 0) {
        return;
    }
    snsPbTag(out, field, SNS_PB_FIXED32);
    for (UINT32 i = 0u; i < 4u; ++i) {
        pbByte(out, (UINT8)(value >> (8u * i)));
    }
}

VOID snsPbPutFixed64(SnsPbOut *out, UINT32 field, UINT64 value)
{
    if (out == 0) {
        return;
    }
    snsPbTag(out, field, SNS_PB_FIXED64);
    for (UINT32 i = 0u; i < 8u; ++i) {
        pbByte(out, (UINT8)(value >> (8u * i)));
    }
}

VOID snsPbPutBytes(SnsPbOut *out, UINT32 field, const VOID *data, UINT32 length)
{
    const UINT8 *bytes = (const UINT8 *)data;
    if (out == 0) {
        return;
    }
    snsPbTag(out, field, SNS_PB_LEN);
    snsPbVarint(out, (UINT64)length);
    if (length != 0u && bytes == 0) {
        out->overflow = (BOOL)1;
        return;
    }
    for (UINT32 i = 0u; i < length; ++i) {
        pbByte(out, bytes[i]);
    }
}

VOID snsPbPutString(SnsPbOut *out, UINT32 field, const CHAR8 *text)
{
    UINT32 n = 0u;
    if (out == 0) {
        return;
    }
    if (text != 0) {
        while (text[n] != '\0' && n < 0xFFFFu) {
            ++n;
        }
    }
    snsPbPutBytes(out, field, text, n);
}

UINT32 snsPbOpen(SnsPbOut *out, UINT32 field)
{
    UINT32 mark;
    if (out == 0) {
        return 0xFFFFFFFFu;
    }
    snsPbTag(out, field, SNS_PB_LEN);
    mark = out->len;
    pbByte(out, 0u);
    return (out->overflow != (BOOL)0) ? 0xFFFFFFFFu : mark;
}

VOID snsPbClose(SnsPbOut *out, UINT32 mark)
{
    UINT32 length;
    UINT32 need;
    UINT32 extra;
    if (out == 0 || out->overflow != (BOOL)0 || mark == 0xFFFFFFFFu ||
        mark >= out->len || out->buf == 0) {
        if (out != 0) {
            out->overflow = (BOOL)1;
        }
        return;
    }
    length = out->len - mark - 1u;
    need = pbVarintSize((UINT64)length);
    extra = need - 1u;
    if (extra != 0u) {
        if (out->len + extra > out->cap) {
            out->overflow = (BOOL)1;
            return;
        }
        for (UINT32 i = out->len; i > mark + 1u; --i) {
            out->buf[i - 1u + extra] = out->buf[i - 1u];
        }
        out->len += extra;
    }
    {
        UINT64 value = (UINT64)length;
        for (UINT32 i = 0u; i < need; ++i) {
            const UINT8 more = (i + 1u < need) ? 0x80u : 0u;
            out->buf[mark + i] = (UINT8)((value & 0x7full) | more);
            value >>= 7;
        }
    }
}

UINT32 snsPbDone(const SnsPbOut *out)
{
    if (out == 0 || out->overflow != (BOOL)0) {
        return 0u;
    }
    return out->len;
}

VOID snsPbInInit(SnsPbIn *in, const UINT8 *data, UINT32 length)
{
    static const UINT8 empty = 0u;
    if (in == 0) {
        return;
    }
    in->p = (data != 0) ? data : &empty;
    in->end = in->p + ((data != 0) ? length : 0u);
    in->error = (data == 0 && length != 0u) ? (BOOL)1 : (BOOL)0;
}

static INT32 pbFail(SnsPbIn *in)
{
    in->error = (BOOL)1;
    return -1;
}

static INT32 pbReadVarint(SnsPbIn *in, UINT64 *value)
{
    UINT64 v = 0u;
    for (UINT32 shift = 0u; shift < 70u; shift += 7u) {
        UINT8 b;
        if (in->p >= in->end) {
            return pbFail(in);
        }
        b = *in->p++;
        if (shift == 63u && b > 1u) {
            return pbFail(in);
        }
        v |= ((UINT64)(b & 0x7fu)) << shift;
        if ((b & 0x80u) == 0u) {
            *value = v;
            return 0;
        }
    }
    return pbFail(in);
}

INT32 snsPbNext(SnsPbIn *in, UINT32 *field, UINT32 *wire)
{
    UINT64 tag = 0u;
    if (in == 0 || field == 0 || wire == 0) {
        return -1;
    }
    if (in->error != (BOOL)0) {
        return -1;
    }
    if (in->p >= in->end) {
        return 0;
    }
    if (pbReadVarint(in, &tag) != 0) {
        return -1;
    }
    if ((tag >> 3) == 0u || (tag >> 3) > 0x1FFFFFFFull) {
        return pbFail(in);
    }
    *field = (UINT32)(tag >> 3);
    *wire = (UINT32)(tag & 7u);
    return 1;
}

INT32 snsPbVarintValue(SnsPbIn *in, UINT32 wire, UINT64 *value)
{
    if (in == 0 || value == 0 || in->error != (BOOL)0 || wire != SNS_PB_VARINT) {
        if (in != 0) {
            in->error = (BOOL)1;
        }
        return -1;
    }
    return pbReadVarint(in, value);
}

INT32 snsPbFixed32Value(SnsPbIn *in, UINT32 wire, UINT32 *value)
{
    if (in == 0 || value == 0 || in->error != (BOOL)0 || wire != SNS_PB_FIXED32 ||
        (in->end - in->p) < 4) {
        if (in != 0) {
            in->error = (BOOL)1;
        }
        return -1;
    }
    *value = le32(in->p);
    in->p += 4;
    return 0;
}

INT32 snsPbFixed64Value(SnsPbIn *in, UINT32 wire, UINT64 *value)
{
    if (in == 0 || value == 0 || in->error != (BOOL)0 || wire != SNS_PB_FIXED64 ||
        (in->end - in->p) < 8) {
        if (in != 0) {
            in->error = (BOOL)1;
        }
        return -1;
    }
    *value = le64(in->p);
    in->p += 8;
    return 0;
}

INT32 snsPbBytesValue(SnsPbIn *in, UINT32 wire, const UINT8 **data, UINT32 *length)
{
    UINT64 n = 0u;
    if (in == 0 || data == 0 || length == 0 || in->error != (BOOL)0 ||
        wire != SNS_PB_LEN) {
        if (in != 0) {
            in->error = (BOOL)1;
        }
        return -1;
    }
    if (pbReadVarint(in, &n) != 0) {
        return -1;
    }
    if (n > (UINT64)(in->end - in->p) || n > 0xFFFFFFFFull) {
        return pbFail(in);
    }
    *data = in->p;
    *length = (UINT32)n;
    in->p += (UINT32)n;
    return 0;
}

INT32 snsPbSkip(SnsPbIn *in, UINT32 wire)
{
    UINT64 v = 0u;
    const UINT8 *data = 0;
    UINT32 n = 0u;
    if (in == 0 || in->error != (BOOL)0) {
        return -1;
    }
    switch (wire) {
    case SNS_PB_VARINT:
        return pbReadVarint(in, &v);
    case SNS_PB_FIXED64:
        if ((in->end - in->p) < 8) {
            return pbFail(in);
        }
        in->p += 8;
        return 0;
    case SNS_PB_FIXED32:
        if ((in->end - in->p) < 4) {
            return pbFail(in);
        }
        in->p += 4;
        return 0;
    case SNS_PB_LEN:
        return snsPbBytesValue(in, wire, &data, &n);
    default:
        return pbFail(in); /* groups (3, 4) and reserved wire types are refused */
    }
}

INT32 snsPbFixed32Values(SnsPbIn *in, UINT32 wire, UINT32 *out, UINT32 max,
                         UINT32 *count, UINT32 *more)
{
    UINT32 value = 0u;
    if (in == 0 || out == 0 || count == 0 || in->error != (BOOL)0) {
        return -1;
    }
    if (wire == SNS_PB_FIXED32) {
        if (snsPbFixed32Value(in, wire, &value) != 0) {
            return -1;
        }
        if (*count < max) {
            out[(*count)++] = value;
        } else if (more != 0) {
            ++(*more);
        }
        return 0;
    }
    {
        const UINT8 *data = 0;
        UINT32 n = 0u;
        if (wire != SNS_PB_LEN || snsPbBytesValue(in, wire, &data, &n) != 0 ||
            (n % 4u) != 0u) {
            if (in->error == (BOOL)0) {
                in->error = (BOOL)1;
            }
            return -1;
        }
        for (UINT32 i = 0u; i < n; i += 4u) {
            value = le32(data + i);
            if (*count < max) {
                out[(*count)++] = value;
            } else if (more != 0) {
                ++(*more);
            }
        }
    }
    return 0;
}

INT32 snsPbVarintValues(SnsPbIn *in, UINT32 wire, INT64 *out, UINT32 max,
                        UINT32 *count, UINT32 *more)
{
    UINT64 value = 0u;
    if (in == 0 || out == 0 || count == 0 || in->error != (BOOL)0) {
        return -1;
    }
    if (wire == SNS_PB_VARINT) {
        if (pbReadVarint(in, &value) != 0) {
            return -1;
        }
        if (*count < max) {
            out[(*count)++] = (INT64)value;
        } else if (more != 0) {
            ++(*more);
        }
        return 0;
    }
    {
        const UINT8 *data = 0;
        UINT32 n = 0u;
        SnsPbIn packed;
        if (wire != SNS_PB_LEN || snsPbBytesValue(in, wire, &data, &n) != 0) {
            return -1;
        }
        snsPbInInit(&packed, data, n);
        while (packed.p < packed.end) {
            if (pbReadVarint(&packed, &value) != 0) {
                in->error = (BOOL)1;
                return -1;
            }
            if (*count < max) {
                out[(*count)++] = (INT64)value;
            } else if (more != 0) {
                ++(*more);
            }
        }
    }
    return 0;
}

/* =====================================================================================
 * QMI Service 400 / SNS messages
 * ===================================================================================== */

const SnsSuid kSnsSuidLookup = { 0xababababababababull, 0xababababababababull };

BOOL snsSuidEqual(const SnsSuid *a, const SnsSuid *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    return (a->low == b->low && a->high == b->high) ? (BOOL)1 : (BOOL)0;
}

INT32 snsQmiParse(const UINT8 *data, UINT32 length, SnsQmi *m)
{
    UINT32 declared;
    if (data == 0 || m == 0 || length < SNS_QMI_HEADER || (length - SNS_QMI_HEADER) > 0xFFFFu) {
        return -1;
    }
    declared = (UINT32)data[5] | ((UINT32)data[6] << 8);
    if (declared != length - SNS_QMI_HEADER) {
        return -1;
    }
    m->type = data[0];
    m->transaction = (UINT16)((UINT32)data[1] | ((UINT32)data[2] << 8));
    m->message = (UINT16)((UINT32)data[3] | ((UINT32)data[4] << 8));
    m->tlvs = data + SNS_QMI_HEADER;
    m->length = declared;
    for (UINT32 at = 0u; at < m->length;) {
        UINT32 size;
        if ((m->length - at) < 3u) {
            return -1;
        }
        size = (UINT32)m->tlvs[at + 1u] | ((UINT32)m->tlvs[at + 2u] << 8);
        if (size > (m->length - at - 3u)) {
            return -1;
        }
        at += 3u + size;
    }
    return 0;
}

const UINT8 *snsQmiTlv(const SnsQmi *m, UINT8 type, UINT32 *size)
{
    if (m == 0 || m->tlvs == 0 || size == 0) {
        return 0;
    }
    for (UINT32 at = 0u; at + 3u <= m->length;) {
        const UINT32 n = (UINT32)m->tlvs[at + 1u] | ((UINT32)m->tlvs[at + 2u] << 8);
        if (n > (m->length - at - 3u)) {
            return 0;
        }
        if (m->tlvs[at] == type) {
            *size = n;
            return m->tlvs + at + 3u;
        }
        at += 3u + n;
    }
    return 0;
}

INT32 snsQmiResponseParse(const SnsQmi *m, SnsQmiResponse *out)
{
    UINT32 n = 0u;
    const UINT8 *p;
    if (m == 0 || out == 0) {
        return -1;
    }
    out->result = 0u;
    out->error = 0u;
    out->hasClient = (BOOL)0;
    out->clientId = 0u;
    out->hasStatus = (BOOL)0;
    out->status = 0u;
    p = snsQmiTlv(m, 0x02u, &n);
    if (p == 0 || n != 4u) {
        return -1;
    }
    out->result = (UINT16)((UINT32)p[0] | ((UINT32)p[1] << 8));
    out->error = (UINT16)((UINT32)p[2] | ((UINT32)p[3] << 8));
    p = snsQmiTlv(m, 0x10u, &n);
    if (p != 0) {
        if (n != 8u) {
            return -1;
        }
        out->hasClient = (BOOL)1;
        out->clientId = le64(p);
    }
    p = snsQmiTlv(m, 0x11u, &n);
    if (p != 0) {
        if (n != 4u) {
            return -1;
        }
        out->hasStatus = (BOOL)1;
        out->status = le32(p);
    }
    return 0;
}

BOOL snsQmiResponseOk(const SnsQmiResponse *r)
{
    if (r == 0) {
        return (BOOL)0;
    }
    if (r->result != 0u || r->error != 0u) {
        return (BOOL)0;
    }
    if (r->hasStatus != (BOOL)0 && r->status != 0u) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

INT32 snsQmiReportParse(const SnsQmi *m, BOOL *hasClient, UINT64 *clientId,
                        const UINT8 **message, UINT32 *length)
{
    UINT32 n = 0u;
    UINT32 count;
    UINT32 limit;
    const UINT8 *p;
    const UINT8 *events;
    if (m == 0 || hasClient == 0 || clientId == 0 || message == 0 || length == 0) {
        return -1;
    }
    if (m->type != SNS_QMI_REPORT && m->type != SNS_QMI_JUMBO_REPORT) {
        return -1;
    }
    p = snsQmiTlv(m, 0x01u, &n);
    if (p != 0 && n != 8u) {
        return -1;
    }
    *hasClient = (p != 0) ? (BOOL)1 : (BOOL)0;
    *clientId = (p != 0) ? le64(p) : 0u;
    events = snsQmiTlv(m, 0x02u, &n);
    if (events == 0 || n < 2u) {
        return -1;
    }
    count = (UINT32)events[0] | ((UINT32)events[1] << 8);
    if (count != n - 2u) {
        return -1;
    }
    limit = (m->type == SNS_QMI_JUMBO_REPORT || m->message == SNS_QMI_JUMBO_REPORT)
                ? SNS_QMI_MAX_JUMBO : SNS_QMI_MAX_PAYLOAD;
    if (count > limit) {
        return -1;
    }
    *message = events + 2;
    *length = count;
    return 0;
}

UINT32 snsQmiBuildRequest(UINT8 *out, UINT32 cap, UINT16 transaction,
                          const UINT8 *message, UINT32 length, INT32 jumbo)
{
    UINT32 total;
    if (out == 0 || message == 0 || length == 0u || length > SNS_QMI_MAX_PAYLOAD) {
        return 0u;
    }
    total = SNS_QMI_HEADER + 3u + 2u + length + ((jumbo >= 0) ? 4u : 0u);
    if (total > cap) {
        return 0u;
    }
    out[0] = SNS_QMI_REQUEST;
    out[1] = (UINT8)transaction;
    out[2] = (UINT8)(transaction >> 8);
    out[3] = (UINT8)SNS_QMI_REQUEST;
    out[4] = 0u;
    out[5] = (UINT8)(total - SNS_QMI_HEADER);
    out[6] = (UINT8)((total - SNS_QMI_HEADER) >> 8);
    out[7] = 0x01u;
    out[8] = (UINT8)(length + 2u);
    out[9] = (UINT8)((length + 2u) >> 8);
    out[10] = (UINT8)length;
    out[11] = (UINT8)(length >> 8);
    for (UINT32 i = 0u; i < length; ++i) {
        out[12u + i] = message[i];
    }
    if (jumbo >= 0) {
        UINT8 *p = out + 12u + length;
        p[0] = 0x10u;
        p[1] = 1u;
        p[2] = 0u;
        p[3] = (jumbo != 0) ? 1u : 0u;
    }
    return total;
}

UINT32 snsBuildSsuidReq(UINT8 *out, UINT32 cap, const CHAR8 *dataType,
                        BOOL registerUpdates, BOOL defaultOnly)
{
    SnsPbOut o;
    snsPbOutInit(&o, out, cap);
    snsPbPutString(&o, 1u, (dataType != 0) ? dataType : "");
    snsPbPutVarint(&o, 2u, (registerUpdates != (BOOL)0) ? 1u : 0u);
    snsPbPutVarint(&o, 3u, (defaultOnly != (BOOL)0) ? 1u : 0u);
    return snsPbDone(&o);
}

UINT32 snsBuildSensorConfig(UINT8 *out, UINT32 cap, UINT32 rateBits)
{
    SnsPbOut o;
    snsPbOutInit(&o, out, cap);
    snsPbPutFixed32(&o, 1u, rateBits);
    return snsPbDone(&o);
}

UINT32 snsBuildClientRequest(UINT8 *out, UINT32 cap, const SnsSuid *suid,
                             UINT32 msgId, UINT32 delivery, const UINT8 *payload,
                             UINT32 payloadLength, INT64 batchPeriodUs)
{
    SnsPbOut o;
    UINT32 mark;
    if (suid == 0) {
        return 0u;
    }
    snsPbOutInit(&o, out, cap);
    mark = snsPbOpen(&o, 1u);
    snsPbPutFixed64(&o, 1u, suid->low);
    snsPbPutFixed64(&o, 2u, suid->high);
    snsPbClose(&o, mark);
    snsPbPutFixed32(&o, 2u, msgId);
    mark = snsPbOpen(&o, 3u);
    snsPbPutVarint(&o, 1u, SNS_PROC_APSS);
    snsPbPutVarint(&o, 2u, delivery);
    snsPbClose(&o, mark);
    mark = snsPbOpen(&o, 4u);
    if (batchPeriodUs >= 0) {
        const UINT32 batching = snsPbOpen(&o, 1u);
        snsPbPutVarint(&o, 1u, (UINT64)batchPeriodUs);
        snsPbClose(&o, batching);
    }
    if (payloadLength != 0u && payload != 0) {
        snsPbPutBytes(&o, 2u, payload, payloadLength);
    }
    snsPbClose(&o, mark);
    return snsPbDone(&o);
}

static INT32 readSuidMessage(const UINT8 *p, UINT32 n, SnsSuid *suid, UINT32 *parts)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    *suid = SnsSuid{ 0u, 0u };
    *parts = 0u;
    snsPbInInit(&in, p, n);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        UINT64 v = 0u;
        if ((field == 1u || field == 2u) && wire == SNS_PB_FIXED64) {
            if (snsPbFixed64Value(&in, wire, &v) != 0) {
                return -1;
            }
            if (field == 1u) {
                suid->low = v;
            } else {
                suid->high = v;
            }
            *parts |= 1u << (field - 1u);
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

INT32 snsEventsOpen(SnsEvents *events, const UINT8 *message, UINT32 length)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    UINT32 parts = 0u;
    INT32 r;
    if (events == 0 || (message == 0 && length != 0u)) {
        return -1;
    }
    events->hasSuid = (BOOL)0;
    events->suid = SnsSuid{ 0u, 0u };
    snsPbInInit(&in, message, length);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        if (field == 1u && wire == SNS_PB_LEN) {
            const UINT8 *p = 0;
            UINT32 n = 0u;
            if (snsPbBytesValue(&in, wire, &p, &n) != 0 ||
                readSuidMessage(p, n, &events->suid, &parts) != 0) {
                return -1;
            }
            events->hasSuid = (BOOL)1;
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    if (r < 0 || (events->hasSuid != (BOOL)0 && parts != 3u)) {
        return -1;
    }
    snsPbInInit(&events->cursor, message, length);
    return 0;
}

INT32 snsEventsNext(SnsEvents *events, SnsEvent *event)
{
    UINT32 field;
    UINT32 wire;
    INT32 r;
    if (events == 0 || event == 0) {
        return -1;
    }
    while ((r = snsPbNext(&events->cursor, &field, &wire)) == 1) {
        const UINT8 *p = 0;
        UINT32 n = 0u;
        SnsPbIn in;
        BOOL hasId = (BOOL)0;
        INT32 s;
        if (field != 2u || wire != SNS_PB_LEN) {
            if (snsPbSkip(&events->cursor, wire) != 0) {
                return -1;
            }
            continue;
        }
        if (snsPbBytesValue(&events->cursor, wire, &p, &n) != 0) {
            return -1;
        }
        event->msgId = 0u;
        event->timestamp = 0u;
        event->payload = 0;
        event->length = 0u;
        snsPbInInit(&in, p, n);
        while ((s = snsPbNext(&in, &field, &wire)) == 1) {
            if (field == 1u && wire == SNS_PB_FIXED32) {
                if (snsPbFixed32Value(&in, wire, &event->msgId) != 0) {
                    return -1;
                }
                hasId = (BOOL)1;
            } else if (field == 2u && wire == SNS_PB_FIXED64) {
                if (snsPbFixed64Value(&in, wire, &event->timestamp) != 0) {
                    return -1;
                }
            } else if (field == 3u && wire == SNS_PB_LEN) {
                if (snsPbBytesValue(&in, wire, &event->payload, &event->length) != 0) {
                    return -1;
                }
            } else if (snsPbSkip(&in, wire) != 0) {
                return -1;
            }
        }
        if (s < 0 || hasId == (BOOL)0) {
            return -1;
        }
        return 1;
    }
    return r;
}

INT32 snsParseSensorEvent(const UINT8 *payload, UINT32 length, SnsSensorSample *out)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    if (out == 0) {
        return -1;
    }
    out->count = 0u;
    out->more = 0u;
    out->status = -1;
    snsPbInInit(&in, payload, length);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        if (field == 1u && (wire == SNS_PB_FIXED32 || wire == SNS_PB_LEN)) {
            if (snsPbFixed32Values(&in, wire, out->data, SNS_MAX_SAMPLE_VALUES,
                                   &out->count, &out->more) != 0) {
                return -1;
            }
        } else if (field == 2u && wire == SNS_PB_VARINT) {
            UINT64 v = 0u;
            if (snsPbVarintValue(&in, wire, &v) != 0) {
                return -1;
            }
            out->status = (INT64)v;
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

INT32 snsParseSuidEvent(const UINT8 *payload, UINT32 length, SnsSuidEvent *out)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    if (out == 0) {
        return -1;
    }
    out->dataType[0] = '\0';
    out->count = 0u;
    out->more = 0u;
    snsPbInInit(&in, payload, length);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        const UINT8 *p = 0;
        UINT32 n = 0u;
        if (field == 1u && wire == SNS_PB_LEN) {
            if (snsPbBytesValue(&in, wire, &p, &n) != 0) {
                return -1;
            }
            copyText(out->dataType, SNS_TYPE_MAX, p, n);
        } else if (field == 2u && wire == SNS_PB_LEN) {
            SnsSuid suid;
            UINT32 parts = 0u;
            if (snsPbBytesValue(&in, wire, &p, &n) != 0 ||
                readSuidMessage(p, n, &suid, &parts) != 0 || parts != 3u) {
                return -1;
            }
            if (out->count < SNS_MAX_SUIDS) {
                out->suid[out->count++] = suid;
            } else {
                ++out->more;
            }
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

INT32 snsParseErrorEvent(const UINT8 *payload, UINT32 length, INT64 *error)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    if (error == 0) {
        return -1;
    }
    *error = -1;
    snsPbInInit(&in, payload, length);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        if (field == 1u && wire == SNS_PB_VARINT) {
            UINT64 v = 0u;
            if (snsPbVarintValue(&in, wire, &v) != 0) {
                return -1;
            }
            *error = (INT64)v;
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

VOID snsAttrSummaryInit(SnsAttrSummary *out)
{
    if (out == 0) {
        return;
    }
    out->seen = 0u;
    out->name[0] = '\0';
    out->available = -1;
    out->streamType = -1;
    out->version = -1;
    out->physical = -1;
}

/* One sns_std_attr_value.data oneof datum. */
typedef struct AttrDatum {
    UINT32 kind; /* 1 subtype, 2 str, 3 flt, 4 sint, 5 bool; 0 when malformed */
    const UINT8 *bytes;
    UINT32 size;
    UINT32 flt;
    INT64 sint;
} AttrDatum;

static INT32 attrOneDatum(const UINT8 *p, UINT32 n, AttrDatum *out)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    out->kind = 0u;
    out->bytes = 0;
    out->size = 0u;
    out->flt = 0u;
    out->sint = 0;
    snsPbInInit(&in, p, n);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        if ((field == 1u || field == 2u) && wire == SNS_PB_LEN) {
            if (snsPbBytesValue(&in, wire, &out->bytes, &out->size) != 0) {
                return -1;
            }
            out->kind = field;
        } else if (field == 3u && wire == SNS_PB_FIXED32) {
            if (snsPbFixed32Value(&in, wire, &out->flt) != 0) {
                return -1;
            }
            out->kind = 3u;
        } else if (field == 4u && wire == SNS_PB_FIXED64) {
            UINT64 v = 0u;
            if (snsPbFixed64Value(&in, wire, &v) != 0) {
                return -1;
            }
            out->sint = (INT64)v;
            out->kind = 4u;
        } else if (field == 5u && wire == SNS_PB_VARINT) {
            UINT64 v = 0u;
            if (snsPbVarintValue(&in, wire, &v) != 0) {
                return -1;
            }
            out->sint = (v != 0u) ? 1 : 0;
            out->kind = 5u;
        } else if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

/* Returns the first datum of a sns_std_attr_value (repeated field 1). */
static INT32 attrFirst(const UINT8 *p, UINT32 n, AttrDatum *out)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    out->kind = 0u;
    snsPbInInit(&in, p, n);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        if (field == 1u && wire == SNS_PB_LEN) {
            const UINT8 *data = 0;
            UINT32 size = 0u;
            if (snsPbBytesValue(&in, wire, &data, &size) != 0 ||
                attrOneDatum(data, size, out) != 0) {
                return -1;
            }
            return 0;
        }
        if (snsPbSkip(&in, wire) != 0) {
            return -1;
        }
    }
    return (r < 0) ? -1 : 0;
}

INT32 snsParseAttrEvent(const UINT8 *payload, UINT32 length, SnsAttrSummary *out)
{
    SnsPbIn in;
    UINT32 field;
    UINT32 wire;
    INT32 r;
    if (out == 0) {
        return -1;
    }
    snsAttrSummaryInit(out);
    snsPbInInit(&in, payload, length);
    while ((r = snsPbNext(&in, &field, &wire)) == 1) {
        const UINT8 *attr = 0;
        UINT32 attrSize = 0u;
        SnsPbIn a;
        UINT32 af;
        UINT32 aw;
        INT64 id = -1;
        const UINT8 *value = 0;
        UINT32 valueSize = 0u;
        INT32 s;
        if (field != 1u || wire != SNS_PB_LEN) {
            if (snsPbSkip(&in, wire) != 0) {
                return -1;
            }
            continue;
        }
        if (snsPbBytesValue(&in, wire, &attr, &attrSize) != 0) {
            return -1;
        }
        snsPbInInit(&a, attr, attrSize);
        while ((s = snsPbNext(&a, &af, &aw)) == 1) {
            if (af == 1u && aw == SNS_PB_VARINT) {
                UINT64 v = 0u;
                if (snsPbVarintValue(&a, aw, &v) != 0) {
                    return -1;
                }
                id = (INT64)v;
            } else if (af == 2u && aw == SNS_PB_LEN) {
                if (snsPbBytesValue(&a, aw, &value, &valueSize) != 0) {
                    return -1;
                }
            } else if (snsPbSkip(&a, aw) != 0) {
                return -1;
            }
        }
        if (s < 0) {
            return -1;
        }
        if (id < 0 || value == 0) {
            continue;
        }
        {
            AttrDatum d;
            if (attrFirst(value, valueSize, &d) != 0) {
                return -1;
            }
            if (d.kind == 0u) {
                continue;
            }
            ++out->seen;
            switch (id) {
            case SNS_ATTR_NAME:
                if (d.kind == 2u) {
                    copyText(out->name, SNS_TYPE_MAX, d.bytes, d.size);
                }
                break;
            case SNS_ATTR_AVAILABLE:
                if (d.kind == 5u) {
                    out->available = (INT32)d.sint;
                }
                break;
            case SNS_ATTR_VERSION:
                if (d.kind == 4u) {
                    out->version = (INT32)d.sint;
                }
                break;
            case SNS_ATTR_STREAM_TYPE:
                if (d.kind == 4u) {
                    out->streamType = (INT32)d.sint;
                }
                break;
            case SNS_ATTR_PHYSICAL:
                if (d.kind == 5u) {
                    out->physical = (INT32)d.sint;
                }
                break;
            default:
                break;
            }
        }
    }
    return (r < 0) ? -1 : 0;
}

/* =====================================================================================
 * Read-only runtime pack
 * ===================================================================================== */

INT32 snsPackCanonicalPath(const CHAR8 *input, UINT32 length, CHAR8 *out, UINT32 cap)
{
    UINT32 at = 0u;
    UINT32 w = 0u;
    if (input == 0 || out == 0 || cap < 2u || length == 0u || length >= SNS_PACK_MAX_PATH) {
        return -1;
    }
    if (input[0] != '/') {
        return -1;
    }
    out[w++] = '/';
    at = 1u;
    while (at < length) {
        const UINT32 start = at;
        UINT32 seg;
        while (at < length && input[at] != '/') {
            if (input[at] == '\0') {
                return -1;
            }
            ++at;
        }
        seg = at - start;
        if (at < length && input[at] == '/') {
            ++at;
        }
        if (seg == 0u) {
            continue;
        }
        if (seg == 1u && input[start] == '.') {
            continue;
        }
        if (seg == 2u && input[start] == '.' && input[start + 1u] == '.') {
            return -1; /* path traversal is rejected */
        }
        if (seg >= SNS_PACK_MAX_PATH) {
            return -1;
        }
        if (w > 1u) {
            if (w + 1u >= cap) {
                return -1;
            }
            out[w++] = '/';
        }
        if (w + seg >= cap) {
            return -1;
        }
        for (UINT32 i = 0u; i < seg; ++i) {
            out[w + i] = input[start + i];
        }
        w += seg;
    }
    out[w] = '\0';
    return 0;
}

static INT32 packEntryRaw(const SnsPack *pack, UINT32 index, SnsPackEntry *entry)
{
    const UINT8 *e;
    if (pack == 0 || entry == 0 || index >= pack->entries) {
        return -1;
    }
    e = pack->bytes + pack->entriesAt + index * SNS_PACK_ENTRY_BYTES;
    entry->offset = le64(e);
    entry->size = le64(e + 8);
    entry->nameOffset = le32(e + 16);
    entry->flags = le32(e + 20);
    return 0;
}

INT32 snsPackEntryAt(const SnsPack *pack, UINT32 index, SnsPackEntry *entry,
                     const CHAR8 **name)
{
    if (pack == 0 || entry == 0) {
        return -1;
    }
    if (packEntryRaw(pack, index, entry) != 0) {
        return -1;
    }
    if (entry->nameOffset >= pack->namesArea) {
        return -1;
    }
    if (name != 0) {
        *name = (const CHAR8 *)(pack->bytes + pack->namesAt + entry->nameOffset);
    }
    return 0;
}

INT32 snsPackOpen(SnsPack *pack, const UINT8 *bytes, UINT32 size)
{
    UINT32 entries;
    UINT32 names;
    UINT32 sum;
    UINT32 zero;
    UINT64 total;
    UINT32 entriesAt;
    UINT32 namesAt;
    UINT32 dataAt;
    UINT32 sumSeen = 0u;
    if (pack == 0 || bytes == 0 || size < SNS_PACK_HEADER_BYTES) {
        return -1;
    }
    for (UINT32 i = 0u; i < 8u; ++i) {
        if ((CHAR8)bytes[i] != SNS_PACK_MAGIC[i]) {
            return -1;
        }
    }
    entries = le32(bytes + 8);
    names = le32(bytes + 12);
    total = le64(bytes + 16);
    sum = le32(bytes + 24);
    zero = le32(bytes + 28);
    if (zero != 0u || total != (UINT64)size || total > 0xFFFFFFFFull) {
        return -1;
    }
    if (entries > SNS_PACK_MAX_ENTRIES || names > SNS_PACK_MAX_NAMES) {
        return -1;
    }
    if (entries > (size - SNS_PACK_HEADER_BYTES) / SNS_PACK_ENTRY_BYTES) {
        return -1;
    }
    entriesAt = SNS_PACK_HEADER_BYTES;
    namesAt = entriesAt + entries * SNS_PACK_ENTRY_BYTES;
    if (names > size - namesAt) {
        return -1;
    }
    dataAt = namesAt + names;
    for (UINT32 i = entriesAt; i < dataAt; ++i) {
        sumSeen += bytes[i];
    }
    if (sumSeen != sum) {
        return -1;
    }
    pack->bytes = bytes;
    pack->size = size;
    pack->entries = entries;
    pack->namesArea = names;
    pack->entriesAt = entriesAt;
    pack->namesAt = namesAt;
    pack->dataAt = dataAt;
    {
        const CHAR8 *prev = 0;
        UINT32 prevLen = 0u;
        for (UINT32 i = 0u; i < entries; ++i) {
            SnsPackEntry e;
            const UINT8 *nameBytes;
            UINT32 nameLen = 0u;
            CHAR8 canonical[SNS_PACK_MAX_PATH];
            if (packEntryRaw(pack, i, &e) != 0) {
                return -1;
            }
            if ((e.flags & ~SNS_PACK_DIRECTORY) != 0u) {
                return -1;
            }
            if (e.nameOffset >= names) {
                return -1;
            }
            nameBytes = bytes + namesAt + e.nameOffset;
            while ((e.nameOffset + nameLen) < names && nameBytes[nameLen] != 0) {
                ++nameLen;
            }
            if ((e.nameOffset + nameLen) >= names || nameLen == 0u ||
                nameLen >= SNS_PACK_MAX_PATH) {
                return -1;
            }
            if (snsPackCanonicalPath((const CHAR8 *)nameBytes, nameLen, canonical,
                                     sizeof canonical) != 0) {
                return -1;
            }
            if (nameLen != 0u) {
                /* canonical form must be byte-identical */
                UINT32 canonicalLen = 0u;
                while (canonical[canonicalLen] != '\0') {
                    ++canonicalLen;
                }
                if (canonicalLen != nameLen ||
                    bytesEqual(canonical, (const CHAR8 *)nameBytes, nameLen) == (BOOL)0) {
                    return -1;
                }
            }
            if (e.offset > (UINT64)size || e.size > ((UINT64)size - e.offset)) {
                return -1;
            }
            if (e.offset < (UINT64)dataAt) {
                return -1;
            }
            if (prev != 0) {
                /* strict lexicographic order (names are NUL terminated in place) */
                UINT32 k = 0u;
                for (;;) {
                    const UINT8 a = (k < nameLen) ? nameBytes[k] : 0u;
                    const UINT8 b = (k < prevLen) ? (UINT8)prev[k] : 0u;
                    if (a != b) {
                        if (a < b) {
                            return -1;
                        }
                        break;
                    }
                    if (a == 0u) {
                        return -1; /* duplicate name */
                    }
                    ++k;
                    if (k >= nameLen && k >= prevLen) {
                        return -1;
                    }
                }
            }
            prev = (const CHAR8 *)nameBytes;
            prevLen = nameLen;
        }
    }
    return 0;
}

INT32 snsPackFind(const SnsPack *pack, const CHAR8 *canonicalPath,
                  SnsPackEntry *entry, UINT32 *index, const CHAR8 **name)
{
    if (pack == 0 || canonicalPath == 0 || canonicalPath[0] != '/') {
        return -1;
    }
    for (UINT32 i = 0u; i < pack->entries; ++i) {
        const CHAR8 *entryName = 0;
        SnsPackEntry e;
        if (snsPackEntryAt(pack, i, &e, &entryName) != 0) {
            return -1;
        }
        if (cstrEqual(entryName, canonicalPath) != (BOOL)0) {
            if (entry != 0) {
                *entry = e;
            }
            if (index != 0) {
                *index = i;
            }
            if (name != 0) {
                *name = entryName;
            }
            return 0;
        }
    }
    return -1;
}

INT32 snsPackRead(const SnsPack *pack, const SnsPackEntry *entry, UINT64 position,
                  UINT8 *out, UINT32 length, UINT32 *got)
{
    UINT64 left;
    UINT64 n;
    if (pack == 0 || entry == 0 || out == 0 || got == 0) {
        return -1;
    }
    *got = 0u;
    if (entry->offset > (UINT64)pack->size ||
        entry->size > ((UINT64)pack->size - entry->offset)) {
        return -1;
    }
    if (length == 0u || position >= entry->size) {
        return 0;
    }
    left = entry->size - position;
    n = (left < (UINT64)length) ? left : (UINT64)length;
    if (n > 0xFFFFFFFFull) {
        return -1;
    }
    {
        const UINT8 *src = pack->bytes + entry->offset + position;
        for (UINT32 i = 0u; i < (UINT32)n; ++i) {
            out[i] = src[i];
        }
        *got = (UINT32)n;
    }
    return 0;
}

/* =====================================================================================
 * FastRPC apps_std listener
 * ===================================================================================== */

static VOID rpcClearCall(SnsRpcCall *call)
{
    call->method = 0u;
    call->inCount = 0u;
    call->outCount = 0u;
    call->result = SNS_RPC_OK;
    for (UINT32 i = 0u; i < SNS_RPC_MAX_BUFFERS; ++i) {
        call->inData[i] = 0;
        call->inLength[i] = 0u;
        call->outData[i] = 0;
        call->outCapacity[i] = 0u;
        call->outLength[i] = 0u;
    }
}

INT32 snsRpcUnpack(const UINT8 *blob, UINT32 length, UINT32 sc, UINT8 *outBlob,
                   UINT32 outCapacity, SnsRpcCall *call)
{
    UINT32 at = 0u;
    UINT32 written = 0u;
    if (call == 0) {
        return SNS_RPC_EBADPARM;
    }
    rpcClearCall(call);
    if (length != 0u && blob == 0) {
        return SNS_RPC_EBADPARM;
    }
    call->method = (sc >> 24) & 0x1Fu;
    call->inCount = (sc >> 16) & 0xFFu;
    call->outCount = (sc >> 8) & 0xFFu;
    if ((sc & 0xFFu) != 0u || call->inCount > SNS_RPC_MAX_BUFFERS ||
        call->outCount > SNS_RPC_MAX_BUFFERS) {
        return SNS_RPC_EBADPARM;
    }
    for (UINT32 i = 0u; i < call->inCount; ++i) {
        UINT32 n;
        if (length < at || (length - at) < 4u) {
            return SNS_RPC_EBADPARM;
        }
        n = le32(blob + at);
        at += 4u;
        call->inLength[i] = n;
        call->inData[i] = blob + at;
        if (n == 0u) {
            continue;
        }
        at = (at + 7u) & ~7u;
        if (at > length || n > (length - at)) {
            return SNS_RPC_EBADPARM;
        }
        call->inData[i] = blob + at;
        at += n;
    }
    for (UINT32 i = 0u; i < call->outCount; ++i) {
        UINT32 n;
        if (length < at || (length - at) < 4u) {
            return SNS_RPC_EBADPARM;
        }
        n = le32(blob + at);
        at += 4u;
        if (written > outCapacity || (outCapacity - written) < 4u) {
            return SNS_RPC_ENOMEMORY;
        }
        put32le(outBlob + written, n);
        written += 4u;
        call->outCapacity[i] = n;
        call->outLength[i] = n;
        call->outData[i] = outBlob + written;
        if (n == 0u) {
            continue;
        }
        written = (written + 7u) & ~7u;
        if (written > outCapacity || n > (outCapacity - written)) {
            return SNS_RPC_ENOMEMORY;
        }
        call->outData[i] = outBlob + written;
        for (UINT32 k = 0u; k < n; ++k) {
            outBlob[written + k] = 0u;
        }
        written += n;
    }
    return SNS_RPC_OK;
}

UINT32 snsRpcPackAnswer(const SnsRpcCall *call, UINT8 *out, UINT32 capacity)
{
    UINT32 written = 0u;
    if (call == 0 || out == 0 || call->result != SNS_RPC_OK) {
        return 0u;
    }
    for (UINT32 i = 0u; i < call->outCount; ++i) {
        const UINT32 n = call->outLength[i];
        if (written > capacity || (capacity - written) < 4u) {
            return 0u;
        }
        put32le(out + written, n);
        written += 4u;
        if (n == 0u) {
            continue;
        }
        written = (written + 7u) & ~7u;
        if (written > capacity || n > (capacity - written) || call->outData[i] == 0) {
            return 0u;
        }
        for (UINT32 k = 0u; k < n; ++k) {
            out[written + k] = call->outData[i][k];
        }
        written += n;
    }
    return written;
}

VOID snsRpcInit(SnsRpc *rpc, const SnsPack *pack)
{
    if (rpc == 0) {
        return;
    }
    rpc->pack = pack;
    for (UINT32 i = 0u; i < SNS_RPC_MAX_FILES; ++i) {
        rpc->fileUsed[i] = (BOOL)0;
        rpc->fileEntry[i] = 0u;
        rpc->filePosition[i] = 0u;
    }
    rpc->calls = 0u;
    rpc->opens = 0u;
    rpc->reads = 0u;
    rpc->bytes = 0u;
    rpc->missing = 0u;
    rpc->refused = 0u;
}

static BOOL rpcTextArg(const UINT8 *p, UINT32 n, UINT32 *textLen)
{
    if (p == 0 || n == 0u || n >= SNS_PACK_MAX_PATH + 1u || p[n - 1u] != 0u) {
        return (BOOL)0;
    }
    for (UINT32 i = 0u; i + 1u < n; ++i) {
        if (p[i] == 0u) {
            return (BOOL)0;
        }
    }
    *textLen = n - 1u;
    return (BOOL)1;
}

static INT32 rpcWriteMode(const UINT8 *mode, UINT32 n)
{
    for (UINT32 i = 0u; i < n; ++i) {
        if (mode[i] == (UINT8)'w' || mode[i] == (UINT8)'a' || mode[i] == (UINT8)'+') {
            return 1;
        }
    }
    return 0;
}

static INT32 rpcSlotOf(const SnsRpc *rpc, UINT32 fd)
{
    UINT32 slot;
    if (rpc == 0 || fd < 16u) {
        return -1;
    }
    slot = fd - 16u;
    if (slot >= SNS_RPC_MAX_FILES || rpc->fileUsed[slot] == (BOOL)0) {
        return -1;
    }
    return (INT32)slot;
}

static INT32 rpcRefuse(SnsRpc *rpc, INT32 status)
{
    if (rpc != 0) {
        ++rpc->refused;
    }
    return status;
}

static INT32 rpcOpenFile(SnsRpc *rpc, const UINT8 *name, UINT32 nameLen,
                         const UINT8 *mode, UINT32 modeLen, UINT32 *fdOut)
{
    CHAR8 path[SNS_PACK_MAX_PATH];
    SnsPackEntry entry;
    UINT32 index = 0u;
    if (rpc == 0 || rpc->pack == 0 || fdOut == 0) {
        return SNS_RPC_EBADPARM;
    }
    if (rpcWriteMode(mode, modeLen) != 0) {
        return rpcRefuse(rpc, SNS_RPC_EUNSUPPORTED);
    }
    if (modeLen == 0u || mode[0] != (UINT8)'r') {
        return rpcRefuse(rpc, SNS_RPC_EUNSUPPORTED);
    }
    if (snsPackCanonicalPath((const CHAR8 *)name, nameLen, path, sizeof path) != 0) {
        return rpcRefuse(rpc, SNS_RPC_EFAILED);
    }
    if (snsPackFind(rpc->pack, path, &entry, &index, 0) != 0) {
        ++rpc->missing;
        return SNS_RPC_EFAILED;
    }
    if ((entry.flags & SNS_PACK_DIRECTORY) != 0u) {
        return SNS_RPC_EFAILED;
    }
    for (UINT32 i = 0u; i < SNS_RPC_MAX_FILES; ++i) {
        if (rpc->fileUsed[i] != (BOOL)0) {
            continue;
        }
        rpc->fileUsed[i] = (BOOL)1;
        rpc->fileEntry[i] = index;
        rpc->filePosition[i] = 0u;
        ++rpc->opens;
        *fdOut = i + 16u;
        return SNS_RPC_OK;
    }
    return SNS_RPC_ENOMEMORY;
}

static INT32 rpcFinish(SnsRpcCall *call, INT32 status)
{
    call->result = status;
    if (status != SNS_RPC_OK) {
        for (UINT32 i = 0u; i < SNS_RPC_MAX_BUFFERS; ++i) {
            call->outLength[i] = 0u;
        }
    }
    return status;
}

INT32 snsRpcServe(SnsRpc *rpc, SnsRpcCall *call)
{
    if (rpc == 0 || call == 0) {
        return SNS_RPC_EBADPARM;
    }
    ++rpc->calls;
    if (call->method == SNS_STD_STAT && call->inCount >= 1u &&
        call->inLength[0] >= 4u && call->inData[0] != 0) {
        const UINT32 extended = le32(call->inData[0]);
        if (extended > SNS_STD_STAT) {
            call->method = extended;
        }
    }
    switch (call->method) {
    case SNS_STD_FOPEN: {
        UINT32 nameLen = 0u;
        UINT32 modeLen = 0u;
        UINT32 fd = 0u;
        INT32 rc;
        if (call->inCount < 3u || call->outCount < 1u ||
            call->outLength[0] < 4u ||
            rpcTextArg(call->inData[1], call->inLength[1], &nameLen) == (BOOL)0 ||
            rpcTextArg(call->inData[2], call->inLength[2], &modeLen) == (BOOL)0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        rc = rpcOpenFile(rpc, call->inData[1], nameLen, call->inData[2], modeLen, &fd);
        if (rc == SNS_RPC_OK && call->outData[0] != 0) {
            put32le(call->outData[0], fd);
        }
        return rpcFinish(call, rc);
    }
    case SNS_STD_FCLOSE: {
        INT32 slot;
        if (call->inCount < 1u || call->inLength[0] < 4u || call->inData[0] == 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        slot = rpcSlotOf(rpc, le32(call->inData[0]));
        if (slot < 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        rpc->fileUsed[(UINT32)slot] = (BOOL)0;
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_FREAD: {
        UINT32 fd;
        UINT32 asked;
        INT32 slot;
        SnsPackEntry entry;
        const CHAR8 *name = 0;
        UINT64 left;
        UINT32 n;
        UINT32 got = 0u;
        if (call->inCount < 1u || call->inLength[0] < 8u || call->inData[0] == 0 ||
            call->outCount < 2u || call->outLength[0] < 8u || call->outData[0] == 0 ||
            call->outData[1] == 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        fd = le32(call->inData[0]);
        asked = le32(call->inData[0] + 4u);
        slot = rpcSlotOf(rpc, fd);
        if (slot < 0 || asked > call->outCapacity[1] ||
            rpc->pack == 0 ||
            snsPackEntryAt(rpc->pack, rpc->fileEntry[(UINT32)slot], &entry, &name) != 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        left = (rpc->filePosition[(UINT32)slot] < entry.size)
                   ? (entry.size - rpc->filePosition[(UINT32)slot]) : 0u;
        n = (left < (UINT64)asked) ? (UINT32)left : asked;
        if (snsPackRead(rpc->pack, &entry, rpc->filePosition[(UINT32)slot],
                        call->outData[1], n, &got) != 0) {
            return rpcFinish(call, SNS_RPC_EFAILED);
        }
        rpc->filePosition[(UINT32)slot] += got;
        ++rpc->reads;
        rpc->bytes += got;
        put32le(call->outData[0], got);
        put32le(call->outData[0] + 4u, (got < asked) ? 1u : 0u);
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_FSEEK: {
        UINT32 fd;
        INT32 offset;
        UINT32 whence;
        INT32 slot;
        SnsPackEntry entry;
        INT64 base;
        INT64 next;
        if (call->inCount < 1u || call->inLength[0] < 12u || call->inData[0] == 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        fd = le32(call->inData[0]);
        offset = (INT32)le32(call->inData[0] + 4u);
        whence = le32(call->inData[0] + 8u);
        slot = rpcSlotOf(rpc, fd);
        if (slot < 0 || rpc->pack == 0 ||
            snsPackEntryAt(rpc->pack, rpc->fileEntry[(UINT32)slot], &entry, 0) != 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        base = (whence == 0u) ? 0 : (whence == 1u)
                   ? (INT64)rpc->filePosition[(UINT32)slot]
                   : (whence == 2u) ? (INT64)entry.size : -1;
        if (base < 0) {
            return rpcFinish(call, SNS_RPC_EFAILED);
        }
        next = base + (INT64)offset;
        if (next < 0) {
            return rpcFinish(call, SNS_RPC_EFAILED);
        }
        rpc->filePosition[(UINT32)slot] = (UINT64)next;
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_FTELL:
    case SNS_STD_FLEN:
    case SNS_STD_REWIND:
    case SNS_STD_FEOF:
    case SNS_STD_FERROR: {
        UINT32 fd;
        INT32 slot;
        SnsPackEntry entry;
        if (call->inCount < 1u || call->inLength[0] < 4u || call->inData[0] == 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        fd = le32(call->inData[0]);
        slot = rpcSlotOf(rpc, fd);
        if (slot < 0 || rpc->pack == 0 ||
            snsPackEntryAt(rpc->pack, rpc->fileEntry[(UINT32)slot], &entry, 0) != 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        if (call->method == SNS_STD_REWIND) {
            rpc->filePosition[(UINT32)slot] = 0u;
            return rpcFinish(call, SNS_RPC_OK);
        }
        if (call->outCount < 1u || call->outData[0] == 0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        if (call->method == SNS_STD_FTELL) {
            if (call->outLength[0] < 4u) {
                return rpcFinish(call, SNS_RPC_EBADPARM);
            }
            put32le(call->outData[0], (UINT32)rpc->filePosition[(UINT32)slot]);
        } else if (call->method == SNS_STD_FLEN) {
            if (call->outLength[0] < 8u) {
                return rpcFinish(call, SNS_RPC_EBADPARM);
            }
            put64le(call->outData[0], entry.size);
        } else if (call->method == SNS_STD_FEOF) {
            if (call->outLength[0] < 4u) {
                return rpcFinish(call, SNS_RPC_EBADPARM);
            }
            put32le(call->outData[0],
                    (rpc->filePosition[(UINT32)slot] >= entry.size) ? 1u : 0u);
        } else {
            if (call->outLength[0] < 4u) {
                return rpcFinish(call, SNS_RPC_EBADPARM);
            }
            put32le(call->outData[0], 0u);
        }
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_FILEEXISTS: {
        UINT32 nameLen = 0u;
        CHAR8 path[SNS_PACK_MAX_PATH];
        if (call->inCount < 2u || call->outCount < 1u ||
            call->outLength[0] < 1u || call->outData[0] == 0 ||
            rpcTextArg(call->inData[1], call->inLength[1], &nameLen) == (BOOL)0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        if (snsPackCanonicalPath((const CHAR8 *)call->inData[1], nameLen, path,
                                 sizeof path) != 0) {
            return rpcFinish(call, rpcRefuse(rpc, SNS_RPC_EFAILED));
        }
        call->outData[0][0] = (snsPackFind(rpc->pack, path, 0, 0, 0) == 0) ? 1u : 0u;
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_STAT: {
        UINT32 nameLen = 0u;
        CHAR8 path[SNS_PACK_MAX_PATH];
        SnsPackEntry entry;
        if (call->inCount < 2u || call->outCount < 1u ||
            call->outLength[0] < 96u || call->outData[0] == 0 ||
            rpcTextArg(call->inData[1], call->inLength[1], &nameLen) == (BOOL)0) {
            return rpcFinish(call, SNS_RPC_EBADPARM);
        }
        if (snsPackCanonicalPath((const CHAR8 *)call->inData[1], nameLen, path,
                                 sizeof path) != 0) {
            return rpcFinish(call, rpcRefuse(rpc, SNS_RPC_EFAILED));
        }
        if (snsPackFind(rpc->pack, path, &entry, 0, 0) != 0) {
            ++rpc->missing;
            return rpcFinish(call, SNS_RPC_EFAILED);
        }
        put32le(call->outData[0] + 24u,
                ((entry.flags & SNS_PACK_DIRECTORY) != 0u) ? 040555u : 0100444u);
        put32le(call->outData[0] + 28u, 1u);
        put64le(call->outData[0] + 40u, entry.size);
        return rpcFinish(call, SNS_RPC_OK);
    }
    case SNS_STD_FFLUSH:
    case SNS_STD_CLEARERR:
    case SNS_STD_FSYNC:
    case SNS_STD_PRINT_STRING:
        return rpcFinish(call, SNS_RPC_OK);
    case SNS_STD_FWRITE:
    case SNS_STD_SETENV:
    case SNS_STD_UNSETENV:
    case SNS_STD_FREMOVE:
    case SNS_STD_MKDIR:
    case SNS_STD_RMDIR:
    case SNS_STD_FTRUNC:
    case SNS_STD_FRENAME:
        return rpcFinish(call, rpcRefuse(rpc, SNS_RPC_EUNSUPPORTED));
    default:
        return rpcFinish(call, rpcRefuse(rpc, SNS_RPC_EUNSUPPORTED));
    }
}

} /* extern "C" */
