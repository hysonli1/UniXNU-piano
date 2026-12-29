/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* libkern/c++/OSContainers.h — host-test-only mock of the XNU container classes.
 *
 * OSSymbol, OSString, OSData, OSNumber, OSBoolean, OSDictionary and OSArray with the
 * subset of the XNU API that driver code and host tests use.  Containers retain their
 * entries and release them on removal/destruction, matching IOKit ownership rules.
 * This is NOT Apple code and must never be shipped in a kernel or device payload.
 */
#ifndef PIANO_MOCK_LIBKERN_OSCONTAINERS_H
#define PIANO_MOCK_LIBKERN_OSCONTAINERS_H

#include <cstddef>
#include <cstring>

#include <libkern/c++/OSObject.h>

class OSCollection : public OSObject {
public:
    OSCollection() = default;
    ~OSCollection() override = default;

    virtual unsigned int getCount() const = 0;
    virtual unsigned int getCapacity() const = 0;

    const char *getClassName() const override { return "OSCollection"; }
    bool mockIsA(const char *className) const override
    {
        return (className != nullptr && std::strcmp(className, "OSCollection") == 0) ||
               OSObject::mockIsA(className);
    }
};

class OSString : public OSObject {
public:
    OSString() = default;
    ~OSString() override { delete[] cString_; }

    static OSString *withCString(const char *cString)
    {
        if (cString == nullptr) {
            return nullptr;
        }
        OSString *result = new OSString();
        result->setCString(cString, (unsigned int)std::strlen(cString));
        return result;
    }

    static OSString *withCStringNoCopy(const char *cString, unsigned int length, bool copy = true)
    {
        (void)copy;
        if (cString == nullptr) {
            return nullptr;
        }
        OSString *result = new OSString();
        result->setCString(cString, length);
        return result;
    }

    static OSString *withString(const OSString *aString)
    {
        if (aString == nullptr) {
            return nullptr;
        }
        return withCStringNoCopy(aString->getCStringNoCopy(), aString->getLength());
    }

    const char *getCStringNoCopy() const { return cString_ != nullptr ? cString_ : ""; }
    char *getCStringNoCopy() { return cString_ != nullptr ? cString_ : const_cast<char *>(""); }

    unsigned int getLength() const { return length_; }

    bool isEqualTo(const char *aCString) const
    {
        return aCString != nullptr && std::strcmp(getCStringNoCopy(), aCString) == 0;
    }

    bool isEqualTo(const OSString *aString) const
    {
        return aString != nullptr &&
               std::strcmp(getCStringNoCopy(), aString->getCStringNoCopy()) == 0;
    }

    PIANO_MOCK_CLASS_NAME(OSString, OSObject)

private:
    void setCString(const char *cString, unsigned int length)
    {
        delete[] cString_;
        cString_ = new char[(size_t)length + 1u];
        if (length > 0u) {
            std::memcpy(cString_, cString, length);
        }
        cString_[length] = '\0';
        length_ = length;
    }

    char *cString_ = nullptr;
    unsigned int length_ = 0;
};

class OSSymbol : public OSObject {
public:
    OSSymbol() = default;
    ~OSSymbol() override { delete[] cString_; }

    static OSSymbol *withCString(const char *cString)
    {
        if (cString == nullptr) {
            return nullptr;
        }
        OSSymbol *result = new OSSymbol();
        result->setCString(cString, (unsigned int)std::strlen(cString));
        return result;
    }

    static OSSymbol *withCStringNoCopy(const char *cString) { return withCString(cString); }

    const char *getCStringNoCopy() const { return cString_ != nullptr ? cString_ : ""; }
    unsigned int getLength() const { return length_; }

    bool isEqualTo(const char *aCString) const
    {
        return aCString != nullptr && std::strcmp(getCStringNoCopy(), aCString) == 0;
    }

    bool isEqualTo(const OSSymbol *aSymbol) const
    {
        return aSymbol != nullptr &&
               std::strcmp(getCStringNoCopy(), aSymbol->getCStringNoCopy()) == 0;
    }

    bool isEqualTo(const OSString *aString) const
    {
        return aString != nullptr &&
               std::strcmp(getCStringNoCopy(), aString->getCStringNoCopy()) == 0;
    }

