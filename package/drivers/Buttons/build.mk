# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/drivers/Buttons/build.mk — L3 physical buttons driver (libButtons.a).
#
# Strictly read-only SPMI0 observer driver for Xiaomi Pad 8 Pro (piano, SM8750):
#   - Power (KPDPWR, bit 7 active high) and Vol- (RESIN, bit 6 active high): PMK8550 PON 0x013
#   - Vol+ (GPIO6, bit 0 active low): PM8550 GPIO6 0x18D
#
# SRCS:        portable C++20 controller/C ABI + SPMI v7 / QcomBusArbiter adapter (zero IOKit).
# KERNEL_SRCS: XNU IOService wrapper (xnu/ButtonsXnu.cpp), compiled against real IOKit in the
#              kernel build and against scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := ButtonsDriver.cpp ButtonsHwAdapter.cpp
KERNEL_SRCS := xnu/ButtonsXnu.cpp
EXPORTS := buttons_init \
           buttons_reset \
           buttons_bind_ops \
           buttons_stage \
           buttons_idle_ms \
           buttons_survey_valid \
           buttons_get_survey \
           buttons_poll \
           buttons_key_mask \
           buttons_next_poll_ms \
           buttons_hid_descriptor \
           buttons_latest_hid_report
include $(BUILD_MODULE)
