/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* bt_fake_board.h — host model of the WCN7860 Bluetooth board for the ASan/UBSan tests.
 *
 * One FakeBoard instance owns every register window (plain arrays) and the small pieces
 * of behaviour the driver depends on:
 *   - GCC votes/CBCRs/RCG (branch enable read-back, RCG update completes immediately);
 *   - TLMM writes counted per GPIO;
 *   - SPMI v7 CORE/CNFG/observer/channel model (PPID 0x58A, configurable EE owner,
 *     observer register reads, gated channel writes recorded);
 *   - RPMh APPS RSC DRV-2 TCS completion model for the six rail votes;
 *   - QUPv3 GENI UART FIFO/loopback model and a tiny HCI/QCA controller that answers
 *     the set-up sequence (version, board id, segments, build info, baud, address...);
 *   - two synthetic in-memory firmware files under image/ (no proprietary content);
 *   - a log sink so tests can prove BD_ADDR bytes never reach it.
 */
#pragma once
#ifndef BLUETOOTH_BT_FAKE_BOARD_H
#define BLUETOOTH_BT_FAKE_BOARD_H

#include <cstring>

#include "types.h"
#include "BtDriver.h"
#include "BtProtocol.h"
#include "BtHardware.h"
#include "geni/QcomGeniSe.h"
#include "geni/QcomGeniUart.h"
#include "spmi/QcomSpmiV7.h"
#include "arbiter/QcomBusArbiter.h"

namespace btfake {

using namespace bt;

struct FakeBoard {
    static constexpr UINT32 kSeWords = 0x4000u / 4u;
    static constexpr UINT32 kWrapWords = 0x2000u / 4u;
    static constexpr UINT32 kGccWords = 0x60000u / 4u;
    static constexpr UINT32 kTlmmWords = 0x120000u / 4u;
    static constexpr UINT32 kSmmuWords = 0x100000u / 4u;
    static constexpr UINT32 kCmdDbWords = 0x20000u / 4u;
    static constexpr UINT32 kRscWords = 0x10000u / 4u;
    static constexpr UINT32 kSpmiCoreWords = 0x3000u / 4u;
    static constexpr UINT32 kSpmiCnfgWords = 0x4000u / 4u;
    static constexpr UINT32 kSpmiObsWords = 0x80000u / 4u;
    static constexpr UINT32 kSpmiChnlsWords = 0x400000u / 4u;

    UINT32 se[kSeWords];
    UINT32 wrap[kWrapWords];
    UINT32 gcc[kGccWords];
    UINT32 tlmm[kTlmmWords];
    UINT32 smmu[kSmmuWords];
    UINT32 cmdDb[kCmdDbWords];
    UINT32 rsc[kRscWords];
    UINT32 spmiCore[kSpmiCoreWords];
    UINT32 spmiCnfg[kSpmiCnfgWords];
    UINT32 spmiObs[kSpmiObsWords];
    UINT32 spmiChnls[kSpmiChnlsWords];

    /* Counters / visible state. */
    UINT32 reads[11];
    UINT32 writes[11];
    UINT32 seFifoReads;
    UINT32 tlmmWrites[32];
    UINT32 chnlsCmdWrites;
    UINT32 obsCmdWrites;
    UINT32 rscControlTriggers;
    UINT32 hciResets;
    UINT32 hciSetBaud;
    UINT32 hciWriteBdAddr;
    UINT32 hciReadBdAddr;
    UINT32 hciReadLocalVersion;
    UINT32 hciEdlVersion;
    UINT32 hciEdlBoard;
    UINT32 hciEdlSegment;
    UINT32 hciEdlBuild;
    UINT32 hciLoggingOff;
    UINT32 hciPreShutdown;
    UINT32 hciSegmentBytes;
    UINT32 lastSetBaudCode;
    UINT32 obsReg;
    UINT32 lastChnlsApid;
    UINT32 lastChnlsReg;
    UINT32 lastChnlsLen;

    /* Model configuration. */
    BOOL btEnOwnerEe0;
    UINT32 btEnApid;
    BOOL hasPrivateAddress;
    UINT8 privateAddress[6];
    BOOL hasSeed;
    UINT8 seed[16];
    UINT32 seedLen;
    BOOL hasRampatch;
    BOOL hasNvm;
    BOOL failHci;
    BOOL failLoopback;
    BOOL loopbackMode;
    BOOL hasWrittenAddress;
    UINT8 writtenAddress[6];
    UINT8 controllerAddress[6];
    UINT8 pgRegs[256];
    BOOL btenLevel;

    /* UART RX FIFO (4 bytes per word, valid count per word). */
    UINT32 rxWords[512];
    UINT8 rxValid[512];
    UINT32 rxHead;
    UINT32 rxTail;
    UINT32 rxCount;
    UINT32 rxPartial;
    UINT32 rxPartialLen;
    BOOL txDone;
    BOOL rampMode3;
    UINT32 rampSegmentBytes;

    /* HCI host command assembler. */
    UINT32 cmdState;
    UINT8 cmdHdr[3];
    UINT32 cmdHave;
    UINT8 cmdParam[256];
    UINT32 cmdParamHave;
    UINT32 cmdParamLen;
    UINT16 cmdOpcode;

