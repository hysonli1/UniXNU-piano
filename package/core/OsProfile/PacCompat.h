/* PacCompat.h — pointer-authentication compatibility helpers (UniXNU-piano, L0.5).
 *
 * Target: macOS 27.3 on SM8750 (arm64e user/kernel ABI, ptrauth_calls).  On an arm64e
 * compiler (`__has_feature(ptrauth_calls)`, Apple clang 17) the helpers strip, sign and
 * authenticate pointers with <ptrauth.h>; on arm64 and on the x86_64 host they compile to
 * identity / plain loads.  Callers must still keep slot indices and object offsets in the
 * active OsAbiOffsets profile.
 *
 * Keys used, matching the C++ vtable ABI:
 *   - code pointers / function pointers stored data-like in a vtable use
 *     ptrauth_key_process_independent_code with the slot address as discriminator;
 *   - object vtable / data pointers use ptrauth_key_asda.
 *
 * Pure header, C11 and C++20 compatible, zero constructors, zero IOKit/XNU headers.
 */
#ifndef CORE_OS_PROFILE_PAC_COMPAT_H
#define CORE_OS_PROFILE_PAC_COMPAT_H

#include "types.h"
#include <string.h>

#if defined(__has_feature)
#  if __has_feature(ptrauth_calls)
#    define PAC_COMPAT_ENABLED 1
#    include <ptrauth.h>
#  else
#    define PAC_COMPAT_ENABLED 0
#  endif
#else
#  define PAC_COMPAT_ENABLED 0
#endif

#if defined(__arm64e__) && !PAC_COMPAT_ENABLED
/* An arm64e target must be built with ptrauth support; silently stripping signatures would
 * produce code that faults later.  Fail loudly at compile time instead. */
#  error "arm64e target without __has_feature(ptrauth_calls); build with -arch arm64e on Apple clang"
#endif

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* True when the build authenticates pointers (arm64e).  Usable in #if / if constexpr. */
#define PAC_COMPAT_AVAILABLE (PAC_COMPAT_ENABLED != 0)

/* Release barrier before publishing modified vtable contents / a replacement vtable pointer. */
static inline VOID pacCompatPublishBarrier(VOID)
{
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ __volatile__("dmb ish" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

/* Strip the signature from a code pointer (identity on non-PAC builds). */
static inline UINTN pacCompatStripCodePtr(UINTN rawPtr)
{
    if (rawPtr == 0u) {
        return 0u;
    }
#if PAC_COMPAT_ENABLED
    return (UINTN)ptrauth_strip((VOID *)rawPtr, ptrauth_key_function_pointer);
#else
    return rawPtr;
#endif
}

/* Sign a code pointer for storage in a vtable slot at `slotAddr`. */
static inline UINTN pacCompatSignVtableSlot(UINTN fnAddr, const VOID *slotAddr)
{
    if (fnAddr == 0u) {
        return 0u;
    }
#if PAC_COMPAT_ENABLED
    {
        const VOID *stripped =
            ptrauth_strip((VOID *)fnAddr, ptrauth_key_function_pointer);
        return (UINTN)ptrauth_sign_unauthenticated(
            stripped, ptrauth_key_process_independent_code,
            ptrauth_blend_discriminator(slotAddr, 0));
    }
#else
    (VOID)slotAddr;
    return fnAddr;
#endif
}

/* Authenticate a code pointer loaded from a vtable slot at `slotAddr` for a call. */
static inline UINTN pacCompatAuthVtableSlot(UINTN signedFn, const VOID *slotAddr)
{
    if (signedFn == 0u) {
        return 0u;
    }
#if PAC_COMPAT_ENABLED
    return (UINTN)ptrauth_auth_and_resign(
        (VOID *)signedFn, ptrauth_key_process_independent_code,
        ptrauth_blend_discriminator(slotAddr, 0),
        ptrauth_key_function_pointer, 0);
#else
    (VOID)slotAddr;
    return signedFn;
#endif
}

/* Strip / sign / authenticate a data pointer (object vtable slot, fields, etc.). */
static inline UINTN pacCompatStripDataPtr(UINTN rawPtr)
{
    if (rawPtr == 0u) {
        return 0u;
    }
#if PAC_COMPAT_ENABLED
    return (UINTN)ptrauth_strip((VOID *)rawPtr, ptrauth_key_asda);
#else
    return rawPtr;
#endif
}

static inline UINTN pacCompatSignDataPtr(UINTN rawPtr, UINTN discriminator)
{
    if (rawPtr == 0u) {
        return 0u;
    }
#if PAC_COMPAT_ENABLED
    return (UINTN)ptrauth_sign_unauthenticated((VOID *)rawPtr, ptrauth_key_asda,
                                               discriminator);
#else
    (VOID)discriminator;
    return rawPtr;
#endif
}

/* Read a pointer-sized field at `fieldAddr` without strict-aliasing violations. */
static inline UINTN pacCompatLoadPtr(const VOID *fieldAddr)
{
    UINTN value = 0u;

    if (fieldAddr == NULL) {
        return 0u;
    }
    memcpy(&value, fieldAddr, sizeof(value));
    return value;
}

/* Store a pointer-sized field at `fieldAddr` without strict-aliasing violations. */
static inline VOID pacCompatStorePtr(VOID *fieldAddr, UINTN value)
{
    if (fieldAddr == NULL) {
        return;
    }
    memcpy(fieldAddr, &value, sizeof(value));
}

#endif /* PIANO_OS_PROFILE_PAC_COMPAT_H */
