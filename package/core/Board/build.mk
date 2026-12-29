# Layer 2 piano board truth tables, boot init manifest, and console command manifest.
# Produces {tree}/out/piano/libBoard.a (registered through scripts/piano/piano.mk).
DEPS := Common Contracts Qcom
INCS := . core/Common core/Contracts
PROBE_TYPES := c,cxx

DEBUG_SHELL_SRCS := BoardCmds.cpp
SRCS := BoardInit.cpp $(DEBUG_SHELL_SRCS)

EXPORTS := piano_board_hwmon_init \
           piano_board_init_register_all \
           piano_board_init_run_early \
           piano_board_init_run_storage \
           piano_board_init_run_late \
           piano_board_init_run_all \
           piano_board_cmds_register_all \
           piano_board_handle_command

include $(BUILD_MODULE)
