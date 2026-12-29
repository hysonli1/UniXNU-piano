/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchXnu.cpp — XNU IOService wrapper for the NT36532E touch driver (L3 Touch).
 *
 * probe() declines stage 0 before touching any device memory (zero mappings).  start()
 * maps the SE2 SPI window (index 0) and the optional TLMM window (index 1), binds the
 * QcomGeniSpi/QcomTlmm adapter and the external firmware image, runs touch_init()
 * and publishes the HID / panel metadata.  stop()/free() reset the driver and release
 * every mapping.  The interrupt owner calls handleInterruptFrame() with one transport
 * block + THP packet and consumes the latched 49-byte HID report.
 *
 * No heap allocation of its own, no static constructors, no floating point.  The only
 * static storage is the caller-owned firmware staging buffer used by stage >= 2.
 */
#include "TouchXnu.h"
#include "Nt36532Protocol.h"
#include <IOKit/IOLib.h>

namespace {

/* Caller-supplied staging buffer for the external TOUCH-001 image (zero-initialised
 * .bss, never embedded firmware).  One touch controller exists per board. */
UINT8 gTouchXnuFirmwareBuffer[TOUCH_FW_MAX_BYTES];

UINT32 touchXnuMmioRead32(const TouchXnuWindow *window, UINT32 offset)
{
    if (window == nullptr || window->base == nullptr || (offset & 3u) != 0u) {
        return 0u;
    }
    if (offset > window->size || (window->size - offset) < 4u) {
        return 0u;
    }
    return *reinterpret_cast<const volatile UINT32 *>(window->base + offset);
}

VOID touchXnuMmioWrite32(TouchXnuWindow *window, UINT32 offset, UINT32 value)
{
    if (window == nullptr || window->base == nullptr || (offset & 3u) != 0u) {
        return;
    }
    if (offset > window->size || (window->size - offset) < 4u) {
        return;
    }
    *reinterpret_cast<volatile UINT32 *>(window->base + offset) = value;
}

UINT32 touchXnuSeRead(VOID *ctx, UINT32 offset)
{
    return touchXnuMmioRead32(static_cast<const TouchXnuWindow *>(ctx), offset);
}

VOID touchXnuSeWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    touchXnuMmioWrite32(static_cast<TouchXnuWindow *>(ctx), offset, value);
}

UINT32 touchXnuTlmmRead(VOID *ctx, UINT32 offset)
{
    return touchXnuMmioRead32(static_cast<const TouchXnuWindow *>(ctx), offset);
}

VOID touchXnuTlmmWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    touchXnuMmioWrite32(static_cast<TouchXnuWindow *>(ctx), offset, value);
}

VOID touchXnuSleep(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    IOSleep(ms);
}

const char *touchXnuStringProperty(IOService *provider, const char *key, const char *fallback)
{
    OSObject *value = provider->getProperty(key);

    if (value != nullptr) {
        OSString *string = OSDynamicCast(OSString, value);
        if (string != nullptr && string->getCStringNoCopy()[0] != '\0') {
            return string->getCStringNoCopy();
        }
    }
    return fallback;
}

VOID touchXnuSetU32Property(IOService *service, const char *key, UINT32 value)
{
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32u);

    if (number != nullptr) {
        (VOID)service->setProperty(key, number);
        number->release();
    }
}

const char *touchXnuPanelName(PanelVariant panel)
{
    if (panel == PANEL_VARIANT_BOE_NT36532E) {
        return "BOE";
    }
    if (panel == PANEL_VARIANT_CSOT) {
        return "CSOT";
    }
    return "unknown";
}

} /* namespace */

#define super IOService
OSDefineMetaClassAndStructors(TouchService, IOService)
#undef super

