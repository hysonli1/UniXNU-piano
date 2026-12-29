/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* hidsensors_xnu_test.cpp — host ASan/UBSan test for xnu/HidSensorsXnu.cpp against the
 * scripts/piano/mock_xnu IOKit shim.
 *
 * Covered here:
 *   - stage 0: probe() returns nullptr and a direct start() returns false with ZERO
 *     mapDeviceMemoryWithIndex() calls and no registered service/properties;
 *   - stage 1: start() reads one survey snapshot, publishes SensorCount=6,
 *     ActiveSensorMask=0, PrimaryUsagePage/PrimaryUsage and survey metadata, but no
 *     per-sensor descriptor or value properties; refreshAt/readSensor are gated;
 *   - stage 2: the static descriptor properties (HidSensor<i>Name/UsagePage/Usage) are
 *     published; ActiveSensorMask stays 0 and values stay absent until ACTIVE;
 *   - stage 3: start() refreshes at archTimerNowUs() and publishes ActiveSensorMask=0x3F
 *     plus the six OSNumber values; readSensor/refreshAt keep properties in sync;
 *   - stale/backwards timestamps withdraw every value (typed "absent" OSString marker)
 *     and clear ActiveSensorMask; partial battery packs and missing channels behave
 *     truthfully; stop() resets to INERT and a restart works;
 *   - the service never maps device memory (zero windows on the software nub).
 */
#include "types.h"
#include "BootArgsContract.h"
#include "HidSensorContract.h"
#include "PowerTelemetryContract.h"
#include "time/ArchTimer.h"
#include "xnu/HidSensorsXnu.h"

#include <IOKit/IOService.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

static int gChecks;
static int gFailures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(cond)) {                                                        \
            ++gFailures;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                     \
    } while (0)

static void SetStage(UINT32 stage)
{
    char args[32];
    const char *prefix = "piano-hidsensor=";
    UINT32 len = 0u;

    while (prefix[len] != 0) {
        args[len] = prefix[len];
        ++len;
    }
    args[len++] = (char)('0' + (stage % 10u));
    args[len] = 0;
    CHECK(bootArgsStoreInit(args, "") == TRUE);
}

static void SetClockUs(UINT64 us)
{
    archTimerHostSetTicks(archTimerUsToTicks(us, archTimerHostGetFreq()));
}

static void XnuPublishPower(BOOL p0v, INT32 p0mv, INT32 p0ma, BOOL p1v, INT32 p1mv,
                            INT32 p1ma, UINT64 nowUs)
{
    PowerSample sample;

    memset(&sample, 0, sizeof(sample));
    sample.pack0Valid = p0v;
    sample.pack0Mv = p0mv;
    sample.pack0Ma = p0ma;
    sample.pack1Valid = p1v;
    sample.pack1Mv = p1mv;
    sample.pack1Ma = p1ma;
    telemetryPublishPower(&sample, nowUs);
}

static void XnuPublishThermalAll(INT32 eacc, INT32 pacc, INT32 gpu, INT32 batt, UINT64 nowUs)
{
    telemetryPublishThermal(eacc, TRUE, pacc, TRUE, gpu, TRUE, batt, TRUE, nowUs);
}

static void XnuPublishFull(UINT64 nowUs)
{
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    XnuPublishThermalAll(41500, -5000, 37000, 28500, nowUs);
    XnuPublishPower(TRUE, 4000, 1000, TRUE, 3800, 2500, nowUs);
}

static void MakeProvider(IOService *provider)
{
    provider->setName(PIANO_HIDSENSORS_COMPATIBLE);
    CHECK(provider->setProperty("compatible", PIANO_HIDSENSORS_COMPATIBLE) == true);
    provider->mockResetMapCount();
}

