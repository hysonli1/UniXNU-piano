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
 *   7. PianoBoardInit: 21-hook manifest order, idempotency, optional-NULL skipping through
 *      Layer 0 PianoInitTable (compiled with PIANO_BOARD_INIT_HOST_TEST).
 *   8. PianoBoardCmds: registration + read-only board.info/pins/buses/pas/power rendering.
 *
 * Compiled with -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti and linked with
 * Common's PianoInitTable.cpp and PianoCmdRegistry.cpp.
 */
#include "types.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "core/Board/PianoBoardIdentity.h"
#include "core/Board/PianoPinMap.h"
#include "core/Board/PianoBusMap.h"
#include "core/Board/PianoSmmuMap.h"
#include "core/Board/PianoPasMap.h"
#include "core/Board/PianoPowerMap.h"
#include "core/Board/PianoBoardInit.h"
#include "core/Board/PianoBoardCmds.h"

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

const PianoBoardPin *FindPin(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardPins); ++i) {
        if (std::strcmp(kPianoBoardPins[i].name, name) == 0) {
            return &kPianoBoardPins[i];
        }
    }
    return nullptr;
}

const PianoBoardQupSe *FindSe(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardQupSe); ++i) {
        if (std::strcmp(kPianoBoardQupSe[i].name, name) == 0) {
            return &kPianoBoardQupSe[i];
        }
    }
    return nullptr;
}

const PianoBoardSmmuStream *FindAppsStream(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoAppsSmmuStreams); ++i) {
        if (std::strcmp(kPianoAppsSmmuStreams[i].name, name) == 0) {
            return &kPianoAppsSmmuStreams[i];
        }
    }
    return nullptr;
}

const PianoBoardSmmuStream *FindKgslStream(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoKgslSmmuStreams); ++i) {
        if (std::strcmp(kPianoKgslSmmuStreams[i].name, name) == 0) {
            return &kPianoKgslSmmuStreams[i];
        }
    }
    return nullptr;
}

const PianoBoardPasRegion *FindPas(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoPasRegions); ++i) {
        if (std::strcmp(kPianoPasRegions[i].name, name) == 0) {
            return &kPianoPasRegions[i];
        }
    }
    return nullptr;
}

const PianoBoardPmic *FindPmic(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoSpmiPmics); ++i) {
        if (std::strcmp(kPianoSpmiPmics[i].name, name) == 0) {
            return &kPianoSpmiPmics[i];
        }
    }
    return nullptr;
}

const PianoBoardAdcChannel *FindAdc(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardAdcChannels); ++i) {
        if (std::strcmp(kPianoBoardAdcChannels[i].name, name) == 0) {
            return &kPianoBoardAdcChannels[i];
        }
    }
    return nullptr;
}

const PianoBoardReservedMem *FindMem(const CHAR8 *name)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoReservedMemory); ++i) {
        if (std::strcmp(kPianoReservedMemory[i].name, name) == 0) {
            return &kPianoReservedMemory[i];
        }
    }
    return nullptr;
}

BOOL IsTopLevel(const PianoBoardReservedMem *row)
{
    return ((row->kind == PIANO_BOARD_MEM_FIRMWARE) ||
            (row->kind == PIANO_BOARD_MEM_CONTAINER) ||
            (row->kind == PIANO_BOARD_MEM_XNU_WINDOW)) ? TRUE : FALSE;
}

bool PmicHasSid(UINT32 sid)
{
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoSpmiPmics); ++i) {
        if (kPianoSpmiPmics[i].sid == sid) {
            return true;
        }
    }
    return false;
}

#define CHECK_PIN_GPIO(pin_name, expected)                                                       \
    do {                                                                                         \
        const PianoBoardPin *pin_ = FindPin(pin_name);                                           \
        CHECK(pin_ != nullptr);                                                                  \
        if (pin_ != nullptr) {                                                                   \
            CHECK(pin_->gpio == (UINT32)(expected));                                             \
        }                                                                                        \
    } while (0)

#define CHECK_APP_SID(name, sid_, mask_)                                                         \
    do {                                                                                         \
        const PianoBoardSmmuStream *s_ = FindAppsStream(name);                                   \
        CHECK(s_ != nullptr);                                                                    \
        if (s_ != nullptr) {                                                                     \
            CHECK(s_->sid == (UINT16)(sid_));                                                    \
            CHECK(s_->mask == (UINT16)(mask_));                                                  \
        }                                                                                        \
    } while (0)

#define CHECK_KGSL_SID(name, sid_)                                                               \
    do {                                                                                         \
        const PianoBoardSmmuStream *s_ = FindKgslStream(name);                                   \
        CHECK(s_ != nullptr);                                                                    \
        if (s_ != nullptr) {                                                                     \
            CHECK(s_->sid == (UINT16)(sid_));                                                    \
        }                                                                                        \
    } while (0)

