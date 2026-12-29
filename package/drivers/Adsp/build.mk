# package/drivers/Adsp/build.mk — L3 clean-room ADSP driver (libAdsp.a).
#
# Xiaomi Pad 8 Pro (SM8750, OS4.0.5.0):
#   - Stage 0 (DRV_STAGE_INERT):  zero MMIO maps, zero reads/writes.
#   - Stage 1 (DRV_STAGE_SURVEY): read-only survey of SMEM (0,2)/global, SMP2P, AOSS QMP,
#                                 APPS RSC DRV2 ID, bounded crash reason (item 423).
#   - Stage 2 (DRV_STAGE_INIT):   20-step bring-up (piano-adsp-stop=N), PAS 36 + PAS 1
#                                 with unmappedBeforeAuth check, HANDOVER proxy drop,
#                                 GLINK (6 slots), QRTR v1 + ServLoc + 8-slot broker.
#   - Stage 3 (DRV_STAGE_ACTIVE): PMIC GLINK AltMode (0x800C), UCSI (0x800B + 0x800A
#                                 compat), Charger PD ServReg (0x42/74), fail-closed
#                                 fatal latch, sleep enter/exit.
#
# SRCS:        pure freestanding C++20 (zero IOKit, zero heap, zero static ctors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/AdspXnu.cpp), compiled against real IOKit or
#              scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := AdspQrtr.cpp AdspPmicGlink.cpp AdspDriver.cpp
KERNEL_SRCS := xnu/AdspXnu.cpp
EXPORTS := adsp_init adsp_reset adsp_bind_ops \
           adsp_bind_mmio_windows adsp_stage \
           adsp_bringup_step adsp_stage_name \
           adsp_survey adsp_poll adsp_get_health \
           adsp_get_usbc_snapshot adsp_get_last_port_event \
           adsp_register_port_callback adsp_port_done \
           adsp_register_channel adsp_channel_send \
           adsp_qrtr_open adsp_qrtr_server \
           adsp_qrtr_send adsp_qrtr_close \
           adsp_sleep_enter adsp_sleep_exit \
           adsp_quiet_set adsp_get_pas_results
include $(BUILD_MODULE)
