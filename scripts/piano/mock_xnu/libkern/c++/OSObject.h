/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* libkern/c++/OSObject.h — host-test-only mock of the XNU libkern object base.
 *
 * RTTI-free by design: class identity is a virtual name test so the mock works cleanly
 * under -fno-rtti -fno-exceptions.  This is NOT Apple code: it is a small stand-in used
 * only by the host test runner and must never be shipped in a kernel or device payload.
 */
#ifndef PIANO_MOCK_LIBKERN_OSOBJECT_H
#define PIANO_MOCK_LIBKERN_OSOBJECT_H

#include <cstddef>
#include <cstring>

#include <IOKit/IOLib.h>

class OSMetaClass;

class OSMetaClassBase {
public:
    OSMetaClassBase() = default;
    virtual ~OSMetaClassBase() = default;

    virtual const char *getClassName() const { return "OSMetaClassBase"; }

    virtual bool mockIsA(const char *className) const
    {
        return className != nullptr && std::strcmp(className, "OSMetaClassBase") == 0;
    }

    bool metaCast(const char *className) const { return mockIsA(className); }
    bool metaCast(const OSMetaClass *metaClass) const;
};

class OSMetaClass {
public:
    explicit OSMetaClass(const char *name) : name_(name) {}
    const char *getClassName() const { return name_; }

private:
    const char *name_;
};

inline bool OSMetaClassBase::metaCast(const OSMetaClass *metaClass) const
{
    return metaClass != nullptr && mockIsA(metaClass->getClassName());
}

class OSObject : public OSMetaClassBase {
public:
    OSObject() = default;
    ~OSObject() override = default;

    virtual bool init() { return true; }
    virtual void free() {}

    virtual void retain() const { ++retainCount_; }
    virtual void release() const
    {
        if (retainCount_ > 0 && --retainCount_ == 0) {
            OSObject *self = const_cast<OSObject *>(this);
            self->free();
            delete self;
        }
    }
    virtual int getRetainCount() const { return retainCount_; }

    const char *getClassName() const override { return "OSObject"; }
    bool mockIsA(const char *className) const override
    {
        return (className != nullptr && std::strcmp(className, "OSObject") == 0) ||
               OSMetaClassBase::mockIsA(className);
    }

private:
    mutable int retainCount_ = 1;
};

/* Class-name helpers for classes declared in this mock's own headers. */
#define PIANO_MOCK_CLASS_NAME(cls, super)                                      \
    const char *getClassName() const override { return #cls; }                 \
    bool mockIsA(const char *className) const override                         \
    {                                                                          \
        return (className != nullptr && std::strcmp(className, #cls) == 0) ||  \
               super::mockIsA(className);                                      \
    }

/* Default constructor/destructor declarations for a driver class.  The matching
 * OSDefineMetaClassAndStructors() supplies the RTTI-free class-name overrides. */
#define OSDeclareDefaultStructors(cls)                                         \
public:                                                                        \
    cls() = default;                                                           \
    virtual ~cls() = default;                                                  \
    const char *getClassName() const override;                                 \
    bool mockIsA(const char *className) const override;

#define OSDeclareAbstractStructors(cls) OSDeclareDefaultStructors(cls)

#define OSDefineMetaClassAndStructors(cls, super)                              \
    const char *cls::getClassName() const { return #cls; }                     \
    bool cls::mockIsA(const char *className) const                             \
    {                                                                          \
        return (className != nullptr && std::strcmp(className, #cls) == 0) ||  \
               super::mockIsA(className);                                      \
    }

#define OSDefineMetaClassAndAbstractStructors(cls, super) \
    OSDefineMetaClassAndStructors(cls, super)

namespace piano_mock {

template <typename T, typename U>
inline T *dynamicCast(U *instance, const char *className)
{
    return (instance != nullptr && instance->metaCast(className))
               ? const_cast<T *>(static_cast<const T *>(instance))
               : nullptr;
}

template <typename T>
inline T *dynamicCast(std::nullptr_t, const char *className)
{
    (void)className;
    return nullptr;
}

} /* namespace piano_mock */

#define OSDynamicCast(type, inst) ::piano_mock::dynamicCast<type>((inst), #type)

#endif /* PIANO_MOCK_LIBKERN_OSOBJECT_H */
