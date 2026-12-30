/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* bt_test.cpp — host ASan/UBSan tests for the L3 WCN7860 Bluetooth driver and protocol.
 *
 * Covers HCI H4 framing/resync/IBS/bounds, QCA reply parsing, baud codes, firmware names,
 * the NVM tag patch, the download plan, BD_ADDR validation/derivation, the defense-in-depth
 * write gates, the stage ladder 0..3 against the fake board, the bounded baud upgrade,
 * memory/Wi-Fi-shared rails, failure teardown, sleep/wake, and the guarantee that BD_ADDR
 * bytes never reach any log buffer or status snapshot.
 */
#include "types.h"
#include "BootArgsContract.h"
#include "BtDriver.h"
#include "BtProtocol.h"
#include "BtHardware.h"
#include "arbiter/QcomBusArbiter.h"
#include "bt_fake_board.h"

#include <cstdio>
#include <cstring>

static btfake::FakeBoard gBoard;
static QcomBusArbiter gArb;
static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++gChecks;                                                             \
        if (!(cond)) {                                                         \
            ++gFailures;                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                      \
    } while (0)

using namespace bt;

/* ---------------------------------------------------------------- helpers */
static UINT32 SumWrites(VOID)
{
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < 11u; ++i) {
        n += gBoard.writes[i];
    }
    return n;
}

static UINT32 SumReads(VOID)
{
    UINT32 n = 0u;
    for (UINT32 i = 0u; i < 11u; ++i) {
        n += gBoard.reads[i];
    }
    return n;
}

static VOID Prepare(const char *bootArgs)
{
    bt_bind_ops(nullptr);
    bootArgsStoreReset();
    (VOID)bootArgsStoreInit(bootArgs, "");
    qcomBusArbiterReset(&gArb);
    gBoard.reset();
    const BtOps ops = gBoard.makeOps(&gArb);
    bt_bind_ops(&ops);
}

