/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioXnu.cpp — XNU IOService wrapper for the L3 audio driver.
 *
 * Lifecycle:
 *   probe()  stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex() calls.
 *   start()  stage 0       -> refuses without mapping.
 *            stage 1       -> maps only windows [0..1] (TLMM, Apps SMMU), runs the
 *                             read-only survey, publishes state, registers.
 *            stage 2/3     -> maps all four windows; binds QcomTlmm (reset lines),
 *                             QcomBitI2c open-drain Hub SE0 (amplifiers) and the
 *                             firmware/preset reader; runs driver init (DEVID probe,
 *                             preset, TDM plan, SPF probe if a GPR transport was
 *                             injected), 100 ms health poll timer, registers.
 *   stop()/free()          -> timer cancelled, fail-safe (amps muted/reset low),
 *                             audio_reset() (no hardware access), maps released.
 *
 * Compiles against the real Kernel.framework and scripts/piano/mock_xnu. Never calls
 * unregisterService() or removeProperty().
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif

#include "types.h"
#include "time/ArchTimer.h"
#include "../AudioDriver.h"
#include "AudioXnu.h"

OSDefineMetaClassAndStructors(AudioService, IOService)

namespace {

UINT32 WindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool AudioService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kWindowCount; ++i) {
        maps_[i] = nullptr;
    }
    workLoop_ = nullptr;
    pollTimer_ = nullptr;
    provider_ = nullptr;
    started_ = false;
    hardwarePrepared_ = false;
    tlmmGpioBase_ = nullptr;
    tlmmGpioSize_ = 0u;
    clearInjected();
    return true;
}

void AudioService::clearInjected()
{
    presetReader_.context = nullptr;
    presetReader_.read = nullptr;
    presetReader_.size = nullptr;
    hasPresetReader_ = false;
    presetImage_ = nullptr;
    presetImageBytes_ = 0u;
    hasRotationOverride_ = false;
    rotationOverride_ = 0u;
    hasHealthOverride_ = false;
    UINT8 *p = (UINT8 *)&healthOverride_;
    UINTN i;
    for (i = 0u; i < sizeof(healthOverride_); ++i) {
        p[i] = 0u;
    }
    gprSend_ = nullptr;
    gprReceive_ = nullptr;
    gprCtx_ = nullptr;
    i2cTransfer_ = nullptr;
    i2cTransferCtx_ = nullptr;
    hasI2cTransfer_ = false;
}

void AudioService::free()
{
    teardownTimer();
    audio_fail_safe();
    audio_reset();
    hardwarePrepared_ = false;
    provider_ = nullptr;
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *AudioService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_AUDIO) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline with ZERO mapDeviceMemoryWithIndex calls */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool AudioService::windowLengthOk(IOService *provider, unsigned int index,
                                  UINT32 minSize)
{
    IODeviceMemory *memory;

    if (provider == nullptr) {
        return false;
    }
    memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    return true;
}

