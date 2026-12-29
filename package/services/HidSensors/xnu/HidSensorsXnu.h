/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HidSensorsXnu.h — XNU IOService wrapper for the L4 HID sensor service.
 *
 * PianoHidSensorsService matches the software PianoBoardNub "xiaomi,piano-hidsensors"
 * (personality declared by L4 Bootstrap; zero device-memory windows).  The class is shared
 * by the kernel build (real IOKit) and the host build against scripts/piano/mock_xnu, so
 * only the common IOService/IORegistryEntry surface is used here.
 *
 * Lifecycle:
 *   probe()  stage 0 -> nullptr (zero mapDeviceMemoryWithIndex calls; this service never
 *                       maps anything at any stage)
 *   start()  stage 1..3 -> piano_hidsensors_init(), publish metadata (and at ACTIVE a
 *                       first refresh at archTimerNowUs()), registerService()
 *   refreshAt(nowUs)    -> piano_hidsensors_refresh(nowUs) + republish properties
 *   readSensor(i, now, out) -> piano_hidsensors_read(...) + republish properties
 *   stop()/free()       -> piano_hidsensors_reset()
 */
#pragma once
#ifndef PIANO_SERVICES_HID_SENSORS_XNU_H
#define PIANO_SERVICES_HID_SENSORS_XNU_H

#include <IOKit/IOService.h>
#include "../HidSensorsService.h"

class PianoHidSensorsService : public IOService {
    OSDeclareDefaultStructors(PianoHidSensorsService)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Live refresh at a caller-supplied continuous-clock timestamp.  Returns false when
     * the service is not started, the core is not ACTIVE, or no stable snapshot could be
     * read; properties are republished in every case so stale values are withdrawn. */
    bool refreshAt(UINT64 nowUs);

    /* Read one sensor at nowUs.  On failure *out is zeroed.  Properties are republished
     * after an ACTIVE-stage read so ActiveSensorMask/values follow the new reading. */
    bool readSensor(UINT32 index, UINT64 nowUs, HidReading *out);

private:
    bool publishNumber(const char *key, UINT32 value);
    bool publishString(const char *key, const char *value);
    static void buildSensorKey(char *out, UINT32 index, const char *suffix);
    void publishMetadata();
    void publishState();

    bool started_;
};

#endif /* PIANO_SERVICES_HID_SENSORS_XNU_H */
