# package/soc/Qcom/build.mk — Layer 1 SM8750 ("Sun v2" / "Pakala") SoC base, libQcom.a.
#
# 16 IP families: rpmh spmi clk pinctrl geni ipc scm smmu tsens adc scmi ufs usb
#                pcie dpu gpr.
# Depends only on core/Common (types.h); zero IOKit/XNU, zero Board/driver includes,
# zero heap allocation, zero static constructors.
DEPS        := Common
PROBE_TYPES := cxx,c
INCS        := . arbiter rpmh spmi clk pinctrl geni ipc scm smmu tsens adc scmi ufs usb pcie dpu gpr core/Common

# Verified core SoC primitives + shared bus arbiter / IRQ demux (compiled in lean kernel builds).
QCOM_CORE_SRCS := \
	arbiter/QcomBusArbiter.cpp arbiter/IrqDemux.cpp \
	rpmh/QcomRpmh.cpp \
	spmi/QcomSpmiV7.cpp \
	clk/QcomClk.cpp \
	pinctrl/QcomTlmm.cpp pinctrl/QcomBitI2c.c \
	geni/QcomGeniSe.c geni/QcomGeniI2c.c geni/QcomGeniSpi.c geni/QcomGeniUart.c \
	ipc/QcomSmem.c ipc/QcomSmp2p.c ipc/QcomGlink.c ipc/QcomQmp.c ipc/QcomIpcc.c \
	scm/QcomScm.cpp scm/QcomPas.cpp scm/QcomMdt.c \
	smmu/IoSmmuPgtable.cpp smmu/QcomAppsSmmu.cpp \
	tsens/QcomTsens.cpp \
	adc/QcomAdc5Gen3.cpp \
	scmi/QcomScmiPerf.cpp \
	ufs/QcomUfsHc.cpp

# TBD-LIGHTUP bring-up skeletons (built by host piano.mk/tests; opt-in via --with-bringup-soc).
BRINGUP_SRCS := \
	usb/QcomUsbHw.cpp \
	pcie/QcomPcieRc.cpp \
	dpu/QcomDpuScanout.cpp \
	gpr/QcomGpr.c gpr/QcomLpass.c

SRCS := $(QCOM_CORE_SRCS) $(BRINGUP_SRCS)

