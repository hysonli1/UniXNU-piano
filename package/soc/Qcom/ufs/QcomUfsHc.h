/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomUfsHc.h — SM8750 UFSHCI 4.0 host-controller register layer (and QMP UFS PHY anchors).
 *
 * Firmware-verified: UFS_HC @ 0x01D84000 (0x3000), UFS_PHY @ 0x01D80000 (0x4000).
 * UFSHCI register map (word offsets; verified on the SM8750 UFS bring-up):
 *   CAP 0x00, VER 0x08, AHIT 0x18, IS 0x20, IE 0x24, HCS 0x30, HCE 0x34,
 *   UECPA..UECDME 0x38..0x48, UTRLBA 0x50, UTRLBAU 0x54, UTRLDBR 0x58, UTRLCLR 0x5C,
 *   UTMRLBA 0x60, UTMRLBAU 0x64, UTMRLDBR 0x68, UTMRLCLR 0x6C,
 *   UICCMD 0x90, UCMDARG1 0x94, UCMDARG2 0x98, UCMDARG3 0x9C.
 * IS: UTRCS bit0, UCDCS bit1, UCCS bit10, UECS bit11, UCES bit12, fatal mask 0x00071880.
 * HCS: UTRDY bit0, UTMRDY bit1, UCRDY bit3, ready mask 0x0000000F. HCE.ENABLE bit0.
 * CAP.NUTRS [4:0] = entries - 1. UIC opcodes: DME_GET 1, DME_SET 2, DME_PEER_GET 3,
 * DME_PEER_SET 4.
 *
 * The QMP UFS PHY (QMP v4-class "Sun" PHY) is programmed by its vendor SERDES tables, which
 * are TBD-LIGHTUP; this module exposes the PHY window base and the UIC handshake that the
 * tables feed. Non-coherent DMA maintenance belongs to the caller's cache callbacks.
 */
#pragma once
#ifndef QCOM_UFS_HC_H
#define QCOM_UFS_HC_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_UFS_REG_CAP              0x0000u
#define QCOM_UFS_REG_VER              0x0008u
#define QCOM_UFS_REG_AHIT             0x0018u
#define QCOM_UFS_REG_IS               0x0020u
#define QCOM_UFS_REG_IE               0x0024u
#define QCOM_UFS_REG_HCS              0x0030u
#define QCOM_UFS_REG_HCE              0x0034u
#define QCOM_UFS_REG_UECPA            0x0038u
#define QCOM_UFS_REG_UECDA            0x003Cu
#define QCOM_UFS_REG_UECN             0x0040u
#define QCOM_UFS_REG_UECT             0x0044u
#define QCOM_UFS_REG_UECDME           0x0048u
#define QCOM_UFS_REG_UTRLBA           0x0050u
#define QCOM_UFS_REG_UTRLBAU          0x0054u
#define QCOM_UFS_REG_UTRLDBR          0x0058u
#define QCOM_UFS_REG_UTRLCLR          0x005Cu
#define QCOM_UFS_REG_UTMRLBA          0x0060u
#define QCOM_UFS_REG_UTMRLBAU         0x0064u
#define QCOM_UFS_REG_UTMRLDBR         0x0068u
#define QCOM_UFS_REG_UTMRLCLR         0x006Cu
#define QCOM_UFS_REG_UICCMD           0x0090u
#define QCOM_UFS_REG_UCMDARG1         0x0094u
#define QCOM_UFS_REG_UCMDARG2         0x0098u
#define QCOM_UFS_REG_UCMDARG3         0x009Cu

#define QCOM_UFS_CAP_NUTRS_MASK       0x0000001Fu
#define QCOM_UFS_CAP_64AS             ((UINT32)1u << 24)
#define QCOM_UFS_VER_MAJOR_SHIFT      8u
#define QCOM_UFS_VER_MINOR_MASK       0xFFu

