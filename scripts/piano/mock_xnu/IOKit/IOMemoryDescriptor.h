/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOMemoryDescriptor.h — host-test-only mock memory descriptors and mappings.
 *
 * IODeviceMemory is backed by a plain host buffer pointer: map() hands out an IOMemoryMap
 * whose getVirtualAddress() is that pointer, so tests can read and write "device" memory
 * directly.  This is NOT Apple code and must never be shipped in a kernel or device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOMEMORYDESCRIPTOR_H
#define PIANO_MOCK_IOKIT_IOMEMORYDESCRIPTOR_H

#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>

class IOMemoryMap : public OSObject {
public:
    IOMemoryMap() = default;
    ~IOMemoryMap() override = default;

    static IOMemoryMap *withBuffer(void *bytes, IOByteCount length, IOPhysicalAddress physical = 0)
    {
        IOMemoryMap *result = new IOMemoryMap();
        result->bytes_ = bytes;
        result->length_ = length;
        result->physical_ = physical;
        return result;
    }

    IOVirtualAddress getVirtualAddress() const
    {
        return reinterpret_cast<IOVirtualAddress>(bytes_);
    }
    IOPhysicalAddress getPhysicalAddress() const { return physical_; }
    IOByteCount getLength() const { return length_; }
    void *getBytes() const { return bytes_; }

    PIANO_MOCK_CLASS_NAME(IOMemoryMap, OSObject)

private:
    void *bytes_ = nullptr;
    IOByteCount length_ = 0;
    IOPhysicalAddress physical_ = 0;
};

class IOMemoryDescriptor : public OSObject {
public:
    IOMemoryDescriptor() = default;
    ~IOMemoryDescriptor() override = default;

    virtual IOByteCount getLength() const { return length_; }
    virtual IOPhysicalAddress getPhysicalAddress() const { return physical_; }
    virtual void *getBytes() const { return bytes_; }
    IOMemoryMap *map(IOOptionBits options = 0);

    PIANO_MOCK_CLASS_NAME(IOMemoryDescriptor, OSObject)

protected:
    void *bytes_ = nullptr;
    IOByteCount length_ = 0;
    IOPhysicalAddress physical_ = 0;
};

inline IOMemoryMap *IOMemoryDescriptor::map(IOOptionBits options)
{
    (void)options;
    return IOMemoryMap::withBuffer(bytes_, length_, physical_);
}

class IODeviceMemory : public IOMemoryDescriptor {
public:
    IODeviceMemory() = default;
    ~IODeviceMemory() override = default;

    static IODeviceMemory *withBuffer(void *bytes, IOByteCount length, IOPhysicalAddress physical = 0)
    {
        IODeviceMemory *result = new IODeviceMemory();
        result->bytes_ = bytes;
        result->length_ = length;
        result->physical_ = physical;
        return result;
    }

    /* Host-test convenience: identity-map a fake physical range (virtual address == start). */
    static IODeviceMemory *withRange(IOPhysicalAddress physical, IOByteCount length)
    {
        return withBuffer(reinterpret_cast<void *>(static_cast<uintptr_t>(physical)), length, physical);
    }

    PIANO_MOCK_CLASS_NAME(IODeviceMemory, IOMemoryDescriptor)
};

#endif /* PIANO_MOCK_IOKIT_IOMEMORYDESCRIPTOR_H */
