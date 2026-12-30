/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host verification suite for package/core/Board/ (piano, Xiaomi Pad 8 Pro, SM8750).
 *
 * Gates in one C++20 ASCII test binary:
 *   1. Identity constants (piano / SM8750 / Oryon 6E+2P / Adreno 830 / 3200x2136 / 12G+256G).
 *   2. Pin map: TLMM geometry, all 30 named pins, no GPIO hits a firmware-reserved range,
 *      duplicate pads are only the two documented shared hall/pogo pads.
 *   3. Bus map: 14 QUPv3 SEs (16 KiB windows, unique bases/SPIs) + 15 I2C slaves + 2 SPI
 *      devices + 10 non-QUP PCIe0/SoundWire windows, pairwise non-overlapping across all.
 *   4. SMMU map: 22 Apps streams pairwise disjoint under the 15-bit SID mask rule, 4 KGSL
 *      streams on the separate controller.
 *   5. PAS map: 7 carveouts, unique IDs, pairwise disjoint, contained in PIL_Reserved,
 *      cross-checked against the reserved-memory table; mpss disabled.
 *   6. Power map: 17 SPMI PMICs with SID 0..15, 21 ADC5-Gen3 channels whose upper nibble
 *      matches a populated SPMI SID, 6 RPMh resources, complete low-4G reserved table
 *      (top-level rows disjoint, children contained in their named parent), 12G DRAM and
 *      9 GiB XNU window boundary checks, /pram inside the XNU window.
 *   7. BoardInit: 4-hook early/late manifest order, idempotency, optional-NULL skipping through
 *      Layer 0 InitTable (compiled with PIANO_BOARD_INIT_HOST_TEST).
 *   8. BoardCmds: registration + read-only board.info/pins/buses/pas/power rendering.
 *
 * Compiled with -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti and linked with
 * Common's InitTable.cpp and CmdRegistry.cpp plus Contracts.c.
 */
#include "types.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "core/Board/BoardIdentity.h"
#include "core/Board/PinMap.h"
#include "core/Board/BusMap.h"
#include "core/Board/SmmuMap.h"
#include "core/Board/PasMap.h"
#include "core/Board/PowerMap.h"
#include "core/Board/BoardInit.h"
#include "core/Board/BoardCmds.h"
#include "PowerTelemetryContract.h"

namespace {

UINT32 gChecks = 0u;
UINT32 gFailures = 0u;

void Check(bool cond, const char *expr, int line)
{
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::printf("FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

const BoardPin *FindPin(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardPins); ++i) {
        if (std::strcmp(kBoardPins[i].name, name) == 0) {
            return &kBoardPins[i];
        }
    }
    return nullptr;
}

const BoardQupSe *FindSe(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardQupSe); ++i) {
        if (std::strcmp(kBoardQupSe[i].name, name) == 0) {
            return &kBoardQupSe[i];
        }
    }
    return nullptr;
}

const BoardSmmuStream *FindAppsStream(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardAppsSmmuStreams); ++i) {
        if (std::strcmp(kBoardAppsSmmuStreams[i].name, name) == 0) {
            return &kBoardAppsSmmuStreams[i];
        }
    }
    return nullptr;
}

const BoardSmmuStream *FindKgslStream(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardKgslSmmuStreams); ++i) {
        if (std::strcmp(kBoardKgslSmmuStreams[i].name, name) == 0) {
            return &kBoardKgslSmmuStreams[i];
        }
    }
    return nullptr;
}

const BoardPasRegion *FindPas(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardPasRegions); ++i) {
        if (std::strcmp(kBoardPasRegions[i].name, name) == 0) {
            return &kBoardPasRegions[i];
        }
    }
    return nullptr;
}

const BoardPmic *FindPmic(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardSpmiPmics); ++i) {
        if (std::strcmp(kBoardSpmiPmics[i].name, name) == 0) {
            return &kBoardSpmiPmics[i];
        }
    }
    return nullptr;
}

const BoardAdcChannel *FindAdc(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardAdcChannels); ++i) {
        if (std::strcmp(kBoardAdcChannels[i].name, name) == 0) {
            return &kBoardAdcChannels[i];
        }
    }
    return nullptr;
}

const BoardReservedMem *FindMem(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardReservedMemory); ++i) {
        if (std::strcmp(kBoardReservedMemory[i].name, name) == 0) {
            return &kBoardReservedMemory[i];
        }
    }
    return nullptr;
}

BOOL IsTopLevel(const BoardReservedMem *row)
{
    return ((row->kind == BOARD_MEM_FIRMWARE) ||
            (row->kind == BOARD_MEM_CONTAINER) ||
            (row->kind == BOARD_MEM_XNU_WINDOW)) ? TRUE : FALSE;
}

bool PmicHasSid(UINT32 sid)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardSpmiPmics); ++i) {
        if (kBoardSpmiPmics[i].sid == sid) {
            return true;
        }
    }
    return false;
}

#define CHECK_PIN_GPIO(pin_name, expected)                                                       \
    do {                                                                                         \
        const BoardPin *pin_ = FindPin(pin_name);                                           \
        CHECK(pin_ != nullptr);                                                                  \
        if (pin_ != nullptr) {                                                                   \
            CHECK(pin_->gpio == (UINT32)(expected));                                             \
        }                                                                                        \
    } while (0)

#define CHECK_APP_SID(name, sid_, mask_)                                                         \
    do {                                                                                         \
        const BoardSmmuStream *s_ = FindAppsStream(name);                                   \
        CHECK(s_ != nullptr);                                                                    \
        if (s_ != nullptr) {                                                                     \
            CHECK(s_->sid == (UINT16)(sid_));                                                    \
            CHECK(s_->mask == (UINT16)(mask_));                                                  \
        }                                                                                        \
    } while (0)

#define CHECK_KGSL_SID(name, sid_)                                                               \
    do {                                                                                         \
        const BoardSmmuStream *s_ = FindKgslStream(name);                                   \
        CHECK(s_ != nullptr);                                                                    \
        if (s_ != nullptr) {                                                                     \
            CHECK(s_->sid == (UINT16)(sid_));                                                    \
        }                                                                                        \
    } while (0)

#define CHECK_PAS(name, id_, base_, size_, enabled_)                                             \
    do {                                                                                         \
        const BoardPasRegion *p_ = FindPas(name);                                           \
        CHECK(p_ != nullptr);                                                                    \
        if (p_ != nullptr) {                                                                     \
            CHECK(p_->pasId == (UINT32)(id_));                                                   \
            CHECK(p_->carveoutPhys == (UINT64)(base_));                                          \
            CHECK(p_->carveoutSize == (UINT64)(size_));                                          \
            CHECK(p_->enabled == (enabled_));                                                    \
        }                                                                                        \
    } while (0)

#define CHECK_MEM(name, base_, size_, kind_)                                                     \
    do {                                                                                         \
        const BoardReservedMem *m_ = FindMem(name);                                         \
        CHECK(m_ != nullptr);                                                                    \
        if (m_ != nullptr) {                                                                     \
            CHECK(m_->physBase == (UINT64)(base_));                                              \
            CHECK(m_->size == (UINT64)(size_));                                                  \
            CHECK(m_->kind == (kind_));                                                          \
        }                                                                                        \
    } while (0)

/* ============================ 1. Identity ================================================= */

