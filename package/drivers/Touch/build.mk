# package/drivers/Touch/build.mk — L3 libTouch.a (NT36532E touch driver, Stage 2 Batch 1).
DEPS        := Common Contracts Qcom Board
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
PROBE_TYPES := cxx,c

SRCS        := TouchDriver.cpp TouchHwAdapter.cpp
KERNEL_SRCS := xnu/TouchXnu.cpp
EXPORTS := touch_init \
           touch_reset \
           touch_bind_ops \
           touch_stage \
           touch_native_mode \
           touch_flip_mask \
           touch_panel_variant \
           touch_process_frame \
           touch_latest_hid_report

include $(BUILD_MODULE)
