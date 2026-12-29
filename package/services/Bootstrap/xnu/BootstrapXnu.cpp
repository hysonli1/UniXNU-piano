/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapXnu.cpp — XNU IOKit adapter for the L4 piano bootstrap service.
 *
 * Owns the PianoBootstrapService IOService, reads the legacy boot-args and the /chosen
 * piano-boot-args property, publishes declarative PianoBoardNub software nubs for
 * < 16 MiB QUPv3 engines and Stage 2 Batch 2 devices, and registers the string-only
 * L3 driver personalities from BootstrapDevices.def in gIOCatalogue from start()
 * (never from a static constructor).
 *
 * The two large buffers live in zero-initialised .bss so every stack frame stays well
 * below the 2048-byte kernel budget.  This TU is compiled from KERNEL_SRCS with the real
 * XNU headers; host tests use scripts/piano/mock_xnu. */
#include "types.h"
#include "../BootstrapService.h"
#include "BootstrapXnu.h"

#include "BootArgsContract.h"
#include "bootlog/BootLog.h"

#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSContainers.h>

/* Strong platform seams referenced by Common/debug/DebugUtil.cpp (weak_import there). */
extern "C" BOOL debug_bootarg_u64(const CHAR8 *key, UINT64 *outValue)
{
    return bootArgsLookupU64(key, outValue);
}

extern "C" VOID debug_console_log_write(const CHAR8 *str)
{
    if (str != nullptr) {
        kprintf("%s", str);
    }
}

namespace {

/* Zero-initialised .bss: no stack frame carries these. */
CHAR8 gAdtBootArgsScratch[BOOTARGS_EXTENDED_MAX + 1u];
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
        if (length > BOOTARGS_EXTENDED_MAX) {
            length = BOOTARGS_EXTENDED_MAX;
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
        while ((i < BOOTARGS_EXTENDED_MAX) && (cString[i] != '\0')) {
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

VOID PublishBoardNubs(IOService *parent)
{
    UINT32 nubCount = 0u;
    const PianoBoardNubDesc *nubs;

    if (parent == nullptr) {
        return;
    }
    nubs = piano_bootstrap_board_nubs(&nubCount);
    if ((nubs == nullptr) || (nubCount == 0u)) {
        return;
    }
    for (UINT32 i = 0u; i < nubCount; ++i) {
        const PianoBoardNubDesc *desc = &nubs[i];
        PianoBoardNub *nub = new PianoBoardNub();
        UINT32 propLimit;
        UINT32 winLimit;

        if (nub == nullptr) {
            continue;
        }
        if (!nub->init(nullptr)) {
            nub->release();
            continue;
        }
        (VOID)nub->setName(desc->name);
        (VOID)nub->setProperty("name", desc->name);
        (VOID)nub->setProperty("compatible", desc->compatible);

        if (desc->gicIntId != 0u) {
            OSNumber *intId = OSNumber::withNumber((unsigned long long)desc->gicIntId, 32u);
            if (intId != nullptr) {
                (VOID)nub->setProperty("gic-intid", intId);
                intId->release();
            }
        }

        propLimit = (desc->propCount <= PIANO_BOARD_NUB_MAX_PROPS)
                        ? desc->propCount
                        : PIANO_BOARD_NUB_MAX_PROPS;
        for (UINT32 p = 0u; p < propLimit; ++p) {
            if ((desc->props[p].key != nullptr) && (desc->props[p].value != nullptr)) {
                (VOID)nub->setProperty(desc->props[p].key, desc->props[p].value);
            }
        }

        winLimit = (desc->windowCount <= PIANO_BOARD_NUB_MAX_WINDOWS)
                       ? desc->windowCount
                       : PIANO_BOARD_NUB_MAX_WINDOWS;
        if (winLimit > 0u) {
            OSArray *memArray = OSArray::withCapacity(winLimit);
            if (memArray != nullptr) {
                UINT32 added = 0u;
                for (UINT32 w = 0u; w < winLimit; ++w) {
                    const PianoBoardMmioWindow *win = &desc->windows[w];
                    IODeviceMemory *mem = IODeviceMemory::withRange(
                        (IOPhysicalAddress)win->base, (IOByteCount)win->size);
                    if (mem != nullptr) {
                        if (memArray->setObject(added, mem)) {
                            ++added;
                        }
                        mem->release();
                    }
                }
                if (added > 0u) {
                    nub->setDeviceMemory(memArray);
                }
                memArray->release();
            }
        }

        /* Never call map() or mapDeviceMemoryWithIndex() here: zero MMIO at stage 0.
         * attach(parent) retains nub; release() transfers ownership to parent. */
        if (nub->attach(parent)) {
            (VOID)nub->registerService();
        }
        nub->release();
    }
}

} /* namespace */

OSDefineMetaClassAndStructors(PianoBoardNub, IOService)

bool PianoBoardNub::compareName(OSString *name, OSString **matched) const
{
    if (IOService::compareName(name, matched)) {
        return true;
    }
    if (name == nullptr) {
        return false;
    }
    const OSString *compat = OSDynamicCast(OSString, getProperty("compatible"));
    if ((compat != nullptr) && compat->isEqualTo(name)) {
        if (matched != nullptr) {
            name->retain();
            *matched = name;
        }
        return true;
    }
    return false;
}

OSDefineMetaClassAndStructors(PianoBootstrapService, IOService)

bool PianoBootstrapService::start(IOService *provider)
{
    const char *legacyArgs = "";
    const BOOL wasBootstrapDone = piano_bootstrap_is_done();
    boot_args *bootArgs;
    IORegistryEntry *chosen;

    if (!IOService::start(provider)) {
        return false;
    }

    if (wasBootstrapDone == FALSE) {
        gCataloguePersonalitiesRegistered = false;
    }

    bootArgs = PE_boot_args();
    if (bootArgs != nullptr) {
        legacyArgs = bootArgs->CommandLine;
    }

    gAdtBootArgsScratch[0] = '\0';
    chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen != nullptr) {
        CopyAdtBootArgs(chosen->getProperty(BOOTARGS_ADT_PROP));
        chosen->release();
    }

    /* Merge boot-args before publishing nubs/personalities so stage switches are live. */
    (VOID)piano_bootstrap_run(legacyArgs, gAdtBootArgsScratch, &gBootLog,
                              (UINT32)sizeof(gBootLog));

    if (!nubsPublished_) {
        PublishBoardNubs(this);
        nubsPublished_ = true;
    }

    piano_xnu_register_catalogue_personalities();
    piano_bootstrap_run_late();
    (VOID)registerService();
    return true;
}
