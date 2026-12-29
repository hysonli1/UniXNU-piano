/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HidSensorsXnu.cpp — XNU IOService wrapper for the L4 HID sensor service.
 *
 * PianoHidSensorsService is the IOKit face of the pure L2.5 telemetry consumer in
 * ../HidSensorsService.cpp.  It matches the software PianoBoardNub
 * "xiaomi,piano-hidsensors" (registered by L4 Bootstrap) and owns no device-memory
 * windows: mapDeviceMemoryWithIndex() is never called at any stage.
 *
 * Stage ladder (FEATURE_SW_HIDSENSOR = "piano-hidsensor"):
 *   0 INERT  : probe() returns nullptr and a direct start() returns false; zero mappings
 *   1 SURVEY : start() -> piano_hidsensors_init() (one survey snapshot); publishes
 *              SensorCount / ActiveSensorMask=0 / PrimaryUsagePage / PrimaryUsage and the
 *              survey metadata; no per-sensor descriptor or value properties
 *   2 INIT   : additionally publishes the static descriptor properties
 *              HidSensor<i>Name / UsagePage / Usage; reads stay gated (no values)
 *   3 ACTIVE : additionally refreshes at archTimerNowUs() and publishes the dynamic
 *              HidSensor<i>Value properties (OSNumber only while fresh and valid, else
 *              the explicit "absent" OSString marker) and ActiveSensorMask.
 *
 * Runtime inspection (Policy/userland):
 *   refreshAt(nowUs)              live refresh + republish of all dynamic properties
 *   readSensor(index, nowUs, out) live single-sensor read + republish
 *
 * mock_xnu's IORegistryEntry provides setProperty/getProperty but no removeProperty(), so
 * stale readings are marked absent by a typed OSString instead of deleting the key.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSString.h>)
#include <libkern/c++/OSString.h>
#endif

#include "types.h"
#include "time/ArchTimer.h"
#include "../HidSensorsService.h"
#include "HidSensorsXnu.h"

OSDefineMetaClassAndStructors(PianoHidSensorsService, IOService)

namespace {

constexpr UINT32 kSensorCount = (UINT32)HID_SENSOR_SENSOR_COUNT;
constexpr UINT32 kSensorKeyMax = 40u;

/* Manual bounded string append helpers; avoids any kernel snprintf dependency. */
UINT32 AppendString(char *out, UINT32 pos, UINT32 cap, const char *text)
{
    UINT32 i = 0u;

    if (text == 0) {
        return pos;
    }
    while (text[i] != 0 && (pos + 1u) < cap) {
        out[pos++] = text[i++];
    }
    out[pos] = 0;
    return pos;
}

} /* namespace */

bool PianoHidSensorsService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    started_ = false;
    return true;
}

void PianoHidSensorsService::free()
{
    piano_hidsensors_reset();
    started_ = false;
    IOService::free();
}

