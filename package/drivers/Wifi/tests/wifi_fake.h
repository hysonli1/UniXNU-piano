/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wifi_fake.h — host-test model of the SM8750 PCIe0 / WCN7860 register file.
 *
 * Shared by tests/wifi_test.cpp (portable driver, via WifiOps callbacks) and
 * tests/wifi_xnu_test.cpp (override WifiOps).  It models only what the driver touches:
 * GCC GDSC power state, TLMM pin IO masking, endpoint BAR0 sizing, SPMI observer read
 * commands, RPMh TCS command completion, and the MHI/BHI/BHIe device side of the boot
 * (status words, READY, SBL/AMSS execution environments, BHIe vector status).  Not Apple
 * or Qualcomm code; host tests only.
 */
#ifndef WIFI_TEST_FAKE_H
#define WIFI_TEST_FAKE_H

#include "types.h"
#include "WifiHardware.h"
#include "WifiLinkModel.h"
#include "smmu/QcomAppsSmmu.h"
#include "pcie/QcomPcieRc.h"
#include "spmi/QcomSpmiV7.h"
#include "rpmh/QcomRpmh.h"

#include <stdlib.h>
#include <string.h>

static constexpr UINT32 kFakeSmmuIdr0 = 0x40000010u; /* 16 SMRs, S1TS */
static constexpr UINT32 kFakeSmmuIdr1 = 0x00000004u; /* 4 CBs, table pages 2 */
static constexpr UINT32 kFakeSmmuIdr2 = 0x00001001u; /* 4K pages, 36-bit IAS */
static constexpr UINT32 kFakeBarMask = 0xFFF00000u;  /* 1 MiB BAR0 */
static constexpr UINT32 kFakeBhiOff = 0x100u;
static constexpr UINT32 kFakeBhieOff = 0x224u;
static constexpr UINT32 kFakeRscHwVersion = 0x00030000u; /* major 3 */
static constexpr UINT32 kFakeRscHwConfig = 0x80003000u;  /* ncmd 16, ntcs 3 */
static constexpr UINT32 kFakeTcsCtrl = 0x24u;
static constexpr UINT32 kFakeTcsStatus = 0x28u;
static constexpr UINT32 kFakeTcsEnable = 0x2Cu;
static constexpr UINT32 kFakeTcsWait = 0x20u;
static constexpr UINT32 kFakeTcsCmdMsg = 0x34u;
static constexpr UINT32 kFakeTcsCmdAddr = 0x38u;
static constexpr UINT32 kFakeTcsCmdData = 0x3Cu;
static constexpr UINT32 kFakeTcsCmdStatus = 0x40u;
static constexpr UINT32 kFakeTcsStride = 24u;

struct WifiPinEvent {
    UINT32 gpio;
    UINT32 level;
};

struct WifiFake {
    UINT8  *w[WIFI_WIN_COUNT];
    UINT32  bytes[WIFI_WIN_COUNT];
    UINT32  reads[WIFI_WIN_COUNT];
    UINT32  writes[WIFI_WIN_COUNT];
    UINT32  writeLog[8192];
    UINT32  writeLogCount;
    UINT32  clockUs;

    BOOL    gccPowered;

    UINT32  barMask;
    BOOL    barProbing;

    UINT8   spmiRegs[16][256];
    UINT32  spmiRdata[16][2];
    UINT32  spmiReads;

    UINT32  rpmhAddr[512];
    UINT32  rpmhData[512];
    UINT32  rpmhCount;

    WifiPinEvent pinLog[256];
    UINT32  pinLogCount;

    UINT32  bhiImgSize;
    UINT32  bhiAddrLo;
    UINT32  bhiAddrHi;
    UINT32  bhieVecSize;
    UINT32  bhieAddrLo;
    UINT32  bhieAddrHi;
    UINT32  bhiDoorbells;
    UINT32  bhieDoorbells;
};

static inline UINT32 WifiFakeGet32(const WifiFake *f, UINT32 window, UINT32 off)
{
    UINT32 v = 0u;
    if (f == 0 || window >= WIFI_WIN_COUNT || off + 4u > f->bytes[window]) {
        return 0u;
    }
    memcpy(&v, f->w[window] + off, sizeof(v));
    return v;
}

