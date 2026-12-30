/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* audio_xnu_test.cpp — host ASan/UBSan tests for xnu/AudioXnu.cpp against mock_xnu.
 *
 * Stage 0: zero maps. Stage 1: maps only [0..1] (TLMM + Apps SMMU), no timer. Stage
 * 2/3: four windows, provider CROSS_PFN_ADSP_HEALTH / CROSS_PROP_SPEAKER_ROTATION
 * queries, firmware reader preset, CROSS_PROP_AUDIO_ACTIVE publication, a health
 * fault that runs the fail-safe and sends no more DSP packets, and reset-low pads.
 */
#include "types.h"
#include "BootArgsContract.h"
#include "AdspContract.h"
#include "CrossDriverContract.h"
#include "fs/FirmwareLoader.h"
#include "AudioAmps.h"
#include "AudioReach.h"
#include "AudioDriver.h"
#include "xnu/AudioXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSContainers.h>
#include <cstdio>
#include <cstring>

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

/* ---- fake amplifier bus (same register model as audio_test.cpp) ----------------------- */
struct FakeAmpRegs {
    UINT16 regs[256];
    UINT32 writes;
    UINT32 dacMuteWrites;
    UINT32 pwrDownWrites;
};

struct FakeBus {
    FakeAmpRegs amp[4];
};

static INT32 AmpIndexForAddress(UINT8 address)
{
    for (UINT32 i = 0u; i < AUDIO_AMP_COUNT; ++i) {
        if (kAudioHwAmps[i].address == address) {
            return (INT32)i;
        }
    }
    return -1;
}

static void FakeBusInit(FakeBus *bus)
{
    std::memset(bus, 0, sizeof(*bus));
    for (UINT32 i = 0u; i < AUDIO_AMP_COUNT; ++i) {
        FakeAmpRegs *a = &bus->amp[i];
        a->regs[AUDIO_AMP_REG_DEVID] = AUDIO_AMP_DEVID_VALUE;
        a->regs[AUDIO_AMP_REG_REVID] = 0x0001u;
        a->regs[AUDIO_AMP_REG_CHIPINI] = 0x0003u;
        a->regs[AUDIO_AMP_REG_PWRCTRL] = AUDIO_AMP_PWRCTRL_PWDN;
        a->regs[AUDIO_AMP_REG_DACCTRL] = AUDIO_AMP_DACCTRL_MUTE;
    }
}

static INT32 FakeTransfer(VOID *ctx, UINT8 addr7, const UINT8 *tx, UINT32 txLen,
                          UINT8 *rx, UINT32 rxLen)
{
    FakeBus *bus = (FakeBus *)ctx;
    const INT32 slot = AmpIndexForAddress(addr7);
    FakeAmpRegs *a;

    if (bus == nullptr || slot < 0) {
        return -1;
    }
    a = &bus->amp[slot];
    if (txLen == 1u && rxLen == 2u && rx != nullptr) {
        const UINT16 v = a->regs[tx[0]];
        rx[0] = (UINT8)(v >> 8);
        rx[1] = (UINT8)(v & 0xFFu);
        return 0;
    }
    if (txLen == 3u && rxLen == 0u) {
        const UINT8 reg = tx[0];
        const UINT16 value = (UINT16)(((UINT16)tx[1] << 8) | (UINT16)tx[2]);
        a->regs[reg] = value;
        a->writes++;
        if (reg == AUDIO_AMP_REG_DACCTRL && (value & AUDIO_AMP_DACCTRL_MUTE_BIT) != 0u) {
            a->dacMuteWrites++;
        }
        if (reg == AUDIO_AMP_REG_PWRCTRL && (value & AUDIO_AMP_PWRCTRL_PWDN) != 0u) {
            a->pwrDownWrites++;
        }
        return 0;
    }
    return -1;
}

/* ---- synthetic runtime preset --------------------------------------------------------- */
static UINT8 gPreset[512];
static UINT32 gPresetSize = 0u;

static void PutLe16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
}

