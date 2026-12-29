/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IODeviceMemory.h — host-test-only mock device memory descriptor.
 *
 * Real XNU code includes <IOKit/IODeviceMemory.h> directly for IODeviceMemory; the mock
 * defines the class in <IOKit/IOMemoryDescriptor.h>, so this header simply forwards to it.
 * This is NOT Apple code and must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IODEVICEMEMORY_H
#define PIANO_MOCK_IOKIT_IODEVICEMEMORY_H

#include <IOKit/IOMemoryDescriptor.h>

#endif /* PIANO_MOCK_IOKIT_IODEVICEMEMORY_H */
