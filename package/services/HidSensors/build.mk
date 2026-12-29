# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/services/HidSensors/build.mk — L4 HID sensor service (libHidSensors.a).
#
# Pure L2.5 consumer: the portable C++20 core reads only telemetryReadSnapshot() and the
# HidSensorContract.h inline helpers.  It never includes a driver/sibling service, never
# touches MMIO, and never allocates.  The XNU IOService wrapper is compiled against real
# IOKit by the kernel builder and against scripts/piano/mock_xnu by the host suite.
DEPS        := Common Contracts Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board
IQUOTES     := .
SRCS        := HidSensorsService.cpp
KERNEL_SRCS := xnu/HidSensorsXnu.cpp
EXPORTS     := hidsensors_descriptor hidsensors_init \
               hidsensors_reset hidsensors_stage \
               hidsensors_descriptors hidsensors_survey \
               hidsensors_refresh hidsensors_read \
               hidsensors_last_reading hidsensors_active_mask \
               hidsensors_set_max_age_us hidsensors_max_age_us
include $(BUILD_MODULE)
