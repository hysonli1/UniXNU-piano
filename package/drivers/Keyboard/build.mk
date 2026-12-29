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
EXPORTS := piano_keyboard_init \
           piano_keyboard_reset \
           piano_keyboard_bind_ops \
           piano_keyboard_stage \
           piano_keyboard_attached \
           piano_keyboard_hall_state \
           piano_keyboard_is_suppressed \
           piano_keyboard_is_sleeping \
           piano_keyboard_backlight_level \
           piano_keyboard_backlight_active \
           piano_keyboard_caps_led \
           piano_keyboard_set_backlight \
           piano_keyboard_set_caps_led \
           piano_keyboard_set_sleep \
           piano_keyboard_handle_frame \
           piano_keyboard_poll_once \
           piano_keyboard_shutdown \
           piano_keyboard_latest_keyboard_report \
           piano_keyboard_latest_consumer_report \
           piano_keyboard_latest_pointer_report \
           piano_keyboard_stats
include $(BUILD_MODULE)