IOService *PianoHidSensorsService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_HIDSENSOR) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline; this service never maps device memory */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoHidSensorsService::start(IOService *provider)
{
    DriverStage stage;

    if (provider == nullptr) {
        return false;
    }
    stage = featureGetStage(FEATURE_SW_HIDSENSOR);
    if (stage == DRV_STAGE_INERT) {
        return false; /* never advertise or read at stage 0, even if start() is called */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    if (piano_hidsensors_init() == FALSE) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishMetadata();
    if (stage == DRV_STAGE_ACTIVE) {
        /* One live refresh so the service advertises current readings right after start. */
        (void)piano_hidsensors_refresh(archTimerNowUs());
        publishState();
    }
    registerService();
    return true;
}

void PianoHidSensorsService::stop(IOService *provider)
{
    piano_hidsensors_reset();
    started_ = false;
    IOService::stop(provider);
}

bool PianoHidSensorsService::refreshAt(UINT64 nowUs)
{
    bool ok;

    if (!started_) {
        return false;
    }
    ok = (piano_hidsensors_refresh(nowUs) != FALSE);
    publishState();
    return ok;
}

bool PianoHidSensorsService::readSensor(UINT32 index, UINT64 nowUs, HidReading *out)
{
    bool ok;

    if (out != nullptr) {
        out->valid = (BOOL)0;
        out->fixed16_16 = 0;
    }
    if (!started_) {
        return false;
    }
    ok = (piano_hidsensors_read(index, nowUs, out) != FALSE);
    if (piano_hidsensors_stage() == DRV_STAGE_ACTIVE) {
        publishState();
    }
    return ok;
}

bool PianoHidSensorsService::publishNumber(const char *key, UINT32 value)
{
    OSNumber *number;
    bool ok;

    if (key == nullptr) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    ok = setProperty(key, number);
    number->release();
    return ok;
}

bool PianoHidSensorsService::publishString(const char *key, const char *value)
{
    if (key == nullptr || value == nullptr) {
        return false;
    }
    return setProperty(key, value);
}

void PianoHidSensorsService::buildSensorKey(char *out, UINT32 index, const char *suffix)
{
    char digits[10];
    UINT32 digitCount = 0u;
    UINT32 pos = 0u;

    if (out == nullptr) {
        return;
    }
    out[0] = 0;
    pos = AppendString(out, pos, kSensorKeyMax, PIANO_HIDSENSORS_PROP_SENSOR_PREFIX);
    do {
        digits[digitCount++] = (char)('0' + (index % 10u));
        index /= 10u;
    } while (index != 0u && digitCount < (UINT32)sizeof(digits));
    while (digitCount > 0u && (pos + 1u) < kSensorKeyMax) {
        out[pos++] = digits[--digitCount];
    }
    out[pos] = 0;
    (void)AppendString(out, pos, kSensorKeyMax, suffix);
}

void PianoHidSensorsService::publishMetadata()
{
    const HidSensorDescriptor *descriptors;
    const HidSensorSurvey *survey;
    UINT32 i;

    (void)publishNumber(PIANO_HIDSENSORS_PROP_SENSOR_COUNT, kSensorCount);
    (void)publishNumber(PIANO_HIDSENSORS_PROP_ACTIVE_MASK, piano_hidsensors_active_mask());
    (void)publishNumber(PIANO_HIDSENSORS_PROP_PRIMARY_USAGE_PAGE,
                        HID_SENSOR_USAGE_PAGE_TEMP);
    (void)publishNumber(PIANO_HIDSENSORS_PROP_PRIMARY_USAGE, HID_SENSOR_USAGE_TEMP);

    survey = piano_hidsensors_survey();
    if (survey != nullptr) {
        (void)publishNumber(PIANO_HIDSENSORS_PROP_SURVEY_READABLE,
                            (survey->snapshotReadable != FALSE) ? 1u : 0u);
        (void)publishNumber(PIANO_HIDSENSORS_PROP_SURVEY_CHANNEL_MASK, survey->channelMask);
    }

    /* Stage 2+: expose the static six-sensor descriptor table. */
    descriptors = piano_hidsensors_descriptors();
    if (descriptors == nullptr) {
        return;
    }
    for (i = 0u; i < kSensorCount; ++i) {
        char key[kSensorKeyMax];

        buildSensorKey(key, i, PIANO_HIDSENSORS_PROP_NAME_SUFFIX);
        (void)publishString(key, descriptors[i].name);
        buildSensorKey(key, i, PIANO_HIDSENSORS_PROP_USAGE_PAGE_SUFFIX);
        (void)publishNumber(key, descriptors[i].usagePage);
        buildSensorKey(key, i, PIANO_HIDSENSORS_PROP_USAGE_SUFFIX);
        (void)publishNumber(key, descriptors[i].usage);
    }
}

void PianoHidSensorsService::publishState()
{
    const HidSensorSurvey *survey;
    UINT32 i;

    survey = piano_hidsensors_survey();
    if (survey != nullptr) {
        (void)publishNumber(PIANO_HIDSENSORS_PROP_SURVEY_READABLE,
                            (survey->snapshotReadable != FALSE) ? 1u : 0u);
        (void)publishNumber(PIANO_HIDSENSORS_PROP_SURVEY_CHANNEL_MASK, survey->channelMask);
    }

    /* The authoritative validity mask of the last refresh/read. */
    (void)publishNumber(PIANO_HIDSENSORS_PROP_ACTIVE_MASK, piano_hidsensors_active_mask());
    if (piano_hidsensors_stage() != DRV_STAGE_ACTIVE) {
        return; /* stage 1/2 never advertise dynamic per-sensor values */
    }

    for (i = 0u; i < kSensorCount; ++i) {
        char key[kSensorKeyMax];
        HidReading reading;

        reading.valid = (BOOL)0;
        reading.fixed16_16 = 0;
        (void)piano_hidsensors_last_reading(i, &reading);
        buildSensorKey(key, i, PIANO_HIDSENSORS_PROP_VALUE_SUFFIX);
        if (reading.valid != (BOOL)0) {
            /* 16.16 signed value carried as a 32-bit OSNumber bit pattern. */
            (void)publishNumber(key, (UINT32)reading.fixed16_16);
        } else {
            /* mock_xnu has no removeProperty(): explicit typed absence marker. */
            (void)publishString(key, PIANO_HIDSENSORS_PROP_ABSENT);
        }
    }
}
