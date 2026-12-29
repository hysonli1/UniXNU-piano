/* OsAbiOffsets.h — active OS-profile ABI offsets dispatcher (L0.5).
 *
 * Include this header, never profiles/<id>/OsAbiOffsets.h directly.  The build system selects
 * the profile from board.toml [board].os_profile.  With no explicit selector the target
 * profile (macos-27.3-26C5035r) is used so standalone host builds and tests need no defines.
 *
 * Adding a profile: add profiles/<profile-id>/OsAbiOffsets.h and one branch below.
 */
#include "types.h"
#ifndef PIANO_OS_PROFILE_OS_ABI_OFFSETS_H
#define PIANO_OS_PROFILE_OS_ABI_OFFSETS_H

#if defined(OS_PROFILE_SELECT_MACOS_27_3_26C5035R) || !defined(OS_PROFILE_SELECT_CUSTOM)
#  include "profiles/macos-27.3-26C5035r/OsAbiOffsets.h"
#else
#  error "Unsupported OS_PROFILE selection; add profiles/<os-profile>/OsAbiOffsets.h"
#endif

#endif /* PIANO_OS_PROFILE_OS_ABI_OFFSETS_H */
