/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOService.h — host-test-only mock IOKit registry/service base.
 *
 * Implements just enough of IORegistryEntry/IOService for kernel-path driver code to
 * compile and for host tests to drive lifecycle, provider, child, device-memory and
 * platform-function interactions.  All state is plain in-memory data; nothing here
 * touches hardware.  This is NOT Apple code and must never be shipped in a kernel.
 *
 * Host-test helpers (not part of the XNU ABI):
 *   mockSetProvider(IOService *provider)          non-owning provider pointer
 *   mockAddDeviceMemory(memory[, index])           retains memory; service releases on free()
 *   mockAddChild(IOService *child)                 non-owning registry child link
 *   mockRegistered()                               whether registerService() was called
 *   mockMapCount() / mockResetMapCount()           maps handed out by mapDeviceMemoryWithIndex()
 */
#ifndef PIANO_MOCK_IOKIT_IOSERVICE_H
#define PIANO_MOCK_IOKIT_IOSERVICE_H

#include <cstring>

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <libkern/c++/OSObject.h>

class IOService;

class IORegistryPlane {
public:
    constexpr explicit IORegistryPlane(const char *name) : name_(name) {}
    const char *getPlaneName() const { return name_; }

private:
    const char *name_;
};

inline IORegistryPlane gPianoMockIODTPlane("IODeviceTree");
inline IORegistryPlane gPianoMockIOServicePlane("IOService");
inline IORegistryPlane *gIODTPlane = &gPianoMockIODTPlane;
inline IORegistryPlane *gIOServicePlane = &gPianoMockIOServicePlane;

class IORegistryEntry : public OSObject {
public:
    static constexpr unsigned int kMockMaxChildren = 16;
    static constexpr unsigned int kMockMaxPaths = 16;
    static constexpr unsigned int kMockMaxPathLength = 128;

    IORegistryEntry() = default;
    ~IORegistryEntry() override = default;

    using OSObject::init;

    virtual bool init(OSDictionary *dictionary = nullptr)
    {
        if (dictionary != nullptr) {
            dictionary->retain();
        }
        if (properties_ != nullptr) {
            properties_->release();
        }
        properties_ = dictionary;
        return true;
    }

    void free() override
    {
        if (properties_ != nullptr) {
            properties_->release();
            properties_ = nullptr;
        }
        parentEntry_ = nullptr;
    }

    virtual bool attach(IORegistryEntry *to, const IORegistryPlane *plane, const char *key = nullptr)
    {
        (void)plane;
        (void)key;
        parentEntry_ = to;
        return true;
    }

    virtual void detach(const char *key = nullptr)
    {
        (void)key;
        parentEntry_ = nullptr;
    }

    virtual IORegistryEntry *getParentEntry(const IORegistryPlane *plane = nullptr) const
    {
        (void)plane;
        return parentEntry_;
    }

    virtual const char *getName(const IORegistryPlane *plane = nullptr) const
    {
        (void)plane;
        return name_ != nullptr ? name_ : getClassName();
    }

    virtual bool setName(const char *name, const IORegistryPlane *plane = nullptr)
    {
        (void)plane;
        name_ = name;
        return true;
    }

    virtual OSObject *getProperty(const char *aKey) const
    {
        return properties_ != nullptr ? properties_->getObject(aKey) : nullptr;
    }

    virtual bool setProperty(const char *aKey, OSObject *anObject)
    {
        if (properties_ == nullptr) {
            properties_ = OSDictionary::withCapacity(4);
        }
        return properties_ != nullptr && properties_->setObject(aKey, anObject);
    }

    virtual bool setProperty(const char *aKey, const char *aString)
    {
        OSString *value;
        bool ok;

        if (aString == nullptr) {
            return false;
        }
        value = OSString::withCString(aString);
        if (value == nullptr) {
            return false;
        }
        ok = setProperty(aKey, value);
        value->release();
        return ok;
    }

