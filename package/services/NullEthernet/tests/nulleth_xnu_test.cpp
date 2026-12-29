/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* nulleth_xnu_test.cpp — host test for xnu/NullEthernetXnu.cpp against
 * scripts/piano/mock_xnu.
 *
 * Covers the IOService wrapper:
 *   - stage 0: probe() returns nullptr and start() returns false with ZERO
 *     mapDeviceMemoryWithIndex() calls (a dummy provider window would count a map);
 *   - stages 1/2: start() publishes the properties, link stays down;
 *   - stage 3: link up, TX drops counted and refreshed on stand-down;
 *   - callPlatformFunction("PianoNullEthernetStandDown") through both overloads:
 *     latch set, properties updated, unregisterService() called;
 *   - boot-wide latch makes later init()/probe()/start() refuse until reset();
 *   - stop()/free() never clear the latch.
 */
#include "types.h"
#include "NullEthernetService.h"
#include "BootArgsContract.h"
#include "xnu/NullEthernetXnu.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>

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

/* A dummy provider window: if the service ever called mapDeviceMemoryWithIndex(), the
 * provider's mockMapCount() would become non-zero.  The real nub has zero MMIO windows. */
static UINT8 gDummyWindow[0x1000];

static IOService *makeProvider(void)
{
    IOService *provider = new IOService();
    IODeviceMemory *window;

    if (provider == nullptr) {
        return nullptr;
    }
    window = IODeviceMemory::withBuffer(gDummyWindow, (IOByteCount)sizeof(gDummyWindow),
                                        (IOPhysicalAddress)0x10000000ULL);
    if (window != nullptr) {
        provider->mockAddDeviceMemory(window); /* retains */
        window->release();
    }
    return provider;
}

static void setSwitch(const char *line)
{
    bootArgsStoreReset();
    (VOID)bootArgsStoreInit(line, "");
}

static void resetAll(const char *line)
{
    piano_nulleth_reset();
    setSwitch(line);
}

static UINT64 numberProperty(IOService *service, const char *key)
{
    OSNumber *number = OSDynamicCast(OSNumber, service->getProperty(key));

    if (number == nullptr) {
        return 0xFFFFFFFFFFFFFFFFULL;
    }
    return (UINT64)number->unsigned64BitValue();
}

static unsigned int numberBits(IOService *service, const char *key)
{
    OSNumber *number = OSDynamicCast(OSNumber, service->getProperty(key));

    if (number == nullptr) {
        return 0u;
    }
    return number->numberOfBits();
}

static bool boolProperty(IOService *service, const char *key)
{
    OSBoolean *value = OSDynamicCast(OSBoolean, service->getProperty(key));

    return (value != nullptr) && value->isTrue();
}

static void checkMacProperty(IOService *service)
{
    OSData *data = OSDynamicCast(OSData, service->getProperty(PIANO_NULLETH_PROP_MAC));

    CHECK(data != nullptr);
    if (data != nullptr) {
        CHECK(data->getLength() == 6u);
        CHECK(memcmp(data->getBytesNoCopy(), kExpectedMac, sizeof(kExpectedMac)) == 0);
    }
}

static void checkCommonProperties(IOService *service, UINT64 active, UINT64 stoodDown,
                                  UINT64 txDrops, UINT32 linkStatus)
{
    CHECK(boolProperty(service, PIANO_NULLETH_PROP_BUILTIN));
    checkMacProperty(service);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_LINK_STATUS) == (UINT64)linkStatus);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_LINK_SPEED) ==
          PIANO_NULLETH_LINK_SPEED);
    CHECK(numberBits(service, PIANO_NULLETH_PROP_LINK_SPEED) == 64u);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_FEATURES) ==
          (UINT64)PIANO_NULLETH_FEATURE_NO_BSD_WAIT);
    CHECK(numberBits(service, PIANO_NULLETH_PROP_FEATURES) == 32u);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_ACTIVE) == active);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_STOOD_DOWN) == stoodDown);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_TX_DROPS) == txDrops);
    CHECK(numberBits(service, PIANO_NULLETH_PROP_TX_DROPS) == 64u);
}

