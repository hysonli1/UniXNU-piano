/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOCatalogue.h — host-test-only mock of the IOKit driver catalogue.
 *
 * addDrivers() records each personality dictionary so host tests can inspect what a
 * driver submitted.  gIOCatalogue points at the single in-process mock catalogue:
 *   gIOCatalogue->mockPersonalityCount()
 *   gIOCatalogue->mockPersonalityAt(index)
 *   gIOCatalogue->mockReset()
 * This is NOT Apple code and must never be shipped in a kernel or device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOCATALOGUE_H
#define PIANO_MOCK_IOKIT_IOCATALOGUE_H

#include <IOKit/IOLib.h>
#include <libkern/c++/OSContainers.h>
#include <libkern/c++/OSObject.h>

class IOCatalogue {
public:
    static constexpr unsigned int kMockMaxPersonalities = 64;

    IOCatalogue() = default;

    IOReturn addDrivers(OSArray *drivers, bool doNubMatching = true)
    {
        (void)doNubMatching;
        if (drivers == nullptr) {
            return kIOReturnBadArgument;
        }
        for (unsigned int i = 0; i < drivers->getCount(); i++) {
            OSDictionary *personality = OSDynamicCast(OSDictionary, drivers->getObject(i));
            if (personality == nullptr) {
                continue;
            }
            if (personalityCount_ >= kMockMaxPersonalities) {
                return kIOReturnNoMemory;
            }
            personality->retain();
            personalities_[personalityCount_++] = personality;
        }
        return kIOReturnSuccess;
    }

    /* ---- host-test helpers (not part of the XNU IOCatalogue ABI) ---- */

    unsigned int mockPersonalityCount() const { return personalityCount_; }

    OSDictionary *mockPersonalityAt(unsigned int index) const
    {
        return index < personalityCount_ ? personalities_[index] : nullptr;
    }

    void mockReset()
    {
        for (unsigned int i = 0; i < personalityCount_; i++) {
            if (personalities_[i] != nullptr) {
                personalities_[i]->release();
                personalities_[i] = nullptr;
            }
        }
        personalityCount_ = 0;
    }

private:
    OSDictionary *personalities_[kMockMaxPersonalities] = {};
    unsigned int personalityCount_ = 0;
};

inline IOCatalogue gMockIOCatalogueInstance;
inline IOCatalogue *gIOCatalogue = &gMockIOCatalogueInstance;

#endif /* PIANO_MOCK_IOKIT_IOCATALOGUE_H */
