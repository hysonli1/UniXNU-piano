# package/drivers/Usb/build.mk — L3 USB0 driver (libUsb.a): DWC3 + M31 eUSB2 + QMP combo +
# xHCI host, with the SM8750 TCSRCC page-aligned window handling and the Apps SMMU SID 0x40
# single-initializer guard.
#
# SRCS:        portable Stage 2 gadget core, Stage 3 xHCI host + loan state machine, and the
#              top-level controller C ABI (zero IOKit, zero heap, zero static constructors).
# KERNEL_SRCS: XNU IOService wrapper (xnu/UsbXnu.cpp) compiled against real IOKit or
#              scripts/piano/mock_xnu.
DEPS        := Common Contracts Qcom Board
PROBE_TYPES := cxx,c
INCS        := . core/Common core/Contracts core/Board soc/Qcom
IQUOTES     := .
SRCS        := UsbDwc3Device.cpp UsbXhciHost.cpp UsbDriver.cpp
KERNEL_SRCS := xnu/UsbXnu.cpp
EXPORTS := usb_init usb_reset usb_bind_ops \
           usb_stage usb_poll \
           usb_get_survey usb_get_status usb_get_device \
           usb_get_host usb_get_loan usb_read_gpio \
           usb_adsp_snapshot usb_adsp_port_event \
           usb_handoff_acquire usb_handoff_release
include $(BUILD_MODULE)
