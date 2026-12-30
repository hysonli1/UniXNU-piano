/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host verification suite for package/services/Bootstrap (L4 bootstrap glue).
 *
 * Compiled with -std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Werror
 * -Wframe-larger-than=2048 -DPIANO_KERNEL_BUILD=1 -DBOARD_INIT_HOST_TEST=1
 * against scripts/piano/mock_xnu (XNU/IOKit shim) and the real Contracts.c,
 * BoardInit.cpp, InitTable.cpp, BootLog.cpp, ArchTimer.cpp and DebugUtil.cpp.
 *
 * Covers:
 *   1. all 19 string-only L3/L4 DT personalities (7 IOPlatformDevice + 12 BoardNub);
 *   2. the 12 declarative BoardNub descriptors (< 16 MiB QUPv3 / SPMI / TSENS / TLMM / SCMI / RPMh / USB / ADSP + software L4 nubs)
 *      and their published IOService children (compareName, properties, device memory,
 *      zero stage-0 map() calls, idempotency, and ASan/LSan clean teardown);
 *   3. end-to-end BootstrapService::start(): legacy boot-args + /chosen OSData
 *      piano-boot-args, DebugUtil TAG_CORE masks, feature stage switches, telemetry
 *      identity, all 19 personalities in gIOCatalogue, early/storage/late hook order,
 *      and idempotency on a second start()/run();
 *   4. direct bootstrap_run()/run_late()/reset() with a caller BootLog: checkpoint
 *      tag/value, no-op repeat, too-small boot-log buffer left untouched, oversized
 *      merged boot-args falling back to INERT;
 *   5. the /chosen OSString path (no trailing NUL) and OSData truncation at 4096 chars.
 */
#include "types.h"

#include <cstdio>
#include <cstring>

#include "BootstrapService.h"
#include "BootArgsContract.h"
#include "PowerTelemetryContract.h"
#include "BoardInit.h"
#include "BoardIdentity.h"
#include "BusMap.h"
#include "QcomSocConfig.h"
#include "bootlog/BootLog.h"
#include "debug/DebugUtil.h"

#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSContainers.h>
#include "xnu/BootstrapXnu.h"

/* Strong XNU seams provided by xnu/BootstrapXnu.cpp. */
extern "C" BOOL debug_bootarg_u64(const CHAR8 *key, UINT64 *outValue);
extern "C" VOID debug_console_log_write(const CHAR8 *str);

