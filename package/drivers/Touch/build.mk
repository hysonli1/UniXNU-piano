# package/drivers/Touch/build.mk — L3 libTouch.a (NT36532E touch driver, Stage 2 Batch 1).
DEPS        := Common Contracts Qcom Board
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
PROBE_TYPES := cxx,c

SRCS        := TouchDriver.cpp TouchHwAdapter.cpp
KERNEL_SRCS := xnu/TouchXnu.cpp
EXPORTS := piano_touch_init \
           piano_touch_reset \
           piano_touch_bind_ops \
           piano_touch_stage \
           piano_touch_native_mode \
           piano_touch_flip_mask \
           piano_touch_panel_variant \
           piano_touch_process_frame \
           piano_touch_latest_hid_report

include $(BUILD_MODULE)
