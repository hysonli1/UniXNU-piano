/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomIris35Power.h — Iris VPU 3.5 power up/down sequence skeleton (SM8750).
 *
 * Power-on order (each step idempotent, failure rolls back everything powered so far):
 *   PLL0 -> VIDEOCC AHB/XO/SLEEP branches -> controller GDSC MVS0C -> MVS0C clock ->
 *   codec GDSC MVS0 -> MVS0 clock -> IRIS wrapper boot (SPARE0=1, QTBL_INFO=0, X2RPMH mask,
 *   CTRL_INIT=1, poll CTRL_STATUS.DONE) -> unmask X2RPMH.
 * Power-off is the strict reverse: mask X2RPMH, CTRL_INIT=0, MVS0 clock off, MVS0 GDSC
 * collapse (poll CFG POWER_DOWN_COMPLETE), MVS0C clock off, MVS0C GDSC collapse (poll),
 * then AHB/XO/SLEEP branches and PLL0.
 *
 * Board data (carveouts, firmware files, SMMU) stays outside this file. All register
 * accesses go through the windowed QcomIris35Io callbacks.
 */
#pragma once
#ifndef QCOM_IRIS35_POWER_H
#define QCOM_IRIS35_POWER_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "QcomIris35Regs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QcomIris35Window {
    QCOM_IRIS35_WIN_IRIS = 0,
    QCOM_IRIS35_WIN_VIDEOCC = 1,
    QCOM_IRIS35_WIN_GCC = 2,
    QCOM_IRIS35_WIN_COUNT = 3
} QcomIris35Window;

typedef struct QcomIris35Io {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 window, UINT32 offset);
    VOID   (*wr32)(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    VOID   (*udelay)(VOID *ctx, UINT32 microseconds); /* optional */
} QcomIris35Io;

typedef enum QcomIris35Stage {
    QCOM_IRIS35_STAGE_IDLE = 0,
    QCOM_IRIS35_STAGE_PLL,
    QCOM_IRIS35_STAGE_CC_BRANCHES,
    QCOM_IRIS35_STAGE_MVS0C_GDSC,
    QCOM_IRIS35_STAGE_MVS0C_CLK,
    QCOM_IRIS35_STAGE_MVS0_GDSC,
    QCOM_IRIS35_STAGE_MVS0_CLK,
    QCOM_IRIS35_STAGE_BOOT,
    QCOM_IRIS35_STAGE_ON,
    QCOM_IRIS35_STAGE_OFF_BRANCH,
    QCOM_IRIS35_STAGE_OFF_GDSC,
    QCOM_IRIS35_STAGE_OFF_PLL,
    QCOM_IRIS35_STAGE_OFF
} QcomIris35Stage;

typedef struct QcomIris35Power {
    QcomIris35Io io;
    UINT32 stage;        /* last stage attempted (QcomIris35Stage) */
    BOOL   powered;
    BOOL   pllConfigured;
    UINT32 steps;
} QcomIris35Power;

INT32 qcomIris35PowerInit(QcomIris35Power *power, const QcomIris35Io *io);
INT32 qcomIris35PowerOn(QcomIris35Power *power, UINT32 timeoutUs);
INT32 qcomIris35PowerOff(QcomIris35Power *power, UINT32 timeoutUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_IRIS35_POWER_H */
