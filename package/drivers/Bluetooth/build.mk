# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/drivers/Bluetooth/build.mk — L3 WCN7860 Bluetooth driver (libBluetooth.a).
#
# Stage ladder (boot arg "piano-bt"):
#   0 INERT  : zero ops/MMIO/maps.
#   1 SURVEY : strictly read-only (GCC, QUP wrapper, SE6 fw revision, TLMM, SMMU 0x423,
#              SPMI v7 + BT_EN PGPIO observer reads; never a UART FIFO window).
#   2 INIT   : rails, GCC vote/branches, BT_EN, UART pins, SE6 clock, 115200 loopback.
#   3 ACTIVE : HCI reset, QCA version, baud upgrade, rampatch/NVM from the injected
#              runtime reader, BD_ADDR plan, reset, local version.
#
# SRCS:        portable C++20 driver + protocol (zero IOKit, zero heap, zero ctors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/BtXnu.cpp) matching BoardNub 11 windows.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := BtProtocol.cpp BtDriver.cpp
KERNEL_SRCS := xnu/BtXnu.cpp
EXPORTS     := bt_init \
               bt_reset \
               bt_bind_ops \
               bt_stage \
               bt_get_survey \
               bt_get_status \
               bt_ready \
               bt_sleep \
               bt_wake \
               bt_spmi_write_allowed \
               bt_gpio_write_allowed
include $(BUILD_MODULE)
