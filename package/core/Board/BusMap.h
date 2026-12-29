/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, SM8750 "sun") authoritative board bus & QUPv3 truth table.
 *
 * Covers every active QUPv3 serial engine on the three SM8750 wrappers (QUP1 @ 0x00AC0000,
 * QUP2 @ 0x008C0000 and the I2C hub wrapper @ 0x009C0000), every attached I2C/SPI device, and
 * the non-QUP PCIe0 (WCN7860 "peach") and SoundWire (RX WCD939x, BT WCN7860) MMIO windows.
 *
 * QUPv3 facts transcribed from the SM8750 Sun DTB/DTBO (OS4.0.5.0.XPYCNXM) and SunUEFI/
 * lenzhang on-device notes:
 *   - 16 KiB SE windows (0x4000), 0x1000 layout stride; wrappers 0x2000 common block.
 *   - GIC SPI numbers are the ones in the OS4.0.5.0 Sun DTB: se2=0x163, se3=0x164,
 *     se5=0x166, se6=0x16B, se7=0x243, se8=0x175, se9=0x247, se10=0x248, se11=0x249,
 *     se13=0x24B, se14=0x1CD, se15=0x1CE, hub0=0x1D0, hub3=0x1D3.
 *   - I2C addresses are 7-bit; every device below lives on the listed SE.
 *   - PCIe0 windows come from pcie@1c00000 (parf/phy/dm_core/elbi/iatu/conf/pcie_sm) plus
 *     the 0x40300000 + 0x03D00000 CPU->PCI memory window.
 *   - swr_rx = 0x06AD0000 (GIC SPI 155), swr_bt = 0x06CA0000 (GIC SPI 138), 64 KiB windows.
 *
 * Pure header-only C11 / C++20 data tables: types.h widths only, zero static constructors,
 * zero MMIO, zero IOKit.
 */
#pragma once
#ifndef BOARD_BUS_MAP_H
#define BOARD_BUS_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define BOARD_BUS_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define BOARD_BUS_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define BOARD_BUS_CONSTEXPR static const __attribute__((unused))
#else
#define BOARD_BUS_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. QUPv3 Wrapper / SE Geometry (SM8750 "sun")
 * ============================================================================================ */

#define BOARD_BUS_QUP_SE_SIZE         ((UINT32)0x00004000u) /* 16 KiB per SE */
#define BOARD_BUS_QUP_WRAP_SIZE       ((UINT32)0x00002000u) /* 8 KiB wrapper common block */

#define BOARD_BUS_QUP_WRAP1_BASE      0x00AC0000ULL /* qupv3_1: SE0 @ 0x00A80000 */
#define BOARD_BUS_QUP_WRAP2_BASE      0x008C0000ULL /* qupv3_2: SE0 @ 0x00880000 */
#define BOARD_BUS_QUP_HUB_BASE        0x009C0000ULL /* qupv3_i2c hub: SE0 @ 0x00980000 */

/* Named SE bases (all active 16 KiB windows). */
#define BOARD_BUS_SE2_SPI_BASE        0x00A88000ULL /* qupv3_se2_spi  */
#define BOARD_BUS_SE3_I2C_BASE        0x00A8C000ULL /* qupv3_se3_i2c  */
#define BOARD_BUS_SE5_I2C_BASE        0x00A94000ULL /* qupv3_se5_i2c  */
#define BOARD_BUS_SE6_I2C_BASE        0x00A98000ULL /* qupv3_se6_i2c  */
#define BOARD_BUS_SE7_2UART_BASE      0x00A9C000ULL /* qupv3_se7_2uart (debug UART) */
#define BOARD_BUS_SE8_I2C_BASE        0x00880000ULL /* qupv3_se8_i2c  */
#define BOARD_BUS_SE9_I2C_BASE        0x00884000ULL /* qupv3_se9_i2c  */
#define BOARD_BUS_SE10_I2C_BASE       0x00888000ULL /* qupv3_se10_i2c */
#define BOARD_BUS_SE11_I2C_BASE       0x0088C000ULL /* qupv3_se11_i2c */
#define BOARD_BUS_SE13_I2C_BASE       0x00894000ULL /* qupv3_se13_i2c (pogo control) */
#define BOARD_BUS_SE14_4UART_BASE     0x00898000ULL /* qupv3_se14_4uart (BT UART) */
#define BOARD_BUS_SE15_SPI_BASE       0x0089C000ULL /* qupv3_se15_spi (IR-SPI) */
#define BOARD_BUS_HUB_I2C0_BASE       0x00980000ULL /* qupv3_hub_i2c0 */
#define BOARD_BUS_HUB_I2C3_BASE       0x0098C000ULL /* qupv3_hub_i2c3 */

