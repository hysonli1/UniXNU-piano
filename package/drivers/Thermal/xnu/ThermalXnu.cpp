/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalXnu.cpp — XNU IOService wrapper for the SM8750 piano thermal driver.
 *
 * Lifecycle:
 *   probe()  stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex() calls.
 *   start()  stage 1..3    -> map mandatory TSENS TM [0..3] + SROT [4..7], optional
 *                             SPMI0 [8..11] (CORE, CNFG0, OBSRVR, CHNLS), optional
 *                             SCMI shmem TX [12] + CPUCP TX [13]; bind ThermalHwAdapter;
 *                             piano_thermal_init(); publish state; registerService().
 *   pollOnce(nowUs)        -> piano_thermal_poll(nowUs) + refresh published properties.
 *   stop()/free()          -> piano_thermal_reset(), unbind ops, reset adapter, release
 *                             every IOMemoryMap.
 *
 * Runtime control (callPlatformFunction, ACTIVE stage 3 only):
 *   CROSS_PFN_THERMAL_PROFILE ("piano-thermal-profile") takes param1 = pointer to a
 *   UINT32 ThermalProfile value (0..2) and returns kIOReturnSuccess, kIOReturnBadArgument,
 *   kIOReturnNotReady, or kIOReturnError. Unknown names delegate to IOService.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif

#include "types.h"
#include "time/ArchTimer.h"
#include "../ThermalDriver.h"
#include "../ThermalHwAdapter.h"
#include "ThermalXnu.h"

OSDefineMetaClassAndStructors(PianoThermalService, IOService)

namespace {

constexpr unsigned int kWinTsensTmBase   = 0u;
constexpr unsigned int kWinTsensSrotBase = 4u;
constexpr unsigned int kWinSpmiCore      = 8u;
constexpr unsigned int kWinSpmiCnfg0     = 9u;
constexpr unsigned int kWinSpmiObsrvr    = 10u;
constexpr unsigned int kWinSpmiChnls     = 11u;
constexpr unsigned int kWinScmiShmemTx   = 12u;
constexpr unsigned int kWinCpucpTx       = 13u;

BOOL ThermalStrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return FALSE;
    }
    while (*a != 0 && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

UINT32 ThermalWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

UINT64 ThermalNowTicks(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowTicks();
}

UINT64 ThermalNowUs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

VOID ThermalDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
#if defined(ARCH_TIMER_HOST)
        archTimerHostAdvance(archTimerUsToTicks((UINT64)us, archTimerFreq()));
#endif
    }
}

} /* namespace */

bool PianoThermalService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (unsigned int i = 0u; i < kWindowCount; ++i) {
        maps_[i] = nullptr;
    }
    adapter_.reset();
    started_ = false;
    return true;
}

