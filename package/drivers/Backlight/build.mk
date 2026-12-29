# package/drivers/Backlight/build.mk — L3 dual-KTZ8866 backlight driver (libBacklight.a).
#
# Portable C++20 controller + C ABI. No other driver/service dependency; the board wiring
# comes from Board/BusMap.h + Board/PinMap.h and the stage/param switches from Contracts
# (BootArgsContract.h / FeatureSwitches.def).
#
# SRCS:        portable controller + host-compilable GENI/TLMM hardware adapter (zero IOKit).
# KERNEL_SRCS: XNU IOService wrapper (xnu/BacklightXnu.cpp), compiled only by the kernel
#              builder against real IOKit; host tests compile it against scripts/piano/mock_xnu.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := BacklightDriver.cpp BacklightHwAdapter.cpp
KERNEL_SRCS := xnu/BacklightXnu.cpp
EXPORTS := piano_backlight_init piano_backlight_reset piano_backlight_bind_ops \
           piano_backlight_stage piano_backlight_set_percent piano_backlight_set_code \
           piano_backlight_set_power piano_backlight_get_code piano_backlight_is_lit \
           piano_backlight_panel_variant
include $(BUILD_MODULE)