    /* ---- host-test path lookup (XNU-compatible +1 retain semantics) ----
     *
     * The path table is non-owning and shared across translation units via inline
     * static storage.  fromPath() retains the returned entry once (exactly like XNU),
     * so the caller must release() it.  Because OSObject starts with retainCount 1,
     * retain()+release() around a stack or heap entry never deletes the caller's object.
     * A nullptr plane on either side matches any plane.
     */
    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *plane = nullptr)
    {
        if (path == nullptr) {
            return nullptr;
        }
        for (unsigned int i = 0; i < mockPathCount_; i++) {
            if (mockPathEntries_[i] == nullptr) {
                continue;
            }
            if (std::strcmp(mockPathNames_[i], path) != 0) {
                continue;
            }
            if (plane != nullptr && mockPathPlanes_[i] != nullptr && mockPathPlanes_[i] != plane) {
                continue;
            }
            mockPathEntries_[i]->retain();
            return mockPathEntries_[i];
        }
        return nullptr;
    }

    /* Register a non-owning entry for path (the path string is copied).  Re-registering
     * a path replaces the entry/plane.  Entries beyond kMockMaxPaths are ignored. */
    static void mockSetPathEntry(const char *path, IORegistryEntry *entry,
                                 const IORegistryPlane *plane = nullptr)
    {
        unsigned int index;

        if (path == nullptr || entry == nullptr) {
            return;
        }
        for (unsigned int i = 0; i < mockPathCount_; i++) {
            if (std::strcmp(mockPathNames_[i], path) == 0) {
                mockPathEntries_[i] = entry;
                mockPathPlanes_[i] = plane;
                return;
            }
        }
        if (mockPathCount_ >= kMockMaxPaths) {
            return;
        }
        index = mockPathCount_;
        mockStorePath(mockPathNames_[index], path);
        mockPathEntries_[index] = entry;
        mockPathPlanes_[index] = plane;
        mockPathCount_++;
    }

    static void mockClearPaths()
    {
        for (unsigned int i = 0; i < mockPathCount_; i++) {
            mockPathNames_[i][0] = '\0';
            mockPathEntries_[i] = nullptr;
            mockPathPlanes_[i] = nullptr;
        }
        mockPathCount_ = 0;
    }

    PIANO_MOCK_CLASS_NAME(IORegistryEntry, OSObject)

protected:
    const char *name_ = nullptr;
    OSDictionary *properties_ = nullptr;
    IORegistryEntry *parentEntry_ = nullptr;

    static void mockStorePath(char *destination, const char *path)
    {
        size_t length = std::strlen(path);

        if (length >= kMockMaxPathLength) {
            length = kMockMaxPathLength - 1u;
        }
        std::memcpy(destination, path, length);
        destination[length] = '\0';
    }

    static inline char mockPathNames_[kMockMaxPaths][kMockMaxPathLength] = {};
    static inline IORegistryEntry *mockPathEntries_[kMockMaxPaths] = {};
    static inline const IORegistryPlane *mockPathPlanes_[kMockMaxPaths] = {};
    static inline unsigned int mockPathCount_ = 0;
};

class IOService : public IORegistryEntry {
public:
    static constexpr unsigned int kMockMaxDeviceMemory = 16;

    IOService() = default;
    ~IOService() override = default;

    using IORegistryEntry::attach;
    using IORegistryEntry::detach;

    bool init(OSDictionary *dictionary = nullptr) override
    {
        return IORegistryEntry::init(dictionary);
    }

    void free() override
    {
        for (unsigned int i = 0; i < kMockMaxDeviceMemory; i++) {
            if (deviceMemory_[i] != nullptr) {
                deviceMemory_[i]->release();
                deviceMemory_[i] = nullptr;
            }
        }
        deviceMemoryCount_ = 0;
        childCount_ = 0;
        provider_ = nullptr;
        IORegistryEntry::free();
    }

    virtual bool attach(IOService *provider)
    {
        if (provider == nullptr) {
            return false;
        }
        provider_ = provider;
        provider->mockAddChild(this);
        return true;
    }

    virtual void detach(IOService *provider)
    {
        if (provider != nullptr) {
            provider->mockRemoveChild(this);
        }
        if (provider_ == provider || provider == nullptr) {
            provider_ = nullptr;
        }
    }

    virtual IOService *probe(IOService *provider, SInt32 *score)
    {
        (void)provider;
        if (score != nullptr) {
            *score = 0;
        }
        return this;
    }

    virtual bool start(IOService *provider)
    {
        if (provider != nullptr) {
            provider_ = provider;
        }
        return true;
    }