    /* Firmware image model. */
    UINT8 rampatch[320];
    UINT32 rampatchSize;
    UINT8 nvm[96];
    UINT32 nvmSize;

    /* Log sink. */
    CHAR8 logBuf[4096];
    UINT32 logLen;
    UINT32 logOverflow;

    BtFirmwareReader firmware;
    BtAddressSource addressSource;

    FakeBoard()
        : btEnOwnerEe0(TRUE), btEnApid(1u), hasPrivateAddress(FALSE), hasSeed(TRUE),
          seedLen(16u), hasRampatch(TRUE), hasNvm(TRUE), failHci(FALSE), failLoopback(FALSE),
          loopbackMode(FALSE), hasWrittenAddress(FALSE), btenLevel(FALSE), rxHead(0u),
          rxTail(0u), rxCount(0u), rxPartial(0u), rxPartialLen(0u), txDone(FALSE),
          cmdState(0u), cmdHave(0u),
          cmdParamHave(0u), cmdParamLen(0u), cmdOpcode(0u), rampatchSize(0u), nvmSize(0u),
          logLen(0u), logOverflow(0u)
    {
        std::memset(privateAddress, 0, sizeof(privateAddress));
        std::memset(seed, 0, sizeof(seed));
        std::memset(writtenAddress, 0, sizeof(writtenAddress));
        std::memset(controllerAddress, 0, sizeof(controllerAddress));
        std::memset(pgRegs, 0, sizeof(pgRegs));
        std::memset(rampatch, 0, sizeof(rampatch));
        std::memset(nvm, 0, sizeof(nvm));
        logBuf[0] = 0;
        reset();
    }

