/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* hidsensors_test.cpp — host ASan/UBSan tests for the portable L4 HidSensors core.
 *
 * Drives the C ABI with real telemetry snapshots published through the L2.5 Contracts
 * (telemetryPublishThermal / telemetryPublishPower) and the real feature-switch store
 * (bootArgsStoreInit / featureGetStage).  Covers:
 *   - the exact six descriptors (names, usage pages/usages) and 16.16 conversion;
 *   - stage 0: zero telemetry read evidence, mask 0, gated calls;
 *   - stage 1: one survey snapshot, survey metadata, zero active sensors;
 *   - stage 2: descriptor table exposed, reads still gated;
 *   - stage 3: live values, partial battery packs, missing channels, negative rounding,
 *     saturation, 10 s default staleness, configured max age, backwards timestamps,
 *     stale/backwards reads clearing activeMask bits, and edge-case indices/out pointers.
 */
#include "types.h"
#include "BootArgsContract.h"
#include "HidSensorContract.h"
#include "PowerTelemetryContract.h"
#include "HidSensorsService.h"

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

static const UINT64 kT = 10000000ULL;

static void SetStage(UINT32 stage)
{
    char args[32];
    UINT32 len = 0u;
    const char *prefix = "piano-hidsensor=";

    while (prefix[len] != 0) {
        args[len] = prefix[len];
        ++len;
    }
    args[len++] = (char)('0' + (stage % 10u));
    args[len] = 0;
    CHECK(bootArgsStoreInit(args, "") == TRUE);
}

static void PublishThermalAll(INT32 eacc, INT32 pacc, INT32 gpu, INT32 batt, UINT64 nowUs)
{
    telemetryPublishThermal(eacc, TRUE, pacc, TRUE, gpu, TRUE, batt, TRUE, nowUs);
}

static void PublishThermalNone(UINT64 nowUs)
{
    telemetryPublishThermal(0, FALSE, 0, FALSE, 0, FALSE, 0, FALSE, nowUs);
}

static void PublishPower(BOOL p0v, INT32 p0mv, INT32 p0ma, BOOL p1v, INT32 p1mv, INT32 p1ma,
                         UINT64 nowUs)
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

static BOOL IsZeroReading(const HidReading &r)
{
    return (r.valid == FALSE && r.fixed16_16 == 0) ? TRUE : FALSE;
}

static void Prepare(UINT32 stage, UINT64 nowUs)
{
    piano_hidsensors_reset();
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    PublishThermalAll(41500, -5000, 37000, 28500, nowUs);
    PublishPower(TRUE, 4000, 1000, TRUE, 3800, 2500, nowUs);
    SetStage(stage);
}

static void testDescriptorTable(void)
{
    static const char *const names[6] = {
        HID_SENSOR_NAME_EACC_TEMP, HID_SENSOR_NAME_PACC_TEMP, HID_SENSOR_NAME_GPU_TEMP,
        HID_SENSOR_NAME_BATT_TEMP, HID_SENSOR_NAME_BATT_CURRENT,
        HID_SENSOR_NAME_BATT_VOLTAGE
    };
    UINT32 i;

    CHECK(HID_SENSOR_SENSOR_COUNT == 6u);
    CHECK(ARRAY_SIZE(piano_hidsensors_descriptor) == 6u);
    for (i = 0u; i < 6u; ++i) {
        CHECK(piano_hidsensors_descriptor[i].name != nullptr);
        CHECK(strcmp(piano_hidsensors_descriptor[i].name, names[i]) == 0);
        if (i < 4u) {
            CHECK(piano_hidsensors_descriptor[i].usagePage == 0xFF00u);
            CHECK(piano_hidsensors_descriptor[i].usage == 5u);
        } else if (i == 4u) {
            CHECK(piano_hidsensors_descriptor[i].usagePage == 0xFF08u);
            CHECK(piano_hidsensors_descriptor[i].usage == 2u);
        } else {
            CHECK(piano_hidsensors_descriptor[i].usagePage == 0xFF08u);
            CHECK(piano_hidsensors_descriptor[i].usage == 3u);
        }
    }
    CHECK(piano_hidsensors_descriptor[0].usagePage == HID_SENSOR_USAGE_PAGE_TEMP);
    CHECK(piano_hidsensors_descriptor[0].usage == HID_SENSOR_USAGE_TEMP);
    CHECK(piano_hidsensors_descriptor[4].usagePage == HID_SENSOR_USAGE_PAGE_POWER);
    CHECK(piano_hidsensors_descriptor[4].usage == HID_SENSOR_USAGE_CURRENT);
    CHECK(piano_hidsensors_descriptor[5].usagePage == HID_SENSOR_USAGE_PAGE_POWER);
    CHECK(piano_hidsensors_descriptor[5].usage == HID_SENSOR_USAGE_VOLTAGE);

    /* Contract helpers: fixed-point rounding, negative rounding and saturation. */
    CHECK(hidSensorFixed16_16(1000, 1000) == 65536);
    CHECK(hidSensorFixed16_16(-1000, 1000) == -65536);
    CHECK(hidSensorFixed16_16(41500, 1000) == 2719744);
    CHECK(hidSensorFixed16_16(-5000, 1000) == -327680);
    CHECK(hidSensorFixed16_16(1000000000000LL, 1) == 0x7FFFFFFF);
    CHECK(hidSensorFixed16_16(-1000000000000LL, 1) == (-0x7FFFFFFF - 1));
    CHECK(hidSensorFixed16_16(1000, 0) == 0);
}