void PianoThermalService::free()
{
    piano_thermal_reset();
    piano_thermal_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *PianoThermalService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_THERMAL) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapDeviceMemoryWithIndex() call */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoThermalService::mapWindow(IOService *provider, unsigned int index,
                                    UINT32 minSize, IOMemoryMap **outMap)
{
    if (provider == nullptr || outMap == nullptr || index >= kWindowCount) {
        return false;
    }
    IODeviceMemory *memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(index, 0);
    if (map == nullptr) {
        return false;
    }
    if (map->getVirtualAddress() == 0 || map->getLength() < (IOByteCount)minSize) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void PianoThermalService::releaseMaps()
{
    for (unsigned int i = 0u; i < kWindowCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

bool PianoThermalService::start(IOService *provider)
{
    pianothermal::HwAdapterConfig config = {};

    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_THERMAL) == DRV_STAGE_INERT) {
        return false; /* never map at stage 0, even if start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();

    /* Mandatory windows [0..3]: TSENS0..3 TM, [4..7]: TSENS0..3 SROT. */
    for (unsigned int c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        if (!mapWindow(provider, kWinTsensTmBase + c,
                       QCOM_SOC_TSENS_WINDOW_SIZE, &maps_[kWinTsensTmBase + c]) ||
            !mapWindow(provider, kWinTsensSrotBase + c,
                       QCOM_SOC_TSENS_WINDOW_SIZE, &maps_[kWinTsensSrotBase + c])) {
            stop(provider);
            return false;
        }
        config.tsensTmBase[c] =
            reinterpret_cast<VOID *>(maps_[kWinTsensTmBase + c]->getVirtualAddress());
        config.tsensTmSize[c] =
            ThermalWindowSize(maps_[kWinTsensTmBase + c]->getLength());
        config.tsensSrotBase[c] =
            reinterpret_cast<VOID *>(maps_[kWinTsensSrotBase + c]->getVirtualAddress());
        config.tsensSrotSize[c] =
            ThermalWindowSize(maps_[kWinTsensSrotBase + c]->getLength());
    }

    /* Optional windows [8..11]: SPMI0 CORE, CNFG0, OBSRVR, CHNLS.
     * Note BootstrapDevices.def orders OBSRVR at [10] and CHNLS at [11]. */
    if (provider->getDeviceMemoryWithIndex(kWinSpmiCore) != nullptr &&
        provider->getDeviceMemoryWithIndex(kWinSpmiCnfg0) != nullptr &&
        provider->getDeviceMemoryWithIndex(kWinSpmiObsrvr) != nullptr) {
        IOMemoryMap *coreMap = nullptr;
        IOMemoryMap *cnfgMap = nullptr;
        IOMemoryMap *obsvMap = nullptr;
        if (mapWindow(provider, kWinSpmiCore, QCOM_SOC_SPMI_CORE_SIZE, &coreMap) &&
            mapWindow(provider, kWinSpmiCnfg0, 0x1000u, &cnfgMap) &&
            mapWindow(provider, kWinSpmiObsrvr, QCOM_SPMI_OBS_STRIDE, &obsvMap)) {
            maps_[kWinSpmiCore] = coreMap;
            maps_[kWinSpmiCnfg0] = cnfgMap;
            maps_[kWinSpmiObsrvr] = obsvMap;
            config.spmiCoreBase = reinterpret_cast<VOID *>(coreMap->getVirtualAddress());
            config.spmiCoreSize = ThermalWindowSize(coreMap->getLength());
            config.spmiCnfgBase = reinterpret_cast<VOID *>(cnfgMap->getVirtualAddress());
            config.spmiCnfgSize = ThermalWindowSize(cnfgMap->getLength());
            config.spmiObsrvrBase = reinterpret_cast<VOID *>(obsvMap->getVirtualAddress());
            config.spmiObsrvrSize = ThermalWindowSize(obsvMap->getLength());

            if (provider->getDeviceMemoryWithIndex(kWinSpmiChnls) != nullptr) {
                IOMemoryMap *chnlMap = nullptr;
                if (mapWindow(provider, kWinSpmiChnls, QCOM_SPMI_CHNL_STRIDE, &chnlMap)) {
                    maps_[kWinSpmiChnls] = chnlMap;
                    config.spmiChnlsBase =
                        reinterpret_cast<VOID *>(chnlMap->getVirtualAddress());
                    config.spmiChnlsSize = ThermalWindowSize(chnlMap->getLength());
                }
            }
        } else {
            if (coreMap != nullptr) {
                coreMap->release();
            }
            if (cnfgMap != nullptr) {
                cnfgMap->release();
            }
            if (obsvMap != nullptr) {
                obsvMap->release();
            }
        }
    }

    /* Optional windows [12..13]: SCMI shmem TX + CPUCP TX mailbox. */
    if (provider->getDeviceMemoryWithIndex(kWinScmiShmemTx) != nullptr &&
        provider->getDeviceMemoryWithIndex(kWinCpucpTx) != nullptr) {
        IOMemoryMap *shmemMap = nullptr;
        IOMemoryMap *txMap = nullptr;
        if (mapWindow(provider, kWinScmiShmemTx, QCOM_SOC_SCMI_SHMEM_TX_SIZE, &shmemMap) &&
            mapWindow(provider, kWinCpucpTx, QCOM_SOC_CPUCP_TX_SIZE, &txMap)) {
            maps_[kWinScmiShmemTx] = shmemMap;
            maps_[kWinCpucpTx] = txMap;
            config.scmiShmemBase = reinterpret_cast<VOID *>(shmemMap->getVirtualAddress());
            config.scmiShmemSize = ThermalWindowSize(shmemMap->getLength());
            config.cpucpTxBase = reinterpret_cast<VOID *>(txMap->getVirtualAddress());
            config.cpucpTxSize = ThermalWindowSize(txMap->getLength());
        } else {
            if (shmemMap != nullptr) {
                shmemMap->release();
            }
            if (txMap != nullptr) {
                txMap->release();
            }
        }
    }

    config.nowTicks = &ThermalNowTicks;
    config.nowUs = &ThermalNowUs;
    config.delayUs = &ThermalDelayUs;
    config.timeCtx = nullptr;

    adapter_.reset();
    if (adapter_.bind(config) == FALSE) {
        stop(provider);
        return false;
    }
    piano_thermal_bind_ops(adapter_.thermalOps());
    if (piano_thermal_init() == FALSE) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishState();
    registerService();
    return true;
}

void PianoThermalService::stop(IOService *provider)
{
    piano_thermal_reset();
    piano_thermal_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

bool PianoThermalService::pollOnce(UINT64 nowUs)
{
    if (!started_) {
        return false;
    }
    const bool ok = (piano_thermal_poll(nowUs) != FALSE);
    publishState();
    return ok;
}

bool PianoThermalService::publishNumber(const char *key, UINT32 value)
{
    if (key == nullptr) {
        return false;
    }
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, number);
    number->release();
    return ok;
}

void PianoThermalService::publishState()
{
    ThermalSnapshot snap = {};
    if (piano_thermal_snapshot(&snap) == FALSE) {
        return;
    }

    UINT32 validMask = 0u;
    if (snap.hasEacc != FALSE) {
        validMask |= PIANO_THERMAL_VALID_EACC;
        (void)publishNumber(PIANO_PROP_THERMAL_TEMP_EACC, (UINT32)snap.eaccMc);
    }
    if (snap.hasPacc != FALSE) {
        validMask |= PIANO_THERMAL_VALID_PACC;
        (void)publishNumber(PIANO_PROP_THERMAL_TEMP_PACC, (UINT32)snap.paccMc);
    }
    if (snap.hasGpu != FALSE) {
        validMask |= PIANO_THERMAL_VALID_GPU;
        (void)publishNumber(PIANO_PROP_THERMAL_TEMP_GPU, (UINT32)snap.gpuMc);
    }
    if (snap.hasBatt != FALSE) {
        validMask |= PIANO_THERMAL_VALID_BATT;
        (void)publishNumber(PIANO_PROP_THERMAL_TEMP_BATT, (UINT32)snap.battMc);
    }

    (void)publishNumber(CROSS_PROP_THERMAL_STATE, (UINT32)snap.pressure);
    (void)publishNumber(PIANO_PROP_THERMAL_PROFILE, (UINT32)snap.profile);
    (void)publishNumber(PIANO_PROP_THERMAL_GPU_CEILING, snap.gpuCeilingKhz);
    (void)publishNumber(PIANO_PROP_THERMAL_POLL_MS, snap.pollPeriodMs);
    (void)publishNumber(PIANO_PROP_THERMAL_VALID_MASK, validMask);
}

IOReturn PianoThermalService::callPlatformFunction(const OSSymbol *functionName,
                                                   bool waitForFunction, void *param1,
                                                   void *param2, void *param3,
                                                   void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction, param1,
                                param2, param3, param4);
}

IOReturn PianoThermalService::callPlatformFunction(const char *functionName,
                                                   bool waitForFunction, void *param1,
                                                   void *param2, void *param3,
                                                   void *param4)
{
    if (ThermalStrEq(functionName, CROSS_PFN_THERMAL_PROFILE) == FALSE) {
        return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                               param3, param4);
    }
    if (!started_ || piano_thermal_stage() != DRV_STAGE_ACTIVE) {
        return kIOReturnNotReady;
    }
    if (param1 == nullptr) {
        return kIOReturnBadArgument;
    }
    const UINT32 rawProfile = *reinterpret_cast<const UINT32 *>(param1);
    if (rawProfile > (UINT32)THERMAL_PROFILE_PERFORMANCE) {
        return kIOReturnBadArgument;
    }
    if (piano_thermal_set_profile((ThermalProfile)rawProfile) == FALSE) {
        return kIOReturnError;
    }
    publishState();
    return kIOReturnSuccess;
}
