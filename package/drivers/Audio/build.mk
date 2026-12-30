# package/drivers/Audio/build.mk — L3 clean-room audio driver (libAudio.a).
#
# Verified OS4.0.5.0 path: qcom,wcd-disabled = 1 (no WCD939x speaker path); the only
# speakers are four FourSemi FS19xx smart amplifiers on Hub SE0 (0x00980000, GPIO
# 64/65, addresses 0x34..0x37) fed by the LPAIF secondary TDM (TDM1, GPIO 121..124).
# AudioReach GPR rides the ADSP "adsp_apps" channel as a strictly read-only client.
#
# SRCS:        portable C++20 (zero IOKit, zero heap, zero float, zero static ctors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/AudioXnu.cpp), compiled against the real
#              Kernel.framework or scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := AudioAmps.cpp AudioReach.cpp AudioDriver.cpp
KERNEL_SRCS := xnu/AudioXnu.cpp
EXPORTS := audioAmpBusInit audioAmpBusInitBitI2c \
           audioPresetCrc16 audioPresetCheck audioPresetFind \
           audioAmpsInit audioAmpPosition audioAmpAddress \
           audioAmpReadReg audioAmpWriteReg audioAmpReadDevId \
           audioAmpsVerifyDevId audioAmpSafeRegisterValue \
           audioAmpsProbe audioAmpsLoadPreset audioAmpsStart \
           audioAmpsMute audioAmpsGain audioAmpsReadStatus \
           audioAmpsFailSafe audioAmpsHoldReset \
           audioAmpErrorName audioPresetErrorName \
           audioReachBuildPacket audioReachBuildBasicResult \
           audioReachBuildGraphCommand audioReachBuildPrmClock \
           audioReachBuildMemMap \
           audioReachSpfInit audioReachSpfNext audioReachSpfReceive \
           audioReachSpfTimeout \
           audioReachSeqInit audioReachSeqNext audioReachSeqReceive \
           audioReachSeqTimeout audioReachSeqAbort audioReachSeqStop \
           audioReachSeqErrorName \
           audioReachRotationQuarterTurns audioReachChannelForSlot \
           audioReachSlotForChannel audioReachChannelRemap \
           audioReachDspRangeValid audioReachTdmPlanInit \
           audioReachTdmPlanSetBuffer audioReachGainClamp \
           audioReachCeilingClamp audioReachLimiterInit \
           audioReachLimiterSample16 audioReachLimiterProcess16 \
           audio_bind_ops audio_init audio_reset audio_stage \
           audio_survey audio_get_status audio_poll audio_fail_safe \
           audio_driver_prm_confirm audio_driver_va_read32 \
           audio_driver_lpi_read32 audio_driver_ledger
include $(BUILD_MODULE)
