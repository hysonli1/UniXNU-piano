/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* audio_test.cpp — host tests for package/drivers/Audio (portable C++20 driver).
 *
 * Covers: FS19xx register codec over injected QcomBitI2c-style transfer ops, DEVID
 * probe, safe preset application/filter, fail-closed sequence, AudioReach sequencer
 * reverse-order unwind (including a failing undo), speaker rotation mapping, limiter
 * gain/ceiling clamping, DSP DMA slice bounds, stage 0/1/2/3 driver behaviour, the
 * PRM-gated VA/LPI access, ADSP health latch with zero subsequent DSP sends, and
 * the bounded 128-entry ledger wrap-around.
 */
#include "types.h"
#include "BootArgsContract.h"
#include "AdspContract.h"
#include "CrossDriverContract.h"
#include "AudioAmps.h"
#include "AudioReach.h"
#include "AudioDriver.h"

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

/* ---- fake amplifier register model ---------------------------------------------------- */
struct FakeAmpRegs {
    UINT16 regs[256];
    UINT32 writes;
    UINT32 reads;
    UINT32 dacMuteWrites;
    UINT32 pwrDownWrites;
    UINT32 volWrites;
};

struct FakeBus {
    FakeAmpRegs amp[4];
    BOOL nackSoftReset;
};

struct FakeReset {
    BOOL low[4];
    UINT32 lowCount[4];
    UINT32 highCount[4];
    INT32 failSlot;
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
        a->reads++;
        return 0;
    }
    if (txLen == 3u && rxLen == 0u) {
        const UINT8 reg = tx[0];
        const UINT16 value = (UINT16)(((UINT16)tx[1] << 8) | (UINT16)tx[2]);
        if (bus->nackSoftReset != (BOOL)0 && reg == AUDIO_AMP_REG_PWRCTRL &&
            value == AUDIO_AMP_PWRCTRL_I2CR) {
            return -1; /* the FS19xx soft-reset write is NACKed by design */
        }
        a->regs[reg] = value;
        a->writes++;
        if (reg == AUDIO_AMP_REG_DACCTRL && (value & AUDIO_AMP_DACCTRL_MUTE_BIT) != 0u) {
            a->dacMuteWrites++;
        }
        if (reg == AUDIO_AMP_REG_PWRCTRL && (value & AUDIO_AMP_PWRCTRL_PWDN) != 0u) {
            a->pwrDownWrites++;
        }
        if (reg == AUDIO_AMP_REG_VOLCTRL) {
            a->volWrites++;
        }
        return 0;
    }
    return -1;
}

static INT32 FakeResetSet(VOID *ctx, UINT32 slot, BOOL release)
{
    FakeReset *reset = (FakeReset *)ctx;

    if (reset == nullptr || slot >= AUDIO_AMP_COUNT || (INT32)slot == reset->failSlot) {
        return -1;
    }
    reset->low[slot] = (release == (BOOL)0) ? (BOOL)1 : (BOOL)0;
    if (release != (BOOL)0) {
        reset->highCount[slot]++;
    } else {
        reset->lowCount[slot]++;
    }
    return 0;
}

static VOID FakeDelayMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    (VOID)ms;
}

/* ---- fake platform --------------------------------------------------------------- */
struct TestEnv {
    FakeBus bus;
    FakeReset reset;
    AdspHealthSnapshot health;
    BOOL healthOk;
    UINT32 rotation;
    const UINT8 *preset;
    UINT32 presetSize;
    BOOL presetMissing;
    BOOL enableGpr;
    BOOL autoSpfReply;
    UINT32 gprSends;
    UINT32 gprRejects;
    UINT8 queue[4][64];
    UINT32 queueLen[4];
    UINT32 queueHead;
    UINT32 queueTail;
    UINT64 nowUs;
};

static UINT8 gTlmm[AUDIO_WIN_TLMM_SIZE];
static UINT8 gSmmu[AUDIO_WIN_SMMU_SIZE];
static UINT8 gVa[AUDIO_WIN_VA_MACRO_SIZE];
static UINT8 gLpi[AUDIO_WIN_LPI_TLMM_SIZE];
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
        /* descriptors: speaker (offset 12), common (18), scenes (32) */
        PutLe16(b + 40u, 12u); PutLe16(b + 42u, AUDIO_PRESET_LIST_SPEAKER);
        PutLe16(b + 44u, 18u); PutLe16(b + 46u, AUDIO_PRESET_LIST_COMMON);
        PutLe16(b + 48u, 32u); PutLe16(b + 50u, AUDIO_PRESET_LIST_SCENES);
        /* speaker info: count 2, word 1 is the temperature coefficient */
        PutLe16(b + 52u, 2u); PutLe16(b + 54u, 0x0000u); PutLe16(b + 56u, 0x0010u);
        /* common: count 3, three {unit, value} units */
        PutLe16(b + 58u, 3u);
        PutLe16(b + 60u, 0xF016u); PutLe16(b + 62u, 0xFF00u); /* VOLCTRL: cap to 192 */
        PutLe16(b + 64u, 0xF010u); PutLe16(b + 66u, 0x0000u); /* PWRCTRL: force PWDN */
        PutLe16(b + 68u, 0xF030u); PutLe16(b + 70u, 0x0210u); /* DACCTRL: force mute */
        /* music scene: VOLCTRL bits 15:8 = 0xE0, capped by the filter */
        PutLe16(b + 72u, 1u);
        PutLe16(b + 74u, AUDIO_PRESET_SCENE_MUSIC);
        PutLe16(b + 76u, 0x7816u);
        PutLe16(b + 78u, 0x00E0u);
    }
    PutLe16(out + AUDIO_PRESET_CRC_AT,
            audioPresetCrc16(out + AUDIO_PRESET_COUNT_AT, size - AUDIO_PRESET_COUNT_AT));
    return size;
}

static INT32 TestI2cCb(VOID *ctx, UINT8 addr, const UINT8 *tx, UINT32 txLen, UINT8 *rx,
                       UINT32 rxLen)
{
    TestEnv *env = (TestEnv *)ctx;
    return FakeTransfer(&env->bus, addr, tx, txLen, rx, rxLen);
}

static VOID TestDelayMsCb(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    (VOID)ms;
}

static INT32 TestResetCb(VOID *ctx, UINT32 slot, BOOL release)
{
    TestEnv *env = (TestEnv *)ctx;
    return FakeResetSet(&env->reset, slot, release);
}

static INT32 TestLoadPresetCb(VOID *ctx, const CHAR8 *path, UINT8 *buffer,
                              UINT32 capacity, UINT32 *outSize)
{
    TestEnv *env = (TestEnv *)ctx;

    (VOID)path;
    if (env->presetMissing != (BOOL)0 || env->preset == nullptr || env->presetSize == 0u) {
        return 1;
    }
    if (env->presetSize > capacity) {
        return -1;
    }
    for (UINT32 i = 0u; i < env->presetSize; ++i) {
        buffer[i] = env->preset[i];
    }
    *outSize = env->presetSize;
    return 0;
}

static UINT32 TestRotationCb(VOID *ctx)
{
    return ((TestEnv *)ctx)->rotation;
}

