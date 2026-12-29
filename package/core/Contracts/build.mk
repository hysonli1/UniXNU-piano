# package/core/Contracts/build.mk — L2.5 libContracts.a (pure cross-driver contracts).
DEPS        := Common
PROBE_TYPES := cxx,c
INCS        := . core/Common
IQUOTES     := .

SRCS    := PianoContracts.c
EXPORTS := piano_contracts_abi_version
include $(BUILD_MODULE)
