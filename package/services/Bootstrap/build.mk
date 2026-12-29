# package/services/Bootstrap/build.mk — L4 bootstrap orchestration (libBootstrap.a).
#
# Freestanding C++20 core + XNU IOKit adapter.  Zero L3 driver includes: L3 drivers are
# matched by the string-only BootstrapDtPersonality table in BootstrapService.cpp.
DEPS        := Common Contracts OsProfile Qcom Board
INCS        := . core/Common core/Contracts core/OsProfile core/Board soc/Qcom
IQUOTES     := .
PROBE_TYPES := cxx,c
STAGE       := kernel

SRCS        := BootstrapService.cpp
KERNEL_SRCS := xnu/BootstrapXnu.cpp

EXPORTS     := bootstrap_personalities bootstrap_board_nubs \
               bootstrap_run bootstrap_run_late \
               bootstrap_reset bootstrap_is_done bootstrap_is_late_done

include $(BUILD_MODULE)
