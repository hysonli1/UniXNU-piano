/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* sensors_test.cpp — host ASan/UBSan tests for the L3 Sensors core:
 *   protobuf bounds/malformed input, QMI Service 400 / SNS messages,
 *   FastRPC read-only pack listener (path traversal + write rejection),
 *   DSP governor (single-strike latch / generation jump / token bucket),
 *   ALS curve + smoothing + hysteresis + 250 ms cadence,
 *   four-edge orientation + flat hold + cover/hall lock,
 *   staged driver with arena/SMMU/pack and SNS lifecycle.
 */
#include "types.h"
#include "SensorsHardware.h"
#include "SensorsWire.h"
#include "SensorsPolicy.h"
#include "SensorsDriver.h"

#include <stdio.h>
#include <string.h>

static int gChecks;
static int gFailures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t fbits(float f)
{
    uint32_t u = 0;
    memcpy(&u, &f, sizeof(u));
    return u;
}

/* ---- pack builder ------------------------------------------------------------- */
struct TestFile {
    const char *name;
    const uint8_t *data;
    uint32_t size;
    uint32_t flags;
};

static uint32_t fixPackSum(uint8_t *pack, uint32_t total)
{
    uint32_t entries = le32(pack + 8);
    uint32_t names = le32(pack + 12);
    uint32_t sum = 0;
    for (uint32_t i = 32; i < 32 + entries * 24 + names; ++i) {
        sum += pack[i];
    }
    put32(pack + 24, sum);
    return total;
}

static uint32_t makePack(uint8_t *out, uint32_t cap, const TestFile *files, uint32_t count)
{
    uint32_t namesLen = 0;
    uint32_t dataLen = 0;
    uint32_t nameOff[8];
    uint32_t dataOff[8];
    uint32_t entriesAt = 32;
    uint32_t namesAt;
    uint32_t dataAt;
    uint32_t cursor;
    if (count > 8) {
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        nameOff[i] = namesLen;
        namesLen += (uint32_t)strlen(files[i].name) + 1;
        dataOff[i] = dataLen;
        if (files[i].flags == 0) {
            dataLen += files[i].size;
        }
    }
    namesAt = entriesAt + count * 24;
    dataAt = namesAt + namesLen;
    if (dataAt + dataLen > cap) {
        return 0;
    }
    memset(out, 0, dataAt + dataLen);
    memcpy(out, "SSCPACK1", 8);
    put32(out + 8, count);
    put32(out + 12, namesLen);
    put64(out + 16, dataAt + dataLen);
    put32(out + 28, 0);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t *e = out + entriesAt + i * 24;
        put64(e + 0, (uint64_t)(dataAt + (files[i].flags == 0 ? dataOff[i] : 0)));
        put64(e + 8, (files[i].flags == 0) ? files[i].size : 0);
        put32(e + 16, nameOff[i]);
        put32(e + 20, files[i].flags);
        memcpy(out + namesAt + nameOff[i], files[i].name, strlen(files[i].name) + 1);
    }
    cursor = dataAt;
    for (uint32_t i = 0; i < count; ++i) {
        if (files[i].flags == 0) {
            memcpy(out + cursor, files[i].data, files[i].size);
            cursor += files[i].size;
        }
    }
    return fixPackSum(out, dataAt + dataLen);
}

/* ---- RPC blob builder --------------------------------------------------------- */
struct RpcIn {
    const uint8_t *p;
    uint32_t n;
};

static uint32_t makeRpcBlob(uint8_t *out, uint32_t cap, uint32_t method,
                            const RpcIn *ins, uint32_t inCount,
                            const uint32_t *outCaps, uint32_t outCount)
{
    uint32_t at = 0;
    for (uint32_t i = 0; i < inCount; ++i) {
        if (at + 4 > cap) {
            return 0;
        }
        put32(out + at, ins[i].n);
        at += 4;
        if (ins[i].n == 0) {
            continue;
        }
        at = (at + 7u) & ~7u;
        if (at + ins[i].n > cap) {
            return 0;
        }
        memcpy(out + at, ins[i].p, ins[i].n);
        at += ins[i].n;
    }
    for (uint32_t i = 0; i < outCount; ++i) {
        if (at + 4 > cap) {
            return 0;
        }
        put32(out + at, outCaps[i]);
        at += 4;
    }
    (void)method;
    return at;
}

static uint32_t makeSc(uint32_t method, uint32_t inCount, uint32_t outCount)
{
    return (method << 24) | (inCount << 16) | (outCount << 8);
}

/* ---- event message builders --------------------------------------------------- */
static uint32_t buildEventsMessage(uint8_t *out, uint32_t cap, const SnsSuid *suid,
                                   uint32_t msgId, const uint8_t *payload, uint32_t plen)
{
    SnsPbOut o;
    uint32_t m;
    snsPbOutInit(&o, out, cap);
    m = snsPbOpen(&o, 1);
    snsPbPutFixed64(&o, 1, suid->low);
    snsPbPutFixed64(&o, 2, suid->high);
    snsPbClose(&o, m);
    m = snsPbOpen(&o, 2);
    snsPbPutFixed32(&o, 1, msgId);
    snsPbPutFixed64(&o, 2, 123456789ull);
    if (plen != 0 && payload != 0) {
        snsPbPutBytes(&o, 3, payload, plen);
    }
    snsPbClose(&o, m);
    return snsPbDone(&o);
}

static uint32_t buildReportFrame(uint8_t *out, uint32_t cap, uint8_t type, uint16_t txn,
                                 bool hasClient, uint64_t clientId, const uint8_t *events,
                                 uint32_t evLen)
{
    uint32_t tlvLen = 0;
    uint32_t at = 7;
    if (hasClient) {
        tlvLen += 3 + 8;
    }
    tlvLen += 3 + 2 + evLen;
    if (7 + tlvLen > cap) {
        return 0;
    }
    out[0] = type;
    out[1] = (uint8_t)txn;
    out[2] = (uint8_t)(txn >> 8);
    out[3] = type;
    out[4] = 0;
    out[5] = (uint8_t)tlvLen;
    out[6] = (uint8_t)(tlvLen >> 8);
    if (hasClient) {
        out[at++] = 0x01;
        out[at++] = 8;
        out[at++] = 0;
        put64(out + at, clientId);
        at += 8;
    }
    out[at++] = 0x02;
    out[at++] = (uint8_t)(2 + evLen);
    out[at++] = (uint8_t)((2 + evLen) >> 8);
    out[at++] = (uint8_t)evLen;
    out[at++] = (uint8_t)(evLen >> 8);
    memcpy(out + at, events, evLen);
    return at + evLen;
}

static uint32_t buildSuidPayload(uint8_t *out, uint32_t cap, const char *type,
                                 const SnsSuid *suid)
{
    SnsPbOut o;
    uint32_t m;
    snsPbOutInit(&o, out, cap);
    snsPbPutString(&o, 1, type);
    m = snsPbOpen(&o, 2);
    snsPbPutFixed64(&o, 1, suid->low);
    snsPbPutFixed64(&o, 2, suid->high);
    snsPbClose(&o, m);
    return snsPbDone(&o);
}

static uint32_t buildSensorPayload(uint8_t *out, uint32_t cap, const uint32_t *values,
                                   uint32_t count)
{
    SnsPbOut o;
    snsPbOutInit(&o, out, cap);
    for (uint32_t i = 0; i < count; ++i) {
        snsPbPutFixed32(&o, 1, values[i]);
    }
    snsPbPutVarint(&o, 2, 3);
    return snsPbDone(&o);
}

static uint32_t buildAttrPayload(uint8_t *out, uint32_t cap, int64_t id, uint32_t kind,
                                 const char *text, int64_t value)
{
    SnsPbOut o;
    uint32_t attr, val, data;
    snsPbOutInit(&o, out, cap);
    attr = snsPbOpen(&o, 1);
    snsPbPutVarint(&o, 1, (uint64_t)id);
    val = snsPbOpen(&o, 2);
    data = snsPbOpen(&o, 1);
    if (kind == 2) {
        snsPbPutString(&o, 2, text);
    } else if (kind == 5) {
        snsPbPutVarint(&o, 5, (uint64_t)value);
    } else if (kind == 4) {
        snsPbPutFixed64(&o, 4, (uint64_t)value);
    }
    snsPbClose(&o, data);
    snsPbClose(&o, val);
    snsPbClose(&o, attr);
    return snsPbDone(&o);
}

static uint32_t buildErrorPayload(uint8_t *out, uint32_t cap, int64_t error)
{
    SnsPbOut o;
    snsPbOutInit(&o, out, cap);
    snsPbPutVarint(&o, 1, (uint64_t)error);
    return snsPbDone(&o);
}

/* Decoded client request for assertions. */
struct DecodedReq {
    SnsSuid suid;
    uint32_t msgId;
    uint8_t payload[64];
    uint32_t payloadLen;
    bool ok;
};

static bool decodeClientRequest(const uint8_t *frame, uint32_t len, DecodedReq *out)
{
    SnsQmi qmi;
    const uint8_t *tlv;
    uint32_t tlvLen = 0;
    uint16_t n;
    const uint8_t *msg;
    SnsPbIn in;
    uint32_t f, w;
    memset(out, 0, sizeof(*out));
    if (snsQmiParse(frame, len, &qmi) != 0 || qmi.type != 0x20 || qmi.message != 0x20) {
        return false;
    }
    tlv = snsQmiTlv(&qmi, 0x01, &tlvLen);
    if (tlv == 0 || tlvLen < 2) {
        return false;
    }
    n = (uint16_t)(tlv[0] | (tlv[1] << 8));
    if (n != tlvLen - 2) {
        return false;
    }
    msg = tlv + 2;
    snsPbInInit(&in, msg, n);
    while (snsPbNext(&in, &f, &w) == 1) {
        if (f == 1 && w == SNS_PB_LEN) {
            const uint8_t *p = 0;
            uint32_t pn = 0;
            SnsPbIn si;
            uint32_t sf, sw;
            if (snsPbBytesValue(&in, w, &p, &pn) != 0) {
                return false;
            }
            snsPbInInit(&si, p, pn);
            while (snsPbNext(&si, &sf, &sw) == 1) {
                uint64_t v = 0;
                if (sf == 1 && sw == SNS_PB_FIXED64) {
                    if (snsPbFixed64Value(&si, sw, &v) != 0) {
                        return false;
                    }
                    out->suid.low = v;
                } else if (sf == 2 && sw == SNS_PB_FIXED64) {
                    if (snsPbFixed64Value(&si, sw, &v) != 0) {
                        return false;
                    }
                    out->suid.high = v;
                } else if (snsPbSkip(&si, sw) != 0) {
                    return false;
                }
            }
        } else if (f == 2 && w == SNS_PB_FIXED32) {
            if (snsPbFixed32Value(&in, w, &out->msgId) != 0) {
                return false;
            }
        } else if (f == 4 && w == SNS_PB_LEN) {
            const uint8_t *rp = 0;
            uint32_t rn = 0;
            SnsPbIn ri;
            uint32_t rf, rw;
            if (snsPbBytesValue(&in, w, &rp, &rn) != 0) {
                return false;
            }
            snsPbInInit(&ri, rp, rn);
            while (snsPbNext(&ri, &rf, &rw) == 1) {
                if (rf == 2 && rw == SNS_PB_LEN) {
                    const uint8_t *pp = 0;
                    uint32_t pn = 0;
                    if (snsPbBytesValue(&ri, rw, &pp, &pn) != 0 || pn > sizeof(out->payload)) {
                        return false;
                    }
                    memcpy(out->payload, pp, pn);
                    out->payloadLen = pn;
                } else if (snsPbSkip(&ri, rw) != 0) {
                    return false;
                }
            }
        } else if (snsPbSkip(&in, w) != 0) {
            return false;
        }
    }
    out->ok = true;
    return true;
}

