#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Usb (L3 USB0 driver).
# Probes, freestanding production/archive gate (0 ctors, 15 exports, no weak_import),
# and ASan/UBSan binaries (portable driver core + xHCI/loan + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "UsbDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(USB_WIN_COUNT == 12u, "nub windows 0..11");
_Static_assert(USB_ORIENTATION_GPIO == 61u, "orientation GPIO");
_Static_assert(USB_SMMU_SID == 0x0040u, "DWC3 SID");
int usb_c11_probe(void) {
    UsbOps ops = { 0, 0, 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)FEATURE_SW_USB +
                 (size_t)FEATURE_PARAM_USB_MODE + (size_t)FEATURE_PARAM_USB_HANDOFF);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "UsbDriver.h"
#include "UsbDwc3Device.h"
#include "UsbXhciHost.h"
using namespace usb;
static_assert(kUsbConfigBytes == 141u, "composite 2-port CDC-ACM config");
static_assert(kUsbPortCount == 2u && kUsbStringCount == 6u, "two ports, fixed strings");
static_assert(kXhciArenaBytes == 0x4000u && kXhciCmdTrbs == 64u &&
              kXhciEventTrbs == 256u, "DMA arena layout");
static_assert(kXhciTrbNoopCmd == 23u && kXhciTrbCmdCompletion == 33u, "xHCI TRB types");
static_assert(USB_TCSR_USB2_CLKREF_OFF == 0x2008u &&
              USB_TCSR_USB3_CLKREF_OFF == 0x3008u,
              "page-aligned TCSR window offsets (TCSRCC base is +8)");
static_assert(USB_QMP_DP_PHY_OFF == 0x3C00u &&
              USB_QMP_MIN_BYTES == 0x4000u, "QMP DP PHY needs a 16 KiB window");
static_assert(kUsbBulkMpsHighSpeed == 512u && kUsbBulkMpsFullSpeed == 64u, "bulk MPS");
int usb_cxx_probe(void) {
    UsbLoanMachine loan;
    usbLoanReset(&loan, 2u, (BOOL)1);
    return (int)(kUsbConfigBytes + (size_t)USB_TEARDOWN_GADGET_RECLAIM +
                 (usbLoanCanBeginHost(&loan, 0) ? 0u : 1u));
}
PROBE
HOST_TEST_BINS=(
    "usb_test:usb_test.cpp"
    "usb_xnu_test:usb_xnu_test.cpp:kernel"
)
piano_run_host_tests