    virtual void stop(IOService *provider)
    {
        (void)provider;
    }

    virtual bool registerService(IOOptionBits options = 0)
    {
        (void)options;
        registered_ = true;
        return true;
    }

    virtual void unregisterService()
    {
        registered_ = false;
    }

    virtual IOService *getProvider() const { return provider_; }

    virtual IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                          void *param1, void *param2, void *param3, void *param4)
    {
        if (functionName == nullptr) {
            return kIOReturnBadArgument;
        }
        return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction,
                                    param1, param2, param3, param4);
    }

    virtual IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                          void *param1, void *param2, void *param3, void *param4)
    {
        (void)functionName;
        (void)waitForFunction;
        (void)param1;
        (void)param2;
        (void)param3;
        (void)param4;
        return kIOReturnUnsupported;
    }

    virtual IODeviceMemory *getDeviceMemoryWithIndex(unsigned int index)
    {
        if (index >= kMockMaxDeviceMemory || index >= deviceMemoryCount_) {
            return nullptr;
        }
        return deviceMemory_[index];
    }

    virtual IOMemoryMap *mapDeviceMemoryWithIndex(unsigned int index, IOOptionBits options = 0)
    {
        IODeviceMemory *memory = getDeviceMemoryWithIndex(index);
        IOMemoryMap *mapping;

        if (memory == nullptr) {
            return nullptr;
        }
        mapping = memory->map(options);
        if (mapping != nullptr) {
            mapCount_++;
        }
        return mapping;
    }

    /* ---- host-test helpers (not part of the XNU IOService ABI) ---- */

    void mockSetProvider(IOService *provider) { provider_ = provider; }

    void mockAddDeviceMemory(IODeviceMemory *memory)
    {
        mockSetDeviceMemoryAt(deviceMemoryCount_, memory);
    }

    void mockAddDeviceMemory(unsigned int index, IODeviceMemory *memory)
    {
        mockSetDeviceMemoryAt(index, memory);
    }

    void mockAddDeviceMemory(IODeviceMemory *memory, unsigned int index)
    {
        mockSetDeviceMemoryAt(index, memory);
    }

    void mockAddChild(IOService *child)
    {
        if (child == nullptr) {
            return;
        }
        if (child->provider_ == nullptr) {
            child->provider_ = this;
        }
        for (unsigned int i = 0; i < childCount_; i++) {
            if (children_[i] == child) {
                return;
            }
        }
        if (childCount_ < kMockMaxChildren) {
            children_[childCount_++] = child;
        }
    }

    void mockRemoveChild(IOService *child)
    {
        for (unsigned int i = 0; i < childCount_; i++) {
            if (children_[i] == child) {
                for (unsigned int j = i + 1u; j < childCount_; j++) {
                    children_[j - 1u] = children_[j];
                }
                childCount_--;
                children_[childCount_] = nullptr;
                return;
            }
        }
    }

    bool mockRegistered() const { return registered_; }
    unsigned int mockMapCount() const { return mapCount_; }
    void mockResetMapCount() { mapCount_ = 0; }
    unsigned int mockChildCount() const { return childCount_; }

    PIANO_MOCK_CLASS_NAME(IOService, IORegistryEntry)

protected:
    void mockSetDeviceMemoryAt(unsigned int index, IODeviceMemory *memory)
    {
        if (index >= kMockMaxDeviceMemory) {
            return;
        }
        if (deviceMemory_[index] == memory) {
            return;
        }
        if (deviceMemory_[index] != nullptr) {
            deviceMemory_[index]->release();
        }
        if (memory != nullptr) {
            memory->retain();
        }
        deviceMemory_[index] = memory;
        if (index + 1u > deviceMemoryCount_) {
            deviceMemoryCount_ = index + 1u;
        }
    }

    IOService *provider_ = nullptr;
    IOService *children_[kMockMaxChildren] = {};
    unsigned int childCount_ = 0;
    IODeviceMemory *deviceMemory_[kMockMaxDeviceMemory] = {};
    unsigned int deviceMemoryCount_ = 0;
    unsigned int mapCount_ = 0;
    bool registered_ = false;
};

#endif /* PIANO_MOCK_IOKIT_IOSERVICE_H */
