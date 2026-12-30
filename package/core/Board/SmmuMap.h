/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, SM8750 "sun") authoritative SMMU stream truth table.
 *
 * Two independent SMMU controllers, kept strictly separate:
 *   - Apps SMMU  @ 0x15000000 + 0x100000 ("apps-smmu@15000000"): display, QUP, USB3,
 *     WCN7860 direct link, USB audio QMI, audio ION, video (vidc), PCIe0, IPA and camera.
 *   - KGSL SMMU  @ 0x03DA0000 + 0x040000 ("kgsl-smmu@3da0000"): Adreno 830 GPU user / LPAC /
 *     GMU / DMA streams.
 *
 * Stream IDs are 15-bit SIDs (0x7FFF); one row carries an SMR mask (sde_unsec mask 0x02).
 * Two rows on the same controller MUST satisfy
 *     ((a.sid ^ b.sid) & ~(a.mask | b.mask)) != 0
 * so that no two SMRs can both match one transaction.
 *
 * Values verified against the piano OS4.0.5.0 firmware / live piano DT evidence.
 *
 * Pure header-only C11 / C++20 data tables: types.h widths only, zero static constructors,
 * zero MMIO, zero IOKit.
 */
#pragma once
#ifndef BOARD_SMMU_MAP_H
#define BOARD_SMMU_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define BOARD_SMMU_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define BOARD_SMMU_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define BOARD_SMMU_CONSTEXPR static const __attribute__((unused))
#else
#define BOARD_SMMU_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. Controller Geometry
 * ============================================================================================ */

#define BOARD_APPS_SMMU_BASE          0x15000000ULL
#define BOARD_APPS_SMMU_SIZE          ((UINT32)0x00100000u)
#define BOARD_APPS_SMMU_SID_MASK       ((UINT32)0x00007FFFu) /* 15-bit SIDs */

#define BOARD_KGSL_SMMU_BASE          0x03DA0000ULL
#define BOARD_KGSL_SMMU_SIZE          ((UINT32)0x00040000u)
#define BOARD_KGSL_SMMU_SID_MASK       ((UINT32)0x00007FFFu)

/* Named Apps SMMU stream IDs and masks. */
#define BOARD_SMMU_SID_SDE_UNSEC       ((UINT16)0x0800u)
#define BOARD_SMMU_MASK_SDE_UNSEC      ((UINT16)0x0002u)
#define BOARD_SMMU_SID_SDE_SEC         ((UINT16)0x0801u)
#define BOARD_SMMU_MASK_SDE_SEC        ((UINT16)0x0000u)
#define BOARD_SMMU_SID_QUPV3_1         ((UINT16)0x00A3u)
#define BOARD_SMMU_SID_QUPV3_2         ((UINT16)0x0423u)
#define BOARD_SMMU_SID_DWC3_0          ((UINT16)0x0040u)
#define BOARD_SMMU_SID_CNSS_DIRECT     ((UINT16)0x100Fu)
#define BOARD_SMMU_SID_USB_AUDIO_QMI   ((UINT16)0x100Bu)
#define BOARD_SMMU_SID_AUDIO_ION_A     ((UINT16)0x1001u)
#define BOARD_SMMU_SID_AUDIO_ION_B     ((UINT16)0x1041u)
#define BOARD_SMMU_MASK_AUDIO_ION_A    ((UINT16)0x0080u)
#define BOARD_SMMU_MASK_AUDIO_ION_B    ((UINT16)0x0020u)
#define BOARD_SMMU_SID_FASTRPC_SNS_A   ((UINT16)0x1003u)
#define BOARD_SMMU_MASK_FASTRPC_SNS_A  ((UINT16)0x0080u)
#define BOARD_SMMU_SID_FASTRPC_SNS_B   ((UINT16)0x1043u)
#define BOARD_SMMU_MASK_FASTRPC_SNS_B  ((UINT16)0x0020u)
#define BOARD_SMMU_SID_VIDC_CB_NS      ((UINT16)0x1940u)
#define BOARD_SMMU_SID_VIDC_CB_NS_PXL  ((UINT16)0x1947u)
#define BOARD_SMMU_SID_PCIE0_BASE      ((UINT16)0x1400u)
#define BOARD_SMMU_SID_PCIE0_EP        ((UINT16)0x1401u)
#define BOARD_SMMU_SID_IPA_A           ((UINT16)0x04A0u)
#define BOARD_SMMU_SID_IPA_B           ((UINT16)0x04A1u)
#define BOARD_SMMU_SID_IPA_C           ((UINT16)0x04A2u)
#define BOARD_SMMU_SID_IPA_D           ((UINT16)0x04A4u)
#define BOARD_SMMU_SID_CAM_IFE         ((UINT16)0x1C00u)
#define BOARD_SMMU_SID_CAM_JPEG        ((UINT16)0x18A0u)
#define BOARD_SMMU_SID_CAM_CDM         ((UINT16)0x1860u)
#define BOARD_SMMU_SID_CAM_ICP_A       ((UINT16)0x1800u)
#define BOARD_SMMU_SID_CAM_ICP_B       ((UINT16)0x1820u)
#define BOARD_SMMU_SID_CAM_ICP_C       ((UINT16)0x1980u)