/* =====================================================================================
 * Protobuf tests
 * ===================================================================================== */

static void testProtobuf(void)
{
    uint8_t buf[512];
    SnsPbOut o;
    SnsPbIn in;
    uint32_t f, w;
    uint64_t v64 = 0;
    uint32_t v32 = 0;
    const uint8_t *p = 0;
    uint32_t pn = 0;

    /* Encoder basics + nested large body (>127 bytes) length shift. */
    {
        uint8_t body[200];
        memset(body, 0x5a, sizeof(body));
        snsPbOutInit(&o, buf, sizeof(buf));
        uint32_t m = snsPbOpen(&o, 1);
        snsPbPutVarint(&o, 1, 300);
        snsPbPutFixed32(&o, 2, 0x12345678u);
        snsPbPutFixed64(&o, 3, 0x1122334455667788ull);
        snsPbPutBytes(&o, 4, body, sizeof(body));
        snsPbClose(&o, m);
        uint32_t len = snsPbDone(&o);
        CHECK(len > 210 && len < 230);
        snsPbInInit(&in, buf, len);
        CHECK(snsPbNext(&in, &f, &w) == 1 && f == 1 && w == SNS_PB_LEN);
        CHECK(snsPbBytesValue(&in, w, &p, &pn) == 0 && pn == len - 3);
        SnsPbIn sub;
        snsPbInInit(&sub, p, pn);
        CHECK(snsPbNext(&sub, &f, &w) == 1 && f == 1 && w == SNS_PB_VARINT);
        CHECK(snsPbVarintValue(&sub, w, &v64) == 0 && v64 == 300);
        CHECK(snsPbNext(&sub, &f, &w) == 1 && f == 2 && w == SNS_PB_FIXED32);
        CHECK(snsPbFixed32Value(&sub, w, &v32) == 0 && v32 == 0x12345678u);
        CHECK(snsPbNext(&sub, &f, &w) == 1 && f == 3 && w == SNS_PB_FIXED64);
        CHECK(snsPbFixed64Value(&sub, w, &v64) == 0 && v64 == 0x1122334455667788ull);
        CHECK(snsPbNext(&sub, &f, &w) == 1 && f == 4 && w == SNS_PB_LEN);
        const uint8_t *bp = 0;
        uint32_t bn = 0;
        CHECK(snsPbBytesValue(&sub, w, &bp, &bn) == 0 && bn == sizeof(body) && bp[199] == 0x5a);
        CHECK(snsPbNext(&sub, &f, &w) == 0);
    }

    /* Overflow handling. */
    {
        uint8_t tiny[4];
        snsPbOutInit(&o, tiny, sizeof(tiny));
        snsPbPutFixed64(&o, 1, 0);
        CHECK(snsPbDone(&o) == 0);
        snsPbOutInit(&o, tiny, sizeof(tiny));
        uint32_t m = snsPbOpen(&o, 1);
        uint8_t body[300];
        memset(body, 0, sizeof(body));
        snsPbPutBytes(&o, 1, body, sizeof(body));
        snsPbClose(&o, m);
        CHECK(snsPbDone(&o) == 0);
        /* put bytes with NULL data and non-zero length overflows. */
        snsPbOutInit(&o, buf, sizeof(buf));
        snsPbPutBytes(&o, 1, 0, 3);
        CHECK(snsPbDone(&o) == 0 && o.overflow != 0);
    }

    /* Negative int is a 10-byte varint. */
    {
        snsPbOutInit(&o, buf, sizeof(buf));
        snsPbPutInt(&o, 1, -1);
        uint32_t len = snsPbDone(&o);
        CHECK(len == 11);
        snsPbInInit(&in, buf, len);
        CHECK(snsPbNext(&in, &f, &w) == 1 && f == 1 && w == SNS_PB_VARINT);
        CHECK(snsPbVarintValue(&in, w, &v64) == 0 && v64 == 0xFFFFFFFFFFFFFFFFull);
    }

    /* Malformed: truncated varint / overlong varint / field 0 / bad wire / short values. */
    {
        const uint8_t truncTag[] = { 0x80 };
        snsPbInInit(&in, truncTag, sizeof(truncTag));
        CHECK(snsPbNext(&in, &f, &w) == -1);

        const uint8_t truncVal[] = { 0x08, 0x80 };
        snsPbInInit(&in, truncVal, sizeof(truncVal));
        CHECK(snsPbNext(&in, &f, &w) == 1 && f == 1 && w == 0);
        CHECK(snsPbVarintValue(&in, w, &v64) == -1);

        const uint8_t overlong[] = { 0x08, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                                     0x80, 0x80, 0x80, 0x02 };
        snsPbInInit(&in, overlong, sizeof(overlong));
        CHECK(snsPbNext(&in, &f, &w) == 1);
        CHECK(snsPbVarintValue(&in, w, &v64) == -1);

        const uint8_t tooLong[] = { 0x08, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                                    0x80, 0x80, 0x80, 0x80, 0x01 };
        snsPbInInit(&in, tooLong, sizeof(tooLong));
        CHECK(snsPbNext(&in, &f, &w) == 1);
        CHECK(snsPbVarintValue(&in, w, &v64) == -1);

        const uint8_t fieldZero[] = { 0x00 };
        snsPbInInit(&in, fieldZero, sizeof(fieldZero));
        CHECK(snsPbNext(&in, &f, &w) == -1);

        const uint8_t badField[] = { 0x80, 0x80, 0x80, 0x80, 0x10 };
        snsPbInInit(&in, badField, sizeof(badField));
        CHECK(snsPbNext(&in, &f, &w) == -1);

        const uint8_t group[] = { 0x0b };
        snsPbInInit(&in, group, sizeof(group));
        CHECK(snsPbNext(&in, &f, &w) == 1 && w == 3);
        CHECK(snsPbSkip(&in, w) == -1);

        const uint8_t wire6[] = { 0x0e };
        snsPbInInit(&in, wire6, sizeof(wire6));
        CHECK(snsPbNext(&in, &f, &w) == 1 && w == 6);
        CHECK(snsPbSkip(&in, w) == -1);

        const uint8_t lenOver[] = { 0x0a, 0x05, 0x01 };
        snsPbInInit(&in, lenOver, sizeof(lenOver));
        CHECK(snsPbNext(&in, &f, &w) == 1);
        CHECK(snsPbBytesValue(&in, w, &p, &pn) == -1);

        const uint8_t short32[] = { 0x0d, 0x01, 0x02 };
        snsPbInInit(&in, short32, sizeof(short32));
        CHECK(snsPbNext(&in, &f, &w) == 1 && w == 5);
        CHECK(snsPbFixed32Value(&in, w, &v32) == -1);

        const uint8_t short64[] = { 0x09, 0x01, 0x02, 0x03 };
        snsPbInInit(&in, short64, sizeof(short64));
        CHECK(snsPbNext(&in, &f, &w) == 1 && w == 1);
        CHECK(snsPbFixed64Value(&in, w, &v64) == -1);

        /* Wrong wire types are refused by the value readers. */
        snsPbInInit(&in, truncVal, sizeof(truncVal));
        CHECK(snsPbNext(&in, &f, &w) == 1);
        CHECK(snsPbFixed32Value(&in, w, &v32) == -1);
    }

    /* Packed repeated fields and overflow counting. */
    {
        snsPbOutInit(&o, buf, sizeof(buf));
        uint8_t packed[8];
        put32(packed, fbits(1.5f));
        put32(packed + 4, fbits(2.5f));
        snsPbPutBytes(&o, 1, packed, sizeof(packed));
        snsPbPutVarint(&o, 2, 7);
        uint32_t len = snsPbDone(&o);
        SnsSensorSample sample;
        CHECK(snsParseSensorEvent(buf, len, &sample) == 0);
        CHECK(sample.count == 2 && sample.data[0] == fbits(1.5f) &&
              sample.data[1] == fbits(2.5f) && sample.status == 7);
        /* Unpacked fixed32 accepted too. */
        snsPbOutInit(&o, buf, sizeof(buf));
        snsPbPutFixed32(&o, 1, fbits(3.5f));
        len = snsPbDone(&o);
        CHECK(snsParseSensorEvent(buf, len, &sample) == 0 && sample.count == 1 &&
              sample.data[0] == fbits(3.5f));
        /* Odd packed length refused. */
        uint8_t odd[] = { 0x0a, 0x05, 1, 2, 3, 4, 5 };
        CHECK(snsParseSensorEvent(odd, sizeof(odd), &sample) == -1);
        /* Packed varints. */
        uint8_t pv[] = { 0x0a, 0x03, 0x96, 0x01, 0x01 };
        int64_t vals[4] = { 0, 0, 0, 0 };
        uint32_t cnt = 0, more = 0;
        snsPbInInit(&in, pv, sizeof(pv));
        CHECK(snsPbNext(&in, &f, &w) == 1 && f == 1 && w == 2);
        CHECK(snsPbVarintValues(&in, w, vals, 4, &cnt, &more) == 0);
        CHECK(cnt == 2 && vals[0] == 150 && vals[1] == 1 && more == 0);
    }
}

/* =====================================================================================
 * QMI Service 400 / SNS wire tests
 * ===================================================================================== */

