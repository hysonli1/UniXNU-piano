# package/drivers/Backlight/build.mk — L3 dual-KTZ8866 backlight driver (libBacklight.a).
#
# Portable C++20 controller + C ABI. No other driver/service dependency; the board wiring
# comes from Board/PianoBusMap.h + Board/PianoPinMap.h and the stage/param switches from
# Contracts (BootArgsContract.h / PianoFeatureSwitches.def).
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .

SRCS    := BacklightDriver.cpp
EXPORTS := piano_backlight_init piano_backlight_reset piano_backlight_bind_ops \
           piano_backlight_stage piano_backlight_set_percent piano_backlight_set_code \
           piano_backlight_set_power piano_backlight_get_code piano_backlight_is_lit \
           piano_backlight_panel_variant
include $(BUILD_MODULE)
