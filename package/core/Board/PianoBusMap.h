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
#ifndef PIANO_BOARD_BUS_MAP_H
#define PIANO_BOARD_BUS_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define PIANO_BOARD_BUS_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define PIANO_BOARD_BUS_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define PIANO_BOARD_BUS_CONSTEXPR static const __attribute__((unused))
#else
#define PIANO_BOARD_BUS_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. QUPv3 Wrapper / SE Geometry (SM8750 "sun")
 * ============================================================================================ */

#define PIANO_BOARD_BUS_QUP_SE_SIZE         ((UINT32)0x00004000u) /* 16 KiB per SE */
#define PIANO_BOARD_BUS_QUP_WRAP_SIZE       ((UINT32)0x00002000u) /* 8 KiB wrapper common block */

#define PIANO_BOARD_BUS_QUP_WRAP1_BASE      0x00AC0000ULL /* qupv3_1: SE0 @ 0x00A80000 */
#define PIANO_BOARD_BUS_QUP_WRAP2_BASE      0x008C0000ULL /* qupv3_2: SE0 @ 0x00880000 */
#define PIANO_BOARD_BUS_QUP_HUB_BASE        0x009C0000ULL /* qupv3_i2c hub: SE0 @ 0x00980000 */

/* Named SE bases (all active 16 KiB windows). */
#define PIANO_BOARD_BUS_SE2_SPI_BASE        0x00A88000ULL /* qupv3_se2_spi  */
#define PIANO_BOARD_BUS_SE3_I2C_BASE        0x00A8C000ULL /* qupv3_se3_i2c  */
#define PIANO_BOARD_BUS_SE5_I2C_BASE        0x00A94000ULL /* qupv3_se5_i2c  */
#define PIANO_BOARD_BUS_SE6_I2C_BASE        0x00A98000ULL /* qupv3_se6_i2c  */
#define PIANO_BOARD_BUS_SE7_2UART_BASE      0x00A9C000ULL /* qupv3_se7_2uart (debug UART) */
#define PIANO_BOARD_BUS_SE8_I2C_BASE        0x00880000ULL /* qupv3_se8_i2c  */
#define PIANO_BOARD_BUS_SE9_I2C_BASE        0x00884000ULL /* qupv3_se9_i2c  */
#define PIANO_BOARD_BUS_SE10_I2C_BASE       0x00888000ULL /* qupv3_se10_i2c */
#define PIANO_BOARD_BUS_SE11_I2C_BASE       0x0088C000ULL /* qupv3_se11_i2c */
#define PIANO_BOARD_BUS_SE13_I2C_BASE       0x00894000ULL /* qupv3_se13_i2c (pogo control) */
#define PIANO_BOARD_BUS_SE14_4UART_BASE     0x00898000ULL /* qupv3_se14_4uart (BT UART) */
#define PIANO_BOARD_BUS_SE15_SPI_BASE       0x0089C000ULL /* qupv3_se15_spi (IR-SPI) */
#define PIANO_BOARD_BUS_HUB_I2C0_BASE       0x00980000ULL /* qupv3_hub_i2c0 */
#define PIANO_BOARD_BUS_HUB_I2C3_BASE       0x0098C000ULL /* qupv3_hub_i2c3 */

/* GIC SPI numbers (hex, as printed by the stock DTB / hardware tables). */
#define PIANO_BOARD_BUS_SE2_SPI_GIC_SPI     ((UINT32)0x163u)
#define PIANO_BOARD_BUS_SE3_I2C_GIC_SPI     ((UINT32)0x164u)
#define PIANO_BOARD_BUS_SE5_I2C_GIC_SPI     ((UINT32)0x166u)
#define PIANO_BOARD_BUS_SE6_I2C_GIC_SPI     ((UINT32)0x16Bu)
#define PIANO_BOARD_BUS_SE7_2UART_GIC_SPI   ((UINT32)0x243u)
#define PIANO_BOARD_BUS_SE8_I2C_GIC_SPI     ((UINT32)0x175u)
#define PIANO_BOARD_BUS_SE9_I2C_GIC_SPI     ((UINT32)0x247u)
#define PIANO_BOARD_BUS_SE10_I2C_GIC_SPI    ((UINT32)0x248u)
#define PIANO_BOARD_BUS_SE11_I2C_GIC_SPI    ((UINT32)0x249u)
#define PIANO_BOARD_BUS_SE13_I2C_GIC_SPI    ((UINT32)0x24Bu)
#define PIANO_BOARD_BUS_SE14_4UART_GIC_SPI  ((UINT32)0x1CDu)
#define PIANO_BOARD_BUS_SE15_SPI_GIC_SPI    ((UINT32)0x1CEu)
#define PIANO_BOARD_BUS_HUB_I2C0_GIC_SPI    ((UINT32)0x1D0u)
#define PIANO_BOARD_BUS_HUB_I2C3_GIC_SPI    ((UINT32)0x1D3u)