#define CHECK_PAS(name, id_, base_, size_, enabled_)                                             \
    do {                                                                                         \
        const PianoBoardPasRegion *p_ = FindPas(name);                                           \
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
        const PianoBoardReservedMem *m_ = FindMem(name);                                         \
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
    CHECK(std::strcmp(PIANO_BOARD_NAME, "piano") == 0);
    CHECK(std::strcmp(PIANO_BOARD_SOC_NAME, "SM8750") == 0);
    CHECK(std::strcmp(PIANO_BOARD_CPU_MODEL, "Oryon") == 0);
    CHECK(std::strcmp(PIANO_BOARD_CPU_CLUSTER_LAYOUT, "6E+2P") == 0);
    CHECK(std::strcmp(PIANO_BOARD_GPU_NAME, "Adreno 830") == 0);
    CHECK(PIANO_BOARD_CPU_COUNT == 8u);
    CHECK(PIANO_BOARD_CPU_E_COUNT == 6u);
    CHECK(PIANO_BOARD_CPU_P_COUNT == 2u);
    CHECK((PIANO_BOARD_CPU_E_COUNT + PIANO_BOARD_CPU_P_COUNT) == PIANO_BOARD_CPU_COUNT);
    CHECK(PIANO_BOARD_RAM_GIB == 12u);
    CHECK(PIANO_BOARD_RAM_BYTES == (12ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(PIANO_BOARD_STORAGE_GIB == 256u);
    CHECK(PIANO_BOARD_DISPLAY_WIDTH == 3200u);
    CHECK(PIANO_BOARD_DISPLAY_HEIGHT == 2136u);
    CHECK(PIANO_BOARD_MSM_ID == 0x26au);
    CHECK(PIANO_BOARD_MSM_REV == 0x20000u);
    CHECK(PIANO_BOARD_BOARD_ID == 0x40008u);
    CHECK(PIANO_BOARD_BOARD_ID_REV == 0u);
    CHECK(std::strcmp(PIANO_BOARD_PANEL_PRIMARY, "p81_35_02_0b") == 0);
    CHECK(std::strcmp(PIANO_BOARD_PANEL_SECONDARY, "p81_42_02_0a") == 0);
    CHECK(std::strcmp(PIANO_BOARD_FIRMWARE_BASELINE, "OS4.0.5.0.XPYCNXM") == 0);
    CHECK(std::strcmp(PIANO_BOARD_OS_PROFILE, "macos-27.3-26C5035r") == 0);
    CHECK(std::strcmp(PIANO_BOARD_ATT_MACHINE_MODEL, "Mac17,11") == 0);
    CHECK(std::strcmp(PIANO_BOARD_ATT_CHIP_ID, "T6050") == 0);
}

/* ============================ 2. Pin map ================================================== */

void TestPins()
{
    CHECK(PIANO_BOARD_TLMM_BASE == 0x0F000000ULL);
    CHECK(PIANO_BOARD_TLMM_SIZE == 0x01000000u);
    CHECK(PIANO_BOARD_TLMM_GPIO_BASE == 0x0F100000ULL);
    CHECK(PIANO_BOARD_TLMM_GPIO_STRIDE == 0x1000u);
    CHECK(PIANO_BOARD_TLMM_GPIO_COUNT == 216u);
    CHECK(ARRAY_SIZE(kPianoBoardPins) == PIANO_BOARD_PIN_COUNT);
    CHECK(PIANO_BOARD_PIN_COUNT == 30u);
    CHECK(pianoBoardPinPhys(0u) == 0x0F100000ULL);
    CHECK(pianoBoardPinPhys(98u) == (0x0F100000ULL + 98ULL * 0x1000ULL));
    CHECK(pianoBoardPinPhys(209u) == (0x0F100000ULL + 209ULL * 0x1000ULL));

    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardPins); ++i) {
        const PianoBoardPin *pin = &kPianoBoardPins[i];
        CHECK(pin->name != nullptr);
        CHECK(pin->name[0] != '\0');
        CHECK(pin->subsystem != nullptr);
        CHECK(pin->role != nullptr);
        CHECK(pin->gpio < PIANO_BOARD_TLMM_GPIO_COUNT);
        CHECK(pianoBoardGpioIsReserved(pin->gpio) == FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardPin *other = &kPianoBoardPins[j];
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

    CHECK(PIANO_BOARD_PIN_PANEL_RESET_GPIO == 98u);
    CHECK(PIANO_BOARD_PIN_LCD_ID_GPIO == 100u);
    CHECK(PIANO_BOARD_LCD_VENDOR_BOE == 1u);
    CHECK(PIANO_BOARD_PIN_TOUCH_IRQ_GPIO == 162u);
    CHECK(PIANO_BOARD_PIN_BL_HWEN_GPIO == 2u);
    CHECK(PIANO_BOARD_PIN_FS19XX_RST0_GPIO == 107u);
    CHECK(PIANO_BOARD_PIN_FS19XX_RST1_GPIO == 108u);
    CHECK(PIANO_BOARD_PIN_FS19XX_RST2_GPIO == 128u);
    CHECK(PIANO_BOARD_PIN_FS19XX_RST3_GPIO == 129u);
    CHECK(PIANO_BOARD_PIN_FS19XX_IRQ0_GPIO == 66u);
    CHECK(PIANO_BOARD_PIN_FS19XX_IRQ1_GPIO == 67u);
    CHECK(PIANO_BOARD_PIN_FS19XX_IRQ2_GPIO == 81u);
    CHECK(PIANO_BOARD_PIN_FS19XX_IRQ3_GPIO == 84u);
    CHECK(PIANO_BOARD_PIN_NANOSIC_STATUS_GPIO == 95u);
    CHECK(PIANO_BOARD_PIN_NANOSIC_IRQ_GPIO == 97u);
    CHECK(PIANO_BOARD_PIN_NANOSIC_RST_GPIO == 188u);
    CHECK(PIANO_BOARD_PIN_POGO_KB_BACK_GPIO == 11u);
    CHECK(PIANO_BOARD_PIN_POGO_KB_FRONT_GPIO == 80u);
    CHECK(PIANO_BOARD_PIN_POGO_LP_NEN_GPIO == 99u);
    CHECK(PIANO_BOARD_PIN_POGO_REV_BOOST_GPIO == 120u);
    CHECK(PIANO_BOARD_PIN_POGO_REV_TXON_GPIO == 14u);
    CHECK(PIANO_BOARD_PIN_HALL_TABLE_GPIO == 11u);
    CHECK(PIANO_BOARD_PIN_HALL_LID_GPIO == 80u);
    CHECK(PIANO_BOARD_PIN_FP_IRQ_GPIO == 85u);
    CHECK(PIANO_BOARD_PIN_NTAG_IRQ_GPIO == 209u);
    CHECK(PIANO_BOARD_PIN_WLAN_EN_GPIO == 16u);
    CHECK(PIANO_BOARD_PIN_BT_SW_GPIO == 18u);
    CHECK(PIANO_BOARD_PIN_WLAN_SW_GPIO == 19u);
    CHECK(PIANO_BOARD_PIN_HOST_SOL_GPIO == 202u);
    CHECK(PIANO_BOARD_PIN_DEV_SOL_GPIO == 203u);
    CHECK(PIANO_BOARD_PIN_PCIE0_CLKREQ_GPIO == 103u);

    CHECK(ARRAY_SIZE(kPianoReservedGpioRanges) == PIANO_BOARD_RESERVED_GPIO_RANGE_COUNT);
    CHECK(ARRAY_SIZE(kPianoReservedGpios) == PIANO_BOARD_RESERVED_GPIO_COUNT);
    CHECK(PIANO_BOARD_RESERVED_GPIO_COUNT == 9u);

    /* Flatten the ranges and compare with the flat list. */
    UINT32 flatIndex = 0u;
    for (UINTN r = 0u; r < ARRAY_SIZE(kPianoReservedGpioRanges); ++r) {
        const UINT32 first = kPianoReservedGpioRanges[r].first;
        const UINT32 count = kPianoReservedGpioRanges[r].count;
        CHECK(count > 0u);
        for (UINT32 g = first; g < (first + count); ++g) {
            CHECK(flatIndex < ARRAY_SIZE(kPianoReservedGpios));
            if (flatIndex < ARRAY_SIZE(kPianoReservedGpios)) {
                CHECK(kPianoReservedGpios[flatIndex] == g);
            }
            CHECK(g < PIANO_BOARD_TLMM_GPIO_COUNT);
            CHECK(pianoBoardGpioIsReserved(g) != FALSE);
            ++flatIndex;
        }
    }
    CHECK(flatIndex == PIANO_BOARD_RESERVED_GPIO_COUNT);
    CHECK(pianoBoardGpioIsReserved(35u) == FALSE);
    CHECK(pianoBoardGpioIsReserved(36u) != FALSE);
    CHECK(pianoBoardGpioIsReserved(39u) != FALSE);
    CHECK(pianoBoardGpioIsReserved(40u) == FALSE);
    CHECK(pianoBoardGpioIsReserved(47u) == FALSE);
    CHECK(pianoBoardGpioIsReserved(48u) != FALSE);
    CHECK(pianoBoardGpioIsReserved(51u) != FALSE);
    CHECK(pianoBoardGpioIsReserved(52u) == FALSE);
    CHECK(pianoBoardGpioIsReserved(74u) != FALSE);
    CHECK(pianoBoardGpioIsReserved(75u) == FALSE);
}

/* ============================ 3. Bus map ================================================== */

void TestBuses()
{
    CHECK(ARRAY_SIZE(kPianoBoardQupSe) == PIANO_BOARD_QUP_SE_COUNT);
    CHECK(PIANO_BOARD_QUP_SE_COUNT == 14u);
    CHECK(PIANO_BOARD_BUS_QUP_SE_SIZE == 0x4000u);
    CHECK(PIANO_BOARD_BUS_QUP_WRAP1_BASE == 0x00AC0000ULL);
    CHECK(PIANO_BOARD_BUS_QUP_WRAP2_BASE == 0x008C0000ULL);
    CHECK(PIANO_BOARD_BUS_QUP_HUB_BASE == 0x009C0000ULL);

    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardQupSe); ++i) {
        const PianoBoardQupSe *se = &kPianoBoardQupSe[i];
        CHECK(se->name != nullptr);
        CHECK(se->owner != nullptr);
        CHECK(se->device != nullptr);
        CHECK(se->size == 0x4000u);
        CHECK((se->base % se->size) == 0u);
        CHECK(se->gicSpi < 0x400u);
        CHECK(se->base >= 0x00800000ULL);
        CHECK(se->base < 0x00B00000ULL);
        if (se->wrapper == 1u) {
            CHECK(se->wrapperBase == PIANO_BOARD_BUS_QUP_WRAP1_BASE);
        } else if (se->wrapper == 2u) {
            CHECK(se->wrapperBase == PIANO_BOARD_BUS_QUP_WRAP2_BASE);
        } else {
            CHECK(se->wrapper == 0u);
            CHECK(se->wrapperBase == PIANO_BOARD_BUS_QUP_HUB_BASE);
        }
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardQupSe *other = &kPianoBoardQupSe[j];
            CHECK(std::strcmp(se->name, other->name) != 0);
            CHECK(se->base != other->base);
            CHECK(se->gicSpi != other->gicSpi);
            CHECK(pianoBoardBusRangesOverlap(se->base, se->size, other->base, other->size) ==
                  FALSE);
        }
    }

    const PianoBoardQupSe *se2 = FindSe("qupv3_se2_spi");
    CHECK(se2 != nullptr);
    if (se2 != nullptr) {
        CHECK(se2->base == 0x00A88000ULL);
        CHECK(se2->gicSpi == 0x163u);
        CHECK(se2->protocol == PIANO_BOARD_BUS_PROTO_SPI);
        CHECK(se2->wrapper == 1u);
    }
    const PianoBoardQupSe *se3 = FindSe("qupv3_se3_i2c");
    CHECK(se3 != nullptr);
    if (se3 != nullptr) {
        CHECK(se3->base == 0x00A8C000ULL);
        CHECK(se3->gicSpi == 0x164u);
        CHECK(se3->protocol == PIANO_BOARD_BUS_PROTO_I2C);
    }
    CHECK(PIANO_BOARD_BUS_SE2_SPI_GIC_SPI == 0x163u);
    CHECK(PIANO_BOARD_BUS_SE3_I2C_GIC_SPI == 0x164u);
    CHECK(PIANO_BOARD_BUS_SE5_I2C_GIC_SPI == 0x166u);
    CHECK(PIANO_BOARD_BUS_SE6_I2C_GIC_SPI == 0x16Bu);
    CHECK(PIANO_BOARD_BUS_SE7_2UART_GIC_SPI == 0x243u);
    CHECK(PIANO_BOARD_BUS_SE8_I2C_GIC_SPI == 0x175u);
    CHECK(PIANO_BOARD_BUS_SE9_I2C_GIC_SPI == 0x247u);
    CHECK(PIANO_BOARD_BUS_SE10_I2C_GIC_SPI == 0x248u);
    CHECK(PIANO_BOARD_BUS_SE11_I2C_GIC_SPI == 0x249u);
    CHECK(PIANO_BOARD_BUS_SE13_I2C_GIC_SPI == 0x24Bu);
    CHECK(PIANO_BOARD_BUS_SE14_4UART_GIC_SPI == 0x1CDu);
    CHECK(PIANO_BOARD_BUS_SE15_SPI_GIC_SPI == 0x1CEu);
    CHECK(PIANO_BOARD_BUS_HUB_I2C0_GIC_SPI == 0x1D0u);
    CHECK(PIANO_BOARD_BUS_HUB_I2C3_GIC_SPI == 0x1D3u);

    /* I2C slave devices. */
    CHECK(ARRAY_SIZE(kPianoBoardI2cDevices) == PIANO_BOARD_I2C_DEVICE_COUNT);
    CHECK(PIANO_BOARD_I2C_DEVICE_COUNT == 15u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardI2cDevices); ++i) {
        const PianoBoardI2cDevice *dev = &kPianoBoardI2cDevices[i];
        CHECK(dev->name != nullptr);
        CHECK(dev->subsystem != nullptr);
        CHECK(dev->addr7 != 0u);
        CHECK(dev->addr7 <= 0x7Fu);

        BOOL found = FALSE;
        for (UINTN s = 0u; s < ARRAY_SIZE(kPianoBoardQupSe); ++s) {
            const PianoBoardQupSe *se = &kPianoBoardQupSe[s];
            if ((se->base == dev->seBase) && (se->protocol == PIANO_BOARD_BUS_PROTO_I2C) &&
                (se->seIndex == dev->seIndex)) {
                found = TRUE;
                break;
            }
        }
        CHECK(found != FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardI2cDevice *other = &kPianoBoardI2cDevices[j];
            CHECK(std::strcmp(dev->name, other->name) != 0);
            CHECK((dev->seBase != other->seBase) || (dev->addr7 != other->addr7));
        }
    }

    const PianoBoardI2cDevice *wcd = nullptr;
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardI2cDevices); ++i) {
        if (std::strcmp(kPianoBoardI2cDevices[i].name, "wcd939x") == 0) {
            wcd = &kPianoBoardI2cDevices[i];
        }
    }
    CHECK(wcd != nullptr);
    if (wcd != nullptr) {
        CHECK(wcd->seBase == PIANO_BOARD_BUS_SE3_I2C_BASE);
        CHECK(wcd->addr7 == 0x0Eu);
    }
    CHECK(PIANO_BOARD_I2C_ADDR_WCD939X == 0x0Eu);
    CHECK(PIANO_BOARD_I2C_ADDR_FSA4480 == 0x42u);
    CHECK(PIANO_BOARD_I2C_ADDR_SC8541 == 0x6Au);
    CHECK(PIANO_BOARD_I2C_ADDR_BQ27Z561 == 0x55u);
    CHECK(PIANO_BOARD_I2C_ADDR_NANOSIC803 == 0x4Cu);
    CHECK(PIANO_BOARD_I2C_ADDR_KTZ8866 == 0x11u);
    CHECK(PIANO_BOARD_I2C_ADDR_FRONT_CAM == 0x10u);
    CHECK(PIANO_BOARD_I2C_ADDR_CAM_EEPROM == 0x51u);
    CHECK(PIANO_BOARD_I2C_ADDR_FM19511_NTAG == 0x57u);
    CHECK(PIANO_BOARD_I2C_ADDR_FS19XX_FIRST == 0x34u);
    CHECK(PIANO_BOARD_I2C_ADDR_FS19XX_LAST == 0x37u);

    /* SPI devices. */
    CHECK(ARRAY_SIZE(kPianoBoardSpiDevices) == PIANO_BOARD_SPI_DEVICE_COUNT);
    CHECK(PIANO_BOARD_SPI_DEVICE_COUNT == 2u);
    CHECK(kPianoBoardSpiDevices[0].chipSelect == 0u);
    CHECK(kPianoBoardSpiDevices[0].seBase == PIANO_BOARD_BUS_SE2_SPI_BASE);
    CHECK(kPianoBoardSpiDevices[1].seBase == PIANO_BOARD_BUS_SE15_SPI_BASE);

    /* Non-QUP windows: PCIe0 + SoundWire. */
    CHECK(ARRAY_SIZE(kPianoBoardBusWindows) == PIANO_BOARD_BUS_WINDOW_COUNT);
    CHECK(PIANO_BOARD_BUS_WINDOW_COUNT == 10u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardBusWindows); ++i) {
        const PianoBoardBusWindow *win = &kPianoBoardBusWindows[i];
        CHECK(win->name != nullptr);
        CHECK(win->size > 0u);
        CHECK((win->base + win->size) > win->base);
        CHECK(pianoBoardBusRangesOverlap(win->base, win->size, win->base, win->size) != FALSE);
        CHECK(pianoBoardBusRangesOverlap(win->base, win->size, win->base + win->size, 1u) ==
              FALSE);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardBusWindow *other = &kPianoBoardBusWindows[j];
            CHECK(std::strcmp(win->name, other->name) != 0);
            CHECK(pianoBoardBusRangesOverlap(win->base, win->size, other->base, other->size) ==
                  FALSE);
        }
        for (UINTN s = 0u; s < ARRAY_SIZE(kPianoBoardQupSe); ++s) {
            const PianoBoardQupSe *se = &kPianoBoardQupSe[s];
            CHECK(pianoBoardBusRangesOverlap(win->base, win->size, se->base, se->size) == FALSE);
        }
    }
    CHECK(PIANO_BOARD_PCIE0_PARF_BASE == 0x01C00000ULL);
    CHECK(PIANO_BOARD_PCIE0_PARF_SIZE == 0x3000u);
    CHECK(PIANO_BOARD_SWR_RX_BASE == 0x06AD0000ULL);
    CHECK(PIANO_BOARD_SWR_RX_SIZE == 0x10000u);
    CHECK(PIANO_BOARD_SWR_RX_GIC_SPI == 155u);
    CHECK(PIANO_BOARD_SWR_BT_BASE == 0x06CA0000ULL);
    CHECK(PIANO_BOARD_SWR_BT_SIZE == 0x10000u);
    CHECK(PIANO_BOARD_SWR_BT_GIC_SPI == 138u);
}