static inline VOID WifiFakePut32(WifiFake *f, UINT32 window, UINT32 off, UINT32 v)
{
    if (f == 0 || window >= WIFI_WIN_COUNT || off + 4u > f->bytes[window]) {
        return;
    }
    memcpy(f->w[window] + off, &v, sizeof(v));
}

static inline VOID WifiFakeBuildCmdDb(WifiFake *f)
{
    UINT8 *db = f->w[WIFI_WIN_CMD_DB];
    const UINT32 dataOff = 0x1000u;
    UINT32 i;

    memset(db, 0, f->bytes[WIFI_WIN_CMD_DB]);
    /* header: magic at +4 */
    {
        const UINT32 magic = 0x0C0330DBu;
        memcpy(db + 4, &magic, 4);
    }
    /* slave 0: id 1, heads at 0, data at dataOff, 8 entries */
    {
        UINT16 h[4];
        h[0] = 1u;
        h[1] = 0u;
        h[2] = (UINT16)dataOff;
        h[3] = (UINT16)WIFI_RAIL_COUNT;
        memcpy(db + 8, h, sizeof(h));
    }
    for (i = 0u; i < WIFI_RAIL_COUNT; ++i) {
        UINT8 *e = db + 144u + i * 24u;
        const UINT32 addr = 0x10000u + i * 0x100u;
        UINT16 auxLen = 0u;
        UINT16 auxOff = 0u;
        const CHAR8 *name = kWifiRails[i].cmdDb;
        UINT32 n;
        for (n = 0u; n < 8u && name[n] != 0; ++n) {
            e[n] = (UINT8)name[n];
        }
        memcpy(e + 16, &addr, 4);
        memcpy(e + 20, &auxLen, 2);
        memcpy(e + 22, &auxOff, 2);
    }
}

static inline VOID WifiFakeInit(WifiFake *f)
{
    UINT32 i;

    memset(f, 0, sizeof(*f));
    for (i = 0u; i < WIFI_WIN_COUNT; ++i) {
        UINT32 b = kWifiWindows[i].minBytes;
        b = (b + 3u) & ~3u;
        if (b < 0x1000u) {
            b = 0x1000u;
        }
        f->bytes[i] = b;
        f->w[i] = (UINT8 *)calloc((size_t)b, 1u);
        if (f->w[i] == 0) {
            abort();
        }
    }
}

static inline VOID WifiFakeFree(WifiFake *f)
{
    UINT32 i;
    for (i = 0u; i < WIFI_WIN_COUNT; ++i) {
        free(f->w[i]);
        f->w[i] = 0;
    }
}

static inline VOID WifiFakeResetCounts(WifiFake *f)
{
    UINT32 i;
    for (i = 0u; i < WIFI_WIN_COUNT; ++i) {
        f->reads[i] = 0u;
        f->writes[i] = 0u;
    }
    f->writeLogCount = 0u;
    f->spmiReads = 0u;
    f->rpmhCount = 0u;
    f->pinLogCount = 0u;
    f->bhiDoorbells = 0u;
    f->bhieDoorbells = 0u;
}

static inline VOID WifiFakeSetPowered(WifiFake *f, BOOL powered)
{
    f->gccPowered = powered;
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_COLLAPSE,
                  powered ? 0u : (WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY));
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_VOTE8, powered ? WIFI_GCC_VOTE8_BITS : 0u);
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_VOTE0, powered ? WIFI_GCC_VOTE0_BITS : 0u);
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC, powered ? WIFI_GCC_GDSC_PWR_ON : 0u);
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_GDSC + WIFI_GCC_GDSC_CFG_OFFSET,
                  powered ? WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE : 0u);
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC,
                  powered ? WIFI_GCC_GDSC_PWR_ON : 0u);
    WifiFakePut32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_GDSC + WIFI_GCC_GDSC_CFG_OFFSET,
                  powered ? WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE : 0u);
    WifiFakePut32(f, WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF,
                  powered ? WIFI_TCSR_PCIE0_CLKREF_ENABLE : 0u);
}

