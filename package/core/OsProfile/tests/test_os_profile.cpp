// SPDX-License-Identifier: BSD-2-Clause-Patent
// test_os_profile.cpp — host tests for package/core/OsProfile (L0.5).
// Build with -std=c++20 -Wall -Wextra -Werror.
#include "types.h"
#include "core/OsProfile/OsIdentity.h"
#include "core/OsProfile/PacCompat.h"
#include "core/OsProfile/OsAbiOffsets.h"

#include <cstdio>
#include <cstring>

extern "C" {
extern volatile INT32 native_owner_root_accepted;
extern volatile INT32 native_owner_root_mount_device;
VOID native_exit_trace(INT32 pid, const CHAR8 *name, INT32 status);
}

static int gChecks = 0;
static int gFailures = 0;

static VOID Check(BOOL condition, const CHAR8 *name)
{
    ++gChecks;
    if (condition == FALSE) {
        ++gFailures;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

#define CHECK(expr) Check((expr) ? TRUE : FALSE, #expr)

static void TestIdentity(void)
{
    const OsIdentity *id = os_profile_identity();

    CHECK(id != nullptr);
    if (id == nullptr) {
        return;
    }
    CHECK(std::strcmp(id->profileId, "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(id->osName, "macOS") == 0);
    CHECK(std::strcmp(id->version, "27.3") == 0);
    CHECK(std::strcmp(id->build, "26C5035r") == 0);
    CHECK(std::strcmp(id->hwModel, "Mac17,11") == 0);
    CHECK(std::strcmp(id->socName, "T6050") == 0);
    CHECK(id->chipId == 0x6050u);
    CHECK(id->pageSize == 16384u);
    CHECK(id->arm64e == static_cast<UINT32>(PAC_COMPAT_AVAILABLE));

    CHECK(std::strcmp(OS_PROF_PROFILE_ID, "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(OS_PROF_BUILD, "26C5035r") == 0);
    CHECK(std::strcmp(OS_PROF_HW_MODEL, "Mac17,11") == 0);
    CHECK(std::strcmp(OS_PROF_SOC_NAME, "T6050") == 0);
    CHECK(OS_PROF_SOC_CHIP_ID == 0x6050u);

    CHECK(os_profile_identity_matches(OS_PROF_PROFILE_ID) != FALSE);
    CHECK(os_profile_identity_matches("macos-27.3-26C5035r") != FALSE);
    CHECK(os_profile_identity_matches("macos-27.3-other") == FALSE);
    CHECK(os_profile_identity_matches("") == FALSE);
    CHECK(os_profile_identity_matches(nullptr) == FALSE);

    CHECK(std::strcmp(os_profile_id(), "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(os_profile_build(), "26C5035r") == 0);
    CHECK(std::strcmp(os_profile_hw_model(), "Mac17,11") == 0);
}

static void TestAbiOffsets(void)
{
    /* Build metadata + pinned KC SHA-256 + live-extracted 26C5035r ABI fixture table. */
    CHECK(std::strcmp(OS_ABI_PROFILE_ID, "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(OS_ABI_OS_NAME, "macOS") == 0);
    CHECK(std::strcmp(OS_ABI_OS_VERSION, "27.3") == 0);
    CHECK(std::strcmp(OS_ABI_OS_BUILD, "26C5035r") == 0);
    CHECK(std::strcmp(OS_ABI_HW_MODEL, "Mac17,11") == 0);
    CHECK(std::strcmp(OS_ABI_SOC_NAME, "T6050") == 0);
    CHECK(OS_ABI_SOC_CHIP_ID == 0x6050u);
    CHECK(OS_ABI_CPU_PAGE_SIZE == 16384u);
    CHECK(OS_ABI_DEV_PAGE_SIZE == 4096u);
    CHECK(std::strlen(OS_ABI_KC_SHA256) == 64u);
    CHECK(std::strlen(OS_ABI_ORACLE_KC_SHA256) == 64u);

    CHECK(OS_ABI_OFFSET_UNSET == 0xFFFFFFFFu);
    CHECK(OS_ABI_OFFSETS_VERIFIED == 1);
    CHECK(OS_ABI_COLLECTION_SLIDE == 0x1F000000000ULL);
    CHECK(OS_ABI_IOSERVICE_SLOTS == 272u);
    CHECK(OS_ABI_PURE_VIRTUAL_VA == 0xFFFFFE000C494F84ULL);

    CHECK(OS_ABI_DISPLAY_CURRENT_OFF == 0x2000u);
    CHECK(OS_ABI_DISPLAY_HEAD_OFF == 0x2008u);
    CHECK(OS_ABI_DISPLAY_TAIL_OFF == 0x2010u);
    CHECK(OS_ABI_DISPLAY_VSYNC_OFF == 0x2078u);
    CHECK(OS_ABI_DISPLAY_SURF_ROOT_OFF == 0x2100u);
    CHECK(OS_ABI_DISPLAY_DEF_SURF_OFF == 0x2118u);
    CHECK(OS_ABI_DISPLAY_WIDTH_OFF == 0x21B0u);
    CHECK(OS_ABI_DISPLAY_HEIGHT_OFF == 0x21B4u);
    CHECK(OS_ABI_REQUEST_RECT0_OFF == 0x0011u);
    CHECK(OS_ABI_REQUEST_RECT1_OFF == 0x0051u);
    CHECK(OS_ABI_REQUEST_MASKS_OFF == 0x0478u);
    CHECK(OS_ABI_REQUEST_OPTIONS_OFF == 0x0484u);
    CHECK(OS_ABI_REQUEST_DIMS_OFF == 0x0490u);
    CHECK(OS_ABI_REQUEST_SURFACES_OFF == 0x0D08u);
    CHECK(OS_ABI_REQUEST_NEXT_OFF == 0x0FC8u);
    CHECK(OS_ABI_REQUEST_PREV_OFF == 0x0FD0u);

    CHECK(OS_ABI_FIXTURE_COUNT == 9u);
    for (UINT32 i = 0u; i < OS_ABI_FIXTURE_COUNT; ++i) {
        const KcAbiFixture *entry = &kOsAbiFixtures[i];
        CHECK(osAbiFixtureReady(entry) != (BOOL)0);
        CHECK(std::strcmp(entry->kcSha256, OS_ABI_KC_SHA256) == 0);
        CHECK(entry->vtableSlotCount >= OS_ABI_IOSERVICE_SLOTS);
        CHECK(entry->vtableVa != 0ULL);
        CHECK(entry->metaClassVa != 0ULL);
        CHECK(entry->ctorVa != 0ULL);
        CHECK(entry->dtorVa != 0ULL);
    }

    const CHAR8 *expectedClasses[OS_ABI_FIXTURE_COUNT] = {
        "IOMobileFramebufferLegacy",
        "IOAccelerator",
        "IOHIDDevice",
        "IOHIDEventService",
        "IOEthernetController",
        "IOEthernetInterface",
        "IOAESAccelerator",
        "AppleUSBXDCI",
        "AppleUSBXHCI",
    };
    for (UINT32 i = 0u; i < OS_ABI_FIXTURE_COUNT; ++i) {
        CHECK(osAbiFixtureFind(expectedClasses[i]) != nullptr);
    }

    const KcAbiFixture *leg = osAbiFixtureFind("IOMobileFramebufferLegacy");
    CHECK(leg != nullptr);
    if (leg != nullptr) {
        CHECK(leg->vtableSlotCount == 483u);
        CHECK(leg->instanceSize == 0x23A0u);
        CHECK(leg->vtableVa == 0xFFFFFE00086232C8ULL);
    }

    const KcAbiFixture *ioa = osAbiFixtureFind("IOAccelerator");
    CHECK(ioa != nullptr);
    if (ioa != nullptr) {
        CHECK(ioa->vtableSlotCount == 272u);
        CHECK(ioa->instanceSize == 136u);
        CHECK(ioa->metaClassVa == 0xFFFFFE000CC22B38ULL);
        CHECK(ioa->vtableVa == 0xFFFFFE00085C9220ULL);
        CHECK(ioa->ctorVa == 0xFFFFFE000AAE62E0ULL);
        CHECK(ioa->dtorVa == 0xFFFFFE000AAE6350ULL);
    }

    CHECK(osAbiFixtureFind("NoSuchAppleClass") == nullptr);
    CHECK(osAbiFixtureFind("") == nullptr);
    CHECK(osAbiFixtureFind(nullptr) == nullptr);

    /* Negative fail-closed osAbiFixtureReady() checks. */
    CHECK(osAbiFixtureReady(nullptr) == (BOOL)0);
    KcAbiFixture f = {
        "IOMobileFramebufferLegacy",
        "com.apple.iokit.IOMobileGraphicsFamily",
        OS_ABI_KC_SHA256,
        OS_ABI_OFFSET_UNSET,
        512u,
        (BOOL)1,
        0xFFFFFE00086232C8ULL,
        0xFFFFFE000CC2CDF0ULL,
        0xFFFFFE000AC244B4ULL,
        0xFFFFFE000AC244ECULL,
    };
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.vtableSlotCount = 120u;
    f.pacVerified = (BOOL)0;
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.pacVerified = (BOOL)1;
    f.instanceSize = 0u;
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.instanceSize = 512u;
    f.className = nullptr;
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.className = "IOMobileFramebufferLegacy";
    CHECK(osAbiFixtureReady(&f) != (BOOL)0);
}

static void TestPacCompat(void)
{
#if defined(__x86_64__)
    CHECK(PAC_COMPAT_ENABLED == 0);
    CHECK(PAC_COMPAT_AVAILABLE == FALSE);
#elif defined(__arm64e__)
    CHECK(PAC_COMPAT_ENABLED == 1);
    CHECK(PAC_COMPAT_AVAILABLE == TRUE);
#else
    CHECK(PAC_COMPAT_ENABLED == 0);
#endif

    UINTN slot = 0u;
    const VOID *slotAddr = &slot;
    CHECK(pacCompatStripCodePtr(0u) == 0u);
    CHECK(pacCompatStripCodePtr(0x1234u) == 0x1234u);
    CHECK(pacCompatSignVtableSlot(0u, slotAddr) == 0u);
    CHECK(pacCompatSignVtableSlot(0x1234u, slotAddr) == 0x1234u);
    CHECK(pacCompatAuthVtableSlot(0u, slotAddr) == 0u);
    CHECK(pacCompatAuthVtableSlot(0x1234u, slotAddr) == 0x1234u);
    CHECK(pacCompatStripDataPtr(0u) == 0u);
    CHECK(pacCompatStripDataPtr(0x5678u) == 0x5678u);
    CHECK(pacCompatSignDataPtr(0u, 0x99u) == 0u);
    CHECK(pacCompatSignDataPtr(0x5678u, 0x99u) == 0x5678u);

    UINTN field = 0u;
    CHECK(pacCompatLoadPtr(nullptr) == 0u);
    pacCompatStorePtr(nullptr, 0x11u); /* must be a no-op */
    CHECK(pacCompatLoadPtr(&field) == 0u);
    pacCompatStorePtr(&field, 0xDEADBEEFull);
    CHECK(field == 0xDEADBEEFull);
    CHECK(pacCompatLoadPtr(&field) == 0xDEADBEEFull);
    pacCompatPublishBarrier();
}

static void TestMacGlue(void)
{
    CHECK(native_owner_root_accepted == 0);
    CHECK(native_owner_root_mount_device == -1);
    native_exit_trace(1, "launchd", 0);
}

int main(void)
{
    TestIdentity();
    TestAbiOffsets();
    TestPacCompat();
    TestMacGlue();

    if (gFailures != 0) {
        std::fprintf(stderr, "os_profile_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("os_profile_test: PASS: %d checks\n", gChecks);
    return 0;
}
