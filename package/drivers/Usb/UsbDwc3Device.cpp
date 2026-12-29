/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbDwc3Device.cpp — portable DWC3 device-mode protocol core (see UsbDwc3Device.h). */
#include "types.h"
#include "UsbDwc3Device.h"

namespace usb {

namespace {

VOID UsbZero(VOID *ptr, UINTN bytes)
{
    UINT8 *p = (UINT8 *)ptr;
    while (bytes > 0u) {
        *p++ = 0u;
        --bytes;
    }
}

struct DescWriter {
    UINT8 *out;
    UINT32 cap;
    UINT32 len;

    VOID b(UINT8 v)
    {
        if (out != 0 && len < cap) {
            out[len] = v;
        }
        ++len;
    }
    VOID w(UINT16 v)
    {
        b((UINT8)(v & 0xFFu));
        b((UINT8)(v >> 8));
    }
};

const CHAR8 *const kStringTable[kUsbStringCount] = {
    "",                   /* index 0 is the language-ID descriptor, handled below */
    "UniXNU",
    "piano USB debug",
    "PIANODBG",
    "piano kernel console",
    "piano shell pipe",
};

VOID BuildConfig(UINT8 *out, UINT32 cap, UINT8 type, BOOL highSpeed)
{
    const UINT16 mps = (UINT16)(highSpeed ? kUsbBulkMpsHighSpeed : kUsbBulkMpsFullSpeed);
    const UINT8 notifyInterval =
        (UINT8)(highSpeed ? kUsbNotifyIntervalHighSpeed : kUsbNotifyIntervalFullSpeed);
    DescWriter d = { out, cap, 0u };
    UINT32 p;

    d.b(9u);
    d.b(type);
    d.w(0u); /* total length patched below */
    d.b((UINT8)(2u * kUsbPortCount)); /* 2 interfaces per ACM function */
    d.b(1u);                          /* bConfigurationValue */
    d.b(0u);                          /* iConfiguration */
    d.b(0x80u);                       /* bus powered, no remote wakeup */
    d.b(50u);                         /* 100 mA */

    for (p = 0u; p < kUsbPortCount; ++p) {
        const UINT8 comm = (UINT8)(2u * p);
        const UINT8 data = (UINT8)(2u * p + 1u);
        const UINT8 name = (UINT8)(kUsbStringConsole + p);

        /* Interface association: CDC ACM function */
        d.b(8u); d.b(0x0Bu); d.b(comm); d.b(2u); d.b(0x02u); d.b(0x02u); d.b(0x01u);
        d.b(name);
        /* Communications interface */
        d.b(9u); d.b(4u); d.b(comm); d.b(0u); d.b(1u); d.b(0x02u); d.b(0x02u); d.b(0x01u);
        d.b(name);
        /* CDC header functional descriptor */
        d.b(5u); d.b(0x24u); d.b(0x00u); d.w(0x0110u);
        /* Call management */
        d.b(5u); d.b(0x24u); d.b(0x01u); d.b(0x00u); d.b(data);
        /* ACM: line coding + serial state */
        d.b(4u); d.b(0x24u); d.b(0x02u); d.b(0x02u);
        /* Union */
        d.b(5u); d.b(0x24u); d.b(0x06u); d.b(comm); d.b(data);
        /* Notification endpoint (interrupt IN) */
        d.b(7u); d.b(5u); d.b((UINT8)(0x80u | usbNotifyEndpoint(p))); d.b(0x03u);
        d.w((UINT16)kUsbNotifyMps); d.b(notifyInterval);
        /* Data interface (no alternate settings) */
        d.b(9u); d.b(4u); d.b(data); d.b(0u); d.b(2u); d.b(0x0Au); d.b(0x00u); d.b(0x00u);
        d.b(name);
        /* Bulk OUT */
        d.b(7u); d.b(5u); d.b(usbBulkOutEndpoint(p)); d.b(0x02u); d.w(mps); d.b(0u);
        /* Bulk IN */
        d.b(7u); d.b(5u); d.b(usbBulkInEndpoint(p)); d.b(0x02u); d.w(mps); d.b(0u);
    }
    if (out != 0 && cap >= 4u) {
        out[2] = (UINT8)(d.len & 0xFFu);
        out[3] = (UINT8)((d.len >> 8) & 0xFFu);
    }
}

VOID Ep0StallReply(UsbDwc3Ep0 *ep0, UsbEp0Response *out)
{
    ep0->phase = USB_EP0_STALL;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
    ep0->stallCount++;
    out->stall = TRUE;
    out->handled = TRUE;
    out->hasData = FALSE;
}

VOID Ep0NoData(UsbDwc3Ep0 *ep0, UsbEp0Response *out, BOOL statusIn)
{
    ep0->phase = statusIn ? USB_EP0_STATUS_IN : USB_EP0_STATUS_OUT;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
    out->handled = TRUE;
    out->hasData = FALSE;
    out->statusIn = statusIn;
}

VOID Ep0ReplyIn(UsbDwc3Ep0 *ep0, UsbEp0Response *out, const UINT8 *data, UINT32 length,
                UINT16 wLength)
{
    UINT32 n = length;

    if (n > (UINT32)wLength) {
        n = (UINT32)wLength;
    }
    if (n == 0u) {
        Ep0NoData(ep0, out, TRUE);
        return;
    }
    ep0->phase = USB_EP0_DATA_IN;
    ep0->dataLength = n;
    ep0->dataOffset = 0u;
    out->handled = TRUE;
    out->hasData = TRUE;
    out->dataIn = TRUE;
    out->data = data;
    out->dataLength = n;
    out->statusIn = FALSE;
}

VOID Ep0ReplyOut(UsbDwc3Ep0 *ep0, UsbEp0Response *out, UINT32 length)
{
    ep0->phase = USB_EP0_DATA_OUT;
    ep0->dataLength = length;
    ep0->dataOffset = 0u;
    out->handled = TRUE;
    out->hasData = TRUE;
    out->dataIn = FALSE;
    out->data = 0;
    out->dataLength = length;
    out->statusIn = TRUE;
}

VOID Ep0ApplyPending(UsbDwc3Ep0 *ep0)
{
    if (ep0->hasPendingAddress != (BOOL)0) {
        ep0->address = ep0->pendingAddress;
        ep0->pendingAddress = 0u;
        ep0->hasPendingAddress = FALSE;
        ep0->addressGeneration++;
    }
    if (ep0->hasPendingConfiguration != (BOOL)0) {
        UINT32 p;

        if (ep0->configuration != ep0->pendingConfiguration) {
            ep0->configuration = ep0->pendingConfiguration;
            ep0->configGeneration++;
        }
        ep0->pendingConfiguration = 0u;
        ep0->hasPendingConfiguration = FALSE;
        if (ep0->configuration == 0u) {
            for (p = 0u; p < kUsbPortCount; ++p) {
                ep0->ports[p].open = FALSE;
                ep0->ports[p].dtr = FALSE;
                ep0->ports[p].rts = FALSE;
                ep0->ports[p].controlLineState = 0u;
            }
        }
    }
}

VOID Ep0ClearDynamic(UsbDwc3Ep0 *ep0)
{
    UINT32 i;

    ep0->phase = USB_EP0_IDLE;
    ep0->address = 0u;
    ep0->configuration = 0u;
    ep0->pendingAddress = 0u;
    ep0->pendingConfiguration = 0u;
    ep0->hasPendingAddress = FALSE;
    ep0->hasPendingConfiguration = FALSE;
    ep0->classInterface = 0u;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
    ep0->descriptorType = 0u;
    for (i = 0u; i < USB_EP0_MAX_ENDPOINT; ++i) {
        ep0->epHalt[i] = FALSE;
    }
    for (i = 0u; i < kUsbPortCount; ++i) {
        UsbAcmPortState *port = &ep0->ports[i];
        /* 115200 baud, 1 stop bit, no parity, 8 data bits (little endian dwDTERate). */
        port->lineCoding[0] = 0x00u;
        port->lineCoding[1] = 0xC2u;
        port->lineCoding[2] = 0x01u;
        port->lineCoding[3] = 0x00u;
        port->lineCoding[4] = 0x00u;
        port->lineCoding[5] = 0x00u;
        port->lineCoding[6] = 0x08u;
        port->controlLineState = 0u;
        port->dtr = FALSE;
        port->rts = FALSE;
        port->open = FALSE;
    }
}

VOID StandardRequest(UsbDwc3Ep0 *ep0, const UsbSetupPacket *s, BOOL in, UINT8 recipient,
                     UsbEp0Response *out)
{
    const UINT16 wValue = s->wValue;
    const UINT16 wIndex = s->wIndex;
    const UINT16 wLength = s->wLength;

    switch (s->bRequest) {
    case 0x00u: { /* GET_STATUS */
        UINT16 status = 0u;

        if (in == (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        if (recipient == 0u) {
            status = (UINT16)((ep0->selfPowered ? 1u : 0u) | (ep0->remoteWakeup ? 2u : 0u));
        } else if (recipient == 1u) {
            status = 0u;
        } else if (recipient == 2u) {
            const UINT32 epnum = (UINT32)(wIndex & 0x0Fu);
            if (epnum == 0u || epnum >= USB_EP0_MAX_ENDPOINT) {
                Ep0StallReply(ep0, out);
                return;
            }
            status = (UINT16)(ep0->epHalt[epnum] ? 1u : 0u);
        } else {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->reply[0] = (UINT8)(status & 0xFFu);
        ep0->reply[1] = (UINT8)(status >> 8);
        Ep0ReplyIn(ep0, out, ep0->reply, 2u, wLength);
        return;
    }
    case 0x01u: /* CLEAR_FEATURE */
    case 0x03u: { /* SET_FEATURE */
        const BOOL set = (s->bRequest == 0x03u) ? TRUE : FALSE;

        if (in != (BOOL)0 || wValue != 0u || recipient != 2u) {
            /* Only ENDPOINT_HALT is supported; remote wakeup and test mode are not. */
            Ep0StallReply(ep0, out);
            return;
        }
        {
            const UINT32 epnum = (UINT32)(wIndex & 0x0Fu);
            if (epnum == 0u || epnum >= USB_EP0_MAX_ENDPOINT) {
                Ep0StallReply(ep0, out);
                return;
            }
            ep0->epHalt[epnum] = set;
        }
        Ep0NoData(ep0, out, TRUE);
        return;
    }
    case 0x05u: { /* SET_ADDRESS */
        if (in != (BOOL)0 || recipient != 0u || wValue > 127u) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->pendingAddress = wValue;
        ep0->hasPendingAddress = TRUE;
        Ep0NoData(ep0, out, TRUE);
        return;
    }
    case 0x06u: { /* GET_DESCRIPTOR */
        const UINT8 dtype = (UINT8)(wValue >> 8);
        const UINT8 index = (UINT8)(wValue & 0xFFu);

        if (in == (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->descriptorType = dtype;
        if (dtype == 1u) {
            if (index != 0u) {
                Ep0StallReply(ep0, out);
                return;
            }
            Ep0ReplyIn(ep0, out, ep0->deviceDescriptor, 18u, wLength);
            return;
        }
        if (dtype == 2u) {
            if (index != 0u) {
                Ep0StallReply(ep0, out);
                return;
            }
            Ep0ReplyIn(ep0, out,
                       ep0->highSpeed ? ep0->configHighSpeed : ep0->configFullSpeed,
                       kUsbConfigBytes, wLength);
            return;
        }
        if (dtype == 3u) {
            if (index >= kUsbStringCount || ep0->stringLength[index] == 0u) {
                Ep0StallReply(ep0, out);
                return;
            }
            Ep0ReplyIn(ep0, out, ep0->strings[index], (UINT32)ep0->stringLength[index], wLength);
            return;
        }
        if (dtype == 6u) {
            if (index != 0u) {
                Ep0StallReply(ep0, out);
                return;
            }
            Ep0ReplyIn(ep0, out, ep0->deviceQualifier, 10u, wLength);
            return;
        }
        if (dtype == 7u) {
            if (index != 0u) {
                Ep0StallReply(ep0, out);
                return;
            }
            Ep0ReplyIn(ep0, out,
                       ep0->highSpeed ? ep0->otherSpeedFull : ep0->otherSpeedHigh,
                       kUsbConfigBytes, wLength);
            return;
        }
        Ep0StallReply(ep0, out);
        return;
    }
    case 0x08u: /* GET_CONFIGURATION */
        if (in == (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->reply[0] = (UINT8)ep0->configuration;
        Ep0ReplyIn(ep0, out, ep0->reply, 1u, wLength);
        return;
    case 0x09u: /* SET_CONFIGURATION */
        if (in != (BOOL)0 || recipient != 0u || (wValue != 0u && wValue != 1u)) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->pendingConfiguration = wValue;
        ep0->hasPendingConfiguration = TRUE;
        Ep0NoData(ep0, out, TRUE);
        return;
    case 0x0Au: /* GET_INTERFACE */
        if (in == (BOOL)0 || recipient != 1u) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->reply[0] = 0u;
        Ep0ReplyIn(ep0, out, ep0->reply, 1u, wLength);
        return;
    case 0x0Bu: /* SET_INTERFACE */
        if (in != (BOOL)0 || recipient != 1u || wValue != 0u) {
            Ep0StallReply(ep0, out);
            return;
        }
        Ep0NoData(ep0, out, TRUE);
        return;
    default:
        Ep0StallReply(ep0, out);
        return;
    }
}

VOID ClassRequest(UsbDwc3Ep0 *ep0, const UsbSetupPacket *s, BOOL in, UINT8 recipient,
                  UsbEp0Response *out)
{
    const UINT32 itf = (UINT32)(s->wIndex & 0xFFu);
    const UINT32 port = itf >> 1;
    UINT32 p;

    if (recipient != 1u || (itf & 1u) != 0u || port >= kUsbPortCount) {
        Ep0StallReply(ep0, out);
        return;
    }
    switch (s->bRequest) {
    case 0x20u: { /* SET_LINE_CODING */
        if (in != (BOOL)0 || s->wLength != 7u) {
            Ep0StallReply(ep0, out);
            return;
        }
        ep0->classInterface = itf;
        for (p = 0u; p < 7u; ++p) {
            ep0->pendingLineCoding[p] = 0u;
        }
        Ep0ReplyOut(ep0, out, 7u);
        return;
    }
    case 0x21u: /* GET_LINE_CODING */
        if (in == (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        Ep0ReplyIn(ep0, out, ep0->ports[port].lineCoding, 7u, s->wLength);
        return;
    case 0x22u: { /* SET_CONTROL_LINE_STATE */
        UsbAcmPortState *state = &ep0->ports[port];

        if (in != (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        state->controlLineState = s->wValue;
        state->dtr = ((s->wValue & 1u) != 0u) ? TRUE : FALSE;
        state->rts = ((s->wValue & 2u) != 0u) ? TRUE : FALSE;
        state->open = state->dtr;
        state->controlLineChanges++;
        Ep0NoData(ep0, out, TRUE);
        return;
    }
    case 0x23u: /* SEND_BREAK */
        if (in != (BOOL)0) {
            Ep0StallReply(ep0, out);
            return;
        }
        Ep0NoData(ep0, out, TRUE);
        return;
    default:
        Ep0StallReply(ep0, out);
        return;
    }
}

} /* namespace */

UINT32 usbBuildDeviceDescriptor(UINT8 *out, UINT32 cap)
{
    DescWriter d = { out, cap, 0u };

    d.b(18u); d.b(1u); d.w(0x0200u);
    d.b(0xEFu); d.b(0x02u); d.b(0x01u);
    d.b((UINT8)kUsbMaxPacketEp0);
    d.w(kUsbVendorId); d.w(kUsbProductId); d.w(kUsbRelease);
    d.b(1u); d.b(2u); d.b(3u); d.b(1u);
    return d.len;
}

UINT32 usbBuildDeviceQualifier(UINT8 *out, UINT32 cap)
{
    DescWriter d = { out, cap, 0u };

    d.b(10u); d.b(6u); d.w(0x0200u);
    d.b(0xEFu); d.b(0x02u); d.b(0x01u);
    d.b((UINT8)kUsbMaxPacketEp0);
    d.b(1u); d.b(0u);
    return d.len;
}

UINT32 usbBuildConfigDescriptor(UINT8 *out, UINT32 cap, UINT8 type, BOOL highSpeed)
{
    BuildConfig(out, cap, type, highSpeed);
    return kUsbConfigBytes;
}

UINT32 usbStringCount(void)
{
    return kUsbStringCount;
}

UINT32 usbBuildStringDescriptor(UINT8 *out, UINT32 cap, UINT32 index)
{
    DescWriter d = { out, cap, 0u };
    const CHAR8 *s;
    UINT32 i;
    UINT32 n = 0u;

    if (index == 0u) {
        d.b(4u); d.b(3u); d.w(0x0409u);
        return d.len;
    }
    if (index >= kUsbStringCount) {
        return 0u;
    }
    s = kStringTable[index];
    while (s[n] != 0) {
        ++n;
    }
    d.b((UINT8)(2u + 2u * n));
    d.b(3u);
    for (i = 0u; i < n; ++i) {
        d.w((UINT16)(UINT8)s[i]);
    }
    return d.len;
}

VOID usbEp0Reset(UsbDwc3Ep0 *ep0)
{
    UINT32 i;
    UINT32 len;

    if (ep0 == 0) {
        return;
    }
    UsbZero(ep0, sizeof(*ep0));
    ep0->highSpeed = TRUE;
    ep0->selfPowered = FALSE;
    ep0->remoteWakeup = FALSE;

    (VOID)usbBuildDeviceDescriptor(ep0->deviceDescriptor, sizeof(ep0->deviceDescriptor));
    (VOID)usbBuildDeviceQualifier(ep0->deviceQualifier, sizeof(ep0->deviceQualifier));
    BuildConfig(ep0->configHighSpeed, sizeof(ep0->configHighSpeed), 2u, TRUE);
    BuildConfig(ep0->configFullSpeed, sizeof(ep0->configFullSpeed), 2u, FALSE);
    BuildConfig(ep0->otherSpeedHigh, sizeof(ep0->otherSpeedHigh), 7u, TRUE);
    BuildConfig(ep0->otherSpeedFull, sizeof(ep0->otherSpeedFull), 7u, FALSE);
    for (i = 0u; i < kUsbStringCount; ++i) {
        len = usbBuildStringDescriptor(ep0->strings[i], sizeof(ep0->strings[i]), i);
        ep0->stringLength[i] = (UINT8)((len <= sizeof(ep0->strings[i])) ? len : 0u);
    }
    Ep0ClearDynamic(ep0);
}

VOID usbEp0Setup(UsbDwc3Ep0 *ep0, const UsbSetupPacket *setup, UsbEp0Response *out)
{
    const UINT8 type = (UINT8)(setup->bmRequestType & 0x60u);
    const UINT8 recipient = (UINT8)(setup->bmRequestType & 0x1Fu);
    const BOOL in = ((setup->bmRequestType & 0x80u) != 0u) ? TRUE : FALSE;

    if (ep0 == 0 || setup == 0 || out == 0) {
        return;
    }
    UsbZero(out, sizeof(*out));
    ep0->setupCount++;
    ep0->lastSetup0 = (UINT32)setup->bmRequestType | ((UINT32)setup->bRequest << 8) |
                      ((UINT32)setup->wValue << 16);
    ep0->lastSetup1 = (UINT32)setup->wIndex | ((UINT32)setup->wLength << 16);
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
    ep0->descriptorType = 0u;

    if (type == 0x00u) {
        ep0->standardRequests++;
        StandardRequest(ep0, setup, in, recipient, out);
    } else if (type == 0x20u) {
        ep0->classRequests++;
        ClassRequest(ep0, setup, in, recipient, out);
    } else {
        Ep0StallReply(ep0, out);
    }
}

BOOL usbEp0DataInComplete(UsbDwc3Ep0 *ep0, UINT32 transferred)
{
    if (ep0 == 0 || ep0->phase != USB_EP0_DATA_IN) {
        return FALSE;
    }
    if (transferred > ep0->dataLength - ep0->dataOffset) {
        transferred = ep0->dataLength - ep0->dataOffset;
    }
    ep0->dataOffset += transferred;
    ep0->dataInBytes += transferred;
    if (ep0->dataOffset >= ep0->dataLength) {
        ep0->dataInCompletions++;
        ep0->phase = USB_EP0_STATUS_OUT;
        return TRUE;
    }
    return FALSE;
}

BOOL usbEp0DataOut(UsbDwc3Ep0 *ep0, const UINT8 *data, UINT32 length)
{
    UINT32 i;

    if (ep0 == 0 || ep0->phase != USB_EP0_DATA_OUT || ep0->dataLength != 7u || length < 7u) {
        return FALSE;
    }
    for (i = 0u; i < 7u; ++i) {
        ep0->pendingLineCoding[i] = data[i];
    }
    {
        const UINT32 port = ep0->classInterface >> 1;
        if (port < kUsbPortCount) {
            UsbAcmPortState *state = &ep0->ports[port];
            for (i = 0u; i < 7u; ++i) {
                state->lineCoding[i] = ep0->pendingLineCoding[i];
            }
            state->lineCodingChanges++;
        }
    }
    ep0->dataOffset = 7u;
    ep0->dataOutBytes += 7u;
    ep0->outDataCompletions++;
    ep0->phase = USB_EP0_STATUS_IN;
    return TRUE;
}

VOID usbEp0StatusComplete(UsbDwc3Ep0 *ep0, BOOL ok)
{
    if (ep0 == 0) {
        return;
    }
    if (ok != (BOOL)0) {
        Ep0ApplyPending(ep0);
    } else {
        ep0->pendingAddress = 0u;
        ep0->pendingConfiguration = 0u;
        ep0->hasPendingAddress = FALSE;
        ep0->hasPendingConfiguration = FALSE;
    }
    ep0->statusCount++;
    ep0->phase = USB_EP0_IDLE;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
}

VOID usbEp0BusReset(UsbDwc3Ep0 *ep0)
{
    if (ep0 == 0) {
        return;
    }
    Ep0ClearDynamic(ep0);
    ep0->busResets++;
}

VOID usbEp0Stall(UsbDwc3Ep0 *ep0)
{
    if (ep0 == 0) {
        return;
    }
    ep0->phase = USB_EP0_STALL;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
}

BOOL usbEp0Resync(UsbDwc3Ep0 *ep0)
{
    if (ep0 == 0) {
        return FALSE;
    }
    ep0->phase = USB_EP0_IDLE;
    ep0->dataLength = 0u;
    ep0->dataOffset = 0u;
    ep0->hasPendingAddress = FALSE;
    ep0->hasPendingConfiguration = FALSE;
    return TRUE;
}

BOOL usbEp0IsActive(const UsbDwc3Ep0 *ep0)
{
    if (ep0 == 0) {
        return FALSE;
    }
    return (ep0->phase == USB_EP0_DATA_IN || ep0->phase == USB_EP0_DATA_OUT ||
            ep0->phase == USB_EP0_STATUS_IN || ep0->phase == USB_EP0_STATUS_OUT)
               ? TRUE
               : FALSE;
}

BOOL usbEp0IsConfigured(const UsbDwc3Ep0 *ep0)
{
    return (ep0 != 0 && ep0->configuration != 0u) ? TRUE : FALSE;
}

BOOL usbEp0PortOpen(const UsbDwc3Ep0 *ep0)
{
    UINT32 p;

    if (ep0 == 0) {
        return FALSE;
    }
    for (p = 0u; p < kUsbPortCount; ++p) {
        if (ep0->ports[p].open != (BOOL)0) {
            return TRUE;
        }
    }
    return FALSE;
}

VOID usbDwc3EventRingReset(UsbDwc3EventRing *ring, UINT32 bytes)
{
    if (ring == 0) {
        return;
    }
    ring->head = 0u;
    ring->bytes = bytes & ~15u;
    ring->consumed = 0u;
    ring->events = 0u;
}

UINT32 usbDwc3EventRingConsume(UsbDwc3EventRing *ring, const UINT32 *ringWords,
                               UINT32 pendingBytes, UsbDwc3Event *out, UINT32 maxEvents)
{
    UINT32 count;
    UINT32 n = 0u;

    if (ring == 0 || ringWords == 0 || out == 0 || ring->bytes == 0u) {
        return 0u;
    }
    if (pendingBytes > ring->bytes) {
        pendingBytes = ring->bytes;
    }
    count = pendingBytes / 16u;
    if (count > maxEvents) {
        count = maxEvents;
    }
    while (n < count) {
        const UINT32 base = ring->head >> 2;
        UINT32 raw0;
        UsbDwc3Event *ev = &out[n];

        if (ring->head + 16u > ring->bytes) {
            break; /* a torn event at the wrap boundary is left for the next pass */
        }
        ev->raw[0] = ringWords[base + 0u];
        ev->raw[1] = ringWords[base + 1u];
        ev->raw[2] = ringWords[base + 2u];
        ev->raw[3] = ringWords[base + 3u];
        raw0 = ev->raw[0];
        ev->deviceType = 0u;
        ev->deviceInfo = 0u;
        ev->endpoint = 0u;
        ev->endpointEvent = 0u;
        ev->status = 0u;
        ev->command = 0u;
        ev->isDevice = ((raw0 & 1u) != 0u && ((raw0 >> 1) & 0x7Fu) == 0u) ? TRUE : FALSE;
        if (ev->isDevice != (BOOL)0) {
            ev->deviceType = (raw0 >> 8) & 0x0Fu;
            ev->deviceInfo = (raw0 >> 16) & 0x1FFu;
        } else {
            ev->endpoint = (raw0 >> 1) & 0x1Fu;
            ev->endpointEvent = (raw0 >> 6) & 0x0Fu;
            ev->status = (raw0 >> 12) & 0x0Fu;
            ev->command = (raw0 >> 24) & 0x0Fu;
        }
        ring->head += 16u;
        if (ring->head >= ring->bytes) {
            ring->head = 0u;
        }
        ring->consumed++;
        ++n;
    }
    ring->events = n;
    return n;
}

UINT32 usbTxFifoWordBytes(UINT32 hwparams0, UINT32 hwparams6, BOOL dwc32)
{
    UINT32 bits = (hwparams0 >> 8) & 0xFFu;

    if (dwc32 != (BOOL)0) {
        bits |= hwparams6 & 0x300u;
    }
    return bits / 8u;
}

UINT32 usbTxFifoRamWords(UINT32 hwparams1, UINT32 hwparams6, UINT32 hwparams7)
{
    if ((hwparams1 & BIT(23)) != 0u) {
        return hwparams6 >> 16;
    }
    return hwparams7 & 0xFFFFu;
}

UsbTxFifoPlan usbPlanTxFifos(const UINT8 *packets, UINT32 count, UINT32 fifo0,
                             UINT32 ramWords, UINT32 wordBytes, BOOL dwc31)
{
    UsbTxFifoPlan plan;
    UINT32 depthMask = (dwc31 != (BOOL)0) ? 0x7FFFu : 0xFFFFu;
    UINT32 depth0 = fifo0 & depthMask;
    UINT32 at;
    UINT32 perPacket;
    UINT32 n;

    UsbZero(&plan, sizeof(plan));
    plan.ram = ramWords;
    plan.wordBytes = wordBytes;
    if (wordBytes < 4u || wordBytes > 64u || (wordBytes & (wordBytes - 1u)) != 0u) {
        plan.error = "MDWIDTH not 32..512 bits";
        return plan;
    }
    if (depth0 == 0u) {
        plan.error = "FIFO 0 has no depth";
        return plan;
    }
    if (packets == 0) {
        plan.error = "no packet plan";
        return plan;
    }
    if (count > 16u) {
        count = 16u;
    }
    perPacket = (512u + wordBytes - 1u) / wordBytes + 1u;
    at = (fifo0 >> 16) + depth0;
    plan.begin = at;
    for (n = 1u; n < count; ++n) {
        if (packets[n] == 0u) {
            continue;
        }
        {
            const UINT32 depth = (UINT32)packets[n] * perPacket + 1u;
            if (depth > depthMask || at + depth > ramWords || at > 0xFFFFu) {
                plan.error = "the FIFOs do not fit in the TX FIFO RAM";
                return plan;
            }
            plan.value[n] = (at << 16) | depth;
            at += depth;
            plan.fifos = n + 1u;
        }
    }
    plan.end = at;
    return plan;
}

VOID usbDwc3WatchdogReset(UsbDwc3Watchdog *wd, UINT64 nowUs)
{
    if (wd == 0) {
        return;
    }
    UsbZero(wd, sizeof(*wd));
    wd->lastProgressUs = nowUs;
}

VOID usbDwc3WatchdogArm(UsbDwc3Watchdog *wd, UINT64 nowUs)
{
    if (wd == 0) {
        return;
    }
    wd->active = TRUE;
    wd->lastProgressUs = nowUs;
    wd->consecutiveTimeouts = 0u;
}

VOID usbDwc3WatchdogProgress(UsbDwc3Watchdog *wd, UINT64 nowUs)
{
    if (wd == 0) {
        return;
    }
    wd->lastProgressUs = nowUs;
    wd->consecutiveTimeouts = 0u;
}

VOID usbDwc3WatchdogDisarm(UsbDwc3Watchdog *wd)
{
    if (wd == 0) {
        return;
    }
    wd->active = FALSE;
    wd->consecutiveTimeouts = 0u;
}

UsbRecoveryAction usbDwc3WatchdogStep(UsbDwc3Ep0 *ep0, UsbDwc3Watchdog *wd, UINT64 nowUs,
                                      UINT32 timeoutUs)
{
    if (wd == 0 || ep0 == 0) {
        return USB_RECOVERY_NONE;
    }
    if (wd->wedged != (BOOL)0) {
        return USB_RECOVERY_WEDGED;
    }
    if (wd->active == (BOOL)0) {
        return USB_RECOVERY_NONE;
    }
    if (timeoutUs == 0u) {
        timeoutUs = 1000000u;
    }
    if (nowUs < wd->lastProgressUs) {
        wd->lastProgressUs = nowUs;
        return USB_RECOVERY_NONE;
    }
    if ((nowUs - wd->lastProgressUs) < (UINT64)timeoutUs) {
        return USB_RECOVERY_NONE;
    }
    wd->lastProgressUs = nowUs;
    wd->consecutiveTimeouts++;
    if (wd->consecutiveTimeouts == 1u) {
        (VOID)usbEp0Resync(ep0);
        wd->recoveries++;
        wd->resyncs++;
        return USB_RECOVERY_RESYNC;
    }
    if (wd->consecutiveTimeouts == 2u) {
        usbEp0BusReset(ep0);
        wd->recoveries++;
        wd->softResets++;
        return USB_RECOVERY_SOFT_RESET;
    }
    wd->wedged = TRUE;
    wd->wedges++;
    return USB_RECOVERY_WEDGED;
}

VOID usbDwc3WatchdogRecovered(UsbDwc3Watchdog *wd, UINT64 nowUs)
{
    if (wd == 0) {
        return;
    }
    wd->consecutiveTimeouts = 0u;
    wd->wedged = FALSE;
    wd->lastProgressUs = nowUs;
}

UsbIdleTier usbIdleTierOf(const UsbLinkActivity *activity)
{
    if (activity == 0) {
        return USB_IDLE_TIER_NO_HOST;
    }
    if (activity->ep0Active != (BOOL)0 || activity->txPending != (BOOL)0 ||
        activity->sinceActivityMs < USB_IDLE_BUSY_HOLD_MS) {
        return USB_IDLE_TIER_BUSY;
    }
    if (activity->configured == (BOOL)0) {
        return USB_IDLE_TIER_NO_HOST;
    }
    if (activity->portOpen != (BOOL)0) {
        return USB_IDLE_TIER_OPEN;
    }
    return USB_IDLE_TIER_CONFIGURED;
}

UINT32 usbIdlePeriodMs(UsbIdleTier tier)
{
    switch (tier) {
    case USB_IDLE_TIER_BUSY:
        return USB_IDLE_BUSY_MS;
    case USB_IDLE_TIER_OPEN:
        return USB_IDLE_OPEN_MS;
    case USB_IDLE_TIER_CONFIGURED:
        return USB_IDLE_CONFIGURED_MS;
    case USB_IDLE_TIER_NO_HOST:
    default:
        return USB_IDLE_NO_HOST_MS;
    }
}

} /* namespace usb */