/* ============================ 4. SMMU map ================================================= */

void TestSmmu()
{
    CHECK(PIANO_BOARD_APPS_SMMU_BASE == 0x15000000ULL);
    CHECK(PIANO_BOARD_APPS_SMMU_SIZE == 0x00100000u);
    CHECK(PIANO_BOARD_APPS_SMMU_SID_MASK == 0x7FFFu);
    CHECK(PIANO_BOARD_KGSL_SMMU_BASE == 0x03DA0000ULL);
    CHECK(PIANO_BOARD_KGSL_SMMU_SIZE == 0x00040000u);
    CHECK(ARRAY_SIZE(kPianoAppsSmmuStreams) == PIANO_BOARD_APPS_SMMU_STREAM_COUNT);
    CHECK(PIANO_BOARD_APPS_SMMU_STREAM_COUNT == 22u);
    CHECK(ARRAY_SIZE(kPianoKgslSmmuStreams) == PIANO_BOARD_KGSL_SMMU_STREAM_COUNT);
    CHECK(PIANO_BOARD_KGSL_SMMU_STREAM_COUNT == 4u);

    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoAppsSmmuStreams); ++i) {
        const PianoBoardSmmuStream *a = &kPianoAppsSmmuStreams[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->sid <= PIANO_BOARD_APPS_SMMU_SID_MASK);
        CHECK(a->mask <= PIANO_BOARD_APPS_SMMU_SID_MASK);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardSmmuStream *b = &kPianoAppsSmmuStreams[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(pianoBoardSmmuStreamsOverlap(a->sid, a->mask, b->sid, b->mask) == FALSE);
        }
    }
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoKgslSmmuStreams); ++i) {
        const PianoBoardSmmuStream *a = &kPianoKgslSmmuStreams[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->sid <= PIANO_BOARD_KGSL_SMMU_SID_MASK);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardSmmuStream *b = &kPianoKgslSmmuStreams[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(pianoBoardSmmuStreamsOverlap(a->sid, a->mask, b->sid, b->mask) == FALSE);
        }
    }

    /* The overlap helper itself: 0x800/0x02 matches 0x800 and 0x802, not 0x801. */
    CHECK(pianoBoardSmmuStreamsOverlap(0x0800u, 0x0002u, 0x0801u, 0u) == FALSE);
    CHECK(pianoBoardSmmuStreamsOverlap(0x0800u, 0x0002u, 0x0802u, 0u) != FALSE);
    CHECK(pianoBoardSmmuStreamsOverlap(0x0801u, 0u, 0x0801u, 0u) != FALSE);
    CHECK(pianoBoardSmmuStreamsOverlap(0x1001u, 0u, 0x1041u, 0u) == FALSE);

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

    CHECK_KGSL_SID("kgsl_user", 0x0000u);
    CHECK_KGSL_SID("kgsl_lpac", 0x0001u);
    CHECK_KGSL_SID("kgsl_gmu", 0x0005u);
    CHECK_KGSL_SID("kgsl_dma", 0x0007u);
}