static inline VOID WifiFakeSeed(WifiFake *f, BOOL powered)
{
    UINT32 i;

    for (i = 0u; i < WIFI_WIN_COUNT; ++i) {
        memset(f->w[i], 0, f->bytes[i]);
    }
    memset(f->spmiRegs, 0, sizeof(f->spmiRegs));
    memset(f->spmiRdata, 0, sizeof(f->spmiRdata));
    WifiFakeResetCounts(f);
    f->clockUs = 1000000u;
    f->barMask = kFakeBarMask;
    f->barProbing = FALSE;
    f->bhiImgSize = 0u;
    f->bhiAddrLo = 0u;
    f->bhiAddrHi = 0u;
    f->bhieVecSize = 0u;
    f->bhieAddrLo = 0u;
    f->bhieAddrHi = 0u;
    WifiFakeSetPowered(f, powered);

    /* GCC: GDSC power is modelled from gccPowered in WifiFakeRead; block resets 0. */
    /* TLMM: PERST# released and WLAN_EN high after a previous boot. */
    WifiFakePut32(f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_PERST),
                  wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE));
    WifiFakePut32(f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST), 2u);
    WifiFakePut32(f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_WLAN_EN),
                  wifiPinConfig(-1, WIFI_PIN_FUNC_GPIO, 2u, TRUE));
    WifiFakePut32(f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN), 2u);
    WifiFakePut32(f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_CLKREQ),
                  wifiPinConfig(1, WIFI_PIN_FUNC_CLKREQ, 2u, FALSE));

    /* PARF / DBI / PHY survey state. */
    WifiFakePut32(f, WIFI_WIN_PARF, WIFI_PARF_DEVICE_TYPE, WIFI_PARF_DEVICE_TYPE_RC);
    WifiFakePut32(f, WIFI_WIN_PARF, WIFI_PARF_LTSSM, WIFI_PARF_LTSSM_STATE_L0);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_ID, 0x00000F1Du);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_PORT_DEBUG1,
                  QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, WIFI_DBI_BUS_NUMBERS, 0u);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, WIFI_DBI_CAP_PTR, 0x40u);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, 0x40u, WIFI_PCI_CAP_ID_PCIE);
    WifiFakePut32(f, WIFI_WIN_DM_CORE, 0x40u + WIFI_PCI_CAP_LINK_CTL2, 0u);
    WifiFakePut32(f, WIFI_WIN_PHY, QCOM_PCIE_PHY_PCS_STATUS1, 0u);
    /* MHI register block: offsets of BHI and BHIe inside BAR0 (BAR0 is at MEM base). */
    WifiFakePut32(f, WIFI_WIN_MEM, WIFI_MHI_BHI_OFF, kFakeBhiOff);
    WifiFakePut32(f, WIFI_WIN_MEM, WIFI_MHI_BHIE_OFF, kFakeBhieOff);

    /* Endpoint config space: vendor/device and BAR0 sizing. */
    WifiFakePut32(f, WIFI_WIN_CONF, WIFI_PCI_CFG_ID, WIFI_ENDPOINT_ID);
    WifiFakePut32(f, WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0, 0u);
    WifiFakePut32(f, WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND, 0u);

    /* Apps SMMU: 16 SMRs, 4 CBs, an existing root-port bypass entry. */
    WifiFakePut32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR0, kFakeSmmuIdr0);
    WifiFakePut32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR1, kFakeSmmuIdr1);
    WifiFakePut32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR2, kFakeSmmuIdr2);
    WifiFakePut32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE + 0u,
                  QCOM_SMMU_SMR_VALID | (UINT32)WIFI_SMMU_STREAM_ROOT);
    WifiFakePut32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_S2CR_BASE + 0u, 1u << 16); /* bypass */

    /* SPMI: 8 APIDs, one per rail, EE0 owned. */
    WifiFakePut32(f, WIFI_WIN_SPMI_CORE, QCOM_SPMI_CORE_VERSION_OFF, 0x70000000u);
    WifiFakePut32(f, WIFI_WIN_SPMI_CORE, QCOM_SPMI_CORE_COUNT_OFF, WIFI_RAIL_COUNT);
    for (i = 0u; i < WIFI_RAIL_COUNT; ++i) {
        const UINT16 ppid = wifiRailPpid(&kWifiRails[i]);
        const UINT32 map = (((UINT32)ppid) << 8) | 1u;
        UINT8 *regs = f->spmiRegs[i];
        const UINT16 mv = kWifiRails[i].minMv;
        WifiFakePut32(f, WIFI_WIN_SPMI_CORE, QCOM_SPMI_APID_MAP_OFF + 4u * i, map);
        WifiFakePut32(f, WIFI_WIN_SPMI_CNFG, 4u * i, 0u);
        regs[WIFI_SPMI_REG_TYPE] = (kWifiRails[i].smps != 0u) ? (UINT8)0x03u : (UINT8)0x04u;
        regs[WIFI_SPMI_REG_STATUS] = WIFI_SPMI_STATUS_READY;
        regs[WIFI_SPMI_REG_VOLTAGE_LO] = (UINT8)(mv & 0xFFu);
        regs[WIFI_SPMI_REG_VOLTAGE_LO + 1u] = (UINT8)((mv >> 8) & 0xFFu);
        regs[WIFI_SPMI_REG_MODE] = 0x07u;
        regs[WIFI_SPMI_REG_ENABLE] = WIFI_SPMI_ENABLE_BIT;
    }

    WifiFakeBuildCmdDb(f);
    WifiFakePut32(f, WIFI_WIN_RSC_DRV2, QCOM_RPMH_RSC_HW_VERSION, kFakeRscHwVersion);
    WifiFakePut32(f, WIFI_WIN_RSC_DRV2, QCOM_RPMH_RSC_HW_CONFIG, kFakeRscHwConfig);
}