static void testQmiAndSns(void)
{
    uint8_t payload[128];
    uint8_t message[256];
    uint8_t frame[2048];
    uint32_t f, w;

    /* SUID lookup request -> client request -> QMI request. */
    uint32_t pn = snsBuildSsuidReq(payload, sizeof(payload), "accel", TRUE, TRUE);
    CHECK(pn > 0);
    uint32_t mn = snsBuildClientRequest(message, sizeof(message), &kSnsSuidLookup,
                                        SNS_MSG_SUID_REQ, SNS_DELIVERY_WAKEUP, payload, pn, -1);
    CHECK(mn > 0);
    uint32_t fn = snsQmiBuildRequest(frame, sizeof(frame), 7, message, mn, -1);
    CHECK(fn == 7 + 3 + 2 + mn);
    SnsQmi qmi;
    CHECK(snsQmiParse(frame, fn, &qmi) == 0);
    CHECK(qmi.type == 0x20 && qmi.transaction == 7 && qmi.message == 0x20);
    uint32_t tlvLen = 0;
    const uint8_t *tlv = snsQmiTlv(&qmi, 0x01, &tlvLen);
    CHECK(tlv != 0 && tlvLen == mn + 2);
    CHECK((uint32_t)tlv[0] + ((uint32_t)tlv[1] << 8) == mn);
    /* The client request has msg_id 512 and the suid lookup payload. */
    DecodedReq req;
    CHECK(decodeClientRequest(frame, fn, &req));
    CHECK(req.ok && req.msgId == SNS_MSG_SUID_REQ);
    CHECK(snsSuidEqual(&req.suid, &kSnsSuidLookup));
    CHECK(req.payloadLen == pn && memcmp(req.payload, payload, pn) == 0);
    SnsPbIn pi;
    snsPbInInit(&pi, req.payload, req.payloadLen);
    CHECK(snsPbNext(&pi, &f, &w) == 1 && f == 1 && w == SNS_PB_LEN);
    const uint8_t *sp = 0;
    uint32_t sn = 0;
    CHECK(snsPbBytesValue(&pi, w, &sp, &sn) == 0 && sn == 5 && memcmp(sp, "accel", 5) == 0);
    CHECK(snsPbNext(&pi, &f, &w) == 1 && f == 2 && w == SNS_PB_VARINT);
    uint64_t v = 0;
    CHECK(snsPbVarintValue(&pi, w, &v) == 0 && v == 1);
    CHECK(snsPbNext(&pi, &f, &w) == 1 && f == 3 && w == SNS_PB_VARINT);
    CHECK(snsPbVarintValue(&pi, w, &v) == 0 && v == 1);

    /* QMI request builder refuses bad lengths/capacity. */
    CHECK(snsQmiBuildRequest(frame, sizeof(frame), 0, 0, 4, -1) == 0);
    CHECK(snsQmiBuildRequest(frame, sizeof(frame), 0, message, 0, -1) == 0);
    CHECK(snsQmiBuildRequest(frame, 20, 0, message, mn, -1) == 0);
    CHECK(snsQmiBuildRequest(frame, sizeof(frame), 1, message, mn, 0) == fn + 4);

    /* QMI response parsing. */
    {
        uint8_t resp[64];
        uint32_t at = 7;
        resp[0] = 0x20;
        resp[1] = 9;
        resp[2] = 0;
        resp[3] = 0x20;
        resp[4] = 0;
        /* TLV 0x02 result=0,error=0 */
        resp[at++] = 0x02; resp[at++] = 4; resp[at++] = 0;
        put64(resp + 14, 0);
        resp[at++] = 0; resp[at++] = 0; resp[at++] = 0; resp[at++] = 0;
        /* TLV 0x10 client id */
        resp[at++] = 0x10; resp[at++] = 8; resp[at++] = 0;
        put64(resp + at, 0x1122334455667788ull);
        at += 8;
        /* TLV 0x11 status */
        resp[at++] = 0x11; resp[at++] = 4; resp[at++] = 0;
        put32(resp + at, 0);
        at += 4;
        resp[5] = (uint8_t)(at - 7);
        resp[6] = 0;
        SnsQmiResponse r;
        CHECK(snsQmiParse(resp, at, &qmi) == 0);
        CHECK(snsQmiResponseParse(&qmi, &r) == 0);
        CHECK(r.result == 0 && r.error == 0 && r.hasClient && r.hasStatus && r.status == 0);
        CHECK(r.clientId == 0x1122334455667788ull);
        CHECK(snsQmiResponseOk(&r));
        resp[10] = 1; /* error */
        CHECK(snsQmiResponseParse(&qmi, &r) == 0 && !snsQmiResponseOk(&r));
        /* Missing result TLV. */
        resp[7] = 0x02; resp[8] = 3; resp[9] = 0; resp[10] = 0;
        CHECK(snsQmiResponseParse(&qmi, &r) == -1);
    }

    /* Malformed QMI framing. */
    {
        frame[0] = 0x20;
        frame[1] = 0;
        frame[2] = 0;
        frame[3] = 0x20;
        frame[4] = 0;
        frame[5] = 100;
        frame[6] = 0;
        CHECK(snsQmiParse(frame, 7, &qmi) == -1);
        frame[5] = 3;
        frame[6] = 0;
        frame[7] = 0x01;
        frame[8] = 5;
        frame[9] = 0;
        CHECK(snsQmiParse(frame, 10, &qmi) == -1);
        CHECK(snsQmiParse(frame, 6, &qmi) == -1);
        CHECK(snsQmiParse(0, 7, &qmi) == -1);
    }

    /* Report parsing (events message) and jumbo limit. */
    {
        SnsSuid s = { 0xaaaabbbbccccddddull, 0x1234567890abcdefull };
        uint8_t ev[128];
        uint32_t en = buildEventsMessage(ev, sizeof(ev), &s, 1025, 0, 0);
        CHECK(en > 0);
        uint32_t rn = buildReportFrame(frame, sizeof(frame), 0x21, 2, true, 0x55, ev, en);
        CHECK(rn > 0);
        CHECK(snsQmiParse(frame, rn, &qmi) == 0);
        BOOL hasClient = 0;
        uint64_t cid = 0;
        const uint8_t *em = 0;
        uint32_t eml = 0;
        CHECK(snsQmiReportParse(&qmi, &hasClient, &cid, &em, &eml) == 0);
        CHECK(hasClient && cid == 0x55 && eml == en && memcmp(em, ev, en) == 0);
        SnsEvents events;
        CHECK(snsEventsOpen(&events, em, eml) == 0);
        CHECK(events.hasSuid && snsSuidEqual(&events.suid, &s));
        SnsEvent event;
        CHECK(snsEventsNext(&events, &event) == 1);
        CHECK(event.msgId == 1025 && event.timestamp == 123456789ull);
        CHECK(snsEventsNext(&events, &event) == 0);
        /* Count mismatch in TLV 0x02. */
        uint8_t bad[64];
        uint32_t bn = buildReportFrame(bad, sizeof(bad), 0x21, 2, false, 0, ev, en);
        bad[10] ^= 1u; /* low count byte (no client TLV in this report) */
        CHECK(snsQmiParse(bad, bn, &qmi) == 0);
        CHECK(snsQmiReportParse(&qmi, &hasClient, &cid, &em, &eml) == -1);
        /* A 1001-byte events message is rejected in a normal report... */
        uint8_t big[2048];
        memset(ev, 0, sizeof(ev));
        /* Build a QMI report with a 1001-byte TLV 0x02 payload directly. */
        uint32_t tlvTotal = 3 + 2 + 1001;
        big[0] = 0x21; big[1] = 0; big[2] = 0; big[3] = 0x21; big[4] = 0;
        big[5] = (uint8_t)tlvTotal; big[6] = (uint8_t)(tlvTotal >> 8);
        big[7] = 0x02; big[8] = (uint8_t)1003; big[9] = (uint8_t)(1003 >> 8);
        big[10] = (uint8_t)1001; big[11] = (uint8_t)(1001 >> 8);
        memset(big + 12, 0, 1001);
        CHECK(snsQmiParse(big, 12 + 1001, &qmi) == 0);
        CHECK(snsQmiReportParse(&qmi, &hasClient, &cid, &em, &eml) == -1);
        big[0] = 0x22; big[3] = 0x22;
        CHECK(snsQmiParse(big, 12 + 1001, &qmi) == 0);
        CHECK(snsQmiReportParse(&qmi, &hasClient, &cid, &em, &eml) == 0 && eml == 1001);
    }

    /* SUID event / error event / attribute event payload parsers. */
    {
        SnsSuid s = { 0x0102030405060708ull, 0x1112131415161718ull };
        uint8_t sp[64];
        uint32_t sn = buildSuidPayload(sp, sizeof(sp), "ambient_light", &s);
        SnsSuidEvent se;
        CHECK(snsParseSuidEvent(sp, sn, &se) == 0);
        CHECK(strcmp(se.dataType, "ambient_light") == 0 && se.count == 1);
        CHECK(snsSuidEqual(&se.suid[0], &s));

        uint8_t ep[8];
        uint32_t en = buildErrorPayload(ep, sizeof(ep), 42);
        int64_t err = 0;
        CHECK(snsParseErrorEvent(ep, en, &err) == 0 && err == 42);

        uint8_t ap[64];
        SnsAttrSummary attr;
        uint32_t an = buildAttrPayload(ap, sizeof(ap), SNS_ATTR_NAME, 2, "accel", 0);
        snsAttrSummaryInit(&attr);
        CHECK(snsParseAttrEvent(ap, an, &attr) == 0);
        CHECK(attr.seen == 1 && strcmp(attr.name, "accel") == 0);
        an = buildAttrPayload(ap, sizeof(ap), SNS_ATTR_AVAILABLE, 5, 0, 1);
        CHECK(snsParseAttrEvent(ap, an, &attr) == 0 && attr.available == 1);
        an = buildAttrPayload(ap, sizeof(ap), SNS_ATTR_STREAM_TYPE, 4, 0, 1);
        CHECK(snsParseAttrEvent(ap, an, &attr) == 0 && attr.streamType == 1);
        an = buildAttrPayload(ap, sizeof(ap), SNS_ATTR_AVAILABLE, 5, 0, 0);
        CHECK(snsParseAttrEvent(ap, an, &attr) == 0 && attr.available == 0);
        CHECK(snsParseAttrEvent(ap, an, 0) == -1);
    }
}

/* =====================================================================================
 * Pack + FastRPC listener tests
 * ===================================================================================== */