namespace {

UINT32 gChecks = 0u;
UINT32 gFailures = 0u;

void Check(bool cond, const char *expr, int line)
{
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::printf("FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

/* Hook injection for BoardInit.cpp compiled with BOARD_INIT_HOST_TEST. */
UINT32 gHookOrder[8];
UINT32 gHookOrderCount = 0u;

void RecordHook(UINT32 id)
{
    if (gHookOrderCount < ARRAY_SIZE(gHookOrder)) {
        gHookOrder[gHookOrderCount++] = id;
    }
}

VOID HookHwmon(VOID)
{
    RecordHook(1u);
    board_hwmon_init();
}

VOID HookAppsSmmu(VOID)
{
    RecordHook(2u);
}

VOID HookUfs(VOID)
{
    RecordHook(3u);
}

VOID HookLate(VOID)
{
    RecordHook(4u);
}

BoardInitHooks MakeHooks()
{
    BoardInitHooks hooks = {
        HookHwmon, HookAppsSmmu, HookUfs, HookLate,
    };
    return hooks;
}

/* Clear bootstrap flags, Contracts boot-args store, the InitTable and re-install hooks. */
void ResetAll(void)
{
    BoardInitHooks hooks = MakeHooks();
    bootstrap_reset();
    init_table_reset_for_test();
    gHookOrderCount = 0u;
    board_init_set_hooks_for_test(&hooks);
}

/* .bss test buffers (never on the 2048-byte-budgeted stack). */
BootLog gTestBootLog;
UINT8 gBigAdtData[BOOTARGS_EXTENDED_MAX + 100u];
CHAR8 gBigBootArgs[BOOTARGS_EXTENDED_MAX + 64u];

struct PersonalityExpect {
    const char *ioClass;
    const char *providerClass;
    const char *ionameMatch;
    const char *bundleId;
};

const PersonalityExpect kPersonalityExpect[] = {
    { "UfsStorageService", "IOPlatformDevice", "xiaomi,piano-ufs",
      "org.unixnu.piano.UfsStorage" },
    { "UfsStorageService", "IOPlatformDevice", "qcom,sm8750-ufshc",
      "org.unixnu.piano.UfsStorage" },
    { "UfsStorageService", "IOPlatformDevice", "qcom,ufshc",
      "org.unixnu.piano.UfsStorage" },
    { "BacklightService", "IOPlatformDevice", "xiaomi,piano-backlight",
      "org.unixnu.piano.Backlight" },
    { "BacklightService", "IOPlatformDevice", "kinetic,ktz8866",
      "org.unixnu.piano.Backlight" },
    { "TouchService", "IOPlatformDevice", "xiaomi,piano-touch",
      "org.unixnu.piano.Touch" },
    { "TouchService", "IOPlatformDevice", "novatek,nt36532e",
      "org.unixnu.piano.Touch" },
    { "BacklightService", "BoardNub", "xiaomi,piano-backlight",
      "org.unixnu.piano.Backlight" },
    { "TouchService", "BoardNub", "xiaomi,piano-touch",
      "org.unixnu.piano.Touch" },
    { "PowerBatteryService", "BoardNub", "xiaomi,piano-power",
      "org.unixnu.piano.PowerBattery" },
    { "ThermalService", "BoardNub", "xiaomi,piano-thermal",
      "org.unixnu.piano.Thermal" },
    { "KeyboardService", "BoardNub", "xiaomi,piano-keyboard",
      "org.unixnu.piano.Keyboard" },
    { "ButtonsService", "BoardNub", "xiaomi,piano-buttons",
      "org.unixnu.piano.Buttons" },
    { "NullEthernetService", "BoardNub", "xiaomi,piano-nulleth",
      "org.unixnu.piano.NullEthernet" },
    { "AppleSmcService", "BoardNub", "xiaomi,piano-smc",
      "org.unixnu.piano.AppleSmc" },
    { "HidSensorsService", "BoardNub", "xiaomi,piano-hidsensors",
      "org.unixnu.piano.HidSensors" },
    { "PolicyService", "BoardNub", "xiaomi,piano-policy",
      "org.unixnu.piano.Policy" },
    { "UsbService", "BoardNub", "xiaomi,piano-usb",
      "org.unixnu.piano.Usb" },
    { "AdspService", "BoardNub", "xiaomi,piano-adsp",
      "org.unixnu.piano.Adsp" },
    { "WifiService", "BoardNub", "xiaomi,piano-wifi",
      "org.unixnu.piano.Wifi" },
    { "BluetoothService", "BoardNub", "xiaomi,piano-bluetooth",
      "org.unixnu.piano.Bluetooth" },
    { "AudioService", "BoardNub", "xiaomi,piano-audio",
      "org.unixnu.piano.Audio" },
    { "SensorsService", "BoardNub", "xiaomi,piano-sensors",
      "org.unixnu.piano.Sensors" },
};

constexpr UINT32 kExpectedPersonalityCount = (UINT32)ARRAY_SIZE(kPersonalityExpect);
constexpr UINT32 kExpectedNubCount = 16u;

void TestPersonalities(void)
{
    UINT32 count = 0u;
    const BootstrapDtPersonality *table = bootstrap_personalities(&count);

    CHECK(table != nullptr);
    CHECK(count == kExpectedPersonalityCount);
    CHECK(bootstrap_personalities(nullptr) == table);
    if (table == nullptr) {
        return;
    }
    for (UINT32 i = 0u; i < kExpectedPersonalityCount; ++i) {
        CHECK(table[i].ioClass != nullptr);
        CHECK(table[i].providerClass != nullptr);
        CHECK(table[i].ionameMatch != nullptr);
        CHECK(table[i].bundleId != nullptr);
        CHECK(table[i].probeScore == 1000u);
        if ((table[i].ioClass != nullptr) && (table[i].ionameMatch != nullptr) &&
            (table[i].bundleId != nullptr) && (table[i].providerClass != nullptr)) {
            CHECK(std::strcmp(table[i].ioClass, kPersonalityExpect[i].ioClass) == 0);
            CHECK(std::strcmp(table[i].providerClass, kPersonalityExpect[i].providerClass) == 0);
            CHECK(std::strcmp(table[i].ionameMatch, kPersonalityExpect[i].ionameMatch) == 0);
            CHECK(std::strcmp(table[i].bundleId, kPersonalityExpect[i].bundleId) == 0);
        }
    }
}

void CheckNubPropertyString(IORegistryEntry *entry, const char *key, const char *expected)
{
    OSString *str = OSDynamicCast(OSString, entry->getProperty(key));

    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expected) == 0);
    }
}

