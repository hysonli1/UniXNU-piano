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

EXPORTS     := apple_smc_init apple_smc_reset apple_smc_stage apple_smc_collision_refused \
               apple_smc_set_allow_type0 apple_smc_allow_type0 \
               apple_smc_set_hpm_enabled apple_smc_hpm_enabled \
               apple_smc_client_allowed apple_smc_set_charge_limit_sink \
               apple_smc_get_state apple_smc_set_battery_state \
               apple_smc_charge_limit apple_smc_call

include $(BUILD_MODULE)