static void testStage0(void)
{
    const HidSensorSurvey *survey;
    HidReading r;

    Prepare(0u, kT);
    piano_hidsensors_reset();
    CHECK(piano_hidsensors_max_age_us() == PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US);
    CHECK(piano_hidsensors_max_age_us() == 10000000ULL);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);

    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_descriptors() == nullptr);

    survey = piano_hidsensors_survey();
    CHECK(survey != nullptr);
    CHECK(survey->snapshotReadable == FALSE);
    CHECK(survey->identityValid == FALSE);
    CHECK(survey->channelMask == 0u);
    CHECK(survey->sampleContinuousUs == 0u);
    CHECK(survey->cpuCount == 0u);

    r.valid = TRUE;
    r.fixed16_16 = 123;
    CHECK(piano_hidsensors_refresh(kT) == FALSE);
    CHECK(piano_hidsensors_read(0u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(0u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
}

static void testStage1Survey(void)
{
    const HidSensorSurvey *survey;
    HidReading r;

    Prepare(1u, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_descriptors() == nullptr);

    survey = piano_hidsensors_survey();
    CHECK(survey != nullptr);
    CHECK(survey->snapshotReadable == TRUE);
    CHECK(survey->identityValid == TRUE);
    CHECK(strcmp(survey->board, "piano") == 0);
    CHECK(strcmp(survey->soc, "SM8750") == 0);
    CHECK(survey->cpuCount == 8u);
    CHECK(survey->channelMask == 0x3Fu);
    CHECK(survey->sampleContinuousUs == kT);

    r.valid = TRUE;
    r.fixed16_16 = 777;
    CHECK(piano_hidsensors_refresh(kT) == FALSE);
    CHECK(IsZeroReading(r) == FALSE); /* untouched by a gated refresh */
    CHECK(piano_hidsensors_read(0u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(5u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* Stage 1 read the snapshot exactly once at init: wiping telemetry afterwards and
     * calling refresh/read must not overwrite (or re-read into) the survey. */
    telemetryReset();
    CHECK(piano_hidsensors_refresh(kT) == FALSE);
    CHECK(piano_hidsensors_read(0u, kT, &r) == FALSE);
    survey = piano_hidsensors_survey();
    CHECK(survey->snapshotReadable == TRUE);
    CHECK(survey->channelMask == 0x3Fu);
    CHECK(survey->sampleContinuousUs == kT);
    CHECK(piano_hidsensors_active_mask() == 0u);
}

static void testStage2Descriptors(void)
{
    const HidSensorDescriptor *table;
    const HidSensorSurvey *survey;
    HidReading r;
    UINT32 i;

    Prepare(2u, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INIT);

    table = piano_hidsensors_descriptors();
    CHECK(table == &piano_hidsensors_descriptor[0]);
    CHECK(table != nullptr);
    for (i = 0u; i < 6u; ++i) {
        CHECK(table[i].name == piano_hidsensors_descriptor[i].name);
        CHECK(table[i].usagePage == piano_hidsensors_descriptor[i].usagePage);
        CHECK(table[i].usage == piano_hidsensors_descriptor[i].usage);
    }

    survey = piano_hidsensors_survey();
    CHECK(survey->snapshotReadable == TRUE);
    CHECK(survey->channelMask == 0x3Fu);
    CHECK(piano_hidsensors_active_mask() == 0u);

    CHECK(piano_hidsensors_refresh(kT) == FALSE);
    CHECK(piano_hidsensors_read(4u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(4u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* Active reads remain gated even after telemetry changes. */
    telemetryReset();
    CHECK(piano_hidsensors_refresh(kT) == FALSE);
    CHECK(piano_hidsensors_read(0u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_descriptors() == &piano_hidsensors_descriptor[0]);
}

static void testStage3Full(void)
{
    HidReading r;

    Prepare(3u, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_hidsensors_active_mask() == 0u); /* live state empty until refresh/read */
    CHECK(piano_hidsensors_descriptors() == &piano_hidsensors_descriptor[0]);

    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_active_mask() == PIANO_HIDSENSORS_ACTIVE_MASK_ALL);

    CHECK(piano_hidsensors_read(0u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 2719744); /* 41.5 C */
    CHECK(piano_hidsensors_read(1u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == -327680); /* -5.0 C */
    CHECK(piano_hidsensors_read(2u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 2424832); /* 37.0 C */
    CHECK(piano_hidsensors_read(3u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 1867776); /* 28.5 C */
    CHECK(piano_hidsensors_read(4u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 229376); /* (1000+2500)/1000 = 3.5 A */
    CHECK(piano_hidsensors_read(5u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 255590); /* (4000+3800)/2000 = 3.9 V */
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);

    /* last_reading is the cached view of the last refresh (no new telemetry read). */
    CHECK(piano_hidsensors_last_reading(0u, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 2719744);
    CHECK(piano_hidsensors_last_reading(5u, &r) == TRUE);
    CHECK(r.fixed16_16 == 255590);
    CHECK(piano_hidsensors_last_reading(6u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(0u, nullptr) == FALSE);

    /* last_reading still reflects the last refresh after telemetry is wiped. */
    telemetryReset();
    CHECK(piano_hidsensors_last_reading(4u, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 229376);
    /* ... while a live refresh/read observes the new (empty) snapshot. */
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_last_reading(4u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(4u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
}

static void testExtremes(void)
{
    HidReading r;

    /* Very large temperatures saturate to INT32_MAX / INT32_MIN in 16.16. */
    piano_hidsensors_reset();
    telemetryReset();
    SetStage(3u);
    telemetryPublishThermal(2147483647, TRUE, -2147483647 - 1, TRUE, 0, TRUE, 1000, TRUE,
                            kT);
    PublishPower(TRUE, 4000, 0, TRUE, 3800, 0, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(0u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 0x7FFFFFFF);
    CHECK(piano_hidsensors_read(1u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == (-0x7FFFFFFF - 1));
    CHECK(piano_hidsensors_read(3u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 65536); /* 1.0 C */
}

static void testPartialPacks(void)
{
    HidReading r;

    piano_hidsensors_reset();
    telemetryReset();
    SetStage(3u);
    PublishThermalAll(10000, 10000, 10000, 10000, kT);

    /* Only pack 0 valid: current = pack0Ma/1000, voltage = pack0Mv/1000. */
    PublishPower(TRUE, 4200, 1500, FALSE, 0, 0, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(4u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 98304); /* 1.5 A */
    CHECK(piano_hidsensors_read(5u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 275251); /* 4.2 V */

    /* Only pack 1 valid (negative current exercises signed rounding). */
    PublishPower(FALSE, 0, 0, TRUE, 3700, -800, kT);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(4u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == -52429); /* -0.8 A */
    CHECK(piano_hidsensors_read(5u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 242483); /* 3.7 V */

    /* Both packs invalid: only current and voltage are withdrawn. */
    PublishPower(FALSE, 0, 0, FALSE, 0, 0, kT);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x0Fu);
    CHECK(piano_hidsensors_read(4u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(5u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(4u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(0u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 655360); /* 10.0 C */
    CHECK(piano_hidsensors_active_mask() == 0x0Fu);
}

static void testMissingChannels(void)
{
    HidReading r;

    piano_hidsensors_reset();
    telemetryReset();
    SetStage(3u);
    telemetryPublishThermal(41000, TRUE, 0, FALSE, 0, FALSE, 0, FALSE, kT);
    PublishPower(FALSE, 0, 0, FALSE, 0, 0, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x01u);
    CHECK(piano_hidsensors_read(0u, kT, &r) == TRUE);
    CHECK(r.valid == TRUE && r.fixed16_16 == 2686976); /* 41.0 C */
    CHECK(piano_hidsensors_read(1u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(2u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(3u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(4u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_read(5u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x01u);

    /* A later refresh with all channels missing clears even the previously valid bit. */
    PublishThermalNone(kT + 5u);
    PublishPower(FALSE, 0, 0, FALSE, 0, 0, kT + 5u);
    CHECK(piano_hidsensors_refresh(kT + 5u) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_read(0u, kT + 5u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
}

static void testStalenessAndMaxAge(void)
{
    HidReading r;

    piano_hidsensors_reset();
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    PublishThermalAll(30000, 31000, 32000, 33000, kT);
    PublishPower(TRUE, 3900, 1200, TRUE, 3850, 1300, kT);
    SetStage(3u);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_max_age_us() == 10000000ULL);

    /* Default 10 s window: exactly max age is fresh, one microsecond past is stale. */
    CHECK(piano_hidsensors_refresh(kT + 10000000ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(0u, kT + 10000000ULL, &r) == TRUE);
    CHECK(r.valid == TRUE);

    r.valid = TRUE;
    r.fixed16_16 = 42;
    CHECK(piano_hidsensors_read(0u, kT + 10000001ULL, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u); /* stale snapshot withdrew every bit */
    CHECK(piano_hidsensors_last_reading(0u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);

    /* Recover with a fresh snapshot, then read far in the past (backwards timestamp). */
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(2u, kT - 1ULL, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* refresh() with a backwards timestamp reads the snapshot but advertises nothing. */
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_refresh(kT - 1ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_last_reading(2u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);

    /* Configurable max age. */
    piano_hidsensors_set_max_age_us(1000ULL);
    CHECK(piano_hidsensors_max_age_us() == 1000ULL);
    CHECK(piano_hidsensors_refresh(kT + 1000ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(5u, kT + 1001ULL, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* Zero max age accepts only the exact sample timestamp. */
    piano_hidsensors_set_max_age_us(0ULL);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(1u, kT, &r) == TRUE);
    CHECK(piano_hidsensors_refresh(kT + 1ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* reset() restores INERT and the default 10 s window. */
    piano_hidsensors_reset();
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_max_age_us() == PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US);
}

static void testConfiguredBEFOREInit(void)
{
    HidReading r;
    const UINT64 now = 70000000ULL;

    piano_hidsensors_reset();
    telemetryReset();
    piano_hidsensors_set_max_age_us(123456ULL);
    PublishThermalAll(10000, 10000, 10000, 10000, now);
    PublishPower(TRUE, 4000, 1000, TRUE, 3800, 1000, now);
    SetStage(3u);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_max_age_us() == 123456ULL); /* init preserves configuration */
    CHECK(piano_hidsensors_refresh(now + 123456ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);
    CHECK(piano_hidsensors_read(0u, now + 123456ULL, &r) == TRUE);
    CHECK(piano_hidsensors_refresh(now + 123457ULL) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_read(0u, now + 123457ULL, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);

    piano_hidsensors_reset();
    CHECK(piano_hidsensors_max_age_us() == PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US);
}

static void testIndexAndOutEdges(void)
{
    HidReading r;

    Prepare(3u, kT);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_refresh(kT) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);

    CHECK(piano_hidsensors_read(0u, kT, nullptr) == FALSE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu);

    r.valid = TRUE;
    r.fixed16_16 = 99;
    CHECK(piano_hidsensors_read(6u, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    r.valid = TRUE;
    r.fixed16_16 = 99;
    CHECK(piano_hidsensors_read(0xFFFFFFFFu, kT, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_active_mask() == 0x3Fu); /* invalid index changes nothing */

    CHECK(piano_hidsensors_last_reading(0xFFFFFFFFu, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
    CHECK(piano_hidsensors_last_reading(6u, &r) == FALSE);
    CHECK(IsZeroReading(r) == TRUE);
}

static void testSurveyMetadataEdges(void)
{
    const HidSensorSurvey *survey;

    /* identityValid requires both strings; channelMask reflects only present channels. */
    piano_hidsensors_reset();
    telemetryReset();
    telemetryInitIdentity("", "SM8750", 4u);
    telemetryPublishThermal(12345, TRUE, 0, FALSE, 0, FALSE, 0, FALSE, kT);
    PublishPower(FALSE, 0, 0, FALSE, 0, 0, kT);
    SetStage(1u);
    CHECK(piano_hidsensors_init() == TRUE);
    survey = piano_hidsensors_survey();
    CHECK(survey->snapshotReadable == TRUE);
    CHECK(survey->identityValid == FALSE);
    CHECK(survey->board[0] == 0);
    CHECK(strcmp(survey->soc, "SM8750") == 0);
    CHECK(survey->cpuCount == 4u);
    CHECK(survey->channelMask == 0x01u);
    CHECK(survey->sampleContinuousUs == kT);
    CHECK(piano_hidsensors_active_mask() == 0u);

    /* Long identity strings are bounded to 15 characters + NUL (telemetry and survey). */
    piano_hidsensors_reset();
    telemetryReset();
    telemetryInitIdentity("0123456789ABCDEFGHIJ", "9876543210ZYXWVUTSRQ", 1u);
    PublishThermalNone(kT);
    PublishPower(FALSE, 0, 0, FALSE, 0, 0, kT);
    SetStage(1u);
    CHECK(piano_hidsensors_init() == TRUE);
    survey = piano_hidsensors_survey();
    CHECK(survey->snapshotReadable == TRUE);
    CHECK(survey->identityValid == TRUE);
    CHECK(strlen(survey->board) == 15u);
    CHECK(strcmp(survey->board, "0123456789ABCDE") == 0);
    CHECK(strlen(survey->soc) == 15u);
    CHECK(strcmp(survey->soc, "9876543210ZYXWV") == 0);
    CHECK(survey->channelMask == 0u);
    CHECK(survey->cpuCount == 1u);
}

static void testInvalidStageFallsBack(void)
{
    /* Out-of-range stage text falls back to INERT in featureGetStage(). */
    piano_hidsensors_reset();
    telemetryReset();
    PublishThermalAll(10000, 10000, 10000, 10000, kT);
    PublishPower(TRUE, 4000, 1000, TRUE, 3800, 1000, kT);
    CHECK(bootArgsStoreInit("piano-hidsensor=9", "") == TRUE);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(piano_hidsensors_active_mask() == 0u);
    CHECK(piano_hidsensors_survey()->snapshotReadable == FALSE);

    /* Default boot args (no switch) also select INERT. */
    piano_hidsensors_reset();
    CHECK(bootArgsStoreInit("", "") == TRUE);
    CHECK(piano_hidsensors_init() == TRUE);
    CHECK(piano_hidsensors_stage() == DRV_STAGE_INERT);
    CHECK(piano_hidsensors_active_mask() == 0u);
}

int main(void)
{
    testDescriptorTable();
    testStage0();
    testStage1Survey();
    testStage2Descriptors();
    testStage3Full();
    testExtremes();
    testPartialPacks();
    testMissingChannels();
    testStalenessAndMaxAge();
    testConfiguredBEFOREInit();
    testIndexAndOutEdges();
    testSurveyMetadataEdges();
    testInvalidStageFallsBack();

    if (gFailures != 0) {
        fprintf(stderr, "hidsensors_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("hidsensors_test: PASS: %d checks\n", gChecks);
    return 0;
}