void VerifyBoardNub(IOService *parent, const BoardNubDesc &desc, IOService *child)
{
    BoardNub *nub = OSDynamicCast(BoardNub, child);
    OSString *nameStr = OSString::withCString(desc.name);
    OSString *compatStr = OSString::withCString(desc.compatible);
    OSString *missStr = OSString::withCString("nonexistent,device");
    OSString *matched = nullptr;
    OSNumber *intId;

    CHECK(nub != nullptr);
    CHECK(nameStr != nullptr);
    CHECK(compatStr != nullptr);
    CHECK(missStr != nullptr);
    if ((nub == nullptr) || (nameStr == nullptr) || (compatStr == nullptr) ||
        (missStr == nullptr)) {
        if (nameStr != nullptr) {
            nameStr->release();
        }
        if (compatStr != nullptr) {
            compatStr->release();
        }
        if (missStr != nullptr) {
            missStr->release();
        }
        return;
    }

    CHECK(nub->mockRegistered());
    CHECK(nub->getProvider() == parent);
    CHECK(nub->mockMapCount() == 0u);
    CHECK(std::strcmp(nub->getName(), desc.name) == 0);
    CheckNubPropertyString(nub, "name", desc.name);
    CheckNubPropertyString(nub, "compatible", desc.compatible);

    CHECK(nub->compareName(nameStr, &matched) == true);
    CHECK(matched == nameStr);
    if (matched != nullptr) {
        matched->release();
        matched = nullptr;
    }
    CHECK(nub->compareName(compatStr, &matched) == true);
    CHECK(matched == compatStr);
    if (matched != nullptr) {
        matched->release();
        matched = nullptr;
    }
    CHECK(nub->compareName(missStr, &matched) == false);
    CHECK(matched == nullptr);
    CHECK(nub->compareName(static_cast<OSString *>(nullptr), &matched) == false);

    intId = OSDynamicCast(OSNumber, nub->getProperty("gic-intid"));
    if (desc.gicIntId != 0u) {
        CHECK(intId != nullptr);
        if (intId != nullptr) {
            CHECK(intId->unsigned32BitValue() == desc.gicIntId);
        }
    } else {
        CHECK(intId == nullptr);
    }

    for (UINT32 p = 0u; p < desc.propCount; ++p) {
        CheckNubPropertyString(nub, desc.props[p].key, desc.props[p].value);
    }

    if (desc.windowCount == 0u) {
        CHECK(nub->getDeviceMemory() == nullptr);
        CHECK(nub->getDeviceMemoryWithIndex(0u) == nullptr);
    } else {
        CHECK(nub->getDeviceMemory() != nullptr);
        if (nub->getDeviceMemory() != nullptr) {
            CHECK(nub->getDeviceMemory()->getCount() == desc.windowCount);
        }
        for (UINT32 w = 0u; w < desc.windowCount; ++w) {
            IODeviceMemory *mem = nub->getDeviceMemoryWithIndex(w);
            CHECK(mem != nullptr);
            if (mem != nullptr) {
                CHECK(mem->getPhysicalAddress() == (IOPhysicalAddress)desc.windows[w].base);
                CHECK(mem->getLength() == (IOByteCount)desc.windows[w].size);
            }
        }
        CHECK(nub->getDeviceMemoryWithIndex(desc.windowCount) == nullptr);
    }
    CHECK(nub->mockMapCount() == 0u);

    nameStr->release();
    compatStr->release();
    missStr->release();
}