#define QCOM_UFS_IS_UTRCS             ((UINT32)1u << 0)
#define QCOM_UFS_IS_UCDCS             ((UINT32)1u << 1)
#define QCOM_UFS_IS_UCCS              ((UINT32)1u << 10)
#define QCOM_UFS_IS_UECS              ((UINT32)1u << 11)
#define QCOM_UFS_IS_UCES              ((UINT32)1u << 12)
#define QCOM_UFS_IS_FATAL_MASK        0x00071880u

#define QCOM_UFS_HCS_UTRDY            ((UINT32)1u << 0)
#define QCOM_UFS_HCS_UTMRDY           ((UINT32)1u << 1)
#define QCOM_UFS_HCS_UCRDY            ((UINT32)1u << 3)
#define QCOM_UFS_HCS_READY_MASK       0x0000000Fu
#define QCOM_UFS_HCE_ENABLE           ((UINT32)1u << 0)

#define QCOM_UFS_UIC_DME_GET          1u
#define QCOM_UFS_UIC_DME_SET          2u
#define QCOM_UFS_UIC_DME_PEER_GET     3u
#define QCOM_UFS_UIC_DME_PEER_SET     4u
#define QCOM_UFS_UIC_DME_LINK_STARTUP 0x16u
#define QCOM_UFS_UIC_DME_HIBERN8_ENTER 0x17u
#define QCOM_UFS_UIC_DME_HIBERN8_EXIT 0x15u
#define QCOM_UFS_UIC_DME_POWER_CHANGE 0x18u

#define QCOM_UFS_TIMEOUT_UIC_US       100000u

typedef struct QcomUfsInfo {
    UINT32 cap;
    UINT32 ver;
    UINT32 major;
    UINT32 minor;
    UINT32 nutrs;       /* transfer slots (NUTRS + 1) */
    UINT32 hcs;
    UINT32 hce;
    UINT32 uec[5];
} QcomUfsInfo;

/* Reads CAP/VER/HCS/HCE and decodes. No writes. */
INT32 qcomUfsProbe(const QcomRegIo *io, QcomUfsInfo *out);

/* Enables the controller (HCE = 1) and waits for HCS ready (UTRDY|UTMRDY|UCRDY). */
INT32 qcomUfsEnable(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs);
/* Clears IE, writes HCE = 0 and waits for it to read back clear. */
INT32 qcomUfsDisable(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs);

/* Programs the UTP transfer-list base (low/high) and the task-management list base. */
INT32 qcomUfsSetListBase(const QcomRegIo *io, UINT64 utrBasePa, UINT64 utmrBasePa);
/* Rings/clears UTP transfer doorbell bits (slot mask). */
INT32 qcomUfsRingDoorbell(const QcomRegIo *io, UINT32 slotMask);
INT32 qcomUfsAckInterrupts(const QcomRegIo *io, UINT32 bits);

/* UIC handshake: waits HCS.UCRDY, clears IS.UCCS, writes ARG1/2/3 + UICCMD, polls IS.UCCS,
 * checks UCMDARG2[7:0] (UIC error). `arg3Out` receives UCMDARG3 on success.
 * `selector` is the 16-bit GenSelectorIndex combined into ARG1 by the caller as
 * (selector << 16) | attribute; pass 0 for the plain DME attribute word. */
INT32 qcomUfsUicCommand(const QcomRegIo *io, UINT32 opcode, UINT32 attribute, UINT32 selector,
                        UINT32 arg3, UINT32 timeoutUs, UINT32 pollUs, UINT32 *arg3Out);
INT32 qcomUfsDmeGet(const QcomRegIo *io, UINT32 attribute, UINT32 selector,
                    UINT32 timeoutUs, UINT32 pollUs, UINT32 *outValue);
INT32 qcomUfsDmeSet(const QcomRegIo *io, UINT32 attribute, UINT32 selector, UINT32 value,
                    UINT32 timeoutUs, UINT32 pollUs);
/* Link startup (DME_LINK_STARTUP) and Hibern8 exit helpers. */
INT32 qcomUfsLinkStartup(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs);
INT32 qcomUfsHibern8Exit(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_UFS_HC_H */
