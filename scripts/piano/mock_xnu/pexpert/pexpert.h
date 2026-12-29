/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* pexpert/pexpert.h — host-test-only mock of the XNU platform expert boot-arg API.
 *
 * This is NOT Apple code: it is a small, self-contained stand-in used only by the host
 * test runner so that kernel-path driver code can compile and link on the host against
 * scripts/piano/mock_xnu.  It must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_PEXPERT_PEXPERT_H
#define PIANO_MOCK_PEXPERT_PEXPERT_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#define PIANO_PE_MOCK_INLINE inline
#else
#define PIANO_PE_MOCK_INLINE static inline
#endif

#define PIANO_MOCK_BOOT_ARGS_MAX 1024

/* Minimal stand-in for XNU's struct boot_args.  CommandLine is the string parsed by
 * PE_parse_boot_argn(); the other fields exist so code that reads them still compiles. */
typedef struct boot_args {
    uint16_t Revision;
    uint16_t Version;
    uint32_t virtBase;
    uint32_t physBase;
    uint32_t memSize;
    uint32_t topOfKernelData;
    void *video;
    void *deviceTreeP;
    uint32_t deviceTreeLength;
    char CommandLine[PIANO_MOCK_BOOT_ARGS_MAX];
} boot_args;

#if defined(__cplusplus)
inline boot_args piano_mock_boot_args_storage{};
#else
__attribute__((weak)) boot_args piano_mock_boot_args_storage;
#endif

PIANO_PE_MOCK_INLINE boot_args *piano_mock_boot_args(void)
{
    return &piano_mock_boot_args_storage;
}

/* Install the boot-args command line (e.g. "piano-ufs=2 piano-touch=3 flag").  Returns the
 * shared storage so callers may inspect boot_args fields after setting it. */
PIANO_PE_MOCK_INLINE boot_args *mock_pe_set_boot_args(const char *commandLine)
{
    boot_args *args = piano_mock_boot_args();
    size_t length;

    if (commandLine == NULL) {
        commandLine = "";
    }
    length = strlen(commandLine);
    if (length >= sizeof(args->CommandLine)) {
        length = sizeof(args->CommandLine) - 1u;
    }
    memcpy(args->CommandLine, commandLine, length);
    args->CommandLine[length] = '\0';
    return args;
}

PIANO_PE_MOCK_INLINE char *PE_boot_args(void)
{
    return piano_mock_boot_args()->CommandLine;
}

/* Match a command-line key.  A leading '-' is optional on either side so both "-flag" and
 * "flag" spellings resolve to the same boot arg. */
PIANO_PE_MOCK_INLINE int piano_mock_pe_key_matches(const char *token, size_t tokenLength,
                                                   const char *wanted)
{
    size_t wantedLength = strlen(wanted);

    if (tokenLength == wantedLength && memcmp(token, wanted, wantedLength) == 0) {
        return 1;
    }
    if (wantedLength > 0u && wanted[0] == '-' && tokenLength == wantedLength - 1u &&
        memcmp(token, wanted + 1, tokenLength) == 0) {
        return 1;
    }
    if (tokenLength > 0u && token[0] == '-' && wantedLength == tokenLength - 1u &&
        memcmp(token + 1, wanted, wantedLength) == 0) {
        return 1;
    }
    return 0;
}

/* PE_parse_boot_argn(arg_string, arg_ptr, max_arg):
 *   max_arg > 8       -> copy the value string (NUL-terminated) into arg_ptr
 *   max_arg 1/2/4/8   -> parse a decimal or 0x-prefixed integer into that many bytes
 * A bare "key" token yields the integer 1 (or the string "1" for string callers).
 * Returns 1 when the key is present, 0 otherwise (arg_ptr is left untouched). */
PIANO_PE_MOCK_INLINE int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg)
{
    const char *cursor;
    size_t wantedLength;

    if (arg_string == NULL || arg_ptr == NULL || max_arg <= 0) {
        return 0;
    }
    wantedLength = strlen(arg_string);
    if (wantedLength == 0u) {
        return 0;
    }
    cursor = piano_mock_boot_args()->CommandLine;
    while (*cursor != '\0') {
        const char *token;
        const char *equals;
        const char *value;
        size_t tokenLength;
        size_t keyLength;
        size_t valueLength;

        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\r') {
            cursor++;
        }
        token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' && *cursor != '\n' &&
               *cursor != '\r') {
            cursor++;
        }
        tokenLength = (size_t)(cursor - token);
        if (tokenLength == 0u) {
            continue;
        }
        equals = (const char *)memchr(token, '=', tokenLength);
        keyLength = equals != NULL ? (size_t)(equals - token) : tokenLength;
        if (!piano_mock_pe_key_matches(token, keyLength, arg_string)) {
            continue;
        }
        value = equals != NULL ? equals + 1 : NULL;
        valueLength = equals != NULL ? (size_t)((token + tokenLength) - value) : 0u;
        if (max_arg > 8) {
            size_t copyLength = valueLength;
            if (copyLength > (size_t)max_arg - 1u) {
                copyLength = (size_t)max_arg - 1u;
            }
            if (copyLength > 0u && value != NULL) {
                memcpy(arg_ptr, value, copyLength);
            }
            ((char *)arg_ptr)[copyLength] = '\0';
            return 1;
        }
        {
            char number[64];
            size_t numberLength = valueLength;
            uint64_t parsed = 0;
            size_t byteCount = (size_t)max_arg;

            if (equals != NULL && value != NULL) {
                if (numberLength >= sizeof(number)) {
                    numberLength = sizeof(number) - 1u;
                }
                memcpy(number, value, numberLength);
                number[numberLength] = '\0';
                parsed = (uint64_t)strtoull(number, NULL, 0);
            } else {
                parsed = 1u;
            }
            if (byteCount > sizeof(parsed)) {
                byteCount = sizeof(parsed);
            }
            memset(arg_ptr, 0, byteCount);
            memcpy(arg_ptr, &parsed, byteCount);
        }
        return 1;
    }
    return 0;
}

PIANO_PE_MOCK_INLINE int __attribute__((format(printf, 1, 2))) kprintf(const char *format, ...)
{
    char buffer[512];
    va_list arguments;
    int length;

    va_start(arguments, format);
    length = vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    if (length < 0) {
        return length;
    }
    fputs(buffer, stderr);
    return length;
}

#undef PIANO_PE_MOCK_INLINE

#ifdef __cplusplus
}
#endif

#endif /* PIANO_MOCK_PEXPERT_PEXPERT_H */
