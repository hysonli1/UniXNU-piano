# package/core/Contracts/build.mk — L2.5 libContracts.a (pure cross-driver contracts).
DEPS        := Common
PROBE_TYPES := cxx,c
INCS        := . core/Common
IQUOTES     := .

SRCS    := Contracts.c
EXPORTS := piano_contracts_abi_version pianoBootArgsStoreInit pianoBootArgsLookupU64 \
           pianoFeatureGetStage pianoFeatureGetParam \
           pianoTelemetryReset pianoTelemetryInitIdentity pianoTelemetryPublishThermal \
           pianoTelemetryPublishGpuFreq pianoTelemetryPublishDarkIdle \
           pianoTelemetryPublishPower pianoTelemetryReadSnapshot \
           pianoTelemetryFormatObserveKv
include $(BUILD_MODULE)