static BOOL TestHealthCb(VOID *ctx, AdspHealthSnapshot *out)
{
    TestEnv *env = (TestEnv *)ctx;

    if (env->healthOk == (BOOL)0) {
        return FALSE;
    }
    *out = env->health;
    return TRUE;
}

static INT32 TestGprSendCb(VOID *ctx, const UINT8 *data, UINT32 length)
{
    TestEnv *env = (TestEnv *)ctx;

    env->gprSends++;
    if (env->autoSpfReply != (BOOL)0) {
        QcomGprPacket request;
        QcomGprPacket answer;
        UINT8 payload[4];
        UINT32 len;

        if (qcomGprDecode(data, length, &request) != QcomGprOk) {
            return -1;
        }
        UINT8 *zp = (UINT8 *)&answer;
        UINTN z;
        for (z = 0u; z < sizeof(answer); ++z) {
            zp[z] = 0u;
        }
        payload[0] = 1u;
        payload[1] = 0u;
        payload[2] = 0u;
        payload[3] = 0u;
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

static INT32 TestGprRecvCb(VOID *ctx, UINT8 *data, UINT32 capacity, UINT32 *outLength)
{
    TestEnv *env = (TestEnv *)ctx;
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

static UINT64 TestNowUsCb(VOID *ctx)
{
    return ((TestEnv *)ctx)->nowUs;
}

static void SetupEnv(TestEnv *env, UINT8 *tlmm, UINT32 tlmmSize, UINT8 *smmu,
                     UINT32 smmuSize)
{
    std::memset(env, 0, sizeof(*env));
    FakeBusInit(&env->bus);
    env->reset.failSlot = -1;
    env->health.version = ADSP_CONTRACT_VERSION;
    env->health.stage = 3;
    env->health.dspUp = TRUE;
    env->health.fatal = FALSE;
    env->health.fatalReports = 0u;
    env->health.linkGeneration = 7u;
    env->healthOk = TRUE;
    env->preset = gPreset;
    env->presetSize = gPresetSize;
    env->nowUs = 1000000ULL;

    std::memset(tlmm, 0, tlmmSize);
    for (UINT32 i = 0u; i < AUDIO_HW_PIN_COUNT; ++i) {
        const UINT32 off = AUDIO_TLMM_GPIO_OFFSET +
                           kAudioHwPins[i].gpio * BOARD_TLMM_GPIO_STRIDE;
        UINT32 cfg = 0xA0B00000u | i;
        UINT32 io = (i & 1u) ? 1u : 0u;
        std::memcpy(tlmm + off, &cfg, 4u);
        std::memcpy(tlmm + off + 4u, &io, 4u);
    }
    std::memset(smmu, 0, smmuSize);
    {
        UINT32 v = 8u; std::memcpy(smmu + AUDIO_SMMU_REG_IDR0, &v, 4u);
        v = 0x12345678u; std::memcpy(smmu + AUDIO_SMMU_REG_IDR1, &v, 4u);
        v = 0x9ABCDEF0u; std::memcpy(smmu + AUDIO_SMMU_REG_IDR2, &v, 4u);
        v = AUDIO_SMMU_SMR_VALID | (UINT32)AUDIO_SMMU_SID_A |
            ((UINT32)AUDIO_SMMU_MASK_A << AUDIO_SMMU_SMR_MASK_SHIFT);
        std::memcpy(smmu + AUDIO_SMMU_REG_SMR_BASE + 4u * 2u, &v, 4u);
        v = 0x00000010u;
        std::memcpy(smmu + AUDIO_SMMU_REG_S2CR_BASE + 4u * 2u, &v, 4u);
        v = AUDIO_SMMU_SMR_VALID | (UINT32)AUDIO_SMMU_SID_B |
            ((UINT32)AUDIO_SMMU_MASK_B << AUDIO_SMMU_SMR_MASK_SHIFT);
        std::memcpy(smmu + AUDIO_SMMU_REG_SMR_BASE + 4u * 5u, &v, 4u);
        v = 0x00000011u;
        std::memcpy(smmu + AUDIO_SMMU_REG_S2CR_BASE + 4u * 5u, &v, 4u);
    }
}

static AudioPlatformOps MakeOps(TestEnv *env, BOOL withGpr)
{
    AudioPlatformOps ops;

    std::memset(&ops, 0, sizeof(ops));
    ops.mmio.tlmmBase = gTlmm;
    ops.mmio.tlmmSize = (UINT32)sizeof(gTlmm);
    ops.mmio.smmuBase = gSmmu;
    ops.mmio.smmuSize = (UINT32)sizeof(gSmmu);
    ops.mmio.vaMacroBase = gVa;
    ops.mmio.vaMacroSize = (UINT32)sizeof(gVa);
    ops.mmio.lpiTlmmBase = gLpi;
    ops.mmio.lpiTlmmSize = (UINT32)sizeof(gLpi);
    ops.ctx = env;
    ops.i2cTransfer = &TestI2cCb;
    ops.delayUs = nullptr;
    ops.delayMs = &TestDelayMsCb;
    ops.resetSet = &TestResetCb;
    ops.loadPreset = &TestLoadPresetCb;
    ops.speakerRotation = &TestRotationCb;
    ops.adspHealth = &TestHealthCb;
    if (withGpr != (BOOL)0) {
        ops.gprSend = &TestGprSendCb;
        ops.gprReceive = &TestGprRecvCb;
    }
    ops.nowUs = &TestNowUsCb;
    return ops;
}

static void BootStage(const char *args)
{
    (void)bootArgsStoreReset();
    CHECK(bootArgsStoreInit(args, nullptr) == TRUE);
}

static void ResetAndBind(TestEnv *env, BOOL withGpr)
{
    AudioPlatformOps ops;

    audio_reset();
    ops = MakeOps(env, withGpr);
    audio_bind_ops(&ops);
}

/* ---- tests --------------------------------------------------------------------------- */

static void TestHardwareFacts(void)
{
    CHECK(AUDIO_WCD_DISABLED == 1u);
    CHECK(AUDIO_HAS_WCD_SPEAKER_PATH == 0u);
    CHECK(AUDIO_AMP_COUNT == 4u);
    CHECK(kAudioHwAmps[0].address == 0x35u && kAudioHwAmps[0].slot == 0u);
    CHECK(kAudioHwAmps[1].address == 0x37u && kAudioHwAmps[1].slot == 1u);
    CHECK(kAudioHwAmps[2].address == 0x34u && kAudioHwAmps[2].slot == 2u);
    CHECK(kAudioHwAmps[3].address == 0x36u && kAudioHwAmps[3].slot == 3u);
    CHECK(kAudioHwAmps[0].resetGpio == 129u && kAudioHwAmps[0].irqGpio == 84u);
    CHECK(kAudioHwAmps[1].resetGpio == 108u && kAudioHwAmps[1].irqGpio == 67u);
    CHECK(kAudioHwAmps[2].resetGpio == 128u && kAudioHwAmps[2].irqGpio == 66u);
    CHECK(kAudioHwAmps[3].resetGpio == 107u && kAudioHwAmps[3].irqGpio == 81u);
    CHECK(AUDIO_AMP_DEVID_VALUE == 0x2900u);
    CHECK(AUDIO_TDM_BIT_CLOCK_HZ == 6144000u);
    CHECK(audioHwTdmBitClock() == 6144000u);
    CHECK(AUDIO_I2C_SDA_GPIO == 64u && AUDIO_I2C_SCL_GPIO == 65u);
    CHECK(AUDIO_TDM1_SCK_GPIO == 121u && AUDIO_TDM1_DATA1_GPIO == 124u);
    CHECK(AUDIO_SMMU_SID_A == 0x1001u && AUDIO_SMMU_MASK_A == 0x80u);
    CHECK(AUDIO_SMMU_SID_B == 0x1041u && AUDIO_SMMU_MASK_B == 0x20u);
    CHECK(AUDIO_HW_PIN_COUNT == 14u);
    CHECK(AUDIO_WIN_COUNT == 4u);
    CHECK(AUDIO_WIN_TLMM == 0u && AUDIO_WIN_APPS_SMMU == 1u &&
          AUDIO_WIN_VA_MACRO == 2u && AUDIO_WIN_LPI_TLMM == 3u);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE,
                                  ADSP_DSP_MEM_AUDIO_SIZE) != (BOOL)0);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE - 1ULL, 1u) == (BOOL)0);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE +
                                      ADSP_DSP_MEM_AUDIO_SIZE - 0x1000ULL,
                                  0x1000u) != (BOOL)0);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE + ADSP_DSP_MEM_AUDIO_SIZE,
                                  1u) == (BOOL)0);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE, 0u) == (BOOL)0);
    CHECK(audioReachDspRangeValid(ADSP_DSP_MEM_AUDIO_BASE,
                                  ADSP_DSP_MEM_AUDIO_SIZE + 1u) == (BOOL)0);
    CHECK(audioReachDspRangeValid(0xFFFFFFFFFFFFF000ULL, 0x2000u) == (BOOL)0);
}