void TestBoardNubs(void)
{
    UINT32 count = 0u;
    const BoardNubDesc *nubs = bootstrap_board_nubs(&count);
    IORegistryEntry *chosen = new IORegistryEntry();
    IOService *provider = new IOService();
    BootstrapService *service = new BootstrapService();

    CHECK(nubs != nullptr);
    CHECK(count == kExpectedNubCount);
    CHECK(bootstrap_board_nubs(nullptr) == nubs);
    if (nubs == nullptr) {
        service->release();
        provider->release();
        chosen->release();
        return;
    }

    for (UINT32 i = 0u; i < count; ++i) {
        CHECK(nubs[i].name != nullptr);
        CHECK(nubs[i].compatible != nullptr);
        CHECK(nubs[i].windowCount <= BOARD_NUB_MAX_WINDOWS);
        CHECK(nubs[i].propCount <= BOARD_NUB_MAX_PROPS);
        for (UINT32 w = 0u; w < nubs[i].windowCount; ++w) {
            CHECK(nubs[i].windows[w].base != 0u);
            CHECK(nubs[i].windows[w].size != 0u);
        }
    }

    /* Spot-check key verified board bases and window counts. */
    CHECK(std::strcmp(nubs[0].name, "piano-backlight") == 0);
    CHECK(nubs[0].windowCount == 3u);
    CHECK(nubs[0].windows[0].base == BOARD_BUS_HUB_I2C3_BASE);
    CHECK(nubs[0].windows[1].base == BOARD_BUS_SE8_I2C_BASE);
    CHECK(nubs[0].windows[2].base == QCOM_SOC_TLMM_BASE);
    CHECK(std::strcmp(nubs[1].name, "piano-touch") == 0);
    CHECK(nubs[1].windowCount == 2u);
    CHECK(nubs[1].windows[0].base == BOARD_BUS_SE2_SPI_BASE);
    CHECK(nubs[1].windows[1].base == QCOM_SOC_TLMM_BASE);
    CHECK(nubs[1].gicIntId == QCOM_SOC_SPI_TO_INTID(BOARD_BUS_SE2_SPI_GIC_SPI));
    CHECK(std::strcmp(nubs[2].name, "piano-power") == 0);
    CHECK(nubs[2].windowCount == 7u);
    CHECK(nubs[2].windows[0].base == QCOM_SOC_SPMI_CORE_BASE);
    CHECK(nubs[2].windows[4].base == BOARD_BUS_SE5_I2C_BASE);
    CHECK(nubs[2].windows[5].base == BOARD_BUS_SE11_I2C_BASE);
    CHECK(nubs[2].windows[6].base == QCOM_SOC_TLMM_BASE);
    CHECK(std::strcmp(nubs[3].name, "piano-thermal") == 0);
    CHECK(nubs[3].windowCount == 14u);
    CHECK(nubs[3].windows[0].base == QCOM_SOC_TSENS0_TM_BASE);
    CHECK(nubs[3].windows[4].base == QCOM_SOC_TSENS0_SROT_BASE);
    CHECK(nubs[3].windows[7].base == QCOM_SOC_TSENS3_SROT_BASE);
    CHECK(nubs[3].windows[0].size == 0x1000ULL);
    CHECK(nubs[3].windows[8].base == QCOM_SOC_SPMI_CORE_BASE);
    CHECK(nubs[3].windows[11].base == QCOM_SOC_SPMI_CHNLS_BASE);
    CHECK(nubs[3].windows[12].base == QCOM_SOC_SCMI_SHMEM_TX_BASE);
    CHECK(nubs[3].windows[13].base == QCOM_SOC_CPUCP_TX_BASE);
    CHECK(nubs[3].gicIntId == QCOM_SOC_SPI_TO_INTID(QCOM_SOC_TSENS_TM_SPI_BASE));
    CHECK(nubs[3].propCount == 0u);
    CHECK(std::strcmp(nubs[4].name, "piano-keyboard") == 0);
    CHECK(nubs[4].windowCount == 5u);
    CHECK(nubs[4].windows[0].base == BOARD_BUS_SE6_I2C_BASE);
    CHECK(nubs[4].windows[1].base == BOARD_BUS_SE13_I2C_BASE);
    CHECK(nubs[4].windows[2].base == QCOM_SOC_TLMM_BASE);
    CHECK(nubs[4].windows[3].base == QCOM_SOC_CMD_DB_BASE);
    CHECK(nubs[4].windows[4].base == QCOM_SOC_APPS_RSC_DRV2_BASE);
    CHECK(nubs[4].gicIntId == QCOM_SOC_SPI_TO_INTID(BOARD_BUS_SE6_I2C_GIC_SPI));
    CHECK(std::strcmp(nubs[5].name, "piano-buttons") == 0);
    CHECK(nubs[5].windowCount == 4u);
    CHECK(nubs[5].windows[0].base == QCOM_SOC_SPMI_CORE_BASE);
    CHECK(nubs[5].windows[1].base == QCOM_SOC_SPMI0_CNFG_BASE);
    CHECK(nubs[5].windows[2].base == QCOM_SOC_SPMI_OBSRVR_BASE);
    CHECK(nubs[5].windows[3].base == QCOM_SOC_SPMI0_INTR_BASE);
    CHECK(nubs[5].gicIntId == 0u);
    CHECK(nubs[5].propCount == 2u);
    CHECK(std::strcmp(nubs[6].name, "piano-nulleth") == 0);
    CHECK(nubs[6].windowCount == 0u);
    CHECK(nubs[6].propCount == 0u);
    CHECK(std::strcmp(nubs[7].name, "piano-smc") == 0);
    CHECK(nubs[7].windowCount == 0u);
    CHECK(nubs[7].propCount == 0u);
    CHECK(std::strcmp(nubs[8].name, "piano-hidsensors") == 0);
    CHECK(nubs[8].windowCount == 0u);
    CHECK(nubs[8].propCount == 0u);
    CHECK(std::strcmp(nubs[9].name, "piano-policy") == 0);
    CHECK(nubs[9].windowCount == 4u);
    CHECK(nubs[9].windows[0].base == QCOM_SOC_SPMI_CORE_BASE);
    CHECK(nubs[9].windows[1].base == QCOM_SOC_SPMI0_CNFG_BASE);
    CHECK(nubs[9].windows[2].base == QCOM_SOC_SPMI_OBSRVR_BASE);
    CHECK(nubs[9].windows[3].base == QCOM_SOC_SPMI_CHNLS_BASE);
    CHECK(nubs[9].propCount == 1u);
    CHECK(std::strcmp(nubs[10].name, "piano-usb") == 0);
    CHECK(nubs[10].windowCount == 12u);
    CHECK(nubs[10].windows[0].base == QCOM_SOC_USB0_DWC3_BASE);
    CHECK(nubs[10].windows[2].base == QCOM_SOC_USB0_QMP_DP_PHY_BASE);
    CHECK(nubs[10].windows[2].size == 0x00004000u);
    CHECK(nubs[10].windows[4].base == 0x0F204000ULL);
    CHECK(nubs[10].windows[4].size == 0x00004000u);
    CHECK(nubs[10].windows[7].base == BOARD_BUS_SE3_I2C_BASE);
    CHECK(nubs[10].windows[11].base == QCOM_SOC_SPMI_CHNLS_BASE);
    CHECK(nubs[10].gicIntId == QCOM_SOC_USB0_DWC3_GIC_INTID);
    CHECK(nubs[10].propCount == 2u);
    CHECK(std::strcmp(nubs[11].name, "piano-adsp") == 0);
    CHECK(nubs[11].windowCount == 6u);
    CHECK(nubs[11].windows[0].base == QCOM_SOC_SMEM_BASE);
    CHECK(nubs[11].windows[1].base == QCOM_SOC_TCSR_MUTEX_BASE);
    CHECK(nubs[11].windows[2].base == QCOM_SOC_IPCC_BASE);
    CHECK(nubs[11].windows[3].base == QCOM_SOC_AOSS_QMP_BASE);
    CHECK(nubs[11].windows[3].size == 0x00001000u);
    CHECK(nubs[11].windows[4].base == QCOM_SOC_APPS_RSC_DRV2_BASE);
    CHECK(nubs[11].windows[5].base == QCOM_SOC_CMD_DB_BASE);
    CHECK(nubs[11].gicIntId == QCOM_SOC_IPCC_GIC_INTID);
    CHECK(nubs[11].propCount == 2u);
    CHECK(std::strcmp(nubs[12].name, "piano-wifi") == 0);
    CHECK(nubs[12].windowCount == 16u);
    CHECK(nubs[12].windows[0].base == BOARD_PCIE0_PARF_BASE);
    CHECK(nubs[12].windows[6].base == BOARD_PCIE0_MEM_BASE);
    CHECK(nubs[12].windows[15].base == QCOM_SOC_SPMI_OBSRVR_BASE);
    CHECK(nubs[12].gicIntId == QCOM_SOC_SPI_TO_INTID(140u));
    CHECK(nubs[12].propCount == 2u);
    CHECK(std::strcmp(nubs[13].name, "piano-bluetooth") == 0);
    CHECK(nubs[13].windowCount == 11u);
    CHECK(nubs[13].windows[0].base == BOARD_BUS_SE14_4UART_BASE);
    CHECK(nubs[13].windows[1].base == BOARD_BUS_QUP_WRAP2_BASE);
    CHECK(nubs[13].windows[10].base == QCOM_SOC_SPMI_CHNLS_BASE);
    CHECK(nubs[13].gicIntId == QCOM_SOC_SPI_TO_INTID(BOARD_BUS_SE14_4UART_GIC_SPI));
    CHECK(nubs[13].propCount == 2u);
    CHECK(std::strcmp(nubs[14].name, "piano-audio") == 0);
    CHECK(nubs[14].windowCount == 4u);
    CHECK(nubs[14].windows[2].base == 0x07660000ULL);
    CHECK(nubs[14].windows[3].base == 0x07760000ULL);
    CHECK(nubs[14].gicIntId == 0u);
    CHECK(nubs[14].propCount == 2u);
    CHECK(std::strcmp(nubs[15].name, "piano-sensors") == 0);
    CHECK(nubs[15].windowCount == 1u);
    CHECK(nubs[15].windows[0].base == QCOM_SOC_APPS_SMMU_BASE);
    CHECK(nubs[15].gicIntId == 0u);
    CHECK(nubs[15].propCount == 2u);

    ResetAll();
    gIOCatalogue->mockReset();
    IORegistryEntry::mockClearPaths();
    CHECK(chosen->setProperty(BOOTARGS_ADT_PROP, "piano-backlight=0 piano-touch=0") != false);
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);
    mock_pe_set_boot_args("");

    CHECK(service->start(provider) == true);
    CHECK(service->mockChildCount() == kExpectedNubCount);
    for (UINT32 i = 0u; i < kExpectedNubCount; ++i) {
        VerifyBoardNub(service, nubs[i], service->mockChildAt(i));
    }

    /* Idempotency: repeat start() publishes no duplicate nubs. */
    CHECK(service->start(provider) == true);
    CHECK(service->mockChildCount() == kExpectedNubCount);

    /* Ownership: parent release() frees all 16 attached BoardNub children cleanly. */
    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

