/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CallerPrivilegeContract.h — unified caller privilege gating (L2.5). */
#pragma once
#ifndef PIANO_CALLER_PRIVILEGE_CONTRACT_H
#define PIANO_CALLER_PRIVILEGE_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PianoPrivilegeLevel {
    PIANO_PRIV_ANY               = 0,
    PIANO_PRIV_CONSOLE           = 1,
    PIANO_PRIV_ROOT              = 2,
    PIANO_PRIV_PLATFORM_ENTITLED = 3,
} PianoPrivilegeLevel;

typedef struct PianoCallerCreds {
    BOOL isRoot;
    BOOL isConsole;
    BOOL isPlatformBinary;
    BOOL hasSocLimitEnt;
    BOOL hasSmcAccessEnt;
} PianoCallerCreds;

static inline BOOL pianoCallerAllowed(const PianoCallerCreds *creds,
                                      PianoPrivilegeLevel required)
{
    if (required == PIANO_PRIV_ANY) {
        return (BOOL)1;
    }
    if (creds == 0) {
        return (BOOL)0;
    }
    if (required == PIANO_PRIV_CONSOLE) {
        return (creds->isRoot || creds->isConsole) ? (BOOL)1 : (BOOL)0;
    }
    if (required == PIANO_PRIV_ROOT) {
        return creds->isRoot ? (BOOL)1 : (BOOL)0;
    }
    if (required == PIANO_PRIV_PLATFORM_ENTITLED) {
        return (creds->isPlatformBinary && creds->hasSocLimitEnt && creds->hasSmcAccessEnt)
               ? (BOOL)1 : (BOOL)0;
    }
    return (BOOL)0;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_CALLER_PRIVILEGE_CONTRACT_H */