static void TestAmpCodecAndGroup(void)
{
    FakeBus bus;
    FakeReset reset;
    AudioAmpsIo io;
    AudioAmpBus ampBus;
    AudioAmps amps;
    UINT16 value = 0u;

    std::memset(&reset, 0, sizeof(reset));
    reset.failSlot = -1;
    FakeBusInit(&bus);
    bus.nackSoftReset = (BOOL)1;

    std::memset(&io, 0, sizeof(io));
    io.ctx = &reset;
    io.resetSet = &FakeResetSet;
    io.delayMs = &FakeDelayMs;

    CHECK(audioAmpBusInit(&ampBus, &FakeTransfer, nullptr, &bus) == AUDIO_AMP_OK);
    audioAmpsInit(&amps, &io, &ampBus);
    CHECK(amps.initialized != (BOOL)0);
    CHECK(audioAmpAddress(0u) == 0x35u && audioAmpAddress(1u) == 0x37u);
    CHECK(audioAmpAddress(2u) == 0x34u && audioAmpAddress(3u) == 0x36u);

    CHECK(audioAmpWriteReg(&amps, 0u, AUDIO_AMP_REG_VOLCTRL, 0x1234u) == AUDIO_AMP_OK);
    CHECK(bus.amp[0].regs[AUDIO_AMP_REG_VOLCTRL] == 0x1234u);
    CHECK(audioAmpReadReg(&amps, 0u, AUDIO_AMP_REG_VOLCTRL, &value) == AUDIO_AMP_OK);
    CHECK(value == 0x1234u);
    CHECK(FakeTransfer(&bus, 0x35u, (const UINT8 *)"\x03", 1u, nullptr, 2u) == -1);
    {
        const UINT8 reg = 0x03u;
        UINT8 bytes[2] = { 0u, 0u };
        CHECK(FakeTransfer(&bus, 0x35u, &reg, 1u, bytes, 2u) == 0);
        CHECK(bytes[0] == 0x29u && bytes[1] == 0x00u);
    }

    {
        BOOL changed = (BOOL)0;
        CHECK(audioAmpSafeRegisterValue(AUDIO_AMP_REG_PWRCTRL, 0x0000u, &changed) ==
              0x0001u);
        CHECK(changed != (BOOL)0);
        CHECK(audioAmpSafeRegisterValue(AUDIO_AMP_REG_DACCTRL, 0x0210u, nullptr) ==
              0x0310u);
        CHECK(audioAmpSafeRegisterValue(AUDIO_AMP_REG_VOLCTRL, 0xFF00u, nullptr) ==
              0xC000u);
        CHECK(audioAmpSafeRegisterValue(AUDIO_AMP_REG_VOLCTRL, 0x00FFu, nullptr) ==
              0x00FFu);
    }

    /* DEVID probe: all four answer 0x2900; reset lines released. */
    CHECK(audioAmpsProbe(&amps) == AUDIO_AMP_OK);
    CHECK(amps.presentMask == 0x0Fu);
    CHECK(reset.low[0] == (BOOL)0 && reset.low[3] == (BOOL)0);
    CHECK(amps.amp[0].devid == 0x2900u && amps.amp[0].revid == 0x0001u);

    /* Missing preset is rejected and drives the group fail-safe. */
    {
        const INT32 rc = audioAmpsLoadPreset(&amps, nullptr, 0u);
        CHECK(rc == AUDIO_AMP_ERR_PRESET_MISSING);
        CHECK(amps.presetVerdict == AUDIO_PRESET_ERR_MISSING);
        CHECK(reset.low[0] != (BOOL)0 && reset.low[3] != (BOOL)0);
    }
    /* Too-large preset: bounded size check before any parse. */
    {
        const UINT8 byte = 0u;
        CHECK(audioPresetCheck(&byte, AUDIO_AMP_PRESET_MAX_BYTES + 1u, nullptr) ==
              AUDIO_PRESET_ERR_TOO_BIG);
    }
    /* Corrupted container. */
    {
        UINT8 broken[512];
        for (UINT32 i = 0u; i < gPresetSize; ++i) {
            broken[i] = gPreset[i];
        }
        broken[gPresetSize - 3u] ^= 0x5Au;
        CHECK(audioPresetCheck(broken, gPresetSize, nullptr) == AUDIO_PRESET_ERR_CRC);
    }
    /* Valid preset. */
    {
        UINT32 descriptors = 0u;
        AudioPresetBlock block;
        CHECK(audioPresetCheck(gPreset, gPresetSize, &descriptors) == AUDIO_PRESET_OK);
        CHECK(descriptors == 4u);
        CHECK(audioPresetFind(gPreset, gPresetSize, 0x35u, 0x2900u, &block) ==
              AUDIO_PRESET_OK);
        CHECK(block.commonCount == 3u && block.sceneCount == 1u);
        CHECK(block.tcoef == 0x0010u);
        CHECK(audioPresetFind(gPreset, gPresetSize, 0x35u, 0x1700u, &block) ==
              AUDIO_PRESET_ERR_WRONG_DEVICE);
        CHECK(audioPresetFind(gPreset, gPresetSize, 0x30u, 0x2900u, &block) ==
              AUDIO_PRESET_ERR_NO_BLOCK);
    }
    CHECK(audioAmpsProbe(&amps) == AUDIO_AMP_OK);
    {
        const INT32 rc = audioAmpsLoadPreset(&amps, gPreset, gPresetSize);
        CHECK(rc == AUDIO_AMP_OK);
        CHECK(amps.configuredMask == 0x0Fu);
        CHECK(reset.low[0] != (BOOL)0 && reset.low[1] != (BOOL)0 &&
              reset.low[2] != (BOOL)0 && reset.low[3] != (BOOL)0);
        CHECK(amps.amp[0].muted != (BOOL)0 && amps.amp[0].powered == (BOOL)0);
        for (UINT32 s = 0u; s < AUDIO_AMP_COUNT; ++s) {
            const FakeAmpRegs *a = &bus.amp[s];
            CHECK((a->regs[AUDIO_AMP_REG_PWRCTRL] & AUDIO_AMP_PWRCTRL_PWDN) != 0u);
            CHECK((a->regs[AUDIO_AMP_REG_DACCTRL] & AUDIO_AMP_DACCTRL_MUTE_BIT) != 0u);
            CHECK((a->regs[AUDIO_AMP_REG_VOLCTRL] >> 8) <= AUDIO_AMP_GAIN_MAX);
            CHECK(a->regs[AUDIO_AMP_REG_SYSCTRL] == 0u);
        }
    }
    /* Fail-safe mutes, powers down and holds every reset line low. */
    {
        UINT32 priorMute[4], priorPower[4];
        for (UINT32 s = 0u; s < 4u; ++s) {
            priorMute[s] = bus.amp[s].dacMuteWrites;
            priorPower[s] = bus.amp[s].pwrDownWrites;
        }
        CHECK(audioAmpsFailSafe(&amps) == AUDIO_AMP_OK);
        for (UINT32 s = 0u; s < 4u; ++s) {
            CHECK(bus.amp[s].dacMuteWrites == priorMute[s] + 1u);
            CHECK(bus.amp[s].pwrDownWrites == priorPower[s] + 1u);
            CHECK(reset.low[s] != (BOOL)0);
            CHECK(amps.amp[s].muted != (BOOL)0 &&
                  amps.amp[s].powered == (BOOL)0);
        }
    }
    /* Present bits: a wrong DEVID on one amplifier fails the whole group. */
    {
        FakeBus bad;
        FakeAmpRegs *a;
        AudioAmpBus badBus;
        FakeBusInit(&bad);
        a = &bad.amp[2];
        a->regs[AUDIO_AMP_REG_DEVID] = 0x1700u;
        CHECK(audioAmpBusInit(&badBus, &FakeTransfer, nullptr, &bad) == AUDIO_AMP_OK);
        audioAmpsInit(&amps, &io, &badBus);
        CHECK(audioAmpsProbe(&amps) == AUDIO_AMP_ERR_DEVID);
        CHECK(amps.presentMask != 0x0Fu);
        CHECK(reset.low[0] != (BOOL)0 && reset.low[3] != (BOOL)0);
    }
}