    PIANO_MOCK_CLASS_NAME(OSSymbol, OSObject)

private:
    void setCString(const char *cString, unsigned int length)
    {
        delete[] cString_;
        cString_ = new char[(size_t)length + 1u];
        if (length > 0u) {
            std::memcpy(cString_, cString, length);
        }
        cString_[length] = '\0';
        length_ = length;
    }

    char *cString_ = nullptr;
    unsigned int length_ = 0;
};

class OSData : public OSObject {
public:
    OSData() = default;
    ~OSData() override { delete[] bytes_; }

    static OSData *withBytes(const void *bytes, unsigned int length)
    {
        OSData *result = new OSData();
        result->appendBytes(bytes, length);
        return result;
    }

    static OSData *withBytesNoCopy(void *bytes, unsigned int length, bool copy = true)
    {
        (void)copy;
        return withBytes(bytes, length);
    }

    static OSData *withCapacity(unsigned int capacity)
    {
        OSData *result = new OSData();
        result->ensureCapacity(capacity);
        return result;
    }

    const void *getBytesNoCopy() const { return bytes_; }
    void *getBytesNoCopy() { return bytes_; }
    unsigned int getLength() const { return length_; }

    bool appendBytes(const void *bytes, unsigned int length)
    {
        if (bytes == nullptr && length > 0u) {
            return false;
        }
        ensureCapacity(length_ + length);
        if (length > 0u) {
            std::memcpy(bytes_ + length_, bytes, length);
        }
        length_ += length;
        return true;
    }

    bool isEqualTo(const OSData *aData) const
    {
        return aData != nullptr && aData->length_ == length_ &&
               (length_ == 0u || std::memcmp(aData->bytes_, bytes_, length_) == 0);
    }

    bool isEqualTo(const void *someData, unsigned int length) const
    {
        return someData != nullptr && length == length_ &&
               (length == 0u || std::memcmp(someData, bytes_, length) == 0);
    }

    PIANO_MOCK_CLASS_NAME(OSData, OSObject)

private:
    void ensureCapacity(unsigned int capacity)
    {
        unsigned int newCapacity;
        unsigned char *newBytes;

        if (capacity <= capacity_) {
            return;
        }
        newCapacity = capacity_ == 0u ? 16u : capacity_;
        while (newCapacity < capacity) {
            newCapacity *= 2u;
        }
        newBytes = new unsigned char[newCapacity];
        if (length_ > 0u) {
            std::memcpy(newBytes, bytes_, length_);
        }
        delete[] bytes_;
        bytes_ = newBytes;
        capacity_ = newCapacity;
    }

    unsigned char *bytes_ = nullptr;
    unsigned int length_ = 0;
    unsigned int capacity_ = 0;
};

class OSNumber : public OSObject {
public:
    OSNumber() = default;
    ~OSNumber() override = default;

    static OSNumber *withNumber(unsigned long long value, unsigned int numberOfBits)
    {
        OSNumber *result = new OSNumber();
        result->value_ = value;
        result->bits_ = numberOfBits;
        return result;
    }

    static OSNumber *withNumber(unsigned long long value, unsigned int numberOfBits,
                                unsigned int endian)
    {
        (void)endian;
        return withNumber(value, numberOfBits);
    }

    unsigned int numberOfBits() const { return bits_; }
    unsigned long long unsigned64BitValue() const { return value_; }
    unsigned int unsigned32BitValue() const { return (unsigned int)value_; }
    unsigned int unsigned16BitValue() const { return (unsigned int)value_ & 0xffffu; }
    unsigned int unsigned8BitValue() const { return (unsigned int)value_ & 0xffu; }
    unsigned long unsignedLongValue() const { return (unsigned long)value_; }

    bool isEqualTo(const OSNumber *aNumber) const
    {
        return aNumber != nullptr && aNumber->value_ == value_;
    }

    PIANO_MOCK_CLASS_NAME(OSNumber, OSObject)

private:
    unsigned long long value_ = 0;
    unsigned int bits_ = 0;
};

class OSBoolean : public OSObject {
public:
    static OSBoolean *withBoolean(bool value) { return value ? trueValue() : falseValue(); }

    static OSBoolean *trueValue()
    {
        static OSBoolean value(true);
        return &value;
    }

    static OSBoolean *falseValue()
    {
        static OSBoolean value(false);
        return &value;
    }

