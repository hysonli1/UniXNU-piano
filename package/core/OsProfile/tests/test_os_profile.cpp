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
    /* Build metadata + pinned KC SHA-256 + fail-closed KC-generated ABI fixture contract. */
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

    CHECK(OS_ABI_OFFSET_UNSET == 0xFFFFFFFFu);
    CHECK(OS_ABI_OFFSETS_VERIFIED == 0);

    CHECK(osAbiFixtureReady(nullptr) == (BOOL)0);
    KcAbiFixture f = { "IOMobileFramebufferLegacy", "com.apple.iokit.IOMobileGraphicsFamily",
                            OS_ABI_KC_SHA256, OS_ABI_OFFSET_UNSET, 512u, (BOOL)1 };
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.vtableSlotCount = 120u;
    f.pacVerified = (BOOL)0;
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.pacVerified = (BOOL)1;
    f.instanceSize = 0u;
    CHECK(osAbiFixtureReady(&f) == (BOOL)0);
    f.instanceSize = 512u;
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