static UINT32 BuildPreset(UINT8 *out)
{
    const UINT32 header = 28u;
    const UINT32 descriptors = 4u;
    const UINT32 blockSize = 80u;
    const UINT32 size = header + 4u * descriptors + blockSize * 4u;
    UINT32 i;

    std::memset(out, 0, size);
    PutLe16(out + AUDIO_PRESET_SIZE_AT, size);
    PutLe16(out + AUDIO_PRESET_COUNT_AT, descriptors);
    for (i = 0u; i < 4u; ++i) {
        const UINT32 blockAt = header + 4u * descriptors + blockSize * i;
        UINT8 *b = out + blockAt;

        PutLe16(out + header + 4u * i, blockAt);
        PutLe16(out + header + 4u * i + 2u, AUDIO_PRESET_DESC_BLOCK);
        PutLe16(b + AUDIO_PRESET_BLOCK_VERSION_AT, 0x8001u);
        PutLe16(b + AUDIO_PRESET_BLOCK_LISTS_AT, 3u);
        PutLe16(b + AUDIO_PRESET_BLOCK_ADDRESS_AT, kAudioHwAmps[i].address);
        PutLe16(b + AUDIO_PRESET_BLOCK_TYPE_AT, 0x2900u);
        PutLe16(b + 40u, 12u); PutLe16(b + 42u, AUDIO_PRESET_LIST_SPEAKER);
        PutLe16(b + 44u, 18u); PutLe16(b + 46u, AUDIO_PRESET_LIST_COMMON);
        PutLe16(b + 48u, 32u); PutLe16(b + 50u, AUDIO_PRESET_LIST_SCENES);
        PutLe16(b + 52u, 2u); PutLe16(b + 54u, 0x0000u); PutLe16(b + 56u, 0x0010u);
        PutLe16(b + 58u, 3u);
        PutLe16(b + 60u, 0xF016u); PutLe16(b + 62u, 0xFF00u);
        PutLe16(b + 64u, 0xF010u); PutLe16(b + 66u, 0x0000u);
        PutLe16(b + 68u, 0xF030u); PutLe16(b + 70u, 0x0210u);
        PutLe16(b + 72u, 1u);
        PutLe16(b + 74u, AUDIO_PRESET_SCENE_MUSIC);
        PutLe16(b + 76u, 0x7816u);
        PutLe16(b + 78u, 0x00E0u);
    }
    PutLe16(out + AUDIO_PRESET_CRC_AT,
            audioPresetCrc16(out + AUDIO_PRESET_COUNT_AT, size - AUDIO_PRESET_COUNT_AT));
    return size;
}

/* ---- fake provider implementing CROSS_PFN_ADSP_HEALTH -------------------------------- */
class FakeHealthProvider : public IOService {
public:
    AdspHealthSnapshot snapshot = {};
    bool available = true;

    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        if (functionName != nullptr &&
            std::strcmp(functionName, CROSS_PFN_ADSP_HEALTH) == 0) {
            if (!available || param1 == nullptr) {
                return kIOReturnNotReady;
            }
            *(AdspHealthSnapshot *)param1 = snapshot;
            return kIOReturnSuccess;
        }
        return IOService::callPlatformFunction(functionName, waitForFunction, param1,
                                               param2, param3, param4);
    }

    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        if (functionName == nullptr) {
            return kIOReturnBadArgument;
        }
        return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction,
                                    param1, param2, param3, param4);
    }
};

/* ---- fake SPF transport --------------------------------------------------------------- */
struct GprEnv {
    UINT32 sends;
    BOOL autoReply;
    UINT8 queue[4][64];
    UINT32 queueLen[4];
    UINT32 queueHead;
    UINT32 queueTail;
};

