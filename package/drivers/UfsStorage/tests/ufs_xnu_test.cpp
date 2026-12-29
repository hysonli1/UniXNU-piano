/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ufs_xnu_test.cpp — host test for xnu/UfsStorageXnu.cpp against scripts/piano/mock_xnu.
 *
 * Covers the IOService wrapper:
 *   - stage 0 probe returns NULL with zero mapDeviceMemoryWithIndex() calls;
 *   - stage 1 start maps the fake UFSHCI buffer, probes, publishes properties, denies writes;
 *   - stage 3 with piano-ufs-write=1 maps, publishes write-enabled, and enforces the
 *     dual-boot write guard through checkAndSubmitWrite4k();
 *   - stage 3 with piano-ufs-write=0 still denies even with a registered GPT window;
 *   - stop() resets the driver state and releases the IOMemoryMap cleanly.
 */
#include "types.h"
#include "UfsStorageDriver.h"
#include "UfsStorageInternal.h"
#include "UfsAsyncEngine.h"
#include "UfsDualBootGuard.h"
#include "UfsHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "QcomSocConfig.h"
#include "ufs/QcomUfsHc.h"
#include "xnu/UfsStorageXnu.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>

#include <stdio.h>
#include <string.h>

using namespace piano::ufs;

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

/* OsProfile glue variable the wrapper must never mutate at stages 0..2. */
extern "C" volatile INT32 native_owner_root_accepted = 0;

static const UINT32 kRegsBytes = 0x3000u;
static UINT8 gRegs[kRegsBytes] __attribute__((aligned(16)));

static void resetRegs()
{
    memset(gRegs, 0, sizeof(gRegs));
    const UINT32 cap = 31u; /* NUTRS=31 -> 32 transfer slots */
    const UINT32 ver = 0x00000400u;
    const UINT32 hcs = 0x0000000Fu;
    memcpy(gRegs + QCOM_UFS_REG_CAP, &cap, sizeof(cap));
    memcpy(gRegs + QCOM_UFS_REG_VER, &ver, sizeof(ver));
    memcpy(gRegs + QCOM_UFS_REG_HCS, &hcs, sizeof(hcs));
}

static UINT32 regValue(UINT32 offset)
{
    UINT32 value = 0u;
    memcpy(&value, gRegs + offset, sizeof(value));
    return value;
}

struct TestEnv {
    IOService *provider;
    IODeviceMemory *memory;
};

static void envInit(TestEnv *env)
{
    memset(env, 0, sizeof(*env));
    resetRegs();
    env->memory = IODeviceMemory::withBuffer(gRegs, (IOByteCount)sizeof(gRegs),
                                             (IOPhysicalAddress)QCOM_SOC_UFS_MEM_BASE);
    env->provider = new IOService();
    env->provider->mockAddDeviceMemory(env->memory); /* retains */
    env->memory->release();                          /* provider owns the reference */
    env->memory = nullptr;
}

static void envFini(TestEnv *env)
{
    if (env->provider != nullptr) {
        env->provider->release();
        env->provider = nullptr;
    }
}

static void setArgs(const char *line)
{
    pianoBootArgsStoreReset();
    (void)pianoBootArgsStoreInit(line, "");
}

static unsigned long long numberProperty(IOService *service, const char *key)
{
    OSNumber *number = OSDynamicCast(OSNumber, service->getProperty(key));
    if (number == nullptr) {
        return 0xFFFFFFFFFFFFFFFFULL;
    }
    return number->unsigned64BitValue();
}

static bool boolProperty(IOService *service, const char *key)
{
    OSBoolean *value = OSDynamicCast(OSBoolean, service->getProperty(key));
    return value != nullptr && value->isTrue();
}

static void testStage0Probe()
{
    setArgs("");
    TestEnv env;
    envInit(&env);
    PianoUfsStorageService *service = new PianoUfsStorageService();
    service->mockSetProvider(env.provider);

    SInt32 score = 1234;
    CHECK(service->probe(env.provider, &score) == nullptr);
    CHECK(env.provider->mockMapCount() == 0u); /* zero mapDeviceMemoryWithIndex() calls */
    CHECK(service->hasMmioMap() == false);

    /* Direct start() at stage 0 must also refuse before mapping anything. */
    CHECK(service->start(env.provider) == false);
    CHECK(env.provider->mockMapCount() == 0u);
    CHECK(service->hasMmioMap() == false);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(native_owner_root_accepted == 0);

    service->release();
    envFini(&env);
}

