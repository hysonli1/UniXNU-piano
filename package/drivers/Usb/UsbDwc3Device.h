/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbDwc3Device.h — portable DWC3 device-mode (gadget) protocol core.
 *
 * This is the hardware-independent half of Stage 2 (DRV_STAGE_INIT, "safe": device
 * mode only).  It owns:
 *   - the composite 2-port CDC-ACM descriptor builder (port 0 kernel console,
 *     port 1 shell/log pipe);
 *   - the EP0 control state machine: USB 2.0 chapter 9 requests plus the CDC-ACM
 *     class requests SET_LINE_CODING / GET_LINE_CODING / SET_CONTROL_LINE_STATE;
 *   - a DWC3 event-ring parser/consumer (device and endpoint events, with wrap);
 *   - the TX FIFO planner (GTXFIFOSIZn values from the RAM depth and endpoint need);
 *   - EP0 stall recovery and the wedged-core watchdog (resync -> soft reset -> wedged);
 *   - adaptive idle tiering (busy / open / configured / no_host).
 *
 * Pure C++20 over caller-supplied buffers: no MMIO, no heap, no IOKit, no static
 * constructors.  The driver binds the DWC3 window separately (UsbDriver.cpp); host tests
 * drive these routines directly.
 */
#pragma once
#ifndef USB_DWC3_DEVICE_H
#define USB_DWC3_DEVICE_H

#include "types.h"
#include "UsbHardware.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