IOService *TouchService::probe(IOService *provider, SInt32 *score)
{
    (VOID)provider;
    if (score != nullptr) {
        *score = 0;
    }
    /* Stage 0 (default): decline before any device-memory map is created. */
    if (featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INERT) {
        return nullptr;
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool TouchService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INERT) {
        return false;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    /* A repeated start must not leak the previous mapping pair. */
    touch_reset();
    touchHwReset(&hw_);
    releaseMappings();
    latestReportLength_ = 0u;
    started_ = false;

    /* Device memory index 0: qupv3_se2_spi SE window (0x00A88000, 16 KiB). */
    IOMemoryMap *seMap = provider->mapDeviceMemoryWithIndex(0);
    if (seMap == nullptr) {
        return false;
    }
    const IOVirtualAddress seVa = seMap->getVirtualAddress();
    const IOByteCount seLen = seMap->getLength();
    if (seVa == 0 || seLen < (IOByteCount)TOUCH_SPI_WINDOW_BYTES) {
        seMap->release();
        return false;
    }
    seMap_ = seMap;
    seWindow_.base = reinterpret_cast<volatile UINT8 *>(seVa);
    seWindow_.size = (seLen > (IOByteCount)0xFFFFFFFFu) ? 0xFFFFFFFFu : (UINT32)seLen;

    /* Optional device memory index 1: TLMM.  The Board window starts at the controller
     * (0x0F000000); QcomTlmm expects the GPIO control block (0x0F100000) as offset 0. */
    IOMemoryMap *tlmmMap = provider->mapDeviceMemoryWithIndex(1);
    bool haveTlmm = false;
    if (tlmmMap != nullptr) {
        const IOVirtualAddress tlmmVa = tlmmMap->getVirtualAddress();
        const IOByteCount tlmmLen = tlmmMap->getLength();
        const IOByteCount gpioSpan = (IOByteCount)TOUCH_TLMM_GPIO_COUNT *
                                     (IOByteCount)QCOM_TLMM_STRIDE;
        if (tlmmVa != 0 && tlmmLen >= (IOByteCount)TOUCH_TLMM_GPIO_OFFSET + gpioSpan) {
            tlmmWindow_.base = reinterpret_cast<volatile UINT8 *>(
                tlmmVa + (IOVirtualAddress)TOUCH_TLMM_GPIO_OFFSET);
            tlmmWindow_.size = (UINT32)(tlmmLen - (IOByteCount)TOUCH_TLMM_GPIO_OFFSET);
            haveTlmm = true;
        } else if (tlmmVa != 0 && tlmmLen >= gpioSpan) {
            /* A GPIO-only window (already at the control block) is accepted as-is. */
            tlmmWindow_.base = reinterpret_cast<volatile UINT8 *>(tlmmVa);
            tlmmWindow_.size = (UINT32)tlmmLen;
            haveTlmm = true;
        }
        if (!haveTlmm) {
            tlmmMap->release();
            tlmmMap = nullptr;
        }
    }
    tlmmMap_ = tlmmMap;

    const char *boeName = touchXnuStringProperty(provider, "firmware-boe",
                                                 TOUCH_FW_BOE_PATH);
    const char *csotName = touchXnuStringProperty(provider, "firmware-csot",
                                                  TOUCH_FW_CSOT_PATH);

    QcomGeniIo seIo = {};
    seIo.ctx = &seWindow_;
    seIo.rd = &touchXnuSeRead;
    seIo.wr = &touchXnuSeWrite;
    if (hasSeIoOverride_) {
        seIo = seIoOverride_;
    }

    QcomRegIo tlmmIo = {};
    const bool useTlmm = haveTlmm || hasTlmmOverride_;
    if (useTlmm) {
        tlmmIo.ctx = &tlmmWindow_;
        tlmmIo.rd32 = &touchXnuTlmmRead;
        tlmmIo.wr32 = &touchXnuTlmmWrite;
        tlmmIo.udelay = nullptr;
        if (hasTlmmOverride_) {
            tlmmIo = tlmmIoOverride_;
        }
    }
    const UINT32 tlmmSize = hasTlmmOverride_
                                ? (TOUCH_TLMM_GPIO_COUNT * QCOM_TLMM_STRIDE)
                                : tlmmWindow_.size;
    const INT32 rc = touchHwInit(&hw_, &seIo, useTlmm ? &tlmmIo : nullptr,
                                 (UINT32)BOARD_TLMM_GPIO_BASE, tlmmSize,
                                 useTlmm ? TOUCH_TLMM_GPIO_COUNT : 0u);
    if (rc != QCOM_OK) {
        touchHwReset(&hw_);
        releaseMappings();
        return false;
    }
    touchHwSetSleep(&hw_, &touchXnuSleep, nullptr);

    TouchPlatformOps ops;
    touchHwBindOps(&hw_, &ops);

    const DriverStage stage = featureGetStage(FEATURE_SW_TOUCH);
    if (stage >= DRV_STAGE_INIT) {
        if (firmwareImage_ != nullptr && firmwareImageBytes_ != 0u) {
            ops.firmwareData = firmwareImage_;
            ops.firmwareBytes = firmwareImageBytes_;
        } else if (firmwareReader_ != nullptr) {
            UINT32 loaded = 0u;
            const INT32 frc = touchHwLoadFirmware(&hw_, firmwareReader_, boeName, csotName,
                                                  gTouchXnuFirmwareBuffer,
                                                  (UINT32)sizeof(gTouchXnuFirmwareBuffer),
                                                  &loaded,
                                                  hasFirmwareSha_ ? firmwareSha_ : nullptr);
            if (frc == FW_LDR_OK && loaded != 0u) {
                ops.firmwareData = gTouchXnuFirmwareBuffer;
                ops.firmwareBytes = loaded;
            }
        }
    }

    touch_reset();
    touch_bind_ops(&ops);
    if (touch_init() == FALSE) {
        touch_reset();
        touchHwReset(&hw_);
        releaseMappings();
        return false;
    }

    /* HID identity/descriptor metadata and panel variant for the userspace consumer. */
    const PanelVariant panel = touch_panel_variant();
    touchXnuSetU32Property(this, "kScreenVendorId", touch::kScreenVendorId);
    touchXnuSetU32Property(this, "kScreenReportBytes", touch::kScreenReportBytes);
    touchXnuSetU32Property(this, "kScreenProductId", touch::kScreenProductId);
    touchXnuSetU32Property(this, "kScreenLocationId", touch::kScreenLocationId);
    touchXnuSetU32Property(this, "panel-variant", (UINT32)panel);
    touchXnuSetU32Property(this, "panel-flip-mask", touch_flip_mask());
    (VOID)setProperty("panel-variant-name", touchXnuPanelName(panel));
    OSData *descriptor = OSData::withBytes(touch::kTouchScreenDescriptor.bytes,
                                           touch::kTouchScreenDescriptor.length);
    if (descriptor != nullptr) {
        (VOID)setProperty("HIDDescriptor", descriptor);
        descriptor->release();
    }

    registerService();
    started_ = true;
    return true;
}

void TouchService::stop(IOService *provider)
{
    touch_reset();
    latestReportLength_ = 0u;
    touchHwReset(&hw_);
    releaseMappings();
    started_ = false;
    IOService::stop(provider);
}

void TouchService::free()
{
    touch_reset();
    latestReportLength_ = 0u;
    touchHwReset(&hw_);
    releaseMappings();
    started_ = false;
    IOService::free();
}

BOOL TouchService::handleInterruptFrame(const UINT8 *thpBlock, UINT32 blockLen,
                                             UINT64 nowMs)
{
    if (thpBlock == nullptr || blockLen < touch::kTouchTransportBytes) {
        return FALSE;
    }
    if (touch_process_frame(thpBlock, blockLen, nowMs) == FALSE) {
        return FALSE;
    }
    UINT8 report[touch::kScreenReportBytes];
    UINT32 length = 0u;
    if (touch_latest_hid_report(report, &length) == FALSE) {
        return FALSE;
    }
    if (length != touch::kScreenReportBytes) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < touch::kScreenReportBytes; ++i) {
        latestReport_[i] = report[i];
    }
    latestReportLength_ = length;
    return TRUE;
}