static UINT32 xnuPropertyU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    OSObject *object = entry->getProperty(key);
    OSNumber *number;

    if (found != 0) {
        *found = FALSE;
    }
    if (object == 0) {
        return 0u;
    }
    number = OSDynamicCast(OSNumber, object);
    if (number == 0) {
        return 0u;
    }
    if (found != 0) {
        *found = TRUE;
    }
    return (UINT32)number->unsigned32BitValue();
}

static const char *xnuPropertyString(IORegistryEntry *entry, const char *key, BOOL *found)
{
    OSObject *object = entry->getProperty(key);
    OSString *string;

    if (found != 0) {
        *found = FALSE;
    }
    if (object == 0) {
        return nullptr;
    }
    string = OSDynamicCast(OSString, object);
    if (string == 0) {
        return nullptr;
    }
    if (found != 0) {
        *found = TRUE;
    }
    return string->getCStringNoCopy();
}

static void SensorKey(char *key, UINT32 index, const char *suffix)
{
    if (index < 10u) {
        snprintf(key, 40, "HidSensor%u%s", (unsigned int)index, suffix);
    } else {
        key[0] = 0;
    }
}

static BOOL xnuValueAbsent(IORegistryEntry *entry, UINT32 index)
{
    char key[40];
    OSObject *object;
    OSString *string;

    SensorKey(key, index, PIANO_HIDSENSORS_PROP_VALUE_SUFFIX);
    object = entry->getProperty(key);
    if (object == 0) {
        return TRUE;
    }
    string = OSDynamicCast(OSString, object);
    if (string == 0) {
        return FALSE;
    }
    return string->isEqualTo(PIANO_HIDSENSORS_PROP_ABSENT) ? TRUE : FALSE;
}

static BOOL xnuValueNumber(IORegistryEntry *entry, UINT32 index, UINT32 *value)
{
    char key[40];
    BOOL found = FALSE;
    UINT32 v;

    SensorKey(key, index, PIANO_HIDSENSORS_PROP_VALUE_SUFFIX);
    v = xnuPropertyU32(entry, key, &found);
    if (found == FALSE) {
        return FALSE;
    }
    if (value != 0) {
        *value = v;
    }
    return TRUE;
}

static void testXnuStage0(void)
{
    IOService provider;
    PianoHidSensorsService *svc;
    SInt32 score = 1234;
    HidReading r;

    SetClockUs(0u);
    XnuPublishFull(0u);
    SetStage(0u);
    MakeProvider(&provider);
    svc = new PianoHidSensorsService();
    CHECK(svc != nullptr);
    CHECK(svc->init() == true);

    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(score == 1234);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);

    CHECK(svc->refreshAt(0u) == false);
    CHECK(provider.mockMapCount() == 0u);
    r.valid = TRUE;
    r.fixed16_16 = 7;
    CHECK(svc->readSensor(0u, 0u, &r) == false);
    CHECK(r.valid == FALSE && r.fixed16_16 == 0);
    CHECK(svc->refreshAt(0u) == false);
    CHECK(provider.mockMapCount() == 0u);

    /* Nothing is published before a successful start(). */
    CHECK(svc->getProperty(PIANO_HIDSENSORS_PROP_SENSOR_COUNT) == nullptr);
    CHECK(svc->getProperty(PIANO_HIDSENSORS_PROP_ACTIVE_MASK) == nullptr);

    svc->release();
    provider.free();
}