    /* ---------------------------------------------------------------- setup / reset */
    void reset()
    {
        std::memset(se, 0, sizeof(se));
        std::memset(wrap, 0, sizeof(wrap));
        std::memset(gcc, 0, sizeof(gcc));
        std::memset(tlmm, 0, sizeof(tlmm));
        std::memset(smmu, 0, sizeof(smmu));
        std::memset(cmdDb, 0, sizeof(cmdDb));
        std::memset(rsc, 0, sizeof(rsc));
        std::memset(spmiCore, 0, sizeof(spmiCore));
        std::memset(spmiCnfg, 0, sizeof(spmiCnfg));
        std::memset(spmiObs, 0, sizeof(spmiObs));
        std::memset(spmiChnls, 0, sizeof(spmiChnls));
        std::memset(reads, 0, sizeof(reads));
        std::memset(writes, 0, sizeof(writes));
        std::memset(tlmmWrites, 0, sizeof(tlmmWrites));
        std::memset(pgRegs, 0, sizeof(pgRegs));
        std::memset(rxWords, 0, sizeof(rxWords));
        std::memset(rxValid, 0, sizeof(rxValid));
        std::memset(writtenAddress, 0, sizeof(writtenAddress));
        seFifoReads = 0u;
        chnlsCmdWrites = 0u;
        obsCmdWrites = 0u;
        rscControlTriggers = 0u;
        hciResets = 0u;
        hciSetBaud = 0u;
        hciWriteBdAddr = 0u;
        hciReadBdAddr = 0u;
        hciReadLocalVersion = 0u;
        hciEdlVersion = 0u;
        hciEdlBoard = 0u;
        hciEdlSegment = 0u;
        hciEdlBuild = 0u;
        hciLoggingOff = 0u;
        hciPreShutdown = 0u;
        hciSegmentBytes = 0u;
        lastSetBaudCode = 0u;
        obsReg = 0u;
        lastChnlsApid = 0u;
        lastChnlsReg = 0u;
        lastChnlsLen = 0u;
        rxHead = 0u;
        rxTail = 0u;
        rxCount = 0u;
        rxPartial = 0u;
        rxPartialLen = 0u;
        txDone = FALSE;
        rampMode3 = FALSE;
        rampSegmentBytes = 0u;
        cmdState = 0u;
        cmdHave = 0u;
        cmdParamHave = 0u;
        cmdParamLen = 0u;
        cmdOpcode = 0u;
        failHci = FALSE;
        failLoopback = FALSE;
        btEnOwnerEe0 = TRUE;
        loopbackMode = FALSE;
        hasWrittenAddress = FALSE;
        hasPrivateAddress = FALSE;
        btenLevel = FALSE;
        logLen = 0u;
        logOverflow = 0u;
        logBuf[0] = 0;

        /* SPMI v7 arbiter: version 0x70010000, 8 APIDs, BT_EN at APID 1. */
        spmiCore[0] = 0x70010000u;
        spmiCore[1] = 8u;
        spmiCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + btEnApid] =
            (UINT32)((UINT32)kBtEnPpid << QCOM_SPMI_PPID_SHIFT);
        spmiCnfg[btEnApid] = 0u; /* EE0 */
        spmiObs[((btEnApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_STATUS) >> 2] =
            QCOM_SPMI_STATUS_DONE;
        spmiObs[((btEnApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_RDATA0) >> 2] = 0x10u;

        /* GCC: RCG seeded at the 115200 rate (7.3728 MHz). */
        gcc[(kGccS6Rcg + kRcgCfgOff) / 4u] = (6u << kRcgCfgSourceShift) | 1u | (2u << kRcgCfgModeShift);
        gcc[(kGccS6Rcg + kRcgMOff) / 4u] = 384u;
        gcc[(kGccS6Rcg + kRcgNOff) / 4u] = (~(15625u - 384u)) & 0xFFFFu;
        gcc[(kGccS6Rcg + kRcgDOff) / 4u] = (~15625u) & 0xFFFFu;
        for (UINT32 i = 0u; i < kBranchCount; ++i) {
            gcc[kBranches[i].cbcr / 4u] = kCbcrClkOff;
        }

        /* QUP2 wrapper / SE6 revision. */
        wrap[kQupHwVersionReg / 4u] = 0x30090000u;
        se[SE_GENI_FW_REVISION / 4u] = (2u << QCOM_GENI_FW_PROTO_SHIFT) | 0x10u;

        /* Apps SMMU: one SMR slot (5) matches stream 0x423. */
        smmu[kSmmuIdr0 / 4u] = 32u;
        smmu[kSmmuIdr1 / 4u] = 4u;
        smmu[kSmmuIdr2 / 4u] = 0x00120000u;
        smmu[(kSmmuSmrBase + 4u * 5u) / 4u] = kSmmuSmrValid | (UINT32)kSmmuSid;
        smmu[(kSmmuS2CrBase + 4u * 5u) / 4u] = (2u << 16) | 2u;

        /* RPMh APPS RSC DRV-2: hw major 3, 3 TCS, 3 commands/TCS. */
        rsc[0] = 3u << 16;
        rsc[3] = (3u << 12) | (3u << 27);
        seedCmdDb();

        /* BT_EN PGPIO register file. */
        pgRegs[kPgType] = kPgTypeGpio;
        pgRegs[kPgSubtype] = kPgSubtypeFirst;
        pgRegs[kPgStatus1] = 0u;
        pgRegs[kPgRtSts] = 0u;
        pgRegs[kPgMode] = kPgModeOutput;
        pgRegs[kPgVin] = kPgVin1;
        pgRegs[kPgPull] = kPgPullNone;
        pgRegs[kPgOutSrc] = 0u;
        pgRegs[kPgDigOut] = 0u;
        pgRegs[kPgEn] = kPgEnabled;

        /* Synthetic unit address (same shape as a real public address, not a real one). */
        controllerAddress[0] = 0x02u;
        controllerAddress[1] = 0x00u;
        controllerAddress[2] = 0x00u;
        controllerAddress[3] = 0x00u;
        controllerAddress[4] = 0x00u;
        controllerAddress[5] = 0x01u;

        const UINT8 defaultSeed[16] = { 's', 'e', 'e', 'd', '-', 't', 'e', 's', 't', '-',
                                        '0', '1', '2', '3', '4', '5' };
        std::memcpy(seed, defaultSeed, sizeof(seed));
        seedLen = 16u;
        hasSeed = TRUE;
        hasRampatch = TRUE;
        hasNvm = TRUE;

        buildFiles();
    }

    /* Minimal AOP cmd-db: one slave with the six rail VRM resources (no aux levels). */
    void seedCmdDb()
    {
        cmdDb[1] = QCOM_RPMH_CMD_DB_MAGIC;
        cmdDb[2] = 1u | (0u << 16);                 /* slave: sid 1, heads offset 0 */
        cmdDb[3] = 144u | ((UINT32)kRailCount << 16); /* data offset 144, entries */
        for (UINT32 i = 0u; i < kRailCount; ++i) {
            const UINT32 base = (QCOM_RPMH_CMD_DB_HEADER / 4u) +
                                i * (QCOM_RPMH_CMD_DB_ENTRY_BYTES / 4u);
            const CHAR8 *name = kRails[i].resource;
            UINT32 w0 = 0u;
            UINT32 w1 = 0u;
            UINT32 nameLen = 0u;
            while (nameLen < 8u && name[nameLen] != 0) {
                ++nameLen;
            }
            for (UINT32 c = 0u; c < 8u; ++c) {
                const UINT32 ch = (c < nameLen) ? (UINT8)name[c] : 0u;
                if (c < 4u) {
                    w0 |= ch << (8u * c);
                } else {
                    w1 |= ch << (8u * (c - 4u));
                }
            }
            cmdDb[base + 0u] = w0;
            cmdDb[base + 1u] = w1;
            cmdDb[base + 2u] = 0u;        /* priority 0 */
            cmdDb[base + 3u] = 0u;        /* priority 1 */
            cmdDb[base + 4u] = 0x00010000u + i * 0x100u; /* resource address */
            cmdDb[base + 5u] = 0u;        /* auxLen 0, auxOff 0 */
        }
    }

    void buildFiles()
    {
        /* Rampatch: an ELF-looking 265-byte file (2 segments; mode 3). */
        rampatchSize = 265u;
        std::memset(rampatch, 0, sizeof(rampatch));
        rampatch[0] = 0x7Fu;
        rampatch[1] = 'E';
        rampatch[2] = 'L';
        rampatch[3] = 'F';
        for (UINT32 i = 4u; i < rampatchSize; ++i) {
            rampatch[i] = (UINT8)(0x30u + (i & 0x2Fu));
        }
        /* NVM: type 2 tag list with tags 17 (HCI), 2 (default address), 27 (sleep). */
        nvmSize = 0u;
        std::memset(nvm, 0, sizeof(nvm));
        {
            UINT32 at = 4u;
            const UINT8 hciTag[3] = { 0x00u, 0x11u, 0x00u };
            const UINT8 addrTag[6] = { 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u };
            const UINT8 sleepTag[1] = { 0x00u };
            putTag(&at, kTagHci, hciTag, 3u);
            putTag(&at, kTagBdAddr, addrTag, 6u);
            putTag(&at, kTagDeepSleep, sleepTag, 1u);
            nvm[0] = 2u;
            nvm[1] = (UINT8)(at - 4u);
            nvm[2] = 0u;
            nvm[3] = 0u;
            nvmSize = at;
        }
    }

    void putTag(UINT32 *at, UINT16 id, const UINT8 *data, UINT16 len)
    {
        UINT32 p = *at;
        nvm[p] = (UINT8)(id & 0xFFu);
        nvm[p + 1u] = (UINT8)(id >> 8);
        nvm[p + 2u] = (UINT8)(len & 0xFFu);
        nvm[p + 3u] = (UINT8)(len >> 8);
        for (UINT32 i = 0u; i < 8u; ++i) {
            nvm[p + 4u + i] = 0u;
        }
        for (UINT32 i = 0u; i < (UINT32)len; ++i) {
            nvm[p + 12u + i] = data[i];
        }
        *at = p + 12u + (UINT32)len;
    }

    /* ---------------------------------------------------------------- firmware reader */
    static BOOL FwSize(VOID *ctx, const CHAR8 *path, UINT32 *outBytes)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        if (b == 0 || path == 0 || outBytes == 0) {
            return FALSE;
        }
        if (std::strcmp(path, "image/gngbtfw20.mbn") == 0) {
            if (b->hasRampatch == FALSE) {
                return FALSE;
            }
            *outBytes = b->rampatchSize;
            return TRUE;
        }
        if (std::strcmp(path, "image/gngbtnv20.b2e") == 0) {
            if (b->hasNvm == FALSE) {
                return FALSE;
            }
            *outBytes = b->nvmSize;
            return TRUE;
        }
        return FALSE;
    }

