/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapXnu.h — shared XNU adapter class declarations for L4 Bootstrap.
 *
 * Included by both xnu/BootstrapXnu.cpp and tests/bootstrap_test.cpp so the mock
 * host test and the kernel adapter share one ODR-consistent class layout.
 */
#pragma once
#ifndef SERVICES_BOOTSTRAP_XNU_H
#define SERVICES_BOOTSTRAP_XNU_H

#include <IOKit/IOService.h>

class BoardNub : public IOService {
    OSDeclareDefaultStructors(BoardNub)
public:
    bool compareName(OSString *name, OSString **matched = nullptr) const override;
};

class BootstrapService : public IOService {
    OSDeclareDefaultStructors(BootstrapService)
public:
    bool start(IOService *provider) override;
private:
    bool nubsPublished_ = false;
};

#endif /* SERVICES_BOOTSTRAP_XNU_H */