static BOOL StatusHasBytes(const BtStatus *status, const UINT8 *bytes, UINT32 len)
{
    const UINT8 *raw = reinterpret_cast<const UINT8 *>(status);
    for (UINT32 i = 0u; i + len <= (UINT32)sizeof(*status); ++i) {
        if (std::memcmp(raw + i, bytes, len) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL SurveyHasBytes(const BtSurvey *survey, const UINT8 *bytes, UINT32 len)
{
    const UINT8 *raw = reinterpret_cast<const UINT8 *>(survey);
    for (UINT32 i = 0u; i + len <= (UINT32)sizeof(*survey); ++i) {
        if (std::memcmp(raw + i, bytes, len) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static VOID BuildCommandComplete(UINT8 *out, UINT16 opcode, const UINT8 *ret, UINT8 retLen)
{
    out[0] = 0x0Eu;
    out[1] = (UINT8)(4u + retLen);
    out[2] = 1u;
    out[3] = (UINT8)(opcode & 0xFFu);
    out[4] = (UINT8)(opcode >> 8);
    out[5] = retLen;
    for (UINT32 i = 0u; i < retLen; ++i) {
        out[6u + i] = ret[i];
    }
}

/* ---------------------------------------------------------------- H4 codec */
struct SinkCapture {
    UINT32 packets;
    UINT32 ibs;
    UINT8 lastType;
    UINT32 lastLen;
    UINT32 totalBytes;
};

static VOID CaptureSink(VOID *ctx, UINT8 type, const UINT8 *packet, UINT32 length)
{
    SinkCapture *s = static_cast<SinkCapture *>(ctx);
    if (type >= 0xFCu) {
        ++s->ibs;
        CHECK(packet == nullptr && length == 0u);
        return;
    }
    ++s->packets;
    s->lastType = type;
    s->lastLen = length;
    s->totalBytes += length;
}

static VOID TestH4Codec(VOID)
{
    UINT8 frame[32];
    const UINT8 params[2] = { 0xAAu, 0xBBu };
    UINT32 n;

    n = h4EncodeCommand(frame, sizeof(frame), 0x0C03u, nullptr, 0u);
    CHECK(n == 4u);
    CHECK(frame[0] == 0x01u && frame[1] == 0x03u && frame[2] == 0x0Cu && frame[3] == 0u);
    n = h4EncodeCommand(frame, sizeof(frame), 0xFC01u, params, 2u);
    CHECK(n == 6u && frame[0] == 0x01u && frame[1] == 0x01u && frame[2] == 0xFCu && frame[3] == 2u);
    CHECK(frame[4] == 0xAAu && frame[5] == 0xBBu);
    CHECK(h4EncodeCommand(frame, 5u, 0xFC01u, params, 2u) == 0u);
    CHECK(h4EncodeCommand(frame, sizeof(frame), 0xFC01u, nullptr, 2u) == 0u);

    {
        const UINT8 data[3] = { 0x11u, 0x22u, 0x33u };
        n = h4EncodeAcl(frame, sizeof(frame), 0x0123u, 0x02u, data, 3u);
        CHECK(n == 8u);
        CHECK(frame[0] == 0x02u && frame[1] == 0x23u && frame[2] == 0x21u);
        CHECK(frame[3] == 3u && frame[4] == 0u && frame[5] == 0x11u);
        CHECK(h4EncodeAcl(frame, sizeof(frame), 0x0F00u, 0u, data, 3u) == 0u);
        CHECK(h4EncodeAcl(frame, sizeof(frame), 0x001u, 0u, nullptr, 3u) == 0u);
    }

    {
        /* Incremental decoder: split a command, an IBS byte, an event, a resync byte,
         * and an ACL frame across 2-byte feeds. */
        UINT8 stream[32];
        UINT32 at = 0u;
        SinkCapture cap;
        H4Decoder dec;

        std::memset(&cap, 0, sizeof(cap));
        stream[at++] = 0x01u; stream[at++] = 0x03u; stream[at++] = 0x0Cu;
        stream[at++] = 0x02u; stream[at++] = 0xAAu; stream[at++] = 0xBBu;
        stream[at++] = 0xFDu;                         /* IBS WAKE_IND */
        stream[at++] = 0x04u; stream[at++] = 0x0Eu; stream[at++] = 0x02u;
        stream[at++] = 0x00u; stream[at++] = 0x00u;   /* event, 0 params */
        stream[at++] = 0x99u;                         /* resync */
        stream[at++] = 0x02u; stream[at++] = 0x23u; stream[at++] = 0x21u;
        stream[at++] = 0x02u; stream[at++] = 0x00u; stream[at++] = 0x5Au; stream[at++] = 0x5Bu;

        h4DecoderInit(&dec);
        for (UINT32 i = 0u; i < at; i += 2u) {
            const UINT32 chunk = (at - i < 2u) ? (at - i) : 2u;
            CHECK(h4DecoderFeed(&dec, stream + i, chunk, &CaptureSink, &cap) == chunk);
        }
        CHECK(cap.packets == 3u);
        CHECK(cap.ibs == 1u);
        CHECK(cap.lastType == kH4Acl);
        CHECK(cap.lastLen == 6u);
        CHECK(dec.stats.resyncs == 1u);
        CHECK(dec.stats.oversized == 0u);
        CHECK(dec.stats.ibs == 1u);
        CHECK(dec.stats.packets == 3u);
        CHECK(dec.stats.bytes == at);
        CHECK(h4DecoderIdle(&dec) != FALSE);
    }

    {
        /* Oversized ACL payload (2065 > 2064): the frame is skipped whole once,
         * then the following event still decodes. */
        UINT8 header[5];
        SinkCapture cap;
        H4Decoder dec;
        UINT8 payload[32];

        std::memset(&cap, 0, sizeof(cap));
        std::memset(payload, 0x33, sizeof(payload));
        header[0] = kH4Acl;
        header[1] = 0x01u;
        header[2] = 0x00u;
        header[3] = 0x11u;
        header[4] = 0x08u; /* payload length 2065 (little endian) */

        h4DecoderInit(&dec);
        CHECK(h4DecoderFeed(&dec, header, 5u, &CaptureSink, &cap) == 5u);
        {
            UINT32 left = 2065u;
            while (left > 0u) {
                const UINT32 chunk = (left > sizeof(payload)) ? (UINT32)sizeof(payload) : left;
                (VOID)h4DecoderFeed(&dec, payload, chunk, &CaptureSink, &cap);
                left -= chunk;
            }
        }
        CHECK(dec.stats.oversized == 1u);
        CHECK(dec.stats.packets == 0u);
        CHECK(h4DecoderIdle(&dec) != FALSE);
        {
            const UINT8 ev[3] = { kH4Event, 0x01u, 0x00u };
            (VOID)h4DecoderFeed(&dec, ev, sizeof(ev), &CaptureSink, &cap);
            CHECK(cap.packets == 1u && cap.lastType == kH4Event && cap.lastLen == 2u);
        }
        h4DecoderReset(&dec);
        CHECK(dec.type == 0u && dec.have == 0u);
    }

    {
        /* Every IBS byte is reported at a packet boundary; a frame boundary never eats it. */
        const UINT8 ibs[3] = { 0xFCu, 0xFDu, 0xFEu };
        SinkCapture cap;
        H4Decoder dec;
        std::memset(&cap, 0, sizeof(cap));
        h4DecoderInit(&dec);
        (VOID)h4DecoderFeed(&dec, ibs, 3u, &CaptureSink, &cap);
        CHECK(cap.packets == 0u && cap.ibs == 3u);
    }
}

/* ---------------------------------------------------------------- QCA parsers */
static VOID TestQcaParsers(VOID)
{
    UINT8 ev[300];
    UINT8 ret[32];
    QcaVersion version;
    LocalVersion local;
    CHAR8 name[32];
    CHAR8 path[64];

    /* Version reply. */
    ret[0] = 0u; ret[1] = kEdlVersion; ret[2] = 0x01u;
    ret[3] = 0x34u; ret[4] = 0x12u; ret[5] = 0x00u; ret[6] = 0x00u;
    ret[7] = 0x01u; ret[8] = 0x00u;
    ret[9] = 0x00u; ret[10] = 0x02u;
    ret[11] = 0x01u; ret[12] = 0x00u; ret[13] = 0x00u; ret[14] = 0x00u;
    BuildCommandComplete(ev, kOpEdl, ret, 15u);
    CHECK(qcaParseVersion(ev, 6u + 15u, &version) != FALSE);
    CHECK(version.product == 0x00001234u);
    CHECK(version.patch == 0x0001u);
    CHECK(version.rom == 0x0200u);
    CHECK(version.soc == 0x00000001u);
    CHECK(version.controller == 0x00010200u);
    CHECK(version.romCode == 0x20u);
    ret[14] = 0x00u;
    version.romCode = 0u;
    BuildCommandComplete(ev, kOpEdl, ret, 14u);
    CHECK(qcaParseVersion(ev, 6u + 14u, &version) == FALSE);

    /* Board id. */
    ret[0] = 0u; ret[1] = kEdlBoardId; ret[2] = 0u; ret[3] = 0x00u; ret[4] = 0x2Eu;
    BuildCommandComplete(ev, kOpEdl, ret, 5u);
    {
        UINT16 boardId = 0u;
        CHECK(qcaParseBoardId(ev, 6u + 5u, &boardId) != FALSE);
        CHECK(boardId == 0x002Eu);
    }

    /* Build info: non-printable bytes become '?'. */
    ret[0] = 0u; ret[1] = kEdlBuildInfo; ret[2] = 5u;
    ret[3] = 'A'; ret[4] = 0x01u; ret[5] = 'B'; ret[6] = 'C'; ret[7] = 'D';
    BuildCommandComplete(ev, kOpEdl, ret, 8u);
    {
        CHAR8 build[16];
        CHECK(qcaParseBuildInfo(ev, 6u + 8u, build, sizeof(build)) != FALSE);
        CHECK(std::strcmp(build, "A?BCD") == 0);
    }

    /* Local version. */
    ret[0] = 0u; ret[1] = 0x0Cu; ret[2] = 0x34u; ret[3] = 0x12u; ret[4] = 0x0Cu;
    ret[5] = 0x1Du; ret[6] = 0x00u; ret[7] = 0x78u; ret[8] = 0x56u;
    BuildCommandComplete(ev, kOpReadLocalVersion, ret, 9u);
    CHECK(qcaParseLocalVersion(ev, 6u + 9u, &local) != FALSE);
    CHECK(local.hci == 0x0Cu && local.hciRevision == 0x1234u);
    CHECK(local.lmp == 0x0Cu && local.manufacturer == 0x001Du);
    CHECK(local.lmpSubversion == 0x5678u);

    /* Segment ack. */
    ret[0] = 0u; ret[1] = kEdlTlvSegment;
    BuildCommandComplete(ev, kOpEdl, ret, 2u);
    CHECK(qcaSegmentAck(ev, 6u + 2u) != FALSE);
    ret[1] = kEdlVersion;
    BuildCommandComplete(ev, kOpEdl, ret, 2u);
    CHECK(qcaSegmentAck(ev, 6u + 2u) == FALSE);

    /* Baud codes and the bounded selection. */
    {
        UINT8 code = 0u;
        CHECK(qcaBaudCode(115200u, &code) != FALSE && code == 0x00u);
        CHECK(qcaBaudCode(3200000u, &code) != FALSE && code == 0x11u);
        CHECK(qcaBaudCode(1000000u, &code) != FALSE && code == 0x0Bu);
        CHECK(qcaBaudCode(12345u, &code) == FALSE);
        CHECK(qcaSelectBaud(3200000u, &code) == 3200000u && code == 0x11u);
        CHECK(qcaSelectBaud(4000000u, &code) == 3200000u && code == 0x11u);
        CHECK(qcaSelectBaud(1000000u, &code) == 1000000u && code == 0x0Bu);
        CHECK(qcaSelectBaud(100000u, &code) == 115200u && code == 0x00u);
        CHECK(qcaSelectBaud(200000u, &code) == 115200u && code == 0x00u);

        {
            UINT8 frame[16];
            UINT8 peri[7];
            CHECK(qcaEncodeSetBaud(frame, sizeof(frame), 0x11u) == 5u);
            CHECK(frame[0] == 0x01u && frame[1] == 0x48u && frame[2] == 0xFCu);
            CHECK(frame[3] == 1u && frame[4] == 0x11u);
            CHECK(qcaEncodeSetBaud(frame, sizeof(frame), 0x12u) == 0u);
            CHECK(qcaPeriBaudFrame(peri, 0x11u) == 7u);
            CHECK(peri[0] == 0x31u && peri[1] == 0x00u && peri[2] == 0xF1u);
            CHECK(peri[3] == 0xFFu && peri[4] == 0x02u && peri[5] == 0x02u && peri[6] == 0x11u);
            CHECK(qcaPeriBaudFrame(peri, 0x12u) == 0u);
        }
    }

    /* Firmware names / paths. */
    CHECK(qcaRampatchName(name, sizeof(name), 0x20u) != FALSE);
    CHECK(std::strcmp(name, "gngbtfw20.mbn") == 0);
    CHECK(qcaNvmName(name, sizeof(name), 0x20u, 0x2Eu) != FALSE);
    CHECK(std::strcmp(name, "gngbtnv20.b2e") == 0);
    CHECK(qcaNvmName(name, sizeof(name), 0x20u, 0x00u) != FALSE);
    CHECK(std::strcmp(name, "gngbtnv20.bin") == 0);
    CHECK(qcaNvmName(name, sizeof(name), 0x20u, 0xFFFFu) != FALSE);
    CHECK(std::strcmp(name, "gngbtnv20.bin") == 0);
    CHECK(qcaFirmwarePath(path, sizeof(path), "gngbtfw20.mbn") != FALSE);
    CHECK(std::strcmp(path, "image/gngbtfw20.mbn") == 0);

    /* Download plans and per-segment acknowledgement. */
    {
        UINT8 head[16];
        DownloadPlan plan;
        std::memset(head, 0, sizeof(head));
        head[0] = 0x7Fu; head[1] = 'E'; head[2] = 'L'; head[3] = 'F';
        CHECK(qcaPlanDownload(head, 16u, 265u, FALSE, &plan) != FALSE);
        CHECK(plan.kind == kFirmwareElf && plan.mode == 3u && plan.segments == 2u);
        CHECK(qcaSegmentWaits(&plan, 0u, 243u) == FALSE);
        CHECK(qcaSegmentWaits(&plan, 1u, 22u) != FALSE);

        std::memset(head, 0, sizeof(head));
        head[0] = 2u; head[1] = 0x10u; head[2] = 0u; head[3] = 0u;
        head[14] = 1u;
        CHECK(qcaPlanDownload(head, 16u, 600u, FALSE, &plan) != FALSE);
        CHECK(plan.kind == kFirmwareTlvPatch && plan.mode == 1u && plan.segments == 3u);
        CHECK(qcaSegmentWaits(&plan, 0u, 243u) == FALSE);
        CHECK(qcaSegmentWaits(&plan, 2u, 114u) != FALSE);
        CHECK(qcaPlanDownload(head, 7u, 600u, FALSE, &plan) == FALSE);

        CHECK(qcaPlanDownload(head, 16u, 50u, TRUE, &plan) != FALSE);
        CHECK(plan.kind == kFirmwareTlvNvm && plan.mode == 0u);
        CHECK(qcaPlanDownload(head, 16u, 0u, TRUE, &plan) == FALSE);
    }

    /* NVM tag patch. */
    {
        UINT8 nvm[64];
        UINT32 at = 4u;
        NvmInfo info;
        std::memset(nvm, 0, sizeof(nvm));
        /* tag 17: HCI transport */
        nvm[at] = 17u; nvm[at + 1u] = 0u; nvm[at + 2u] = 3u; nvm[at + 3u] = 0u;
        nvm[at + 12u] = 0x00u; nvm[at + 13u] = 0x00u; nvm[at + 14u] = 0x00u;
        at += 15u;
        /* tag 2: default address */
        nvm[at] = 2u; nvm[at + 1u] = 0u; nvm[at + 2u] = 6u; nvm[at + 3u] = 0u;
        for (UINT32 i = 0u; i < 6u; ++i) {
            nvm[at + 12u + i] = (UINT8)(0x10u + i);
        }
        at += 18u;
        /* tag 27: sleep enables */
        nvm[at] = 27u; nvm[at + 1u] = 0u; nvm[at + 2u] = 1u; nvm[at + 3u] = 0u;
        nvm[at + 12u] = 0x01u;
        at += 13u;
        nvm[0] = 2u;
        nvm[1] = (UINT8)(at - 4u);
        CHECK(qcaPatchNvm(nvm, at, 0x11u, 1, 0, &info) != FALSE);
        CHECK(info.ok != FALSE && info.tags == 3u);
        CHECK(info.hasHci && info.hasBdAddr && info.hasSleep);
        CHECK(info.hciBefore == 0x00u && info.hciAfter == 0x80u);
        CHECK(info.baudBefore == 0x00u && info.baudAfter == 0x11u);
        CHECK(info.sleepBefore == 0x01u && info.sleepAfter == 0x00u);
        CHECK(info.addressOffset == 4u + 15u + 12u);
        CHECK(nvm[4u + 15u + 12u] == 0x10u);
        /* Clearing IBS. */
        CHECK(qcaPatchNvm(nvm, at, 0x11u, 0, 1, &info) != FALSE);
        CHECK(info.hciAfter == 0x00u && info.sleepAfter == 0x01u);
    }

    /* Address validation and the stable locally administered derivation. */
    {
        UINT8 addr[6] = { 0x02u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
        UINT8 derivedA[6];
        UINT8 derivedB[6];
        const UINT8 seedA[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
        const UINT8 seedB[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17 };
        const UINT8 zero[16] = { 0 };

        CHECK(addressValid(addr) != FALSE);
        addr[0] = 0x03u;
        CHECK(addressValid(addr) == FALSE);
        addr[0] = 0x00u;
        CHECK(addressValid(addr) != FALSE);
        for (UINT32 i = 0u; i < 6u; ++i) {
            addr[i] = 0u;
        }
        CHECK(addressValid(addr) == FALSE);
        for (UINT32 i = 0u; i < 6u; ++i) {
            addr[i] = 0xFFu;
        }
        CHECK(addressValid(addr) == FALSE);
        CHECK(addressValid(nullptr) == FALSE);

        CHECK(addressDeriveLocal(seedA, 16u, derivedA) != FALSE);
        CHECK(addressDeriveLocal(seedA, 16u, derivedB) != FALSE);
        CHECK(std::memcmp(derivedA, derivedB, 6u) == 0);
        CHECK(addressValid(derivedA) != FALSE);
        CHECK((derivedA[0] & 0x01u) == 0u && (derivedA[0] & 0x02u) != 0u);
        CHECK(addressDeriveLocal(seedB, 16u, derivedB) != FALSE);
        CHECK(std::memcmp(derivedA, derivedB, 6u) != 0);
        CHECK(addressDeriveLocal(zero, 16u, derivedB) == FALSE);
        CHECK(addressDeriveLocal(seedA, 7u, derivedB) == FALSE);
        CHECK(addressDeriveLocal(seedA, 16u, nullptr) == FALSE);
    }
}

/* ---------------------------------------------------------------- gates */
static VOID TestWriteGates(VOID)
{
    CHECK(bt_spmi_write_allowed(0x058Au, 0x44u, 0u) != FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x41u, 0u) != FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x42u, 0u) != FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x40u, 0u) != FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x46u, 0u) != FALSE);
    /* Non-allowed registers of the right PPID. */
    CHECK(bt_spmi_write_allowed(0x058Au, 0x04u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x05u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x08u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x10u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x43u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x45u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x47u, 0u) == FALSE);
    /* Non-EE0 owner. */
    CHECK(bt_spmi_write_allowed(0x058Au, 0x44u, 1u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x44u, 2u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Au, 0x44u, 7u) == FALSE);
    /* Other PPIDs: PMK8550 PON, a WLAN-side PMIC page, other SIDs. */
    CHECK(bt_spmi_write_allowed(0x0013u, 0x44u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x0413u, 0x44u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x058Bu, 0x44u, 0u) == FALSE);
    CHECK(bt_spmi_write_allowed(0x048Au, 0x44u, 0u) == FALSE);

    /* TLMM: only the four UART pads. WLAN_EN 16 and SW_CTRL 18 are never writable. */
    CHECK(bt_gpio_write_allowed(24u) != FALSE);
    CHECK(bt_gpio_write_allowed(25u) != FALSE);
    CHECK(bt_gpio_write_allowed(26u) != FALSE);
    CHECK(bt_gpio_write_allowed(27u) != FALSE);
    CHECK(bt_gpio_write_allowed(16u) == FALSE);
    CHECK(bt_gpio_write_allowed(18u) == FALSE);
    CHECK(bt_gpio_write_allowed(0u) == FALSE);
    CHECK(bt_gpio_write_allowed(23u) == FALSE);
    CHECK(bt_gpio_write_allowed(28u) == FALSE);
    CHECK(bt_gpio_write_allowed(103u) == FALSE);
    CHECK(tlmmPinWritable(16u) == FALSE);
    CHECK(pgWriteRegAllowed(0x45u) == FALSE);
}

/* ---------------------------------------------------------------- stage 0 */
static VOID TestStage0(VOID)
{
    Prepare("");
    CHECK(bt_init() != FALSE);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(SumReads() == 0u);
    CHECK(SumWrites() == 0u);
    {
        BtStatus st;
        CHECK(bt_get_status(&st) != FALSE);
        CHECK(st.stage == DRV_STAGE_INERT);
        CHECK(st.ready == FALSE);
        CHECK(st.surveyValid == FALSE);
    }
    bt_reset();
    CHECK(SumReads() == 0u);
    CHECK(SumWrites() == 0u);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(bt_ready() == FALSE);
    CHECK(bt_get_survey(nullptr) == FALSE);
}

/* ---------------------------------------------------------------- stage 1 */
static VOID TestStage1Survey(VOID)
{
    BtSurvey sv;
    BtStatus st;

    Prepare("piano-bt=1");
    gBoard.gcc[kGccQup2VoteReg / 4u] = 0x40Fu;
    gBoard.tlmm[tlmmCtlOffset(16u) / 4u] = 0x00000123u;
    gBoard.tlmm[tlmmIoOffset(18u) / 4u] = 0x00000002u;

    CHECK(bt_init() != FALSE);
    CHECK(bt_stage() == DRV_STAGE_SURVEY);
    CHECK(bt_get_survey(&sv) != FALSE);
    CHECK(sv.valid != FALSE);
    CHECK(sv.gccVoteWord == 0x40Fu);
    CHECK(sv.branchCbcr[0] == kCbcrClkOff && sv.branchCbcr[4] == kCbcrClkOff);
    CHECK(sv.rcgHz == 7372800u);
    CHECK(sv.dfsEnabled == FALSE && sv.dfsLevel == 0u);
    CHECK(sv.qupVersion == 0x30090000u);
    CHECK(sv.seFwRevision == 0x210u);
    CHECK(sv.pinCfg[kPinWlanEn] == 0x00000123u);
    CHECK(sv.pinIo[kPinSwCtrl] == 0x00000002u);
    CHECK(sv.smmuIdr0 == 32u && sv.smmuIdr1 == 4u);
    CHECK(sv.smmuMatches == 1u && sv.smmuSlot == 5u && sv.smmuStreamFound != FALSE);
    CHECK(sv.smmuS2cr == ((2u << 16) | 2u));
    CHECK(sv.spmiVersion == 0x70010000u && sv.spmiApidCount == 8u);
    CHECK(sv.spmiV7 != FALSE);
    CHECK(sv.btEnFound != FALSE && sv.btEnApid == 1u && sv.btEnOwner == 0u);
    CHECK(sv.btEnType == 0x10u && sv.btEnSubtype == 0x10u);
    CHECK(sv.btEnReadMask == 0x3FFu);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.stage == DRV_STAGE_SURVEY);
    CHECK(st.surveyValid != FALSE);
    CHECK(st.ready == FALSE && st.railHeld == FALSE && st.btEnHigh == FALSE);

    /* Strictly read-only: the only stores are the SPMI observer read commands. */
    CHECK(gBoard.seFifoReads == 0u);
    CHECK(gBoard.writes[0] == 0u);   /* no SE store */
    CHECK(gBoard.writes[1] == 0u);
    CHECK(gBoard.writes[2] == 0u);   /* GCC untouched */
    CHECK(gBoard.writes[3] == 0u);   /* TLMM untouched */
    CHECK(gBoard.writes[4] == 0u);
    CHECK(gBoard.writes[5] == 0u);
    CHECK(gBoard.writes[6] == 0u);
    CHECK(gBoard.writes[7] == 0u);
    CHECK(gBoard.writes[8] == 0u);   /* CNFG untouched */
    CHECK(gBoard.writes[10] == 0u);  /* CHNLS untouched */
    CHECK(gBoard.writes[9] == 10u);  /* 10 PGPIO observer reads */
    CHECK(gBoard.chnlsCmdWrites == 0u);

    bt_reset();
    CHECK(bt_stage() == DRV_STAGE_INERT);
    /* Survey stays queryable after reset. */
    CHECK(bt_get_survey(&sv) != FALSE && sv.valid != FALSE);
}

/* ---------------------------------------------------------------- stage 2 */
static VOID TestStage2Init(VOID)
{
    BtStatus st;

    Prepare("piano-bt=2");
    CHECK(bt_init() != FALSE);
    CHECK(bt_stage() == DRV_STAGE_INIT);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.stage == DRV_STAGE_INIT);
    CHECK(st.surveyValid != FALSE);
    CHECK(st.railHeld != FALSE);
    CHECK(st.railsVoted != FALSE);
    CHECK(st.railPowerOns == 1u);
    CHECK(st.btEnHigh != FALSE);
    CHECK(st.clocksRunning != FALSE);
    CHECK(st.uartReady != FALSE);
    CHECK(st.loopbackOk != FALSE);
    CHECK(st.controllerReady == FALSE);
    CHECK(st.ready == FALSE);
    CHECK(st.baud == 115200u);
    CHECK(st.serClkHz == 7372800u);
    CHECK(st.gccVoteReadback == 0x40Fu);
    CHECK(st.blockedWrites == 0u);

    /* Rails: six RPMh rail votes (one TCS transaction each). */
    CHECK(gBoard.rscControlTriggers == 6u);
    /* GCC vote + all five branches enabled. */
    CHECK(gBoard.gcc[kGccQup2VoteReg / 4u] == 0x40Fu);
    for (UINT32 i = 0u; i < kBranchCount; ++i) {
        CHECK((gBoard.gcc[kBranches[i].cbcr / 4u] & kCbcrEnable) != 0u);
    }
    /* SE6 RCG programmed to 7.3728 MHz. */
    CHECK(rcgRate(gBoard.gcc[(kGccS6Rcg + kRcgCfgOff) / 4u],
                  gBoard.gcc[(kGccS6Rcg + kRcgMOff) / 4u],
                  gBoard.gcc[(kGccS6Rcg + kRcgNOff) / 4u]) == 7372800u);
    /* BT_EN: five gated PGPIO writes only, all to APID 1, ending at the enable. */
    CHECK(gBoard.chnlsCmdWrites == 5u);
    CHECK(gBoard.lastChnlsApid == 1u);
    CHECK(gBoard.lastChnlsReg == (UINT32)kPgEn);
    CHECK(gBoard.btenLevel != FALSE);
    CHECK(gBoard.pgRegs[kPgMode] == kPgModeOutput);
    CHECK(gBoard.pgRegs[kPgVin] == kPgVin1);
    CHECK(gBoard.pgRegs[kPgPull] == kPgPullNone);
    CHECK((gBoard.pgRegs[kPgOutSrc] & kPgOutLevel) != 0u);
    CHECK(gBoard.pgRegs[kPgEn] == kPgEnabled);
    /* TLMM: the four UART pads only; WLAN_EN and SW_CTRL never written. */
    CHECK(gBoard.tlmmWrites[24] == 1u && gBoard.tlmmWrites[25] == 1u);
    CHECK(gBoard.tlmmWrites[26] == 1u && gBoard.tlmmWrites[27] == 1u);
    CHECK(gBoard.tlmmWrites[16] == 0u);
    CHECK(gBoard.tlmmWrites[18] == 0u);
    CHECK(gBoard.writes[3] == 4u);
    /* Loopback ran and was restored. */
    CHECK(gBoard.seFifoReads > 0u);
    CHECK(gBoard.se[SE_UART_LOOPBACK_CFG / 4u] == 0u);
    /* Five SPMI writes = one WDATA0 store + one CMD store each; no CNFG store. */
    CHECK(gBoard.writes[10] == 10u);
    CHECK(gBoard.writes[8] == 0u);
    CHECK(bt_ready() == FALSE);

    bt_reset();
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(gBoard.btenLevel == FALSE);
    CHECK(gArb.wcn.activeMask == 0u);
    CHECK(gBoard.chnlsCmdWrites == 6u);      /* one more store: BT_EN low */
    CHECK(gBoard.rscControlTriggers == 12u); /* six rail withdrawals */
    CHECK(gBoard.tlmmWrites[16] == 0u && gBoard.tlmmWrites[18] == 0u);
}

static VOID TestStage2RailsSharedWithWlan(VOID)
{
    BtStatus st;
    BOOL needPowerOn = FALSE;

    Prepare("piano-bt=2");
    CHECK(qcomArbiterWcnAcquire(&gArb, QCOM_WCN_CLIENT_WIFI, &needPowerOn) == QCOM_OK);
    CHECK(needPowerOn != FALSE);
    CHECK(bt_init() != FALSE);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.railHeld != FALSE);
    CHECK(st.railsVoted == FALSE); /* Wi-Fi already powered the PMU rails */
    CHECK(st.railPowerOns == 0u);
    CHECK(gBoard.rscControlTriggers == 0u); /* no rail votes from Bluetooth */
    CHECK((gArb.wcn.activeMask & ((UINT32)1u << QCOM_WCN_CLIENT_WIFI)) != 0u);
    CHECK((gArb.wcn.activeMask & ((UINT32)1u << QCOM_WCN_CLIENT_BT)) != 0u);
    bt_reset();
    CHECK(gArb.wcn.activeMask == ((UINT32)1u << QCOM_WCN_CLIENT_WIFI));
    CHECK(gBoard.rscControlTriggers == 0u); /* rails stay up for Wi-Fi */
    CHECK(gBoard.btenLevel == FALSE);
    {
        BOOL needPowerOff = FALSE;
        CHECK(qcomArbiterWcnRelease(&gArb, QCOM_WCN_CLIENT_WIFI, &needPowerOff) == QCOM_OK);
        CHECK(needPowerOff != FALSE);
    }
}

static VOID TestStage2FailurePaths(VOID)
{
    /* Loopback failure: init fails closed, rails released, BT_EN low. */
    Prepare("piano-bt=2");
    gBoard.failLoopback = TRUE;
    CHECK(bt_init() == FALSE);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(gArb.wcn.activeMask == 0u);
    CHECK(gBoard.btenLevel == FALSE);
    CHECK(bt_ready() == FALSE);

    /* Non-EE0 BT_EN owner: survey invalid, no SPMI channel write at all. */
    Prepare("piano-bt=2");
    gBoard.btEnOwnerEe0 = FALSE;
    CHECK(bt_init() == FALSE);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(gBoard.chnlsCmdWrites == 0u);
    CHECK(gArb.wcn.activeMask == 0u);

    /* Non-EE0 owner at stage 1: survey reports the owner and invalidates itself. */
    Prepare("piano-bt=1");
    gBoard.btEnOwnerEe0 = FALSE;
    CHECK(bt_init() != FALSE);
    {
        BtSurvey sv;
        CHECK(bt_get_survey(&sv) == FALSE);
        CHECK(sv.btEnFound != FALSE && sv.btEnOwner == 1u);
        CHECK(sv.valid == FALSE);
        CHECK(sv.spmiV7 != FALSE);
    }
}

/* ---------------------------------------------------------------- stage 3 */
static VOID TestStage3Active(VOID)
{
    BtStatus st;
    BtSurvey sv;

    Prepare("piano-bt=3");
    CHECK(bt_init() != FALSE);
    CHECK(bt_stage() == DRV_STAGE_ACTIVE);
    CHECK(bt_ready() != FALSE);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.controllerReady != FALSE);
    CHECK(st.firmwareReady != FALSE);
    CHECK(st.ready != FALSE);
    CHECK(st.baud == 3200000u);
    CHECK(st.serClkHz == 51200000u);
    CHECK(st.rampatchBytes == 265u);
    CHECK(st.nvmBytes == 50u);
    CHECK(st.boardId == 0x002Eu);
    CHECK(st.boardIdValid != FALSE);
    CHECK(st.addressKind == 1u); /* controller's default address kept */
    CHECK(st.addressWritten == FALSE);
    CHECK(st.addressVerified != FALSE);
    CHECK(st.qcaError == 0);
    CHECK(st.qcaStep == (INT32)kStepDone);
    CHECK(st.hciTimeouts == 0u);

    /* Controller traffic: reset x3, baud, two version reads, 3 segments, board id,
     * logging off, build info, address reads, local version. */
    CHECK(gBoard.hciResets == 3u);
    CHECK(gBoard.hciSetBaud == 1u && gBoard.lastSetBaudCode == 0x11u);
    CHECK(gBoard.hciEdlVersion == 2u);
    CHECK(gBoard.hciEdlBoard == 1u);
    CHECK(gBoard.hciEdlSegment == 3u);
    CHECK(gBoard.hciSegmentBytes == (265u + 50u));
    CHECK(gBoard.hciEdlBuild == 1u);
    CHECK(gBoard.hciLoggingOff == 1u);
    CHECK(gBoard.hciWriteBdAddr == 0u);
    CHECK(gBoard.hciReadBdAddr == 2u);
    CHECK(gBoard.hciReadLocalVersion == 1u);
    CHECK(gBoard.hciPreShutdown == 0u);
    /* The NVM was patched with the negotiated baud code 0x11. */
    CHECK(gBoard.nvm[4u + 12u] == 0x00u);
    CHECK(gBoard.nvm[4u + 13u] == 0x11u);
    /* RCG moved to 51.2 MHz and the UART follows. */
    CHECK(rcgRate(gBoard.gcc[(kGccS6Rcg + kRcgCfgOff) / 4u],
                  gBoard.gcc[(kGccS6Rcg + kRcgMOff) / 4u],
                  gBoard.gcc[(kGccS6Rcg + kRcgNOff) / 4u]) == 51200000u);
    CHECK(gBoard.tlmmWrites[16] == 0u && gBoard.tlmmWrites[18] == 0u);
    /* The default address is not present in any log or status snapshot. */
    CHECK(gBoard.logLen > 0u);
    CHECK(gBoard.logContains("controller ready") != FALSE);
    CHECK(gBoard.logContainsAddress(gBoard.controllerAddress) == FALSE);
    CHECK(StatusHasBytes(&st, gBoard.controllerAddress, 6u) == FALSE);
    CHECK(bt_get_survey(&sv) != FALSE);
    CHECK(SurveyHasBytes(&sv, gBoard.controllerAddress, 6u) == FALSE);

    /* Sleep: controller pre-shutdown, BT_EN low, WCN client released, rails withdrawn. */
    {
        const UINT32 resetsBefore = gBoard.hciResets;
        const UINT32 triggersBefore = gBoard.rscControlTriggers;
        CHECK(bt_sleep() != FALSE);
        CHECK(bt_get_status(&st) != FALSE);
        CHECK(st.sleeping != FALSE);
        CHECK(st.railHeld == FALSE);
        CHECK(st.btEnHigh == FALSE);
        CHECK(st.ready == FALSE);
        CHECK(st.sleeps == 1u);
        CHECK(gBoard.hciPreShutdown == 1u);
        CHECK(gBoard.btenLevel == FALSE);
        CHECK(gArb.wcn.activeMask == 0u);
        CHECK(gBoard.rscControlTriggers == triggersBefore + 6u);
        CHECK(gBoard.tlmmWrites[16] == 0u && gBoard.tlmmWrites[18] == 0u);
        CHECK(bt_ready() == FALSE);
        /* Sleep is idempotent. */
        CHECK(bt_sleep() != FALSE);
        CHECK(gBoard.hciPreShutdown == 1u);
        CHECK(bt_wake() != FALSE);
        CHECK(bt_stage() == DRV_STAGE_ACTIVE);
        CHECK(bt_ready() != FALSE);
        CHECK(bt_get_status(&st) != FALSE);
        CHECK(st.sleeping == FALSE);
        CHECK(st.railHeld != FALSE);
        CHECK(st.btEnHigh != FALSE);
        CHECK(st.wakes == 1u);
        CHECK(gBoard.btenLevel != FALSE);
        CHECK(gBoard.hciResets > resetsBefore);
        CHECK((gArb.wcn.activeMask & ((UINT32)1u << QCOM_WCN_CLIENT_BT)) != 0u);
    }

    bt_reset();
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.railHeld == FALSE && st.btEnHigh == FALSE && st.ready == FALSE);
    CHECK(gBoard.btenLevel == FALSE);
    CHECK(gArb.wcn.activeMask == 0u);
    CHECK(gBoard.tlmmWrites[16] == 0u && gBoard.tlmmWrites[18] == 0u);
    CHECK(bt_get_survey(&sv) != FALSE && sv.valid != FALSE);
}