/* GIC SPI numbers (hex, as printed by the stock DTB / hardware tables). */
#define BOARD_BUS_SE2_SPI_GIC_SPI     ((UINT32)0x163u)
#define BOARD_BUS_SE3_I2C_GIC_SPI     ((UINT32)0x164u)
#define BOARD_BUS_SE5_I2C_GIC_SPI     ((UINT32)0x166u)
#define BOARD_BUS_SE6_I2C_GIC_SPI     ((UINT32)0x16Bu)
#define BOARD_BUS_SE7_2UART_GIC_SPI   ((UINT32)0x243u)
#define BOARD_BUS_SE8_I2C_GIC_SPI     ((UINT32)0x175u)
#define BOARD_BUS_SE9_I2C_GIC_SPI     ((UINT32)0x247u)
#define BOARD_BUS_SE10_I2C_GIC_SPI    ((UINT32)0x248u)
#define BOARD_BUS_SE11_I2C_GIC_SPI    ((UINT32)0x249u)
#define BOARD_BUS_SE13_I2C_GIC_SPI    ((UINT32)0x24Bu)
#define BOARD_BUS_SE14_4UART_GIC_SPI  ((UINT32)0x1CDu)
#define BOARD_BUS_SE15_SPI_GIC_SPI    ((UINT32)0x1CEu)
#define BOARD_BUS_HUB_I2C0_GIC_SPI    ((UINT32)0x1D0u)
#define BOARD_BUS_HUB_I2C3_GIC_SPI    ((UINT32)0x1D3u)

/* I2C slave addresses (7-bit). */
#define BOARD_I2C_ADDR_WCD939X        ((UINT8)0x0Eu)
#define BOARD_I2C_ADDR_FSA4480        ((UINT8)0x42u)
#define BOARD_I2C_ADDR_SC8541         ((UINT8)0x6Au)
#define BOARD_I2C_ADDR_BQ27Z561       ((UINT8)0x55u)
#define BOARD_I2C_ADDR_NANOSIC803     ((UINT8)0x4Cu)
#define BOARD_I2C_ADDR_KTZ8866        ((UINT8)0x11u)
#define BOARD_I2C_ADDR_FRONT_CAM      ((UINT8)0x10u)
#define BOARD_I2C_ADDR_CAM_EEPROM     ((UINT8)0x51u)
#define BOARD_I2C_ADDR_FM19511_NTAG   ((UINT8)0x57u)
#define BOARD_I2C_ADDR_FS19XX_FIRST   ((UINT8)0x34u)
#define BOARD_I2C_ADDR_FS19XX_LAST    ((UINT8)0x37u)

/* ============================================================================================
 * 2. Active QUPv3 Serial Engine Table (14 Engines)
 * ============================================================================================ */

typedef enum BoardBusProto {
    BOARD_BUS_PROTO_I2C  = 1u,
    BOARD_BUS_PROTO_SPI  = 2u,
    BOARD_BUS_PROTO_UART = 3u,
} BoardBusProto;

typedef struct BoardQupSe {
    const CHAR8      *name;        /* DT node label */
    const CHAR8      *owner;       /* subsystem owning the SE */
    UINT32            wrapper;     /* 1 = QUP1, 2 = QUP2, 0 = I2C hub wrapper */
    UINT32            seIndex;     /* DT SE number (label suffix / hub index) */
    BoardBusProto protocol;
    UINT64            base;        /* SE register base */
    UINT32            size;        /* 0x4000 */
    UINT64            wrapperBase; /* qup wrapper common block base */
    UINT32            gicSpi;      /* GIC SPI (INTID = 32 + gicSpi) */
    const CHAR8      *device;      /* attached device summary */
} BoardQupSe;

