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
EXPORTS := backlight_init backlight_reset backlight_bind_ops \
           backlight_stage backlight_set_percent backlight_set_code \
           backlight_set_power backlight_get_code backlight_is_lit \
           backlight_panel_variant
include $(BUILD_MODULE)