static void TestSequencerUnwind(void)
{
    AudioReachSequencer seq;
    int guard = 0;
    UINT32 sent[16];
    UINT32 sentCount = 0u;
    UINT32 lastReqOpcode = 0u;
    UINT32 lastToken = 0u;
    UINT32 lastSrcPort = 0u;
    UINT32 lastDstPort = 0u;

    AudioReachStep steps[4];
    std::memset(steps, 0, sizeof(steps));
    auto encode = [](const AudioReachStep *step, UINT8 *out, UINT32 capacity,
                     UINT32 port, UINT32 token, VOID *ctx) -> UINT32 {
        (VOID)ctx;
        return audioReachBuildPacket(out, capacity, step->dstPort, port, token,
                                     step->opcode, nullptr, 0u);
    };
    auto undo = [](const AudioReachStep *step, UINT8 *out, UINT32 capacity,
                   UINT32 port, UINT32 token, VOID *ctx) -> UINT32 {
        (VOID)ctx;
        return audioReachBuildPacket(out, capacity, step->dstPort, port, token,
                                     step->undoOpcode, nullptr, 0u);
    };
    for (UINT32 i = 0u; i < 4u; ++i) {
        steps[i].name = "step";
        steps[i].dstPort = AUDIO_REACH_APM_INSTANCE;
        steps[i].prm = (BOOL)0;
        steps[i].opcode = 0x01001000u + i;
        steps[i].answerOpcode = QCOM_GPR_OP_BASIC_RESULT;
        steps[i].encode = encode;
        steps[i].undo = undo;
        steps[i].undoOpcode = 0x01002000u + i;
        steps[i].undoAnswerOpcode = QCOM_GPR_OP_BASIC_RESULT;
    }
    audioReachSeqInit(&seq, steps, 4u, AUDIO_REACH_PORT_APM, AUDIO_REACH_PORT_PRM,
                      0x100u, nullptr);
    CHECK(seq.state == AUDIO_REACH_SEQ_IDLE);

    while (guard++ < 64) {
        UINT8 packet[QCOM_GPR_MAX_PACKET];
        UINT32 length = audioReachSeqNext(&seq, packet, (UINT32)sizeof(packet));
        QcomGprPacket decoded;
        UINT8 answer[64];
        UINT32 answerLen;
        UINT32 status = 0u;
        INT32 result;

        if (length == 0u) {
            break;
        }
        CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
        CHECK(sentCount < 16u);
        if (sentCount < 16u) {
            sent[sentCount] = decoded.opcode;
        }
        sentCount++;
        lastReqOpcode = decoded.opcode;
        lastToken = decoded.token;
        lastSrcPort = decoded.srcPort;
        lastDstPort = decoded.dstPort;
        if (decoded.opcode == 0x01001002u) {
            status = 0xDEADu; /* step C fails mid-sequence */
        } else if (decoded.opcode == 0x01002001u) {
            status = 0x0001u; /* undo of B fails: unwinding must continue */
        }
        if (sentCount == 1u) {
            /* wrong token must be ignored without advancing */
            answerLen = audioReachBuildBasicResult(answer, sizeof(answer),
                                                   decoded.srcPort, decoded.dstPort,
                                                   decoded.token + 1u,
                                                   decoded.opcode, 0u);
            result = audioReachSeqReceive(&seq, answer, answerLen);
            CHECK(result == AUDIO_REACH_SEQ_RECEIVE_IGNORED);
            CHECK(seq.ignored == 1u);
            CHECK(seq.state == AUDIO_REACH_SEQ_WAITING);
            answerLen = audioReachBuildBasicResult(answer, sizeof(answer),
                                                   decoded.srcPort + 1u, decoded.dstPort,
                                                   decoded.token, decoded.opcode, 0u);
            result = audioReachSeqReceive(&seq, answer, answerLen);
            CHECK(result == AUDIO_REACH_SEQ_RECEIVE_IGNORED);
        }
        answerLen = audioReachBuildBasicResult(answer, sizeof(answer),
                                               decoded.srcPort, decoded.dstPort,
                                               decoded.token, decoded.opcode, status);
        result = audioReachSeqReceive(&seq, answer, answerLen);
        if (sentCount == 3u) {
            CHECK(result == AUDIO_REACH_SEQ_RECEIVE_ERROR);
        } else {
            CHECK(result == AUDIO_REACH_SEQ_RECEIVE_ADVANCED);
        }
    }
    CHECK(sentCount == 6u);
    CHECK(sent[0] == 0x01001000u && sent[1] == 0x01001001u && sent[2] == 0x01001002u);
    CHECK(sent[3] == 0x01002002u && sent[4] == 0x01002001u && sent[5] == 0x01002000u);
    CHECK(seq.state == AUDIO_REACH_SEQ_DOWN);
    CHECK(seq.error == AUDIO_REACH_SEQ_ERR_STATUS);
    CHECK(seq.errorStep == 2u);
    CHECK(seq.undoErrors == 1u);
    CHECK(seq.commandsSent == 3u && seq.undoCommandsSent == 3u);
    CHECK(lastToken == 0x100u + AUDIO_REACH_TOKEN_UNDO_BASE + 0u);
    CHECK(lastSrcPort == AUDIO_REACH_PORT_APM);
    CHECK(lastDstPort == AUDIO_REACH_APM_INSTANCE);
    (VOID)lastReqOpcode;

    /* Timeout of a single step unwinds that step too. */
    {
        AudioReachSequencer seq2;
        UINT8 packet[QCOM_GPR_MAX_PACKET];
        QcomGprPacket decoded;
        UINT8 answer[64];
        UINT32 length;
        UINT32 answerLen;

        audioReachSeqInit(&seq2, steps, 1u, AUDIO_REACH_PORT_APM,
                          AUDIO_REACH_PORT_PRM, 0x900u, nullptr);
        length = audioReachSeqNext(&seq2, packet, sizeof(packet));
        CHECK(length != 0u);
        audioReachSeqTimeout(&seq2);
        CHECK(seq2.error == AUDIO_REACH_SEQ_ERR_TIMEOUT);
        CHECK(seq2.state == AUDIO_REACH_SEQ_UNWINDING);
        length = audioReachSeqNext(&seq2, packet, sizeof(packet));
        CHECK(length != 0u);
        CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
        CHECK(decoded.opcode == 0x01002000u);
        answerLen = audioReachBuildBasicResult(answer, sizeof(answer), decoded.srcPort,
                                               decoded.dstPort, decoded.token,
                                               decoded.opcode, 0u);
        CHECK(audioReachSeqReceive(&seq2, answer, answerLen) ==
              AUDIO_REACH_SEQ_RECEIVE_ADVANCED);
        CHECK(audioReachSeqNext(&seq2, packet, sizeof(packet)) == 0u);
        CHECK(seq2.state == AUDIO_REACH_SEQ_DOWN);
        CHECK(seq2.timeouts == 1u);
    }

    /* Health abort (DSP down) skips remote undo but still runs local undo. */
    {
        AudioReachSequencer seq3;
        AudioReachStep localSteps[2];
        UINT8 packet[QCOM_GPR_MAX_PACKET];
        UINT32 localUndoCount = 0u;
        UINT32 length;

        std::memset(localSteps, 0, sizeof(localSteps));
        localSteps[0] = steps[0];
        localSteps[1].name = "local";
        localSteps[1].dstPort = AUDIO_REACH_APM_INSTANCE;
        localSteps[1].undoLocal =
            [](VOID *ctx) -> INT32 { (*(UINT32 *)ctx)++; return 0; };
        localSteps[1].ctx = &localUndoCount;
        audioReachSeqInit(&seq3, localSteps, 2u, AUDIO_REACH_PORT_APM,
                          AUDIO_REACH_PORT_PRM, 0x1800u, &localUndoCount);
        length = audioReachSeqNext(&seq3, packet, sizeof(packet));
        CHECK(length != 0u);
        {
            QcomGprPacket decoded;
            UINT8 answer[64];
            UINT32 answerLen;
            CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
            answerLen = audioReachBuildBasicResult(answer, sizeof(answer),
                                                   decoded.srcPort, decoded.dstPort,
                                                   decoded.token, decoded.opcode, 0u);
            CHECK(audioReachSeqReceive(&seq3, answer, answerLen) ==
                  AUDIO_REACH_SEQ_RECEIVE_ADVANCED);
        }
        /* local forward step runs inline and the sequence reaches UP */
        CHECK(audioReachSeqNext(&seq3, packet, sizeof(packet)) == 0u);
        CHECK(seq3.state == AUDIO_REACH_SEQ_UP);
        seq3.dspDown = (BOOL)0;
        audioReachSeqAbort(&seq3, AUDIO_REACH_SEQ_ERR_HEALTH, (BOOL)1);
        CHECK(seq3.state == AUDIO_REACH_SEQ_UNWINDING);
        CHECK(audioReachSeqNext(&seq3, packet, sizeof(packet)) == 0u);
        CHECK(seq3.state == AUDIO_REACH_SEQ_DOWN);
        CHECK(localUndoCount == 1u);
        CHECK(seq3.undoCommandsSent == 0u);
    }
}

