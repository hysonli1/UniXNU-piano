# package/services/Bootstrap/build.mk — L4 bootstrap orchestration (libBootstrap.a).
#
# Freestanding C++20 core + XNU IOKit adapter.  Zero L3 driver includes: L3 drivers are
# matched by the string-only PianoDtPersonality table in BootstrapService.cpp.
DEPS        := Common Contracts OsProfile Qcom Board
INCS        := . core/Common core/Contracts core/OsProfile core/Board soc/Qcom
IQUOTES     := .
PROBE_TYPES := cxx,c
STAGE       := kernel

SRCS        := BootstrapService.cpp
KERNEL_SRCS := xnu/BootstrapXnu.cpp

EXPORTS     := piano_bootstrap_personalities piano_bootstrap_board_nubs \
               piano_bootstrap_run piano_bootstrap_run_late \
               piano_bootstrap_reset piano_bootstrap_is_done piano_bootstrap_is_late_done

include $(BUILD_MODULE)