/* I2C slave addresses (7-bit). */
#define PIANO_BOARD_I2C_ADDR_WCD939X        ((UINT8)0x0Eu)
#define PIANO_BOARD_I2C_ADDR_FSA4480        ((UINT8)0x42u)
#define PIANO_BOARD_I2C_ADDR_SC8541         ((UINT8)0x6Au)
#define PIANO_BOARD_I2C_ADDR_BQ27Z561       ((UINT8)0x55u)
#define PIANO_BOARD_I2C_ADDR_NANOSIC803     ((UINT8)0x4Cu)
#define PIANO_BOARD_I2C_ADDR_KTZ8866        ((UINT8)0x11u)
#define PIANO_BOARD_I2C_ADDR_FRONT_CAM      ((UINT8)0x10u)
#define PIANO_BOARD_I2C_ADDR_CAM_EEPROM     ((UINT8)0x51u)
#define PIANO_BOARD_I2C_ADDR_FM19511_NTAG   ((UINT8)0x57u)
#define PIANO_BOARD_I2C_ADDR_FS19XX_FIRST   ((UINT8)0x34u)
#define PIANO_BOARD_I2C_ADDR_FS19XX_LAST    ((UINT8)0x37u)

/* ============================================================================================
 * 2. Active QUPv3 Serial Engine Table (14 Engines)
 * ============================================================================================ */

typedef enum PianoBoardBusProto {
    PIANO_BOARD_BUS_PROTO_I2C  = 1u,
    PIANO_BOARD_BUS_PROTO_SPI  = 2u,
    PIANO_BOARD_BUS_PROTO_UART = 3u,
} PianoBoardBusProto;

typedef struct PianoBoardQupSe {
    const CHAR8      *name;        /* DT node label */
    const CHAR8      *owner;       /* subsystem owning the SE */
    UINT32            wrapper;     /* 1 = QUP1, 2 = QUP2, 0 = I2C hub wrapper */
    UINT32            seIndex;     /* DT SE number (label suffix / hub index) */
    PianoBoardBusProto protocol;
    UINT64            base;        /* SE register base */
    UINT32            size;        /* 0x4000 */
    UINT64            wrapperBase; /* qup wrapper common block base */
    UINT32            gicSpi;      /* GIC SPI (INTID = 32 + gicSpi) */
    const CHAR8      *device;      /* attached device summary */
} PianoBoardQupSe;

#define PIANO_BOARD_QUP_SE_COUNT 14u

