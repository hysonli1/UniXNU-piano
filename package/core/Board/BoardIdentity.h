/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, 12G+256G) authoritative board identity constants.
 *
 * Facts verified against the piano_images_OS4.0.5.0.XPYCNXM_17.0 firmware (Sun v2 DTB +
 * Piano DTBO, msm-id 0x26a/0x20000, board-id 0x40008/0) and the on-device 12g RAM SKU.
 *
 * Pure C11 / C++20 header: package/core/Common/types.h widths only, zero MMIO, zero IOKit.
 */
#pragma once
#ifndef BOARD_IDENTITY_H
#define BOARD_IDENTITY_H

#include "types.h"

#define BOARD_NAME                 "piano"
#define BOARD_MODEL                "Xiaomi Pad 8 Pro (piano, 12G+256G)"
#define BOARD_SOC_NAME             "SM8750"
#define BOARD_SOC_PLATFORM         "Sun v2"
#define BOARD_CPU_MODEL            "Oryon"
#define BOARD_CPU_CLUSTER_LAYOUT   "6E+2P"
#define BOARD_CPU_COUNT            ((UINT32)8u)
#define BOARD_CPU_E_COUNT          ((UINT32)6u) /* cpu0..cpu5 */
#define BOARD_CPU_P_COUNT          ((UINT32)2u) /* cpu6..cpu7 */
#define BOARD_GPU_NAME             "Adreno 830"

/* MSM / board identity cells (qcom,msm-id / qcom,board-id of the stock DTB). */
#define BOARD_MSM_ID               ((UINT32)0x26au)
#define BOARD_MSM_REV              ((UINT32)0x20000u)
#define BOARD_BOARD_ID             ((UINT32)0x40008u)
#define BOARD_BOARD_ID_REV         ((UINT32)0u)

#define BOARD_RAM_GIB              ((UINT32)12u)
#define BOARD_RAM_BYTES            (12ULL * 1024ULL * 1024ULL * 1024ULL)
#define BOARD_STORAGE_GIB          ((UINT32)256u)

#define BOARD_DISPLAY_WIDTH        ((UINT32)3200u)
#define BOARD_DISPLAY_HEIGHT       ((UINT32)2136u)

/* Dual-DSI DSC panels carried by the piano DTBO. */
#define BOARD_PANEL_PRIMARY        "p81_35_02_0b"
#define BOARD_PANEL_SECONDARY      "p81_42_02_0a"

#define BOARD_FIRMWARE_BASELINE    "OS4.0.5.0.XPYCNXM"
#define BOARD_OS_PROFILE           "macos-27.3-26C5035r"
#define BOARD_ATT_MACHINE_MODEL    "Mac17,11"
#define BOARD_ATT_CHIP_ID          "T6050"

#endif /* PIANO_BOARD_IDENTITY_H */
