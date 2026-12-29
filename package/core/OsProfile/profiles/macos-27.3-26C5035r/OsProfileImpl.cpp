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

const PianoOsIdentity gPianoOsIdentity = {
    PIANO_OS_PROFILE_ID,
    PIANO_OS_NAME,
    PIANO_OS_VERSION,
    PIANO_OS_BUILD,
    PIANO_OS_HW_MODEL,
    PIANO_OS_SOC_NAME,
    PIANO_OS_SOC_CHIP_ID,
    OS_ABI_CPU_PAGE_SIZE,
    PIANO_PAC_AVAILABLE,
};

} /* namespace */

extern "C" const PianoOsIdentity *piano_os_identity(VOID)
{
    return &gPianoOsIdentity;
}

extern "C" BOOL piano_os_identity_matches(const CHAR8 *profileId)
{
    const PianoOsIdentity *id = piano_os_identity();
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

extern "C" const CHAR8 *piano_os_profile_id(VOID)
{
    const PianoOsIdentity *id = piano_os_identity();
    return (id != nullptr) ? id->profileId : "";
}

extern "C" const CHAR8 *piano_os_build(VOID)
{
    const PianoOsIdentity *id = piano_os_identity();
    return (id != nullptr) ? id->build : "";
}

extern "C" const CHAR8 *piano_os_hw_model(VOID)
{
    const PianoOsIdentity *id = piano_os_identity();
    return (id != nullptr) ? id->hwModel : "";
}
