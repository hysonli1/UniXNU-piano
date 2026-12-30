/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* sensors_xnu_test.cpp — host ASan/UBSan test for xnu/SensorsXnu.cpp against
 * scripts/piano/mock_xnu.
 *
 * Covers:
 *   - stage 0 probe()/start(): zero mapDeviceMemoryWithIndex calls;
 *   - stage 1 start(): maps [0] APPS_SMMU, read-only survey, properties, register;
 *   - stage 2 start(): runtime pack buffer, read-only pack listener;
 *   - stage 3 start(): health PFN consumption, keyboard property consumption,
 *     SNS send callback, ALS/edge/seq properties, ALS/rotation target PFN
 *     notifications, cover lock, stop()/free() teardown and timer cancel;
 *   - fatal health latches the guard and stops notifications.
 */
#include "types.h"
#include "SensorsHardware.h"
#include "SensorsWire.h"
#include "SensorsPolicy.h"
#include "SensorsDriver.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "time/ArchTimer.h"
#include "xnu/SensorsXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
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

struct XnuTestFile {
    const char *name;
    const uint8_t *data;
    uint32_t size;
    uint32_t flags;
};

static uint32_t xnuPack(uint8_t *out, uint32_t cap, const XnuTestFile *files, uint32_t count)
{
    uint32_t namesLen = 0, dataLen = 0;
    uint32_t nameOff[8], dataOff[8];
    uint32_t entriesAt = 32, namesAt, dataAt, cursor, sum = 0;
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
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t *e = out + entriesAt + i * 24;
        put64(e, (uint64_t)(dataAt + (files[i].flags == 0 ? dataOff[i] : 0)));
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
    for (uint32_t i = 32; i < dataAt; ++i) {
        sum += out[i];
    }
    put32(out + 24, sum);
    return dataAt + dataLen;
}

static uint32_t buildEvents(uint8_t *out, uint32_t cap, const SnsSuid *suid,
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

static uint32_t buildReport(uint8_t *out, uint32_t cap, uint8_t type, uint16_t txn,
                            uint64_t clientId, const uint8_t *events, uint32_t evLen)
{
    uint32_t tlvLen = 3 + 8 + 3 + 2 + evLen;
    uint32_t at = 7;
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
    out[7] = 0x01;
    out[8] = 8;
    out[9] = 0;
    put64(out + 10, clientId);
    at = 18;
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

static uint32_t buildAttrAvailable(uint8_t *out, uint32_t cap, bool available)
{
    SnsPbOut o;
    uint32_t attr, val, data;
    snsPbOutInit(&o, out, cap);
    attr = snsPbOpen(&o, 1);
    snsPbPutVarint(&o, 1, SNS_ATTR_AVAILABLE);
    val = snsPbOpen(&o, 2);
    data = snsPbOpen(&o, 1);
    snsPbPutVarint(&o, 5, available ? 1u : 0u);
    snsPbClose(&o, data);
    snsPbClose(&o, val);
    snsPbClose(&o, attr);
    return snsPbDone(&o);
}

/* ---- fake platform objects ---------------------------------------------------- */
class FakeHealthSource : public IOService {
public:
    AdspHealthSnapshot snapshot;
    int calls = 0;
    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        if (functionName != nullptr &&
            strcmp(functionName, CROSS_PFN_ADSP_HEALTH) == 0) {
            ++calls;
            if (param1 == nullptr) {
                return kIOReturnBadArgument;
            }
            memcpy(param1, &snapshot, sizeof(snapshot));
            return kIOReturnSuccess;
        }
        return IOService::callPlatformFunction(functionName, waitForFunction, param1,
                                              param2, param3, param4);
    }
};

class FakeTarget : public IOService {
public:
    char lastFunction[64];
    uint32_t lastValue = 0;
    int calls = 0;
    FakeTarget() { lastFunction[0] = '\0'; }
    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        if (functionName != nullptr &&
            (strcmp(functionName, CROSS_PFN_ALS_LIGHT_TARGET) == 0 ||
             strcmp(functionName, CROSS_PFN_DISPLAY_ROTATION) == 0)) {
            ++calls;
            memset(lastFunction, 0, sizeof(lastFunction));
            const size_t n = strlen(functionName);
            memcpy(lastFunction, functionName, n < sizeof(lastFunction) - 1
                                                   ? n : sizeof(lastFunction) - 1);
            if (param1 != nullptr) {
                lastValue = *(const uint32_t *)param1;
            }
            return kIOReturnSuccess;
        }
        return IOService::callPlatformFunction(functionName, waitForFunction, param1,
                                              param2, param3, param4);
    }
};