static INT32 GprSendCb(VOID *ctx, const UINT8 *data, UINT32 length)
{
    GprEnv *env = (GprEnv *)ctx;

    env->sends++;
    if (env->autoReply != (BOOL)0) {
        QcomGprPacket request;
        QcomGprPacket answer;
        UINT8 payload[4] = { 1u, 0u, 0u, 0u };
        UINT8 *zp = (UINT8 *)&answer;
        UINTN z;
        UINT32 len;

        if (qcomGprDecode(data, length, &request) != QcomGprOk) {
            return -1;
        }
        for (z = 0u; z < sizeof(answer); ++z) {
            zp[z] = 0u;
        }
        answer.version = QCOM_GPR_VERSION;
        answer.headerBytes = QCOM_GPR_HEADER_BYTES;
        answer.size = QCOM_GPR_HEADER_BYTES + 4u;
        answer.dstDomain = QCOM_GPR_DOMAIN_APPS;
        answer.srcDomain = QCOM_GPR_DOMAIN_ADSP;
        answer.srcPort = request.dstPort;
        answer.dstPort = request.srcPort;
        answer.token = request.token;
        answer.opcode = QCOM_GPR_OP_APM_SPF_STATE;
        len = qcomGprEncode(env->queue[env->queueTail % 4u], 64u, &answer, payload, 4u);
        if (len == 0u) {
            return -1;
        }
        env->queueLen[env->queueTail % 4u] = len;
        env->queueTail++;
    }
    return 0;
}

static INT32 GprRecvCb(VOID *ctx, UINT8 *data, UINT32 capacity, UINT32 *outLength)
{
    GprEnv *env = (GprEnv *)ctx;
    UINT32 idx;

    if (env->queueHead == env->queueTail) {
        return 0;
    }
    idx = env->queueHead % 4u;
    if (env->queueLen[idx] > capacity) {
        return -1;
    }
    for (UINT32 i = 0u; i < env->queueLen[idx]; ++i) {
        data[i] = env->queue[idx][i];
    }
    *outLength = env->queueLen[idx];
    env->queueHead++;
    return 1;
}

/* ---- fake MMIO windows ---------------------------------------------------------------- */
static UINT8 gTlmm[AUDIO_WIN_TLMM_SIZE];
static UINT8 gSmmu[AUDIO_WIN_SMMU_SIZE];
static UINT8 gVa[AUDIO_WIN_VA_MACRO_SIZE];
static UINT8 gLpi[AUDIO_WIN_LPI_TLMM_SIZE];

static void AddWindow(IOService *provider, UINT32 index, void *buffer, UINT32 bytes,
                      UINT64 phys)
{
    IODeviceMemory *m = IODeviceMemory::withBuffer(buffer, (IOByteCount)bytes,
                                                   (IOPhysicalAddress)phys);
    provider->mockAddDeviceMemory(index, m);
    m->release();
}

static void SeedWindows(void)
{
    std::memset(gTlmm, 0, sizeof(gTlmm));
    std::memset(gSmmu, 0, sizeof(gSmmu));
    std::memset(gVa, 0, sizeof(gVa));
    std::memset(gLpi, 0, sizeof(gLpi));
    {
        UINT32 v = 8u;
        std::memcpy(gSmmu + AUDIO_SMMU_REG_IDR0, &v, 4u);
        v = 0x12345678u;
        std::memcpy(gSmmu + AUDIO_SMMU_REG_IDR1, &v, 4u);
        v = AUDIO_SMMU_SMR_VALID | (UINT32)AUDIO_SMMU_SID_A |
            ((UINT32)AUDIO_SMMU_MASK_A << AUDIO_SMMU_SMR_MASK_SHIFT);
        std::memcpy(gSmmu + AUDIO_SMMU_REG_SMR_BASE, &v, 4u);
        v = AUDIO_SMMU_SMR_VALID | (UINT32)AUDIO_SMMU_SID_B |
            ((UINT32)AUDIO_SMMU_MASK_B << AUDIO_SMMU_SMR_MASK_SHIFT);
        std::memcpy(gSmmu + AUDIO_SMMU_REG_SMR_BASE + 4u, &v, 4u);
    }
}

static void AddSurveyWindows(IOService *provider)
{
    AddWindow(provider, AUDIO_WIN_TLMM, gTlmm, (UINT32)sizeof(gTlmm),
              AUDIO_WIN_TLMM_BASE);
    AddWindow(provider, AUDIO_WIN_APPS_SMMU, gSmmu, (UINT32)sizeof(gSmmu),
              AUDIO_WIN_SMMU_BASE);
}

