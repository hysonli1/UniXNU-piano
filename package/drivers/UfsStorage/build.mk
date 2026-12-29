# package/drivers/UfsStorage/build.mk — L3 UFS storage driver (Android + macOS dual-boot), libUfsStorage.a.
#
# Depends only on L0..L2.5 (Common, Contracts, Qcom, Board); never on another driver/service.
# Zero heap, zero static constructors, freestanding C++20. Host tests live in tests/ and are
# compiled only by tests/run-host-tests.sh (no HOST_ONLY_SRCS / DEBUG_SHELL_SRCS / BRINGUP_SRCS).
DEPS        := Common Contracts Qcom Board
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
PROBE_TYPES := cxx,c
SRCS        := UfsStorageDriver.cpp UfsHwAdapter.cpp
KERNEL_SRCS := xnu/UfsStorageXnu.cpp
EXPORTS     := piano_ufs_storage_init board_ufs_storage_start piano_ufs_storage_reset \
               piano_ufs_storage_bind_ops \
               piano_ufs_storage_stage piano_ufs_storage_publish_mode \
               piano_ufs_storage_write_enabled piano_ufs_storage_check_write
include $(BUILD_MODULE)
