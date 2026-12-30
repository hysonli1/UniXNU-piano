/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsHardware.h — verified hardware/protocol facts for the L3 ADSP SSC sensor
 * hub client (Xiaomi Pad 8 Pro, SM8750, "xiaomi,piano-sensors" board nub).
 *
 * Clean-room facts (sources: upstream DT / firmware / BSD-licensed reference notes):
 *   - FastRPC reverse-file GLINK channel "fastrpcglink-apps-dsp" (the DSP opens it),
 *     protection domain 2 (SENSORS_PD), compute-cb@3.
 *   - Apps SMMU streams for compute-cb@3: 0x1003 mask 0x80 and 0x1043 mask 0x20.
 *   - QMI Service 400 (0x190) on QRTR is the SSC/QSH "sns_client" service.
 *   - FastRPC arena: <4 GiB, 8 MiB pil-tail sensors slice
 *     ADSP_DSP_MEM_SENSORS_BASE (0x9EE00000) .. + ADSP_DSP_MEM_SENSORS_SIZE.
 *   - Accelerometer: ST LSM6DSO, panel-frame axis map "a+y+x+z".
 *   - Ambient light: Sensortek STK3BCX front ALS.
 *   - The calibration/registry pack is loaded at runtime from the owner's unit
 *     (default "firmware/piano/sensors-pack.bin") and is never bundled here.
 *
 * C11/C++20, types.h widths only, zero heap/float/IOKit.
 */
#pragma once
#ifndef SENSORS_HARDWARE_H
#define SENSORS_HARDWARE_H

#include "types.h"
#include "AdspContract.h"
#include "CrossDriverContract.h"
#include "BootArgsContract.h"
#include "SmmuMap.h"
#include "smmu/QcomAppsSmmu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- ADSP SSC / FastRPC facts -------------------------------------------------------- */
#define SNS_FASTRPC_CHANNEL       ADSP_CH_FASTRPC_SNS   /* "fastrpcglink-apps-dsp" */
#define SNS_FASTRPC_PD            ADSP_FASTRPC_PD_SENSORS /* 2 */
#define SNS_QRTR_SERVICE          ADSP_QRTR_SVC_SNS     /* 0x190 = QMI service 400 */
#define SNS_CONTEXT_BANK          ((UINT32)3u)          /* compute-cb@3 */
#define SNS_STREAM_A              BOARD_SMMU_SID_FASTRPC_SNS_A
#define SNS_STREAM_A_MASK         BOARD_SMMU_MASK_FASTRPC_SNS_A
#define SNS_STREAM_B              BOARD_SMMU_SID_FASTRPC_SNS_B
#define SNS_STREAM_B_MASK         BOARD_SMMU_MASK_FASTRPC_SNS_B
#define SNS_SMMU_STREAM_COUNT     ((UINT32)2u)

#define SNS_ARENA_BASE            ADSP_DSP_MEM_SENSORS_BASE
#define SNS_ARENA_SIZE            ADSP_DSP_MEM_SENSORS_SIZE
#define SNS_ARENA_SLICE_BASE      ADSP_DSP_MEM_BASE
#define SNS_ARENA_SLICE_SIZE      ADSP_DSP_MEM_SIZE

#define SNS_FASTRPC_MESSAGE_BYTES ((UINT32)40u)
#define SNS_FASTRPC_INTENT_BYTES  ((UINT32)385u)
#define SNS_FASTRPC_INTENT_COUNT  ((UINT32)24u)

/* ---- SSC data types and verified sensor parts ---------------------------------------- */
#define SNS_TYPE_ACCEL            "accel"          /* ST LSM6DSO */
#define SNS_TYPE_GYRO             "gyro"           /* ST LSM6DSO */
#define SNS_TYPE_MAG              "mag"            /* QST QMC6308 (unused) */
#define SNS_TYPE_LIGHT            "ambient_light"  /* Sensortek STK3BCX front */
#define SNS_TYPE_LIGHT_BACK       "ambient_light_back"
#define SNS_TYPE_PROXIMITY        "proximity"
#define SNS_TYPE_REGISTRY         "registry"
#define SNS_ACCEL_PART            "ST LSM6DSO"
#define SNS_LIGHT_PART            "Sensortek STK3BCX"
/* Panel-frame axis map for the LSM6DSO, applied after the sign reversal of the raw
 * m/s^2 sample: output x = +in[y], y = +in[x], z = +in[z]. Cover-docked (SSC +x up) is
 * the normal landscape. */
#define SNS_ACCEL_AXES            "a+y+x+z"

/* ---- runtime calibration/registry pack ----------------------------------------------- */
#define SNS_PACK_PATH             "firmware/piano/sensors-pack.bin"
#define SNS_PACK_MAGIC            "SSCPACK1"
#define SNS_PACK_HEADER_BYTES     ((UINT32)32u)
#define SNS_PACK_ENTRY_BYTES      ((UINT32)24u)
#define SNS_PACK_MAX_ENTRIES      ((UINT32)8192u)
#define SNS_PACK_MAX_NAMES        ((UINT32)0x100000u)
#define SNS_PACK_MAX_PATH         ((UINT32)256u)
#define SNS_PACK_DIRECTORY        ((UINT32)1u)

/* ---- board window / ABI facts --------------------------------------------------------- */
#define SNS_BOARD_WINDOW_COUNT    ((UINT32)1u)   /* [0] APPS_SMMU */
#define SNS_APPS_SMMU_MIN_SIZE    BOARD_APPS_SMMU_SIZE /* 0x00100000 */

/* ---- stage ladder and parameter bounds ------------------------------------------------ */
#define SNS_STAGE_MAX             DRV_STAGE_ACTIVE /* 3 */
#define SNS_RATE_DEFAULT_HZ       ((UINT32)10u)
#define SNS_RATE_MIN_HZ           ((UINT32)1u)
#define SNS_RATE_MAX_HZ           ((UINT32)100u)

/* ---- runtime property/PFN names consumed or produced ---------------------------------- */
#define SNS_PROP_LUX              CROSS_PROP_SENSORS_LUX
#define SNS_PROP_LIGHT_TARGET     CROSS_PROP_SENSORS_LIGHT_TARGET
#define SNS_PROP_EDGE             CROSS_PROP_SENSORS_EDGE
#define SNS_PROP_SEQ              CROSS_PROP_SENSORS_SEQ
#define SNS_PFN_ADSP_HEALTH       CROSS_PFN_ADSP_HEALTH
#define SNS_PFN_ALS_LIGHT_TARGET  CROSS_PFN_ALS_LIGHT_TARGET
#define SNS_PFN_DISPLAY_ROTATION  CROSS_PFN_DISPLAY_ROTATION
#define SNS_PROP_KEYBOARD_ATTACHED CROSS_PROP_KEYBOARD_ATTACHED
#define SNS_PROP_KEYBOARD_HALL    CROSS_PROP_KEYBOARD_HALL

/* Public sensor property value used when no edge has been observed yet. */
#define SNS_EDGE_NONE_VALUE       ((UINT32)0xFFFFFFFFu)

#ifdef __cplusplus
}
#endif
#endif /* SENSORS_HARDWARE_H */