bool AudioService::mapWindow(IOService *provider, unsigned int index,
                             UINT32 minSize, IOMemoryMap **outMap)
{
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    if (!windowLengthOk(provider, index, minSize)) {
        return false;
    }
    map = provider->mapDeviceMemoryWithIndex(index, 0);
    if (map == nullptr) {
        return false;
    }
    if (map->getVirtualAddress() == 0 || map->getLength() < (IOByteCount)minSize) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void AudioService::releaseMaps()
{
    for (UINT32 i = 0u; i < kWindowCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

void AudioService::teardownTimer()
{
    if (pollTimer_ != nullptr) {
        pollTimer_->cancelTimeout();
        if (workLoop_ != nullptr) {
            (void)workLoop_->removeEventSource(pollTimer_);
        }
        pollTimer_->release();
        pollTimer_ = nullptr;
    }
    workLoop_ = nullptr;
}

UINT32 AudioService::TlmmReadCallback(VOID *ctx, UINT32 offset)
{
    AudioService *self = static_cast<AudioService *>(ctx);

    if (self == nullptr || self->tlmmGpioBase_ == nullptr ||
        offset > self->tlmmGpioSize_ || (self->tlmmGpioSize_ - offset) < 4u) {
        return 0u;
    }
    return *(const volatile UINT32 *)(const volatile VOID *)(self->tlmmGpioBase_ + offset);
}

VOID AudioService::TlmmWriteCallback(VOID *ctx, UINT32 offset, UINT32 value)
{
    AudioService *self = static_cast<AudioService *>(ctx);

    if (self == nullptr || self->tlmmGpioBase_ == nullptr ||
        offset > self->tlmmGpioSize_ || (self->tlmmGpioSize_ - offset) < 4u) {
        return;
    }
    *(volatile UINT32 *)(volatile VOID *)(self->tlmmGpioBase_ + offset) = value;
}

VOID AudioService::DelayUsCallback(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
    }
}

VOID AudioService::DelayMsCallback(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    if (ms != 0u) {
        IOSleep((unsigned int)ms);
    }
}

UINT64 AudioService::NowUsCallback(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

INT32 AudioService::ResetSetCallback(VOID *ctx, UINT32 slot, BOOL release)
{
    AudioService *self = static_cast<AudioService *>(ctx);
    UINT32 gpio;
    INT32 rc;

    if (self == nullptr || !self->hardwarePrepared_ || slot >= AUDIO_AMP_COUNT) {
        return -1;
    }
    gpio = kAudioHwAmps[slot].resetGpio;
    rc = qcomTlmmSetOutput(&self->tlmm_, gpio, release);
    if (rc != QCOM_OK) {
        return rc;
    }
    /* GPIO function, output enabled, no pull; reset is active low. */
    return qcomTlmmSetCfg(&self->tlmm_, gpio, QCOM_TLMM_PULL_NONE, 0u, 0u, (BOOL)1);
}

INT32 AudioService::LoadPresetCallback(VOID *ctx, const CHAR8 *path, UINT8 *buffer,
                                       UINT32 capacity, UINT32 *outSize)
{
    AudioService *self = static_cast<AudioService *>(ctx);
    UINT32 size = 0u;
    UINT32 got = 0u;
    INT32 rc;

    if (self == nullptr || path == nullptr || buffer == nullptr ||
        outSize == nullptr || capacity == 0u) {
        return -1;
    }
    *outSize = 0u;
    if (self->presetImage_ != nullptr && self->presetImageBytes_ != 0u) {
        if (self->presetImageBytes_ > capacity) {
            return -1;
        }
        for (UINT32 i = 0u; i < self->presetImageBytes_; ++i) {
            buffer[i] = self->presetImage_[i];
        }
        *outSize = self->presetImageBytes_;
        return 0;
    }
    if (!self->hasPresetReader_) {
        return 1; /* missing: the runtime preset is never compiled in */
    }
    rc = fwLoaderSize(&self->presetReader_, path, &size);
    if (rc == FW_LDR_ERR_NOT_FOUND) {
        return 1;
    }
    if (rc != FW_LDR_OK) {
        return -1;
    }
    if (size == 0u) {
        return 1;
    }
    if (size > capacity) {
        return -1;
    }
    rc = fwLoaderRead(&self->presetReader_, path, 0u, buffer, capacity, &got);
    if (rc != FW_LDR_OK) {
        return -1;
    }
    if (got != size) {
        return -1;
    }
    *outSize = size;
    return 0;
}

UINT32 AudioService::SpeakerRotationCallback(VOID *ctx)
{
    AudioService *self = static_cast<AudioService *>(ctx);
    OSObject *object;
    OSNumber *number;
    OSString *string;
    const char *text;
    UINT32 value = 0u;
    UINT32 i;

    if (self == nullptr) {
        return 0u;
    }
    if (self->hasRotationOverride_) {
        return self->rotationOverride_;
    }
    if (self->provider_ == nullptr) {
        return 0u;
    }
    object = self->provider_->getProperty(CROSS_PROP_SPEAKER_ROTATION);
    if (object == nullptr) {
        return 0u;
    }
    number = OSDynamicCast(OSNumber, object);
    if (number != nullptr) {
        return (UINT32)number->unsigned64BitValue();
    }
    string = OSDynamicCast(OSString, object);
    if (string == nullptr) {
        return 0u;
    }
    text = string->getCStringNoCopy();
    if (text == nullptr) {
        return 0u;
    }
    for (i = 0u; text[i] >= '0' && text[i] <= '9'; ++i) {
        const UINT32 digit = (UINT32)(text[i] - '0');
        if (value > (0xFFFFFFFFu - digit) / 10u) {
            return 0u;
        }
        value = value * 10u + digit;
    }
    return (i == 0u) ? 0u : value;
}

BOOL AudioService::AdspHealthCallback(VOID *ctx, AdspHealthSnapshot *out)
{
    AudioService *self = static_cast<AudioService *>(ctx);
    IOReturn result;

    if (self == nullptr || out == nullptr) {
        return FALSE;
    }
    if (self->hasHealthOverride_) {
        *out = self->healthOverride_;
        return TRUE;
    }
    if (self->provider_ == nullptr) {
        return FALSE;
    }
    result = self->provider_->callPlatformFunction(CROSS_PFN_ADSP_HEALTH, false,
                                                   out, nullptr, nullptr, nullptr);
    return (result == kIOReturnSuccess) ? TRUE : FALSE;
}

INT32 AudioService::GprSendCallback(VOID *ctx, const UINT8 *data, UINT32 length)
{
    AudioService *self = static_cast<AudioService *>(ctx);

    if (self == nullptr || self->gprSend_ == nullptr) {
        return -1;
    }
    return self->gprSend_(self->gprCtx_, data, length);
}

INT32 AudioService::GprReceiveCallback(VOID *ctx, UINT8 *data, UINT32 capacity,
                                       UINT32 *outLength)
{
    AudioService *self = static_cast<AudioService *>(ctx);

    if (self == nullptr || self->gprReceive_ == nullptr) {
        return 0;
    }
    return self->gprReceive_(self->gprCtx_, data, capacity, outLength);
}

INT32 AudioService::I2cTransferCallback(VOID *ctx, UINT8 addr7, const UINT8 *tx,
                                       UINT32 txLen, UINT8 *rx, UINT32 rxLen)
{
    AudioService *self = static_cast<AudioService *>(ctx);

    if (self == nullptr || self->i2cTransfer_ == nullptr) {
        return -1;
    }
    return self->i2cTransfer_(self->i2cTransferCtx_, addr7, tx, txLen, rx, rxLen);
}

void AudioService::setPresetReader(const FirmwareReader *reader)
{
    if (reader != nullptr) {
        presetReader_ = *reader;
        hasPresetReader_ = true;
    } else {
        presetReader_.context = nullptr;
        presetReader_.read = nullptr;
        presetReader_.size = nullptr;
        hasPresetReader_ = false;
    }
}

void AudioService::setPresetImage(const UINT8 *data, UINT32 bytes)
{
    if (data != nullptr && bytes != 0u) {
        presetImage_ = data;
        presetImageBytes_ = bytes;
    } else {
        presetImage_ = nullptr;
        presetImageBytes_ = 0u;
    }
}

void AudioService::setSpeakerRotationOverride(UINT32 rotation, bool enabled)
{
    hasRotationOverride_ = enabled;
    rotationOverride_ = rotation;
}

void AudioService::setAdspHealthOverride(const AdspHealthSnapshot *snapshot,
                                         bool enabled)
{
    hasHealthOverride_ = enabled;
    if (snapshot != nullptr && enabled) {
        healthOverride_ = *snapshot;
    }
}

void AudioService::setGprTransport(AudioXnuGprSendFn send,
                                   AudioXnuGprRecvFn receive, VOID *ctx)
{
    gprSend_ = send;
    gprReceive_ = receive;
    gprCtx_ = ctx;
}

void AudioService::setI2CTransferOverride(AudioAmpTransferFn transfer, VOID *ctx,
                                         bool enabled)
{
    hasI2cTransfer_ = enabled && (transfer != nullptr);
    i2cTransfer_ = enabled ? transfer : nullptr;
    i2cTransferCtx_ = ctx;
}

bool AudioService::prepareHardware()
{
    QcomRegIo io;
    UINT32 gpioCount;
    const DriverStage stage = featureGetStage(FEATURE_SW_AUDIO);

    if (stage < DRV_STAGE_INIT || maps_[0] == nullptr) {
        return false;
    }
    tlmmGpioBase_ = reinterpret_cast<volatile UINT8 *>(maps_[0]->getVirtualAddress());
    if (tlmmGpioBase_ == nullptr) {
        return false;
    }
    {
        const IOByteCount mapped = maps_[0]->getLength();
        if (mapped <= (IOByteCount)AUDIO_TLMM_GPIO_OFFSET) {
            return false;
        }
        tlmmGpioBase_ += AUDIO_TLMM_GPIO_OFFSET;
        tlmmGpioSize_ = WindowSize((IOByteCount)(mapped - AUDIO_TLMM_GPIO_OFFSET));
    }
    gpioCount = tlmmGpioSize_ / BOARD_TLMM_GPIO_STRIDE;
    if (gpioCount > BOARD_TLMM_GPIO_COUNT) {
        gpioCount = BOARD_TLMM_GPIO_COUNT;
    }
    UINT8 *ioBytes = (UINT8 *)&io;
    UINTN i;
    for (i = 0u; i < sizeof(io); ++i) {
        ioBytes[i] = 0u;
    }
    io.ctx = this;
    io.rd32 = &AudioService::TlmmReadCallback;
    io.wr32 = &AudioService::TlmmWriteCallback;
    io.udelay = nullptr;
    if (qcomTlmmInit(&tlmm_, &io, (UINT32)BOARD_TLMM_GPIO_BASE, tlmmGpioSize_,
                     gpioCount) != QCOM_OK) {
        return false;
    }
    for (i = 0u; i < ARRAY_SIZE(kBoardReservedGpios); ++i) {
        (VOID)qcomTlmmReserve(&tlmm_, kBoardReservedGpios[i]);
    }
    if (qcomBitI2cBindTlmm(&i2c_, &i2cTlmmCtx_, &tlmm_,
                           AUDIO_I2C_SDA_GPIO, AUDIO_I2C_SCL_GPIO,
                           &AudioService::DelayUsCallback, this,
                           0u, 0u, 0u) != QCOM_OK) {
        return false;
    }
    hardwarePrepared_ = true;
    return true;
}

bool AudioService::start(IOService *provider)
{
    const DriverStage stage = featureGetStage(FEATURE_SW_AUDIO);
    AudioPlatformOps ops;

    if (provider == nullptr) {
        return false;
    }
    if (stage == DRV_STAGE_INERT) {
        return false; /* never map at stage 0, even if start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    provider_ = provider;
    releaseMaps();
    hardwarePrepared_ = false;

    if (!mapWindow(provider, AUDIO_WIN_TLMM, AUDIO_MIN_TLMM_WINDOW, &maps_[AUDIO_WIN_TLMM]) ||
        !mapWindow(provider, AUDIO_WIN_APPS_SMMU, AUDIO_MIN_SMMU_WINDOW,
                   &maps_[AUDIO_WIN_APPS_SMMU])) {
        stop(provider);
        return false;
    }
    if (stage >= DRV_STAGE_INIT) {
        /* Mapped at stage 2/3; the driver still refuses to read them until PRM
         * clocks are confirmed. Stage 1 never maps these windows. */
        if (!mapWindow(provider, AUDIO_WIN_VA_MACRO, AUDIO_MIN_VA_WINDOW,
                       &maps_[AUDIO_WIN_VA_MACRO]) ||
            !mapWindow(provider, AUDIO_WIN_LPI_TLMM, AUDIO_MIN_LPI_WINDOW,
                       &maps_[AUDIO_WIN_LPI_TLMM])) {
            stop(provider);
            return false;
        }
    }

    UINT8 *opBytes = (UINT8 *)&ops;
    UINTN oi;
    for (oi = 0u; oi < sizeof(ops); ++oi) {
        opBytes[oi] = 0u;
    }
    ops.ctx = this;
    ops.mmio.tlmmBase = reinterpret_cast<volatile UINT8 *>(maps_[AUDIO_WIN_TLMM]->getVirtualAddress());
    ops.mmio.tlmmSize = WindowSize(maps_[AUDIO_WIN_TLMM]->getLength());
    ops.mmio.smmuBase = reinterpret_cast<volatile UINT8 *>(maps_[AUDIO_WIN_APPS_SMMU]->getVirtualAddress());
    ops.mmio.smmuSize = WindowSize(maps_[AUDIO_WIN_APPS_SMMU]->getLength());
    if (maps_[AUDIO_WIN_VA_MACRO] != nullptr) {
        ops.mmio.vaMacroBase = reinterpret_cast<volatile UINT8 *>(maps_[AUDIO_WIN_VA_MACRO]->getVirtualAddress());
        ops.mmio.vaMacroSize = WindowSize(maps_[AUDIO_WIN_VA_MACRO]->getLength());
    }
    if (maps_[AUDIO_WIN_LPI_TLMM] != nullptr) {
        ops.mmio.lpiTlmmBase = reinterpret_cast<volatile UINT8 *>(maps_[AUDIO_WIN_LPI_TLMM]->getVirtualAddress());
        ops.mmio.lpiTlmmSize = WindowSize(maps_[AUDIO_WIN_LPI_TLMM]->getLength());
    }
    ops.delayUs = &AudioService::DelayUsCallback;
    ops.delayMs = &AudioService::DelayMsCallback;
    ops.nowUs = &AudioService::NowUsCallback;
    ops.loadPreset = &AudioService::LoadPresetCallback;
    ops.speakerRotation = &AudioService::SpeakerRotationCallback;
    ops.adspHealth = &AudioService::AdspHealthCallback;
    if (stage >= DRV_STAGE_INIT) {
        if (!prepareHardware()) {
            stop(provider);
            return false;
        }
        if (hasI2cTransfer_) {
            ops.i2cTransfer = &AudioService::I2cTransferCallback;
        } else {
            ops.i2cBus = &i2c_;
        }
        ops.resetSet = &AudioService::ResetSetCallback;
    }
    if (gprSend_ != nullptr) {
        ops.gprSend = &AudioService::GprSendCallback;
    }
    if (gprReceive_ != nullptr) {
        ops.gprReceive = &AudioService::GprReceiveCallback;
    }

    audio_bind_ops(&ops);
    if (!audio_init()) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishState();

    if (stage >= DRV_STAGE_INIT) {
        workLoop_ = getWorkLoop();
        pollTimer_ = IOTimerEventSource::timerEventSource(
            this, &AudioService::PollTimerFired);
        if (workLoop_ == nullptr || pollTimer_ == nullptr ||
            workLoop_->addEventSource(pollTimer_) != kIOReturnSuccess) {
            stop(provider);
            return false;
        }
        (void)pollTimer_->setTimeoutMS(kPollIntervalMs);
    }
    registerService();
    return true;
}

void AudioService::stop(IOService *provider)
{
    teardownTimer();
    audio_fail_safe();
    audio_reset();
    hardwarePrepared_ = false;
    provider_ = nullptr;
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

void AudioService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    AudioService *self = OSDynamicCast(AudioService, owner);

    if (self == nullptr || !self->started_) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_ &&
        audio_stage() >= DRV_STAGE_INIT) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

bool AudioService::pollNow()
{
    const BOOL ok = audio_poll();

    if (started_) {
        publishState();
    }
    return (ok != (BOOL)0) ? true : false;
}

void AudioService::refreshProperties()
{
    if (started_) {
        publishState();
    }
}

bool AudioService::publishNumber(const char *key, UINT32 value)
{
    OSNumber *number;
    bool ok;

    if (key == nullptr) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    ok = setProperty(key, number);
    number->release();
    return ok;
}

void AudioService::publishState()
{
    AudioDriverStatus status;

    if (!audio_get_status(&status)) {
        return;
    }
    (void)publishNumber(CROSS_PROP_AUDIO_ACTIVE, status.active ? 1u : 0u);
    (void)publishNumber("piano-audio-stage", status.stage);
    (void)publishNumber("piano-audio-health", status.adspHealthUsable ? 1u : 0u);
    (void)publishNumber("piano-audio-fault", status.faultLatched ? 1u : 0u);
    (void)publishNumber("piano-audio-tone", status.toneEnabled ? 1u : 0u);
    (void)publishNumber("piano-audio-spf", status.spfReady ? 1u : 0u);
    (void)publishNumber("piano-audio-amps", status.ampPresentMask);
    (void)publishNumber("piano-audio-preset", status.presetLoaded ? 1u : 0u);
    (void)publishNumber("piano-audio-rotation", status.rotation);
    (void)publishNumber("piano-audio-gain", status.plan.gain);
    (void)publishNumber("piano-audio-ceiling", status.plan.ceilingDb);
    (void)publishNumber("piano-audio-dsp-commands", status.dspCommands);
}