static VOID TestStage3AddressesNeverLogged(VOID)
{
    BtStatus st;
    BtSurvey sv;
    UINT8 derivedFirst[6];

    /* Private unit address supplied by the injected address source. */
    Prepare("piano-bt=3");
    {
        static const UINT8 privateAddress[6] = { 0x4Au, 0x3Bu, 0x2Cu, 0x1Du, 0x0Eu, 0x7Fu };
        std::memcpy(gBoard.privateAddress, privateAddress, 6u);
        gBoard.hasPrivateAddress = TRUE;
        CHECK(addressValid(privateAddress) != FALSE);
        CHECK(bt_init() != FALSE);
        CHECK(bt_get_status(&st) != FALSE);
        CHECK(st.addressKind == 2u);
        CHECK(st.addressWritten != FALSE);
        CHECK(st.addressVerified != FALSE);
        CHECK(gBoard.hciWriteBdAddr == 1u);
        CHECK(gBoard.hasWrittenAddress != FALSE);
        CHECK(std::memcmp(gBoard.writtenAddress, privateAddress, 6u) == 0);
        CHECK(std::memcmp(gBoard.controllerAddress, privateAddress, 6u) == 0);
        CHECK(gBoard.logContainsAddress(privateAddress) == FALSE);
        CHECK(StatusHasBytes(&st, privateAddress, 6u) == FALSE);
        CHECK(bt_get_survey(&sv) != FALSE);
        CHECK(SurveyHasBytes(&sv, privateAddress, 6u) == FALSE);
        CHECK(gBoard.logContains("4a3b2c") == FALSE);
        CHECK(gBoard.logContains("4A3B2C") == FALSE);
        CHECK(gBoard.logContains("4a:3b:2c") == FALSE);
    }
    bt_reset();

    /* Invalid controller default + no private address -> stable locally administered
     * fallback derived from the chip seed, written and verified. */
    Prepare("piano-bt=3");
    std::memset(gBoard.controllerAddress, 0, 6u);
    CHECK(bt_init() != FALSE);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.addressKind == 3u);
    CHECK(st.addressWritten != FALSE);
    CHECK(st.addressVerified != FALSE);
    CHECK(gBoard.hasWrittenAddress != FALSE);
    CHECK(addressValid(gBoard.writtenAddress) != FALSE);
    CHECK((gBoard.writtenAddress[0] & 0x03u) == 0x02u);
    std::memcpy(derivedFirst, gBoard.writtenAddress, 6u);
    CHECK(gBoard.logContainsAddress(derivedFirst) == FALSE);
    CHECK(StatusHasBytes(&st, derivedFirst, 6u) == FALSE);
    CHECK(gBoard.hciWriteBdAddr == 1u);
    bt_reset();

    /* Same seed, same controller: the fallback is stable. */
    Prepare("piano-bt=3");
    std::memset(gBoard.controllerAddress, 0, 6u);
    CHECK(bt_init() != FALSE);
    CHECK(gBoard.hasWrittenAddress != FALSE);
    CHECK(std::memcmp(gBoard.writtenAddress, derivedFirst, 6u) == 0);
    CHECK(gBoard.logContainsAddress(derivedFirst) == FALSE);
    bt_reset();

    /* A different seed yields a different locally administered address. */
    Prepare("piano-bt=3");
    std::memset(gBoard.controllerAddress, 0, 6u);
    gBoard.seed[15] = (UINT8)(gBoard.seed[15] + 1u);
    CHECK(bt_init() != FALSE);
    CHECK(gBoard.hasWrittenAddress != FALSE);
    CHECK(std::memcmp(gBoard.writtenAddress, derivedFirst, 6u) != 0);
    CHECK((gBoard.writtenAddress[0] & 0x03u) == 0x02u);
    bt_reset();
}