static void testXnuStage1(void)
{
    IOService provider;
    PianoHidSensorsService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;
    UINT32 value;
    HidReading r;
    char key[40];
    const UINT64 T = 10000000ULL;

    SetClockUs(T);
    XnuPublishFull(T);
    SetStage(1u);
    MakeProvider(&provider);
    svc = new PianoHidSensorsService();
    CHECK(svc->init() == true);

    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_SURVEY);
    CHECK(svc->getDeviceMemory() == nullptr);

    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_SENSOR_COUNT, &found);
    CHECK(found == TRUE && value == 6u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_PRIMARY_USAGE_PAGE, &found);
    CHECK(found == TRUE && value == 0xFF00u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_PRIMARY_USAGE, &found);
    CHECK(found == TRUE && value == 5u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_SURVEY_READABLE, &found);
    CHECK(found == TRUE && value == 1u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_SURVEY_CHANNEL_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);

    /* Stage 1 publishes no per-sensor descriptor or dynamic value properties. */
    SensorKey(key, 0u, PIANO_HIDSENSORS_PROP_NAME_SUFFIX);
    CHECK(svc->getProperty(key) == nullptr);
    SensorKey(key, 0u, PIANO_HIDSENSORS_PROP_USAGE_PAGE_SUFFIX);
    CHECK(svc->getProperty(key) == nullptr);
    SensorKey(key, 0u, PIANO_HIDSENSORS_PROP_USAGE_SUFFIX);
    CHECK(svc->getProperty(key) == nullptr);
    SensorKey(key, 0u, PIANO_HIDSENSORS_PROP_VALUE_SUFFIX);
    CHECK(svc->getProperty(key) == nullptr);

    CHECK(svc->refreshAt(T) == false);
    CHECK(xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found) == 0u);
    CHECK(found == TRUE);
    r.valid = TRUE;
    r.fixed16_16 = 3;
    CHECK(svc->readSensor(0u, T, &r) == false);
    CHECK(r.valid == FALSE && r.fixed16_16 == 0);
    CHECK(xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found) == 0u);
    CHECK(found == TRUE);
    CHECK(xnuValueAbsent(svc, 0u) == TRUE);
    CHECK(provider.mockMapCount() == 0u);

    svc->stop(&provider);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(svc->refreshAt(T) == false);
    CHECK(svc->readSensor(0u, T, &r) == false);
    CHECK(provider.mockMapCount() == 0u);
    svc->release();
    provider.free();
}