    static BOOL FwRead(VOID *ctx, const CHAR8 *path, UINT32 offset, UINT8 *dst, UINT32 length)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        const UINT8 *src = 0;
        UINT32 size = 0u;
        if (b == 0 || path == 0 || dst == 0) {
            return FALSE;
        }
        if (std::strcmp(path, "image/gngbtfw20.mbn") == 0) {
            src = b->rampatch;
            size = b->rampatchSize;
        } else if (std::strcmp(path, "image/gngbtnv20.b2e") == 0) {
            src = b->nvm;
            size = b->nvmSize;
        } else {
            return FALSE;
        }
        if (offset > size || length > size - offset) {
            return FALSE;
        }
        std::memcpy(dst, src + offset, length);
        return TRUE;
    }

    static BOOL GetAddress(VOID *ctx, UINT8 out[6])
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        if (b == 0 || b->hasPrivateAddress == FALSE) {
            return FALSE;
        }
        std::memcpy(out, b->privateAddress, 6u);
        return TRUE;
    }

    static BOOL GetSeed(VOID *ctx, UINT8 *out, UINT32 cap, UINT32 *outLen)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        if (b == 0 || b->hasSeed == FALSE || out == 0 || outLen == 0 ||
            cap < b->seedLen) {
            return FALSE;
        }
        std::memcpy(out, b->seed, b->seedLen);
        *outLen = b->seedLen;
        return TRUE;
    }

    static VOID Log(VOID *ctx, UINT32 level, const CHAR8 *text)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        (VOID)level;
        if (b == 0 || text == 0) {
            return;
        }
        while (*text != 0) {
            if (b->logLen + 1u < (UINT32)sizeof(b->logBuf)) {
                b->logBuf[b->logLen++] = *text;
                b->logBuf[b->logLen] = 0;
            } else {
                ++b->logOverflow;
            }
            ++text;
        }
    }

    /* ---------------------------------------------------------------- callbacks */
    static UINT32 Rd(VOID *ctx, UINT32 window, UINT32 offset)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        if (b == 0 || window >= 11u) {
            return 0u;
        }
        ++b->reads[window];
        switch (window) {
        case 0u: return b->SeRead(offset);
        case 1u: return b->wrap[(offset >> 2) % kWrapWords];
        case 2u: return b->GccRead(offset);
        case 3u: return b->tlmm[(offset >> 2) % kTlmmWords];
        case 4u: return b->smmu[(offset >> 2) % kSmmuWords];
        case 5u: return b->cmdDb[(offset >> 2) % kCmdDbWords];
        case 6u: return b->rsc[(offset >> 2) % kRscWords];
        case 7u: return b->spmiCore[(offset >> 2) % kSpmiCoreWords];
        case 8u: return b->CnfRead(offset);
        case 9u: return b->ObsRead(offset);
        case 10u: return b->ChnlsRead(offset);
        default: return 0u;
        }
    }

    static VOID Wr(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
    {
        FakeBoard *b = static_cast<FakeBoard *>(ctx);
        if (b == 0 || window >= 11u) {
            return;
        }
        ++b->writes[window];
        switch (window) {
        case 0u: b->SeWrite(offset, value); break;
        case 1u: b->wrap[(offset >> 2) % kWrapWords] = value; break;
        case 2u: b->GccWrite(offset, value); break;
        case 3u: b->TlmmWrite(offset, value); break;
        case 4u: b->smmu[(offset >> 2) % kSmmuWords] = value; break;
        case 5u: b->cmdDb[(offset >> 2) % kCmdDbWords] = value; break;
        case 6u: b->RscWrite(offset, value); break;
        case 7u: b->spmiCore[(offset >> 2) % kSpmiCoreWords] = value; break;
        case 8u: b->spmiCnfg[(offset >> 2) % kSpmiCnfgWords] = value; break;
        case 9u: b->ObsWrite(offset, value); break;
        case 10u: b->ChnlsWrite(offset, value); break;
        default: break;
        }
    }

    static VOID Ud(VOID *ctx, UINT32 microseconds)
    {
        (VOID)ctx;
        (VOID)microseconds;
    }

    static VOID Sleep(VOID *ctx, UINT32 milliseconds)
    {
        (VOID)ctx;
        (VOID)milliseconds;
    }

    BtOps makeOps(QcomBusArbiter *arb)
    {
        firmware.ctx = this;
        firmware.size = &FakeBoard::FwSize;
        firmware.read = &FakeBoard::FwRead;
        addressSource.ctx = this;
        addressSource.getAddress = &FakeBoard::GetAddress;
        addressSource.getSeed = &FakeBoard::GetSeed;
        BtOps ops;
        std::memset(&ops, 0, sizeof(ops));
        ops.ctx = this;
        ops.rd32 = &FakeBoard::Rd;
        ops.wr32 = &FakeBoard::Wr;
        ops.udelay = &FakeBoard::Ud;
        ops.sleepMs = &FakeBoard::Sleep;
        ops.firmware = &firmware;
        ops.address = &addressSource;
        ops.arbiter = arb;
        ops.log = &FakeBoard::Log;
        return ops;
    }

    /* ---------------------------------------------------------------- SE / UART model */
    UINT32 SeRead(UINT32 offset)
    {
        const UINT32 index = (offset >> 2) % kSeWords;
        if (offset == SE_GENI_FW_REVISION) {
            return (2u << QCOM_GENI_FW_PROTO_SHIFT) | 0x10u;
        }
        if (offset == SE_GENI_HW_PARAM_0) {
            return (16u << QCOM_GENI_FIFO_DEPTH_SHIFT) | (8u << QCOM_GENI_FIFO_WIDTH_SHIFT);
        }
        if (offset == SE_GENI_HW_PARAM_1) {
            return 16u << QCOM_GENI_FIFO_DEPTH_SHIFT;
        }
        if (offset == SE_GENI_M_IRQ_STATUS) {
            return (txDone != FALSE) ? 1u : 0u;
        }
        if (offset == SE_GENI_TX_FIFO_STATUS) {
            ++seFifoReads;
            return 0u;
        }
        if (offset == SE_GENI_RX_FIFO_STATUS) {
            ++seFifoReads;
            FlushRxPartial();
            if (rxCount == 0u) {
                return 0u;
            }
            {
                UINT32 status = rxCount | QCOM_GENI_RX_FIFO_LAST;
                const UINT32 lastIndex = (rxHead + rxCount - 1u) % 512u;
                const UINT32 valid = (UINT32)rxValid[lastIndex];
                if (valid != 4u) {
                    status |= (valid & 7u) << QCOM_GENI_RX_FIFO_LAST_VALID_SHIFT;
                }
                return status;
            }
        }
        if (offset == SE_GENI_RX_FIFO) {
            ++seFifoReads;
            if (rxCount == 0u) {
                return 0u;
            }
            {
                const UINT32 word = rxWords[rxHead];
                rxHead = (rxHead + 1u) % 512u;
                --rxCount;
                return word;
            }
        }
        return se[index];
    }

    void SeWrite(UINT32 offset, UINT32 value)
    {
        se[(offset >> 2) % kSeWords] = value;
        if (offset == SE_GENI_M_IRQ_CLEAR) {
            txDone = FALSE;
        } else if (offset == SE_GENI_M_CMD0) {
            txDone = TRUE;
        } else if (offset == SE_UART_LOOPBACK_CFG) {
            loopbackMode = ((value & 3u) != 0u) ? TRUE : FALSE;
        } else if (offset == SE_GENI_TX_FIFO) {
            txDone = TRUE;
            const UINT8 byte = (UINT8)(value & 0xFFu);
            if (loopbackMode != FALSE) {
                if (failLoopback == FALSE) {
                    PushRxBytePacked(byte);
                }
            } else {
                HciByte(byte);
            }
        }
    }

    void PushRxWord(UINT32 word, UINT32 valid)
    {
        if (rxCount >= 512u) {
            return;
        }
        rxWords[rxTail] = word;
        rxValid[rxTail] = (UINT8)valid;
        rxTail = (rxTail + 1u) % 512u;
        ++rxCount;
    }

    void FlushRxPartial()
    {
        if (rxPartialLen != 0u) {
            PushRxWord(rxPartial, rxPartialLen);
            rxPartial = 0u;
            rxPartialLen = 0u;
        }
    }

    /* Packs single bytes into the configured four-byte FIFO words. */
    void PushRxBytePacked(UINT8 byte)
    {
        rxPartial |= (UINT32)byte << (8u * rxPartialLen);
        ++rxPartialLen;
        if (rxPartialLen == 4u) {
            PushRxWord(rxPartial, 4u);
            rxPartial = 0u;
            rxPartialLen = 0u;
        }
    }

    void PushRxBytes(const UINT8 *bytes, UINT32 len)
    {
        UINT32 i = 0u;
        while (i < len) {
            UINT32 n = 4u;
            UINT32 w = 0u;
            if (len - i < 4u) {
                n = len - i;
            }
            for (UINT32 k = 0u; k < n; ++k) {
                w |= (UINT32)bytes[i + k] << (8u * k);
            }
            PushRxWord(w, n);
            i += n;
        }
    }

    /* ---------------------------------------------------------------- HCI / QCA controller */
    void HciByte(UINT8 b)
    {
        if (cmdState == 0u) {
            if (b == 0x01u) {
                cmdState = 1u;
                cmdHave = 0u;
            }
            return;
        }
        if (cmdState == 1u) {
            cmdHdr[cmdHave++] = b;
            if (cmdHave < 3u) {
                return;
            }
            cmdOpcode = (UINT16)((UINT16)cmdHdr[0] | ((UINT16)cmdHdr[1] << 8));
            cmdParamLen = (UINT32)cmdHdr[2];
            cmdHave = 0u;
            if (cmdParamLen == 0u) {
                cmdState = 0u;
                HandleCommand(cmdOpcode, cmdParam, 0u);
            } else {
                cmdState = 2u;
                cmdParamHave = 0u;
            }
            return;
        }
        if (cmdState == 2u) {
            if (cmdParamHave < (UINT32)sizeof(cmdParam)) {
                cmdParam[cmdParamHave] = b;
            }
            ++cmdParamHave;
            if (cmdParamHave >= cmdParamLen) {
                cmdState = 0u;
                HandleCommand(cmdOpcode, cmdParam, cmdParamLen);
            }
        }
    }

    void SendCc(UINT16 opcode, const UINT8 *ret, UINT32 retLen)
    {
        UINT8 ev[300];
        if (retLen > 250u) {
            return;
        }
        ev[0] = 0x04u;
        ev[1] = 0x0Eu;
        ev[2] = (UINT8)(4u + retLen);
        ev[3] = 1u;
        ev[4] = (UINT8)(opcode & 0xFFu);
        ev[5] = (UINT8)(opcode >> 8);
        ev[6] = (UINT8)retLen;
        for (UINT32 i = 0u; i < retLen; ++i) {
            ev[7u + i] = ret[i];
        }
        PushRxBytes(ev, 7u + retLen);
    }

    void SendStatus(UINT16 opcode, UINT8 status)
    {
        SendCc(opcode, &status, 1u);
    }

    void SendEdl(UINT8 sub, const UINT8 *ret, UINT32 retLen)
    {
        UINT8 r[280];
        r[0] = 0u;
        r[1] = sub;
        for (UINT32 i = 0u; i < retLen; ++i) {
            r[2u + i] = ret[i];
        }
        SendCc(0xFC00u, r, 2u + retLen);
    }

    void HandleCommand(UINT16 opcode, const UINT8 *params, UINT32 plen)
    {
        if (failHci != FALSE) {
            return;
        }
        switch (opcode) {
        case 0x0C03u:
            ++hciResets;
            SendStatus(opcode, 0u);
            break;
        case 0x1001u: {
            static const UINT8 ret[9] = { 0u, 0x0Cu, 0x34u, 0x12u, 0x0Cu,
                                          0x1Du, 0x00u, 0x78u, 0x56u };
            ++hciReadLocalVersion;
            SendCc(opcode, ret, 9u);
            break;
        }
        case 0x1009u: {
            UINT8 ret[7];
            ++hciReadBdAddr;
            ret[0] = 0u;
            for (UINT32 i = 0u; i < 6u; ++i) {
                ret[1u + i] = controllerAddress[i];
            }
            SendCc(opcode, ret, 7u);
            break;
        }
        case 0xFC00u:
            HandleEdl(params, plen);
            break;
        case 0xFC48u:
            ++hciSetBaud;
            if (plen >= 1u) {
                lastSetBaudCode = params[0];
            }
            SendStatus(opcode, 0u);
            break;
        case 0xFC14u:
            ++hciWriteBdAddr;
            if (plen >= 6u) {
                for (UINT32 i = 0u; i < 6u; ++i) {
                    controllerAddress[i] = params[i];
                    writtenAddress[i] = params[i];
                }
                hasWrittenAddress = TRUE;
            }
            SendStatus(opcode, 0u);
            break;
        case 0xFC17u:
            ++hciLoggingOff;
            SendStatus(opcode, 0u);
            break;
        case 0xFC08u:
            ++hciPreShutdown;
            SendStatus(opcode, 0u);
            break;
        default:
            SendStatus(opcode, 0u);
            break;
        }
    }

    void HandleEdl(const UINT8 *params, UINT32 plen)
    {
        const UINT8 sub = (plen >= 1u) ? params[0] : 0xFFu;

        if (sub == 0x19u) {
            static const UINT8 ret[13] = { 0x01u, 0x34u, 0x12u, 0x00u, 0x00u, 0x01u, 0x00u,
                                           0x00u, 0x02u, 0x01u, 0x00u, 0x00u, 0x00u };
            ++hciEdlVersion;
            rampMode3 = TRUE;
            rampSegmentBytes = 0u;
            SendEdl(sub, ret, 13u);
        } else if (sub == 0x23u) {
            static const UINT8 ret[3] = { 0x00u, 0x00u, 0x2Eu };
            ++hciEdlBoard;
            rampMode3 = FALSE;
            rampSegmentBytes = 0u;
            SendEdl(sub, ret, 3u);
        } else if (sub == 0x1Eu) {
            const UINT32 len = (plen >= 2u) ? (UINT32)params[1] : 0u;
            BOOL ack = TRUE;
            ++hciEdlSegment;
            hciSegmentBytes += len;
            if (rampMode3 != FALSE) {
                rampSegmentBytes += len;
                /* Mode 3: a full non-final segment is not acknowledged. */
                ack = ((len < kQcaSegmentMax) || (rampSegmentBytes >= rampatchSize)) ? TRUE : FALSE;
            }
            if (ack != FALSE) {
                SendEdl(sub, 0, 0u);
            }
        } else if (sub == 0x20u) {
            static const UINT8 text[] = "WCN7860-TEST";
            UINT8 ret[32];
            ++hciEdlBuild;
            ret[0] = (UINT8)(sizeof(text) - 1u);
            for (UINT32 i = 0u; i < sizeof(text) - 1u; ++i) {
                ret[1u + i] = text[i];
            }
            SendEdl(sub, ret, (UINT32)(sizeof(text) - 1u) + 1u);
        } else if (sub == 0x28u) {
            SendEdl(sub, 0, 0u);
        } else {
            SendEdl(sub, 0, 0u);
        }
    }

    /* ---------------------------------------------------------------- SPMI / PMIC model */
    UINT32 CnfRead(UINT32 offset)
    {
        if (offset == 4u * btEnApid) {
            return (btEnOwnerEe0 != FALSE) ? 0u : 1u;
        }
        return spmiCnfg[(offset >> 2) % kSpmiCnfgWords];
    }

    UINT32 ObsRead(UINT32 offset)
    {
        const UINT32 inCh = offset & (QCOM_SPMI_OBS_STRIDE - 1u);
        if (inCh == QCOM_SPMI_OBS_STATUS) {
            return QCOM_SPMI_STATUS_DONE;
        }
        if (inCh == QCOM_SPMI_OBS_RDATA0) {
            if (obsReg < (UINT32)sizeof(pgRegs)) {
                return pgRegs[obsReg];
            }
            return 0u;
        }
        return spmiObs[(offset >> 2) % kSpmiObsWords];
    }

    void ObsWrite(UINT32 offset, UINT32 value)
    {
        spmiObs[(offset >> 2) % kSpmiObsWords] = value;
        const UINT32 inCh = offset & (QCOM_SPMI_OBS_STRIDE - 1u);
        if (inCh == QCOM_SPMI_OBS_CMD) {
            ++obsCmdWrites;
            obsReg = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK;
        }
    }

    UINT32 ChnlsRead(UINT32 offset)
    {
        const UINT32 apid = offset / QCOM_SPMI_CHNL_STRIDE;
        const UINT32 inCh = offset % QCOM_SPMI_CHNL_STRIDE;
        if (inCh == QCOM_SPMI_CH_STATUS) {
            if (apid == lastChnlsApid && chnlsCmdWrites != 0u) {
                return QCOM_SPMI_STATUS_DONE;
            }
            return 0u;
        }
        return spmiChnls[(offset >> 2) % kSpmiChnlsWords];
    }

    void ChnlsWrite(UINT32 offset, UINT32 value)
    {
        const UINT32 apid = offset / QCOM_SPMI_CHNL_STRIDE;
        const UINT32 inCh = offset % QCOM_SPMI_CHNL_STRIDE;
        spmiChnls[(offset >> 2) % kSpmiChnlsWords] = value;
        if (inCh == QCOM_SPMI_CH_CMD) {
            ++chnlsCmdWrites;
            lastChnlsApid = apid;
            lastChnlsReg = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK;
            lastChnlsLen = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
            if (lastChnlsReg < (UINT32)sizeof(pgRegs)) {
                pgRegs[lastChnlsReg] = (UINT8)(spmiChnls[((apid * QCOM_SPMI_CHNL_STRIDE) +
                                                           QCOM_SPMI_CH_WDATA0) >> 2] & 0xFFu);
                if (lastChnlsReg == kPgOutSrc) {
                    btenLevel = ((pgRegs[lastChnlsReg] & kPgOutLevel) != 0u) ? TRUE : FALSE;
                }
            }
        }
    }

    /* ---------------------------------------------------------------- GCC / TLMM / RSC */
    UINT32 GccRead(UINT32 offset)
    {
        const UINT32 index = (offset >> 2) % kGccWords;
        for (UINT32 i = 0u; i < kBranchCount; ++i) {
            if (offset == kBranches[i].cbcr && (gcc[index] & kCbcrEnable) != 0u) {
                return (gcc[index] & ~kCbcrClkOff) | kCbcrEnable;
            }
        }
        return gcc[index];
    }

    void GccWrite(UINT32 offset, UINT32 value)
    {
        const UINT32 index = (offset >> 2) % kGccWords;
        if (offset == kGccS6Rcg + kRcgCmdOff) {
            gcc[index] = value & ~kRcgCmdUpdate; /* update completes at once */
        } else {
            gcc[index] = value;
        }
    }

    void TlmmWrite(UINT32 offset, UINT32 value)
    {
        tlmm[(offset >> 2) % kTlmmWords] = value;
        if (offset >= kTlmmGpioOffset) {
            const UINT32 gpio = (offset - kTlmmGpioOffset) / kTlmmPinStride;
            if (gpio < 32u) {
                ++tlmmWrites[gpio];
            }
        }
    }

    void RscWrite(UINT32 offset, UINT32 value)
    {
        rsc[(offset >> 2) % kRscWords] = value;
        if (offset >= QCOM_SOC_APPS_RSC_TCS_OFFSET) {
            const UINT32 rel = offset - QCOM_SOC_APPS_RSC_TCS_OFFSET;
            const UINT32 slot = rel / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
            const UINT32 inTcs = rel % QCOM_SOC_APPS_RSC_TCS_DISTANCE;
            if (slot < 3u && inTcs == 0x24u) {
                const UINT32 base = QCOM_SOC_APPS_RSC_TCS_OFFSET +
                                    slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
                if ((value & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u) {
                    ++rscControlTriggers;
                    rsc[(base + 0x28u) >> 2] = 1u;
                    for (UINT32 c = 0u; c < 3u; ++c) {
                        rsc[(base + 0x40u + c * 24u) >> 2] = 0x00010100u;
                    }
                } else if (value == 0u) {
                    rsc[(base + 0x28u) >> 2] = 0u;
                    for (UINT32 c = 0u; c < 3u; ++c) {
                        rsc[(base + 0x40u + c * 24u) >> 2] = 0u;
                    }
                }
            }
        }
    }

    /* ---------------------------------------------------------------- test helpers */
    BOOL logContains(const CHAR8 *needle) const
    {
        const UINT32 n = (UINT32)std::strlen(needle);
        if (n == 0u) {
            return TRUE;
        }
        for (UINT32 i = 0u; i + n <= logLen; ++i) {
            if (std::memcmp(logBuf + i, needle, n) == 0) {
                return TRUE;
            }
        }
        return FALSE;
    }

    BOOL logContainsBytes(const UINT8 *bytes, UINT32 len) const
    {
        if (len == 0u) {
            return TRUE;
        }
        for (UINT32 i = 0u; i + len <= logLen; ++i) {
            if (std::memcmp(logBuf + i, bytes, len) == 0) {
                return TRUE;
            }
        }
        return FALSE;
    }

    /* Formats the address in the usual hex shapes (and its reverse) and checks the log. */
    BOOL logContainsAddress(const UINT8 addr[6]) const
    {
        CHAR8 hex[32];
        UINT8 reversed[6];
        for (UINT32 r = 0u; r < 2u; ++r) {
            const UINT8 *a = addr;
            if (r == 1u) {
                for (UINT32 i = 0u; i < 6u; ++i) {
                    reversed[i] = addr[5u - i];
                }
                a = reversed;
            }
            if (logContainsBytes(a, 6u) != FALSE) {
                return TRUE;
            }
            {
                UINT32 at = 0u;
                for (UINT32 i = 0u; i < 6u; ++i) {
                    const CHAR8 *digits = "0123456789abcdef";
                    hex[at++] = digits[(a[i] >> 4) & 0x0Fu];
                    hex[at++] = digits[a[i] & 0x0Fu];
                }
                hex[at] = 0;
                if (logContains(hex) != FALSE) {
                    return TRUE;
                }
                at = 0u;
                for (UINT32 i = 0u; i < 6u; ++i) {
                    if (i != 0u) {
                        hex[at++] = ':';
                    }
                    hex[at++] = "0123456789abcdef"[(a[i] >> 4) & 0x0Fu];
                    hex[at++] = "0123456789abcdef"[a[i] & 0x0Fu];
                }
                hex[at] = 0;
                if (logContains(hex) != FALSE) {
                    return TRUE;
                }
                at = 0u;
                for (UINT32 i = 0u; i < 6u; ++i) {
                    const CHAR8 *up = "0123456789ABCDEF";
                    hex[at++] = up[(a[i] >> 4) & 0x0Fu];
                    hex[at++] = up[a[i] & 0x0Fu];
                }
                hex[at] = 0;
                if (logContains(hex) != FALSE) {
                    return TRUE;
                }
            }
        }
        return FALSE;
    }
};

} /* namespace btfake */

#endif /* BLUETOOTH_BT_FAKE_BOARD_H */