void CheckCatalogueEntry(OSDictionary *dict, const PersonalityExpect &expect)
{
    OSString *str;
    OSNumber *number;

    CHECK(dict != nullptr);
    if (dict == nullptr) {
        return;
    }
    str = OSDynamicCast(OSString, dict->getObject("IOClass"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.ioClass) == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("IOProviderClass"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.providerClass) == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("IONameMatch"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.ionameMatch) == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("CFBundleIdentifier"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.bundleId) == 0);
    }
    number = OSDynamicCast(OSNumber, dict->getObject("IOProbeScore"));
    CHECK(number != nullptr);
    if (number != nullptr) {
        CHECK(number->unsigned32BitValue() == 1000u);
    }
}

void TestServiceStart(void)
{
    static const char kAdtArgs[] = "piano-touch=2 piano-log-core-d=0x1";
    IORegistryEntry *chosen = new IORegistryEntry();
    OSData *adtData;
    IOService *provider;
    BootstrapService *service;
    TelemetrySnapshot snapshot;
    UINT64 value = 0u;

    ResetAll();
    gIOCatalogue->mockReset();
    IORegistryEntry::mockClearPaths();

    CHECK(chosen != nullptr);
    adtData = OSData::withBytes(kAdtArgs, (unsigned int)sizeof(kAdtArgs)); /* includes NUL */
    CHECK(adtData != nullptr);
    CHECK(chosen->setProperty(BOOTARGS_ADT_PROP, adtData) != false);
    adtData->release();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);

    mock_pe_set_boot_args("serial=3 piano-backlight=1");

    provider = new IOService();
    service = new BootstrapService();
    CHECK(provider != nullptr);
    CHECK(service != nullptr);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered());
    CHECK(bootstrap_is_done() != FALSE);
    CHECK(bootstrap_is_late_done() != FALSE);

    /* Early: hwmon + apps_smmu; storage: ufs; late: late_init. */
    CHECK(gHookOrderCount == 4u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);
    CHECK(gHookOrder[2] == 3u);
    CHECK(gHookOrder[3] == 4u);
    CHECK(init_table_has_run("hwmon") != FALSE);
    CHECK(init_table_has_run("apps_smmu_adopt") != FALSE);
    CHECK(init_table_has_run("ufs_storage") != FALSE);
    CHECK(init_table_has_run("late_init") != FALSE);

    /* legacy piano-backlight=1 -> SURVEY; ADT piano-touch=2 -> INIT. */
    CHECK(featureGetStage(FEATURE_SW_BACKLIGHT) == DRV_STAGE_SURVEY);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INIT);

    /* TAG_CORE defaults I|W|E = all submodules, then piano-log-core-d=0x1 overrides D. */
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x1ULL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_V) == 0x0ULL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_I) == MASK_SUB_ALL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_W) == MASK_SUB_ALL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_E) == MASK_SUB_ALL);

    /* hwmon hook reset the SeqLock slot and populated platform identity. */
    CHECK(telemetryReadSnapshot(&snapshot) != FALSE);
    CHECK(snapshot.identityValid == TRUE);
    CHECK(std::strcmp(snapshot.board, "piano") == 0);
    CHECK(std::strcmp(snapshot.soc, "SM8750") == 0);
    CHECK(snapshot.cpuCount == 8u);

    /* Strong XNU seams: DebugUtil's lookup resolves through the merged Contracts store. */
    CHECK(debug_bootarg_u64("piano-touch", &value) != FALSE);
    CHECK(value == 2ULL);
    CHECK(debug_bootarg_u64("piano-log-core-d", &value) != FALSE);
    CHECK(value == 0x1ULL);
    debug_console_log_write(nullptr);
    debug_console_log_write("bootstrap seam test\n");

    /* All 19 L3/L4 personalities submitted to gIOCatalogue. */
    CHECK(gIOCatalogue->mockPersonalityCount() == kExpectedPersonalityCount);
    for (UINT32 i = 0u; i < kExpectedPersonalityCount; ++i) {
        CheckCatalogueEntry(gIOCatalogue->mockPersonalityAt(i), kPersonalityExpect[i]);
    }

    /* Idempotency: second start() and second run() neither re-register nor re-merge. */
    CHECK(service->start(provider) == true);
    CHECK(gIOCatalogue->mockPersonalityCount() == kExpectedPersonalityCount);
    CHECK(service->mockChildCount() == kExpectedNubCount);
    CHECK(gHookOrderCount == 4u);
    CHECK(bootstrap_run("piano-touch=3 piano-backlight=3", "piano-touch=3",
                              nullptr, 0u) != FALSE);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INIT);
    CHECK(featureGetStage(FEATURE_SW_BACKLIGHT) == DRV_STAGE_SURVEY);
    CHECK(gHookOrderCount == 4u);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

