/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOLib.h — host-test-only mock IOKit scalar types and logging/sleep primitives.
 *
 * This is NOT Apple code: it is a small, self-contained stand-in used only by the host
 * test runner.  It must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOLIB_H
#define PIANO_MOCK_IOKIT_IOLIB_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#define PIANO_IOLIB_MOCK_INLINE inline
#else
#define PIANO_IOLIB_MOCK_INLINE static inline
#endif

typedef uint8_t UInt8;
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef uint64_t UInt64;
typedef int8_t SInt8;
typedef int16_t SInt16;
typedef int32_t SInt32;
typedef int64_t SInt64;
typedef unsigned char Boolean;

typedef int32_t IOReturn;
typedef int32_t kern_return_t;
typedef uint64_t IOPhysicalAddress;
typedef uint64_t IOVirtualAddress;
typedef uint64_t IOByteCount;
typedef IOByteCount IOPhysicalLength;
typedef uint32_t IOOptionBits;

enum {
    kIOReturnSuccess = 0,
    kIOReturnError = -1,
    kIOReturnNotReady = -2,
    kIOReturnUnsupported = -3,
    kIOReturnBadArgument = -4,
    kIOReturnNoMemory = -5,
    kIOReturnIOError = -6,
    kIOReturnNotPermitted = -7,
};

/* Host log sink: when set, IOLog() delivers the formatted message to this handler
 * instead of stderr.  Reset with mock_iolog_set_handler(NULL). */
typedef void (*piano_mock_iolog_handler_t)(const char *message);

#if defined(__cplusplus)
inline piano_mock_iolog_handler_t piano_mock_iolog_handler = NULL;
#else
__attribute__((weak)) piano_mock_iolog_handler_t piano_mock_iolog_handler;
#endif

PIANO_IOLIB_MOCK_INLINE void mock_iolog_set_handler(piano_mock_iolog_handler_t handler)
{
    piano_mock_iolog_handler = handler;
}

PIANO_IOLIB_MOCK_INLINE piano_mock_iolog_handler_t mock_iolog_get_handler(void)
{
    return piano_mock_iolog_handler;
}

PIANO_IOLIB_MOCK_INLINE void __attribute__((format(printf, 1, 2))) IOLog(const char *format, ...)
{
    char buffer[512];
    va_list arguments;
    piano_mock_iolog_handler_t handler;

    va_start(arguments, format);
    vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    handler = mock_iolog_get_handler();
    if (handler != NULL) {
        handler(buffer);
    } else {
        fputs(buffer, stderr);
    }
}

PIANO_IOLIB_MOCK_INLINE void IODelay(unsigned int microseconds)
{
    (void)microseconds;
}

PIANO_IOLIB_MOCK_INLINE void IOSleep(unsigned int milliseconds)
{
    (void)milliseconds;
}

#undef PIANO_IOLIB_MOCK_INLINE

#ifdef __cplusplus
}
#endif

#endif /* PIANO_MOCK_IOKIT_IOLIB_H */
