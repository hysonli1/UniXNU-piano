# package/core/Common/build.mk — L0 libCommon.a.
#
# Contents: boot-arg keys, MMIO abstraction, 19.2 MHz time helpers, DebugUtil/DebugTrace,
# DebugConsole + command registry, L0..L6 init table, read-only FAT32 reader, SHA-256 +
# firmware descriptor contract, bootlog ring/checkpoint primitives, and Plan C+ hwmonitor/
# (lock-free SeqLock telemetry + cross-boot PrevLog SHPREV01; NO framebuffer OSD HUD).
PROBE_TYPES := cxx,c
IQUOTES     := . debug fs mmio init time bootlog hwmonitor
INCS        := .

DEBUG_SHELL_SRCS := \
	debug/DebugTrace.cpp debug/DebugConsole.cpp debug/PianoCmdRegistry.cpp
SRCS := \
	debug/DebugUtil.cpp $(DEBUG_SHELL_SRCS) \
	mmio/PianoMmio.cpp time/PianoTime.cpp init/PianoInitTable.cpp \
	fs/PianoFatFs.c fs/PianoSha256.c bootlog/BootLog.cpp \
	hwmonitor/HwMonitor.cpp hwmonitor/PrevLog.cpp

EXPORTS := piano_fat_mount piano_sha256_buffer piano_init_register piano_cmd_register \
           piano_console_handle_command pianoMmioMapOnce pianoTimeNowTicks \
           boot_log_init boot_log_checkpoint \
           hw_mon_init hw_mon_publish hw_mon_read \
           piano_prev_log_pack piano_prev_log_validate
include $(BUILD_MODULE)