#define BOARD_QUP_SE_COUNT 14u

BOARD_BUS_CONSTEXPR BoardQupSe kBoardQupSe[BOARD_QUP_SE_COUNT] = {
    /* QUP1 (qupv3_1 @ 0x00AC0000): SE2..SE7. */
    { "qupv3_se2_spi", "touch", 1u, 2u, BOARD_BUS_PROTO_SPI,
      BOARD_BUS_SE2_SPI_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP1_BASE,
      BOARD_BUS_SE2_SPI_GIC_SPI, "Novatek NT36532E (CS0, pen support)" },
    { "qupv3_se3_i2c", "audio+usb", 1u, 3u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE3_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP1_BASE,
      BOARD_BUS_SE3_I2C_GIC_SPI, "WCD939x 0x0E; FSA4480 0x42" },
    { "qupv3_se5_i2c", "charging", 1u, 5u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE5_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP1_BASE,
      BOARD_BUS_SE5_I2C_GIC_SPI, "SC8541 master 0x6A; BQ27Z561 master 0x55" },
    { "qupv3_se6_i2c", "keyboard", 1u, 6u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE6_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP1_BASE,
      BOARD_BUS_SE6_I2C_GIC_SPI, "Nanosic 803 0x4C" },
    { "qupv3_se7_2uart", "debug", 1u, 7u, BOARD_BUS_PROTO_UART,
      BOARD_BUS_SE7_2UART_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP1_BASE,
      BOARD_BUS_SE7_2UART_GIC_SPI, "Debug UART" },

    /* QUP2 (qupv3_2 @ 0x008C0000): SE8..SE15. */
    { "qupv3_se8_i2c", "backlight", 2u, 8u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE8_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE8_I2C_GIC_SPI, "KTZ8866 #1 0x11" },
    { "qupv3_se9_i2c", "camera", 2u, 9u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE9_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE9_I2C_GIC_SPI, "Front camera sensor 0x10; EEPROM 0x51" },
    { "qupv3_se10_i2c", "ntag", 2u, 10u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE10_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE10_I2C_GIC_SPI, "FM19511 NTAG 0x57" },
    { "qupv3_se11_i2c", "power", 2u, 11u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE11_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE11_I2C_GIC_SPI, "BQ27Z561 slave 0x55" },
    { "qupv3_se13_i2c", "pogo", 2u, 13u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_SE13_I2C_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE13_I2C_GIC_SPI, "Pogo magnetic control" },
    { "qupv3_se14_4uart", "bluetooth", 2u, 14u, BOARD_BUS_PROTO_UART,
      BOARD_BUS_SE14_4UART_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE14_4UART_GIC_SPI, "Peach BT UART (WCN7860)" },
    { "qupv3_se15_spi", "ir", 2u, 15u, BOARD_BUS_PROTO_SPI,
      BOARD_BUS_SE15_SPI_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_WRAP2_BASE,
      BOARD_BUS_SE15_SPI_GIC_SPI, "IR-SPI" },

    /* I2C hub wrapper (qupv3_i2c @ 0x009C0000): hub SE0/SE3. */
    { "qupv3_hub_i2c0", "audio", 0u, 0u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_HUB_I2C0_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_HUB_BASE,
      BOARD_BUS_HUB_I2C0_GIC_SPI, "4x FS19xx 0x34/0x35/0x36/0x37" },
    { "qupv3_hub_i2c3", "backlight", 0u, 3u, BOARD_BUS_PROTO_I2C,
      BOARD_BUS_HUB_I2C3_BASE, BOARD_BUS_QUP_SE_SIZE, BOARD_BUS_QUP_HUB_BASE,
      BOARD_BUS_HUB_I2C3_GIC_SPI, "KTZ8866 #0 0x11" },
};

/* ============================================================================================
 * 3. I2C Slave Device Table (15 Devices Across 9 I2C Engines)
 * ============================================================================================ */

typedef struct BoardI2cDevice {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       seBase;
    UINT32       seIndex;
    UINT8        addr7;
} BoardI2cDevice;

#define BOARD_I2C_DEVICE_COUNT 15u

