/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* nulleth_test.cpp — portable host tests for the L4 NullEthernet core
 * (NullEthernetService.cpp).  Covers the fixed identity constants, the 0..3 stage
 * ladder, the boot-wide stand-down latch, stop()/reset() semantics and TX accounting.
 */
#include "types.h"
#include "NullEthernetService.h"
#include "BootArgsContract.h"

#include <stdio.h>
#include <string.h>

static int gChecks = 0;
static int gFailures = 0;

static void checkFailed(const char *file, int line, const char *expr)
{
    ++gFailures;
    printf("FAIL %s:%d: %s\n", file, line, expr);
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++gChecks;                                                               \
        if (!(cond)) {                                                           \
            checkFailed(__FILE__, __LINE__, #cond);                              \
        }                                                                        \
    } while (0)

static const UINT8 kExpectedMac[6] = { 0x02u, 0x50u, 0x49u, 0x41u, 0x4Eu, 0x01u };

static void setSwitch(const char *line)
{
    bootArgsStoreReset();
    (VOID)bootArgsStoreInit(line, "");
}

static void resetWith(const char *line)
{
    piano_nulleth_reset();
    setSwitch(line);
}

static void testConstantsAndMac(void)
{
    const UINT8 *mac = piano_nulleth_mac();
    UINT8 copy[8] = { 0u };
    UINT8 tooSmall[6] = { 0u };

    CHECK(mac != nullptr);
    CHECK(memcmp(mac, kExpectedMac, sizeof(kExpectedMac)) == 0);
    CHECK((mac[0] & 0x01u) == 0u); /* unicast: I/G bit clear */
    CHECK((mac[0] & 0x02u) != 0u); /* locally administered: U/L bit set */
    CHECK(PIANO_NULLETH_MAC_LENGTH == 6u);
    CHECK(PIANO_NULLETH_LINK_SPEED == 1000000000ULL);
    CHECK(PIANO_NULLETH_FEATURE_NO_BSD_WAIT == 0x001u);
    CHECK(piano_nulleth_link_speed() == 1000000000ULL);
    CHECK(piano_nulleth_features() == PIANO_NULLETH_FEATURE_NO_BSD_WAIT);

    CHECK(strcmp(PIANO_NULLETH_PROP_MAC, "IOMACAddress") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_BUILTIN, "IOBuiltin") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_LINK_STATUS, "IOLinkStatus") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_LINK_SPEED, "IOLinkSpeed") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_FEATURES, "IOFeatures") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_ACTIVE, "PianoNullEthernetActive") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_STOOD_DOWN, "PianoNullEthernetStoodDown") == 0);
    CHECK(strcmp(PIANO_NULLETH_PROP_TX_DROPS, "PianoNullEthernetTxDrops") == 0);
    CHECK(strcmp(PIANO_NULLETH_PFN_STAND_DOWN, "PianoNullEthernetStandDown") == 0);

    CHECK(piano_nulleth_get_mac(nullptr, 6u) == FALSE);
    CHECK(piano_nulleth_get_mac(tooSmall, 5u) == FALSE);
    CHECK(tooSmall[0] == 0u); /* refused copy writes nothing */
    CHECK(piano_nulleth_get_mac(copy, 6u) == TRUE);
    CHECK(memcmp(copy, kExpectedMac, sizeof(kExpectedMac)) == 0);
    CHECK(piano_nulleth_get_mac(copy, 8u) == TRUE);
    CHECK(memcmp(copy, kExpectedMac, sizeof(kExpectedMac)) == 0);
}

static void testDefaultReset(void)
{
    resetWith("piano-nulleth=3");
    piano_nulleth_reset();

    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(piano_nulleth_tx_drops() == 0u);
    CHECK(piano_nulleth_drop_tx() == 0u); /* not active: no accounting */
    CHECK(piano_nulleth_link_status() == PIANO_NULLETH_LINK_STATUS_VALID);
}

static void testStage0Inert(void)
{
    resetWith("");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_link_status() == PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_drop_tx() == 0u);
    CHECK(piano_nulleth_tx_drops() == 0u);

    /* Explicit piano-nulleth=0 is the same inert default. */
    resetWith("piano-nulleth=0");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
}