static void testStage0Inert(void)
{
    IOService *provider;
    PianoNullEthernetService *service;
    SInt32 score = 1234;

    resetAll("");
    provider = makeProvider();
    service = new PianoNullEthernetService();
    CHECK(provider != nullptr);
    CHECK(service != nullptr);
    CHECK(service->init() == true);
    CHECK(service->probe(provider, &score) == nullptr);
    CHECK(score == 1234);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(service->start(provider) == false);
    CHECK(provider->mockMapCount() == 0u); /* zero mapDeviceMemoryWithIndex() calls */
    CHECK(service->mockRegistered() == false);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(service->getProperty(PIANO_NULLETH_PROP_MAC) == nullptr);
    CHECK(service->probe(nullptr, &score) == nullptr);
    CHECK(service->start(nullptr) == false);
    service->release();
    provider->release();

    /* Invalid switch values fall back to the inert stage in Contracts. */
    resetAll("piano-nulleth=4");
    provider = makeProvider();
    service = new PianoNullEthernetService();
    CHECK(service->init() == true);
    CHECK(service->probe(provider, &score) == nullptr);
    CHECK(service->start(provider) == false);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    service->release();
    provider->release();
}

static void testStage1Survey(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();
    SInt32 score = 0;

    resetAll("piano-nulleth=1");
    CHECK(service->init() == true);
    CHECK(service->probe(provider, &score) == static_cast<IOService *>(service));
    CHECK(score == 1000);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered() == true);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(piano_nulleth_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    checkCommonProperties(service, 0u, 0u, 0u, PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_drop_tx() == 0u); /* link down: TX not counted */

    service->stop(provider);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_ACTIVE) == 0u);
    service->release();
    provider->release();
}

static void testStage2Init(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();
    SInt32 score = 0;

    resetAll("piano-nulleth=2");
    CHECK(service->init() == true);
    CHECK(service->probe(provider, &score) == static_cast<IOService *>(service));
    CHECK(score == 1000);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered() == true);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INIT);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    checkCommonProperties(service, 0u, 0u, 0u, PIANO_NULLETH_LINK_STATUS_VALID);
    service->stop(provider);
    service->release();
    provider->release();
}

static void testStage3ActiveAndStandDown(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();
    PianoNullEthernetService *blocked;
    SInt32 score = 0;

    resetAll("piano-nulleth=3");
    CHECK(service->init() == true);
    CHECK(service->probe(provider, &score) == static_cast<IOService *>(service));
    CHECK(score == 1000);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered() == true);
    CHECK(provider->mockMapCount() == 0u);
    CHECK(piano_nulleth_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_nulleth_is_active() == TRUE);
    CHECK(piano_nulleth_is_link_up() == TRUE);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    checkCommonProperties(service, 1u, 0u, 0u,
                          PIANO_NULLETH_LINK_STATUS_VALID |
                          PIANO_NULLETH_LINK_STATUS_ACTIVE);
    CHECK(piano_nulleth_drop_tx() == 1u);
    CHECK(piano_nulleth_drop_tx() == 2u);
    CHECK(piano_nulleth_drop_tx() == 3u);
    CHECK(piano_nulleth_tx_drops() == 3u);

    /* const char * overload: latch, republish state, unregisterService(), success. */
    CHECK(service->callPlatformFunction(PIANO_NULLETH_PFN_STAND_DOWN, true, nullptr,
                                        nullptr, nullptr, nullptr) == kIOReturnSuccess);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(service->mockRegistered() == false);
    checkCommonProperties(service, 0u, 1u, 3u, PIANO_NULLETH_LINK_STATUS_VALID);
    CHECK(piano_nulleth_drop_tx() == 3u); /* no accounting while stood down */

    /* Latch refuses probe(), start() and a fresh instance's init(). */
    score = 0;
    CHECK(service->probe(provider, &score) == nullptr);
    CHECK(score == 0);
    CHECK(service->start(provider) == false);
    CHECK(service->mockRegistered() == false);
    CHECK(provider->mockMapCount() == 0u);
    blocked = new PianoNullEthernetService();
    CHECK(blocked->init() == false);
    blocked->release();
    CHECK(piano_nulleth_is_stood_down() == TRUE);

    /* Explicit host-test reset re-arms the same instance. */
    piano_nulleth_reset();
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(service->probe(provider, &score) == static_cast<IOService *>(service));
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered() == true);
    CHECK(piano_nulleth_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_nulleth_is_active() == TRUE);
    checkCommonProperties(service, 1u, 0u, 0u,
                          PIANO_NULLETH_LINK_STATUS_VALID |
                          PIANO_NULLETH_LINK_STATUS_ACTIVE);
    service->stop(provider);
    service->release();
    provider->release();
}