PIANO_BOARD_BUS_CONSTEXPR PianoBoardQupSe kPianoBoardQupSe[PIANO_BOARD_QUP_SE_COUNT] = {
    /* QUP1 (qupv3_1 @ 0x00AC0000): SE2..SE7. */
    { "qupv3_se2_spi", "touch", 1u, 2u, PIANO_BOARD_BUS_PROTO_SPI,
      PIANO_BOARD_BUS_SE2_SPI_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP1_BASE,
      PIANO_BOARD_BUS_SE2_SPI_GIC_SPI, "Novatek NT36532E (CS0, pen support)" },
    { "qupv3_se3_i2c", "audio+usb", 1u, 3u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE3_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP1_BASE,
      PIANO_BOARD_BUS_SE3_I2C_GIC_SPI, "WCD939x 0x0E; FSA4480 0x42" },
    { "qupv3_se5_i2c", "charging", 1u, 5u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE5_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP1_BASE,
      PIANO_BOARD_BUS_SE5_I2C_GIC_SPI, "SC8541 master 0x6A; BQ27Z561 master 0x55" },
    { "qupv3_se6_i2c", "keyboard", 1u, 6u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE6_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP1_BASE,
      PIANO_BOARD_BUS_SE6_I2C_GIC_SPI, "Nanosic 803 0x4C" },
    { "qupv3_se7_2uart", "debug", 1u, 7u, PIANO_BOARD_BUS_PROTO_UART,
      PIANO_BOARD_BUS_SE7_2UART_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP1_BASE,
      PIANO_BOARD_BUS_SE7_2UART_GIC_SPI, "Debug UART" },

    /* QUP2 (qupv3_2 @ 0x008C0000): SE8..SE15. */
    { "qupv3_se8_i2c", "backlight", 2u, 8u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE8_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE8_I2C_GIC_SPI, "KTZ8866 #1 0x11" },
    { "qupv3_se9_i2c", "camera", 2u, 9u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE9_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE9_I2C_GIC_SPI, "Front camera sensor 0x10; EEPROM 0x51" },
    { "qupv3_se10_i2c", "ntag", 2u, 10u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE10_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE10_I2C_GIC_SPI, "FM19511 NTAG 0x57" },
    { "qupv3_se11_i2c", "power", 2u, 11u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE11_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE11_I2C_GIC_SPI, "BQ27Z561 slave 0x55" },
    { "qupv3_se13_i2c", "pogo", 2u, 13u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_SE13_I2C_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE13_I2C_GIC_SPI, "Pogo magnetic control" },
    { "qupv3_se14_4uart", "bluetooth", 2u, 14u, PIANO_BOARD_BUS_PROTO_UART,
      PIANO_BOARD_BUS_SE14_4UART_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE14_4UART_GIC_SPI, "Peach BT UART (WCN7860)" },
    { "qupv3_se15_spi", "ir", 2u, 15u, PIANO_BOARD_BUS_PROTO_SPI,
      PIANO_BOARD_BUS_SE15_SPI_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_WRAP2_BASE,
      PIANO_BOARD_BUS_SE15_SPI_GIC_SPI, "IR-SPI" },

    /* I2C hub wrapper (qupv3_i2c @ 0x009C0000): hub SE0/SE3. */
    { "qupv3_hub_i2c0", "audio", 0u, 0u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_HUB_I2C0_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_HUB_BASE,
      PIANO_BOARD_BUS_HUB_I2C0_GIC_SPI, "4x FS19xx 0x34/0x35/0x36/0x37" },
    { "qupv3_hub_i2c3", "backlight", 0u, 3u, PIANO_BOARD_BUS_PROTO_I2C,
      PIANO_BOARD_BUS_HUB_I2C3_BASE, PIANO_BOARD_BUS_QUP_SE_SIZE, PIANO_BOARD_BUS_QUP_HUB_BASE,
      PIANO_BOARD_BUS_HUB_I2C3_GIC_SPI, "KTZ8866 #0 0x11" },
};

/* ============================================================================================
 * 3. I2C Slave Device Table (15 Devices Across 9 I2C Engines)
 * ============================================================================================ */

typedef struct PianoBoardI2cDevice {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       seBase;
    UINT32       seIndex;
    UINT8        addr7;
} PianoBoardI2cDevice;

#define PIANO_BOARD_I2C_DEVICE_COUNT 15u

