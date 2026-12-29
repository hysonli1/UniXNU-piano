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
EXPORTS := piano_buttons_init \
           piano_buttons_reset \
           piano_buttons_bind_ops \
           piano_buttons_stage \
           piano_buttons_idle_ms \
           piano_buttons_survey_valid \
           piano_buttons_get_survey \
           piano_buttons_poll \
           piano_buttons_key_mask \
           piano_buttons_next_poll_ms \
           piano_buttons_hid_descriptor \
           piano_buttons_latest_hid_report
include $(BUILD_MODULE)