static void testPackAndRpc(void)
{
    static uint8_t pack[1024];
    static const uint8_t calData[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const char configData[] = "{\"a\":1}";
    TestFile files[3];
    files[0].name = "/vendor/etc/sensors";
    files[0].data = 0;
    files[0].size = 0;
    files[0].flags = SNS_PACK_DIRECTORY;
    files[1].name = "/vendor/etc/sensors/accel_cal.bin";
    files[1].data = calData;
    files[1].size = sizeof(calData);
    files[1].flags = 0;
    files[2].name = "/vendor/etc/sensors/config.json";
    files[2].data = (const uint8_t *)configData;
    files[2].size = sizeof(configData) - 1;
    files[2].flags = 0;
    uint32_t packSize = makePack(pack, sizeof(pack), files, 3);
    CHECK(packSize > 0);

    SnsPack p;
    CHECK(snsPackOpen(&p, pack, packSize) == 0);
    CHECK(p.entries == 3 && p.dataAt < packSize);
    SnsPackEntry entry;
    const char *name = 0;
    CHECK(snsPackEntryAt(&p, 0, &entry, &name) == 0 &&
          strcmp(name, "/vendor/etc/sensors") == 0 && (entry.flags & SNS_PACK_DIRECTORY));
    CHECK(snsPackFind(&p, "/vendor/etc/sensors/accel_cal.bin", &entry, 0, 0) == 0);
    uint8_t out[16];
    uint32_t got = 0;
    CHECK(snsPackRead(&p, &entry, 0, out, 16, &got) == 0 && got == 8 &&
          memcmp(out, calData, 8) == 0);
    CHECK(snsPackRead(&p, &entry, 8, out, 16, &got) == 0 && got == 0);
    CHECK(snsPackRead(&p, &entry, 2, out, 3, &got) == 0 && got == 3 && out[0] == 3);
    CHECK(snsPackFind(&p, "/vendor/etc/sensors", &entry, 0, 0) == 0 &&
          (entry.flags & SNS_PACK_DIRECTORY));

    /* Path canonicalization and traversal rejection. */
    char canonical[300];
    CHECK(snsPackCanonicalPath("/vendor/etc/sensors",
                               (uint32_t)strlen("/vendor/etc/sensors"), canonical,
                               sizeof(canonical)) == 0 &&
          strcmp(canonical, "/vendor/etc/sensors") == 0);
    CHECK(snsPackCanonicalPath("//vendor//etc/./sensors/",
                               (uint32_t)strlen("//vendor//etc/./sensors/"), canonical,
                               sizeof(canonical)) == 0 &&
          strcmp(canonical, "/vendor/etc/sensors") == 0);
    CHECK(snsPackCanonicalPath("/", 1, canonical, sizeof(canonical)) == 0 &&
          strcmp(canonical, "/") == 0);
    CHECK(snsPackCanonicalPath("/vendor/../etc/passwd",
                               (uint32_t)strlen("/vendor/../etc/passwd"), canonical,
                               sizeof(canonical)) == -1);
    CHECK(snsPackCanonicalPath("/..", 3, canonical, sizeof(canonical)) == -1);
    CHECK(snsPackCanonicalPath("vendor/etc", 10, canonical, sizeof(canonical)) == -1);
    CHECK(snsPackCanonicalPath("", 0, canonical, sizeof(canonical)) == -1);
    {
        const char nulPath[] = "/vendor/etc\0/sensors";
        CHECK(snsPackCanonicalPath(nulPath, 21, canonical, sizeof(canonical)) == -1);
    }
    {
        char longPath[SNS_PACK_MAX_PATH + 4];
        memset(longPath, 'a', sizeof(longPath));
        longPath[0] = '/';
        CHECK(snsPackCanonicalPath(longPath, sizeof(longPath), canonical, sizeof(canonical)) == -1);
    }

    /* Malformed pack variants. */
    {
        static uint8_t bad[1024];
        memcpy(bad, pack, packSize);
        bad[0] = 'X';
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        memcpy(bad, pack, packSize);
        bad[24] ^= 0xFF;
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        memcpy(bad, pack, packSize);
        put64(bad + 16, packSize - 1);
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        CHECK(snsPackOpen(&p, pack, packSize - 1) == -1);
        CHECK(snsPackOpen(&p, 0, packSize) == -1);
        CHECK(snsPackOpen(&p, pack, 8) == -1);
        /* Entry flag with an unknown bit. */
        memcpy(bad, pack, packSize);
        put32(bad + 32 + 20, 0x40);
        fixPackSum(bad, packSize);
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        /* File range past the end. */
        memcpy(bad, pack, packSize);
        put64(bad + 32 + 24 + 8, 0x10000);
        fixPackSum(bad, packSize);
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        /* Unsorted names: swap the first two entries' name offsets. */
        memcpy(bad, pack, packSize);
        uint32_t n0 = le32(bad + 32 + 16);
        uint32_t n1 = le32(bad + 32 + 24 + 16);
        put32(bad + 32 + 16, n1);
        put32(bad + 32 + 24 + 16, n0);
        fixPackSum(bad, packSize);
        CHECK(snsPackOpen(&p, bad, packSize) == -1);
        /* A name with ".." segment. */
        memcpy(bad, pack, packSize);
        /* not bothering with checksum: name table edit then fix sum */
        char *nm = (char *)(bad + p.namesAt);
        /* Replace the leading '/' of the first name with something? Instead test canonical directly. */
        (void)nm;
    }

    /* FastRPC apps_std open / read / seek / stat / exists / close. */
    SnsRpc rpc;
    snsRpcInit(&rpc, &p);
    uint8_t blob[512];
    uint8_t answer[512];
    uint32_t sc;
    {
        uint8_t in0[4] = { 0, 0, 0, 0 };
        const char *path = "/vendor/etc/sensors/config.json";
        const char *mode = "rb";
        RpcIn ins[3];
        ins[0].p = in0; ins[0].n = 4;
        ins[1].p = (const uint8_t *)path; ins[1].n = (uint32_t)strlen(path) + 1;
        ins[2].p = (const uint8_t *)mode; ins[2].n = 3;
        uint32_t outCaps[1] = { 4 };
        uint32_t bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
        sc = makeSc(0, 3, 1);
        SnsRpcCall call;
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        uint32_t fd = le32(call.outData[0]);
        CHECK(fd >= 16u);
        uint32_t alen = snsRpcPackAnswer(&call, answer, sizeof(answer));
        CHECK(alen == 12 && le32(answer + 8) == fd);
        CHECK(rpc.opens == 1);

        /* Read 4 bytes. */
        uint8_t req[8];
        put32(req, fd);
        put32(req + 4, 4);
        RpcIn rin = { req, 8 };
        uint32_t readOut[2] = { 8, 4 };
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin, 1, readOut, 2);
        sc = makeSc(4, 1, 2);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        CHECK(le32(call.outData[0]) == 4 && le32(call.outData[0] + 4) == 0);
        CHECK(memcmp(call.outData[1], configData, 4) == 0);
        alen = snsRpcPackAnswer(&call, answer, sizeof(answer));
        CHECK(alen > 0);
        CHECK(rpc.reads == 1 && rpc.bytes == 4);

        /* Read the tail: 3 bytes and EOF flag; the next read is 0 bytes at EOF. */
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin, 1, readOut, 2);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        CHECK(le32(call.outData[0]) == 3 && le32(call.outData[0] + 4) == 1);
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin, 1, readOut, 2);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        CHECK(le32(call.outData[0]) == 0 && le32(call.outData[0] + 4) == 1);

        /* Seek to 2, tell, feof, flen, rewind; stat; exists. */
        uint8_t seekReq[12];
        put32(seekReq, fd);
        put32(seekReq + 4, 2);
        put32(seekReq + 8, 0);
        RpcIn sin = { seekReq, 12 };
        bn = makeRpcBlob(blob, sizeof(blob), 9, &sin, 1, 0, 0);
        sc = makeSc(9, 1, 0);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);

        uint8_t posReq[4];
        put32(posReq, fd);
        RpcIn pin = { posReq, 4 };
        uint32_t oneOut[1] = { 8 };
        bn = makeRpcBlob(blob, sizeof(blob), 8, &pin, 1, oneOut, 1);
        sc = makeSc(8, 1, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK && le32(call.outData[0]) == 2);
        oneOut[0] = 8;
        bn = makeRpcBlob(blob, sizeof(blob), 10, &pin, 1, oneOut, 1);
        sc = makeSc(10, 1, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        CHECK((uint64_t)le32(call.outData[0]) == (uint64_t)(sizeof(configData) - 1));
        oneOut[0] = 4;
        bn = makeRpcBlob(blob, sizeof(blob), 11, &pin, 1, 0, 0);
        sc = makeSc(11, 1, 0);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        bn = makeRpcBlob(blob, sizeof(blob), 8, &pin, 1, oneOut, 1);
        sc = makeSc(8, 1, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK && le32(call.outData[0]) == 0);

        const char *statPath = "/vendor/etc/sensors/config.json";
        RpcIn ins2[2];
        uint8_t dummy[4] = { 0, 0, 0, 0 };
        ins2[0].p = dummy; ins2[0].n = 4;
        ins2[1].p = (const uint8_t *)statPath; ins2[1].n = (uint32_t)strlen(statPath) + 1;
        uint32_t statOut[1] = { 96 };
        bn = makeRpcBlob(blob, sizeof(blob), 31, ins2, 2, statOut, 1);
        sc = makeSc(31, 2, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        CHECK(le32(call.outData[0] + 24) == 0100444u && le32(call.outData[0] + 28) == 1);
        CHECK((uint64_t)le32(call.outData[0] + 40) == (uint64_t)(sizeof(configData) - 1));
        uint32_t exOut[1] = { 1 };
        bn = makeRpcBlob(blob, sizeof(blob), 22, ins2, 2, exOut, 1);
        sc = makeSc(22, 2, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK && call.outData[0][0] == 1);
        ins2[1].p = (const uint8_t *)"/vendor/etc/sensors/nope";
        ins2[1].n = (uint32_t)strlen("/vendor/etc/sensors/nope") + 1;
        bn = makeRpcBlob(blob, sizeof(blob), 22, ins2, 2, exOut, 1);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK && call.outData[0][0] == 0);

        /* Close the file. */
        bn = makeRpcBlob(blob, sizeof(blob), 3, &pin, 1, 0, 0);
        sc = makeSc(3, 1, 0);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        /* Reading a closed fd fails. */
        RpcIn rin2 = { req, 8 };
        uint32_t readOut2[2] = { 8, 4 };
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin2, 1, readOut2, 2);
        sc = makeSc(4, 1, 2);
        CHECK(snsRpcUnpack(blob, bn, sc, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EBADPARM);
    }

    /* Write/path-traversal fail-closed tests. */
    {
        uint8_t in0[4] = { 0, 0, 0, 0 };
        RpcIn ins[3];
        uint32_t outCaps[1] = { 4 };
        ins[0].p = in0; ins[0].n = 4;
        ins[1].p = (const uint8_t *)"/vendor/etc/sensors/config.json";
        ins[1].n = (uint32_t)strlen((const char *)ins[1].p) + 1;
        uint32_t refusedBefore = rpc.refused;
        put32(in0, 0);
        const char *modes[] = { "w", "wb", "a", "r+", "w+" };
        for (uint32_t i = 0; i < 5; ++i) {
            ins[2].p = (const uint8_t *)modes[i];
            ins[2].n = (uint32_t)strlen(modes[i]) + 1;
            uint32_t bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
            uint32_t sc2 = makeSc(0, 3, 1);
            SnsRpcCall call;
            CHECK(snsRpcUnpack(blob, bn, sc2, answer, sizeof(answer), &call) == SNS_RPC_OK);
            CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EUNSUPPORTED);
        }
        CHECK(rpc.refused >= refusedBefore + 5);
        /* Write methods are refused fail-closed. */
        const uint32_t writeMethods[] = { 5, 17, 18, 24, 29, 30 };
        for (uint32_t i = 0; i < 6; ++i) {
            uint32_t bn = makeRpcBlob(blob, sizeof(blob), writeMethods[i], ins, 1, 0, 0);
            uint32_t sc2 = makeSc(writeMethods[i], 1, 0);
            SnsRpcCall call;
            CHECK(snsRpcUnpack(blob, bn, sc2, answer, sizeof(answer), &call) == SNS_RPC_OK);
            CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EUNSUPPORTED);
        }
        /* Method ids above 31 travel as method 31 with the id in the first word. */
        const uint32_t highMethods[] = { 32, 33 };
        for (uint32_t i = 0; i < 2; ++i) {
            uint8_t idBuf[4];
            put32(idBuf, highMethods[i]);
            RpcIn one = { idBuf, 4 };
            uint32_t bn = makeRpcBlob(blob, sizeof(blob), 31, &one, 1, 0, 0);
            uint32_t sc2 = makeSc(31, 1, 0);
            SnsRpcCall call;
            CHECK(snsRpcUnpack(blob, bn, sc2, answer, sizeof(answer), &call) == SNS_RPC_OK);
            CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EUNSUPPORTED);
        }
        /* Traversal path rejected even with read mode. */
        const char *evil = "/vendor/../etc/passwd";
        ins[1].p = (const uint8_t *)evil;
        ins[1].n = (uint32_t)strlen(evil) + 1;
        ins[2].p = (const uint8_t *)"r"; ins[2].n = 2;
        uint32_t bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
        uint32_t sc2 = makeSc(0, 3, 1);
        SnsRpcCall call;
        CHECK(snsRpcUnpack(blob, bn, sc2, answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EFAILED);

        /* Asked more than the out buffer -> EBADPARM. */
        uint8_t req[8];
        put32(req, 16);
        put32(req + 4, 100);
        RpcIn rin = { req, 8 };
        uint32_t readOut[2] = { 8, 4 };
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin, 1, readOut, 2);
        CHECK(snsRpcUnpack(blob, bn, makeSc(4, 1, 2), answer, sizeof(answer), &call) == SNS_RPC_OK);
        /* fd 16 may be closed now; open a new one first */
        ins[1].p = (const uint8_t *)"/vendor/etc/sensors/accel_cal.bin";
        ins[1].n = (uint32_t)strlen((const char *)ins[1].p) + 1;
        ins[2].p = (const uint8_t *)"r"; ins[2].n = 2;
        bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
        CHECK(snsRpcUnpack(blob, bn, makeSc(0, 3, 1), answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_OK);
        put32(req, le32(call.outData[0]));
        bn = makeRpcBlob(blob, sizeof(blob), 4, &rin, 1, readOut, 2);
        CHECK(snsRpcUnpack(blob, bn, makeSc(4, 1, 2), answer, sizeof(answer), &call) == SNS_RPC_OK);
        CHECK(snsRpcServe(&rpc, &call) == SNS_RPC_EBADPARM);
    }

    /* Unpack framing bounds. */
    {
        SnsRpcCall call;
        uint8_t tiny[8] = { 0 };
        CHECK(snsRpcUnpack(tiny, 2, makeSc(0, 1, 0), answer, sizeof(answer), &call) ==
              SNS_RPC_EBADPARM);
        uint8_t badLen[4];
        put32(badLen, 1000);
        CHECK(snsRpcUnpack(badLen, 4, makeSc(0, 1, 0), answer, sizeof(answer), &call) ==
              SNS_RPC_EBADPARM);
        CHECK(snsRpcUnpack(tiny, sizeof(tiny), makeSc(0, 9, 0), answer, sizeof(answer), &call) ==
              SNS_RPC_EBADPARM);
        {
            uint8_t olen[4];
            put32(olen, 4);
            CHECK(snsRpcUnpack(olen, sizeof(olen), makeSc(0, 0, 1), answer, 1, &call) ==
                  SNS_RPC_ENOMEMORY);
        }
    }
}

