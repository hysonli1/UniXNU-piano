# package/core/Common/build.mk — L0 libCommon.a.
#
# Contents: 19.2 MHz architectural timer helpers, DebugUtil + DebugConsole command
# registry, L0..L6 init table, read-only FAT32/FAT16 reader, SHA-256 + firmware loader
# contract, and bootlog ring/checkpoint/PrevLog primitives. Telemetry is a fixed-struct
# SeqLock slot in package/core/Contracts (PowerTelemetryContract.h); no framebuffer OSD HUD.
PROBE_TYPES := cxx,c
IQUOTES     := . debug fs init time bootlog
INCS        := .

DEBUG_SHELL_SRCS := \
	debug/DebugConsole.cpp debug/CmdRegistry.cpp
SRCS := \
	debug/DebugUtil.cpp $(DEBUG_SHELL_SRCS) \
	time/ArchTimer.cpp init/InitTable.cpp \
	fs/FatFs.c fs/Sha256.c bootlog/BootLog.cpp bootlog/PrevLog.cpp

EXPORTS := fatfs_mount sha256_buffer init_table_register cmd_reg_register \
           debug_console_handle_command archTimerNowTicks \
           boot_log_init boot_log_checkpoint \
           prev_log_pack prev_log_validate
include $(BUILD_MODULE)