PIANO_BOARD_BUS_CONSTEXPR PianoBoardI2cDevice
    kPianoBoardI2cDevices[PIANO_BOARD_I2C_DEVICE_COUNT] = {
        { "wcd939x", "audio", PIANO_BOARD_BUS_SE3_I2C_BASE, 3u, PIANO_BOARD_I2C_ADDR_WCD939X },
        { "fsa4480", "usb-audio", PIANO_BOARD_BUS_SE3_I2C_BASE, 3u, PIANO_BOARD_I2C_ADDR_FSA4480 },
        { "sc8541_master", "charging", PIANO_BOARD_BUS_SE5_I2C_BASE, 5u,
          PIANO_BOARD_I2C_ADDR_SC8541 },
        { "bq27z561_master", "power", PIANO_BOARD_BUS_SE5_I2C_BASE, 5u,
          PIANO_BOARD_I2C_ADDR_BQ27Z561 },
        { "nanosic803", "keyboard", PIANO_BOARD_BUS_SE6_I2C_BASE, 6u,
          PIANO_BOARD_I2C_ADDR_NANOSIC803 },
        { "ktz8866_1", "backlight", PIANO_BOARD_BUS_SE8_I2C_BASE, 8u,
          PIANO_BOARD_I2C_ADDR_KTZ8866 },
        { "front_cam_sensor", "camera", PIANO_BOARD_BUS_SE9_I2C_BASE, 9u,
          PIANO_BOARD_I2C_ADDR_FRONT_CAM },
        { "front_cam_eeprom", "camera", PIANO_BOARD_BUS_SE9_I2C_BASE, 9u,
          PIANO_BOARD_I2C_ADDR_CAM_EEPROM },
        { "fm19511_ntag", "ntag", PIANO_BOARD_BUS_SE10_I2C_BASE, 10u,
          PIANO_BOARD_I2C_ADDR_FM19511_NTAG },
        { "bq27z561_slave", "power", PIANO_BOARD_BUS_SE11_I2C_BASE, 11u,
          PIANO_BOARD_I2C_ADDR_BQ27Z561 },
        { "fs19xx_0", "audio", PIANO_BOARD_BUS_HUB_I2C0_BASE, 0u,
          PIANO_BOARD_I2C_ADDR_FS19XX_FIRST },
        { "fs19xx_1", "audio", PIANO_BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(PIANO_BOARD_I2C_ADDR_FS19XX_FIRST + 1u) },
        { "fs19xx_2", "audio", PIANO_BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(PIANO_BOARD_I2C_ADDR_FS19XX_FIRST + 2u) },
        { "fs19xx_3", "audio", PIANO_BOARD_BUS_HUB_I2C0_BASE, 0u,
          (UINT8)(PIANO_BOARD_I2C_ADDR_FS19XX_FIRST + 3u) },
        { "ktz8866_0", "backlight", PIANO_BOARD_BUS_HUB_I2C3_BASE, 3u,
          PIANO_BOARD_I2C_ADDR_KTZ8866 },
    };

/* ============================================================================================
 * 4. SPI Devices
 * ============================================================================================ */

typedef struct PianoBoardSpiDevice {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       seBase;
    UINT32       chipSelect;
    UINT32       maxHz; /* 0 = not captured by the board truth table */
    UINT32       mode;  /* (CPOL << 1) | CPHA */
    UINT32       bitsPerWord;
    const CHAR8 *note;
} PianoBoardSpiDevice;

#define PIANO_BOARD_SPI_DEVICE_COUNT 2u

PIANO_BOARD_BUS_CONSTEXPR PianoBoardSpiDevice
    kPianoBoardSpiDevices[PIANO_BOARD_SPI_DEVICE_COUNT] = {
        { "nt36532e", "touch", PIANO_BOARD_BUS_SE2_SPI_BASE, 0u, 19200000u, 0u, 8u,
          "Novatek NT36532E, CS0, pen support" },
        { "ir_spi", "ir", PIANO_BOARD_BUS_SE15_SPI_BASE, 0u, 0u, 0u, 8u, "IR-SPI transmitter" },
    };

/* ============================================================================================
 * 5. Non-QUP Bus Windows: PCIe0 (WCN7860) & SoundWire (RX / BT)
 * ============================================================================================ */

#define PIANO_BOARD_PCIE0_PARF_BASE         0x01C00000ULL
#define PIANO_BOARD_PCIE0_PARF_SIZE         ((UINT32)0x00003000u)
#define PIANO_BOARD_PCIE0_PHY_BASE          0x01C06000ULL
#define PIANO_BOARD_PCIE0_PHY_SIZE          ((UINT32)0x00002000u)
#define PIANO_BOARD_PCIE0_DM_CORE_BASE      0x40000000ULL
#define PIANO_BOARD_PCIE0_DM_CORE_SIZE      ((UINT32)0x00000F1Du)
#define PIANO_BOARD_PCIE0_ELBI_BASE         0x40000F20ULL
#define PIANO_BOARD_PCIE0_ELBI_SIZE         ((UINT32)0x000000A8u)
#define PIANO_BOARD_PCIE0_IATU_BASE         0x40001000ULL
#define PIANO_BOARD_PCIE0_IATU_SIZE         ((UINT32)0x00001000u)
#define PIANO_BOARD_PCIE0_CONF_BASE         0x40100000ULL
#define PIANO_BOARD_PCIE0_CONF_SIZE         ((UINT32)0x00100000u)
#define PIANO_BOARD_PCIE0_SM_BASE           0x01D07000ULL
#define PIANO_BOARD_PCIE0_SM_SIZE           ((UINT32)0x00007000u)
#define PIANO_BOARD_PCIE0_MEM_BASE          0x40300000ULL
#define PIANO_BOARD_PCIE0_MEM_SIZE          ((UINT32)0x03D00000u)