/* Named KGSL SMMU stream IDs (GPU SMMU, never the Apps SMMU). */
#define BOARD_SMMU_SID_KGSL_USER       ((UINT16)0x0000u)
#define BOARD_SMMU_SID_KGSL_LPAC       ((UINT16)0x0001u)
#define BOARD_SMMU_SID_KGSL_GMU        ((UINT16)0x0005u)
#define BOARD_SMMU_SID_KGSL_DMA        ((UINT16)0x0007u)

/* ============================================================================================
 * 2. Stream Table
 * ============================================================================================ */

typedef struct BoardSmmuStream {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT16       sid;
    UINT16       mask; /* SMR mask (don't-care bits); 0 for all but sde_unsec */
} BoardSmmuStream;

/* Returns TRUE iff the two (sid, mask) pairs share at least one matching 15-bit SID. */
static inline BOOL boardSmmuStreamsOverlap(UINT16 sidA, UINT16 maskA, UINT16 sidB,
                                                UINT16 maskB)
{
    const UINT32 diff = (UINT32)(sidA ^ sidB);
    const UINT32 care = ~((UINT32)(maskA | maskB)) & BOARD_APPS_SMMU_SID_MASK;
    return ((diff & care) == 0u) ? TRUE : FALSE;
}

/* ---- Apps SMMU (0x15000000): 25 streams ---- */
#define BOARD_APPS_SMMU_STREAM_COUNT 25u

BOARD_SMMU_CONSTEXPR BoardSmmuStream
    kBoardAppsSmmuStreams[BOARD_APPS_SMMU_STREAM_COUNT] = {
        { "sde_unsec", "display", BOARD_SMMU_SID_SDE_UNSEC,
          BOARD_SMMU_MASK_SDE_UNSEC },
        { "sde_sec", "display-sec", BOARD_SMMU_SID_SDE_SEC,
          BOARD_SMMU_MASK_SDE_SEC },
        { "qupv3_1", "qup", BOARD_SMMU_SID_QUPV3_1, 0u },
        { "qupv3_2", "qup", BOARD_SMMU_SID_QUPV3_2, 0u },
        { "dwc3_0", "usb", BOARD_SMMU_SID_DWC3_0, 0u },
        { "cnss_direct_link", "wifi", BOARD_SMMU_SID_CNSS_DIRECT, 0u },
        { "usb_audio_qmi", "usb-audio", BOARD_SMMU_SID_USB_AUDIO_QMI, 0u },
        { "audio_ion_a", "audio", BOARD_SMMU_SID_AUDIO_ION_A, 0u },
        { "audio_ion_b", "audio", BOARD_SMMU_SID_AUDIO_ION_B, 0u },
        { "vidc_cb_ns", "video", BOARD_SMMU_SID_VIDC_CB_NS, 0u },
        { "vidc_cb_ns_pxl", "video", BOARD_SMMU_SID_VIDC_CB_NS_PXL, 0u },
        { "pcie0_base", "wifi", BOARD_SMMU_SID_PCIE0_BASE, 0u },
        { "ipa_a", "ipa", BOARD_SMMU_SID_IPA_A, 0u },
        { "ipa_b", "ipa", BOARD_SMMU_SID_IPA_B, 0u },
        { "ipa_c", "ipa", BOARD_SMMU_SID_IPA_C, 0u },
        { "ipa_d", "ipa", BOARD_SMMU_SID_IPA_D, 0u },
        { "cam_ife", "camera", BOARD_SMMU_SID_CAM_IFE, 0u },
        { "cam_jpeg", "camera", BOARD_SMMU_SID_CAM_JPEG, 0u },
        { "cam_cdm", "camera", BOARD_SMMU_SID_CAM_CDM, 0u },
        { "cam_icp_a", "camera", BOARD_SMMU_SID_CAM_ICP_A, 0u },
        { "cam_icp_b", "camera", BOARD_SMMU_SID_CAM_ICP_B, 0u },
        { "cam_icp_c", "camera", BOARD_SMMU_SID_CAM_ICP_C, 0u },
        { "pcie0_ep", "wifi", BOARD_SMMU_SID_PCIE0_EP, 0u },
        { "fastrpc_sns_a", "sensors", BOARD_SMMU_SID_FASTRPC_SNS_A,
          BOARD_SMMU_MASK_FASTRPC_SNS_A },
        { "fastrpc_sns_b", "sensors", BOARD_SMMU_SID_FASTRPC_SNS_B,
          BOARD_SMMU_MASK_FASTRPC_SNS_B },
    };

/* ---- KGSL SMMU (0x03DA0000): 4 GPU streams ---- */
#define BOARD_KGSL_SMMU_STREAM_COUNT 4u

BOARD_SMMU_CONSTEXPR BoardSmmuStream
    kBoardKgslSmmuStreams[BOARD_KGSL_SMMU_STREAM_COUNT] = {
        { "kgsl_user", "gpu", BOARD_SMMU_SID_KGSL_USER, 0u },
        { "kgsl_lpac", "gpu", BOARD_SMMU_SID_KGSL_LPAC, 0u },
        { "kgsl_gmu", "gpu-gmu", BOARD_SMMU_SID_KGSL_GMU, 0u },
        { "kgsl_dma", "gpu-dma", BOARD_SMMU_SID_KGSL_DMA, 0u },
    };

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_SMMU_MAP_H */
