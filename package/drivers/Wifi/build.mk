# package/drivers/Wifi/build.mk — L3 clean-room WCN7860 Wi-Fi driver (libWifi.a).
#
# Xiaomi Pad 8 Pro (SM8750, OS4.0.5.0): WCN7860 17cb:110e on PCIe0.
#   - Stage 0 (DRV_STAGE_INERT):  zero ops, zero MMIO maps, zero register accesses.
#   - Stage 1 (DRV_STAGE_SURVEY): read-only loads only (GCC/PARF/PHY/DBI gated, TLMM,
#                                 SMMU, PMIC rails through the SPMI observer channel,
#                                 cmd-db lookup).
#   - Stage 2 (DRV_STAGE_INIT):   six PMU RPMh rail votes (ldof1/ldog3 never written),
#                                 PERST#/CLKREQ#/WLAN_EN sequence, GCC GDSCs/RCGs/votes,
#                                 TCSR refclk, BCRs, PARF, QMP v7 PHY via L1 QcomPcieRc,
#                                 LTSSM L0, BDF-to-SID, iATU windows, BAR0, endpoint
#                                 17cb:110e, apps-SMMU stream 0x1401 bypass.
#   - Stage 3 (DRV_STAGE_ACTIVE): MHI/BHI/BHIe boot of the runtime SHA-256-verified
#                                 image/peach/amss20.bin plus the QMI/CE/WMI passive scan
#                                 and association state machine (WifiLinkModel).
#
# SRCS:        freestanding C++20 (zero IOKit, zero heap, zero static ctors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/WifiXnu.cpp), compiled against real IOKit or
#              scripts/piano/mock_xnu in host tests.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := WifiLinkModel.cpp WifiDriver.cpp
KERNEL_SRCS := xnu/WifiXnu.cpp
EXPORTS := wifi_init wifi_reset wifi_bind_ops wifi_stage wifi_poll wifi_teardown \
           wifi_get_survey wifi_get_status wifi_get_link wifi_get_rail wifi_read_gpio \
           wifi_link_scan wifi_link_associate wifi_link_disconnect wifi_link_feed
include $(BUILD_MODULE)