/* ============================ 5. PAS map ================================================== */

void TestPas()
{
    CHECK(ARRAY_SIZE(kPianoPasRegions) == PIANO_BOARD_PAS_REGION_COUNT);
    CHECK(PIANO_BOARD_PAS_REGION_COUNT == 7u);

    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoPasRegions); ++i) {
        const PianoBoardPasRegion *a = &kPianoPasRegions[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->carveoutSize > 0u);
        CHECK((a->carveoutPhys % 0x1000ULL) == 0u);
        CHECK((a->carveoutSize % 0x1000ULL) == 0u);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardPasRegion *b = &kPianoPasRegions[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            CHECK(a->pasId != b->pasId);
            CHECK(pianoBoardMemRangesOverlap(a->carveoutPhys, a->carveoutSize, b->carveoutPhys,
                                             b->carveoutSize) == FALSE);
        }
        /* Every PAS carveout must be wholly inside the firmware PIL_Reserved window. */
        CHECK(pianoBoardMemContains(0x89E00000ULL, 0x19700000ULL, a->carveoutPhys,
                                    a->carveoutSize) != FALSE);
    }

    CHECK_PAS("mpss", 4u, 0x8BA00000ULL, 0x0F600000ULL, FALSE);
    CHECK_PAS("spss", 14u, 0x9B0A0000ULL, 0x001E0000ULL, TRUE);
    CHECK_PAS("video", 9u, 0x9C300000ULL, 0x00800000ULL, TRUE);
    CHECK_PAS("cvp", 0x1Au, 0x9CB00000ULL, 0x00700000ULL, TRUE);
    CHECK_PAS("cdsp", 18u, 0x9D200000ULL, 0x01900000ULL, TRUE);
    CHECK_PAS("soccp", 51u, 0x9EC00000ULL, 0x00180000ULL, TRUE);
    CHECK_PAS("adsp", 1u, 0x9EE00000ULL, 0x04580000ULL, TRUE);

    /* Cross-check each PAS carveout against its CHILD row in the reserved-memory table. */
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoPasRegions); ++i) {
        const PianoBoardPasRegion *pas = &kPianoPasRegions[i];
        const PianoBoardReservedMem *mem = FindMem(pas->name);
        CHECK(mem != nullptr);
        if (mem != nullptr) {
            CHECK(mem->kind == PIANO_BOARD_MEM_CHILD);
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
    CHECK(ARRAY_SIZE(kPianoSpmiPmics) == PIANO_BOARD_SPMI_PMIC_COUNT);
    CHECK(PIANO_BOARD_SPMI_PMIC_COUNT == 17u);
    CHECK(PIANO_BOARD_SPMI_SID_MAX == 15u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoSpmiPmics); ++i) {
        const PianoBoardPmic *pmic = &kPianoSpmiPmics[i];
        CHECK(pmic->name != nullptr);
        CHECK(pmic->role != nullptr);
        CHECK(pmic->sid <= PIANO_BOARD_SPMI_SID_MAX);
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(pmic->name, kPianoSpmiPmics[j].name) != 0);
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
        const PianoBoardPmic *pmic = FindPmic(kPmicExpect[i].name);
        CHECK(pmic != nullptr);
        if (pmic != nullptr) {
            CHECK(pmic->sid == kPmicExpect[i].sid);
        }
    }

    CHECK(ARRAY_SIZE(kPianoBoardAdcChannels) == PIANO_BOARD_ADC_CHANNEL_COUNT);
    CHECK(PIANO_BOARD_ADC_CHANNEL_COUNT == 21u);
    CHECK(PIANO_BOARD_ADC_CORE_THERM_COUNT == 11u);
    UINT32 thermCount = 0u;
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoBoardAdcChannels); ++i) {
        const PianoBoardAdcChannel *adc = &kPianoBoardAdcChannels[i];
        CHECK(adc->name != nullptr);
        CHECK(adc->code < 0x1000u);
        CHECK(PmicHasSid((UINT32)(adc->code >> 8)));
        if (adc->kind == PIANO_BOARD_ADC_THERMISTOR) {
            ++thermCount;
        }
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(adc->name, kPianoBoardAdcChannels[j].name) != 0);
            CHECK(adc->code != kPianoBoardAdcChannels[j].code);
        }
    }
    CHECK(thermCount == PIANO_BOARD_ADC_CORE_THERM_COUNT);
    for (UINTN i = 0u; i < PIANO_BOARD_ADC_CORE_THERM_COUNT; ++i) {
        CHECK(kPianoBoardAdcChannels[i].kind == PIANO_BOARD_ADC_THERMISTOR);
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
        const PianoBoardAdcChannel *adc = FindAdc(kAdcExpect[i].name);
        CHECK(adc != nullptr);
        if (adc != nullptr) {
            CHECK(adc->code == kAdcExpect[i].code);
        }
    }

    CHECK(ARRAY_SIZE(kPianoRpmhResources) == PIANO_BOARD_RPMH_RESOURCE_COUNT);
    CHECK(PIANO_BOARD_RPMH_RESOURCE_COUNT == 6u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoRpmhResources); ++i) {
        const PianoBoardRpmhResource *r = &kPianoRpmhResources[i];
        CHECK(r->name != nullptr);
        CHECK(std::strlen(r->name) <= 8u);
        for (UINTN j = 0u; j < i; ++j) {
            CHECK(std::strcmp(r->name, kPianoRpmhResources[j].name) != 0);
        }
    }
    struct RpmhExpect {
        const CHAR8      *name;
        PianoBoardRpmhKind kind;
    };
    static const RpmhExpect kRpmhExpect[] = {
        { "gfx.lvl", PIANO_BOARD_RPMH_ARC },  { "cx.lvl", PIANO_BOARD_RPMH_ARC },
        { "mx.lvl", PIANO_BOARD_RPMH_ARC },   { "mmcx.lvl", PIANO_BOARD_RPMH_ARC },
        { "MC4", PIANO_BOARD_RPMH_BCM },      { "SH5", PIANO_BOARD_RPMH_BCM },
    };
    for (UINTN i = 0u; i < ARRAY_SIZE(kRpmhExpect); ++i) {
        bool found = false;
        for (UINTN j = 0u; j < ARRAY_SIZE(kPianoRpmhResources); ++j) {
            if (std::strcmp(kPianoRpmhResources[j].name, kRpmhExpect[i].name) == 0) {
                CHECK(kPianoRpmhResources[j].kind == kRpmhExpect[i].kind);
                found = true;
            }
        }
        CHECK(found);
    }

    /* 12G SKU DRAM and XNU window geometry. */
    CHECK(PIANO_BOARD_DDR_TOP == 0xB00000000ULL);
    CHECK(PIANO_BOARD_DDR_CLASS_BYTES == (12ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK(PIANO_BOARD_HIGH_DRAM_BASE == 0x800000000ULL);
    CHECK((PIANO_BOARD_HIGH_DRAM_BASE + PIANO_BOARD_DDR_CLASS_BYTES) == PIANO_BOARD_DDR_TOP);
    CHECK(PIANO_BOARD_LOW_DRAM_BASE == 0x80000000ULL);
    CHECK(PIANO_BOARD_LOW4G_TOP == 0x100000000ULL);
    CHECK(PIANO_BOARD_XNU_WINDOW_BASE == 0x8C0000000ULL);
    CHECK(PIANO_BOARD_XNU_WINDOW_SIZE == 0x240000000ULL);
    CHECK(PIANO_BOARD_XNU_WINDOW_SIZE == (9ULL * 1024ULL * 1024ULL * 1024ULL));
    CHECK((PIANO_BOARD_XNU_WINDOW_BASE + PIANO_BOARD_XNU_WINDOW_SIZE) == PIANO_BOARD_DDR_TOP);
    CHECK(PIANO_BOARD_XNU_WINDOW_BASE >= PIANO_BOARD_HIGH_DRAM_BASE);
    CHECK(PIANO_BOARD_XNU_DARWINBOOT_SIZE_MIB == 9212u);
    CHECK(PIANO_BOARD_XNU_DARWINBOOT_BYTES == (9212ULL * 1024ULL * 1024ULL));
    CHECK(PIANO_BOARD_XNU_DARWINBOOT_BYTES <= PIANO_BOARD_XNU_WINDOW_SIZE);
    CHECK(PIANO_BOARD_PRAM_BASE == 0xAFFE00000ULL);
    CHECK(PIANO_BOARD_PRAM_SIZE == 0x100000ULL);
    CHECK(pianoBoardMemContains(PIANO_BOARD_XNU_WINDOW_BASE, PIANO_BOARD_XNU_WINDOW_SIZE,
                                PIANO_BOARD_PRAM_BASE, PIANO_BOARD_PRAM_SIZE) != FALSE);
    CHECK((PIANO_BOARD_PRAM_BASE + PIANO_BOARD_PRAM_SIZE) <= PIANO_BOARD_DDR_TOP);

    /* Reserved memory table invariants. */
    CHECK(ARRAY_SIZE(kPianoReservedMemory) == PIANO_BOARD_RESERVED_MEM_COUNT);
    CHECK(PIANO_BOARD_RESERVED_MEM_COUNT == 39u);
    for (UINTN i = 0u; i < ARRAY_SIZE(kPianoReservedMemory); ++i) {
        const PianoBoardReservedMem *a = &kPianoReservedMemory[i];
        CHECK(a->name != nullptr);
        CHECK(a->subsystem != nullptr);
        CHECK(a->size > 0u);
        CHECK((a->physBase + a->size) > a->physBase);
        for (UINTN j = 0u; j < i; ++j) {
            const PianoBoardReservedMem *b = &kPianoReservedMemory[j];
            CHECK(std::strcmp(a->name, b->name) != 0);
            if ((IsTopLevel(a) != FALSE) && (IsTopLevel(b) != FALSE)) {
                CHECK(pianoBoardMemRangesOverlap(a->physBase, a->size, b->physBase, b->size) ==
                      FALSE);
            }
        }

        if ((a->kind == PIANO_BOARD_MEM_CHILD) || (a->kind == PIANO_BOARD_MEM_PRAM)) {
            CHECK(a->parent != nullptr);
            const PianoBoardReservedMem *parent =
                (a->parent != nullptr) ? FindMem(a->parent) : nullptr;
            CHECK(parent != nullptr);
            if (parent != nullptr) {
                CHECK(pianoBoardMemContains(parent->physBase, parent->size, a->physBase,
                                            a->size) != FALSE);
                if (a->kind == PIANO_BOARD_MEM_CHILD) {
                    CHECK(parent->kind == PIANO_BOARD_MEM_CONTAINER);
                } else {
                    CHECK(parent->kind == PIANO_BOARD_MEM_XNU_WINDOW);
                }
            }
            /* A child may only overlap its own parent, never another top-level window. */
            for (UINTN j = 0u; j < ARRAY_SIZE(kPianoReservedMemory); ++j) {
                const PianoBoardReservedMem *b = &kPianoReservedMemory[j];
                if ((j == i) || (IsTopLevel(b) == FALSE)) {
                    continue;
                }
                if ((parent == b) || ((a->parent != nullptr) &&
                                      (std::strcmp(a->parent, b->name) == 0))) {
                    continue;
                }
                CHECK(pianoBoardMemRangesOverlap(a->physBase, a->size, b->physBase, b->size) ==
                      FALSE);
            }
        } else if (a->parent != nullptr) {
            CHECK(a->parent == nullptr);
        }

        if ((a->kind == PIANO_BOARD_MEM_FIRMWARE) || (a->kind == PIANO_BOARD_MEM_CONTAINER) ||
            (a->kind == PIANO_BOARD_MEM_CHILD)) {
            /* Every low-4G row is below 4 GiB (and therefore below the XNU window). */
            CHECK(a->physBase >= PIANO_BOARD_LOW_DRAM_BASE);
            CHECK(a->physBase < PIANO_BOARD_LOW4G_TOP);
            CHECK((a->physBase + a->size) <= PIANO_BOARD_LOW4G_TOP);
            CHECK((a->physBase + a->size) <= PIANO_BOARD_XNU_WINDOW_BASE);
        }
    }

    CHECK_MEM("gunyah_hyp", 0x80000000ULL, 0x01200000ULL, PIANO_BOARD_MEM_FIRMWARE);
    CHECK_MEM("aop_cmd_db_mem", 0x81C60000ULL, 0x00020000ULL, PIANO_BOARD_MEM_CHILD);
    CHECK_MEM("smem_mem", 0x81D00000ULL, 0x00200000ULL, PIANO_BOARD_MEM_FIRMWARE);
    CHECK_MEM("splash_region", 0xFC800000ULL, 0x02B00000ULL, PIANO_BOARD_MEM_FIRMWARE);
    CHECK_MEM("Piano_Log", 0xD7F00000ULL, 0x00100000ULL, PIANO_BOARD_MEM_FIRMWARE);
    CHECK_MEM("pil_reserved", 0x89E00000ULL, 0x19700000ULL, PIANO_BOARD_MEM_CONTAINER);
    CHECK_MEM("xnu_window", 0x8C0000000ULL, 0x240000000ULL, PIANO_BOARD_MEM_XNU_WINDOW);
    CHECK_MEM("pram", 0xAFFE00000ULL, 0x00100000ULL, PIANO_BOARD_MEM_PRAM);

    const PianoBoardReservedMem *pil = FindMem("pil_reserved");
    CHECK(pil != nullptr);
    if (pil != nullptr) {
        CHECK((pil->physBase + pil->size) == 0xA3500000ULL);
    }
    const PianoBoardReservedMem *adsp = FindMem("adsp");
    CHECK(adsp != nullptr);
    if (adsp != nullptr) {
        CHECK((adsp->physBase + adsp->size) == 0xA3380000ULL);
    }

    /* Boundary helper sanity. */
    CHECK(pianoBoardMemRangesOverlap(0x1000ULL, 0x1000ULL, 0x2000ULL, 0x1000ULL) == FALSE);
    CHECK(pianoBoardMemRangesOverlap(0x1000ULL, 0x1000ULL, 0x1FFFULL, 0x2ULL) != FALSE);
    CHECK(pianoBoardMemContains(0x1000ULL, 0x1000ULL, 0x1000ULL, 0x1000ULL) != FALSE);
    CHECK(pianoBoardMemContains(0x1000ULL, 0x1000ULL, 0x1800ULL, 0x800ULL) != FALSE);
    CHECK(pianoBoardMemContains(0x1000ULL, 0x1000ULL, 0x1800ULL, 0x801ULL) == FALSE);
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
DEFINE_FAKE_HOOK(FakeGpu, 4u)
DEFINE_FAKE_HOOK(FakeVideo, 5u)
DEFINE_FAKE_HOOK(FakeDisplay, 6u)
DEFINE_FAKE_HOOK(FakeKeystore, 7u)
DEFINE_FAKE_HOOK(FakeBacklight, 8u)
DEFINE_FAKE_HOOK(FakeUsbDebug, 9u)
DEFINE_FAKE_HOOK(FakeTouch, 10u)
DEFINE_FAKE_HOOK(FakeButtons, 11u)
DEFINE_FAKE_HOOK(FakeKeyboard, 12u)
DEFINE_FAKE_HOOK(FakeSensors, 13u)
DEFINE_FAKE_HOOK(FakeBattery, 14u)
DEFINE_FAKE_HOOK(FakeAudio, 15u)
DEFINE_FAKE_HOOK(FakeCharging, 16u)
DEFINE_FAKE_HOOK(FakeBluetooth, 17u)
DEFINE_FAKE_HOOK(FakeWifi, 18u)
DEFINE_FAKE_HOOK(FakePowerReset, 19u)
DEFINE_FAKE_HOOK(FakeDisplayPost, 20u)
DEFINE_FAKE_HOOK(FakeGpuLate, 21u)

PianoBoardInitHooks MakeFullHooks()
{
    PianoBoardInitHooks hooks = {
        FakeHwmon,      FakeAppsSmmu,  FakeUfs,      FakeGpu,        FakeVideo,
        FakeDisplay,    FakeKeystore,  FakeBacklight, FakeUsbDebug,  FakeTouch,
        FakeButtons,    FakeKeyboard,  FakeSensors,  FakeBattery,    FakeAudio,
        FakeCharging,   FakeBluetooth, FakeWifi,     FakePowerReset, FakeDisplayPost,
        FakeGpuLate,
    };
    return hooks;
}

bool HasRecord(const CHAR8 *name, PianoInitLevel *level, UINT16 *priority, BOOL *ran)
{
    const UINT32 count = piano_init_entry_count();
    for (UINT32 i = 0u; i < count; ++i) {
        PianoInitRecord record;
        if (piano_init_get_record(i, &record) == FALSE) {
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
    CHECK(piano_board_init_hook_count() == PIANO_BOARD_INIT_HOOK_COUNT);
    CHECK(PIANO_BOARD_INIT_HOOK_COUNT == 21u);

    piano_init_reset_for_test();
    gHookOrderCount = 0u;
    PianoBoardInitHooks full = MakeFullHooks();
    piano_board_init_set_hooks_for_test(&full);
    piano_board_init_register_all();
    CHECK(piano_init_entry_count() == 21u);

    PianoInitLevel level = PIANO_INIT_L0_CORE;
    UINT16 priority = 0u;
    BOOL ran = FALSE;
    CHECK(HasRecord("hwmon", &level, &priority, &ran));
    CHECK(level == PIANO_INIT_L0_CORE);
    CHECK(priority == 10u);
    CHECK(ran == FALSE);
    CHECK(HasRecord("display_post", &level, &priority, &ran));
    CHECK(level == PIANO_INIT_L5_POST_PERIPH);
    CHECK(priority == 10u);
    CHECK(HasRecord("gpu_late_start", &level, &priority, &ran));
    CHECK(level == PIANO_INIT_L6_LATE_GPU);

    piano_board_init_run_early();
    CHECK(gHookOrderCount == 2u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);

    piano_board_init_run_bsd();
    CHECK(gHookOrderCount == 6u);
    CHECK(gHookOrder[2] == 3u);
    CHECK(gHookOrder[3] == 4u);
    CHECK(gHookOrder[4] == 5u);
    CHECK(gHookOrder[5] == 6u);

    piano_board_init_run_peripherals();
    CHECK(gHookOrderCount == 19u);
    for (UINT32 i = 6u; i < 19u; ++i) {
        CHECK(gHookOrder[i] == (i + 1u));
    }

    piano_board_init_run_post_peripherals();
    CHECK(gHookOrderCount == 20u);
    CHECK(gHookOrder[19] == 20u);

    piano_board_init_run_late_gpu();
    CHECK(gHookOrderCount == 21u);
    CHECK(gHookOrder[20] == 21u);

    /* Idempotency: re-registering and re-running must not add executions. */
    piano_board_init_run_all();
    CHECK(gHookOrderCount == 21u);
    piano_board_init_run_early();
    piano_board_init_run_peripherals();
    CHECK(gHookOrderCount == 21u);
    CHECK(piano_board_init_executed_count() == 21u);

    for (UINT32 i = 0u; i < 21u; ++i) {
        CHECK(gHookOrder[i] == (i + 1u));
    }
    CHECK(piano_init_has_run("hwmon") != FALSE);
    CHECK(piano_init_has_run("gpu_late_start") != FALSE);
    CHECK(piano_init_has_run("no_such_hook") == FALSE);

    /* Optional NULL: hwmon (Task 3 slot) missing -> skipped, everything else still runs. */
    piano_init_reset_for_test();
    gHookOrderCount = 0u;
    PianoBoardInitHooks partial = MakeFullHooks();
    partial.hwmon = nullptr;
    piano_board_init_set_hooks_for_test(&partial);
    piano_board_init_run_all();
    CHECK(piano_init_entry_count() == 20u);
    CHECK(gHookOrderCount == 20u);
    CHECK(gHookOrder[0] == 2u);
    CHECK(piano_init_has_run("hwmon") == FALSE);
    CHECK(piano_init_has_run("apps_smmu_adopt") != FALSE);
    CHECK(piano_init_has_run("gpu_late_start") != FALSE);

    /* All hooks absent: registration succeeds with zero entries and run is a no-op. */
    piano_init_reset_for_test();
    gHookOrderCount = 0u;
    piano_board_init_set_hooks_for_test(nullptr);
    piano_board_init_register_all();
    CHECK(piano_init_entry_count() == 0u);
    piano_board_init_run_all();
    CHECK(gHookOrderCount == 0u);
    CHECK(piano_board_init_executed_count() == 0u);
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
    piano_cmd_reset_for_test();
    piano_board_cmds_register_all();
    CHECK(piano_cmd_count() == 1u);

    std::string info;
    CHECK(piano_board_handle_command("board.info", CaptureEmit, &info) != FALSE);
    CHECK(Contains(info, "Xiaomi Pad 8 Pro"));
    CHECK(Contains(info, "SM8750"));
    CHECK(Contains(info, "Oryon 6E+2P"));
    CHECK(Contains(info, "Adreno 830"));
    CHECK(Contains(info, "3200x2136"));
    CHECK(Contains(info, "OS4.0.5.0.XPYCNXM"));
    CHECK(Contains(info, "macos-27.3-26C5035r"));
    CHECK(Contains(info, "Mac17,11"));

    std::string pins;
    CHECK(piano_board_handle_command("board.pins", CaptureEmit, &pins) != FALSE);
    CHECK(Contains(pins, "panel_reset"));
    CHECK(Contains(pins, "gpio=98"));
    CHECK(Contains(pins, "touch_irq"));
    CHECK(Contains(pins, "gpio=162"));
    CHECK(Contains(pins, "shared"));
    CHECK(Contains(pins, "36..39"));
    CHECK(Contains(pins, "48..51"));
    CHECK(Contains(pins, "  reserved 74\r\n"));

    std::string buses;
    CHECK(piano_board_handle_command("board.buses", CaptureEmit, &buses) != FALSE);
    CHECK(Contains(buses, "qupv3_se2_spi"));
    CHECK(Contains(buses, "0x00A88000"));
    CHECK(Contains(buses, "0x163"));
    CHECK(Contains(buses, "Novatek NT36532E"));
    CHECK(Contains(buses, "wcd939x"));
    CHECK(Contains(buses, "0x0E"));
    CHECK(Contains(buses, "0x06AD0000"));
    CHECK(Contains(buses, "0x06CA0000"));

    std::string pas;
    CHECK(piano_board_handle_command("board.pas", CaptureEmit, &pas) != FALSE);
    CHECK(Contains(pas, "  pas adsp"));
    CHECK(Contains(pas, "0x9EE00000"));
    CHECK(Contains(pas, "0x4580000"));
    CHECK(Contains(pas, "enabled=1"));
    CHECK(Contains(pas, "  pas mpss"));
    CHECK(Contains(pas, "enabled=0"));

    std::string power;
    CHECK(piano_board_handle_command("board.power", CaptureEmit, &power) != FALSE);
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
    CHECK(piano_board_handle_command("board.help", CaptureEmit, &help) != FALSE);
    CHECK(Contains(help, "board.info"));
    CHECK(Contains(help, "board.power"));

    /* Bare `board` and leading whitespace are accepted; unknown subcommands are declined. */
    std::string bare;
    CHECK(piano_board_handle_command("  board", CaptureEmit, &bare) != FALSE);
    CHECK(Contains(bare, "board.help"));
    CHECK(piano_board_handle_command("board.nope", CaptureEmit, &bare) == FALSE);
    CHECK(piano_board_handle_command("board", nullptr, &bare) == FALSE);
    CHECK(piano_board_handle_command(nullptr, CaptureEmit, &bare) == FALSE);

    /* Dispatch through the Layer 0 registry. */
    std::string dispatched;
    CHECK(piano_cmd_dispatch("board.info", CaptureEmit, &dispatched) != FALSE);
    CHECK(Contains(dispatched, "SM8750"));
    CHECK(piano_cmd_dispatch("board.unknown", CaptureEmit, &dispatched) == FALSE);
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