static VOID TestStage3BaudBounded(VOID)
{
    BtStatus st;

    Prepare("piano-bt=3 piano-bt-baud=1000000");
    CHECK(bt_init() != FALSE);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.baud == 1000000u);
    CHECK(st.serClkHz == 32000000u);
    CHECK(gBoard.hciSetBaud == 1u);
    CHECK(gBoard.lastSetBaudCode == 0x0Bu);
    CHECK(bt_ready() != FALSE);
    bt_reset();

    /* A requested rate that is not a controller baud code stays at 115200. */
    Prepare("piano-bt=3 piano-bt-baud=200000");
    CHECK(bt_init() != FALSE);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.baud == 115200u);
    CHECK(st.serClkHz == 7372800u);
    CHECK(gBoard.hciSetBaud == 0u);
    CHECK(bt_ready() != FALSE);
    bt_reset();
}

static VOID TestStage3FailureTick(VOID)
{
    BtStatus st;

    /* A silent controller: the first reset is noted, the version times out, closed. */
    Prepare("piano-bt=3");
    gBoard.failHci = TRUE;
    CHECK(bt_init() == FALSE);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(bt_get_status(&st) != FALSE);
    CHECK(st.qcaError == (INT32)kQcaErrTimeout);
    CHECK(st.qcaStep == (INT32)kStepVersion);
    CHECK(st.ready == FALSE);
    CHECK(gBoard.btenLevel == FALSE);
    CHECK(gArb.wcn.activeMask == 0u);
    CHECK(gBoard.tlmmWrites[16] == 0u && gBoard.tlmmWrites[18] == 0u);
}

int main(void)
{
    TestH4Codec();
    TestQcaParsers();
    TestWriteGates();
    TestStage0();
    TestStage1Survey();
    TestStage2Init();
    TestStage2RailsSharedWithWlan();
    TestStage2FailurePaths();
    TestStage3Active();
    TestStage3AddressesNeverLogged();
    TestStage3BaudBounded();
    TestStage3FailureTick();

    bt_bind_ops(nullptr);
    if (gFailures != 0) {
        std::printf("bt_test: FAIL (%d/%d failed)\n", gFailures, gChecks);
        return 1;
    }
    std::printf("bt_test: PASS: %d checks\n", gChecks);
    return 0;
}
