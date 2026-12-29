# Layer 2 piano board truth tables, boot init manifest, and console command manifest.
# Produces {tree}/out/piano/libBoard.a (registered through scripts/piano/piano.mk).
DEPS := Common Qcom
INCS := . core/Common
PROBE_TYPES := c,cxx

SRCS := PianoBoardInit.cpp PianoBoardCmds.cpp

EXPORTS := piano_board_init_register_all \
           piano_board_init_run_early \
           piano_board_init_run_bsd \
           piano_board_init_run_peripherals \
           piano_board_init_run_post_peripherals \
           piano_board_init_run_late_gpu \
           piano_board_init_run_all \
           piano_board_cmds_register_all \
           piano_board_handle_command

include $(BUILD_MODULE)