const UINT8 *TouchService::latestHidReport(UINT32 *outLen) const
{
    if (outLen != nullptr) {
        *outLen = latestReportLength_;
    }
    if (latestReportLength_ != touch::kScreenReportBytes) {
        return nullptr;
    }
    return latestReport_;
}

BOOL TouchService::irqStatus(UINT32 *outStatus)
{
    return touchHwIrqStatus(&hw_, outStatus);
}

BOOL TouchService::clearIrq(UINT32 bits)
{
    return touchHwIrqClear(&hw_, bits);
}

void TouchService::setRegisterIo(const QcomGeniIo *seIo, const QcomRegIo *tlmmIo)
{
    if (seIo != nullptr) {
        seIoOverride_ = *seIo;
        hasSeIoOverride_ = true;
    } else {
        seIoOverride_ = {};
        hasSeIoOverride_ = false;
    }
    if (tlmmIo != nullptr) {
        tlmmIoOverride_ = *tlmmIo;
        hasTlmmOverride_ = true;
    } else {
        tlmmIoOverride_ = {};
        hasTlmmOverride_ = false;
    }
}

void TouchService::setFirmwareImage(const UINT8 *data, UINT32 bytes)
{
    if (data != nullptr && bytes != 0u) {
        firmwareImage_ = data;
        firmwareImageBytes_ = bytes;
    } else {
        firmwareImage_ = nullptr;
        firmwareImageBytes_ = 0u;
    }
}

void TouchService::setFirmwareReader(const FirmwareReader *reader)
{
    firmwareReader_ = reader;
}

void TouchService::setFirmwareSha256(const UINT8 expected[SHA256_BYTES])
{
    if (expected != nullptr) {
        for (UINT32 i = 0u; i < SHA256_BYTES; ++i) {
            firmwareSha_[i] = expected[i];
        }
        hasFirmwareSha_ = true;
    } else {
        for (UINT32 i = 0u; i < SHA256_BYTES; ++i) {
            firmwareSha_[i] = 0u;
        }
        hasFirmwareSha_ = false;
    }
}

void TouchService::releaseMappings()
{
    if (seMap_ != nullptr) {
        seMap_->release();
        seMap_ = nullptr;
    }
    if (tlmmMap_ != nullptr) {
        tlmmMap_->release();
        tlmmMap_ = nullptr;
    }
    seWindow_.base = nullptr;
    seWindow_.size = 0u;
    tlmmWindow_.base = nullptr;
    tlmmWindow_.size = 0u;
}
