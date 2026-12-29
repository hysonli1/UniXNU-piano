/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapXnu.cpp — XNU IOKit adapter for the L4 piano bootstrap service.
 *
 * Owns the PianoBootstrapService IOService, reads the legacy boot-args and the /chosen
 * piano-boot-args property, and registers the 6 string-only L3 driver personalities in
 * gIOCatalogue from start() (never from a static constructor).
 *
 * The two large buffers live in zero-initialised .bss so every stack frame stays well
 * below the 2048-byte kernel budget.  This TU is compiled from KERNEL_SRCS with the real
 * XNU headers; host tests use scripts/piano/mock_xnu. */
#include "types.h"
#include "../BootstrapService.h"

#include "BootArgsContract.h"
#include "bootlog/BootLog.h"

#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSContainers.h>

/* Strong platform seams referenced by Common/debug/DebugUtil.cpp (weak_import there). */
extern "C" BOOL piano_bootarg_u64(const CHAR8 *key, UINT64 *outValue)
{
    return pianoBootArgsLookupU64(key, outValue);
}

extern "C" VOID piano_console_log_write(const CHAR8 *str)
{
    if (str != nullptr) {
        kprintf("%s", str);
    }
}

namespace {

/* Zero-initialised .bss: no stack frame carries these. */
CHAR8 gAdtBootArgsScratch[PIANO_EXTENDED_BOOTARGS_MAX + 1u];
BootLog gBootLog;
bool gCataloguePersonalitiesRegistered = false;

/* Copy the /chosen piano-boot-args property into gAdtBootArgsScratch.  Handles OSData
 * (with or without a trailing NUL) and OSString; never writes past the 4096-char cap. */
VOID CopyAdtBootArgs(const OSObject *value)
{
    gAdtBootArgsScratch[0] = '\0';
    if (value == nullptr) {
        return;
    }
    if (const OSData *data = OSDynamicCast(OSData, value)) {
        const UINT8 *bytes = static_cast<const UINT8 *>(data->getBytesNoCopy());
        UINT32 length = (UINT32)data->getLength();
        UINT32 i = 0u;

        if (bytes == nullptr) {
            return;
        }
        if (length > PIANO_EXTENDED_BOOTARGS_MAX) {
            length = PIANO_EXTENDED_BOOTARGS_MAX;
        }
        while ((i < length) && (bytes[i] != 0u)) {
            gAdtBootArgsScratch[i] = (CHAR8)bytes[i];
            ++i;
        }
        gAdtBootArgsScratch[i] = '\0';
        return;
    }
    if (const OSString *string = OSDynamicCast(OSString, value)) {
        const char *cString = string->getCStringNoCopy();
        UINT32 i = 0u;

        if (cString == nullptr) {
            return;
        }
        while ((i < PIANO_EXTENDED_BOOTARGS_MAX) && (cString[i] != '\0')) {
            gAdtBootArgsScratch[i] = cString[i];
            ++i;
        }
        gAdtBootArgsScratch[i] = '\0';
    }
}

/* Build the OSArray of OSDictionary personalities from the string-only table and submit
 * it to gIOCatalogue->addDrivers(array, true).  Idempotent across repeated start(). */
bool SetStringProperty(OSDictionary *dictionary, const char *key, const char *value)
{
    OSString *string;
    bool ok;

    if ((dictionary == nullptr) || (key == nullptr) || (value == nullptr)) {
        return false;
    }
    string = OSString::withCString(value);
    if (string == nullptr) {
        return false;
    }
    ok = dictionary->setObject(key, string);
    string->release();
    return ok;
}

VOID piano_xnu_register_catalogue_personalities(VOID)
{
    UINT32 count = 0u;
    const PianoDtPersonality *personalities;
    OSArray *array;
    UINT32 next = 0u;

    if (gCataloguePersonalitiesRegistered || (gIOCatalogue == nullptr)) {
        return;
    }
    personalities = piano_bootstrap_personalities(&count);
    if ((personalities == nullptr) || (count == 0u)) {
        return;
    }
    array = OSArray::withCapacity(count);
    if (array == nullptr) {
        return;
    }
    for (UINT32 i = 0u; i < count; ++i) {
        const PianoDtPersonality *personality = &personalities[i];
        OSDictionary *dictionary = OSDictionary::withCapacity(5u);
        OSNumber *score;
        bool ok;

        if (dictionary == nullptr) {
            continue;
        }
        score = OSNumber::withNumber((unsigned long long)personality->probeScore, 32u);
        ok = (score != nullptr);
        ok = ok && SetStringProperty(dictionary, "IOClass", personality->ioClass);
        ok = ok && SetStringProperty(dictionary, "IOProviderClass",
                                     personality->providerClass);
        ok = ok && SetStringProperty(dictionary, "IONameMatch", personality->ionameMatch);
        ok = ok && SetStringProperty(dictionary, "CFBundleIdentifier",
                                     personality->bundleId);
        if (score != nullptr) {
            ok = ok && dictionary->setObject("IOProbeScore", score);
            score->release();
        }
        if (ok && array->setObject(next, dictionary)) {
            ++next;
        }
        dictionary->release();
    }
    if (next != 0u) {
        if (gIOCatalogue->addDrivers(array, true) == kIOReturnSuccess) {
            gCataloguePersonalitiesRegistered = true;
        }
    }
    array->release();
}

} /* namespace */

class PianoBootstrapService : public IOService {
    OSDeclareDefaultStructors(PianoBootstrapService)
public:
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(PianoBootstrapService, IOService)

bool PianoBootstrapService::start(IOService *provider)
{
    const char *legacyArgs = "";
    boot_args *bootArgs;
    IORegistryEntry *chosen;

    if (!IOService::start(provider)) {
        return false;
    }

    bootArgs = PE_boot_args();
    if (bootArgs != nullptr) {
        legacyArgs = bootArgs->CommandLine;
    }

    gAdtBootArgsScratch[0] = '\0';
    chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen != nullptr) {
        CopyAdtBootArgs(chosen->getProperty(PIANO_ADT_BOOTARGS_PROP));
        chosen->release();
    }

    (VOID)piano_bootstrap_run(legacyArgs, gAdtBootArgsScratch, &gBootLog,
                              (UINT32)sizeof(gBootLog));

    piano_xnu_register_catalogue_personalities();
    piano_bootstrap_run_late();
    (VOID)registerService();
    return true;
}