/* =====================================================================================
 * Governor / ALS / orientation / rotation tests
 * ===================================================================================== */

static AdspHealthSnapshot healthySnapshot(void)
{
    AdspHealthSnapshot h;
    memset(&h, 0, sizeof(h));
    h.version = ADSP_CONTRACT_VERSION;
    h.stage = DRV_STAGE_ACTIVE;
    h.dspUp = (BOOL)1;
    h.chargerPdState = ADSP_CHARGER_PD_UP;
    h.chargerGeneration = 1;
    h.linkGeneration = 1;
    return h;
}

static void testGovernor(void)
{
    SnsGovernorConfig cfg;
    SnsGovernor g;
    AdspHealthSnapshot h = healthySnapshot();
    snsGovernorDefaults(&cfg);
    CHECK(cfg.settleMs == 20000u && cfg.backoffFirstMs == 1000u &&
          cfg.backoffMaxMs == 64000u && cfg.bucket == 8u && cfg.refillPerSec == 4u &&
          cfg.allowWithoutCharger == 0);

    /* Charger-first admission + settle. */
    snsGovernorInit(&g, &cfg);
    h.chargerPdState = 0;
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_WAIT);
    h.chargerPdState = ADSP_CHARGER_PD_UP;
    CHECK(snsGovernorObserve(&g, &h, 100) == SNS_GUARD_WAIT);
    CHECK(snsGovernorObserve(&g, &h, 20100) == SNS_GUARD_RUN);
    CHECK(g.started != 0);
    CHECK(snsGovernorMayRequest(&g, 20100) != 0); /* first token */

    /* Token bucket: bucket=2, refill 1/s. */
    cfg.settleMs = 0;
    cfg.bucket = 2;
    cfg.refillPerSec = 1;
    snsGovernorInit(&g, &cfg);
    h = healthySnapshot();
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    CHECK(snsGovernorMayRequest(&g, 0) != 0);
    CHECK(snsGovernorMayRequest(&g, 0) != 0);
    CHECK(snsGovernorMayRequest(&g, 0) == 0);
    CHECK(snsGovernorMayRequest(&g, 1000) != 0); /* one refilled */
    CHECK(snsGovernorMayRequest(&g, 1000) == 0);

    /* Exponential backoff, success resets. */
    snsGovernorInit(&g, &cfg);
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    CHECK(snsGovernorMayRequest(&g, 0) != 0);
    snsGovernorResult(&g, 0, 10);
    CHECK(g.state == SNS_GUARD_BACKOFF && g.backoffMs == 1000u);
    CHECK(snsGovernorMayRequest(&g, 10) == 0);
    CHECK(snsGovernorObserve(&g, &h, 500) == SNS_GUARD_BACKOFF);
    CHECK(snsGovernorObserve(&g, &h, 1010) == SNS_GUARD_RUN);
    CHECK(snsGovernorMayRequest(&g, 1010) != 0);
    snsGovernorResult(&g, 0, 1020);
    CHECK(g.state == SNS_GUARD_BACKOFF && g.backoffMs == 2000u);
    snsGovernorResult(&g, 1, 2000);
    CHECK(g.state == SNS_GUARD_RUN && g.backoffMs == 0u);

    /* Single strike: fatal / crash / dsp down / version / fatalReports. */
    snsGovernorInit(&g, &cfg);
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    AdspHealthSnapshot bad = h;
    bad.fatal = (BOOL)1;
    CHECK(snsGovernorObserve(&g, &bad, 10) == SNS_GUARD_OFF);
    CHECK(g.latched != 0 && g.reason == SNS_GUARD_REASON_FATAL);
    CHECK(snsGovernorObserve(&g, &h, 20) == SNS_GUARD_OFF);
    CHECK(snsGovernorServeFiles(&g) == 0);

    snsGovernorInit(&g, &cfg);
    bad = healthySnapshot();
    strcpy(bad.crashReason, "qsh_process crashed");
    CHECK(snsGovernorObserve(&g, &bad, 0) == SNS_GUARD_OFF &&
          g.reason == SNS_GUARD_REASON_CRASH);

    snsGovernorInit(&g, &cfg);
    bad = healthySnapshot();
    bad.dspUp = (BOOL)0;
    CHECK(snsGovernorObserve(&g, &bad, 0) == SNS_GUARD_OFF &&
          g.reason == SNS_GUARD_REASON_FATAL);
    CHECK(adspHealthIsUsable(&bad) == 0);

    snsGovernorInit(&g, &cfg);
    bad = healthySnapshot();
    bad.fatalReports = 1u;
    CHECK(snsGovernorObserve(&g, &bad, 0) == SNS_GUARD_OFF);

    snsGovernorInit(&g, &cfg);
    bad = healthySnapshot();
    bad.version = ADSP_CONTRACT_VERSION + 1u;
    CHECK(snsGovernorObserve(&g, &bad, 0) == SNS_GUARD_OFF);

    /* Generation jumps latch for the rest of the boot. */
    snsGovernorInit(&g, &cfg);
    h = healthySnapshot();
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    h.chargerGeneration = 2;
    CHECK(snsGovernorObserve(&g, &h, 10) == SNS_GUARD_OFF &&
          g.reason == SNS_GUARD_REASON_GENERATION);
    h = healthySnapshot();
    CHECK(snsGovernorObserve(&g, &h, 20) == SNS_GUARD_OFF);

    snsGovernorInit(&g, &cfg);
    h = healthySnapshot();
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    h.linkGeneration = 9;
    CHECK(snsGovernorObserve(&g, &h, 10) == SNS_GUARD_OFF &&
          g.reason == SNS_GUARD_REASON_GENERATION);

    /* Charger domain drop after start is also a strike. */
    snsGovernorInit(&g, &cfg);
    h = healthySnapshot();
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    h.chargerPdState = 0;
    CHECK(snsGovernorObserve(&g, &h, 10) == SNS_GUARD_OFF &&
          g.reason == SNS_GUARD_REASON_CHARGER);

    /* Explicit policy flag admits without charger state. */
    cfg.allowWithoutCharger = (BOOL)1;
    snsGovernorInit(&g, &cfg);
    h = healthySnapshot();
    h.chargerPdState = 0;
    CHECK(snsGovernorObserve(&g, &h, 0) == SNS_GUARD_RUN);
    CHECK(snsGuardStateName(SNS_GUARD_RUN) != 0 && snsGuardReasonName(SNS_GUARD_REASON_GENERATION) != 0);

    snsGovernorInit(&g, &cfg);
    snsGovernorDisable(&g);
    CHECK(g.state == SNS_GUARD_OFF && g.reason == SNS_GUARD_REASON_DISABLED);
}

static void testAls(void)
{
    CHECK(snsAlsCurvePermille(0) == 40u);
    CHECK(snsAlsCurvePermille(5) == 60u);
    CHECK(snsAlsCurvePermille(20) == 110u);
    CHECK(snsAlsCurvePermille(100) == 240u);
    CHECK(snsAlsCurvePermille(10) == 77u);
    CHECK(snsAlsCurvePermille(10000) == 1000u);
    CHECK(snsAlsCurvePermille(100000) == 1000u);
    CHECK(snsAlsEndLux() == 10000u);
    /* Monotonic. */
    {
        uint32_t prev = 0;
        for (uint32_t l = 0; l <= 10000; l += 137) {
            uint32_t t = snsAlsCurvePermille(l);
            CHECK(t >= prev);
            prev = t;
        }
    }

    SnsAls a;
    snsAlsInit(&a);
    CHECK(snsAlsStep(&a, 0, 0, 0) == -1);
    CHECK(snsAlsStep(&a, 1, 300000, 0) == 370); /* 300 lux */
    CHECK(snsAlsStep(&a, 1, 300000, 100) == -1);
    CHECK(snsAlsStep(&a, 0, 0, 200) == -1);
    /* Brighter goal moves by >= 30 permille; smoothing is gradual. */
    int32_t v = snsAlsStep(&a, 1, 1000000, 300);
    CHECK(v > 370 && v < 574);
    v = snsAlsStep(&a, 0, 0, 600);
    CHECK(v > 370 && v < 574);
    CHECK(snsAlsStep(&a, 0, 0, 650) == -1); /* 250 ms cadence */
    CHECK(snsAlsStep(&a, 0, 0, 700) == -1);
    int32_t last = v;
    for (uint64_t t = 900; t <= 30000; t += 250) {
        int32_t x = snsAlsStep(&a, 0, 0, t);
        if (x >= 0) {
            last = x;
        }
    }
    CHECK(last == 574);

    /* 0 lux is valid darkness and smooths down with the slower time constant. */
    snsAlsInit(&a);
    CHECK(snsAlsStep(&a, 1, 1000000, 0) == 574);
    CHECK(snsAlsStep(&a, 1, 0, 10) == -1);
    v = snsAlsStep(&a, 0, 0, 260);
    CHECK(v > 300 && v < 574); /* slow decay after 250 ms, not a jump */
    last = v;
    for (uint64_t t = 500; t <= 60000; t += 250) {
        int32_t x = snsAlsStep(&a, 0, 0, t);
        if (x >= 0) {
            last = x;
        }
    }
    CHECK(last == 40);

    /* Hysteresis: a < 30 permille target change does not move the goal. */
    snsAlsInit(&a);
    CHECK(snsAlsStep(&a, 1, 300000, 0) == 370);
    CHECK(snsAlsStep(&a, 1, 330000, 10) == -1); /* target 385, diff 15 */
    last = 370;
    for (uint64_t t = 260; t <= 10000; t += 250) {
        int32_t x = snsAlsStep(&a, 0, 0, t);
        if (x >= 0) {
            last = x;
        }
    }
    CHECK(last == 370);
    v = snsAlsStep(&a, 1, 500000, 10100); /* target 450, diff 80 */
    CHECK(v > 370 && v < 450);
    for (uint64_t t = 10400; t <= 30000; t += 250) {
        int32_t x = snsAlsStep(&a, 0, 0, t);
        if (x >= 0) {
            last = x;
        }
    }
    CHECK(last == 450);
}

