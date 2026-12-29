# package/services/AppleSmc/build.mk — L4 AppleSMC bridge service (libAppleSmc.a).
#
# Portable freestanding C++20 core (AppleSmcService.cpp + AppleSmcProtocol.h) + XNU
# IOService adapter (xnu/AppleSmcXnu.cpp).  ZERO L3/L4 includes: charge-limit writes go
# to PowerBattery only through callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, ...).
DEPS        := Common Contracts Board
INCS        := . core/Common core/Contracts core/Board
IQUOTES     := .
PROBE_TYPES := cxx,c

SRCS        := AppleSmcService.cpp
KERNEL_SRCS := xnu/AppleSmcXnu.cpp

EXPORTS     := piano_smc_init piano_smc_reset piano_smc_stage piano_smc_collision_refused \
               piano_smc_set_allow_type0 piano_smc_allow_type0 \
               piano_smc_set_hpm_enabled piano_smc_hpm_enabled \
               piano_smc_client_allowed piano_smc_set_charge_limit_sink \
               piano_smc_get_state piano_smc_set_battery_state \
               piano_smc_charge_limit piano_smc_call

include $(BUILD_MODULE)