static void TestRotationAndLimiter(void)
{
    UINT8 map[4];
    UINT8 base[4] = { AUDIO_CH_FL, AUDIO_CH_FR, AUDIO_CH_LS, AUDIO_CH_RS };

    CHECK(audioReachRotationQuarterTurns(0u) == 0u);
    CHECK(audioReachRotationQuarterTurns(90u) == 1u);
    CHECK(audioReachRotationQuarterTurns(180u) == 2u);
    CHECK(audioReachRotationQuarterTurns(270u) == 3u);
    CHECK(audioReachRotationQuarterTurns(360u) == 0u);
    CHECK(audioReachRotationQuarterTurns(3u) == 3u);

    audioReachChannelRemap(0u, map);
    CHECK(map[0] == base[0] && map[1] == base[1] && map[2] == base[2] &&
          map[3] == base[3]);
    audioReachChannelRemap(90u, map);
    CHECK(map[0] == base[1] && map[1] == base[2] && map[2] == base[3] &&
          map[3] == base[0]);
    audioReachChannelRemap(180u, map);
    CHECK(map[0] == base[2] && map[1] == base[3] && map[2] == base[0] &&
          map[3] == base[1]);
    audioReachChannelRemap(270u, map);
    CHECK(map[0] == base[3] && map[1] == base[0] && map[2] == base[1] &&
          map[3] == base[2]);
    CHECK(audioReachChannelForSlot(90u, 0u) == AUDIO_CH_FR);
    CHECK(audioReachSlotForChannel(90u, 0u) == 3u);
    CHECK(audioReachSlotForChannel(90u, 1u) == 0u);
    CHECK(audioReachChannelForSlot(0u, 9u) == 0u);

    CHECK(audioReachGainClamp(0u) == 0u);
    CHECK(audioReachGainClamp(77u) == 77u);
    CHECK(audioReachGainClamp(192u) == 192u);
    CHECK(audioReachGainClamp(193u) == 192u);
    CHECK(audioReachGainClamp(0xFFFFFFFFu) == 192u);
    CHECK(audioReachCeilingClamp(0u) == 1u);
    CHECK(audioReachCeilingClamp(1u) == 1u);
    CHECK(audioReachCeilingClamp(20u) == 20u);
    CHECK(audioReachCeilingClamp(60u) == 60u);
    CHECK(audioReachCeilingClamp(61u) == 60u);
    CHECK(audioReachCeilingClamp(1000u) == 60u);

    {
        AudioReachLimiter lim;
        audioReachLimiterInit(&lim, 300u, 0u);
        CHECK(lim.gain == 192u && lim.ceilingDb == 1u);
        audioReachLimiterInit(&lim, 192u, 60u);
        CHECK(lim.gainQ30 == 70737527u);
        CHECK(lim.ceilingLinear == 33u);
        CHECK(audioReachLimiterSample16(&lim, 0) == 0);
        CHECK(audioReachLimiterSample16(&lim, 32767) == 33);
        CHECK(audioReachLimiterSample16(&lim, -32768) == -33);
        CHECK(lim.processed == 3u && lim.limited == 2u);
        CHECK(lim.peakOutput == 33u && lim.peakInput == 32768u);
    }
    {
        AudioReachLimiter lim;
        INT16 samples[4] = { 32767, 20000, -20000, 0 };
        audioReachLimiterInit(&lim, 0u, 20u);
        audioReachLimiterProcess16(&lim, samples, 4u);
        CHECK(samples[0] == 0 && samples[3] == 0);
        CHECK(lim.processed == 4u);
    }
    {
        AudioReachTdmPlan plan;
        CHECK(audioReachTdmPlanInit(&plan, 500u, 0u, 2u, 90u) == 0);
        CHECK(plan.rate == 48000u && plan.slots == 4u && plan.slotBits == 32u);
        CHECK(plan.bitClockHz == 6144000u);
        CHECK(plan.intfIdx == 1u && plan.slotMask == 0xFu);
        CHECK(plan.gain == 192u && plan.ceilingDb == 1u);
        CHECK(plan.toneEnabled == (BOOL)0);
        CHECK(plan.rotationQuarter == 1u);
        CHECK(plan.channelForSlot[0] == AUDIO_CH_FR);
        CHECK(plan.dmaMapped == (BOOL)0);
        CHECK(audioReachTdmPlanInit(&plan, 160u, 20u, 1u, 0u) == 0);
        CHECK(plan.toneEnabled != (BOOL)0);
        CHECK(plan.gain == 160u && plan.ceilingDb == 20u);
        CHECK(audioReachTdmPlanSetBuffer(&plan, ADSP_DSP_MEM_AUDIO_BASE - 1ULL,
                                         0x1000u) < 0);
        CHECK(plan.dmaMapped == (BOOL)0);
        CHECK(audioReachTdmPlanSetBuffer(&plan, ADSP_DSP_MEM_AUDIO_BASE,
                                         ADSP_DSP_MEM_AUDIO_SIZE) == 0);
        CHECK(plan.dmaMapped != (BOOL)0 &&
              plan.dmaAddress == ADSP_DSP_MEM_AUDIO_BASE &&
              plan.dmaBytes == ADSP_DSP_MEM_AUDIO_SIZE);
    }
}

