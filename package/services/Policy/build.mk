# SPDX-License-Identifier: BSD-2-Clause-Patent
# package/services/Policy/build.mk — L4 Policy + dual-boot BootMailbox + observe service (libPolicy.a).
#
# Freestanding C++20 service core + SPMI0 v7 QcomBusArbiter adapter (zero IOKit, zero
# heap, zero static constructors) + XNU IOService wrapper (xnu/PolicyXnu.cpp).
# Zero cross-layer or cross-module includes: communicates with L3 drivers strictly via
# L2.5 Contracts, IORegistry properties, and IOService::callPlatformFunction names.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
STAGE       := kernel
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := PolicyService.cpp PolicyHwAdapter.cpp
KERNEL_SRCS := xnu/PolicyXnu.cpp
EXPORTS     := policy_init policy_reset policy_bind_ops \
               policy_stage policy_evaluate policy_handle_power_key \
               policy_sleep_cancel policy_perf_input \
               policy_get_snapshot \
               mailbox_stage mailbox_configure mailbox_read_pending \
               mailbox_request_next mailbox_clear_pending \
               mailbox_handle_power_off mailbox_get_state \
               observe_read
include $(BUILD_MODULE)
