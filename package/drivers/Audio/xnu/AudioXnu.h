/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioXnu.h — XNU IOService wrapper for the L3 audio driver.
 *
 * Matches BoardNub "xiaomi,piano-audio" with four MMIO windows (BootstrapDevices.def):
 *   [0] main TLMM 0x0F000000 + 0x202000
 *   [1] Apps SMMU 0x15000000 + 0x100000
 *   [2] VA macro 0x07660000 + 0x2000
 *   [3] LPI TLMM 0x07760000 + 0x20000
 *
 * Stage 0 INERT maps nothing. Stage 1 maps windows [0..1] only (the VA macro / LPI
 * TLMM windows are mapped at stage 2/3 and the driver refuses to read them until PRM
 * clocks are confirmed). Queries CROSS_PFN_ADSP_HEALTH (via the provider's
 * callPlatformFunction) and CROSS_PROP_SPEAKER_ROTATION, and publishes
 * CROSS_PROP_AUDIO_ACTIVE. Compiles against both the real Kernel.framework and
 * scripts/piano/mock_xnu; never calls unregisterService() or removeProperty().
 */
#pragma once
#ifndef AUDIO_XNU_H
#define AUDIO_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#include "types.h"
#include "fs/FirmwareLoader.h"
#include "../AudioDriver.h"
#include "pinctrl/QcomBitI2c.h"
#include "pinctrl/QcomTlmm.h"

typedef INT32 (*AudioXnuGprSendFn)(VOID *ctx, const UINT8 *data, UINT32 length);
typedef INT32 (*AudioXnuGprRecvFn)(VOID *ctx, UINT8 *data, UINT32 capacity,
                                   UINT32 *outLength);

class AudioService : public IOService {
    OSDeclareDefaultStructors(AudioService)

public:
    static constexpr UINT32 kWindowCount = AUDIO_WIN_COUNT;
    static constexpr UINT32 kPollIntervalMs = 100u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Integration / host-test injection (all optional). */
    void setPresetReader(const FirmwareReader *reader);
    void setPresetImage(const UINT8 *data, UINT32 bytes);
    void setSpeakerRotationOverride(UINT32 rotation, bool enabled);
    void setAdspHealthOverride(const AdspHealthSnapshot *snapshot, bool enabled);
    void setGprTransport(AudioXnuGprSendFn send, AudioXnuGprRecvFn receive, VOID *ctx);
    void setI2CTransferOverride(AudioAmpTransferFn transfer, VOID *ctx, bool enabled);

    bool pollNow();
    void refreshProperties();
    IOTimerEventSource *pollTimer() const { return pollTimer_; }

private:
    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);

    bool windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize);
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();
    bool prepareHardware();
    void clearInjected();

    static UINT32 TlmmReadCallback(VOID *ctx, UINT32 offset);
    static VOID   TlmmWriteCallback(VOID *ctx, UINT32 offset, UINT32 value);
    static VOID   DelayUsCallback(VOID *ctx, UINT32 us);
    static VOID   DelayMsCallback(VOID *ctx, UINT32 ms);
    static UINT64 NowUsCallback(VOID *ctx);
    static INT32  ResetSetCallback(VOID *ctx, UINT32 slot, BOOL release);
    static INT32  LoadPresetCallback(VOID *ctx, const CHAR8 *path, UINT8 *buffer,
                                     UINT32 capacity, UINT32 *outSize);
    static UINT32 SpeakerRotationCallback(VOID *ctx);
    static BOOL   AdspHealthCallback(VOID *ctx, AdspHealthSnapshot *out);
    static INT32  GprSendCallback(VOID *ctx, const UINT8 *data, UINT32 length);
    static INT32  GprReceiveCallback(VOID *ctx, UINT8 *data, UINT32 capacity,
                                     UINT32 *outLength);
    static INT32  I2cTransferCallback(VOID *ctx, UINT8 addr7, const UINT8 *tx,
                                      UINT32 txLen, UINT8 *rx, UINT32 rxLen);

    IOMemoryMap        *maps_[kWindowCount];
    IOWorkLoop         *workLoop_;
    IOTimerEventSource *pollTimer_;
    IOService          *provider_;
    bool                started_;
    bool                hardwarePrepared_;

    /* QcomTlmm view starts at the GPIO control block (0x0F100000). */
    volatile UINT8     *tlmmGpioBase_;
    UINT32              tlmmGpioSize_;
    QcomTlmm            tlmm_;
    QcomBitI2c          i2c_;
    QcomBitI2cTlmmCtx   i2cTlmmCtx_;

    FirmwareReader      presetReader_;
    bool                hasPresetReader_;
    const UINT8        *presetImage_;
    UINT32              presetImageBytes_;

    bool                hasRotationOverride_;
    UINT32              rotationOverride_;
    bool                hasHealthOverride_;
    AdspHealthSnapshot  healthOverride_;

    AudioXnuGprSendFn   gprSend_;
    AudioXnuGprRecvFn   gprReceive_;
    VOID               *gprCtx_;
    AudioAmpTransferFn  i2cTransfer_;
    VOID               *i2cTransferCtx_;
    bool                hasI2cTransfer_;
};

#endif /* AUDIO_XNU_H */