static void TestDmaAndPacketBuilders(void)
{
    UINT8 packet[AUDIO_REACH_MAX_PACKET];
    UINT32 length;
    QcomGprPacket decoded;

    length = audioReachBuildGraphCommand(packet, (UINT32)sizeof(packet),
                                         AUDIO_REACH_PORT_APM, 0x55u,
                                         AUDIO_REACH_OP_GRAPH_OPEN, 0x4005u);
    CHECK(length == 24u + 16u + 24u);
    CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
    CHECK(decoded.dstPort == AUDIO_REACH_APM_INSTANCE);
    CHECK(decoded.srcPort == AUDIO_REACH_PORT_APM);
    CHECK(decoded.token == 0x55u);
    CHECK(decoded.opcode == AUDIO_REACH_OP_GRAPH_OPEN);
    CHECK(decoded.payloadBytes == 40u);
    CHECK(decoded.payload[12] == 24u && decoded.payload[13] == 0u);

    length = audioReachBuildPrmClock(packet, (UINT32)sizeof(packet),
                                     AUDIO_REACH_PORT_PRM, 0x66u,
                                     AUDIO_REACH_CLK_TDM_IBIT, AUDIO_TDM_BIT_CLOCK_HZ,
                                     (BOOL)1);
    CHECK(length == 24u + 16u + 16u + 20u);
    CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
    CHECK(decoded.dstPort == AUDIO_REACH_PRM_INSTANCE);
    CHECK(decoded.opcode == AUDIO_REACH_OP_PRM_REQUEST);

    length = audioReachBuildPrmClock(packet, (UINT32)sizeof(packet),
                                     AUDIO_REACH_PORT_PRM, 0x67u,
                                     AUDIO_REACH_CLK_TDM_IBIT, 0u, (BOOL)0);
    CHECK(length == 24u + 16u + 16u + 8u);
    CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
    CHECK(decoded.opcode == AUDIO_REACH_OP_PRM_RELEASE);

    length = audioReachBuildMemMap(packet, (UINT32)sizeof(packet),
                                   AUDIO_REACH_PORT_APM, 0x68u,
                                   ADSP_DSP_MEM_AUDIO_BASE, 0x1000u);
    CHECK(length == 24u + 36u);
    CHECK(qcomGprDecode(packet, length, &decoded) == QcomGprOk);
    CHECK(decoded.opcode == AUDIO_REACH_OP_MEM_MAP);

    /* SPF wrappers */
    {
        QcomGprSpfProbe probe;
        UINT8 query[QCOM_GPR_HEADER_BYTES];
        UINT8 answer[64];
        QcomGprPacket pkt;
        QcomGprPacket req;
        UINT8 payload[4] = { 1u, 0u, 0u, 0u };

        audioReachSpfInit(&probe, AUDIO_REACH_PORT_APM, 2u);
        CHECK(audioReachSpfNext(&probe, query) == QCOM_GPR_HEADER_BYTES);
        CHECK(qcomGprDecode(query, QCOM_GPR_HEADER_BYTES, &req) == QcomGprOk);
        CHECK(req.opcode == QCOM_GPR_OP_APM_GET_SPF_STATE);
        UINT8 *zp = (UINT8 *)&pkt;
        for (UINTN z = 0u; z < sizeof(pkt); ++z) {
            zp[z] = 0u;
        }
        pkt.version = QCOM_GPR_VERSION;
        pkt.headerBytes = QCOM_GPR_HEADER_BYTES;
        pkt.size = QCOM_GPR_HEADER_BYTES + 4u;
        pkt.dstDomain = QCOM_GPR_DOMAIN_APPS;
        pkt.srcDomain = QCOM_GPR_DOMAIN_ADSP;
        pkt.srcPort = req.dstPort;
        pkt.dstPort = req.srcPort;
        pkt.token = req.token;
        pkt.opcode = QCOM_GPR_OP_APM_SPF_STATE;
        UINT32 alen = qcomGprEncode(answer, sizeof(answer), &pkt, payload, 4u);
        CHECK(alen != 0u);
        CHECK(audioReachSpfReceive(&probe, answer, alen) == QcomGprSpfIsReady);
        CHECK(probe.state == QcomGprSpfReady);
    }
}