void TestDirectRunAndReset(void)
{
    static const char kLegacy[] = "piano-ufs=2 piano-touch=1";
    static const char kAdt[] = "piano-log-core-d=0x3";
    BootLogCheckpoint checkpoint;

    ResetAll();
    CHECK(bootstrap_is_done() == FALSE);
    CHECK(bootstrap_is_late_done() == FALSE);

    std::memset(&gTestBootLog, 0xAA, sizeof(gTestBootLog));
    CHECK(bootstrap_run(kLegacy, kAdt, &gTestBootLog,
                              (UINT32)sizeof(gTestBootLog)) != FALSE);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 0u, &checkpoint) != FALSE);
    CHECK(checkpoint.tag == BOOTSTRAP_BOOTLOG_TAG_EARLY);
    CHECK(checkpoint.value == BOOTSTRAP_BOOTLOG_VALUE_EARLY);
    CHECK(checkpoint.seq == 1u);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 1u, &checkpoint) != FALSE);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 2u, &checkpoint) == FALSE);

    CHECK(bootstrap_is_done() != FALSE);
    CHECK(bootstrap_is_late_done() == FALSE);
    CHECK(gHookOrderCount == 3u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);
    CHECK(gHookOrder[2] == 3u);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_SURVEY);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x3ULL);

    bootstrap_run_late();
    CHECK(gHookOrderCount == 4u);
    CHECK(gHookOrder[3] == 4u);
    CHECK(bootstrap_is_late_done() != FALSE);
    bootstrap_run_late();
    CHECK(gHookOrderCount == 4u);

    /* A second run is a no-op: different args do not re-merge or re-run hooks. */
    CHECK(bootstrap_run("piano-ufs=3", "", nullptr, 0u) != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);
    CHECK(gHookOrderCount == 4u);

    /* reset() clears the flags and the merged boot-args store. */
    bootstrap_reset();
    CHECK(bootstrap_is_done() == FALSE);
    CHECK(bootstrap_is_late_done() == FALSE);
    CHECK(std::strcmp(bootArgsStoreLine(), "") == 0);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INERT);

    /* A boot-log buffer smaller than sizeof(BootLog) is ignored and left untouched. */
    ResetAll();
    {
        UINT8 small[32];
        UINT32 i;
        std::memset(small, 0xCC, sizeof(small));
        CHECK(bootstrap_run("piano-touch=2", "", small, (UINT32)sizeof(small)) != FALSE);
        for (i = 0u; i < (UINT32)sizeof(small); ++i) {
            CHECK(small[i] == 0xCCu);
        }
    }
    CHECK(bootstrap_is_done() != FALSE);
    CHECK(gHookOrderCount == 3u);

    /* Oversized merged boot-args: store clears, switches fall back to INERT, still done. */
    ResetAll();
    {
        UINT32 i;
        for (i = 0u; i < (UINT32)sizeof(gBigBootArgs) - 1u; ++i) {
            gBigBootArgs[i] = 'x';
        }
        gBigBootArgs[sizeof(gBigBootArgs) - 1u] = '\0';
        CHECK(bootstrap_run(gBigBootArgs, "", nullptr, 0u) != FALSE);
        CHECK(bootstrap_is_done() != FALSE);
        CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INERT);
        CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INERT);
    }
}