struct SendCapture {
    uint8_t frames[16][300];
    uint32_t lengths[16];
    uint32_t count = 0;
};

static BOOL xnuSend(VOID *ctx, const UINT8 *data, UINT32 length)
{
    SendCapture *capture = static_cast<SendCapture *>(ctx);
    if (capture == nullptr || capture->count >= 16u || length > 300u) {
        return (BOOL)0;
    }
    memcpy(capture->frames[capture->count], data, length);
    capture->lengths[capture->count] = length;
    ++capture->count;
    return (BOOL)1;
}

static uint32_t decodeMessageId(const uint8_t *frame, uint32_t len)
{
    SnsQmi qmi;
    const uint8_t *tlv;
    uint32_t tlvLen = 0;
    uint16_t n;
    SnsPbIn in;
    uint32_t f, w, msgId = 0;
    if (snsQmiParse(frame, len, &qmi) != 0) {
        return 0;
    }
    tlv = snsQmiTlv(&qmi, 0x01, &tlvLen);
    if (tlv == nullptr || tlvLen < 2) {
        return 0;
    }
    n = (uint16_t)(tlv[0] | (tlv[1] << 8));
    if (n != tlvLen - 2) {
        return 0;
    }
    snsPbInInit(&in, tlv + 2, n);
    while (snsPbNext(&in, &f, &w) == 1) {
        if (f == 2 && w == SNS_PB_FIXED32) {
            if (snsPbFixed32Value(&in, w, &msgId) != 0) {
                return 0;
            }
        } else if (snsPbSkip(&in, w) != 0) {
            return 0;
        }
    }
    return msgId;
}

/* ---- SMMU / pack seeds -------------------------------------------------------- */
alignas(4) static uint8_t gSmmu[BOARD_APPS_SMMU_SIZE];
static uint8_t gPack[1024];
static uint32_t gPackSize;

static void seedSmmu(void)
{
    memset(gSmmu, 0, sizeof(gSmmu));
    put32(gSmmu + 0x20, (1u << 30) | 8u);
    put32(gSmmu + 0x24, 4u);
    put32(gSmmu + 0x28, 1u << 12);
    put32(gSmmu + 0x800 + 4 * 2, 0x80000000u | SNS_STREAM_A);
    put32(gSmmu + 0xC00 + 4 * 2, (1u << 16));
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
    XnuTestFile files[3];
    files[0].name = "/vendor/etc/sensors";
    files[0].data = 0; files[0].size = 0; files[0].flags = SNS_PACK_DIRECTORY;
    files[1].name = "/vendor/etc/sensors/accel_cal.bin";
    files[1].data = calData; files[1].size = sizeof(calData); files[1].flags = 0;
    files[2].name = "/vendor/etc/sensors/config.json";
    files[2].data = (const uint8_t *)configData; files[2].size = sizeof(configData) - 1;
    files[2].flags = 0;
    gPackSize = xnuPack(gPack, sizeof(gPack), files, 3);
}

static void addSmmuWindow(IOService *provider)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(gSmmu, (IOByteCount)sizeof(gSmmu),
                                                     0x15000000ULL);
    provider->mockAddDeviceMemory(0u, mem);
    mem->release();
}

static UINT32 propU32(IORegistryEntry *entry, const char *key, bool *found)
{
    OSObject *object = entry->getProperty(key);
    OSNumber *number = OSDynamicCast(OSNumber, object);
    if (found != nullptr) {
        *found = (number != nullptr);
    }
    if (number == nullptr) {
        return 0u;
    }
    return (UINT32)number->unsigned32BitValue();
}

static void setPropU32(IOService *service, const char *key, UINT32 value)
{
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32u);
    service->setProperty(key, number);
    number->release();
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

static void advanceMs(uint64_t ms)
{
    archTimerHostAdvance(ms * 19200ull);
}