static inline VOID WifiFakeLogWrite(WifiFake *f, UINT32 window, UINT32 off, UINT32 value)
{
    if (f->writeLogCount < (UINT32)(sizeof(f->writeLog) / sizeof(f->writeLog[0]))) {
        f->writeLog[f->writeLogCount++] = (window << 24) | (off & 0x00FFFFFFu);
    }
    (VOID)value;
}

static inline VOID WifiFakeRscWrite(WifiFake *f, UINT32 off, UINT32 value)
{
    const UINT32 tcsBlock = QCOM_SOC_APPS_RSC_TCS_OFFSET;

    if (off == tcsBlock + QCOM_RPMH_DRV_IRQ_CLEAR ||
        off == tcsBlock + QCOM_RPMH_DRV_IRQ_STATUS) {
        return; /* keep the DRV IRQ status clear */
    }
    if (off >= tcsBlock && off < tcsBlock + QCOM_SOC_APPS_RSC_ACTIVE_TCS * 0x2A0u) {
        const UINT32 slot = (off - tcsBlock) / 0x2A0u;
        const UINT32 sub = (off - tcsBlock) % 0x2A0u;
        const UINT32 slotBase = tcsBlock + slot * 0x2A0u;
        UINT32 i;
        if (sub == kFakeTcsCtrl) {
            WifiFakePut32(f, WIFI_WIN_RSC_DRV2, slotBase + kFakeTcsCtrl, value);
            if ((value & (1u << 24)) != 0u) {
                WifiFakePut32(f, WIFI_WIN_RSC_DRV2, slotBase + kFakeTcsStatus, 1u);
                for (i = 0u; i < 16u; ++i) {
                    WifiFakePut32(f, WIFI_WIN_RSC_DRV2,
                                  slotBase + kFakeTcsCmdStatus + i * kFakeTcsStride,
                                  QCOM_RPMH_CMD_STATUS_DONE);
                }
            } else if (value == 0u) {
                WifiFakePut32(f, WIFI_WIN_RSC_DRV2, slotBase + kFakeTcsStatus, 0u);
                WifiFakePut32(f, WIFI_WIN_RSC_DRV2, slotBase + kFakeTcsEnable, 0u);
                WifiFakePut32(f, WIFI_WIN_RSC_DRV2, slotBase + kFakeTcsWait, 0u);
                for (i = 0u; i < 16u; ++i) {
                    WifiFakePut32(f, WIFI_WIN_RSC_DRV2,
                                  slotBase + kFakeTcsCmdStatus + i * kFakeTcsStride, 0u);
                }
            }
            return;
        }
        for (i = 0u; i < 16u; ++i) {
            if (sub == kFakeTcsCmdData + i * kFakeTcsStride) {
                const UINT32 addr =
                    WifiFakeGet32(f, WIFI_WIN_RSC_DRV2,
                                  slotBase + kFakeTcsCmdAddr + i * kFakeTcsStride);
                if (f->rpmhCount < (UINT32)(sizeof(f->rpmhAddr) / sizeof(f->rpmhAddr[0]))) {
                    f->rpmhAddr[f->rpmhCount] = addr;
                    f->rpmhData[f->rpmhCount] = value;
                    f->rpmhCount++;
                }
                break;
            }
        }
    }
    WifiFakePut32(f, WIFI_WIN_RSC_DRV2, off, value);
}