static void testFixedAndAxes(void)
{
    CHECK(snsRateBits(1) == 0x3F800000u);
    CHECK(snsRateBits(10) == 0x41200000u);
    CHECK(snsRateBits(25) == 0x41C80000u);
    CHECK(snsRateBits(100) == 0x42C80000u);
    CHECK(snsRateBits(0) == 0u);
    CHECK(snsFloatToMilli(fbits(300.0f)) == 300000);
    CHECK(snsFloatToMilli(fbits(1.5f)) == 1500);
    CHECK(snsFloatToMilli(fbits(-1.5f)) == -1500);
    CHECK(snsFloatToMilli(0x7FC00000u) == 0); /* NaN */
    CHECK(snsFloatToMilli(0x7F800000u) == 2147483647); /* +inf saturates */
    CHECK(snsAccelToFixed16(fbits(9.80665f)) == -65536);
    CHECK(snsAccelToFixed16(fbits(-9.80665f)) == 65536);

    SnsAxes accel, gyro, mag;
    snsAxesIdentity(&accel);
    CHECK(snsAxesValid(&accel));
    CHECK(snsAxesParse("a+y+x+z", &accel, &gyro, &mag));
    CHECK(accel.src[0] == 1 && accel.src[1] == 0 && accel.src[2] == 2);
    CHECK(accel.neg[0] == 0 && accel.neg[1] == 0 && accel.neg[2] == 0);
    CHECK(snsAxesParse("a+y+x+z,g+x+y+z", &accel, &gyro, &mag));
    CHECK(gyro.src[0] == 0 && gyro.src[1] == 1 && gyro.src[2] == 2);
    char text[7];
    snsAxesText(&accel, text);
    CHECK(strcmp(text, "+y+x+z") == 0);
    CHECK(snsAxesParse("a+x+x+z", &accel, &gyro, &mag) == 0);
    CHECK(snsAxesParse("x+y+x+z", &accel, &gyro, &mag) == 0);
    CHECK(snsAxesParse("a+y+x+", &accel, &gyro, &mag) == 0);
    CHECK(snsAxesParse("", &accel, &gyro, &mag) == 0);
    CHECK(snsAxesParse(0, &accel, &gyro, &mag) == 0);
    int32_t in[3] = { 100, 200, 300 };
    int32_t out[3] = { 0, 0, 0 };
    CHECK(snsAxesParse("a+y+x+z", &accel, &gyro, &mag));
    snsAxesApply(&accel, in, out);
    CHECK(out[0] == 200 && out[1] == 100 && out[2] == 300);
}

static void testOrientationAndRotation(void)
{
    SnsAxes accel, gyro, mag;
    CHECK(snsAxesParse("a+y+x+z", &accel, &gyro, &mag));
    const uint32_t g = fbits(9.80665f);
    const uint32_t z = 0u;
    const uint32_t xs[3] = { g, z, z }; /* raw +x -> mapped y = -g -> TOP */
    const uint32_t ys[3] = { z, g, z }; /* raw +y -> mapped x = -g -> LEFT */
    const uint32_t mx[3] = { 0x80000000u | g, z, z }; /* raw -x -> BOTTOM */
    const uint32_t my[3] = { z, 0x80000000u | g, z }; /* raw -y -> RIGHT */
    const uint32_t up[3] = { z, z, g };   /* raw +z -> face up */
    const uint32_t down[3] = { z, z, 0x80000000u | g }; /* raw -z -> face down */

    SnsOrient o;
    snsOrientInit(&o);
    CHECK(o.edge == SNS_EDGE_NONE);
    CHECK(snsOrientSample(&o, &accel, xs, 0) == -1);
    CHECK(snsOrientSample(&o, &accel, xs, 100) == -1);
    CHECK(snsOrientSample(&o, &accel, xs, 250) == SNS_EDGE_TOP);
    CHECK(o.edge == SNS_EDGE_TOP && o.state == SNS_STATE_PORTRAIT);

    /* Flat/face-up keeps the previous edge. */
    CHECK(snsOrientSample(&o, &accel, up, 300) == -1);
    CHECK(snsOrientSample(&o, &accel, up, 550) == -1);
    CHECK(o.state == SNS_STATE_FACE_UP && o.edge == SNS_EDGE_TOP);
    CHECK(snsOrientSample(&o, &accel, down, 600) == -1);
    CHECK(snsOrientSample(&o, &accel, down, 850) == -1);
    CHECK(o.state == SNS_STATE_FACE_DOWN && o.edge == SNS_EDGE_TOP);

    /* Recovering the same edge is a no-op. */
    CHECK(snsOrientSample(&o, &accel, xs, 900) == -1);
    CHECK(snsOrientSample(&o, &accel, xs, 1150) == -1);
    CHECK(o.edge == SNS_EDGE_TOP);

    /* All four edges. */
    CHECK(snsOrientSample(&o, &accel, ys, 1200) == -1);
    CHECK(snsOrientSample(&o, &accel, ys, 1450) == SNS_EDGE_LEFT);
    CHECK(snsOrientSample(&o, &accel, mx, 1500) == -1);
    CHECK(snsOrientSample(&o, &accel, mx, 1750) == SNS_EDGE_BOTTOM);
    CHECK(snsOrientSample(&o, &accel, my, 1800) == -1);
    CHECK(snsOrientSample(&o, &accel, my, 2050) == SNS_EDGE_RIGHT);
    CHECK(o.edge == SNS_EDGE_RIGHT);

    /* Diagonal deadband: equal axes keep the current edge. */
    {
        const uint32_t diag[3] = { 0x80000000u | fbits(6.9f),
                                   0x80000000u | fbits(6.9f), z };
        CHECK(snsOrientSample(&o, &accel, diag, 2100) == -1);
        CHECK(snsOrientSample(&o, &accel, diag, 2400) == -1);
        CHECK(o.state == SNS_STATE_LANDSCAPE_RIGHT && o.edge == SNS_EDGE_RIGHT);
    }
    /* A clear diagonal crossing (1.3x margin) changes after dwell. */
    {
        const uint32_t lead[3] = { 0x80000000u | fbits(9.0f),
                                   0x80000000u | fbits(2.0f), z };
        CHECK(snsOrientSample(&o, &accel, lead, 2500) == -1);
        CHECK(snsOrientSample(&o, &accel, lead, 2750) == SNS_EDGE_BOTTOM);
    }
    /* Shake / invalid samples are refused. */
    {
        uint32_t shake[3] = { fbits(25.0f), fbits(25.0f), z };
        CHECK(snsOrientSample(&o, &accel, shake, 2800) == -1);
        CHECK(snsOrientSample(&o, &accel, shake, 3100) == -1);
        uint32_t nanv[3] = { 0x7FC00000u, z, z };
        CHECK(snsOrientSample(&o, &accel, nanv, 3200) == -1);
        CHECK(o.candidate == o.state);
    }

    /* Rotation: settle, min interval, cover/hall lock. */
    SnsRotationConfig rc;
    SnsRotation r;
    snsRotationDefaults(&rc);
    CHECK(rc.degrees[0] == 0 && rc.degrees[1] == 90 && rc.degrees[2] == 180 &&
          rc.degrees[3] == 270 && rc.settleMs == 600 && rc.minIntervalMs == 1000);
    snsRotationInit(&r);
    CHECK(r.rotation == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 0) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 599) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 600) == 90);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 0, 700) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 0, 1299) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 0, 1300) == -1); /* min interval */
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 0, 1600) == 270);
    /* Attach locks normal landscape and resets the edge. */
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 1, 0, 0, 1700) == 0);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 1, 0, 0, 1800) == -1);
    CHECK(r.edge == SNS_EDGE_NONE);
    /* Hall closed also locks normal landscape. */
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 1, 0, 1900) == -1);
    r.rotation = 90;
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 1, 0, 2000) == 0);
    /* Detach needs a fresh settle + min interval. */
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 2100) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 2700) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_LEFT, 0, 0, 0, 3100) == 90);
    /* Locked user rotation holds. */
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 1, 3200) == -1);
    CHECK(snsRotationStep(&r, &rc, SNS_EDGE_RIGHT, 0, 0, 1, 4000) == -1);
}

/* =====================================================================================
 * Driver staged tests
 * ===================================================================================== */

alignas(4) static uint8_t gSmmu[0x100000];
static uint64_t gNow;
static uint8_t gPack[1024];
static uint32_t gPackSize;
static uint8_t gFrames[16][300];
static uint32_t gFrameLen[16];
static uint32_t gFrameCount;

static uint64_t testNow(VOID *ctx)
{
    (VOID)ctx;
    return gNow;
}

static BOOL testSend(VOID *ctx, const UINT8 *data, UINT32 length)
{
    (VOID)ctx;
    if (gFrameCount >= 16u || length > 300u) {
        return (BOOL)0;
    }
    memcpy(gFrames[gFrameCount], data, length);
    gFrameLen[gFrameCount] = length;
    ++gFrameCount;
    return (BOOL)1;
}

static void seedSmmu(void)
{
    memset(gSmmu, 0, sizeof(gSmmu));
    put32(gSmmu + 0x20, (1u << 30) | 8u); /* S1TS + 8 SMR groups */
    put32(gSmmu + 0x24, 4u);              /* 4 context banks, 2 table pages */
    put32(gSmmu + 0x28, 1u << 12);        /* 4 KiB pages */
    /* Stream A (0x1003): existing exact SMR, S2CR bypass. */
    put32(gSmmu + 0x800 + 4 * 2, 0x80000000u | SNS_STREAM_A);
    put32(gSmmu + 0xC00 + 4 * 2, (1u << 16) | 0u);
    /* Stream B (0x1043): existing exact SMR -> bypass bank 1 (M=0, VA64). */
    put32(gSmmu + 0x800 + 4 * 5, 0x80000000u | SNS_STREAM_B);
    put32(gSmmu + 0xC00 + 4 * 5, 1u);
    put32(gSmmu + (2 + 1) * 4096, 0u);
    put32(gSmmu + 0x1800 + 4 * 1, 1u);
    put32(gSmmu + 0x1000 + 4 * 1, 0x00010000u);
}