static void TestStage0AndStage1(void)
{
    TestEnv env;
    AudioPlatformOps ops;
    AudioDriverStatus status;
    AudioSurvey survey;

    std::memset(&env, 0, sizeof(env));
    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));

    /* Stage 0 INERT: zero MMIO reads/writes, zero DSP. */
    BootStage("piano-audio=0");
    ops = MakeOps(&env, FALSE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_stage() == DRV_STAGE_INERT);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.stage == DRV_STAGE_INERT && status.initialized != (BOOL)0);
    CHECK(status.ampProbeOk == (BOOL)0 && status.planValid == (BOOL)0);
    CHECK(status.dspCommands == 0u && status.dspRejected == 0u);
    CHECK(status.vaAccesses == 0u && status.lpiAccesses == 0u);
    CHECK(audio_survey(&survey) == (BOOL)0);
    CHECK(survey.tlmmReads == 0u && survey.smmuReads == 0u);

    /* Stage 1 SURVEY: 14 main TLMM pins + Apps SMMU global page only. */
    BootStage("piano-audio=1");
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_stage() == DRV_STAGE_SURVEY);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.stage == DRV_STAGE_SURVEY && status.faultLatched == (BOOL)0);
    CHECK(status.dspCommands == 0u);
    CHECK(status.vaAccesses == 0u && status.lpiAccesses == 0u);
    CHECK(status.ampPresentMask == 0u);
    CHECK(status.active == (BOOL)0);
    CHECK(audio_survey(&survey) != (BOOL)0);
    CHECK(survey.valid != (BOOL)0);
    CHECK(survey.tlmmReads == 28u);
    CHECK(survey.smmuSmrCount == 8u);
    CHECK(survey.smmuReads == 3u + 2u * 8u);
    for (UINT32 i = 0u; i < AUDIO_HW_PIN_COUNT; ++i) {
        CHECK(survey.pins[i].read != (BOOL)0);
        CHECK(survey.pins[i].gpio == kAudioHwPins[i].gpio);
        CHECK(survey.pins[i].cfg == (0xA0B00000u | i));
        CHECK(survey.pins[i].io == ((i & 1u) ? 1u : 0u));
    }
    CHECK(survey.streamA.present != (BOOL)0 && survey.streamA.slot == 2u);
    CHECK(survey.streamB.present != (BOOL)0 && survey.streamB.slot == 5u);
    CHECK(survey.smmuIdr0 == 8u);

    /* PRM gate: stage 1 / unconfirmed reads never touch VA macro or LPI TLMM. */
    {
        UINT32 value = 0u;
        audio_driver_prm_confirm(TRUE);
        CHECK(audio_driver_va_read32(0u, &value) == AUDIO_DRIVER_ERR_NOT_READY);
        CHECK(audio_driver_lpi_read32(0u, &value) == AUDIO_DRIVER_ERR_NOT_READY);
        CHECK(audio_get_status(&status) == TRUE);
        CHECK(status.vaAccesses == 0u && status.lpiAccesses == 0u);
        CHECK(status.prmClocksConfirmed == (BOOL)0);
    }
    audio_reset();
}

static void TestStage2AndStage3(void)
{
    TestEnv env;
    AudioPlatformOps ops;
    AudioDriverStatus status;
    UINT32 value = 0u;

    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.rotation = 90u;

    /* Stage 2: health ok, amps probe + preset + plan; no SPF transport. */
    BootStage("piano-audio=2 piano-audio-gain=192 piano-audio-ceiling=60");
    ops = MakeOps(&env, FALSE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.stage == DRV_STAGE_INIT);
    CHECK(status.faultLatched == (BOOL)0);
    CHECK(status.adspHealthUsable != (BOOL)0);
    CHECK(status.ampProbeOk != (BOOL)0 && status.ampPresentMask == 0x0Fu);
    CHECK(status.presetLoaded != (BOOL)0 && status.ampConfiguredMask == 0x0Fu);
    CHECK(status.planValid != (BOOL)0);
    CHECK(status.spfSupported == (BOOL)0 && status.spfReady == (BOOL)0);
    CHECK(status.active == (BOOL)0);
    CHECK(status.dspCommands == 0u);
    CHECK(status.toneEnabled == (BOOL)0);
    CHECK(status.plan.gain == 192u && status.plan.ceilingDb == 60u);
    CHECK(status.plan.toneEnabled == (BOOL)0);
    CHECK(status.plan.rotationQuarter == 1u);
    CHECK(status.plan.channelForSlot[0] == AUDIO_CH_FR);
    CHECK(status.rotation == 90u);
    CHECK(env.reset.low[0] != (BOOL)0 && env.reset.low[3] != (BOOL)0);
    for (UINT32 i = 0u; i < 4u; ++i) {
        CHECK(env.bus.amp[i].regs[AUDIO_AMP_REG_VOLCTRL] == 0xC000u);
    }

    /* VA/LPI PRM gate at stage 2. */
    std::memset(gVa, 0, sizeof(gVa));
    std::memset(gLpi, 0, sizeof(gLpi));
    {
        UINT32 v = 0x11223344u;
        std::memcpy(gVa + 0x10u, &v, 4u);
        v = 0x55667788u;
        std::memcpy(gLpi + 0x20u, &v, 4u);
    }
    CHECK(audio_driver_va_read32(0x10u, &value) == AUDIO_DRIVER_ERR_NOT_READY);
    CHECK(audio_driver_lpi_read32(0x20u, &value) == AUDIO_DRIVER_ERR_NOT_READY);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.vaAccesses == 0u && status.lpiAccesses == 0u);
    audio_driver_prm_confirm(TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.prmClocksConfirmed != (BOOL)0);
    CHECK(audio_driver_va_read32(0x10u, &value) == AUDIO_DRIVER_OK);
    CHECK(value == 0x11223344u);
    CHECK(audio_driver_va_read32(0x11u, &value) == AUDIO_DRIVER_ERR_ARG);
    CHECK(audio_driver_lpi_read32(0x20u, &value) == AUDIO_DRIVER_OK);
    CHECK(value == 0x55667788u);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.vaAccesses == 1u && status.lpiAccesses == 1u);
    audio_driver_prm_confirm(FALSE);
    CHECK(audio_driver_va_read32(0x10u, &value) == AUDIO_DRIVER_ERR_NOT_READY);

    /* Stage 3 with tone=1 and SPF transport: active after SPF ready. */
    ResetAndBind(&env, FALSE);
    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.rotation = 180u;
    env.autoSpfReply = TRUE;
    BootStage("piano-audio=3 piano-audio-tone=1 piano-audio-gain=192 piano-audio-ceiling=60");
    ops = MakeOps(&env, TRUE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.stage == DRV_STAGE_ACTIVE);
    CHECK(status.faultLatched == (BOOL)0);
    CHECK(status.toneEnabled != (BOOL)0 && status.plan.toneEnabled != (BOOL)0);
    CHECK(status.spfSupported != (BOOL)0 && status.spfInitialized != (BOOL)0);
    CHECK(status.spfState == QcomGprSpfWaiting);
    CHECK(status.spfQueries == 1u);
    CHECK(status.dspCommands == 1u && env.gprSends == 1u);
    CHECK(status.active == (BOOL)0); /* SPF answer not yet drained */
    CHECK(status.plan.rotationQuarter == 2u);
    CHECK(status.plan.channelForSlot[0] == AUDIO_CH_LS);
    CHECK(audio_poll() != (BOOL)0);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.spfReady != (BOOL)0 && status.spfState == QcomGprSpfReady);
    CHECK(status.spfAnswers == 1u);
    CHECK(status.active != (BOOL)0);
    CHECK(status.dspCommands == 1u && env.gprSends == 1u);
    CHECK(status.ledgerWritten > 0u);

    /* Tone gate: default tone 0 never enables the tone flag. */
    BootStage("piano-audio=3");
    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.autoSpfReply = TRUE;
    ops = MakeOps(&env, TRUE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_poll() != (BOOL)0);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.toneEnabled == (BOOL)0 && status.plan.toneEnabled == (BOOL)0);
    CHECK(status.active != (BOOL)0);
    CHECK(status.plan.gain == AUDIO_REACH_GAIN_DEFAULT);
    CHECK(status.plan.ceilingDb == AUDIO_REACH_CEILING_DEFAULT);
    audio_reset();
}