void TestIdentity()
{
    CHECK(std::strcmp(BOARD_NAME, "piano") == 0);
    CHECK(std::strcmp(BOARD_SOC_NAME, "SM8750") == 0);
    CHECK(std::strcmp(BOARD_CPU_MODEL, "Oryon") == 0);
    CHECK(std::strcmp(BOARD_CPU_CLUSTER_LAYOUT, "6E+2P") == 0);
    CHECK(std::strcmp(BOARD_GPU_NAME, "Adreno 830") == 0);
    CHECK(BOARD_CPU_COUNT == 8u);
    CHECK(BOARD_CPU_E_COUNT == 6u);
    CHECK(BOARD_CPU_P_COUNT == 2u);
    CHECK((BOARD_CPU_E_COUNT + BOARD_CPU_P_COUNT) == BOARD_CPU_COUNT);
    CHECK(BOARD_RAM_GIB == 12u);
    CHECK(BOARD_RAM_BYTES == (12ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(BOARD_STORAGE_GIB == 256u);
    CHECK(BOARD_DISPLAY_WIDTH == 3200u);
    CHECK(BOARD_DISPLAY_HEIGHT == 2136u);
    CHECK(BOARD_MSM_ID == 0x26au);
    CHECK(BOARD_MSM_REV == 0x20000u);
    CHECK(BOARD_BOARD_ID == 0x40008u);
    CHECK(BOARD_BOARD_ID_REV == 0u);
    CHECK(std::strcmp(BOARD_PANEL_PRIMARY, "p81_35_02_0b") == 0);
    CHECK(std::strcmp(BOARD_PANEL_SECONDARY, "p81_42_02_0a") == 0);
    CHECK(std::strcmp(BOARD_FIRMWARE_BASELINE, "OS4.0.5.0.XPYCNXM") == 0);
    CHECK(std::strcmp(BOARD_OS_PROFILE, "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(BOARD_ATT_MACHINE_MODEL, "Mac17,11") == 0);
    CHECK(std::strcmp(BOARD_ATT_CHIP_ID, "T6050") == 0);
}

/* ============================ 2. Pin map ================================================== */

void TestPins()
{
    CHECK(BOARD_TLMM_BASE == 0x0F000000ULL);
    CHECK(BOARD_TLMM_SIZE == 0x01000000u);
    CHECK(BOARD_TLMM_GPIO_BASE == 0x0F100000ULL);
    CHECK(BOARD_TLMM_GPIO_STRIDE == 0x1000u);
    CHECK(BOARD_TLMM_GPIO_COUNT == 216u);
    CHECK(ARRAY_SIZE(kBoardPins) == BOARD_PIN_COUNT);
    CHECK(BOARD_PIN_COUNT == 55u);
    CHECK(boardPinPhys(0u) == 0x0F100000ULL);
    CHECK(boardPinPhys(98u) == (0x0F100000ULL + 98ULL * 0x1000ULL));
    CHECK(boardPinPhys(209u) == (0x0F100000ULL + 209ULL * 0x1000ULL));

    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardPins); ++i) {
        const BoardPin *pin = &kBoardPins[i];
        CHECK(pin->name != nullptr);
        CHECK(pin->name[0] != '\0');
        CHECK(pin->subsystem != nullptr);
        CHECK(pin->role != nullptr);
        CHECK(pin->gpio < BOARD_TLMM_GPIO_COUNT);
        CHECK(boardGpioIsReserved(pin->gpio) == FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardPin *other = &kBoardPins[j];
            CHECK(std::strcmp(pin->name, other->name) != 0);
            if (pin->gpio == other->gpio) {
                /* Only the documented shared hall/pogo pads may repeat, and both must say so. */
                CHECK(pin->shared != FALSE);
                CHECK(other->shared != FALSE);
            }
        }
    }

    CHECK_PIN_GPIO("panel_reset", 98u);
    CHECK_PIN_GPIO("lcd_id", 100u);
    CHECK_PIN_GPIO("touch_irq", 162u);
    CHECK_PIN_GPIO("bl_hwen", 2u);
    CHECK_PIN_GPIO("fs19xx_rst0", 107u);
    CHECK_PIN_GPIO("fs19xx_rst1", 108u);
    CHECK_PIN_GPIO("fs19xx_rst2", 128u);
    CHECK_PIN_GPIO("fs19xx_rst3", 129u);
    CHECK_PIN_GPIO("fs19xx_irq0", 66u);
    CHECK_PIN_GPIO("fs19xx_irq1", 67u);
    CHECK_PIN_GPIO("fs19xx_irq2", 81u);
    CHECK_PIN_GPIO("fs19xx_irq3", 84u);
    CHECK_PIN_GPIO("nanosic_status", 95u);
    CHECK_PIN_GPIO("nanosic_irq", 97u);
    CHECK_PIN_GPIO("nanosic_rst", 188u);
    CHECK_PIN_GPIO("pogo_kb_back", 11u);
    CHECK_PIN_GPIO("pogo_kb_front", 80u);
    CHECK_PIN_GPIO("pogo_lp_nen", 99u);
    CHECK_PIN_GPIO("pogo_rev_boost", 120u);
    CHECK_PIN_GPIO("pogo_rev_txon", 14u);
    CHECK_PIN_GPIO("hall_table", 11u);
    CHECK_PIN_GPIO("hall_lid", 80u);
    CHECK_PIN_GPIO("fp_irq", 85u);
    CHECK_PIN_GPIO("ntag_irq", 209u);
    CHECK_PIN_GPIO("wlan_en", 16u);
    CHECK_PIN_GPIO("bt_sw", 18u);
    CHECK_PIN_GPIO("wlan_sw", 19u);
    CHECK_PIN_GPIO("host_sol", 202u);
    CHECK_PIN_GPIO("dev_sol", 203u);
    CHECK_PIN_GPIO("pcie0_clkreq", 103u);
    CHECK_PIN_GPIO("nanosic_sleep", 3u);
    CHECK_PIN_GPIO("sc8541_int", 68u);
    CHECK_PIN_GPIO("bq27_master_ctl", 112u);
    CHECK_PIN_GPIO("bq27_slave_ctl", 113u);
    CHECK_PIN_GPIO("se11_i2c_sda", 12u);
    CHECK_PIN_GPIO("se11_i2c_scl", 13u);
    CHECK_PIN_GPIO("se5_i2c_sda", 52u);
    CHECK_PIN_GPIO("se5_i2c_scl", 53u);
    CHECK_PIN_GPIO("se6_i2c_sda", 56u);
    CHECK_PIN_GPIO("se6_i2c_scl", 57u);
    CHECK_PIN_GPIO("usb_orientation", 61u);
    CHECK_PIN_GPIO("se3_i2c_sda", 44u);
    CHECK_PIN_GPIO("se3_i2c_scl", 45u);

    CHECK(BOARD_PIN_PANEL_RESET_GPIO == 98u);
    CHECK(BOARD_PIN_LCD_ID_GPIO == 100u);
    CHECK(BOARD_LCD_VENDOR_BOE == 1u);
    CHECK(BOARD_PIN_TOUCH_IRQ_GPIO == 162u);
    CHECK(BOARD_PIN_BL_HWEN_GPIO == 2u);
    CHECK(BOARD_PIN_FS19XX_RST0_GPIO == 107u);
    CHECK(BOARD_PIN_FS19XX_RST1_GPIO == 108u);
    CHECK(BOARD_PIN_FS19XX_RST2_GPIO == 128u);
    CHECK(BOARD_PIN_FS19XX_RST3_GPIO == 129u);
    CHECK(BOARD_PIN_FS19XX_IRQ0_GPIO == 66u);
    CHECK(BOARD_PIN_FS19XX_IRQ1_GPIO == 67u);
    CHECK(BOARD_PIN_FS19XX_IRQ2_GPIO == 81u);
    CHECK(BOARD_PIN_FS19XX_IRQ3_GPIO == 84u);
    CHECK(BOARD_PIN_NANOSIC_STATUS_GPIO == 95u);
    CHECK(BOARD_PIN_NANOSIC_IRQ_GPIO == 97u);
    CHECK(BOARD_PIN_NANOSIC_RST_GPIO == 188u);
    CHECK(BOARD_PIN_NANOSIC_SLEEP_GPIO == 3u);
    CHECK(BOARD_PIN_SC8541_INT_GPIO == 68u);
    CHECK(BOARD_PIN_BQ27_MASTER_CTL_GPIO == 112u);
    CHECK(BOARD_PIN_BQ27_SLAVE_CTL_GPIO == 113u);
    CHECK(BOARD_PIN_SE11_I2C_SDA_GPIO == 12u);
    CHECK(BOARD_PIN_SE11_I2C_SCL_GPIO == 13u);
    CHECK(BOARD_PIN_SE5_I2C_SDA_GPIO == 52u);
    CHECK(BOARD_PIN_SE5_I2C_SCL_GPIO == 53u);
    CHECK(BOARD_PIN_SE6_I2C_SDA_GPIO == 56u);
    CHECK(BOARD_PIN_SE6_I2C_SCL_GPIO == 57u);
    CHECK(BOARD_PIN_POGO_KB_BACK_GPIO == 11u);
    CHECK(BOARD_PIN_POGO_KB_FRONT_GPIO == 80u);
    CHECK(BOARD_PIN_POGO_LP_NEN_GPIO == 99u);
    CHECK(BOARD_PIN_POGO_REV_BOOST_GPIO == 120u);
    CHECK(BOARD_PIN_POGO_REV_TXON_GPIO == 14u);
    CHECK(BOARD_PIN_HALL_TABLE_GPIO == 11u);
    CHECK(BOARD_PIN_HALL_LID_GPIO == 80u);
    CHECK(BOARD_PIN_FP_IRQ_GPIO == 85u);
    CHECK(BOARD_PIN_NTAG_IRQ_GPIO == 209u);
    CHECK(BOARD_PIN_WLAN_EN_GPIO == 16u);
    CHECK(BOARD_PIN_BT_SW_GPIO == 18u);
    CHECK(BOARD_PIN_WLAN_SW_GPIO == 19u);
    CHECK(BOARD_PIN_HOST_SOL_GPIO == 202u);
    CHECK(BOARD_PIN_DEV_SOL_GPIO == 203u);
    CHECK(BOARD_PIN_PCIE0_CLKREQ_GPIO == 103u);
    CHECK(BOARD_PIN_USB_ORIENTATION_GPIO == 61u);
    CHECK(BOARD_PIN_SE3_I2C_SDA_GPIO == 44u);
    CHECK(BOARD_PIN_SE3_I2C_SCL_GPIO == 45u);
    CHECK_PIN_GPIO("pcie0_perst", 102u);
    CHECK_PIN_GPIO("pcie0_wake", 104u);
    CHECK_PIN_GPIO("bt_uart_cts", 24u);
    CHECK_PIN_GPIO("bt_uart_rts", 25u);
    CHECK_PIN_GPIO("bt_uart_tx", 26u);
    CHECK_PIN_GPIO("bt_uart_rx", 27u);
    CHECK_PIN_GPIO("hub_i2c0_sda", 64u);
    CHECK_PIN_GPIO("hub_i2c0_scl", 65u);
    CHECK_PIN_GPIO("tdm1_sck", 121u);
    CHECK_PIN_GPIO("tdm1_data0", 122u);
    CHECK_PIN_GPIO("tdm1_ws", 123u);
    CHECK_PIN_GPIO("tdm1_data1", 124u);
    CHECK(BOARD_PIN_PCIE0_PERST_GPIO == 102u);
    CHECK(BOARD_PIN_PCIE0_WAKE_GPIO == 104u);
    CHECK(BOARD_PIN_BT_UART_CTS_GPIO == 24u);
    CHECK(BOARD_PIN_BT_UART_RTS_GPIO == 25u);
    CHECK(BOARD_PIN_BT_UART_TX_GPIO == 26u);
    CHECK(BOARD_PIN_BT_UART_RX_GPIO == 27u);
    CHECK(BOARD_PIN_HUB_I2C0_SDA_GPIO == 64u);
    CHECK(BOARD_PIN_HUB_I2C0_SCL_GPIO == 65u);
    CHECK(BOARD_PIN_TDM1_SCK_GPIO == 121u);
    CHECK(BOARD_PIN_TDM1_DATA0_GPIO == 122u);
    CHECK(BOARD_PIN_TDM1_WS_GPIO == 123u);
    CHECK(BOARD_PIN_TDM1_DATA1_GPIO == 124u);

    CHECK(ARRAY_SIZE(kBoardReservedGpioRanges) == BOARD_RESERVED_GPIO_RANGE_COUNT);
    CHECK(ARRAY_SIZE(kBoardReservedGpios) == BOARD_RESERVED_GPIO_COUNT);
    CHECK(BOARD_RESERVED_GPIO_COUNT == 9u);

    /* Flatten the ranges and compare with the flat list. */
    UINT32 flatIndex = 0u;
    for (UINTN r = 0u; r < ARRAY_SIZE(kBoardReservedGpioRanges); ++r) {
        const UINT32 first = kBoardReservedGpioRanges[r].first;
        const UINT32 count = kBoardReservedGpioRanges[r].count;
        CHECK(count > 0u);
        for (UINT32 g = first; g < (first + count); ++g) {
            CHECK(flatIndex < ARRAY_SIZE(kBoardReservedGpios));
            if (flatIndex < ARRAY_SIZE(kBoardReservedGpios)) {
                CHECK(kBoardReservedGpios[flatIndex] == g);
            }
            CHECK(g < BOARD_TLMM_GPIO_COUNT);
            CHECK(boardGpioIsReserved(g) != FALSE);
            ++flatIndex;
        }
    }
    CHECK(flatIndex == BOARD_RESERVED_GPIO_COUNT);
    CHECK(boardGpioIsReserved(35u) == FALSE);
    CHECK(boardGpioIsReserved(36u) != FALSE);
    CHECK(boardGpioIsReserved(39u) != FALSE);
    CHECK(boardGpioIsReserved(40u) == FALSE);
    CHECK(boardGpioIsReserved(47u) == FALSE);
    CHECK(boardGpioIsReserved(48u) != FALSE);
    CHECK(boardGpioIsReserved(51u) != FALSE);
    CHECK(boardGpioIsReserved(52u) == FALSE);
    CHECK(boardGpioIsReserved(74u) != FALSE);
    CHECK(boardGpioIsReserved(75u) == FALSE);
}

/* ============================ 3. Bus map ================================================== */

void TestBuses()
{
    CHECK(ARRAY_SIZE(kBoardQupSe) == BOARD_QUP_SE_COUNT);
    CHECK(BOARD_QUP_SE_COUNT == 14u);
    CHECK(BOARD_BUS_QUP_SE_SIZE == 0x4000u);
    CHECK(BOARD_BUS_QUP_WRAP1_BASE == 0x00AC0000ULL);
    CHECK(BOARD_BUS_QUP_WRAP2_BASE == 0x008C0000ULL);
    CHECK(BOARD_BUS_QUP_HUB_BASE == 0x009C0000ULL);

    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardQupSe); ++i) {
        const BoardQupSe *se = &kBoardQupSe[i];
        CHECK(se->name != nullptr);
        CHECK(se->owner != nullptr);
        CHECK(se->device != nullptr);
        CHECK(se->size == 0x4000u);
        CHECK((se->base % se->size) == 0u);
        CHECK(se->gicSpi < 0x400u);
        CHECK(se->base >= 0x00800000ULL);
        CHECK(se->base < 0x00B00000ULL);
        if (se->wrapper == 1u) {
            CHECK(se->wrapperBase == BOARD_BUS_QUP_WRAP1_BASE);
        } else if (se->wrapper == 2u) {
            CHECK(se->wrapperBase == BOARD_BUS_QUP_WRAP2_BASE);
        } else {
            CHECK(se->wrapper == 0u);
            CHECK(se->wrapperBase == BOARD_BUS_QUP_HUB_BASE);
        }
        for (UINTN j = 0u; j < i; ++j) {
            const BoardQupSe *other = &kBoardQupSe[j];
            CHECK(std::strcmp(se->name, other->name) != 0);
            CHECK(se->base != other->base);
            CHECK(se->gicSpi != other->gicSpi);
            CHECK(boardBusRangesOverlap(se->base, se->size, other->base, other->size) ==
                  FALSE);
        }
    }

    const BoardQupSe *se2 = FindSe("qupv3_se2_spi");
    CHECK(se2 != nullptr);
    if (se2 != nullptr) {
        CHECK(se2->base == 0x00A88000ULL);
        CHECK(se2->gicSpi == 0x163u);
        CHECK(se2->protocol == BOARD_BUS_PROTO_SPI);
        CHECK(se2->wrapper == 1u);
    }
    const BoardQupSe *se3 = FindSe("qupv3_se3_i2c");
    CHECK(se3 != nullptr);
    if (se3 != nullptr) {
        CHECK(se3->base == 0x00A8C000ULL);
        CHECK(se3->gicSpi == 0x164u);
        CHECK(se3->protocol == BOARD_BUS_PROTO_I2C);
    }
    CHECK(BOARD_BUS_SE2_SPI_GIC_SPI == 0x163u);
    CHECK(BOARD_BUS_SE3_I2C_GIC_SPI == 0x164u);
    CHECK(BOARD_BUS_SE5_I2C_GIC_SPI == 0x166u);
    CHECK(BOARD_BUS_SE6_I2C_GIC_SPI == 0x16Bu);
    CHECK(BOARD_BUS_SE7_2UART_GIC_SPI == 0x243u);
    CHECK(BOARD_BUS_SE8_I2C_GIC_SPI == 0x175u);
    CHECK(BOARD_BUS_SE9_I2C_GIC_SPI == 0x247u);
    CHECK(BOARD_BUS_SE10_I2C_GIC_SPI == 0x248u);
    CHECK(BOARD_BUS_SE11_I2C_GIC_SPI == 0x249u);
    CHECK(BOARD_BUS_SE13_I2C_GIC_SPI == 0x24Bu);
    CHECK(BOARD_BUS_SE14_4UART_GIC_SPI == 0x1CDu);
    CHECK(BOARD_BUS_SE15_SPI_GIC_SPI == 0x1CEu);
    CHECK(BOARD_BUS_HUB_I2C0_GIC_SPI == 0x1D0u);
    CHECK(BOARD_BUS_HUB_I2C3_GIC_SPI == 0x1D3u);

    /* I2C slave devices. */
    CHECK(ARRAY_SIZE(kBoardI2cDevices) == BOARD_I2C_DEVICE_COUNT);
    CHECK(BOARD_I2C_DEVICE_COUNT == 15u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardI2cDevices); ++i) {
        const BoardI2cDevice *dev = &kBoardI2cDevices[i];
        CHECK(dev->name != nullptr);
        CHECK(dev->subsystem != nullptr);
        CHECK(dev->addr7 != 0u);
        CHECK(dev->addr7 <= 0x7Fu);

        BOOL found = FALSE;
        for (UINTN s = 0u; s < ARRAY_SIZE(kBoardQupSe); ++s) {
            const BoardQupSe *se = &kBoardQupSe[s];
            if ((se->base == dev->seBase) && (se->protocol == BOARD_BUS_PROTO_I2C) &&
                (se->seIndex == dev->seIndex)) {
                found = TRUE;
                break;
            }
        }
        CHECK(found != FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardI2cDevice *other = &kBoardI2cDevices[j];
            CHECK(std::strcmp(dev->name, other->name) != 0);
            CHECK((dev->seBase != other->seBase) || (dev->addr7 != other->addr7));
        }
    }

    const BoardI2cDevice *wcd = nullptr;
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardI2cDevices); ++i) {
        if (std::strcmp(kBoardI2cDevices[i].name, "wcd939x") == 0) {
            wcd = &kBoardI2cDevices[i];
        }
    }
    CHECK(wcd != nullptr);
    if (wcd != nullptr) {
        CHECK(wcd->seBase == BOARD_BUS_SE3_I2C_BASE);
        CHECK(wcd->addr7 == 0x0Eu);
    }
    CHECK(BOARD_I2C_ADDR_WCD939X == 0x0Eu);
    CHECK(BOARD_I2C_ADDR_FSA4480 == 0x42u);
    CHECK(BOARD_I2C_ADDR_SC8541 == 0x6Au);
    CHECK(BOARD_I2C_ADDR_BQ27Z561 == 0x55u);
    CHECK(BOARD_I2C_ADDR_NANOSIC803 == 0x4Cu);
    CHECK(BOARD_I2C_ADDR_KTZ8866 == 0x11u);
    CHECK(BOARD_I2C_ADDR_FRONT_CAM == 0x10u);
    CHECK(BOARD_I2C_ADDR_CAM_EEPROM == 0x51u);
    CHECK(BOARD_I2C_ADDR_FM19511_NTAG == 0x57u);
    CHECK(BOARD_I2C_ADDR_FS19XX_FIRST == 0x34u);
    CHECK(BOARD_I2C_ADDR_FS19XX_LAST == 0x37u);

    /* SPI devices. */
    CHECK(ARRAY_SIZE(kBoardSpiDevices) == BOARD_SPI_DEVICE_COUNT);
    CHECK(BOARD_SPI_DEVICE_COUNT == 2u);
    CHECK(kBoardSpiDevices[0].chipSelect == 0u);
    CHECK(kBoardSpiDevices[0].seBase == BOARD_BUS_SE2_SPI_BASE);
    CHECK(kBoardSpiDevices[1].seBase == BOARD_BUS_SE15_SPI_BASE);

    /* Non-QUP windows: PCIe0 + SoundWire. */
    CHECK(ARRAY_SIZE(kBoardBusWindows) == BOARD_BUS_WINDOW_COUNT);
    CHECK(BOARD_BUS_WINDOW_COUNT == 10u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardBusWindows); ++i) {
        const BoardBusWindow *win = &kBoardBusWindows[i];
        CHECK(win->name != nullptr);
        CHECK(win->size > 0u);
        CHECK((win->base + win->size) > win->base);
        CHECK(boardBusRangesOverlap(win->base, win->size, win->base, win->size) != FALSE);
        CHECK(boardBusRangesOverlap(win->base, win->size, win->base + win->size, 1u) ==
              FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardBusWindow *other = &kBoardBusWindows[j];
            CHECK(std::strcmp(win->name, other->name) != 0);
            CHECK(boardBusRangesOverlap(win->base, win->size, other->base, other->size) ==
                  FALSE);
        }
        for (UINTN s = 0u; s < ARRAY_SIZE(kBoardQupSe); ++s) {
            const BoardQupSe *se = &kBoardQupSe[s];
            CHECK(boardBusRangesOverlap(win->base, win->size, se->base, se->size) == FALSE);
        }
    }
    CHECK(BOARD_PCIE0_PARF_BASE == 0x01C00000ULL);
    CHECK(BOARD_PCIE0_PARF_SIZE == 0x3000u);
    CHECK(BOARD_SWR_RX_BASE == 0x06AD0000ULL);
    CHECK(BOARD_SWR_RX_SIZE == 0x10000u);
    CHECK(BOARD_SWR_RX_GIC_SPI == 155u);
    CHECK(BOARD_SWR_BT_BASE == 0x06CA0000ULL);
    CHECK(BOARD_SWR_BT_SIZE == 0x10000u);
    CHECK(BOARD_SWR_BT_GIC_SPI == 138u);
}

