# package/core/OsProfile/build.mk — L0.5 libOsProfile.a (identity + PAC compat + ABI offsets).
#
# The active profile is selected from board.toml [board].os_profile by scripts/piano/piano.mk.
# Exactly one profiles/<profile>/OsProfileImpl.cpp is compiled; referencing a missing profile
# is a build-time error, never a silent fallback.
PROBE_TYPES := cxx,c
DEPS        := Common
IQUOTES     := .

_OS_PROFILE_SRC := profiles/$(OS_PROFILE)/OsProfileImpl.cpp
ifeq ($(wildcard $(DEVICE)/package/core/OsProfile/$(_OS_PROFILE_SRC)),)
$(error OsProfile: missing $(_OS_PROFILE_SRC) for OS_PROFILE='$(OS_PROFILE)')
endif

SRCS    := $(_OS_PROFILE_SRC) PianoMacGlue.c
EXPORTS := piano_os_identity piano_os_identity_matches piano_os_profile_id \
           piano_os_build piano_os_hw_model \
           native_owner_root_accepted native_owner_root_mount_device native_exit_trace
include $(BUILD_MODULE)
