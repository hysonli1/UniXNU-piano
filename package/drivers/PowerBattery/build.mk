# package/drivers/PowerBattery/build.mk — L3 Phase 1 direct-hardware PowerBattery driver (libPowerBattery.a).
#
# Dual BQ27Z561 fuel gauges (0x55 on SE5 GPIO 52/53 and SE11 GPIO 12/13 via QcomBitI2c + QcomTlmm),
# strictly read-only SC8541 monitor (0x6A on SE5, pump disabled in Phase 1, GPIO 68 INT, thermal
# guard <15C/>=45C, charge limit 50..100%), and read-only SPMI0 survey (PMK8550 RTC/SDAM2/PON +
# PMIH010x SID 7) serialized via QcomBusArbiter ('PWRB'). Zero ADSP dependency.
#
# SRCS:        portable controller + host-compilable QcomBitI2c/QcomTlmm/QcomSpmiV7 adapter (zero IOKit).
# KERNEL_SRCS: XNU IOService wrapper (xnu/PowerBatteryXnu.cpp), compiled against real IOKit or
#              scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := PowerBatteryDriver.cpp PowerBatteryHwAdapter.cpp
KERNEL_SRCS := xnu/PowerBatteryXnu.cpp
EXPORTS := power_battery_init power_battery_reset power_battery_bind_ops \
           power_battery_stage power_battery_poll power_battery_get_battery \
           power_battery_get_safety power_battery_get_spmi_survey \
           power_battery_get_gpio_survey power_battery_get_telemetry \
           power_battery_set_charge_limit power_battery_get_charge_limit
include $(BUILD_MODULE)