static inline VOID WifiFakeSpmiWrite(WifiFake *f, UINT32 off, UINT32 value)
{
    UINT8 *base = f->w[WIFI_WIN_SPMI_OBS];
    const UINT32 apid = off / 0x20u;
    const UINT32 sub = off % 0x20u;

    (VOID)base;
    if (sub != 0x00u || apid >= 16u) {
        return;
    }
    {
        const UINT32 cmd = value;
        const UINT32 op = (cmd >> 27) & 0x1Fu;
        const UINT32 reg = (cmd >> 4) & 0xFFu;
        const UINT32 len = (cmd & 7u) + 1u;
        if (op == 1u) {
            UINT32 i;
            UINT32 w0 = 0u;
            UINT32 w1 = 0u;
            f->spmiReads++;
            for (i = 0u; i < len && i < 4u; ++i) {
                w0 |= (UINT32)f->spmiRegs[apid][(reg + i) & 0xFFu] << (8u * i);
            }
            for (; i < len && i < 8u; ++i) {
                w1 |= (UINT32)f->spmiRegs[apid][(reg + i) & 0xFFu] << (8u * (i - 4u));
            }
            f->spmiRdata[apid][0] = w0;
            f->spmiRdata[apid][1] = w1;
        }
    }
}

static inline VOID WifiFakeMhiWrite(WifiFake *f, UINT32 off, UINT32 value)
{
    UINT8 *m = f->w[WIFI_WIN_MEM];

    memcpy(m + off, &value, 4);
    if (off == WIFI_MHI_CTRL) {
        if ((((value >> WIFI_MHI_STATE_SHIFT) & 0xFFu) == WIFI_MHI_STATE_M0) &&
            (value & WIFI_MHI_CTRL_RESET) == 0u) {
            UINT32 ee = WIFI_MHI_EE_SBL;
            memcpy(m + kFakeBhiOff + WIFI_BHI_EXEC_ENV, &ee, 4);
        }
        return;
    }
    if (off == kFakeBhiOff + WIFI_BHI_IMG_ADDR_LO) {
        f->bhiAddrLo = value;
        return;
    }
    if (off == kFakeBhiOff + WIFI_BHI_IMG_ADDR_HI) {
        f->bhiAddrHi = value;
        return;
    }
    if (off == kFakeBhiOff + WIFI_BHI_IMG_SIZE) {
        f->bhiImgSize = value;
        return;
    }
    if (off == kFakeBhiOff + WIFI_BHI_IMG_TX_DB) {
        UINT32 st = WIFI_MHI_XFER_SUCCESS << 30;
        UINT32 mhi = WIFI_MHI_STATUS_READY | (WIFI_MHI_STATE_READY << WIFI_MHI_STATE_SHIFT);
        f->bhiDoorbells++;
        memcpy(m + kFakeBhiOff + WIFI_BHI_STATUS, &st, 4);
        memcpy(m + WIFI_MHI_STATUS, &mhi, 4);
        return;
    }
    if (off == kFakeBhieOff + WIFI_BHIE_TX_VEC_ADDR_LO) {
        f->bhieAddrLo = value;
        return;
    }
    if (off == kFakeBhieOff + WIFI_BHIE_TX_VEC_ADDR_HI) {
        f->bhieAddrHi = value;
        return;
    }
    if (off == kFakeBhieOff + WIFI_BHIE_TX_VEC_SIZE) {
        f->bhieVecSize = value;
        return;
    }
    if (off == kFakeBhieOff + WIFI_BHIE_TX_VEC_DB) {
        UINT32 st = ((UINT32)WIFI_MHI_XFER_SUCCESS << 30) | (value & WIFI_MHI_SEQ_MASK);
        UINT32 ee = WIFI_MHI_EE_AMSS;
        f->bhieDoorbells++;
        memcpy(m + kFakeBhieOff + WIFI_BHIE_TX_VEC_STATUS, &st, 4);
        memcpy(m + kFakeBhiOff + WIFI_BHI_EXEC_ENV, &ee, 4);
        return;
    }
}