/* ===================================================================================== */
static void testStage0(void)
{
    IOService provider;
    SensorsService *svc;
    SInt32 score = 1234;

    bootArgsStoreReset();
    seedSmmu();
    addSmmuWindow(&provider);
    svc = new SensorsService();
    CHECK(svc != nullptr && svc->init());
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(score == 1234);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(sensors_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testStage1(void)
{
    IOService provider;
    SensorsService *svc;
    bool found = false;
    static uint8_t before[sizeof(gSmmu)];

    bootArgsStoreInit("piano-sensors=1", "");
    seedSmmu();
    memcpy(before, gSmmu, sizeof(gSmmu));
    addSmmuWindow(&provider);
    svc = new SensorsService();
    CHECK(svc->init());
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 1u);
    CHECK(svc->mockRegistered() == true);
    CHECK(sensors_stage() == DRV_STAGE_SURVEY);
    CHECK(sensors_bringup_step() == 1);
    CHECK(propU32(svc, "sensors-stage", &found) == 1u && found);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_LUX, &found) == 0u && found);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_LIGHT_TARGET, &found) == 0u && found);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_EDGE, &found) == SNS_EDGE_NONE_VALUE && found);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_SEQ, &found) == 0u && found);
    CHECK(propU32(svc, "sensors-rate", &found) == SNS_RATE_DEFAULT_HZ && found);
    CHECK(memcmp(before, gSmmu, sizeof(gSmmu)) == 0);
    svc->stop(&provider);
    CHECK(sensors_stage() == DRV_STAGE_INERT);
    CHECK(sensors_get_state(0) == false);
    svc->release();
    provider.free();
}

static void testStage2(void)
{
    IOService provider;
    SensorsService *svc;
    SensorsState st;
    bool found = false;

    bootArgsStoreInit("piano-sensors=2", "");
    seedSmmu();
    seedPack();
    addSmmuWindow(&provider);
    svc = new SensorsService();
    CHECK(svc->init());
    svc->setPackBuffer(gPack, gPackSize);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 1u);
    CHECK(sensors_stage() == DRV_STAGE_INIT);
    CHECK(sensors_bringup_step() == 2);
    CHECK(sensors_get_state(&st) == TRUE && st.packValid != 0 && st.packEntries == 3);
    CHECK(propU32(svc, "sensors-stage", &found) == 2u && found);
    svc->stop(&provider);
    svc->release();
    provider.free();
}

static void testStartFailure(void)
{
    {
        IOService provider;
        SensorsService *svc;
        bootArgsStoreInit("piano-sensors=1", "");
        seedSmmu();
        svc = new SensorsService();
        CHECK(svc->init());
        provider.mockResetMapCount();
        /* No window: start fails before any mapping. */
        CHECK(svc->start(&provider) == false);
        CHECK(provider.mockMapCount() == 0u);
        CHECK(svc->mockRegistered() == false);
        svc->release();
        provider.free();
    }
    {
        IOService provider;
        SensorsService *svc;
        static uint8_t small[0x1000];
        IODeviceMemory *mem;
        bootArgsStoreInit("piano-sensors=1", "");
        mem = IODeviceMemory::withBuffer(small, (IOByteCount)sizeof(small), 0x15000000ULL);
        provider.mockAddDeviceMemory(0u, mem);
        mem->release();
        svc = new SensorsService();
        CHECK(svc->init());
        provider.mockResetMapCount();
        /* A sub-1 MiB window is rejected before mapping. */
        CHECK(svc->start(&provider) == false);
        CHECK(provider.mockMapCount() == 0u);
        CHECK(svc->mockRegistered() == false);
        svc->release();
        provider.free();
    }
}