/* ============================ 4. SMMU map ================================================= */

void TestSmmu()
{
    CHECK(BOARD_APPS_SMMU_BASE == 0x15000000ULL);
    CHECK(BOARD_APPS_SMMU_SIZE == 0x00100000u);
    CHECK(BOARD_APPS_SMMU_SID_MASK == 0x7FFFu);
    CHECK(BOARD_KGSL_SMMU_BASE == 0x03DA0000ULL);
    CHECK(BOARD_KGSL_SMMU_SIZE == 0x00040000u);
    CHECK(ARRAY_SIZE(kBoardAppsSmmuStreams) == BOARD_APPS_SMMU_STREAM_COUNT);
    CHECK(BOARD_APPS_SMMU_STREAM_COUNT == 25u);
    CHECK(ARRAY_SIZE(kBoardKgslSmmuStreams) == BOARD_KGSL_SMMU_STREAM_COUNT);
    CHECK(BOARD_KGSL_SMMU_STREAM_COUNT == 4u);

    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardAppsSmmuStreams); ++i) {
        const BoardSmmuStream *a = &kBoardAppsSmmuStreams[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->sid <= BOARD_APPS_SMMU_SID_MASK);
        CHECK(a->mask <= BOARD_APPS_SMMU_SID_MASK);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardSmmuStream *b = &kBoardAppsSmmuStreams[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(boardSmmuStreamsOverlap(a->sid, a->mask, b->sid, b->mask) == FALSE);
        }
    }
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardKgslSmmuStreams); ++i) {
        const BoardSmmuStream *a = &kBoardKgslSmmuStreams[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->sid <= BOARD_KGSL_SMMU_SID_MASK);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardSmmuStream *b = &kBoardKgslSmmuStreams[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(boardSmmuStreamsOverlap(a->sid, a->mask, b->sid, b->mask) == FALSE);
        }
    }

    /* The overlap helper itself: 0x800/0x02 matches 0x800 and 0x802, not 0x801. */
    CHECK(boardSmmuStreamsOverlap(0x0800u, 0x0002u, 0x0801u, 0u) == FALSE);
    CHECK(boardSmmuStreamsOverlap(0x0800u, 0x0002u, 0x0802u, 0u) != FALSE);
    CHECK(boardSmmuStreamsOverlap(0x0801u, 0u, 0x0801u, 0u) != FALSE);
    CHECK(boardSmmuStreamsOverlap(0x1001u, 0u, 0x1041u, 0u) == FALSE);

    CHECK_APP_SID("sde_unsec", 0x0800u, 0x0002u);
    CHECK_APP_SID("sde_sec", 0x0801u, 0x0000u);
    CHECK_APP_SID("qupv3_1", 0x00A3u, 0u);
    CHECK_APP_SID("qupv3_2", 0x0423u, 0u);
    CHECK_APP_SID("dwc3_0", 0x0040u, 0u);
    CHECK_APP_SID("cnss_direct_link", 0x100Fu, 0u);
    CHECK_APP_SID("usb_audio_qmi", 0x100Bu, 0u);
    CHECK_APP_SID("audio_ion_a", 0x1001u, 0u);
    CHECK_APP_SID("audio_ion_b", 0x1041u, 0u);
    CHECK_APP_SID("vidc_cb_ns", 0x1940u, 0u);
    CHECK_APP_SID("vidc_cb_ns_pxl", 0x1947u, 0u);
    CHECK_APP_SID("pcie0_base", 0x1400u, 0u);
    CHECK_APP_SID("ipa_a", 0x04A0u, 0u);
    CHECK_APP_SID("ipa_b", 0x04A1u, 0u);
    CHECK_APP_SID("ipa_c", 0x04A2u, 0u);
    CHECK_APP_SID("ipa_d", 0x04A4u, 0u);
    CHECK_APP_SID("cam_ife", 0x1C00u, 0u);
    CHECK_APP_SID("cam_jpeg", 0x18A0u, 0u);
    CHECK_APP_SID("cam_cdm", 0x1860u, 0u);
    CHECK_APP_SID("cam_icp_a", 0x1800u, 0u);
    CHECK_APP_SID("cam_icp_b", 0x1820u, 0u);
    CHECK_APP_SID("cam_icp_c", 0x1980u, 0u);
    CHECK_APP_SID("pcie0_ep", 0x1401u, 0u);
    CHECK_APP_SID("fastrpc_sns_a", 0x1003u, 0x0080u);
    CHECK_APP_SID("fastrpc_sns_b", 0x1043u, 0x0020u);
    CHECK(BOARD_SMMU_MASK_AUDIO_ION_A == 0x0080u);
    CHECK(BOARD_SMMU_MASK_AUDIO_ION_B == 0x0020u);

    CHECK_KGSL_SID("kgsl_user", 0x0000u);
    CHECK_KGSL_SID("kgsl_lpac", 0x0001u);
    CHECK_KGSL_SID("kgsl_gmu", 0x0005u);
    CHECK_KGSL_SID("kgsl_dma", 0x0007u);
}

