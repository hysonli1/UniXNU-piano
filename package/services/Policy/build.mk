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
EXPORTS     := piano_policy_init piano_policy_reset piano_policy_bind_ops \
               piano_policy_stage piano_policy_evaluate piano_policy_handle_power_key \
               piano_policy_sleep_cancel piano_policy_perf_input \
               piano_policy_get_snapshot \
               piano_mailbox_stage piano_mailbox_configure piano_mailbox_read_pending \
               piano_mailbox_request_next piano_mailbox_clear_pending \
               piano_mailbox_handle_power_off piano_mailbox_get_state \
               piano_observe_read
include $(BUILD_MODULE)
