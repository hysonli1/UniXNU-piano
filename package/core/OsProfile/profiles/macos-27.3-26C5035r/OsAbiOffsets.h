/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* profiles/macos-27.3-26C5035r/OsAbiOffsets.h — KC-verified ABI fixtures for macOS 27.3 (26C5035r).
 *
 * Extracted by scripts/extract-kc-abi.py from the pinned Mac17,11 (k114cap) KernelCache
 * (kernelcache.release.mac17j, SHA-256 d1003b51...5db9fe9) and VirtualMac oracle
 * (kernelcache.release.vma2, SHA-256 afaf59fa...a52a8) for pure virtual slots of
 * IOMobileFramebufferLegacy.  JSON artifacts live under abi/ in this directory.
 *
 * Pure header, C11/C++20 compatible, only depends on types.h (zero heap, zero ctors).
 */
#ifndef CORE_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H
#define CORE_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H

#include "types.h"

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#  define OS_ABI_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#  define OS_ABI_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#  define OS_ABI_CONSTEXPR static const __attribute__((unused))
#else
#  define OS_ABI_CONSTEXPR static const
#endif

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
#define OS_ABI_ORACLE_KC_SHA256        "afaf59fa53f9345e092511e5e9f07b7a6c53a17ca29c596525f3837d9baa52a8"

/* Sentinel for unverified/unpopulated KC-generated fixture fields (fail closed). */
#define OS_ABI_OFFSET_UNSET            0xFFFFFFFFu
#define OS_ABI_OFFSETS_VERIFIED        1

/* ---- collection-wide layout (verified against d1003b51...5db9fe9) ---- */
#define OS_ABI_COLLECTION_SLIDE        0x1F000000000ULL
#define OS_ABI_IOSERVICE_SLOTS         272u
#define OS_ABI_PURE_VIRTUAL_VA         0xFFFFFE000C494F84ULL

/* ---- IOMobileFramebufferLegacy / swap request field offsets ---- */
#define OS_ABI_DISPLAY_CURRENT_OFF     0x2000u
#define OS_ABI_DISPLAY_HEAD_OFF        0x2008u
#define OS_ABI_DISPLAY_TAIL_OFF        0x2010u
#define OS_ABI_DISPLAY_VSYNC_OFF       0x2078u
#define OS_ABI_DISPLAY_SURF_ROOT_OFF   0x2100u
#define OS_ABI_DISPLAY_DEF_SURF_OFF    0x2118u
#define OS_ABI_DISPLAY_WIDTH_OFF       0x21B0u
#define OS_ABI_DISPLAY_HEIGHT_OFF      0x21B4u

#define OS_ABI_REQUEST_RECT0_OFF       0x0011u
#define OS_ABI_REQUEST_RECT1_OFF       0x0051u
#define OS_ABI_REQUEST_MASKS_OFF       0x0478u
#define OS_ABI_REQUEST_OPTIONS_OFF     0x0484u
#define OS_ABI_REQUEST_DIMS_OFF        0x0490u
#define OS_ABI_REQUEST_SURFACES_OFF    0x0D08u
#define OS_ABI_REQUEST_NEXT_OFF        0x0FC8u
#define OS_ABI_REQUEST_PREV_OFF        0x0FD0u

/* Contract for a KC-extracted Apple base-class ABI fixture (verified against OS_ABI_KC_SHA256). */
typedef struct KcAbiFixture {
    const CHAR8 *className;
    const CHAR8 *baseKext;
    const CHAR8 *kcSha256;
    UINT32       vtableSlotCount;
    UINT32       instanceSize;
    BOOL         pacVerified;
    UINT64       vtableVa;
    UINT64       metaClassVa;
    UINT64       ctorVa;
    UINT64       dtorVa;
} KcAbiFixture;

#define OS_ABI_FIXTURE_COUNT           9u

