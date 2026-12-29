/* profiles/macos-27.3-26C5035r/OsAbiOffsets.h — ABI constants for macOS 27.3 (26C5035r).
 *
 * Build metadata is known from the target profile; closed-source kernel/kext ABI constants
 * are NOT yet measured against the 26C5035r kernelcache on piano.  Every such slot below is
 * an explicit TODO sentinel (OS_ABI_OFFSET_UNSET), never a guessed number.  A value may be
 * replaced only with on-device/kernelcache evidence (record the symbol + build + hash).
 *
 * Replace the sentinels in the same order the IPC/kext bring-up needs them:
 *   1. OSObject/OSMetaClass slots (getMetaClass, release) and IOService vtable slot count;
 *   2. IOBlockStorageDevice / IOHIDFamily / IOHIDEventDriver slots and instance sizes;
 *   3. IOMobileFramebufferLegacy meta/ctor/dtor/vsync anchors and class size;
 *   4. IOSurface field offsets and KPI link VAs;
 *   5. kernel VA/text/heap bounds for the 26C5035r kernelcache.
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

/* Sentinel for every not-yet-measured closed-source ABI value.  Callers that require a
 * verified value must check `!= OS_ABI_OFFSET_UNSET` and refuse/fail closed otherwise. */
#define OS_ABI_OFFSET_UNSET            0xFFFFFFFFu
#define OS_ABI_OFFSETS_VERIFIED        0

/* ---- 1. XNU / IOKit base classes (TODO: measure on 26C5035r) ---- */
#define OS_ABI_IOSERVICE_NATIVE_VTABLE_SLOTS  OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSERVICE_VTABLE_SLOTS         OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_OSOBJECT_GET_METACLASS_SLOT    OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_OSOBJECT_RELEASE_SLOT          OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOBLOCK_STORAGE_VTABLE_SLOTS   OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */

/* ---- 2. IOHIDFamily (TODO: measure on 26C5035r) ---- */
#define OS_ABI_IOHID_DEVICE_VTABLE_SLOTS      OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOHID_DEVICE_INSTANCE_SIZE     OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOHID_EVENT_DRIVER_VTABLE_SLOTS OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOHID_EVENT_DRIVER_DISPATCH_SLOT OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOHID_EVENT_CHILDREN_OFFSET    OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */

/* ---- 3. IOMobileFramebufferLegacy / display (TODO: measure on 26C5035r) ---- */
#define OS_ABI_IOMFB_LEGACY_VTABLE_SLOTS      OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOMFB_LEGACY_CLASS_SIZE        OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOMFB_LEGACY_META_VA           OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */

/* ---- 4. IOSurface field offsets and KPI anchors (TODO: measure on 26C5035r) ---- */
#define OS_ABI_IOSURFACE_CLASS_SIZE           OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSURFACE_BUFFER_DESC_OFF      OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSURFACE_WIDTH_OFF            OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSURFACE_HEIGHT_OFF           OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSURFACE_STRIDE_OFF           OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_IOSURFACE_FORMAT_OFF           OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */

/* ---- 5. Kernel VA ranges (TODO: measure on 26C5035r) ---- */
#define OS_ABI_KERNEL_VA_MIN                  OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_KERNEL_HEAP_MIN                OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_KERNEL_HEAP_MAX                OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_KERNEL_TEXT_MIN                OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */
#define OS_ABI_KERNEL_TEXT_MAX                OS_ABI_OFFSET_UNSET /* TODO(26C5035r) */

#endif /* PIANO_OS_PROFILE_MACOS_27_3_26C5035R_OS_ABI_OFFSETS_H */