#define PIANO_BOARD_SWR_RX_BASE             0x06AD0000ULL /* WCD939x RX SoundWire */
#define PIANO_BOARD_SWR_RX_SIZE             ((UINT32)0x00010000u)
#define PIANO_BOARD_SWR_RX_GIC_SPI          ((UINT32)0x09Bu) /* 155 */
#define PIANO_BOARD_SWR_BT_BASE             0x06CA0000ULL /* WCN7860 BT SoundWire */
#define PIANO_BOARD_SWR_BT_SIZE             ((UINT32)0x00010000u)
#define PIANO_BOARD_SWR_BT_GIC_SPI          ((UINT32)0x08Au) /* 138 */

typedef struct PianoBoardBusWindow {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT64       base;
    UINT64       size;
    const CHAR8 *device;
} PianoBoardBusWindow;

#define PIANO_BOARD_BUS_WINDOW_COUNT 10u

PIANO_BOARD_BUS_CONSTEXPR PianoBoardBusWindow
    kPianoBoardBusWindows[PIANO_BOARD_BUS_WINDOW_COUNT] = {
        { "pcie0_parf", "wifi", PIANO_BOARD_PCIE0_PARF_BASE, PIANO_BOARD_PCIE0_PARF_SIZE,
          "WCN7860 PCIe0 PARF" },
        { "pcie0_phy", "wifi", PIANO_BOARD_PCIE0_PHY_BASE, PIANO_BOARD_PCIE0_PHY_SIZE,
          "WCN7860 PCIe0 PHY" },
        { "pcie0_dm_core", "wifi", PIANO_BOARD_PCIE0_DM_CORE_BASE,
          PIANO_BOARD_PCIE0_DM_CORE_SIZE, "WCN7860 PCIe0 DBI/DM core" },
        { "pcie0_elbi", "wifi", PIANO_BOARD_PCIE0_ELBI_BASE, PIANO_BOARD_PCIE0_ELBI_SIZE,
          "WCN7860 PCIe0 ELBI" },
        { "pcie0_iatu", "wifi", PIANO_BOARD_PCIE0_IATU_BASE, PIANO_BOARD_PCIE0_IATU_SIZE,
          "WCN7860 PCIe0 iATU" },
        { "pcie0_conf", "wifi", PIANO_BOARD_PCIE0_CONF_BASE, PIANO_BOARD_PCIE0_CONF_SIZE,
          "WCN7860 PCIe0 config space" },
        { "pcie0_sm", "wifi", PIANO_BOARD_PCIE0_SM_BASE, PIANO_BOARD_PCIE0_SM_SIZE,
          "WCN7860 PCIe0 SM" },
        { "pcie0_mem", "wifi", PIANO_BOARD_PCIE0_MEM_BASE, PIANO_BOARD_PCIE0_MEM_SIZE,
          "WCN7860 PCIe0 64 MiB CPU->PCI memory window" },
        { "swr_rx", "audio", PIANO_BOARD_SWR_RX_BASE, PIANO_BOARD_SWR_RX_SIZE,
          "WCD939x RX SoundWire (GIC SPI 155)" },
        { "swr_bt", "audio", PIANO_BOARD_SWR_BT_BASE, PIANO_BOARD_SWR_BT_SIZE,
          "WCN7860 BT SoundWire (GIC SPI 138)" },
    };

/* ============================================================================================
 * 6. Pure Helpers
 * ============================================================================================ */

static inline BOOL pianoBoardBusRangesOverlap(UINT64 baseA, UINT64 sizeA, UINT64 baseB,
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