BOARD_BUS_CONSTEXPR BoardI2cDevice
    kBoardI2cDevices[BOARD_I2C_DEVICE_COUNT] = {
        { "wcd939x", "audio", BOARD_BUS_SE3_I2C_BASE, 3u, BOARD_I2C_ADDR_WCD939X },
        { "fsa4480", "usb-audio", BOARD_BUS_SE3_I2C_BASE, 3u, BOARD_I2C_ADDR_FSA4480 },
        { "sc8541_master", "charging", BOARD_BUS_SE5_I2C_BASE, 5u,
          BOARD_I2C_ADDR_SC8541 },
        { "bq27z561_master", "power", BOARD_BUS_SE5_I2C_BASE, 5u,
          BOARD_I2C_ADDR_BQ27Z561 },
        { "nanosic803", "keyboard", BOARD_BUS_SE6_I2C_BASE, 6u,
          BOARD_I2C_ADDR_NANOSIC803 },
        { "ktz8866_1", "backlight", BOARD_BUS_SE8_I2C_BASE, 8u,
          BOARD_I2C_ADDR_KTZ8866 },
        { "front_cam_sensor", "camera", BOARD_BUS_SE9_I2C_BASE, 9u,
          BOARD_I2C_ADDR_FRONT_CAM },
        { "front_cam_eeprom", "camera", BOARD_BUS_SE9_I2C_BASE, 9u,
          BOARD_I2C_ADDR_CAM_EEPROM },
        { "fm19511_ntag", "ntag", BOARD_BUS_SE10_I2C_BASE, 10u,
          BOARD_I2C_ADDR_FM19511_NTAG },
        { "bq27z561_slave", "power", BOARD_BUS_SE11_I2C_BASE, 11u,
          BOARD_I2C_ADDR_BQ27Z561 },
        { "fs19xx_0", "audio", BOARD_BUS_HUB_I2C0_BASE, 0u,
          BOARD_I2C_ADDR_FS19XX_FIRST },
        { "fs19xx_1", "audio", BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(BOARD_I2C_ADDR_FS19XX_FIRST + 1u) },
        { "fs19xx_2", "audio", BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(BOARD_I2C_ADDR_FS19XX_FIRST + 2u) },
        { "fs19xx_3", "audio", BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(BOARD_I2C_ADDR_FS19XX_FIRST + 3u) },
        { "ktz8866_0", "backlight", BOARD_BUS_HUB_I2C3_BASE, 3u,
          BOARD_I2C_ADDR_KTZ8866 },
    };

/* ============================================================================================
 * 4. SPI Devices
 * ============================================================================================ */

typedef struct BoardSpiDevice {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       seBase;
    UINT32       chipSelect;
    UINT32       maxHz; /* 0 = not captured by the board truth table */
    UINT32       mode;  /* (CPOL << 1) | CPHA */
    UINT32       bitsPerWord;
    const CHAR8 *note;
} BoardSpiDevice;

#define BOARD_SPI_DEVICE_COUNT 2u

BOARD_BUS_CONSTEXPR BoardSpiDevice
    kBoardSpiDevices[BOARD_SPI_DEVICE_COUNT] = {
        { "nt36532e", "touch", BOARD_BUS_SE2_SPI_BASE, 0u, 19200000u, 0u, 8u,
          "Novatek NT36532E, CS0, pen support" },
        { "ir_spi", "ir", BOARD_BUS_SE15_SPI_BASE, 0u, 0u, 0u, 8u, "IR-SPI transmitter" },
    };

/* ============================================================================================
 * 5. Non-QUP Bus Windows: PCIe0 (WCN7860) & SoundWire (RX / BT)
 * ============================================================================================ */