static void testXnuStage2(void)
{
    IOService provider;
    PianoHidSensorsService *svc;
    BOOL found = FALSE;
    UINT32 value;
    HidReading r;
    char key[40];
    const UINT64 T = 20000000ULL;
    UINT32 i;

    SetClockUs(T);
    XnuPublishFull(T);
    SetStage(2u);
    MakeProvider(&provider);
    svc = new PianoHidSensorsService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INIT);

    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_SENSOR_COUNT, &found);
    CHECK(found == TRUE && value == 6u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);

    /* Static descriptors are visible from stage INIT. */
    for (i = 0u; i < 6u; ++i) {
        const char *name;

        SensorKey(key, i, PIANO_HIDSENSORS_PROP_NAME_SUFFIX);
        name = xnuPropertyString(svc, key, &found);
        CHECK(found == TRUE && name != nullptr);
        CHECK(name != nullptr &&
              strcmp(name, piano_hidsensors_descriptor[i].name) == 0);
        SensorKey(key, i, PIANO_HIDSENSORS_PROP_USAGE_PAGE_SUFFIX);
        value = xnuPropertyU32(svc, key, &found);
        CHECK(found == TRUE && value == piano_hidsensors_descriptor[i].usagePage);
        SensorKey(key, i, PIANO_HIDSENSORS_PROP_USAGE_SUFFIX);
        value = xnuPropertyU32(svc, key, &found);
        CHECK(found == TRUE && value == piano_hidsensors_descriptor[i].usage);
    }
    CHECK(strcmp(xnuPropertyString(svc, "HidSensor0Name", &found),
                 HID_SENSOR_NAME_EACC_TEMP) == 0);
    CHECK(strcmp(xnuPropertyString(svc, "HidSensor4Name", &found),
                 HID_SENSOR_NAME_BATT_CURRENT) == 0);
    CHECK(strcmp(xnuPropertyString(svc, "HidSensor5Name", &found),
                 HID_SENSOR_NAME_BATT_VOLTAGE) == 0);

    /* No dynamic value properties and no active sensors before ACTIVE. */
    for (i = 0u; i < 6u; ++i) {
        SensorKey(key, i, PIANO_HIDSENSORS_PROP_VALUE_SUFFIX);
        CHECK(svc->getProperty(key) == nullptr);
    }
    CHECK(svc->refreshAt(T) == false);
    CHECK(xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found) == 0u);
    CHECK(found == TRUE);
    r.valid = TRUE;
    r.fixed16_16 = 11;
    CHECK(svc->readSensor(2u, T, &r) == false);
    CHECK(r.valid == FALSE && r.fixed16_16 == 0);
    CHECK(xnuValueAbsent(svc, 2u) == TRUE);
    CHECK(provider.mockMapCount() == 0u);

    svc->stop(&provider);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testXnuStage3Full(void)
{
    IOService provider;
    PianoHidSensorsService *svc;
    BOOL found = FALSE;
    UINT32 value;
    HidReading r;
    UINT32 i;
    const UINT64 T = 30000000ULL;
    const UINT32 expected[6] = {
        2719744u, (UINT32)(INT32)(-327680), 2424832u, 1867776u, 229376u, 255590u
    };

    SetClockUs(T);
    XnuPublishFull(T);
    SetStage(3u);
    MakeProvider(&provider);
    svc = new PianoHidSensorsService();
    CHECK(svc->init() == true);
    CHECK(svc->probe(&provider, nullptr) == svc);

    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_ACTIVE);

    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_SENSOR_COUNT, &found);
    CHECK(found == TRUE && value == 6u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_PRIMARY_USAGE_PAGE, &found);
    CHECK(found == TRUE && value == 0xFF00u);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_PRIMARY_USAGE, &found);
    CHECK(found == TRUE && value == 5u);

    /* start() at ACTIVE refreshed at archTimerNowUs() and published fresh values. */
    for (i = 0u; i < 6u; ++i) {
        CHECK(xnuValueNumber(svc, i, &value) == TRUE);
        CHECK(value == expected[i]);
    }
    CHECK(xnuValueAbsent(svc, 0u) == FALSE);

    /* readSensor() reads live and keeps properties synced. */
    r.valid = FALSE;
    r.fixed16_16 = 0;
    CHECK(svc->readSensor(4u, T, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 229376);
    CHECK(xnuValueNumber(svc, 4u, &value) == TRUE && value == 229376u);
    CHECK(svc->readSensor(1u, T, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == -327680);
    CHECK(provider.mockMapCount() == 0u);

    /* Exactly maxAge (10 s) still fresh. */
    CHECK(svc->refreshAt(T + 10000000ULL) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(xnuValueNumber(svc, 0u, &value) == TRUE && value == expected[0]);

    /* One microsecond past maxAge: every value withdrawn and mask cleared. */
    CHECK(svc->refreshAt(T + 10000001ULL) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);
    for (i = 0u; i < 6u; ++i) {
        CHECK(xnuValueAbsent(svc, i) == TRUE);
        CHECK(xnuValueNumber(svc, i, &value) == FALSE);
    }
    r.valid = TRUE;
    r.fixed16_16 = 5;
    CHECK(svc->readSensor(0u, T + 10000001ULL, &r) == FALSE);
    CHECK(r.valid == FALSE && r.fixed16_16 == 0);
    CHECK(xnuValueAbsent(svc, 0u) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);

    /* Recover at the original timestamp, then reject a backwards timestamp. */
    CHECK(svc->refreshAt(T) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(xnuValueNumber(svc, 5u, &value) == TRUE && value == expected[5]);
    CHECK(svc->refreshAt(T - 1ULL) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);
    CHECK(xnuValueAbsent(svc, 5u) == TRUE);

    /* Configured window is honored by the wrapper's refresh path too. */
    CHECK(svc->refreshAt(T) == TRUE);
    piano_hidsensors_set_max_age_us(1000ULL);
    CHECK(svc->refreshAt(T + 1000ULL) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(svc->refreshAt(T + 1001ULL) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);
    CHECK(xnuValueAbsent(svc, 0u) == TRUE);

    /* stop() resets the core to INERT; a restart re-initialises and serves again. */
    svc->stop(&provider);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(svc->refreshAt(T) == FALSE);
    CHECK(svc->readSensor(0u, T, &r) == FALSE);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_ACTIVE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(xnuValueNumber(svc, 0u, &value) == TRUE && value == expected[0]);
    svc->stop(&provider);
    svc->release();
    provider.free();
}

static void testXnuStage3PartialAndMissing(void)
{
    IOService provider;
    PianoHidSensorsService *svc;
    BOOL found = FALSE;
    UINT32 value;
    HidReading r;
    UINT32 i;
    const UINT64 T = 40000000ULL;

    SetClockUs(T);
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    XnuPublishThermalAll(10000, 10000, 10000, 10000, T);
    XnuPublishPower(TRUE, 4200, 1500, FALSE, 0, 0, T);
    SetStage(3u);
    MakeProvider(&provider);
    svc = new PianoHidSensorsService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(xnuValueNumber(svc, 4u, &value) == TRUE && value == 98304u);
    CHECK(xnuValueNumber(svc, 5u, &value) == TRUE && value == 275251u);
    CHECK(xnuValueNumber(svc, 0u, &value) == TRUE && value == 655360u);

    /* Only pack 1 valid. */
    XnuPublishPower(FALSE, 0, 0, TRUE, 3700, -800, T);
    CHECK(svc->refreshAt(T) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x3Fu);
    CHECK(xnuValueNumber(svc, 4u, &value) == TRUE &&
          value == (UINT32)(INT32)(-52429));
    CHECK(xnuValueNumber(svc, 5u, &value) == TRUE && value == 242483u);

    /* Both packs invalid: current/voltage become absent, temperature bits remain. */
    XnuPublishPower(FALSE, 0, 0, FALSE, 0, 0, T);
    CHECK(svc->refreshAt(T) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x0Fu);
    CHECK(xnuValueAbsent(svc, 4u) == TRUE);
    CHECK(xnuValueAbsent(svc, 5u) == TRUE);
    CHECK(xnuValueNumber(svc, 0u, &value) == TRUE && value == 655360u);
    r.valid = TRUE;
    r.fixed16_16 = 9;
    CHECK(svc->readSensor(4u, T, &r) == FALSE);
    CHECK(r.valid == FALSE && r.fixed16_16 == 0);

    /* Missing temperature channels are absent; eACC alone keeps bit 0. */
    telemetryPublishThermal(41000, TRUE, 0, FALSE, 0, FALSE, 0, FALSE, T);
    CHECK(svc->refreshAt(T) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0x01u);
    CHECK(xnuValueNumber(svc, 0u, &value) == TRUE && value == 2686976u);
    for (i = 1u; i < 6u; ++i) {
        CHECK(xnuValueAbsent(svc, i) == TRUE);
    }

    /* All channels missing: mask 0 and every value absent. */
    telemetryPublishThermal(0, FALSE, 0, FALSE, 0, FALSE, 0, FALSE, T);
    CHECK(svc->refreshAt(T) == TRUE);
    value = xnuPropertyU32(svc, PIANO_HIDSENSORS_PROP_ACTIVE_MASK, &found);
    CHECK(found == TRUE && value == 0u);
    for (i = 0u; i < 6u; ++i) {
        CHECK(xnuValueAbsent(svc, i) == TRUE);
    }
    CHECK(provider.mockMapCount() == 0u);

    svc->stop(&provider);
    svc->release();
    provider.free();
}

int main(void)
{
    testXnuStage0();
    testXnuStage1();
    testXnuStage2();
    testXnuStage3Full();
    testXnuStage3PartialAndMissing();

    if (gFailures != 0) {
        fprintf(stderr, "hidsensors_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("hidsensors_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
