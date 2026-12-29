# package/core/Contracts/build.mk — L2.5 libContracts.a (pure cross-driver contracts).
DEPS        := Common
PROBE_TYPES := cxx,c
INCS        := . core/Common
IQUOTES     := .

SRCS    := Contracts.c
EXPORTS := contracts_abi_version bootArgsStoreInit bootArgsLookupU64 \
           featureGetStage featureGetParam \
           telemetryReset telemetryInitIdentity telemetryPublishThermal \
           telemetryPublishGpuFreq telemetryPublishDarkIdle \
           telemetryPublishPower telemetryReadSnapshot \
           telemetryFormatObserveKv
include $(BUILD_MODULE)
