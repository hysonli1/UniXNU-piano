# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/drivers/Keyboard/build.mk — L3 Nanosic WN8030 keyboard cover driver (libKeyboard.a).
#
# Portable C++20 controller + C ABI (KeyboardDriver.cpp) and host-compilable QcomBitI2c /
# QcomTlmm / QcomRpmh / QcomBusArbiter hardware adapter (KeyboardHwAdapter.cpp).
# Zero IOKit, zero heap, zero static constructors in SRCS.
#
# KERNEL_SRCS: XNU IOService wrapper (xnu/KeyboardXnu.cpp), compiled only by the kernel
#              builder against real IOKit; host tests compile it against scripts/piano/mock_xnu.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := KeyboardDriver.cpp KeyboardHwAdapter.cpp
KERNEL_SRCS := xnu/KeyboardXnu.cpp
EXPORTS := keyboard_init \
           keyboard_reset \
           keyboard_bind_ops \
           keyboard_stage \
           keyboard_attached \
           keyboard_hall_state \
           keyboard_is_suppressed \
           keyboard_is_sleeping \
           keyboard_backlight_level \
           keyboard_backlight_active \
           keyboard_caps_led \
           keyboard_set_backlight \
           keyboard_set_caps_led \
           keyboard_set_sleep \
           keyboard_handle_frame \
           keyboard_poll_once \
           keyboard_shutdown \
           keyboard_latest_keyboard_report \
           keyboard_latest_consumer_report \
           keyboard_latest_pointer_report \
           keyboard_stats
include $(BUILD_MODULE)