static void testStage3(void)
{
    static const SnsSuid lightSuid = { 0x1111222233334444ull, 0x5555666677778888ull };
    static const SnsSuid accelSuid = { 0x9999aaaabbbbccccull, 0xddddeeeeffff0001ull };
    IOService provider;
    FakeHealthSource health;
    FakeTarget lightTarget;
    FakeTarget displayTarget;
    SendCapture capture;
    SensorsService *svc;
    SensorsState st;
    bool found = false;

    bootArgsStoreInit("piano-sensors=3 piano-sensors-rate=25", "");
    setGuardFast();
    seedSmmu();
    seedPack();
    archTimerHostSetTicks(0);
    addSmmuWindow(&provider);
    setPropU32(&provider, CROSS_PROP_KEYBOARD_ATTACHED, 0u);
    setPropU32(&provider, CROSS_PROP_KEYBOARD_HALL, 0u);
    health.snapshot = healthySnapshot();

    svc = new SensorsService();
    CHECK(svc->init());
    svc->setHealthSource(&health);
    svc->setKeyboardSource(&provider);
    svc->setLightTarget(&lightTarget);
    svc->setDisplayTarget(&displayTarget);
    svc->setPackBuffer(gPack, gPackSize);
    svc->setSnsSendCallback(&xnuSend, &capture);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 1u);
    CHECK(svc->pollTimer() != nullptr && svc->pollTimer()->mockIsArmed());
    CHECK(sensors_stage() == DRV_STAGE_ACTIVE);
    CHECK(sensors_bringup_step() == 3);
    CHECK(health.calls >= 1);
    CHECK(capture.count == 2u);
    CHECK(decodeMessageId(capture.frames[0], capture.lengths[0]) == SNS_MSG_SUID_REQ);
    CHECK(decodeMessageId(capture.frames[1], capture.lengths[1]) == SNS_MSG_SUID_REQ);
    CHECK(propU32(svc, "sensors-stage", &found) == 3u && found);
    CHECK(propU32(svc, "sensors-guard", &found) == (UINT32)SNS_GUARD_RUN && found);
    CHECK(propU32(svc, "sensors-rate", &found) == 25u && found);

    /* SUID events -> attribute requests. */
    uint8_t payload[128], events[256], frame[512];
    uint32_t pn = buildSuidPayload(payload, sizeof(payload), "ambient_light", &lightSuid);
    uint32_t en = buildEvents(events, sizeof(events), &kSnsSuidLookup, SNS_MSG_SUID_EVENT,
                              payload, pn);
    uint32_t fn = buildReport(frame, sizeof(frame), 0x21, 0, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    pn = buildSuidPayload(payload, sizeof(payload), "accel", &accelSuid);
    en = buildEvents(events, sizeof(events), &kSnsSuidLookup, SNS_MSG_SUID_EVENT,
                     payload, pn);
    fn = buildReport(frame, sizeof(frame), 0x21, 1, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(svc->pollNow()); /* sends two attribute requests */
    CHECK(capture.count == 4u);
    CHECK(decodeMessageId(capture.frames[2], capture.lengths[2]) == SNS_MSG_ATTR_REQ);
    CHECK(decodeMessageId(capture.frames[3], capture.lengths[3]) == SNS_MSG_ATTR_REQ);

    /* Attribute events -> stream enable requests. */
    uint32_t an = buildAttrAvailable(payload, sizeof(payload), true);
    en = buildEvents(events, sizeof(events), &lightSuid, SNS_MSG_ATTR_EVENT, payload, an);
    fn = buildReport(frame, sizeof(frame), 0x21, 2, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    en = buildEvents(events, sizeof(events), &accelSuid, SNS_MSG_ATTR_EVENT, payload, an);
    fn = buildReport(frame, sizeof(frame), 0x21, 3, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(svc->pollNow());
    CHECK(capture.count == 6u);
    CHECK(sensors_get_state(&st) == TRUE && st.snsState == SNS_SNS_STREAMING);

    /* Light sample: property published and target pushed once. */
    uint32_t values[3];
    values[0] = fbits(300.0f);
    pn = buildSensorPayload(payload, sizeof(payload), values, 1);
    en = buildEvents(events, sizeof(events), &lightSuid, SNS_MSG_SENSOR_EVENT, payload, pn);
    fn = buildReport(frame, sizeof(frame), 0x21, 4, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(svc->pollNow());
    CHECK(propU32(svc, CROSS_PROP_SENSORS_LUX, &found) == 300u && found);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_LIGHT_TARGET, &found) == 370u && found);
    CHECK(lightTarget.calls == 1 && lightTarget.lastValue == 370u &&
          strcmp(lightTarget.lastFunction, CROSS_PFN_ALS_LIGHT_TARGET) == 0);
    CHECK(svc->pollNow());
    CHECK(lightTarget.calls == 1); /* unchanged target is not pushed again */

    /* Accelerometer: TOP edge, rotation 0, notifications. */
    advanceMs(100);
    values[0] = fbits(9.80665f);
    values[1] = 0;
    values[2] = 0;
    pn = buildSensorPayload(payload, sizeof(payload), values, 3);
    en = buildEvents(events, sizeof(events), &accelSuid, SNS_MSG_SENSOR_EVENT, payload, pn);
    fn = buildReport(frame, sizeof(frame), 0x21, 5, 7, events, en);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(150);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(300);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(sensors_get_state(&st) == TRUE && st.edge == SNS_EDGE_TOP);
    advanceMs(400);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(400);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(sensors_get_state(&st) == TRUE && st.rotation == 0);
    CHECK(svc->pollNow());
    CHECK(propU32(svc, CROSS_PROP_SENSORS_EDGE, &found) == (UINT32)SNS_EDGE_TOP && found);
    CHECK(displayTarget.calls == 1 && displayTarget.lastValue == 0u &&
          strcmp(displayTarget.lastFunction, CROSS_PFN_DISPLAY_ROTATION) == 0);
    CHECK(propU32(svc, CROSS_PROP_SENSORS_SEQ, &found) != 0u && found);

    /* Rotate to LEFT -> 90 degrees pushed. */
    values[0] = 0;
    values[1] = fbits(9.80665f);
    values[2] = 0;
    pn = buildSensorPayload(payload, sizeof(payload), values, 3);
    en = buildEvents(events, sizeof(events), &accelSuid, SNS_MSG_SENSOR_EVENT, payload, pn);
    fn = buildReport(frame, sizeof(frame), 0x21, 6, 7, events, en);
    advanceMs(100);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(300);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(400);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    advanceMs(400);
    CHECK(sensors_sns_receive(frame, fn) >= 0);
    CHECK(sensors_get_state(&st) == TRUE && st.edge == SNS_EDGE_LEFT && st.rotation == 90);
    CHECK(svc->pollNow());
    CHECK(displayTarget.calls == 2 && displayTarget.lastValue == 90u);

    /* Keyboard cover attach locks normal landscape and pushes 0. */
    setPropU32(&provider, CROSS_PROP_KEYBOARD_ATTACHED, 1u);
    CHECK(svc->pollNow());
    CHECK(sensors_get_state(&st) == TRUE && st.attached != 0 && st.rotation == 0);
    CHECK(displayTarget.calls == 3 && displayTarget.lastValue == 0u);

    /* Hall closed also locks normal landscape. */
    setPropU32(&provider, CROSS_PROP_KEYBOARD_ATTACHED, 0u);
    setPropU32(&provider, CROSS_PROP_KEYBOARD_HALL, 1u);
    CHECK(svc->pollNow());
    CHECK(sensors_get_state(&st) == TRUE && st.hall != 0 && st.rotation == 0);

    /* Fatal health latches; properties reflect the latch and pollNow fails. */
    health.snapshot.fatal = (BOOL)1;
    CHECK(svc->pollNow() == false);
    CHECK(sensors_get_state(&st) == TRUE && st.guardLatched != 0 &&
          st.guardState == SNS_GUARD_OFF && st.guardReason == SNS_GUARD_REASON_FATAL);
    CHECK(propU32(svc, "sensors-guard", &found) == (UINT32)SNS_GUARD_OFF && found);
    const int displayCalls = displayTarget.calls;
    const int lightCalls = lightTarget.calls;
    CHECK(svc->pollNow() == false);
    CHECK(displayTarget.calls == displayCalls && lightTarget.calls == lightCalls);

    /* stop() cancels the timer, resets the latch and releases the mapping. */
    svc->stop(&provider);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(sensors_stage() == DRV_STAGE_INERT);
    CHECK(sensors_get_state(0) == false);
    svc->release();
    provider.free();
}

int main(void)
{
    testStage0();
    testStage1();
    testStage2();
    testStartFailure();
    testStage3();

    if (gFailures != 0) {
        fprintf(stderr, "sensors_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("sensors_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