static void seedPack(void)
{
    static const uint8_t calData[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const char configData[] = "{\"a\":1}";
    TestFile files[3];
    files[0].name = "/vendor/etc/sensors";
    files[0].data = 0; files[0].size = 0; files[0].flags = SNS_PACK_DIRECTORY;
    files[1].name = "/vendor/etc/sensors/accel_cal.bin";
    files[1].data = calData; files[1].size = sizeof(calData); files[1].flags = 0;
    files[2].name = "/vendor/etc/sensors/config.json";
    files[2].data = (const uint8_t *)configData; files[2].size = sizeof(configData) - 1;
    files[2].flags = 0;
    gPackSize = makePack(gPack, sizeof(gPack), files, 3);
}

static SensorsPlatformOps baseOps(void)
{
    SensorsPlatformOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = &gNow;
    ops.nowMs = &testNow;
    ops.smmuBase = gSmmu;
    ops.smmuSize = sizeof(gSmmu);
    return ops;
}

static void setGuardFast(void)
{
    SnsGovernorConfig cfg;
    snsGovernorDefaults(&cfg);
    cfg.settleMs = 0;
    cfg.backoffFirstMs = 10;
    cfg.backoffMaxMs = 100;
    sensors_configure_guard(&cfg);
}

static void testDriverStages(void)
{
    SensorsPlatformOps ops;
    SensorsState st;
    SensorsSurvey survey;

    /* Stage 0: inert, zero activity. */
    bootArgsStoreReset();
    gNow = 0;
    gFrameCount = 0;
    ops = baseOps();
    sensors_bind_ops(&ops);
    CHECK(sensors_init() == TRUE);
    CHECK(sensors_stage() == DRV_STAGE_INERT);
    CHECK(sensors_bringup_step() == 0);
    CHECK(sensors_poll() == FALSE);
    CHECK(sensors_survey(&survey) == FALSE);
    CHECK(sensors_get_state(&st) == TRUE && st.stage == DRV_STAGE_INERT);
    memset(gFrames, 0, sizeof(gFrames));

    /* Stage 1 survey: arena, streams, read-only (zero writes). */
    seedSmmu();
    {
        static uint8_t before[sizeof(gSmmu)];
        memcpy(before, gSmmu, sizeof(gSmmu));
        bootArgsStoreInit("piano-sensors=1", "");
        ops = baseOps();
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE);
        CHECK(sensors_stage() == DRV_STAGE_SURVEY);
        CHECK(sensors_bringup_step() == 1);
        CHECK(sensors_get_state(&st) == TRUE);
        CHECK(st.smmuValid != 0 && st.packValid == 0);
        CHECK(sensors_survey(&survey) == TRUE);
        CHECK(survey.valid && survey.arenaValid && survey.smmuValid);
        CHECK(survey.stream[0].found && survey.stream[0].keep &&
              survey.stream[0].sid == SNS_STREAM_A && survey.stream[0].mask == SNS_STREAM_A_MASK);
        CHECK(survey.stream[1].found && survey.stream[1].keep &&
              survey.stream[1].sid == SNS_STREAM_B && survey.stream[1].mask == SNS_STREAM_B_MASK);
        CHECK(survey.stream[0].needsBypass == 0 && survey.stream[1].needsBypass == 0);
        CHECK(survey.blockedWrites == 0);
        CHECK(survey.arenaPa == SNS_ARENA_BASE && survey.arenaSize == SNS_ARENA_SIZE);
        CHECK(survey.guardState == SNS_GUARD_WAIT);
        CHECK(memcmp(before, gSmmu, sizeof(gSmmu)) == 0);
        CHECK(sensors_poll() == TRUE);
    }

    /* SMMU bypass planning (read-only): fault entry -> plan a free bank. */
    {
        seedSmmu();
        put32(gSmmu + 0xC00 + 4 * 2, 2u << 16); /* S2CR fault */
        bootArgsStoreInit("piano-sensors=1", "");
        ops = baseOps();
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE);
        CHECK(sensors_survey(&survey) == TRUE);
        CHECK(survey.stream[0].found && survey.stream[0].needsBypass != 0 &&
              survey.stream[0].keep == 0 && survey.stream[0].bank == 2u);
        put32(gSmmu + 0xC00 + 4 * 2, (1u << 16));
    }

    /* Arena bounds rejection. */
    {
        bootArgsStoreInit("piano-sensors=1", "");
        ops = baseOps();
        ops.arenaSize = 0x5000000u; /* beyond the 70 MiB DSP memory slice */
        ops.arenaPa = SNS_ARENA_SLICE_BASE;
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == FALSE);
        CHECK(sensors_bringup_step() == 0);
        CHECK(sensors_get_state(&st) == TRUE && st.stage == DRV_STAGE_SURVEY);
        CHECK(sensors_survey(&survey) == FALSE && !survey.arenaValid);

        ops = baseOps();
        ops.arenaPa = 0x100000000ull - 0x1000ull; /* overflow / above 4 GiB */
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == FALSE);

        ops = baseOps();
        ops.arenaSize = 0x7FF001u; /* not page aligned */
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == FALSE);
    }

    /* SMMU geometry rejection (no S1TS). */
    {
        seedSmmu();
        put32(gSmmu + 0x20, 8u);
        bootArgsStoreInit("piano-sensors=1", "");
        ops = baseOps();
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == FALSE);
        seedSmmu();
    }

    /* Stage 2: pack listener. */
    seedSmmu();
    seedPack();
    CHECK(gPackSize > 0);
    {
        uint8_t before[sizeof(gPack)];
        memcpy(before, gPack, sizeof(gPack));
        bootArgsStoreInit("piano-sensors=2", "");
        ops = baseOps();
        ops.pack = gPack;
        ops.packSize = gPackSize;
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE);
        CHECK(sensors_bringup_step() == 2);
        CHECK(sensors_get_state(&st) == TRUE && st.packValid != 0 && st.packEntries == 3 &&
              st.packSize == gPackSize);
        CHECK(sensors_survey(&survey) == TRUE && survey.packPresent && survey.packValid &&
              survey.packEntries == 3);
        /* Serve an apps_std fopen through the driver's read-only dispatch. */
        uint8_t blob[256];
        uint8_t answer[256];
        uint8_t in0[4] = { 0, 0, 0, 0 };
        const char *path = "/vendor/etc/sensors/config.json";
        const char *mode = "r";
        RpcIn ins[3];
        ins[0].p = in0; ins[0].n = 4;
        ins[1].p = (const uint8_t *)path; ins[1].n = (uint32_t)strlen(path) + 1;
        ins[2].p = (const uint8_t *)mode; ins[2].n = 2;
        uint32_t outCaps[1] = { 4 };
        uint32_t bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
        uint32_t ansLen = 0;
        int rc = sensors_rpc_dispatch(blob, bn, makeSc(0, 3, 1), answer, sizeof(answer), &ansLen);
        CHECK(rc == SNS_RPC_OK && ansLen == 12 && le32(answer + 8) >= 16u);
        /* Write mode through the driver is refused fail-closed. */
        ins[2].p = (const uint8_t *)"w"; ins[2].n = 2;
        bn = makeRpcBlob(blob, sizeof(blob), 0, ins, 3, outCaps, 1);
        rc = sensors_rpc_dispatch(blob, bn, makeSc(0, 3, 1), answer, sizeof(answer), &ansLen);
        CHECK(rc == SNS_RPC_EUNSUPPORTED && ansLen == 0);
        CHECK(memcmp(before, gPack, sizeof(gPack)) == 0);
        CHECK(sensors_get_state(&st) == TRUE && st.rpcCalls >= 2 && st.rpcOpens == 1 &&
              st.rpcRefused >= 1);
    }

    /* Malformed pack fails closed at stage 2. */
    {
        uint8_t bad[1024];
        memcpy(bad, gPack, gPackSize);
        bad[0] = 'X';
        bootArgsStoreInit("piano-sensors=2", "");
        ops = baseOps();
        ops.pack = bad;
        ops.packSize = gPackSize;
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == FALSE);
        CHECK(sensors_bringup_step() == 1);
        CHECK(sensors_get_state(&st) == TRUE && st.packValid == 0);
    }

    /* Stage 3: SNS lifecycle, ALS, orientation, cover lock, sleep, strike. */
    {
        static const SnsSuid lightSuid = { 0x1111222233334444ull, 0x5555666677778888ull };
        static const SnsSuid accelSuid = { 0x9999aaaabbbbccccull, 0xddddeeeeffff0001ull };
        bootArgsStoreInit("piano-sensors=3 piano-sensors-rate=25", "");
        setGuardFast();
        ops = baseOps();
        ops.pack = gPack;
        ops.packSize = gPackSize;
        ops.snsSend = &testSend;
        sensors_bind_ops(&ops);
        gNow = 1000;
        gFrameCount = 0;
        CHECK(sensors_init() == TRUE);
        CHECK(sensors_bringup_step() == 2);
        CHECK(sensors_rate_hz() == 25u);
        CHECK(sensors_get_state(&st) == TRUE && st.guardState == SNS_GUARD_WAIT &&
              st.snsState == SNS_SNS_WAIT_GUARD);

        AdspHealthSnapshot health = healthySnapshot();
        CHECK(sensors_set_health(&health) == TRUE);
        CHECK(sensors_get_state(&st) == TRUE && st.guardState == SNS_GUARD_RUN &&
              st.healthy != 0);
        CHECK(sensors_poll() == TRUE);
        CHECK(sensors_bringup_step() == 3);
        CHECK(gFrameCount == 2);
        {
            DecodedReq r0, r1;
            CHECK(decodeClientRequest(gFrames[0], gFrameLen[0], &r0));
            CHECK(decodeClientRequest(gFrames[1], gFrameLen[1], &r1));
            CHECK(r0.msgId == SNS_MSG_SUID_REQ && r1.msgId == SNS_MSG_SUID_REQ);
            CHECK(snsSuidEqual(&r0.suid, &kSnsSuidLookup) &&
                  snsSuidEqual(&r1.suid, &kSnsSuidLookup));
            /* data types requested: ambient_light and accel (order per channel table). */
            CHECK((strstr((const char *)r0.payload, "ambient_light") != 0 ||
                   strstr((const char *)r1.payload, "ambient_light") != 0));
            CHECK((strstr((const char *)r0.payload, "accel") != 0 ||
                   strstr((const char *)r1.payload, "accel") != 0));
        }

        /* Feed SUID events for both sensors. */
        uint8_t payload[128], events[256], frame[512];
        uint32_t pn = buildSuidPayload(payload, sizeof(payload), "ambient_light", &lightSuid);
        uint32_t en = buildEventsMessage(events, sizeof(events), &kSnsSuidLookup,
                                         SNS_MSG_SUID_EVENT, payload, pn);
        uint32_t fn = buildReportFrame(frame, sizeof(frame), 0x21, 0, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        pn = buildSuidPayload(payload, sizeof(payload), "accel", &accelSuid);
        en = buildEventsMessage(events, sizeof(events), &kSnsSuidLookup,
                                SNS_MSG_SUID_EVENT, payload, pn);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 1, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        uint32_t framesBefore = gFrameCount;
        CHECK(sensors_poll() == TRUE);
        CHECK(gFrameCount == framesBefore + 2);
        {
            DecodedReq r0, r1;
            CHECK(decodeClientRequest(gFrames[framesBefore], gFrameLen[framesBefore], &r0));
            CHECK(decodeClientRequest(gFrames[framesBefore + 1], gFrameLen[framesBefore + 1], &r1));
            CHECK(r0.msgId == SNS_MSG_ATTR_REQ && r1.msgId == SNS_MSG_ATTR_REQ);
            CHECK((snsSuidEqual(&r0.suid, &lightSuid) || snsSuidEqual(&r1.suid, &lightSuid)));
            CHECK((snsSuidEqual(&r0.suid, &accelSuid) || snsSuidEqual(&r1.suid, &accelSuid)));
        }
        CHECK(sensors_get_state(&st) == TRUE && st.snsState == SNS_SNS_ATTR);

        /* Feed attribute events (available = true) for both. */
        uint8_t ap[64];
        uint32_t an = buildAttrPayload(ap, sizeof(ap), SNS_ATTR_AVAILABLE, 5, 0, 1);
        en = buildEventsMessage(events, sizeof(events), &lightSuid,
                                SNS_MSG_ATTR_EVENT, ap, an);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 2, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        en = buildEventsMessage(events, sizeof(events), &accelSuid,
                                SNS_MSG_ATTR_EVENT, ap, an);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 3, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        framesBefore = gFrameCount;
        CHECK(sensors_poll() == TRUE);
        CHECK(gFrameCount == framesBefore + 2);
        {
            DecodedReq lightReq, accelReq;
            for (uint32_t i = framesBefore; i < gFrameCount; ++i) {
                DecodedReq r;
                CHECK(decodeClientRequest(gFrames[i], gFrameLen[i], &r));
                if (r.msgId == SNS_MSG_ON_CHANGE_CONFIG) {
                    lightReq = r;
                    CHECK(snsSuidEqual(&r.suid, &lightSuid) && r.payloadLen == 0);
                } else if (r.msgId == SNS_MSG_SENSOR_CONFIG) {
                    accelReq = r;
                    CHECK(snsSuidEqual(&r.suid, &accelSuid));
                } else {
                    CHECK(false);
                }
            }
            (void)accelReq;
        }
        CHECK(sensors_get_state(&st) == TRUE && st.snsState == SNS_SNS_STREAMING);
        /* Verify the accel stream requested the configured 25 Hz as float bits. */
        {
            bool found = false;
            for (uint32_t i = 0; i < gFrameCount; ++i) {
                DecodedReq r;
                if (!decodeClientRequest(gFrames[i], gFrameLen[i], &r)) {
                    continue;
                }
                if (r.msgId == SNS_MSG_SENSOR_CONFIG && r.payloadLen == 5 &&
                    r.payload[0] == 0x0d && le32(r.payload + 1) == 0x41C80000u) {
                    found = true;
                }
            }
            CHECK(found);
        }

        /* Light sample: 300 lux -> first target 370 permille immediately. */
        uint32_t values[3];
        values[0] = fbits(300.0f);
        pn = buildSensorPayload(payload, sizeof(payload), values, 1);
        en = buildEventsMessage(events, sizeof(events), &lightSuid, SNS_MSG_SENSOR_EVENT,
                                payload, pn);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 4, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE);
        CHECK(st.lightValid != 0 && st.milliLux == 300000 && st.targetValid != 0 &&
              st.lightTargetPermille == 370u);

        /* Target change is throttled by the 250 ms cadence. */
        gNow += 10;
        values[0] = fbits(500.0f);
        pn = buildSensorPayload(payload, sizeof(payload), values, 1);
        en = buildEventsMessage(events, sizeof(events), &lightSuid, SNS_MSG_SENSOR_EVENT,
                                payload, pn);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 5, true, 7, events, en);
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE && st.lightTargetPermille == 370u);
        gNow += 400;
        CHECK(sensors_poll() == TRUE);
        CHECK(sensors_get_state(&st) == TRUE && st.lightTargetPermille != 370u &&
              st.lightTargetPermille < 450u);

        /* Accelerometer samples: TOP edge after 250 ms dwell, rotation 0 after settle. */
        uint64_t t0 = gNow + 100;
        values[0] = fbits(9.80665f);
        values[1] = 0;
        values[2] = 0;
        pn = buildSensorPayload(payload, sizeof(payload), values, 3);
        en = buildEventsMessage(events, sizeof(events), &accelSuid, SNS_MSG_SENSOR_EVENT,
                                payload, pn);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 6, true, 7, events, en);
        gNow = t0;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        gNow = t0 + 150;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        gNow = t0 + 450;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE && st.edge == SNS_EDGE_TOP);
        gNow = t0 + 850;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        gNow = t0 + 1250;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE && st.rotation == 0);

        /* Rotate to LEFT (90 degrees), respecting settle + min interval. */
        values[0] = 0;
        values[1] = fbits(9.80665f);
        values[2] = 0;
        pn = buildSensorPayload(payload, sizeof(payload), values, 3);
        en = buildEventsMessage(events, sizeof(events), &accelSuid, SNS_MSG_SENSOR_EVENT,
                                payload, pn);
        fn = buildReportFrame(frame, sizeof(frame), 0x21, 7, true, 7, events, en);
        gNow = t0 + 1350;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        gNow = t0 + 1650;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE && st.edge == SNS_EDGE_LEFT);
        gNow = t0 + 2050;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        gNow = t0 + 2450;
        CHECK(sensors_sns_receive(frame, fn) >= 0);
        CHECK(sensors_get_state(&st) == TRUE && st.rotation == 90);

        /* Keyboard cover attach locks the normal landscape (0 degrees). */
        gNow = t0 + 2500;
        sensors_set_conditions((BOOL)1, (BOOL)0, (BOOL)0);
        CHECK(sensors_get_state(&st) == TRUE && st.attached != 0 && st.rotation == 0);
        gNow = t0 + 2600;
        sensors_set_conditions((BOOL)0, (BOOL)0, (BOOL)0);
        CHECK(sensors_get_state(&st) == TRUE && st.attached == 0);

        /* Sleep teardown sends disable requests and clears outputs. */
        framesBefore = gFrameCount;
        sensors_set_sleep((BOOL)1);
        CHECK(gFrameCount == framesBefore + 2);
        {
            bool sawDisable = false;
            for (uint32_t i = framesBefore; i < gFrameCount; ++i) {
                DecodedReq r;
                if (decodeClientRequest(gFrames[i], gFrameLen[i], &r) &&
                    r.msgId == SNS_MSG_DISABLE_REQ) {
                    sawDisable = true;
                }
            }
            CHECK(sawDisable);
        }
        CHECK(sensors_get_state(&st) == TRUE && st.asleep != 0 && st.lightValid == 0 &&
              st.targetValid == 0 && st.edge == SNS_EDGE_NONE && st.rotation == -1);
        /* Wake re-requests attributes. */
        framesBefore = gFrameCount;
        gNow = t0 + 3000;
        sensors_set_sleep((BOOL)0);
        CHECK(sensors_poll() == TRUE);
        CHECK(gFrameCount == framesBefore + 2);
        CHECK(sensors_get_state(&st) == TRUE && st.asleep == 0 && st.snsState == SNS_SNS_ATTR);

        /* Fatal health latches the boot strike; no further DSP requests. */
        AdspHealthSnapshot fatal = healthySnapshot();
        fatal.fatal = (BOOL)1;
        CHECK(sensors_set_health(&fatal) == FALSE);
        CHECK(sensors_get_state(&st) == TRUE && st.guardLatched != 0 &&
              st.guardState == SNS_GUARD_OFF && st.guardReason == SNS_GUARD_REASON_FATAL &&
              st.edge == SNS_EDGE_NONE && st.lightValid == 0);
        framesBefore = gFrameCount;
        CHECK(sensors_poll() == FALSE);
        CHECK(gFrameCount == framesBefore);
        CHECK(sensors_init() == FALSE); /* re-init cannot clear the latch */
        CHECK(sensors_get_state(&st) == TRUE && st.guardLatched != 0);
        /* RPC calls are answered at once with an error and touch nothing. */
        {
            uint8_t answer[64];
            uint32_t ansLen = 123;
            CHECK(sensors_rpc_dispatch(0, 0, 0, answer, sizeof(answer), &ansLen) ==
                  SNS_RPC_EUNSUPPORTED && ansLen == 0);
        }
        /* Explicit sensors_reset clears the latch. */
        sensors_reset();
        CHECK(sensors_stage() == DRV_STAGE_INERT);
        CHECK(sensors_get_state(&st) == FALSE && st.guardLatched == 0);
        CHECK(sensors_init() == TRUE);
        CHECK(sensors_get_state(&st) == TRUE && st.guardLatched == 0 &&
              st.guardState == SNS_GUARD_WAIT && st.step == 2);
    }

    /* Rate parameter default and clamp behavior. */
    {
        seedSmmu();
        bootArgsStoreInit("piano-sensors=1 piano-sensors-rate=77", "");
        ops = baseOps();
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE && sensors_rate_hz() == 77u);
        bootArgsStoreInit("piano-sensors=1 piano-sensors-rate=0", "");
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE && sensors_rate_hz() == 10u);
        bootArgsStoreInit("piano-sensors=1 piano-sensors-rate=101", "");
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE && sensors_rate_hz() == 10u);
        bootArgsStoreInit("piano-sensors=1 piano-sensors-rate=100", "");
        sensors_bind_ops(&ops);
        CHECK(sensors_init() == TRUE && sensors_rate_hz() == 100u);
    }

    /* Unbound ops: init refuses without a map. */
    bootArgsStoreInit("piano-sensors=1", "");
    sensors_bind_ops(0);
    CHECK(sensors_init() == FALSE);
}