static void testStage1Start()
{
    setArgs("piano-ufs=1");
    TestEnv env;
    envInit(&env);
    PianoUfsStorageService *service = new PianoUfsStorageService();
    service->mockSetProvider(env.provider);

    SInt32 score = 0;
    CHECK(service->probe(env.provider, &score) == service);
    CHECK(env.provider->mockMapCount() == 0u); /* probe itself never maps */

    CHECK(service->start(env.provider) == true);
    CHECK(env.provider->mockMapCount() == 1u);
    CHECK(service->mockRegistered() == true);
    CHECK(service->hasMmioMap() == true);
    CHECK(service->mappedLength() == (IOByteCount)sizeof(gRegs));

    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(numberProperty(service, "piano-stage") ==
          (unsigned long long)PIANO_DRV_STAGE_SURVEY);
    CHECK(numberProperty(service, "piano-ufs-publish-mode") ==
          (unsigned long long)PIANO_STORAGE_RAM_VOLATILE);
    CHECK(boolProperty(service, "piano-ufs-write-enabled") == false);

    const UfsDriverState *st = ufsStorageStateForTest();
    CHECK(st->probeOk == TRUE);
    CHECK(st->gptOk == FALSE); /* no read4k callback bound */
    CHECK(st->guard.windowCount == 0u);
    CHECK(st->engine.slotCount() == 32u); /* reset() pre-inits the default 31+1 pool */

    /* Stage 1 is a read-only survey: HCE stays 0 in the fake register file. */
    CHECK(regValue(QCOM_UFS_REG_HCE) == 0u);
    CHECK(regValue(QCOM_UFS_REG_CAP) == 31u);

    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(1u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(native_owner_root_accepted == 0);

    service->stop(env.provider);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(service->hasMmioMap() == false);
    CHECK(service->mappedLength() == 0);
    CHECK(piano_ufs_storage_check_write(0u, 300u, 1u) == FALSE);
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnNotPermitted);

    service->release();
    envFini(&env);
}

/* Install the synthetic LUN 0 GPT layout that the XNU read4k path would have parsed and
 * register the macos_apfs [200, 599] window. Stage/switch gates were set by init(). */
static void installApfsWindow(UfsDriverState *st)
{
    memset(&st->guard.gpt, 0, sizeof(st->guard.gpt));
    st->guard.gpt.valid = TRUE;
    st->guard.gpt.partitionCount = 1u;
    st->guard.gpt.firstUsable = 6u;
    st->guard.gpt.lastUsable = 2038u;
    st->guard.gpt.backupLba = 2047u;
    strcpy(st->guard.gpt.partitions[0].name, "macos_apfs");
    st->guard.gpt.partitions[0].firstLba = 200u;
    st->guard.gpt.partitions[0].lastLba = 599u;
    CHECK(ufsWriteGuardRegisterWindowByName(&st->guard, "macos_apfs") == TRUE);
}