OS_ABI_CONSTEXPR KcAbiFixture kOsAbiFixtures[OS_ABI_FIXTURE_COUNT] = {
    { "IOMobileFramebufferLegacy", "com.apple.iokit.IOMobileGraphicsFamily", OS_ABI_KC_SHA256, 483u, 0x23A0u, (BOOL)1, 0xFFFFFE00086232C8ULL, 0xFFFFFE000CC2CDF0ULL, 0xFFFFFE000AC244B4ULL, 0xFFFFFE000AC244ECULL },
    { "IOAccelerator", "com.apple.iokit.IOGraphicsFamily", OS_ABI_KC_SHA256, 272u, 0x88u, (BOOL)1, 0xFFFFFE00085C9220ULL, 0xFFFFFE000CC22B38ULL, 0xFFFFFE000AAE62E0ULL, 0xFFFFFE000AAE6350ULL },
    { "IOHIDDevice", "com.apple.iokit.IOHIDFamily", OS_ABI_KC_SHA256, 334u, 0xD0u, (BOOL)1, 0xFFFFFE00085EF6E0ULL, 0xFFFFFE000CC24958ULL, 0xFFFFFE000AB353F0ULL, 0xFFFFFE000AB35428ULL },
    { "IOHIDEventService", "com.apple.iokit.IOHIDFamily", OS_ABI_KC_SHA256, 326u, 0xC8u, (BOOL)1, 0xFFFFFE00085F52C0ULL, 0xFFFFFE000CC24C28ULL, 0xFFFFFE000AB54290ULL, 0xFFFFFE000AB54300ULL },
    { "IOEthernetController", "com.apple.iokit.IONetworkingFamily", OS_ABI_KC_SHA256, 400u, 0x118u, (BOOL)1, 0xFFFFFE000863D018ULL, 0xFFFFFE000CC45908ULL, 0xFFFFFE000AC95704ULL, 0xFFFFFE000AC9573CULL },
    { "IOEthernetInterface", "com.apple.iokit.IONetworkingFamily", OS_ABI_KC_SHA256, 346u, 0x148u, (BOOL)1, 0xFFFFFE000863E2A8ULL, 0xFFFFFE000CC45980ULL, 0xFFFFFE000AC98F10ULL, 0xFFFFFE000AC98F80ULL },
    { "IOAESAccelerator", "com.apple.iokit.IOCryptoAcceleratorFamily", OS_ABI_KC_SHA256, 285u, 0x120u, (BOOL)1, 0xFFFFFE0008580958ULL, 0xFFFFFE000CC205C0ULL, 0xFFFFFE000A9D4024ULL, 0xFFFFFE000A9D4094ULL },
    { "AppleUSBXDCI", "com.apple.driver.AppleUSBXDCI", OS_ABI_KC_SHA256, 384u, 0x2650u, (BOOL)1, 0xFFFFFE00089AAA70ULL, 0xFFFFFE000CC792E0ULL, 0xFFFFFE000B1CA6A0ULL, 0xFFFFFE000B1CA6D8ULL },
    { "AppleUSBXHCI", "com.apple.driver.usb.AppleUSBXHCI", OS_ABI_KC_SHA256, 427u, 0xF88u, (BOOL)1, 0xFFFFFE0008A0DC70ULL, 0xFFFFFE000CC7C3F8ULL, 0xFFFFFE000B454978ULL, 0xFFFFFE000B4549E8ULL },
};

static inline BOOL osAbiFixtureReady(const KcAbiFixture *f)
{
    if (f == 0) {
        return (BOOL)0;
    }
    if (f->className == 0 || f->baseKext == 0 || f->kcSha256 == 0) {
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

static inline const KcAbiFixture *osAbiFixtureFind(const CHAR8 *className)
{
    UINT32 i;

    if (className == 0 || className[0] == '\0') {
        return (const KcAbiFixture *)0;
    }
    for (i = 0u; i < OS_ABI_FIXTURE_COUNT; ++i) {
        const CHAR8 *a = kOsAbiFixtures[i].className;
        const CHAR8 *b = className;

        while (*a != '\0' && *b != '\0' && *a == *b) {
            ++a;
            ++b;
        }
        if (*a == '\0' && *b == '\0') {
            return &kOsAbiFixtures[i];
        }
    }
    return (const KcAbiFixture *)0;
}

#endif /* CORE_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H */
