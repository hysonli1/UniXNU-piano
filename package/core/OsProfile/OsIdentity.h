/* OsIdentity.h — abstract OS identity contract for the active profile (L0.5).
 *
 * Target: macOS 27.3, build 26C5035r, hardware model Mac17,11, SoC T6050 (SM8750).
 * These strings are the single source of truth for the profile id, build, model and chip id;
 * drivers must not hardcode them.  The implementation of piano_os_identity() lives in
 * profiles/<profile-id>/OsProfileImpl.cpp, so exactly one profile is linked into a build.
 *
 * Pure header + one active-profile TU, zero IOKit/XNU headers, zero heap, zero ctors.
 */
#ifndef PIANO_OS_PROFILE_OS_IDENTITY_H
#define PIANO_OS_PROFILE_OS_IDENTITY_H

#include "types.h"

#define PIANO_OS_PROFILE_ID     "macos-27.3-26C5035r"
#define PIANO_OS_NAME           "macOS"
#define PIANO_OS_VERSION        "27.3"
#define PIANO_OS_BUILD          "26C5035r"
#define PIANO_OS_HW_MODEL       "Mac17,11"
#define PIANO_OS_SOC_NAME       "T6050"
#define PIANO_OS_SOC_CHIP_ID    0x6050u

typedef struct PianoOsIdentity {
    const CHAR8 *profileId; /* "macos-27.3-26C5035r" */
    const CHAR8 *osName;    /* "macOS" */
    const CHAR8 *version;   /* "27.3" */
    const CHAR8 *build;     /* "26C5035r" */
    const CHAR8 *hwModel;   /* "Mac17,11" */
    const CHAR8 *socName;   /* "T6050" */
    UINT32       chipId;    /* 0x6050 */
    UINT32       pageSize;  /* CPU page size of the active board profile (16 KiB) */
    UINT32       arm64e;    /* TRUE when the target ABI authenticates pointers */
} PianoOsIdentity;

#ifdef __cplusplus
extern "C" {
#endif

/* Active profile identity.  Never NULL for a linked profile implementation. */
const PianoOsIdentity *piano_os_identity(VOID);

/* Case-sensitive comparison of an external profile id against the active one. */
BOOL piano_os_identity_matches(const CHAR8 *profileId);

/* Convenience accessors used by build-info and debug commands. */
const CHAR8 *piano_os_profile_id(VOID);
const CHAR8 *piano_os_build(VOID);
const CHAR8 *piano_os_hw_model(VOID);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_OS_PROFILE_OS_IDENTITY_H */
