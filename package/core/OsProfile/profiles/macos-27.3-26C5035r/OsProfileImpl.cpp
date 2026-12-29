/* OsProfileImpl.cpp — active OS profile implementation for macOS 27.3 (26C5035r).
 *
 * One profile TU is linked into libOsProfile.a (board.toml [board].os_profile selects it in
 * build.mk).  The identity record is a constant-initialised static (zero ctors, zero heap).
 */
#include "types.h"
#include "core/OsProfile/OsIdentity.h"
#include "core/OsProfile/PacCompat.h"
#include "core/OsProfile/OsAbiOffsets.h"

namespace {

const OsIdentity gOsIdentity = {
    OS_PROF_PROFILE_ID,
    OS_PROF_NAME,
    OS_PROF_VERSION,
    OS_PROF_BUILD,
    OS_PROF_HW_MODEL,
    OS_PROF_SOC_NAME,
    OS_PROF_SOC_CHIP_ID,
    OS_ABI_CPU_PAGE_SIZE,
    PAC_COMPAT_AVAILABLE,
};

} /* namespace */

extern "C" const OsIdentity *os_profile_identity(VOID)
{
    return &gOsIdentity;
}

extern "C" BOOL os_profile_identity_matches(const CHAR8 *profileId)
{
    const OsIdentity *id = os_profile_identity();
    const CHAR8 *a;
    const CHAR8 *b;

    if (id == nullptr || profileId == nullptr) {
        return FALSE;
    }
    a = id->profileId;
    b = profileId;
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return FALSE;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

extern "C" const CHAR8 *os_profile_id(VOID)
{
    const OsIdentity *id = os_profile_identity();
    return (id != nullptr) ? id->profileId : "";
}

extern "C" const CHAR8 *os_profile_build(VOID)
{
    const OsIdentity *id = os_profile_identity();
    return (id != nullptr) ? id->build : "";
}

extern "C" const CHAR8 *os_profile_hw_model(VOID)
{
    const OsIdentity *id = os_profile_identity();
    return (id != nullptr) ? id->hwModel : "";
}