static inline UINT32 WifiFakeRead(WifiFake *f, UINT32 window, UINT32 off)
{
    UINT32 v;

    if (f == 0 || window >= WIFI_WIN_COUNT) {
        return 0u;
    }
    f->reads[window]++;
    if (window == WIFI_WIN_GCC) {
        if (off == WIFI_GCC_COLLAPSE) {
            return WifiFakeGet32(f, window, off);
        }
        if (off == WIFI_GCC_PCIE0_GDSC) {
            return f->gccPowered ? WIFI_GCC_GDSC_PWR_ON : 0u;
        }
        if (off == WIFI_GCC_PCIE0_GDSC + WIFI_GCC_GDSC_CFG_OFFSET) {
            return f->gccPowered ? WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE : 0u;
        }
        if (off == WIFI_GCC_PCIE0_PHY_GDSC) {
            return f->gccPowered ? WIFI_GCC_GDSC_PWR_ON : 0u;
        }
        if (off == WIFI_GCC_PCIE0_PHY_GDSC + WIFI_GCC_GDSC_CFG_OFFSET) {
            return f->gccPowered ? WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE : 0u;
        }
        return WifiFakeGet32(f, window, off);
    }
    if (window == WIFI_WIN_TLMM) {
        return WifiFakeGet32(f, window, off);
    }
    if (window == WIFI_WIN_CONF && off == WIFI_PCI_CFG_BAR0 && f->barProbing != (BOOL)0) {
        return f->barMask;
    }
    if (window == WIFI_WIN_SPMI_OBS) {
        const UINT32 apid = off / 0x20u;
        const UINT32 sub = off % 0x20u;
        if (apid < 16u) {
            if (sub == QCOM_SPMI_OBS_STATUS) {
                return QCOM_SPMI_STATUS_DONE;
            }
            if (sub == QCOM_SPMI_OBS_RDATA0) {
                return f->spmiRdata[apid][0];
            }
            if (sub == QCOM_SPMI_OBS_RDATA1) {
                return f->spmiRdata[apid][1];
            }
        }
        return 0u;
    }
    if (window == WIFI_WIN_RSC_DRV2) {
        const UINT32 tcsBlock = QCOM_SOC_APPS_RSC_TCS_OFFSET;
        if (off == tcsBlock + QCOM_RPMH_DRV_IRQ_STATUS) {
            return 0u;
        }
        return WifiFakeGet32(f, window, off);
    }
    v = WifiFakeGet32(f, window, off);
    return v;
}

