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
EXPORTS     := piano_hidsensors_descriptor piano_hidsensors_init \
               piano_hidsensors_reset piano_hidsensors_stage \
               piano_hidsensors_descriptors piano_hidsensors_survey \
               piano_hidsensors_refresh piano_hidsensors_read \
               piano_hidsensors_last_reading piano_hidsensors_active_mask \
               piano_hidsensors_set_max_age_us piano_hidsensors_max_age_us
include $(BUILD_MODULE)
