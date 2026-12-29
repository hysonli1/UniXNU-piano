/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapXnu.h — shared XNU adapter class declarations for L4 Bootstrap.
 *
 * Included by both xnu/BootstrapXnu.cpp and tests/bootstrap_test.cpp so the mock
 * host test and the kernel adapter share one ODR-consistent class layout.
 */
#pragma once
#ifndef PIANO_BOOTSTRAP_XNU_H
#define PIANO_BOOTSTRAP_XNU_H

#include <IOKit/IOService.h>

class PianoBoardNub : public IOService {
    OSDeclareDefaultStructors(PianoBoardNub)
public:
    bool compareName(OSString *name, OSString **matched = nullptr) const override;
};

class PianoBootstrapService : public IOService {
    OSDeclareDefaultStructors(PianoBootstrapService)
public:
    bool start(IOService *provider) override;
private:
    bool nubsPublished_ = false;
};

#endif /* PIANO_BOOTSTRAP_XNU_H */