EXPORTS := \
	qcomRpmhCmdDbParse qcomRpmhLevelIndex qcomRpmhRscProbe qcomRpmhLayout \
	qcomRpmhPoolInit qcomRpmhPoolAcquire qcomRpmhPoolRelease qcomRpmhPoolPoison \
	qcomRpmhPoolPoisonedMask qcomRpmhSendActive qcomRpmhVoteArc \
	qcomArbiterLockInit qcomArbiterTryLock qcomArbiterLockAcquire qcomArbiterLockRelease \
	qcomBusArbiterGlobal qcomBusArbiterReset qcomArbiterSpmiReadStable \
	qcomArbiterRpmhSend qcomArbiterGccVoteSet qcomArbiterUfsBankAllowed \
	qcomArbiterMmVoteSet qcomArbiterMmVoteClear qcomArbiterMmVoteResolved \
	qcomArbiterWcnAcquire qcomArbiterWcnRelease \
	pianoIrqLineInit pianoIrqLineAttach pianoIrqLineFire \
	pianoIrqTlmmInit pianoIrqTlmmRegister pianoIrqTlmmUnregister pianoIrqTlmmDispatch \
	qcomSpmiProbe qcomSpmiFindPpid qcomSpmiRead qcomSpmiRead8 qcomSpmiWrite qcomSpmiWrite8 \
	qcomSpmiReadStable \
	qcomClkGccVoteSet qcomClkBranchRunning qcomClkEnableBranch qcomClkGdscSet \
	qcomSunClockFind qcomSunClockEnable \
	qcomTlmmInit qcomTlmmReserve qcomTlmmIsReserved qcomTlmmSetCfg qcomTlmmGetCfg \
	qcomTlmmSetOutput qcomTlmmGetInput qcomTlmmIrqConfig qcomTlmmIrqStatus qcomTlmmIrqClear \
	qcomTlmmClaimGpio \
	qcomBitI2cInit qcomBitI2cBindTlmm qcomBitI2cSetPreHook qcomBitI2cRecover \
	qcomBitI2cWrite qcomBitI2cRead qcomBitI2cWriteRead \
	qcom_geni_se_get_proto qcom_geni_se_io_init qcom_geni_se_select_fifo \
	qcom_geni_se_config_packing qcom_geni_i2c_init qcom_geni_i2c_write_reg \
	qcom_geni_i2c_read_reg qcom_geni_i2c_write_bytes qcom_geni_i2c_read_bytes \
	qcom_geni_spi_read_info qcom_geni_spi_init qcom_geni_spi_setup qcom_geni_spi_set_clock \
	qcom_geni_spi_transfer qcom_geni_uart_configure qcom_geni_uart_putc qcom_geni_uart_getc \
	qcom_geni_uart_flush \
	qcom_smem_partition qcom_smem_find qcom_smem_alloc qcom_smem_hw_lock qcom_smem_hw_unlock \
	qcom_smp2p_init_out qcom_smp2p_add_entry qcom_smp2p_update qcom_smp2p_check_in \
	qcom_smp2p_find_in qcom_smp2p_in_bits qcom_smp2p_service qcom_smp2p_raise qcom_smp2p_clear \
	qcom_glink_init qcom_glink_desc_fifos qcom_glink_channel qcom_glink_poll qcom_glink_send \
	qcom_glink_set_rx qcom_glink_stats qcom_glink_rx_avail qcom_glink_tx_avail \
	qcom_qmp_probe qcom_qmp_init qcom_qmp_step qcom_qmp_send qcom_qmp_abandon \
	qcom_qmp_send_blocking qcomIpccInit qcomIpccEnable qcomIpccDisable qcomIpccSend \
	qcomIpccReceive qcomIpccClear qcomIpccDrain \
	qcomScmSetOps qcomScmCall qcomScmPasInitImage qcomScmPasMemSetup qcomScmPasAuthAndReset \
	qcomScmPasShutdown qcomScmPasIsSupported qcom_mdt_parse qcom_mdt_parse_buffer \
	qcom_mdt_check_carveout qcom_mdt_piece_count qcom_mdt_piece_layout qcom_mdt_aligned_span \
	qcom_mdt_metadata_size qcom_mdt_metadata qcom_mdt_metadata_buffer qcomPasLoad qcomPasShutdown \
	IoSmmuPgtableInit IoSmmuMap IoSmmuUnmap IoSmmuTranslate IoSmmuPgtableDestroy \
	qcomAppsSmmuInit qcomAppsSmmuCbOffset qcomAppsSmmuAttachDomain qcomAppsSmmuTakeStream \
	qcomAppsSmmuReleaseStream qcomAppsSmmuTlbInvalidate \
	qcomTsensDecode qcomTsensPlausible qcomTsensReadSensor qcomTsensTrackerInit \
	qcomTsensTrackerUpdate qcomTsensControllerInfo \
	qcomAdc5ValidateSdam qcomAdc5EncodeCommand qcomAdc5ResistanceToMilliC \
	qcomAdc5DecodeThermistor qcomAdc5DecodeVoltage \
	qcomScmiChannelInit qcomScmiCall qcomScmiPerfDescribeLevels qcomScmiPerfLevelSet \
	qcomScmiPerfLevelGet qcomScmiClkSetRate qcomScmiClkGetRate qcomScmiQcomCall \
	qcomUfsProbe qcomUfsEnable qcomUfsDisable qcomUfsSetListBase qcomUfsRingDoorbell \
	qcomUfsAckInterrupts qcomUfsUicCommand qcomUfsDmeGet qcomUfsDmeSet qcomUfsLinkStartup \
	qcomUfsHibern8Exit \
	qcomUsbDwc3Probe qcomUsbDwc3Init qcomUsbM31Init qcomUsbQmpComboInit qcomUsbPhyClockInit \
	qcomPcieProbe qcomPciePhyInit qcomPcieWaitLink qcomPcieIatuProgram qcomPcieBdfSidBypass \
	qcomPcieBdfSidHash qcomPciePmeTurnOff \
	qcomDpuProbeSnapshot qcomDpuFlipDualVig qcomDpuReadFrameCount qcomDpuReadCtlFlush \
	qcomDpuReadVig0Addr \
	qcomGprEncode qcomGprDecode qcomGprBasicResult qcomGprSpfInit qcomGprSpfNext \
	qcomGprSpfReceive qcomGprSpfTimeout qcomSwrmReset qcomSwrmEnable

include $(BUILD_MODULE)