    bool isTrue() const { return value_; }
    bool isFalse() const { return !value_; }
    bool getValue() const { return value_; }

    /* OSBoolean singletons are immortal, as in XNU. */
    void retain() const override {}
    void release() const override {}

    PIANO_MOCK_CLASS_NAME(OSBoolean, OSObject)

private:
    explicit OSBoolean(bool value) : value_(value) {}
    bool value_;
};

class OSDictionary : public OSCollection {
public:
    OSDictionary() = default;
    ~OSDictionary() override
    {
        flushCollection();
        delete[] keys_;
        delete[] values_;
    }

    static OSDictionary *withCapacity(unsigned int capacity)
    {
        OSDictionary *result = new OSDictionary();
        result->ensureCapacity(capacity);
        return result;
    }

    static OSDictionary *withDictionary(const OSDictionary *dictionary, unsigned int capacity = 0)
    {
        OSDictionary *result = new OSDictionary();
        if (dictionary != nullptr) {
            unsigned int needed = capacity > dictionary->count_ ? capacity : dictionary->count_;
            result->ensureCapacity(needed);
            for (unsigned int i = 0; i < dictionary->count_; i++) {
                result->setObject(dictionary->keys_[i], dictionary->values_[i]);
            }
        }
        return result;
    }

    unsigned int getCount() const override { return count_; }
    unsigned int getCapacity() const override { return capacity_; }

    bool setObject(const OSSymbol *aKey, const OSObject *anObject)
    {
        OSObject *value;
        OSSymbol *key;

        if (aKey == nullptr || anObject == nullptr) {
            return false;
        }
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i]->isEqualTo(aKey)) {
                OSObject *old = values_[i];
                value = const_cast<OSObject *>(anObject);
                value->retain();
                values_[i] = value;
                if (old != nullptr) {
                    old->release();
                }
                return true;
            }
        }
        if (!ensureCapacity(count_ + 1u)) {
            return false;
        }
        key = const_cast<OSSymbol *>(aKey);
        value = const_cast<OSObject *>(anObject);
        key->retain();
        value->retain();
        keys_[count_] = key;
        values_[count_] = value;
        count_++;
        return true;
    }

    bool setObject(const char *aKey, const OSObject *anObject)
    {
        OSSymbol *key;
        bool ok;

        if (aKey == nullptr) {
            return false;
        }
        key = OSSymbol::withCString(aKey);
        if (key == nullptr) {
            return false;
        }
        ok = setObject(key, anObject);
        key->release();
        return ok;
    }

    OSObject *getObject(const OSSymbol *aKey) const
    {
        if (aKey == nullptr) {
            return nullptr;
        }
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i]->isEqualTo(aKey)) {
                return values_[i];
            }
        }
        return nullptr;
    }

    OSObject *getObject(const char *aKey) const
    {
        if (aKey == nullptr) {
            return nullptr;
        }
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i]->isEqualTo(aKey)) {
                return values_[i];
            }
        }
        return nullptr;
    }

    bool removeObject(const OSSymbol *aKey)
    {
        if (aKey == nullptr) {
            return false;
        }
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i]->isEqualTo(aKey)) {
                keys_[i]->release();
                if (values_[i] != nullptr) {
                    values_[i]->release();
                }
                for (unsigned int j = i + 1u; j < count_; j++) {
                    keys_[j - 1u] = keys_[j];
                    values_[j - 1u] = values_[j];
                }
                count_--;
                keys_[count_] = nullptr;
                values_[count_] = nullptr;
                return true;
            }
        }
        return false;
    }

    bool removeObject(const char *aKey)
    {
        if (aKey == nullptr) {
            return false;
        }
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i]->isEqualTo(aKey)) {
                return removeObject(keys_[i]);
            }
        }
        return false;
    }

    void flushCollection()
    {
        for (unsigned int i = 0; i < count_; i++) {
            if (keys_[i] != nullptr) {
                keys_[i]->release();
            }
            if (values_[i] != nullptr) {
                values_[i]->release();
            }
            keys_[i] = nullptr;
            values_[i] = nullptr;
        }
        count_ = 0;
    }

    PIANO_MOCK_CLASS_NAME(OSDictionary, OSCollection)

