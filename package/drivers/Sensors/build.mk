# package/drivers/Sensors/build.mk — L3 ADSP SSC sensor hub client (libSensors.a).
#
# Xiaomi Pad 8 Pro (SM8750, "xiaomi,piano-sensors" BoardNub, 1 window [0] APPS_SMMU):
#   - Stage 0 (DRV_STAGE_INERT):  zero maps/MMIO, zero requests.
#   - Stage 1 (DRV_STAGE_SURVEY): <4 GiB arena check via adspDspRangeInSlice(),
#                                 read-only Apps SMMU survey/plan for 0x1003/0x1043.
#   - Stage 2 (DRV_STAGE_INIT):   FastRPC apps_std read-only pack listener,
#                                 SMMU bypass planning (no SMMU writes).
#   - Stage 3 (DRV_STAGE_ACTIVE): QMI Service 400 (0x190) SUID/attr/stream lifecycle,
#                                 ALS curve, orientation/rotation, sleep/strike teardown.
#
# SRCS:        freestanding C++20 (zero IOKit, zero heap, zero float, zero static ctors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/SensorsXnu.cpp), compiled against real IOKit or
#              scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := SensorsWire.cpp SensorsPolicy.cpp SensorsDriver.cpp
KERNEL_SRCS := xnu/SensorsXnu.cpp
EXPORTS := sensors_init sensors_reset sensors_bind_ops sensors_configure_guard \
           sensors_stage sensors_bringup_step sensors_stage_name \
           sensors_survey sensors_get_survey sensors_set_health \
           sensors_set_conditions sensors_set_sleep sensors_poll \
           sensors_get_state sensors_rate_hz sensors_sns_receive \
           sensors_rpc_dispatch
include $(BUILD_MODULE)