/* ============================ 5. PAS map ================================================== */

void TestPas()
{
    CHECK(ARRAY_SIZE(kBoardPasRegions) == BOARD_PAS_REGION_COUNT);
    CHECK(BOARD_PAS_REGION_COUNT == 8u);

    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardPasRegions); ++i) {
        const BoardPasRegion *a = &kBoardPasRegions[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->carveoutSize > 0u);
        CHECK((a->carveoutPhys % 0x1000ULL) == 0u);
        CHECK((a->carveoutSize % 0x1000ULL) == 0u);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardPasRegion *b = &kBoardPasRegions[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(a->pasId != b->pasId);
            CHECK(boardMemRangesOverlap(a->carveoutPhys, a->carveoutSize, b->carveoutPhys,
                                             b->carveoutSize) == FALSE);
        }
        /* Runtime DTBO-relocated adsp carveout sits below XNU RAM; all others sit inside
         * the firmware PIL_Reserved window. */
        if (std::strcmp(a->name, "adsp") == 0) {
            CHECK((a->carveoutPhys + a->carveoutSize) <= BOARD_XNU_WINDOW_BASE);
        } else {
            CHECK(boardMemContains(0x89E00000ULL, 0x19700000ULL, a->carveoutPhys,
                                        a->carveoutSize) != FALSE);
        }
    }

    CHECK_PAS("mpss", 4u, 0x8BA00000ULL, 0x0F600000ULL, FALSE);
    CHECK_PAS("spss", 14u, 0x9B0A0000ULL, 0x001E0000ULL, TRUE);
    CHECK_PAS("video", 9u, 0x9C300000ULL, 0x00800000ULL, TRUE);
    CHECK_PAS("cvp", 0x1Au, 0x9CB00000ULL, 0x00700000ULL, TRUE);
    CHECK_PAS("cdsp", 18u, 0x9D200000ULL, 0x01900000ULL, TRUE);
    CHECK_PAS("soccp", 51u, 0x9EC00000ULL, 0x00180000ULL, TRUE);
    CHECK_PAS("adsp_dtb", 36u, 0x9ED80000ULL, 0x00080000ULL, TRUE);
    CHECK_PAS("adsp", 1u, 0xB8200000ULL, 0x05780000ULL, TRUE);

    /* Cross-check each pil_reserved PAS carveout against its CHILD row in reserved-memory. */
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardPasRegions); ++i) {
        const BoardPasRegion *pas = &kBoardPasRegions[i];
        if (std::strcmp(pas->name, "adsp") == 0) {
            CHECK(FindMem("adsp") == nullptr);
            continue;
        }
        const BoardReservedMem *mem = FindMem(pas->name);
        CHECK(mem != nullptr);
        if (mem != nullptr) {
            CHECK(mem->kind == BOARD_MEM_CHILD);
            CHECK(mem->physBase == pas->carveoutPhys);
            CHECK(mem->size == pas->carveoutSize);
            CHECK(mem->parent != nullptr);
            if (mem->parent != nullptr) {
                CHECK(std::strcmp(mem->parent, "pil_reserved") == 0);
            }
        }
    }
}