static void testInvalidStagesAreInert(void)
{
    const char *const invalid[] = {
        "piano-nulleth=4",
        "piano-nulleth=99",
        "piano-nulleth=abc",
        "piano-nulleth=0x3",
        "piano-nulleth=",
        "piano-nulleth=-1",
        "xpiano-nulleth=3",
    };
    UINT32 i;

    for (i = 0u; i < (UINT32)(sizeof(invalid) / sizeof(invalid[0])); ++i) {
        resetWith(invalid[i]);
        CHECK(piano_nulleth_init() == TRUE);
        CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
        CHECK(piano_nulleth_is_active() == FALSE);
        CHECK(piano_nulleth_is_link_up() == FALSE);
    }
}

static void testStage1Survey(void)
{
    resetWith("piano-nulleth=1");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_link_status() == PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_drop_tx() == 0u); /* link down: no TX accounting */
    CHECK(piano_nulleth_tx_drops() == 0u);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
}

static void testStage2Init(void)
{
    resetWith("piano-nulleth=2");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INIT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_link_status() == PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_drop_tx() == 0u);
    CHECK(piano_nulleth_tx_drops() == 0u);
}

static void testStage3Active(void)
{
    resetWith("piano-nulleth=3");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_is_link_up() == TRUE);
    CHECK(piano_nulleth_link_status() ==
          (PIANO_NULLETH_LINK_STATUS_VALID | PIANO_NULLETH_LINK_STATUS_ACTIVE));
    CHECK(piano_nulleth_is_stood_down() == FALSE);

    CHECK(piano_nulleth_drop_tx() == 1u);
    CHECK(piano_nulleth_drop_tx() == 2u);
    CHECK(piano_nulleth_drop_tx() == 3u);
    CHECK(piano_nulleth_tx_drops() == 3u);

    /* The TX total survives a re-init at the same stage. */
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_is_link_up() == TRUE);
    CHECK(piano_nulleth_tx_drops() == 3u);
    CHECK(piano_nulleth_drop_tx() == 4u);

    /* Dropping the stage back to SURVEY keeps the link down. */
    setSwitch("piano-nulleth=1");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_tx_drops() == 4u);
    CHECK(piano_nulleth_drop_tx() == 4u);

    setSwitch("piano-nulleth=3");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_drop_tx() == 5u);
}

static void testStopDoesNotClearLatch(void)
{
    resetWith("piano-nulleth=3");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_drop_tx() == 1u);
    CHECK(piano_nulleth_drop_tx() == 2u);

    piano_nulleth_stop();
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(piano_nulleth_tx_drops() == 2u); /* counter survives stop() */
    CHECK(piano_nulleth_drop_tx() == 2u);  /* inactive: no increment */

    /* Without a latch, a fresh init re-reads the stage and comes back up. */
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_is_link_up() == TRUE);
    CHECK(piano_nulleth_tx_drops() == 2u);
    CHECK(piano_nulleth_drop_tx() == 3u);

    /* A latch set before stop() must survive stop(). */
    piano_nulleth_stand_down();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    piano_nulleth_stop();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_init() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_tx_drops() == 3u);
}

static void testStandDownLatch(void)
{
    resetWith("piano-nulleth=3");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_drop_tx() == 1u);
    CHECK(piano_nulleth_drop_tx() == 2u);

    piano_nulleth_stand_down();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_link_status() == PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_tx_drops() == 2u);
    CHECK(piano_nulleth_drop_tx() == 2u); /* no TX while stood down */

    /* Any later init() is refused until the explicit reset(). */
    CHECK(piano_nulleth_init() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);

    setSwitch("piano-nulleth=1");
    CHECK(piano_nulleth_init() == FALSE);
    setSwitch("piano-nulleth=2");
    CHECK(piano_nulleth_init() == FALSE);
    setSwitch("piano-nulleth=3");
    CHECK(piano_nulleth_init() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);

    /* Idempotent. */
    piano_nulleth_stand_down();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);

    piano_nulleth_reset();
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_tx_drops() == 0u);

    /* reset() cleared the latch: the configured stage is honoured again. */
    setSwitch("piano-nulleth=3");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_is_link_up() == TRUE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(piano_nulleth_drop_tx() == 1u);
}

static void testStandDownBeforeInit(void)
{
    resetWith("piano-nulleth=3");
    piano_nulleth_stand_down();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_init() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);

    piano_nulleth_reset();
    setSwitch("piano-nulleth=2");
    CHECK(piano_nulleth_init() == TRUE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INIT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
}

int main(void)
{
    testConstantsAndMac();
    testDefaultReset();
    testStage0Inert();
    testInvalidStagesAreInert();
    testStage1Survey();
    testStage2Init();
    testStage3Active();
    testStopDoesNotClearLatch();
    testStandDownLatch();
    testStandDownBeforeInit();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