static void testStage3WriteGuard()
{
    setArgs("piano-ufs=3 piano-ufs-mode=1 piano-ufs-write=1");
    TestEnv env;
    envInit(&env);
    PianoUfsStorageService *service = new PianoUfsStorageService();
    service->mockSetProvider(env.provider);

    SInt32 score = 0;
    CHECK(service->probe(env.provider, &score) == service);
    CHECK(service->start(env.provider) == true);
    CHECK(env.provider->mockMapCount() == 1u);
    CHECK(service->mockRegistered() == true);

    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_ufs_storage_write_enabled() == TRUE);
    CHECK(piano_ufs_storage_publish_mode() == PIANO_STORAGE_OFFICIAL_MULTI_WINDOW);
    CHECK(numberProperty(service, "piano-stage") == 3u);
    CHECK(numberProperty(service, "piano-ufs-publish-mode") == 1u);
    CHECK(boolProperty(service, "piano-ufs-write-enabled") == true);

    /* Stage 3 enabled the controller through the mapped window (HCE = 1). */
    CHECK(regValue(QCOM_UFS_REG_HCE) == 1u);
    CHECK(ufsStorageStateForTest()->windowOk == FALSE); /* no GPT scan callback */

    /* Without a registered GPT window every write is denied (fail closed). */
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 10u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(1u, 300u, 1u) == kIOReturnNotPermitted);

    installApfsWindow(ufsStorageStateForTest());
    CHECK(ufsStorageStateForTest()->guard.windowCount == 1u);

    /* Inside the registered macos_apfs window: accepted by the dual-boot guard. */
    CHECK(service->checkAndSubmitWrite4k(0u, 200u, 1u) == kIOReturnSuccess);
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnSuccess);
    CHECK(service->checkAndSubmitWrite4k(0u, 200u, 400u) == kIOReturnSuccess);
    CHECK(service->checkAndSubmitWrite4k(0u, 599u, 1u) == kIOReturnSuccess);

    /* Dual-boot guard: boundaries, GPT areas, denylisted partitions, LUN != 0. */
    CHECK(service->checkAndSubmitWrite4k(0u, 199u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 199u, 2u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 600u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 10u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 0u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 1u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 2039u, 5u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 0u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 0xFFFFFFFFFFFFFFFFULL, 1u) ==
          kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(1u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(native_owner_root_accepted == 0);

    service->stop(env.provider);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(service->hasMmioMap() == false);
    CHECK(service->mappedLength() == 0);
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(native_owner_root_accepted == 0);

    service->release();
    envFini(&env);
}

static void testStage3WriteSwitchOff()
{
    setArgs("piano-ufs=3 piano-ufs-write=0");
    TestEnv env;
    envInit(&env);
    PianoUfsStorageService *service = new PianoUfsStorageService();
    service->mockSetProvider(env.provider);

    CHECK(service->start(env.provider) == true);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_ufs_storage_write_enabled() == FALSE);
    CHECK(boolProperty(service, "piano-ufs-write-enabled") == false);
    CHECK(numberProperty(service, "piano-stage") == 3u);

    /* Even a valid registered window cannot authorize with piano-ufs-write=0. */
    installApfsWindow(ufsStorageStateForTest());
    CHECK(ufsStorageStateForTest()->guard.windowCount == 1u);
    CHECK(service->checkAndSubmitWrite4k(0u, 300u, 1u) == kIOReturnNotPermitted);
    CHECK(service->checkAndSubmitWrite4k(0u, 200u, 1u) == kIOReturnNotPermitted);
    CHECK(native_owner_root_accepted == 0);

    service->stop(env.provider);
    CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(service->hasMmioMap() == false);

    service->release();
    envFini(&env);
}

static void testStartFailureCleanups()
{
    /* 1. Wrong DT physical base must fail bindWindow(), skip registration, and release map. */
    setArgs("piano-ufs=1");
    resetRegs();
    {
        IOService *provider = new IOService();
        IODeviceMemory *memory = IODeviceMemory::withBuffer(
            gRegs, (IOByteCount)sizeof(gRegs), (IOPhysicalAddress)0x01D90000ULL);
        provider->mockAddDeviceMemory(memory);
        memory->release();

        PianoUfsStorageService *service = new PianoUfsStorageService();
        service->mockSetProvider(provider);
        CHECK(service->start(provider) == false);
        CHECK(service->mockRegistered() == false);
        CHECK(service->hasMmioMap() == false);

        service->release();
        provider->release();
    }

    /* 2. Probe failure (VER == 0 / HCS == 0) must call stop() and leave driver INERT. */
    setArgs("piano-ufs=1");
    {
        TestEnv env;
        envInit(&env);
        memset(gRegs, 0, sizeof(gRegs));

        PianoUfsStorageService *service = new PianoUfsStorageService();
        service->mockSetProvider(env.provider);
        CHECK(service->start(env.provider) == false);
        CHECK(service->mockRegistered() == false);
        CHECK(service->hasMmioMap() == false);
        CHECK(piano_ufs_storage_stage() == PIANO_DRV_STAGE_INERT);

        service->release();
        envFini(&env);
    }
}

int main()
{
    testStage0Probe();
    testStage1Start();
    testStage3WriteGuard();
    testStage3WriteSwitchOff();
    testStartFailureCleanups();

    if (gFailures != 0) {
        printf("ufs_xnu_test: FAIL: %d failure(s) in %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("ufs_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
