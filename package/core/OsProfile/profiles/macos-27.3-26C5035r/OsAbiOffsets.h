/* profiles/macos-27.3-26C5035r/OsAbiOffsets.h — KC-generated ABI fixture contract for macOS 27.3 (26C5035r).
 *
 * Rather than hand-maintaining dozens of raw hex offsets for closed-source Apple classes,
 * this profile pins the exact kernelcache SHA-256 and defines a fail-closed fixture struct
 * populated from reviewed KC-extraction JSON (with PAC vtable verification at link time).
 *
 * Pure header, C11/C++20 compatible, only depends on types.h.
 */
#ifndef PIANO_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H
#define PIANO_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H

#include "types.h"

/* ---- build metadata (verified against board.toml / profile.toml) ---- */
#define OS_ABI_PROFILE_ID              "macos-27.3-26C5035r"
#define OS_ABI_OS_NAME                 "macOS"
#define OS_ABI_OS_VERSION              "27.3"
#define OS_ABI_OS_BUILD                "26C5035r"
#define OS_ABI_HW_MODEL                "Mac17,11"
#define OS_ABI_SOC_NAME                "T6050"
#define OS_ABI_SOC_CHIP_ID             0x6050u
#define OS_ABI_CPU_PAGE_SIZE           16384u
#define OS_ABI_DEV_PAGE_SIZE           4096u
#define OS_ABI_KC_SHA256               "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"

/* Sentinel for unverified/unpopulated KC-generated fixture fields (fail closed). */
#define OS_ABI_OFFSET_UNSET            0xFFFFFFFFu
#define OS_ABI_OFFSETS_VERIFIED        0

/* Contract for a KC-extracted Apple base-class ABI fixture (verified against OS_ABI_KC_SHA256). */
typedef struct PianoKcAbiFixture {
    const CHAR8 *className;
    const CHAR8 *baseKext;
    const CHAR8 *kcSha256;
    UINT32       vtableSlotCount;
    UINT32       instanceSize;
    BOOL         pacVerified;
} PianoKcAbiFixture;

static inline BOOL pianoOsAbiFixtureReady(const PianoKcAbiFixture *f)
{
    if (f == 0) {
        return (BOOL)0;
    }
    if (f->pacVerified == (BOOL)0) {
        return (BOOL)0;
    }
    if (f->vtableSlotCount == OS_ABI_OFFSET_UNSET || f->vtableSlotCount == 0u) {
        return (BOOL)0;
    }
    if (f->instanceSize == OS_ABI_OFFSET_UNSET || f->instanceSize == 0u) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

#endif /* PIANO_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H */
