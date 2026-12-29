/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsStorageXnu.cpp — XNU IOKit IOService wrapper for the L3 UfsStorage driver.
 *
 * Stage 0 (piano-ufs=0, the default) never maps device memory: probe() returns NULL
 * before any mapDeviceMemoryWithIndex() call. Stages 1..3 map UFSHCI device memory
 * index 0, bind the UfsHwAdapter register window into UfsPlatformOps, run the portable
 * stage machine, and publish the stage / publish-mode / write-enabled properties.
 *
 * Zero heap in this file (the OSNumber/OSBoolean property objects are IOKit objects
 * created through their own allocators), no static constructors, no floating point.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>

#include "../UfsStorageDriver.h"
#include "../UfsHwAdapter.h"
#include "UfsStorageXnu.h"

namespace {

VOID PublishNumberProperty(IOService *service, const char *key, UINT64 value, unsigned int bits)
{
    if (service == nullptr) {
        return;
    }
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, bits);
    if (number == nullptr) {
        return;
    }
    (VOID)service->setProperty(key, number);
    number->release();
}

} /* namespace */

OSDefineMetaClassAndStructors(PianoUfsStorageService, IOService)

IOService *PianoUfsStorageService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    /* Stage 0 INERT: match nothing, map nothing, touch no MMIO. */
    if (pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT) {
        return nullptr;
    }
    if (score != nullptr) {
        *score = 0;
    }
    return this;
}

bool PianoUfsStorageService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT) {
        return false;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    if (fOpsBound || fMmioMap != nullptr) {
        piano_ufs_storage_reset();
        piano_ufs_storage_bind_ops(0);
    }
    if (fMmioMap != nullptr) {
        fMmioMap->release();
        fMmioMap = nullptr;
    }
    fHw.reset();
    fOpsBound = (BOOL)0;

    IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(0);
    if (map == nullptr) {
        IOService::stop(provider);
        return false;
    }
    const IOByteCount length = map->getLength();
    if (length < (IOByteCount)QCOM_SOC_UFS_MEM_SIZE) {
        map->release();
        IOService::stop(provider);
        return false;
    }

    volatile UINT8 *base = reinterpret_cast<volatile UINT8 *>(
        static_cast<ADDRESS>(map->getVirtualAddress()));
    if (base == nullptr ||
        fHw.bindWindow(base, (UINT32)length, (UINT64)map->getPhysicalAddress()) == (BOOL)0) {
        map->release();
        fHw.reset();
        IOService::stop(provider);
        return false;
    }
    if (fHw.fillPlatformOps(&fOps) == (BOOL)0) {
        map->release();
        fHw.reset();
        IOService::stop(provider);
        return false;
    }

    fMmioMap = map;
    fOpsBound = (BOOL)1;
    piano_ufs_storage_bind_ops(&fOps);
    if (piano_ufs_storage_init() == (BOOL)0) {
        stop(provider);
        return false;
    }

    PublishNumberProperty(this, "piano-stage", (UINT64)piano_ufs_storage_stage(), 32u);
    PublishNumberProperty(this, "piano-ufs-publish-mode",
                          (UINT64)piano_ufs_storage_publish_mode(), 32u);
    OSBoolean *writeEnabled = OSBoolean::withBoolean(
        piano_ufs_storage_write_enabled() != (BOOL)0);
    if (writeEnabled != nullptr) {
        (VOID)this->setProperty("piano-ufs-write-enabled", writeEnabled);
    }

    (VOID)registerService();
    return true;
}

void PianoUfsStorageService::stop(IOService *provider)
{
    if (fOpsBound || fMmioMap != nullptr) {
        piano_ufs_storage_reset();
        piano_ufs_storage_bind_ops(0);
    }
    if (fMmioMap != nullptr) {
        fMmioMap->release();
        fMmioMap = nullptr;
    }
    fHw.reset();
    fOpsBound = (BOOL)0;
    IOService::stop(provider);
}

void PianoUfsStorageService::free()
{
    if (fOpsBound || fMmioMap != nullptr) {
        piano_ufs_storage_reset();
        piano_ufs_storage_bind_ops(0);
    }
    if (fMmioMap != nullptr) {
        fMmioMap->release();
        fMmioMap = nullptr;
    }
    fHw.reset();
    fOpsBound = (BOOL)0;
    IOService::free();
}

IOReturn PianoUfsStorageService::checkAndSubmitWrite4k(UINT32 lun, UINT64 lba, UINT32 blocks)
{
    /* Strictly delegated to the portable guard; never flips native_owner_root_accepted. */
    if (piano_ufs_storage_check_write(lun, lba, blocks) == (BOOL)0) {
        return kIOReturnNotPermitted;
    }
    return kIOReturnSuccess;
}
