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

EXPORTS     := piano_nulleth_init piano_nulleth_reset piano_nulleth_stop \
               piano_nulleth_stand_down piano_nulleth_stage \
               piano_nulleth_is_active piano_nulleth_is_link_up \
               piano_nulleth_is_stood_down piano_nulleth_drop_tx \
               piano_nulleth_tx_drops piano_nulleth_link_status \
               piano_nulleth_link_speed piano_nulleth_features \
               piano_nulleth_mac piano_nulleth_get_mac

include $(BUILD_MODULE)