void TestOsStringAdtProperty(void)
{
    IORegistryEntry *chosen = new IORegistryEntry();
    IOService *provider = new IOService();
    BootstrapService *service = new BootstrapService();

    ResetAll();
    CHECK(chosen != nullptr);
    CHECK(chosen->setProperty(BOOTARGS_ADT_PROP,
                              "piano-touch=3 piano-log-core-d=0x4") != false);
    IORegistryEntry::mockClearPaths();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);
    mock_pe_set_boot_args("piano-backlight=2");

    CHECK(service->start(provider) == true);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_ACTIVE);
    CHECK(featureGetStage(FEATURE_SW_BACKLIGHT) == DRV_STAGE_INIT);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x4ULL);
    CHECK(bootstrap_is_done() != FALSE);
    CHECK(bootstrap_is_late_done() != FALSE);
    CHECK(gHookOrderCount == 4u);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

void TestOversizedAdtProperty(void)
{
    static const char kPrefix[] = "piano-touch=2 ";
    IORegistryEntry *chosen = new IORegistryEntry();
    OSData *data;
    IOService *provider = new IOService();
    BootstrapService *service = new BootstrapService();
    UINT32 i;

    ResetAll();
    for (i = 0u; i < (UINT32)sizeof(gBigAdtData); ++i) {
        gBigAdtData[i] = (UINT8)'a';
    }
    for (i = 0u; kPrefix[i] != '\0'; ++i) {
        gBigAdtData[i] = (UINT8)kPrefix[i];
    }
    data = OSData::withBytes(gBigAdtData, (unsigned int)sizeof(gBigAdtData));
    CHECK(data != nullptr);
    CHECK(chosen->setProperty(BOOTARGS_ADT_PROP, data) != false);
    data->release();
    IORegistryEntry::mockClearPaths();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);
    mock_pe_set_boot_args("");

    CHECK(service->start(provider) == true);
    CHECK(std::strlen(bootArgsStoreLine()) == BOOTARGS_EXTENDED_MAX);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INIT);
    CHECK(bootstrap_is_done() != FALSE);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

} /* namespace */

int main()
{
    TestPersonalities();
    TestBoardNubs();
    TestServiceStart();
    TestDirectRunAndReset();
    TestOsStringAdtProperty();
    TestOversizedAdtProperty();

    gIOCatalogue->mockReset();
    IORegistryEntry::mockClearPaths();

    std::printf("bootstrap_test: %u checks, %u failures\n", (unsigned)gChecks,
                (unsigned)gFailures);
    return (gFailures == 0u) ? 0 : 1;
}