/* ============================ 6. Power map ================================================ */

void TestPower()
{
    CHECK(ARRAY_SIZE(kBoardSpmiPmics) == BOARD_SPMI_PMIC_COUNT);
    CHECK(BOARD_SPMI_PMIC_COUNT == 17u);
    CHECK(BOARD_SPMI_SID_MAX == 15u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardSpmiPmics); ++i) {
        const BoardPmic *pmic = &kBoardSpmiPmics[i];
        CHECK(pmic->name != nullptr);
        CHECK(pmic->role != nullptr);
        CHECK(pmic->sid <= BOARD_SPMI_SID_MAX);
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(pmic->name, kBoardSpmiPmics[j].name) != 0);
        }
    }
    struct PmicExpect {
        const CHAR8 *name;
        UINT32       sid;
    };
    static const PmicExpect kPmicExpect[] = {
        { "pmk8550", 0u },      { "pm8550", 1u },       { "pm8550vs_c", 2u },
        { "pm8550vs_d", 3u },   { "pm8550ve_d", 3u },   { "pmd802x", 4u },
        { "pm8550vs_e", 4u },   { "pm8550vs_f", 5u },   { "pm8550ve_f", 5u },
        { "pm8550vs_g", 6u },   { "pm8550ve_g", 6u },   { "pmih010x", 7u },
        { "pm8550ve_i", 8u },   { "pm8550vs_j", 9u },   { "pmr735d", 10u },
        { "pm8010_m", 12u },    { "pm8010_n", 13u },
    };
    for (UINTN i = 0u; i < ARRAY_SIZE(kPmicExpect); ++i) {
        const BoardPmic *pmic = FindPmic(kPmicExpect[i].name);
        CHECK(pmic != nullptr);
        if (pmic != nullptr) {
            CHECK(pmic->sid == kPmicExpect[i].sid);
        }
    }

    CHECK(ARRAY_SIZE(kBoardAdcChannels) == BOARD_ADC_CHANNEL_COUNT);
    CHECK(BOARD_ADC_CHANNEL_COUNT == 21u);
    CHECK(BOARD_ADC_CORE_THERM_COUNT == 11u);
    UINT32 thermCount = 0u;
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardAdcChannels); ++i) {
        const BoardAdcChannel *adc = &kBoardAdcChannels[i];
        CHECK(adc->name != nullptr);
        CHECK(adc->code < 0x1000u);
        CHECK(PmicHasSid((UINT32)(adc->code >> 8)));
        if (adc->kind == BOARD_ADC_THERMISTOR) {
            ++thermCount;
        }
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(adc->name, kBoardAdcChannels[j].name) != 0);
            CHECK(adc->code != kBoardAdcChannels[j].code);
        }
    }
    CHECK(thermCount == BOARD_ADC_CORE_THERM_COUNT);
    for (UINTN i = 0u; i < BOARD_ADC_CORE_THERM_COUNT; ++i) {
        CHECK(kBoardAdcChannels[i].kind == BOARD_ADC_THERMISTOR);
    }

    struct AdcExpect {
        const CHAR8 *name;
        UINT16       code;
    };
    static const AdcExpect kAdcExpect[] = {
        { "pmih010x_batt_therm", 0x744u }, { "pmih010x_conn_therm", 0x747u },
        { "pmih010x_quiet_therm", 0x74Au }, { "pmih010x_charger1_therm", 0x74Du },
        { "pm8550_cpu_therm", 0x144u },    { "pm8550_flash_therm", 0x145u },
        { "pm8550_wifi_therm", 0x146u },   { "pm8550_display_therm", 0x149u },
        { "pm8550_backlight_therm", 0x14Au }, { "pm8550_conn_therm2", 0x14Bu },
        { "pmk8550_xo_therm", 0x044u },    { "pmih010x_chg_temp", 0x710u },
        { "pmih010x_iin", 0x717u },        { "pmih010x_lite_die_temp", 0x718u },
        { "pmih010x_vph_pwr", 0x78Eu },    { "pmih010x_vbat_sns_qbg", 0x78Fu },
        { "pmih010x_ichg_fb", 0x7A1u },    { "pm8550_vph_pwr", 0x18Eu },
        { "pmk8550_die_temp", 0x003u },    { "pm8550_die_temp", 0x103u },
        { "pmih010x_die_temp", 0x703u },
    };
    for (UINTN i = 0u; i < ARRAY_SIZE(kAdcExpect); ++i) {
        const BoardAdcChannel *adc = FindAdc(kAdcExpect[i].name);
        CHECK(adc != nullptr);
        if (adc != nullptr) {
            CHECK(adc->code == kAdcExpect[i].code);
        }
    }

    CHECK(ARRAY_SIZE(kBoardRpmhResources) == BOARD_RPMH_RESOURCE_COUNT);
    CHECK(BOARD_RPMH_RESOURCE_COUNT == 6u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardRpmhResources); ++i) {
        const BoardRpmhResource *r = &kBoardRpmhResources[i];
        CHECK(r->name != nullptr);
        CHECK(std::strlen(r->name) <= 8u);
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(r->name, kBoardRpmhResources[j].name) != 0);
        }
    }
    struct RpmhExpect {
        const CHAR8      *name;
        BoardRpmhKind kind;
    };
    static const RpmhExpect kRpmhExpect[] = {
        { "gfx.lvl", BOARD_RPMH_ARC },  { "cx.lvl", BOARD_RPMH_ARC },
        { "mx.lvl", BOARD_RPMH_ARC },   { "mmcx.lvl", BOARD_RPMH_ARC },
        { "MC4", BOARD_RPMH_BCM },      { "SH5", BOARD_RPMH_BCM },
    };
    for (UINTN i = 0u; i < ARRAY_SIZE(kRpmhExpect); ++i) {
        bool found = false;
        for (UINTN j = 0u; j < ARRAY_SIZE(kBoardRpmhResources); ++j) {
            if (std::strcmp(kBoardRpmhResources[j].name, kRpmhExpect[i].name) == 0) {
                CHECK(kBoardRpmhResources[j].kind == kRpmhExpect[i].kind);
                found = true;
            }
        }
        CHECK(found);
    }

    /* 12G SKU DRAM and XNU window geometry. */
    CHECK(BOARD_DDR_TOP == 0xB00000000ULL);
    CHECK(BOARD_DDR_CLASS_BYTES == (12ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(BOARD_HIGH_DRAM_BASE == 0x800000000ULL);
    CHECK((BOARD_HIGH_DRAM_BASE + BOARD_DDR_CLASS_BYTES) == BOARD_DDR_TOP);
    CHECK(BOARD_LOW_DRAM_BASE == 0x80000000ULL);
    CHECK(BOARD_LOW4G_TOP == 0x100000000ULL);
    CHECK(BOARD_XNU_WINDOW_BASE == 0x8C0000000ULL);
    CHECK(BOARD_XNU_WINDOW_SIZE == 0x240000000ULL);
    CHECK(BOARD_XNU_WINDOW_SIZE == (9ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK((BOARD_XNU_WINDOW_BASE + BOARD_XNU_WINDOW_SIZE) == BOARD_DDR_TOP);
    CHECK(BOARD_XNU_WINDOW_BASE >= BOARD_HIGH_DRAM_BASE);
    CHECK(BOARD_XNU_DARWINBOOT_SIZE_MIB == 9212u);
    CHECK(BOARD_XNU_DARWINBOOT_BYTES == (9212ULL * 1024ULL * 1024ULL));
    CHECK(BOARD_XNU_DARWINBOOT_BYTES <= BOARD_XNU_WINDOW_SIZE);
    CHECK(BOARD_PRAM_BASE == 0xAFFE00000ULL);
    CHECK(BOARD_PRAM_SIZE == 0x100000ULL);
    CHECK(boardMemContains(BOARD_XNU_WINDOW_BASE, BOARD_XNU_WINDOW_SIZE,
                                BOARD_PRAM_BASE, BOARD_PRAM_SIZE) != FALSE);
    CHECK((BOARD_PRAM_BASE + BOARD_PRAM_SIZE) <= BOARD_DDR_TOP);

    /* Reserved memory table invariants. */
    CHECK(ARRAY_SIZE(kBoardReservedMemory) == BOARD_RESERVED_MEM_COUNT);
    CHECK(BOARD_RESERVED_MEM_COUNT == 39u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kBoardReservedMemory); ++i) {
        const BoardReservedMem *a = &kBoardReservedMemory[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->size > 0u);
        CHECK((a->physBase + a->size) > a->physBase);
        for (UINTN j = 0u; j < i; ++j) {
            const BoardReservedMem *b = &kBoardReservedMemory[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            if ((IsTopLevel(a) != FALSE) && (IsTopLevel(b) != FALSE)) {
                CHECK(boardMemRangesOverlap(a->physBase, a->size, b->physBase, b->size) ==
                      FALSE);
            }
        }

        if ((a->kind == BOARD_MEM_CHILD) || (a->kind == BOARD_MEM_PRAM)) {
            CHECK(a->parent != nullptr);
            const BoardReservedMem *parent =
                (a->parent != nullptr) ? FindMem(a->parent) : nullptr;
            CHECK(parent != nullptr);
            if (parent != nullptr) {
                CHECK(boardMemContains(parent->physBase, parent->size, a->physBase,
                                            a->size) != FALSE);
                if (a->kind == BOARD_MEM_CHILD) {
                    CHECK(parent->kind == BOARD_MEM_CONTAINER);
                } else {
                    CHECK(parent->kind == BOARD_MEM_XNU_WINDOW);
                }
            }
            /* A child may only overlap its own parent, never another top-level window. */
            for (UINTN j = 0u; j < ARRAY_SIZE(kBoardReservedMemory); ++j) {
                const BoardReservedMem *b = &kBoardReservedMemory[j];
                if ((j == i) || (IsTopLevel(b) == FALSE)) {
                    continue;
                }
                if ((parent == b) || ((a->parent != nullptr) &&
                                      (std::strcmp(a->parent, b->name) == 0))) {
                    continue;
                }
                CHECK(boardMemRangesOverlap(a->physBase, a->size, b->physBase, b->size) ==
                      FALSE);
            }
        } else if (a->parent != nullptr) {
            CHECK(a->parent == nullptr);
        }

        if ((a->kind == BOARD_MEM_FIRMWARE) || (a->kind == BOARD_MEM_CONTAINER) ||
            (a->kind == BOARD_MEM_CHILD)) {
            /* Every low-4G row is below 4 GiB (and therefore below the XNU window). */
            CHECK(a->physBase >= BOARD_LOW_DRAM_BASE);
            CHECK(a->physBase < BOARD_LOW4G_TOP);
            CHECK((a->physBase + a->size) <= BOARD_LOW4G_TOP);
            CHECK((a->physBase + a->size) <= BOARD_XNU_WINDOW_BASE);
        }
    }

    CHECK_MEM("gunyah_hyp", 0x80000000ULL, 0x01200000ULL, BOARD_MEM_FIRMWARE);
    CHECK_MEM("aop_cmd_db_mem", 0x81C60000ULL, 0x00020000ULL, BOARD_MEM_CHILD);
    CHECK_MEM("smem_mem", 0x81D00000ULL, 0x00200000ULL, BOARD_MEM_FIRMWARE);
    CHECK_MEM("splash_region", 0xFC800000ULL, 0x02B00000ULL, BOARD_MEM_FIRMWARE);
    CHECK_MEM("Piano_Log", 0xD7F00000ULL, 0x00100000ULL, BOARD_MEM_FIRMWARE);
    CHECK_MEM("pil_reserved", 0x89E00000ULL, 0x19700000ULL, BOARD_MEM_CONTAINER);
    CHECK_MEM("xnu_window", 0x8C0000000ULL, 0x240000000ULL, BOARD_MEM_XNU_WINDOW);
    CHECK_MEM("pram", 0xAFFE00000ULL, 0x00100000ULL, BOARD_MEM_PRAM);

    const BoardReservedMem *pil = FindMem("pil_reserved");
    CHECK(pil != nullptr);
    if (pil != nullptr) {
        CHECK((pil->physBase + pil->size) == 0xA3500000ULL);
    }
    const BoardReservedMem *adspDtb = FindMem("adsp_dtb");
    CHECK(adspDtb != nullptr);
    if (adspDtb != nullptr) {
        CHECK((adspDtb->physBase + adspDtb->size) == 0x9EE00000ULL);
    }

    /* Boundary helper sanity. */
    CHECK(boardMemRangesOverlap(0x1000ULL, 0x1000ULL, 0x2000ULL, 0x1000ULL) == FALSE);
    CHECK(boardMemRangesOverlap(0x1000ULL, 0x1000ULL, 0x1FFFULL, 0x2ULL) != FALSE);
    CHECK(boardMemContains(0x1000ULL, 0x1000ULL, 0x1000ULL, 0x1000ULL) != FALSE);
    CHECK(boardMemContains(0x1000ULL, 0x1000ULL, 0x1800ULL, 0x800ULL) != FALSE);
    CHECK(boardMemContains(0x1000ULL, 0x1000ULL, 0x1800ULL, 0x801ULL) == FALSE);
}

/* ============================ 7. Board init =============================================== */

UINT32 gHookOrder[32];
UINT32 gHookOrderCount = 0u;

#define DEFINE_FAKE_HOOK(fn, id)                                                                 \
    VOID fn(VOID)                                                                                \
    {                                                                                            \
        if (gHookOrderCount < ARRAY_SIZE(gHookOrder)) {                                          \
            gHookOrder[gHookOrderCount++] = (id);                                                \
        }                                                                                        \
    }

DEFINE_FAKE_HOOK(FakeHwmon, 1u)
DEFINE_FAKE_HOOK(FakeAppsSmmu, 2u)
DEFINE_FAKE_HOOK(FakeUfs, 3u)
DEFINE_FAKE_HOOK(FakeLateInit, 4u)

BoardInitHooks MakeFullHooks()
{
    BoardInitHooks hooks = {
        FakeHwmon, FakeAppsSmmu, FakeUfs, FakeLateInit,
    };
    return hooks;
}

bool HasRecord(const CHAR8 *name, InitLevel *level, UINT16 *priority, BOOL *ran)
{
    const UINT32 count = init_table_entry_count();
    for (UINT32 i = 0u; i < count; ++i) {
        InitRecord record;
        if (init_table_get_record(i, &record) == FALSE) {
            continue;
        }
        if (std::strcmp(record.name, name) == 0) {
            if (level != nullptr) {
                *level = record.level;
            }
            if (priority != nullptr) {
                *priority = record.priority;
            }
            if (ran != nullptr) {
                *ran = record.ran;
            }
            return true;
        }
    }
    return false;
}

void TestBoardInit()
{
    CHECK(board_init_hook_count() == BOARD_INIT_HOOK_COUNT);
    CHECK(BOARD_INIT_HOOK_COUNT == 4u);

    init_table_reset_for_test();
    gHookOrderCount = 0u;
    BoardInitHooks full = MakeFullHooks();
    board_init_set_hooks_for_test(&full);
    board_init_register_all();
    CHECK(init_table_entry_count() == 4u);

    InitLevel level = INIT_TBL_L0_CORE;
    UINT16 priority = 0u;
    BOOL ran = FALSE;
    CHECK(HasRecord("hwmon", &level, &priority, &ran));
    CHECK(level == INIT_TBL_L0_CORE);
    CHECK(priority == 10u);
    CHECK(ran == FALSE);
    CHECK(HasRecord("apps_smmu_adopt", &level, &priority, &ran));
    CHECK(level == INIT_TBL_L1_SOC);
    CHECK(HasRecord("ufs_storage", &level, &priority, &ran));
    CHECK(level == INIT_TBL_L2_STORAGE);
    CHECK(HasRecord("late_init", &level, &priority, &ran));
    CHECK(level == INIT_TBL_L5_POST_PERIPH);
    CHECK(priority == 10u);

    board_init_run_early();
    CHECK(gHookOrderCount == 2u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);

    board_init_run_storage();
    CHECK(gHookOrderCount == 3u);
    CHECK(gHookOrder[2] == 3u);

    board_init_run_late();
    CHECK(gHookOrderCount == 4u);
    CHECK(gHookOrder[3] == 4u);

    /* Idempotency: re-registering and re-running must not add executions. */
    board_init_run_all();
    CHECK(gHookOrderCount == 4u);
    board_init_run_early();
    board_init_run_storage();
    CHECK(gHookOrderCount == 4u);
    CHECK(board_init_executed_count() == 4u);

    for (UINT32 i = 0u; i < 4u; ++i) {
        CHECK(gHookOrder[i] == (i + 1u));
    }
    CHECK(init_table_has_run("hwmon") != FALSE);
    CHECK(init_table_has_run("late_init") != FALSE);
    CHECK(init_table_has_run("no_such_hook") == FALSE);

    /* Optional NULL: hwmon missing -> skipped, everything else still runs. */
    init_table_reset_for_test();
    gHookOrderCount = 0u;
    BoardInitHooks partial = MakeFullHooks();
    partial.hwmon = nullptr;
    board_init_set_hooks_for_test(&partial);
    board_init_run_all();
    CHECK(init_table_entry_count() == 3u);
    CHECK(gHookOrderCount == 3u);
    CHECK(gHookOrder[0] == 2u);
    CHECK(init_table_has_run("hwmon") == FALSE);
    CHECK(init_table_has_run("apps_smmu_adopt") != FALSE);
    CHECK(init_table_has_run("late_init") != FALSE);

    /* All hooks absent: registration succeeds with zero entries and run is a no-op. */
    init_table_reset_for_test();
    gHookOrderCount = 0u;
    board_init_set_hooks_for_test(nullptr);
    board_init_register_all();
    CHECK(init_table_entry_count() == 0u);
    board_init_run_all();
    CHECK(gHookOrderCount == 0u);
    CHECK(board_init_executed_count() == 0u);

    /* Direct L0 telemetry wiring helper resets the slot and populates platform identity. */
    telemetryPublishThermal(1000, TRUE, 2000, TRUE, 3000, TRUE, 4000, TRUE, 1u);
    board_hwmon_init();
    TelemetrySnapshot snapshot;
    CHECK(telemetryReadSnapshot(&snapshot) != FALSE);
    CHECK(snapshot.identityValid == TRUE);
    CHECK(std::strcmp(snapshot.board, "piano") == 0);
    CHECK(std::strcmp(snapshot.soc, "SM8750") == 0);
    CHECK(snapshot.cpuCount == 8u);
    CHECK(snapshot.hasEaccTemp == FALSE);
    CHECK(snapshot.hasPaccTemp == FALSE);
    CHECK(snapshot.hasGpuTemp == FALSE);
    CHECK(snapshot.hasBattTemp == FALSE);
}

/* ============================ 8. Board commands =========================================== */

VOID CaptureEmit(VOID *ctx, const CHAR8 *str)
{
    if ((ctx != nullptr) && (str != nullptr)) {
        static_cast<std::string *>(ctx)->append(str);
    }
}

bool Contains(const std::string &haystack, const CHAR8 *needle)
{
    return haystack.find(needle) != std::string::npos;
}

void TestBoardCmds()
{
    cmd_reg_reset_for_test();
    board_cmds_register_all();
    CHECK(cmd_reg_count() == 1u);

    std::string info;
    CHECK(board_handle_command("board.info", CaptureEmit, &info) != FALSE);
    CHECK(Contains(info, "Xiaomi Pad 8 Pro"));
    CHECK(Contains(info, "SM8750"));
    CHECK(Contains(info, "Oryon 6E+2P"));
    CHECK(Contains(info, "Adreno 830"));
    CHECK(Contains(info, "3200x2136"));
    CHECK(Contains(info, "OS4.0.5.0.XPYCNXM"));
    CHECK(Contains(info, "macos-27.3-26C5035r"));
    CHECK(Contains(info, "Mac17,11"));

    std::string pins;
    CHECK(board_handle_command("board.pins", CaptureEmit, &pins) != FALSE);
    CHECK(Contains(pins, "panel_reset"));
    CHECK(Contains(pins, "gpio=98"));
    CHECK(Contains(pins, "touch_irq"));
    CHECK(Contains(pins, "gpio=162"));
    CHECK(Contains(pins, "shared"));
    CHECK(Contains(pins, "36..39"));
    CHECK(Contains(pins, "48..51"));
    CHECK(Contains(pins, "  reserved 74\r\n"));

    std::string buses;
    CHECK(board_handle_command("board.buses", CaptureEmit, &buses) != FALSE);
    CHECK(Contains(buses, "qupv3_se2_spi"));
    CHECK(Contains(buses, "0x00A88000"));
    CHECK(Contains(buses, "0x163"));
    CHECK(Contains(buses, "Novatek NT36532E"));
    CHECK(Contains(buses, "wcd939x"));
    CHECK(Contains(buses, "0x0E"));
    CHECK(Contains(buses, "0x06AD0000"));
    CHECK(Contains(buses, "0x06CA0000"));

    std::string pas;
    CHECK(board_handle_command("board.pas", CaptureEmit, &pas) != FALSE);
    CHECK(Contains(pas, "  pas adsp"));
    CHECK(Contains(pas, "0xB8200000"));
    CHECK(Contains(pas, "0x5780000"));
    CHECK(Contains(pas, "  pas adsp_dtb"));
    CHECK(Contains(pas, "0x9ED80000"));
    CHECK(Contains(pas, "0x80000"));
    CHECK(Contains(pas, "enabled=1"));
    CHECK(Contains(pas, "  pas mpss"));
    CHECK(Contains(pas, "enabled=0"));

    std::string power;
    CHECK(board_handle_command("board.power", CaptureEmit, &power) != FALSE);
    CHECK(Contains(power, "pmih010x_batt_therm"));
    CHECK(Contains(power, "0x744"));
    CHECK(Contains(power, "gfx.lvl"));
    CHECK(Contains(power, "MC4"));
    CHECK(Contains(power, "xnu_window"));
    CHECK(Contains(power, "0x240000000"));
    CHECK(Contains(power, "0xAFFE00000"));
    CHECK(Contains(power, "smem_mem"));
    CHECK(Contains(power, "Piano_Log"));

    std::string help;
    CHECK(board_handle_command("board.help", CaptureEmit, &help) != FALSE);
    CHECK(Contains(help, "board.info"));
    CHECK(Contains(help, "board.power"));

    /* Bare `board` and leading whitespace are accepted; unknown subcommands are declined. */
    std::string bare;
    CHECK(board_handle_command("  board", CaptureEmit, &bare) != FALSE);
    CHECK(Contains(bare, "board.help"));
    CHECK(board_handle_command("board.nope", CaptureEmit, &bare) == FALSE);
    CHECK(board_handle_command("board", nullptr, &bare) == FALSE);
    CHECK(board_handle_command(nullptr, CaptureEmit, &bare) == FALSE);

    /* Dispatch through the Layer 0 registry. */
    std::string dispatched;
    CHECK(cmd_reg_dispatch("board.info", CaptureEmit, &dispatched) != FALSE);
    CHECK(Contains(dispatched, "SM8750"));
    CHECK(cmd_reg_dispatch("board.unknown", CaptureEmit, &dispatched) == FALSE);
}

} /* namespace */

int main()
{
    TestIdentity();
    TestPins();
    TestBuses();
    TestSmmu();
    TestPas();
    TestPower();
    TestBoardInit();
    TestBoardCmds();

    std::printf("board_map_test: %u checks, %u failures\n", (unsigned)gChecks,
                (unsigned)gFailures);
    return (gFailures == 0u) ? 0 : 1;
}
