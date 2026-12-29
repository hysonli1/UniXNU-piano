# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/drivers/Thermal/build.mk — L3 SM8750 piano thermal driver (libThermal.a).
#
# Portable C++20 controller + C ABI. No other driver/service dependency; TSENS/SPMI/ADC5/
# SCMI/Arbiter primitives come from L1 Qcom, board ADC channels from L2 Board/PowerMap.h,
# and stage/param switches, telemetry, and cross-driver keys from L2.5 Contracts.
#
# SRCS:        portable controller + host-compilable TSENS/ADC5-Gen3/SCMI adapter (zero IOKit).
# KERNEL_SRCS: XNU IOService wrapper (xnu/ThermalXnu.cpp), compiled only by the kernel
#              builder against real IOKit; host tests compile it against scripts/piano/mock_xnu.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := ThermalDriver.cpp ThermalHwAdapter.cpp
KERNEL_SRCS := xnu/ThermalXnu.cpp
EXPORTS := piano_thermal_init piano_thermal_reset piano_thermal_bind_ops \
           piano_thermal_stage piano_thermal_poll piano_thermal_pressure \
           piano_thermal_profile piano_thermal_set_profile \
           piano_thermal_gpu_ceiling_khz piano_thermal_poll_period_ms \
           piano_thermal_snapshot
include $(BUILD_MODULE)
