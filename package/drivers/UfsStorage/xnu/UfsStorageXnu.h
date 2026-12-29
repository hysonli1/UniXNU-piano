/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageXnu.h — XNU IOKit IOService wrapper for the L3 UfsStorage driver.
 *
 * Owns the UFSHCI register mapping (device memory index 0) and injects it into the
 * portable driver through UfsHwAdapter + UfsPlatformOps. Write permission is never
 * decided here: checkAndSubmitWrite4k() goes through piano_ufs_storage_check_write().
 */
#pragma once
#ifndef PIANO_UFS_STORAGE_XNU_H
#define PIANO_UFS_STORAGE_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>

#include "../UfsStorageDriver.h"
#include "../UfsHwAdapter.h"

class PianoUfsStorageService : public IOService {
    OSDeclareDefaultStructors(PianoUfsStorageService)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    /* Strict LUN 0 write gate: kIOReturnNotPermitted unless the driver's dual-boot
     * guard accepts the range (stage 3 + piano-ufs-write=1 + validated GPT window). */
    IOReturn checkAndSubmitWrite4k(UINT32 lun, UINT64 lba, UINT32 blocks);

    /* Read-only inspection for host tests / diagnostics. */
    bool hasMmioMap() const { return fMmioMap != nullptr; }
    IOByteCount mappedLength() const { return (fMmioMap != nullptr) ? fMmioMap->getLength() : 0; }
    const UfsPlatformOps *platformOps() const { return &fOps; }

private:
    IOMemoryMap *fMmioMap = nullptr;
    piano::ufs::UfsHwAdapter fHw{};
    UfsPlatformOps fOps{};
    BOOL fOpsBound = (BOOL)0;
};

#endif /* PIANO_UFS_STORAGE_XNU_H */
