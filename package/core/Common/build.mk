# package/core/Common/build.mk — L0 libCommon.a.
#
# Contents: boot-arg keys, MMIO abstraction, 19.2 MHz time helpers, DebugUtil/DebugTrace,
# DebugConsole + command registry, L0..L6 init table, read-only FAT32 reader, firmware
# descriptor contract, bootlog ring/checkpoint primitives.
# hwmonitor/ is a reserved slot: it is intentionally NOT in this list until task 3 decides
# whether to adopt it (see ARCHITECTURE.md section 1).
PROBE_TYPES := cxx,c
IQUOTES     := . debug fs mmio init time bootlog
INCS        := .

SRCS := \
	debug/DebugUtil.cpp debug/DebugTrace.cpp debug/DebugConsole.cpp \
	debug/PianoCmdRegistry.cpp \
	mmio/PianoMmio.cpp time/PianoTime.cpp init/PianoInitTable.cpp \
	fs/PianoFatFs.c bootlog/BootLog.cpp

EXPORTS := piano_fat_mount piano_init_register piano_cmd_register \
           piano_console_handle_command pianoMmioMapOnce pianoTimeNowTicks \
           boot_log_init boot_log_checkpoint
include $(BUILD_MODULE)
