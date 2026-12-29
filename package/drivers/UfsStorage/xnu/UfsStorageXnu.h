/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageXnu.h — XNU IOKit IOService wrapper for the L3 UfsStorage driver.
 *
 * Owns the UFSHCI register mapping (device memory index 0) and injects it into the
 * portable driver through UfsHwAdapter + UfsPlatformOps. Write permission is never
 * decided here: checkAndSubmitWrite4k() goes through ufs_storage_check_write().
 */
#pragma once
#ifndef UFS_STORAGE_XNU_H
#define UFS_STORAGE_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>

#include "../UfsStorageDriver.h"
#include "../UfsHwAdapter.h"

class UfsStorageService : public IOService {
    OSDeclareDefaultStructors(UfsStorageService)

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
    ufsstorage::ufs::UfsHwAdapter fHw{};
    UfsPlatformOps fOps{};
    BOOL fOpsBound = (BOOL)0;
};

#endif /* UFS_STORAGE_XNU_H */