static void AddAllWindows(IOService *provider)
{
    AddSurveyWindows(provider);
    AddWindow(provider, AUDIO_WIN_VA_MACRO, gVa, (UINT32)sizeof(gVa),
              AUDIO_WIN_VA_MACRO_BASE);
    AddWindow(provider, AUDIO_WIN_LPI_TLMM, gLpi, (UINT32)sizeof(gLpi),
              AUDIO_WIN_LPI_TLMM_BASE);
}

static UINT32 PropU32(IOService *svc, const char *key, BOOL *found)
{
    OSObject *obj = svc->getProperty(key);
    OSNumber *num = (obj != nullptr) ? OSDynamicCast(OSNumber, obj) : nullptr;

    if (found != nullptr) {
        *found = (num != nullptr) ? TRUE : FALSE;
    }
    return (num != nullptr) ? (UINT32)num->unsigned32BitValue() : 0u;
}

static BOOL ResetPadLow(UINT32 gpio)
{
    const UINT32 off = AUDIO_TLMM_GPIO_OFFSET + gpio * BOARD_TLMM_GPIO_STRIDE;
    UINT32 cfg = 0u;
    UINT32 io = 0u;

    std::memcpy(&cfg, gTlmm + off, 4u);
    std::memcpy(&io, gTlmm + off + 4u, 4u);
    return ((cfg & QCOM_TLMM_OE_BIT) != 0u &&
            (io & QCOM_TLMM_IO_OUT) == 0u) ? TRUE : FALSE;
}

static void TestStage0(void)
{
    IOService provider;
    SInt32 score = 0;
    AudioService *svc;

    SeedWindows();
    AddAllWindows(&provider);
    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-audio=0", nullptr) == TRUE);
    svc = new AudioService();
    CHECK(svc != nullptr);
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->pollTimer() == nullptr);
    svc->release();
    provider.free();
}

static void TestStage1(void)
{
    IOService provider;
    SInt32 score = 0;
    AudioService *svc;
    BOOL found = FALSE;

    SeedWindows();
    AddSurveyWindows(&provider); /* no VA/LPI windows at stage 1 */
    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-audio=1", nullptr) == TRUE);
    svc = new AudioService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 2u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(PropU32(svc, CROSS_PROP_AUDIO_ACTIVE, &found) == 0u && found == TRUE);
    CHECK(PropU32(svc, "piano-audio-stage", &found) == 1u && found == TRUE);
    CHECK(PropU32(svc, "piano-audio-health", &found) == 0u && found == TRUE);
    CHECK(PropU32(svc, "piano-audio-dsp-commands", &found) == 0u && found == TRUE);
    CHECK(PropU32(svc, "piano-audio-amps", &found) == 0u && found == TRUE);
    svc->refreshProperties();
    svc->stop(&provider);
    CHECK(audio_stage() == DRV_STAGE_INERT);
    CHECK(svc->pollTimer() == nullptr);
    svc->release();
    provider.free();
}