int main(void)
{
    static_assert(SNS_SMMU_STREAM_COUNT == 2u, "two FastRPC streams");
    static_assert(SNS_QRTR_SERVICE == 400u, "QMI service 400");
    static_assert(SNS_FASTRPC_PD == 2u, "sensors protection domain");
    static_assert(SNS_CONTEXT_BANK == 3u, "compute-cb@3");
    static_assert(SNS_ARENA_BASE == 0x9EE00000ull && SNS_ARENA_SIZE == 0x00800000ull,
                  "sensors arena");
    static_assert(SNS_RATE_DEFAULT_HZ == 10u, "rate default");
    static_assert(SNS_STAGE_MAX == DRV_STAGE_ACTIVE, "stage ladder");
    CHECK(strcmp(SNS_FASTRPC_CHANNEL, "fastrpcglink-apps-dsp") == 0);
    CHECK(strcmp(SNS_ACCEL_AXES, "a+y+x+z") == 0);
    CHECK(strcmp(SNS_PACK_PATH, "firmware/piano/sensors-pack.bin") == 0);
    CHECK(strcmp(SNS_TYPE_ACCEL, "accel") == 0);
    CHECK(strcmp(SNS_TYPE_LIGHT, "ambient_light") == 0);
    CHECK(SNS_STREAM_A == 0x1003u && SNS_STREAM_A_MASK == 0x80u);
    CHECK(SNS_STREAM_B == 0x1043u && SNS_STREAM_B_MASK == 0x20u);

    testProtobuf();
    testQmiAndSns();
    testPackAndRpc();
    testGovernor();
    testAls();
    testFixedAndAxes();
    testOrientationAndRotation();
    testDriverStages();

    if (gFailures != 0) {
        fprintf(stderr, "sensors_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("sensors_test: PASS: %d checks\n", gChecks);
    return 0;
}
