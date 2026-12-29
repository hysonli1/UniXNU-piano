/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, SM8750 "sun") authoritative PAS / PIL carveout truth table.
 *
 * The OS4.0.5.0 firmware records these subsystem carveouts inside the firmware's broad
 * PIL_Reserved window (0x89E00000 + 0x19700000). Each range is handed to the
 * Peripheral Authentication Service (PAS) loader for its subsystem:
 *
 *   mpss  (PAS 4)  0x8BA00000 + 0x0F600000  modem.mdt / modem_dtb.mdt   status=no (disabled)
 *   spss  (PAS 14) 0x9B0A0000 + 0x001E0000  spss1t.mdt
 *   video (PAS 9)  0x9C300000 + 0x00800000  (firmware name not captured)
 *   cvp   (PAS 26) 0x9CB00000 + 0x00700000  EVASS / CVP (pas-id 0x1A)
 *   cdsp  (PAS 18) 0x9D200000 + 0x01900000  cdsp.mdt / cdsp_dtb.mdt
 *   soccp (PAS 51) 0x9EC00000 + 0x00180000  soccp.mbn
 *   adsp_dtb (PAS 36) 0x9ED80000 + 0x00080000  adsp_dtb.mdt (ELF32 span 0x26DBC)
 *   adsp  (PAS 1)  0xB8200000 + 0x05780000  adsp.mdt (DTBO fragment@59 override; ELF32
 *                  span 0x5780000 = 87.50 MiB, replacing pre-DTBO sun 0x9EE00000 + 0x4580000)
 *
 * PAS IDs verified against the SM8750 (sun) remoteproc driver match data in the Xiaomi
 * kernel (adsp=1, adsp_dtb=36, cdsp=18, mpss=4, soccp=51, spss=14) and the piano video loader
 * (PAS 9). `enabled` is the board-level DT status; mpss is explicitly disabled on piano.
 *
 * Pure header-only C11 / C++20 data tables: types.h widths only, zero static constructors,
 * zero MMIO, zero IOKit.
 */
#pragma once
#ifndef BOARD_PAS_MAP_H
#define BOARD_PAS_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define BOARD_PAS_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define BOARD_PAS_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define BOARD_PAS_CONSTEXPR static const __attribute__((unused))
#else
#define BOARD_PAS_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. Named PAS IDs & Carveout Constants
 * ============================================================================================ */

#define BOARD_PAS_MPSS_ID             ((UINT32)4u)
#define BOARD_PAS_MPSS_PHYS           0x8BA00000ULL
#define BOARD_PAS_MPSS_SIZE           0x0F600000ULL

#define BOARD_PAS_SPSS_ID             ((UINT32)14u)
#define BOARD_PAS_SPSS_PHYS           0x9B0A0000ULL
#define BOARD_PAS_SPSS_SIZE           0x001E0000ULL

#define BOARD_PAS_VIDEO_ID            ((UINT32)9u)
#define BOARD_PAS_VIDEO_PHYS          0x9C300000ULL
#define BOARD_PAS_VIDEO_SIZE          0x00800000ULL

#define BOARD_PAS_CVP_ID              ((UINT32)0x1Au)
#define BOARD_PAS_CVP_PHYS            0x9CB00000ULL
#define BOARD_PAS_CVP_SIZE            0x00700000ULL

#define BOARD_PAS_CDSP_ID             ((UINT32)18u)
#define BOARD_PAS_CDSP_PHYS           0x9D200000ULL
#define BOARD_PAS_CDSP_SIZE           0x01900000ULL

#define BOARD_PAS_SOCCP_ID            ((UINT32)51u)
#define BOARD_PAS_SOCCP_PHYS          0x9EC00000ULL
#define BOARD_PAS_SOCCP_SIZE          0x00180000ULL

#define BOARD_PAS_ADSP_DTB_ID         ((UINT32)36u)
#define BOARD_PAS_ADSP_DTB_PHYS       0x9ED80000ULL
#define BOARD_PAS_ADSP_DTB_SIZE       0x00080000ULL

/* Verified OS4.0.5.0 DTBO fragment@59 override (NON-HLOS adsp.mdt reloc_span = 0x5780000).
 * Pre-DTBO base sun slot was 0x9EE00000 + 0x04580000 (69.50 MiB), too small for adsp.mdt. */
#define BOARD_PAS_ADSP_ID             ((UINT32)1u)
#define BOARD_PAS_ADSP_PHYS           0xB8200000ULL
#define BOARD_PAS_ADSP_SIZE           0x05780000ULL

/* ============================================================================================
 * 2. PAS Region Table
 * ============================================================================================ */

typedef struct BoardPasRegion {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT32       pasId;
    UINT64       carveoutPhys;
    UINT64       carveoutSize;
    const CHAR8 *firmware;    /* primary image path; NULL if not captured in the board truth */
    const CHAR8 *dtbFirmware; /* DTB image path; NULL if not applicable / not captured */
    BOOL         enabled;     /* board-level DT status (mpss is disabled on piano) */
} BoardPasRegion;

#define BOARD_PAS_REGION_COUNT 8u

BOARD_PAS_CONSTEXPR BoardPasRegion
    kBoardPasRegions[BOARD_PAS_REGION_COUNT] = {
        { "mpss", "modem", BOARD_PAS_MPSS_ID, BOARD_PAS_MPSS_PHYS,
          BOARD_PAS_MPSS_SIZE, "modem.mdt", "modem_dtb.mdt", FALSE },
        { "spss", "security", BOARD_PAS_SPSS_ID, BOARD_PAS_SPSS_PHYS,
          BOARD_PAS_SPSS_SIZE, "spss1t.mdt", NULL, TRUE },
        { "video", "video", BOARD_PAS_VIDEO_ID, BOARD_PAS_VIDEO_PHYS,
          BOARD_PAS_VIDEO_SIZE, NULL, NULL, TRUE },
        { "cvp", "cvp", BOARD_PAS_CVP_ID, BOARD_PAS_CVP_PHYS,
          BOARD_PAS_CVP_SIZE, NULL, NULL, TRUE },
        { "cdsp", "sensors-compute", BOARD_PAS_CDSP_ID, BOARD_PAS_CDSP_PHYS,
          BOARD_PAS_CDSP_SIZE, "cdsp.mdt", "cdsp_dtb.mdt", TRUE },
        { "soccp", "power", BOARD_PAS_SOCCP_ID, BOARD_PAS_SOCCP_PHYS,
          BOARD_PAS_SOCCP_SIZE, "soccp.mbn", NULL, TRUE },
        { "adsp_dtb", "audio-dtb", BOARD_PAS_ADSP_DTB_ID, BOARD_PAS_ADSP_DTB_PHYS,
          BOARD_PAS_ADSP_DTB_SIZE, "adsp_dtb.mdt", NULL, TRUE },
        { "adsp", "audio", BOARD_PAS_ADSP_ID, BOARD_PAS_ADSP_PHYS,
          BOARD_PAS_ADSP_SIZE, "adsp.mdt", "adsp_dtb.mdt", TRUE },
    };

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_PAS_MAP_H */