private:
    bool ensureCapacity(unsigned int needed)
    {
        unsigned int newCapacity;
        const OSSymbol **newKeys;
        OSObject **newValues;

        if (needed <= capacity_) {
            return true;
        }
        newCapacity = capacity_ == 0u ? 4u : capacity_ * 2u;
        while (newCapacity < needed) {
            newCapacity *= 2u;
        }
        newKeys = new const OSSymbol *[newCapacity];
        newValues = new OSObject *[newCapacity];
        for (unsigned int i = 0; i < newCapacity; i++) {
            newKeys[i] = nullptr;
            newValues[i] = nullptr;
        }
        for (unsigned int i = 0; i < count_; i++) {
            newKeys[i] = keys_[i];
            newValues[i] = values_[i];
        }
        delete[] keys_;
        delete[] values_;
        keys_ = newKeys;
        values_ = newValues;
        capacity_ = newCapacity;
        return true;
    }

    const OSSymbol **keys_ = nullptr;
    OSObject **values_ = nullptr;
    unsigned int count_ = 0;
    unsigned int capacity_ = 0;
};

class OSArray : public OSCollection {
public:
    OSArray() = default;
    ~OSArray() override
    {
        flushCollection();
        delete[] objects_;
    }

    static OSArray *withCapacity(unsigned int capacity)
    {
        OSArray *result = new OSArray();
        result->ensureCapacity(capacity);
        return result;
    }

    static OSArray *withArray(const OSArray *array, unsigned int capacity = 0)
    {
        OSArray *result = new OSArray();
        if (array != nullptr) {
            unsigned int needed = capacity > array->count_ ? capacity : array->count_;
            result->ensureCapacity(needed);
            for (unsigned int i = 0; i < array->count_; i++) {
                result->setObject(i, array->objects_[i]);
            }
        }
        return result;
    }

    unsigned int getCount() const override { return count_; }
    unsigned int getCapacity() const override { return capacity_; }

    bool setObject(unsigned int index, const OSObject *anObject)
    {
        OSObject *value;

        if (anObject == nullptr) {
            return false;
        }
        if (!ensureCapacity(index + 1u)) {
            return false;
        }
        while (count_ <= index) {
            objects_[count_] = nullptr;
            count_++;
        }
        value = const_cast<OSObject *>(anObject);
        value->retain();
        if (objects_[index] != nullptr) {
            objects_[index]->release();
        }
        objects_[index] = value;
        return true;
    }

    OSObject *getObject(unsigned int index) const
    {
        return index < count_ ? objects_[index] : nullptr;
    }

    OSObject *getLastObject() const
    {
        return count_ > 0u ? objects_[count_ - 1u] : nullptr;
    }

    bool removeObject(unsigned int index)
    {
        if (index >= count_) {
            return false;
        }
        if (objects_[index] != nullptr) {
            objects_[index]->release();
        }
        for (unsigned int i = index + 1u; i < count_; i++) {
            objects_[i - 1u] = objects_[i];
        }
        count_--;
        objects_[count_] = nullptr;
        return true;
    }

    void flushCollection()
    {
        for (unsigned int i = 0; i < count_; i++) {
            if (objects_[i] != nullptr) {
                objects_[i]->release();
            }
            objects_[i] = nullptr;
        }
        count_ = 0;
    }

    PIANO_MOCK_CLASS_NAME(OSArray, OSCollection)

private:
    bool ensureCapacity(unsigned int needed)
    {
        unsigned int newCapacity;
        OSObject **newObjects;

        if (needed <= capacity_) {
            return true;
        }
        newCapacity = capacity_ == 0u ? 4u : capacity_ * 2u;
        while (newCapacity < needed) {
            newCapacity *= 2u;
        }
        newObjects = new OSObject *[newCapacity];
        for (unsigned int i = 0; i < newCapacity; i++) {
            newObjects[i] = nullptr;
        }
        for (unsigned int i = 0; i < count_; i++) {
            newObjects[i] = objects_[i];
        }
        delete[] objects_;
        objects_ = newObjects;
        capacity_ = newCapacity;
        return true;
    }

    OSObject **objects_ = nullptr;
    unsigned int count_ = 0;
    unsigned int capacity_ = 0;
};

#endif /* PIANO_MOCK_LIBKERN_OSCONTAINERS_H */