namespace usb {

/* ---- identity ------------------------------------------------------------------------- */
/* pid.codes test VID/PID (1209:0001, private testing); fixed strings only (privacy rule). */
constexpr UINT16 kUsbVendorId = 0x1209u;
constexpr UINT16 kUsbProductId = 0x0001u;
constexpr UINT16 kUsbRelease = 0x0100u;
constexpr UINT32 kUsbMaxPacketEp0 = 64u;
constexpr UINT32 kUsbPortCount = 2u;
constexpr UINT32 kUsbStringCount = 6u;
constexpr UINT32 kUsbConfigBytes = 141u; /* 9 + 2 * 66 */

constexpr UINT8 kUsbStringConsole = 4u;
constexpr UINT8 kUsbStringPipe = 5u;

/* Logical endpoints of port p: notification IN (1+2p), bulk OUT (2+2p), bulk IN 0x80|(2+2p). */
constexpr UINT8 usbNotifyEndpoint(UINT32 port) { return (UINT8)(1u + 2u * port); }
constexpr UINT8 usbBulkOutEndpoint(UINT32 port) { return (UINT8)(2u + 2u * port); }
constexpr UINT8 usbBulkInEndpoint(UINT32 port) { return (UINT8)(0x80u | (2u + 2u * port)); }
constexpr UINT32 usbPhysEndpoint(UINT8 ep, BOOL in)
{
    return (UINT32)((ep & 0x0Fu) * 2u + (in ? 1u : 0u));
}
constexpr UINT32 kUsbBulkMpsHighSpeed = 512u;
constexpr UINT32 kUsbBulkMpsFullSpeed = 64u;
constexpr UINT32 kUsbNotifyMps = 16u;
constexpr UINT8 kUsbNotifyIntervalHighSpeed = 9u;  /* 2^(9-1) * 125 us = 32 ms */
constexpr UINT8 kUsbNotifyIntervalFullSpeed = 32u; /* 32 ms */

/* ---- descriptor builders -------------------------------------------------------------- */
UINT32 usbBuildDeviceDescriptor(UINT8 *out, UINT32 cap);
UINT32 usbBuildDeviceQualifier(UINT8 *out, UINT32 cap);
UINT32 usbBuildConfigDescriptor(UINT8 *out, UINT32 cap, UINT8 type, BOOL highSpeed);
UINT32 usbBuildStringDescriptor(UINT8 *out, UINT32 cap, UINT32 index);
UINT32 usbStringCount(void);

/* ---- setup packet / EP0 state machine -------------------------------------------------- */
typedef struct UsbSetupPacket {
    UINT8 bmRequestType;
    UINT8 bRequest;
    UINT16 wValue;
    UINT16 wIndex;
    UINT16 wLength;
} UsbSetupPacket;

typedef enum UsbEp0Phase {
    USB_EP0_IDLE = 0,
    USB_EP0_DATA_IN = 1,
    USB_EP0_DATA_OUT = 2,
    USB_EP0_STATUS_IN = 3,
    USB_EP0_STATUS_OUT = 4,
    USB_EP0_STALL = 5,
} UsbEp0Phase;

typedef struct UsbEp0Response {
    BOOL stall;        /* protocol stall: the caller must issue SET_STALL */
    BOOL handled;      /* a request was recognised (stall or data) */
    BOOL hasData;      /* a data stage follows */
    BOOL dataIn;       /* data direction: device -> host */
    const UINT8 *data; /* valid until the next usbEp0Setup/usbEp0Reset call */
    UINT32 dataLength; /* bytes to transfer (already clamped to wLength) */
    BOOL statusIn;     /* direction of the status stage when !hasData */
} UsbEp0Response;

typedef struct UsbAcmPortState {
    UINT8 lineCoding[7];      /* dwDTERate LE, stop bits, parity, data bits */
    UINT16 controlLineState;  /* bits 0 DTR, 1 RTS */
    BOOL dtr;
    BOOL rts;
    BOOL open;
    UINT32 lineCodingChanges;
    UINT32 controlLineChanges;
} UsbAcmPortState;

#define USB_EP0_MAX_ENDPOINT 8u
#define USB_EP0_CONFIG_BYTES 160u
#define USB_EP0_STRING_BYTES 64u

typedef struct UsbDwc3Ep0 {
    UsbEp0Phase phase;
    UINT32 address;        /* applied */
    UINT32 configuration;  /* applied */
    UINT32 pendingAddress;
    UINT32 pendingConfiguration;
    BOOL hasPendingAddress;
    BOOL hasPendingConfiguration;
    BOOL selfPowered;
    BOOL remoteWakeup;
    BOOL epHalt[USB_EP0_MAX_ENDPOINT];
    UsbAcmPortState ports[kUsbPortCount];
    UINT32 classInterface;   /* interface of the in-flight class request */
    UINT8 pendingLineCoding[7];
    UINT8 reply[8];          /* small synchronous reply (GET_STATUS, GET_CONFIGURATION, ...) */
    BOOL highSpeed;          /* default TRUE: the gadget advertises a 512-byte bulk MPS */
    UINT32 dataLength;
    UINT32 dataOffset;
    UINT8 descriptorType;    /* in-flight GET_DESCRIPTOR type (diagnostics) */
    UINT32 setupCount;
    UINT32 standardRequests;
    UINT32 classRequests;
    UINT32 stallCount;
    UINT32 dataInBytes;
    UINT32 dataOutBytes;
    UINT32 statusCount;
    UINT32 dataInCompletions;
    UINT32 outDataCompletions;
    UINT32 busResets;
    UINT32 lastSetup0;
    UINT32 lastSetup1;
    UINT32 configGeneration;
    UINT32 addressGeneration;
    /* prebuilt descriptors (kept here so response pointers stay valid) */
    UINT8 deviceDescriptor[18];
    UINT8 deviceQualifier[10];
    UINT8 configHighSpeed[USB_EP0_CONFIG_BYTES];      /* type 2, 512-byte bulk MPS */
    UINT8 configFullSpeed[USB_EP0_CONFIG_BYTES];      /* type 2, 64-byte bulk MPS */
    UINT8 otherSpeedHigh[USB_EP0_CONFIG_BYTES];       /* type 7, 512-byte bulk MPS */
    UINT8 otherSpeedFull[USB_EP0_CONFIG_BYTES];       /* type 7, 64-byte bulk MPS */
    UINT8 strings[kUsbStringCount][USB_EP0_STRING_BYTES];
    UINT8 stringLength[kUsbStringCount];
} UsbDwc3Ep0;

VOID usbEp0Reset(UsbDwc3Ep0 *ep0);
VOID usbEp0Setup(UsbDwc3Ep0 *ep0, const UsbSetupPacket *setup, UsbEp0Response *out);
BOOL usbEp0DataInComplete(UsbDwc3Ep0 *ep0, UINT32 transferred);
BOOL usbEp0DataOut(UsbDwc3Ep0 *ep0, const UINT8 *data, UINT32 length);
VOID usbEp0StatusComplete(UsbDwc3Ep0 *ep0, BOOL ok);
VOID usbEp0BusReset(UsbDwc3Ep0 *ep0);
VOID usbEp0Stall(UsbDwc3Ep0 *ep0);
BOOL usbEp0Resync(UsbDwc3Ep0 *ep0);
BOOL usbEp0IsActive(const UsbDwc3Ep0 *ep0);
BOOL usbEp0IsConfigured(const UsbDwc3Ep0 *ep0);
BOOL usbEp0PortOpen(const UsbDwc3Ep0 *ep0);

/* ---- DWC3 event ring ------------------------------------------------------------------ */
typedef struct UsbDwc3Event {
    UINT32 raw[4];
    BOOL isDevice;
    UINT32 deviceType; /* DEVT_* when isDevice */
    UINT32 deviceInfo;
    UINT32 endpoint;   /* physical endpoint when !isDevice */
    UINT32 endpointEvent;
    UINT32 status;
    UINT32 command;
} UsbDwc3Event;

typedef struct UsbDwc3EventRing {
    UINT32 head;      /* byte index of the next unread event */
    UINT32 bytes;     /* ring length in bytes (multiple of 16) */
    UINT32 consumed;  /* total events consumed */
    UINT32 events;    /* last consume() event count */
} UsbDwc3EventRing;

/* DWC3 device endpoint-event codes (event dword 0 bits 9:6). */
#define USB_DWC3_EVT_XFER_COMPLETE     ((UINT32)1u)
#define USB_DWC3_EVT_XFER_IN_PROGRESS  ((UINT32)2u)
#define USB_DWC3_EVT_XFER_NOT_READY    ((UINT32)3u)
#define USB_DWC3_EVT_CMD_COMPLETE      ((UINT32)7u)
/* DWC3 device events (event dword 0 bits 11:8). */
#define USB_DWC3_DEVT_DISCONNECT       ((UINT32)0u)
#define USB_DWC3_DEVT_RESET            ((UINT32)1u)
#define USB_DWC3_DEVT_CONNECT_DONE     ((UINT32)2u)
#define USB_DWC3_DEVT_LINK_CHANGE      ((UINT32)3u)
#define USB_DWC3_DEVT_OVERFLOW         ((UINT32)11u)

VOID usbDwc3EventRingReset(UsbDwc3EventRing *ring, UINT32 bytes);
UINT32 usbDwc3EventRingConsume(UsbDwc3EventRing *ring, const UINT32 *ringWords,
                               UINT32 pendingBytes, UsbDwc3Event *out, UINT32 maxEvents);

/* ---- TX FIFO planner ------------------------------------------------------------------ */
typedef struct UsbTxFifoPlan {
    UINT32 value[16]; /* GTXFIFOSIZn to write; 0 = leave the FIFO alone */
    UINT32 fifos;     /* highest planned FIFO + 1 */
    UINT32 begin;     /* first word after FIFO 0 */
    UINT32 end;       /* first word after the last planned FIFO */
    UINT32 ram;       /* TX FIFO RAM depth in words */
    UINT32 wordBytes; /* MDWIDTH in bytes */
    const CHAR8 *error;
} UsbTxFifoPlan;

UINT32 usbTxFifoWordBytes(UINT32 hwparams0, UINT32 hwparams6, BOOL dwc32);
UINT32 usbTxFifoRamWords(UINT32 hwparams1, UINT32 hwparams6, UINT32 hwparams7);
UsbTxFifoPlan usbPlanTxFifos(const UINT8 *packets, UINT32 count, UINT32 fifo0,
                             UINT32 ramWords, UINT32 wordBytes, BOOL dwc31);

/* ---- EP0 stall recovery / wedged-core watchdog ---------------------------------------- */
typedef struct UsbDwc3Watchdog {
    BOOL active;
    UINT64 lastProgressUs;
    UINT32 consecutiveTimeouts;
    UINT32 recoveries;
    UINT32 resyncs;
    UINT32 softResets;
    UINT32 wedges;
    BOOL wedged;
} UsbDwc3Watchdog;

VOID usbDwc3WatchdogReset(UsbDwc3Watchdog *wd, UINT64 nowUs);
VOID usbDwc3WatchdogArm(UsbDwc3Watchdog *wd, UINT64 nowUs);
VOID usbDwc3WatchdogProgress(UsbDwc3Watchdog *wd, UINT64 nowUs);
VOID usbDwc3WatchdogDisarm(UsbDwc3Watchdog *wd);
UsbRecoveryAction usbDwc3WatchdogStep(UsbDwc3Ep0 *ep0, UsbDwc3Watchdog *wd, UINT64 nowUs,
                                      UINT32 timeoutUs);
VOID usbDwc3WatchdogRecovered(UsbDwc3Watchdog *wd, UINT64 nowUs);

/* ---- adaptive idle tiering ------------------------------------------------------------ */
typedef struct UsbLinkActivity {
    BOOL ep0Active;
    BOOL txPending;
    BOOL configured;
    BOOL portOpen;
    UINT64 sinceActivityMs;
    UINT64 sinceEventMs;
    UINT32 linkState;
} UsbLinkActivity;

#define USB_IDLE_BUSY_HOLD_MS ((UINT64)200u)
#define USB_IDLE_BUSY_MS      ((UINT32)1u)
#define USB_IDLE_OPEN_MS      ((UINT32)20u)
#define USB_IDLE_CONFIGURED_MS ((UINT32)50u)
#define USB_IDLE_NO_HOST_MS   ((UINT32)250u)

UsbIdleTier usbIdleTierOf(const UsbLinkActivity *activity);
UINT32 usbIdlePeriodMs(UsbIdleTier tier);

} /* namespace usb */

#endif /* USB_DWC3_DEVICE_H */