static inline VOID WifiFakeWrite(WifiFake *f, UINT32 window, UINT32 off, UINT32 value)
{
    if (f == 0 || window >= WIFI_WIN_COUNT) {
        return;
    }
    f->writes[window]++;
    WifiFakeLogWrite(f, window, off, value);
    if (window == WIFI_WIN_GCC) {
        if (off == WIFI_GCC_COLLAPSE) {
            WifiFakePut32(f, window, off, value);
            f->gccPowered = (((value & (WIFI_GCC_COLLAPSE_PCIE0 |
                                        WIFI_GCC_COLLAPSE_PCIE0_PHY)) == 0u)
                                 ? TRUE
                                 : FALSE);
            return;
        }
        if (off == WIFI_GCC_PCIE0_AUX_RCG || off == WIFI_GCC_PCIE0_RCHNG_RCG) {
            /* The RCG update completes immediately in the model. */
            WifiFakePut32(f, window, off, value & ~WIFI_GCC_RCG_CMD_UPDATE);
            return;
        }
        WifiFakePut32(f, window, off, value);
        return;
    }
    if (window == WIFI_WIN_TLMM) {
        if ((off & 0xFFFu) == 4u) {
            const UINT32 gpio = (off - WIFI_TLMM_GPIO_CFG_BASE) / WIFI_TLMM_GPIO_STRIDE;
            const UINT32 old = WifiFakeGet32(f, window, off);
            const UINT32 nw = (old & ~WIFI_TLMM_IO_OUT) | (value & WIFI_TLMM_IO_OUT);
            WifiFakePut32(f, window, off, nw);
            if (f->pinLogCount < (UINT32)(sizeof(f->pinLog) / sizeof(f->pinLog[0]))) {
                f->pinLog[f->pinLogCount].gpio = gpio;
                f->pinLog[f->pinLogCount].level = ((nw & WIFI_TLMM_IO_OUT) != 0u) ? 1u : 0u;
                f->pinLogCount++;
            }
            return;
        }
        WifiFakePut32(f, window, off, value);
        return;
    }
    if (window == WIFI_WIN_CONF) {
        if (off == WIFI_PCI_CFG_BAR0) {
            if (value == 0xFFFFFFFFu) {
                f->barProbing = TRUE;
                return;
            }
            f->barProbing = FALSE;
        } else if (off == WIFI_PCI_CFG_ID) {
            return; /* read-only */
        }
        WifiFakePut32(f, window, off, value);
        return;
    }
    if (window == WIFI_WIN_SPMI_OBS) {
        WifiFakeSpmiWrite(f, off, value);
        return;
    }
    if (window == WIFI_WIN_RSC_DRV2) {
        WifiFakeRscWrite(f, off, value);
        return;
    }
    if (window == WIFI_WIN_MEM) {
        WifiFakeMhiWrite(f, off, value);
        return;
    }
    WifiFakePut32(f, window, off, value);
}

/* ============================================================================================
 * Synthetic firmware (test-only; never a real blob)
 * ============================================================================================ */

struct WifiFakeFirmware {
    UINT8 *data;
    UINT32 bytes;
};

static inline INT32 WifiFakeFwSize(VOID *ctx, const CHAR8 *name, UINT32 *outSize)
{
    const WifiFakeFirmware *fw = (const WifiFakeFirmware *)ctx;
    if (fw == 0 || name == 0 || outSize == 0) {
        return -1;
    }
    if (strcmp(name, WIFI_FW_NAME) != 0) {
        return -2;
    }
    *outSize = fw->bytes;
    return 0;
}

static inline INT32 WifiFakeFwRead(VOID *ctx, const CHAR8 *name, UINT32 offset, VOID *out,
                                   UINT32 maxLen, UINT32 *outLen)
{
    const WifiFakeFirmware *fw = (const WifiFakeFirmware *)ctx;
    UINT32 take;
    if (fw == 0 || name == 0 || outLen == 0) {
        return -1;
    }
    *outLen = 0u;
    if (strcmp(name, WIFI_FW_NAME) != 0) {
        return -2;
    }
    if (offset > fw->bytes) {
        return -4;
    }
    take = fw->bytes - offset;
    if (take > maxLen) {
        take = maxLen;
    }
    if (take != 0u && out != 0) {
        memcpy(out, fw->data + offset, take);
    }
    *outLen = take;
    return 0;
}

/* totalBytes <= 512 KiB is a single image; larger files get an ELF magic at 512 KiB so
 * the second stage is split (like peach's amss20.bin). */
static inline UINT8 *WifiFakeMakeFirmware(UINT32 totalBytes, UINT32 *outBytes)
{
    UINT8 *p = (UINT8 *)malloc((size_t)totalBytes);
    UINT32 i;
    UINT32 x = 0x12345678u;
    if (p == 0) {
        abort();
    }
    for (i = 0u; i < totalBytes; ++i) {
        x = x * 1664525u + 1013904223u;
        p[i] = (UINT8)(x >> 24);
    }
    if (totalBytes > WIFI_FW_SBL_BYTES + WIFI_FW_ELF_MAGIC_BYTES) {
        p[WIFI_FW_SBL_BYTES + 0u] = 0x7Fu;
        p[WIFI_FW_SBL_BYTES + 1u] = (UINT8)'E';
        p[WIFI_FW_SBL_BYTES + 2u] = (UINT8)'L';
        p[WIFI_FW_SBL_BYTES + 3u] = (UINT8)'F';
    }
    if (outBytes != 0) {
        *outBytes = totalBytes;
    }
    return p;
}

#endif /* WIFI_TEST_FAKE_H */