static void TestStage2HealthUnavailable(void)
{
    FakeHealthProvider provider;
    AudioService *svc;

    SeedWindows();
    AddAllWindows(&provider);
    provider.available = false;
    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-audio=2", nullptr) == TRUE);
    svc = new AudioService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 4u);
    CHECK(PropU32(svc, CROSS_PROP_AUDIO_ACTIVE, nullptr) == 0u);
    CHECK(PropU32(svc, "piano-audio-fault", nullptr) == 1u);
    CHECK(PropU32(svc, "piano-audio-health", nullptr) == 0u);
    CHECK(PropU32(svc, "piano-audio-dsp-commands", nullptr) == 0u);
    for (UINT32 s = 0u; s < AUDIO_AMP_COUNT; ++s) {
        CHECK(ResetPadLow(kAudioHwAmps[s].resetGpio) != (BOOL)0);
    }
    svc->stop(&provider);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(audio_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void TestStage3ActiveAndFault(void)
{
    FakeHealthProvider provider;
    AudioService *svc;
    FakeBus bus;
    GprEnv gpr;
    FirmwareMemCtx memCtx;
    FirmwareMemEntry memEntry;
    FirmwareReader reader;
    UINT32 muteBefore[4];
    UINT32 powerBefore[4];

    SeedWindows();
    AddAllWindows(&provider);
    FakeBusInit(&bus);
    std::memset(&gpr, 0, sizeof(gpr));
    gpr.autoReply = (BOOL)1;

    provider.snapshot.version = ADSP_CONTRACT_VERSION;
    provider.snapshot.stage = 3;
    provider.snapshot.dspUp = TRUE;
    provider.snapshot.fatal = FALSE;
    provider.snapshot.fatalReports = 0u;
    provider.snapshot.linkGeneration = 9u;
    provider.available = true;
    {
        OSNumber *rotation = OSNumber::withNumber(180u, 32u);
        CHECK(rotation != nullptr);
        CHECK(provider.setProperty(CROSS_PROP_SPEAKER_ROTATION, rotation) == true);
        rotation->release();
    }

    gPresetSize = BuildPreset(gPreset);
    std::memset(&memCtx, 0, sizeof(memCtx));
    std::memset(&memEntry, 0, sizeof(memEntry));
    memEntry.name = AUDIO_AMP_PRESET_PATH;
    memEntry.data = gPreset;
    memEntry.size = gPresetSize;
    fwLoaderMemInit(&reader, &memCtx, &memEntry, 1u);

    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-audio=3 piano-audio-tone=1 piano-audio-gain=192 "
                            "piano-audio-ceiling=60", nullptr) == TRUE);
    svc = new AudioService();
    CHECK(svc->init() == true);
    svc->setPresetReader(&reader);
    svc->setI2CTransferOverride(&FakeTransfer, &bus, true);
    svc->setGprTransport(&GprSendCb, &GprRecvCb, &gpr);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 4u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() != nullptr && svc->pollTimer()->mockIsArmed() == true);
    {
        BOOL found = FALSE;
        CHECK(PropU32(svc, "piano-audio-stage", &found) == 3u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-health", &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-fault", &found) == 0u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-tone", &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-amps", &found) == 0x0Fu && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-preset", &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-rotation", &found) == 180u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-gain", &found) == 192u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-ceiling", &found) == 60u && found == TRUE);
        CHECK(PropU32(svc, CROSS_PROP_AUDIO_ACTIVE, &found) == 0u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-spf", &found) == 0u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-dsp-commands", &found) == 1u && found == TRUE);
    }
    CHECK(gpr.sends == 1u);
    CHECK(svc->pollNow() == true);
    {
        BOOL found = FALSE;
        CHECK(PropU32(svc, "piano-audio-spf", &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, CROSS_PROP_AUDIO_ACTIVE, &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-dsp-commands", &found) == 1u && found == TRUE);
    }
    for (UINT32 s = 0u; s < AUDIO_AMP_COUNT; ++s) {
        muteBefore[s] = bus.amp[s].dacMuteWrites;
        powerBefore[s] = bus.amp[s].pwrDownWrites;
    }

    /* Provider health turns unhealthy: fail-closed, zero further DSP sends. */
    provider.snapshot.dspUp = FALSE;
    CHECK(svc->pollNow() == false);
    {
        BOOL found = FALSE;
        CHECK(PropU32(svc, CROSS_PROP_AUDIO_ACTIVE, &found) == 0u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-fault", &found) == 1u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-health", &found) == 0u && found == TRUE);
        CHECK(PropU32(svc, "piano-audio-dsp-commands", &found) == 1u && found == TRUE);
    }
    CHECK(gpr.sends == 1u);
    for (UINT32 s = 0u; s < AUDIO_AMP_COUNT; ++s) {
        CHECK(bus.amp[s].dacMuteWrites == muteBefore[s] + 1u);
        CHECK(bus.amp[s].pwrDownWrites == powerBefore[s] + 1u);
        CHECK(ResetPadLow(kAudioHwAmps[s].resetGpio) != (BOOL)0);
    }
    CHECK(svc->pollNow() == false);
    CHECK(gpr.sends == 1u);

    svc->stop(&provider);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(audio_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

int main(void)
{
    TestStage0();
    TestStage1();
    TestStage2HealthUnavailable();
    TestStage3ActiveAndFault();

    std::printf("PASS: %d checks\n", gChecks);
    if (gFailures != 0) {
        std::printf("FAILURES: %d\n", gFailures);
        return 1;
    }
    return 0;
}