static void testOssymbolStandDownAndDelegation(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();
    OSSymbol *symbol;
    OSSymbol *unknown;

    resetAll("piano-nulleth=3");
    CHECK(service->init() == true);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered() == true);
    CHECK(piano_nulleth_drop_tx() == 1u);

    symbol = OSSymbol::withCString(PIANO_NULLETH_PFN_STAND_DOWN);
    CHECK(symbol != nullptr);
    CHECK(service->callPlatformFunction(symbol, false, nullptr, nullptr, nullptr,
                                        nullptr) == kIOReturnSuccess);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(service->mockRegistered() == false);
    checkCommonProperties(service, 0u, 1u, 1u, PIANO_NULLETH_LINK_STATUS_VALID);
    symbol->release();

    /* Unknown names delegate to IOService::callPlatformFunction(). */
    CHECK(service->callPlatformFunction("PianoNullEthernetUnknown", true, nullptr,
                                        nullptr, nullptr, nullptr) ==
          kIOReturnUnsupported);
    unknown = OSSymbol::withCString("PianoNullEthernetUnknown");
    CHECK(unknown != nullptr);
    CHECK(service->callPlatformFunction(unknown, true, nullptr, nullptr, nullptr,
                                        nullptr) == kIOReturnUnsupported);
    unknown->release();

    /* release() runs free(); the boot-wide latch must survive it. */
    service->release();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    piano_nulleth_reset();
    provider->release();
}

static void testStopAndFreePreserveLatch(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();
    PianoNullEthernetService *blocked;

    resetAll("piano-nulleth=3");
    CHECK(service->init() == true);
    CHECK(service->start(provider) == true);
    CHECK(piano_nulleth_drop_tx() == 1u);
    service->stop(provider);
    CHECK(piano_nulleth_is_stood_down() == FALSE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    CHECK(piano_nulleth_stage() == DRV_STAGE_INERT);
    CHECK(piano_nulleth_tx_drops() == 1u);

    /* Latch set directly, then stop() and an init() of a new instance. */
    piano_nulleth_stand_down();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    service->stop(provider);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    blocked = new PianoNullEthernetService();
    CHECK(blocked->init() == false);
    blocked->release();
    CHECK(piano_nulleth_is_stood_down() == TRUE);

    /* free() also keeps the latch. */
    service->release();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(piano_nulleth_is_link_up() == FALSE);
    piano_nulleth_reset();
    provider->release();
}

static void testStandDownWithoutStart(void)
{
    IOService *provider = makeProvider();
    PianoNullEthernetService *service = new PianoNullEthernetService();

    resetAll("piano-nulleth=3");
    CHECK(service->init() == true);
    CHECK(service->callPlatformFunction(PIANO_NULLETH_PFN_STAND_DOWN, true, nullptr,
                                        nullptr, nullptr, nullptr) == kIOReturnSuccess);
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    CHECK(piano_nulleth_is_active() == FALSE);
    CHECK(service->mockRegistered() == false);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_STOOD_DOWN) == 1u);
    CHECK(numberProperty(service, PIANO_NULLETH_PROP_ACTIVE) == 0u);
    CHECK(service->probe(provider, nullptr) == nullptr);
    CHECK(service->start(provider) == false);
    service->release();
    CHECK(piano_nulleth_is_stood_down() == TRUE);
    piano_nulleth_reset();
    provider->release();
}

int main(void)
{
    testStage0Inert();
    testStage1Survey();
    testStage2Init();
    testStage3ActiveAndStandDown();
    testOssymbolStandDownAndDelegation();
    testStopAndFreePreserveLatch();
    testStandDownWithoutStart();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