#define BOARD_PCIE0_PARF_BASE         0x01C00000ULL
#define BOARD_PCIE0_PARF_SIZE         ((UINT32)0x00003000u)
#define BOARD_PCIE0_PHY_BASE          0x01C06000ULL
#define BOARD_PCIE0_PHY_SIZE          ((UINT32)0x00002000u)
#define BOARD_PCIE0_DM_CORE_BASE      0x40000000ULL
#define BOARD_PCIE0_DM_CORE_SIZE      ((UINT32)0x00000F1Du)
#define BOARD_PCIE0_ELBI_BASE         0x40000F20ULL
#define BOARD_PCIE0_ELBI_SIZE         ((UINT32)0x000000A8u)
#define BOARD_PCIE0_IATU_BASE         0x40001000ULL
#define BOARD_PCIE0_IATU_SIZE         ((UINT32)0x00001000u)
#define BOARD_PCIE0_CONF_BASE         0x40100000ULL
#define BOARD_PCIE0_CONF_SIZE         ((UINT32)0x00100000u)
#define BOARD_PCIE0_SM_BASE           0x01D07000ULL
#define BOARD_PCIE0_SM_SIZE           ((UINT32)0x00007000u)
#define BOARD_PCIE0_MEM_BASE          0x40300000ULL
#define BOARD_PCIE0_MEM_SIZE          ((UINT32)0x03D00000u)

#define BOARD_SWR_RX_BASE             0x06AD0000ULL /* WCD939x RX SoundWire */
#define BOARD_SWR_RX_SIZE             ((UINT32)0x00010000u)
#define BOARD_SWR_RX_GIC_SPI          ((UINT32)0x09Bu) /* 155 */
#define BOARD_SWR_BT_BASE             0x06CA0000ULL /* WCN7860 BT SoundWire */
#define BOARD_SWR_BT_SIZE             ((UINT32)0x00010000u)
#define BOARD_SWR_BT_GIC_SPI          ((UINT32)0x08Au) /* 138 */

typedef struct BoardBusWindow {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       base;
    UINT64       size;
    const CHAR8 *device;
} BoardBusWindow;

#define BOARD_BUS_WINDOW_COUNT 10u

BOARD_BUS_CONSTEXPR BoardBusWindow
    kBoardBusWindows[BOARD_BUS_WINDOW_COUNT] = {
        { "pcie0_parf", "wifi", BOARD_PCIE0_PARF_BASE, BOARD_PCIE0_PARF_SIZE,
          "WCN7860 PCIe0 PARF" },
        { "pcie0_phy", "wifi", BOARD_PCIE0_PHY_BASE, BOARD_PCIE0_PHY_SIZE,
          "WCN7860 PCIe0 PHY" },
        { "pcie0_dm_core", "wifi", BOARD_PCIE0_DM_CORE_BASE,
          BOARD_PCIE0_DM_CORE_SIZE, "WCN7860 PCIe0 DBI/DM core" },
        { "pcie0_elbi", "wifi", BOARD_PCIE0_ELBI_BASE, BOARD_PCIE0_ELBI_SIZE,
          "WCN7860 PCIe0 ELBI" },
        { "pcie0_iatu", "wifi", BOARD_PCIE0_IATU_BASE, BOARD_PCIE0_IATU_SIZE,
          "WCN7860 PCIe0 iATU" },
        { "pcie0_conf", "wifi", BOARD_PCIE0_CONF_BASE, BOARD_PCIE0_CONF_SIZE,
          "WCN7860 PCIe0 config space" },
        { "pcie0_sm", "wifi", BOARD_PCIE0_SM_BASE, BOARD_PCIE0_SM_SIZE,
          "WCN7860 PCIe0 SM" },
        { "pcie0_mem", "wifi", BOARD_PCIE0_MEM_BASE, BOARD_PCIE0_MEM_SIZE,
          "WCN7860 PCIe0 64 MiB CPU->PCI memory window" },
        { "swr_rx", "audio", BOARD_SWR_RX_BASE, BOARD_SWR_RX_SIZE,
          "WCD939x RX SoundWire (GIC SPI 155)" },
        { "swr_bt", "audio", BOARD_SWR_BT_BASE, BOARD_SWR_BT_SIZE,
          "WCN7860 BT SoundWire (GIC SPI 138)" },
    };

/* ============================================================================================
 * 6. Pure Helpers
 * ============================================================================================ */

static inline BOOL boardBusRangesOverlap(UINT64 baseA, UINT64 sizeA, UINT64 baseB,
                                              UINT64 sizeB)
{
    if ((sizeA == 0u) || (sizeB == 0u)) {
        return FALSE;
    }
    return ((baseA < (baseB + sizeB)) && (baseB < (baseA + sizeA))) ? TRUE : FALSE;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_BUS_MAP_H */
