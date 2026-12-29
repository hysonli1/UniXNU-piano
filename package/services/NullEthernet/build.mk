# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/services/NullEthernet/build.mk — L4 null Ethernet service (libNullEthernet.a).
#
# Freestanding C++20 core + XNU IOKit adapter.  Depends only on L0..L2.5
# (Common, Contracts, Board); never on an L3 driver or a sibling L4 service.
DEPS        := Common Contracts Board
INCS        := . core/Common core/Contracts core/Board
IQUOTES     := .
PROBE_TYPES := cxx,c

SRCS        := NullEthernetService.cpp
KERNEL_SRCS := xnu/NullEthernetXnu.cpp

EXPORTS     := nulleth_init nulleth_reset nulleth_stop \
               nulleth_stand_down nulleth_stage \
               nulleth_is_active nulleth_is_link_up \
               nulleth_is_stood_down nulleth_drop_tx \
               nulleth_tx_drops nulleth_link_status \
               nulleth_link_speed nulleth_features \
               nulleth_mac nulleth_get_mac

include $(BUILD_MODULE)