static void TestHealthFaultAndLedger(void)
{
    TestEnv env;
    AudioPlatformOps ops;
    AudioDriverStatus status;
    UINT32 beforeSends;
    UINT32 beforeMute[4];
    UINT32 beforePower[4];
    UINT32 beforeResetLow[4];

    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.autoSpfReply = FALSE; /* leave the SPF query in flight */
    BootStage("piano-audio=3");
    ops = MakeOps(&env, TRUE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.dspCommands == 1u && env.gprSends == 1u);
    CHECK(status.spfState == QcomGprSpfWaiting);
    beforeSends = env.gprSends;
    for (UINT32 s = 0u; s < 4u; ++s) {
        beforeMute[s] = env.bus.amp[s].dacMuteWrites;
        beforePower[s] = env.bus.amp[s].pwrDownWrites;
        beforeResetLow[s] = env.reset.lowCount[s];
    }

    /* Health anomaly: latch fail-closed, mute + reset all four, zero further sends. */
    env.health.dspUp = FALSE;
    CHECK(audio_poll() == (BOOL)0);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.faultLatched != (BOOL)0);
    CHECK(status.faultReason == AUDIO_FAULT_ADSP_HEALTH_UNUSABLE);
    CHECK(status.dspCommands == 1u);
    CHECK(env.gprSends == beforeSends);
    CHECK(status.adspHealthUsable == (BOOL)0);
    CHECK(status.active == (BOOL)0);
    for (UINT32 s = 0u; s < 4u; ++s) {
        CHECK(env.bus.amp[s].dacMuteWrites == beforeMute[s] + 1u);
        CHECK(env.bus.amp[s].pwrDownWrites == beforePower[s] + 1u);
        CHECK(env.reset.low[s] != (BOOL)0);
        CHECK(env.reset.lowCount[s] > beforeResetLow[s]);
    }

    /* Further polls, including an SPF timeout, send nothing more. */
    env.nowUs += 500000ULL;
    CHECK(audio_poll() == (BOOL)0);
    CHECK(audio_poll() == (BOOL)0);
    CHECK(env.gprSends == beforeSends);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.dspCommands == 1u);
    CHECK(status.faultLatched != (BOOL)0);

    /* Health anomaly during stage 2 bring-up: no DSP command at all, amps reset. */
    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.health.fatal = TRUE;
    env.health.fatalReports = 2u;
    BootStage("piano-audio=2");
    ops = MakeOps(&env, TRUE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.faultLatched != (BOOL)0);
    CHECK(status.faultReason == AUDIO_FAULT_ADSP_HEALTH_UNUSABLE);
    CHECK(status.dspCommands == 0u && env.gprSends == 0u);
    CHECK(status.ampPresentMask == 0u && status.ampConfiguredMask == 0u);
    for (UINT32 s = 0u; s < 4u; ++s) {
        CHECK(env.reset.low[s] != (BOOL)0);
    }

    /* Missing preset: stage 2 latches, amps fail-safe with zero DSP commands. */
    SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
    env.presetMissing = TRUE;
    BootStage("piano-audio=2");
    ops = MakeOps(&env, FALSE);
    audio_reset();
    audio_bind_ops(&ops);
    CHECK(audio_init() == TRUE);
    CHECK(audio_get_status(&status) == TRUE);
    CHECK(status.faultLatched != (BOOL)0);
    CHECK(status.faultReason == AUDIO_FAULT_PRESET);
    CHECK(status.presetLoaded == (BOOL)0);
    CHECK(status.dspCommands == 0u);
    for (UINT32 s = 0u; s < 4u; ++s) {
        CHECK(env.reset.low[s] != (BOOL)0);
    }

    /* Ledger wrap-around: 200 more events; bounded 128 entries, monotonic counters. */
    {
        const AudioLedger *ledger;
        UINT32 writtenBefore;
        UINT32 overwrittenBefore;
        UINT32 totalWritten;

        SetupEnv(&env, gTlmm, (UINT32)sizeof(gTlmm), gSmmu, (UINT32)sizeof(gSmmu));
        BootStage("piano-audio=1");
        ops = MakeOps(&env, FALSE);
        audio_reset();
        audio_bind_ops(&ops);
        CHECK(audio_init() == TRUE);
        ledger = audio_driver_ledger();
        CHECK(ledger != nullptr);
        CHECK(sizeof(AudioLedgerEntry) <= 32u);
        writtenBefore = ledger->written;
        overwrittenBefore = ledger->overwritten;
        for (UINT32 i = 0u; i < 200u; ++i) {
            CHECK(audio_poll() != (BOOL)0);
        }
        totalWritten = ledger->written;
        CHECK(totalWritten == writtenBefore + 200u);
        CHECK(ledger->overwritten == overwrittenBefore +
                                       (totalWritten > AUDIO_LEDGER_ENTRIES
                                            ? totalWritten - AUDIO_LEDGER_ENTRIES -
                                                  (writtenBefore > AUDIO_LEDGER_ENTRIES
                                                       ? writtenBefore - AUDIO_LEDGER_ENTRIES
                                                       : 0u)
                                            : 0u));
        CHECK(ledger->overwritten == totalWritten - AUDIO_LEDGER_ENTRIES);
        for (UINT32 i = 0u; i < AUDIO_LEDGER_ENTRIES; ++i) {
            const UINT32 seq = totalWritten - AUDIO_LEDGER_ENTRIES + 1u + i;
            const UINT32 index = (seq - 1u) % AUDIO_LEDGER_ENTRIES;
            const AudioLedgerEntry *e = &ledger->entries[index];
            CHECK(e->seq == seq);
            CHECK(e->kind == AUDIO_LEDGER_POLL);
        }
        /* Another 16 events: head wraps and overwritten advances monotonically. */
        for (UINT32 i = 0u; i < 16u; ++i) {
            CHECK(audio_poll() != (BOOL)0);
        }
        CHECK(ledger->written == totalWritten + 16u);
        CHECK(ledger->overwritten == ledger->written - AUDIO_LEDGER_ENTRIES);
        CHECK(ledger->written > ledger->overwritten);
        {
            const UINT32 head = (ledger->written - 1u) % AUDIO_LEDGER_ENTRIES;
            CHECK(ledger->entries[head].seq == ledger->written);
            CHECK(ledger->entries[head].kind == AUDIO_LEDGER_POLL);
        }
    }
    audio_reset();
}

int main(void)
{
    gPresetSize = BuildPreset(gPreset);
    TestHardwareFacts();
    TestAmpCodecAndGroup();
    TestSequencerUnwind();
    TestRotationAndLimiter();
    TestDmaAndPacketBuilders();
    TestStage0AndStage1();
    TestStage2AndStage3();
    TestHealthFaultAndLedger();

    std::printf("PASS: %d checks\n", gChecks);
    if (gFailures != 0) {
        std::printf("FAILURES: %d\n", gFailures);
        return 1;
    }
    return 0;
}
