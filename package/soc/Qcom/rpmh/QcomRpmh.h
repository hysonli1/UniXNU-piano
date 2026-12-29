/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomRpmh.h — SM8750 RPMh: AOP command-db decoding and APPS RSC DRV-2 TCS transactions.
 *
 * Hardware (verified OS4.0.5.0.XPYCNXM DTB/DTBO, SM8750):
 *   cmd-db  @ 0x81C60000 (0x20000)   AOP resource database (RAM, read as bytes)
 *   DRV-0/1/2 @ 0x16500000 / 0x16510000 / 0x16520000, GIC SPI 3/4/5
 *   DRV-2 TCS block at +0xD00, TCS stride 0x2A0. SM8750 declares 3 Active TCS.
 *
 * Layout of a TCS word (hardware DRV_HW_VERSION major selects v2 or v3, both handled):
 *   drv hw version @ +0x00, drv hw config @ +0x0C (ntcs [17:12], ncmd [31:27])
 *   v2: wait 0x10, control 0x14, status 0x18, enable 0x1C, cmd msg 0x30, stride 20
 *   v3: wait 0x20, control 0x24, status 0x28, enable 0x2C, cmd msg 0x34, stride 24
 *   one command = {msgid, addr, data, status}; msgid 0x10108 = write | response req | len 8
 *   TCS_CONTROL: AMC enable 1<<16, trigger 1<<24
 *   DRV IRQ enable/status/clear sit at TCS-block + 0x00 / +0x04 / +0x08 (one bit per TCS).
 *
 * This module is stateless apart from the caller-owned TCS lease bitmap (QcomRpmhPool).
 * It performs no locking: sharing the DRV-2 TCS pool between clients is the caller's job,
 * and the caller passes the same pool to every sender.
 */
#pragma once
#ifndef QCOM_RPMH_H
#define QCOM_RPMH_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- command-db image geometry ---------------------------------------------------------- */
#define QCOM_RPMH_CMD_DB_MAGIC        ((UINT32)0x0C0330DBu)
#define QCOM_RPMH_CMD_DB_HEADER       144u
#define QCOM_RPMH_CMD_DB_SLAVES       8u
#define QCOM_RPMH_CMD_DB_SLAVE_BYTES  16u
#define QCOM_RPMH_CMD_DB_ENTRY_BYTES  24u
#define QCOM_RPMH_CMD_DB_NAME_BYTES   8u
#define QCOM_RPMH_CMD_DB_MAX_LEVELS   16u
#define QCOM_RPMH_CMD_DB_NAME_MAX     9u  /* 8 significant bytes + NUL */

/* ---- RSC register geometry -------------------------------------------------------------- */
#define QCOM_RPMH_RSC_HW_VERSION      0x0000u
#define QCOM_RPMH_RSC_HW_CONFIG       0x000Cu
#define QCOM_RPMH_HW_MAJOR_SHIFT      16u
#define QCOM_RPMH_HW_MAJOR_MASK       0xFFu
#define QCOM_RPMH_CONFIG_NTCS_SHIFT   12u
#define QCOM_RPMH_CONFIG_NTCS_MASK    0x3Fu
#define QCOM_RPMH_CONFIG_NCMD_SHIFT   27u
#define QCOM_RPMH_CONFIG_NCMD_MASK    0x1Fu

#define QCOM_RPMH_DRV_IRQ_ENABLE      0x00u  /* relative to TCS block base (rsc + tcsOffset) */
#define QCOM_RPMH_DRV_IRQ_STATUS      0x04u
#define QCOM_RPMH_DRV_IRQ_CLEAR       0x08u

#define QCOM_RPMH_TCS_AMC_ENABLE      ((UINT32)1u << 16)
#define QCOM_RPMH_TCS_AMC_TRIGGER     ((UINT32)1u << 24)
#define QCOM_RPMH_CMD_MSGID_LEN       ((UINT32)8u)         /* bits [3:0] */
#define QCOM_RPMH_CMD_MSGID_RESPR     ((UINT32)1u << 8)    /* request a response */
#define QCOM_RPMH_CMD_MSGID_WRITE     ((UINT32)1u << 16)   /* write */
#define QCOM_RPMH_CMD_MSGID_DEFAULT   (QCOM_RPMH_CMD_MSGID_LEN | QCOM_RPMH_CMD_MSGID_RESPR | QCOM_RPMH_CMD_MSGID_WRITE)
#define QCOM_RPMH_CMD_STATUS_DONE     ((UINT32)0x00010100u)
#define QCOM_RPMH_CMD_STATUS_INVALID  ((UINT32)0xFFFFFFFFu)
#define QCOM_RPMH_TCS_MAX_CMDS        16u

typedef struct QcomRpmhTcsLayout {
    UINT32 hwMajor;      /* 2 or 3 */
    UINT32 waitForCmpl;  /* TCS offset of CMD_WAIT_FOR_CMPL */
    UINT32 control;
    UINT32 status;
    UINT32 enable;
    UINT32 cmdMsgId;
    UINT32 cmdAddr;
    UINT32 cmdData;
    UINT32 cmdStatus;
    UINT32 msgStride;
    UINT32 maxCmds;
} QcomRpmhTcsLayout;

typedef struct QcomRpmhRscInfo {
    UINT32 hwVersion;
    UINT32 hwMajor;
    UINT32 ntcs;         /* TCS present in the DRV */
    UINT32 ncmd;         /* commands per TCS */
} QcomRpmhRscInfo;

/* One AOP command-db entry. `levels` is the ARC level table (u16 values, entry order is
 * the RPMh level index); non-ARC (VRM) resources have levelCount == 0. */
typedef struct QcomRpmhResource {
    CHAR8  name[QCOM_RPMH_CMD_DB_NAME_MAX];
    UINT32 address;
    UINT32 priority0;
    UINT32 priority1;
    UINT16 levels[QCOM_RPMH_CMD_DB_MAX_LEVELS];
    UINT32 levelCount;
    BOOL   valid;
} QcomRpmhResource;

/* One RPMh command written into a TCS. For an ARC resource `data` is the LEVEL INDEX
 * (not the level value); for a VRM resource it is the value word. */
typedef struct QcomRpmhCmd {
    UINT32 addr;
    UINT32 data;
    BOOL   waitForCompletion;
} QcomRpmhCmd;

/* Caller-owned software lease bitmap over the Active TCS slots. A hardware-busy slot or
 * a poisoned slot (one that timed out in flight) is never reused. */
typedef struct QcomRpmhPool {
    UINT32 usedMask;
    UINT32 poisonedMask;
    UINT32 tcsCount;   /* <= QCOM_RPMH_TCS_MAX_CMDS, normally QCOM_SOC_APPS_RSC_ACTIVE_TCS */
    UINT32 next;       /* round-robin hint */
} QcomRpmhPool;

typedef struct QcomRpmhResult {
    UINT32  tcs;             /* slot used, 0..tcsCount-1 */
    UINT32  hwVersion;
    UINT32  statusWord;      /* last TCS_STATUS read */
    UINT32  commandStatus[QCOM_RPMH_TCS_MAX_CMDS];
    UINT32  commands;
    BOOL    triggered;
} QcomRpmhResult;

/* ---- pure command-db decoding ----------------------------------------------------------- */

/* Finds `name` (<= 8 significant bytes) in the cmd-db image `db` (size bytes) and fills
 * `out`. Returns QCOM_OK, QCOM_ERR_ARG, QCOM_ERR_NODEV (no magic / not found) or
 * QCOM_ERR_PROTOCOL (out-of-range offsets, zero address). Never reads outside the image. */
INT32 qcomRpmhCmdDbParse(const UINT8 *db, UINTN size, const CHAR8 *name, QcomRpmhResource *out);

/* Maps an ARC vote level to the index written into the TCS data word. Vote 0 always maps
 * to index 0 ("withdraw"); otherwise the first table level >= vote. Fails when the request
 * is above the whole table (never clamps). *exact reports whether the table matched exactly. */
INT32 qcomRpmhLevelIndex(const QcomRpmhResource *res, UINT32 voteLevel,
                         UINT32 *outIndex, BOOL *outExact);

/* ---- RSC / TCS operations --------------------------------------------------------------- */

/* Reads DRV_HW_VERSION and DRV_HW_CONFIG (does not write). Validates major 2/3 and the
 * ntcs/ncmd fields. */
INT32 qcomRpmhRscProbe(const QcomRegIo *io, UINT32 rscBase, QcomRpmhRscInfo *out);

/* Selects the TCS register layout for a DRV major (2 or 3) and hardware ncmd. Returns
 * QCOM_ERR_UNSUPPORTED for any other major. */
INT32 qcomRpmhLayout(UINT32 hwMajor, UINT32 ncmd, QcomRpmhTcsLayout *out);

VOID qcomRpmhPoolInit(QcomRpmhPool *pool, UINT32 tcsCount);
INT32 qcomRpmhPoolAcquire(QcomRpmhPool *pool, UINT32 *outTcs);
VOID   qcomRpmhPoolRelease(QcomRpmhPool *pool, UINT32 tcs);
VOID   qcomRpmhPoolPoison(QcomRpmhPool *pool, UINT32 tcs);
UINT32 qcomRpmhPoolPoisonedMask(const QcomRpmhPool *pool);

/* Sends one batch through the APPS RSC DRV identified by `rscBase`:
 *   - refuses (QCOM_ERR_BUSY) without writing a single register when every pool slot is
 *     leased or hardware-busy (CONTROL/ENABLE/WAIT non-zero or IRQ status bit set);
 *   - programs each command (msgid 0x10108, address, data, status), then wait/enable masks;
 *   - writes AMC enable, then enable|trigger as two separate stores;
 *   - polls TCS_STATUS == 1 and every command status word (bits 0x10100 set, != 0xFFFFFFFF);
 *   - clears registers and releases the slot on success/non-timeout errors; on
 *     QCOM_ERR_TIMEOUT, poisons the slot permanently instead of releasing/reusing it.
 * Returns QCOM_OK, QCOM_ERR_ARG, QCOM_ERR_BUSY, QCOM_ERR_IO (register readback mismatch)
 * or QCOM_ERR_TIMEOUT. `timeoutUs`/`pollUs` bound the completion poll. */
INT32 qcomRpmhSendActive(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *layout,
                         QcomRpmhPool *pool, const QcomRpmhCmd *cmds, UINT32 count,
                         UINT32 timeoutUs, UINT32 pollUs, QcomRpmhResult *out);

/* Convenience: votes one ARC resource at `voteLevel` (withdraw for 0). */
INT32 qcomRpmhVoteArc(const QcomRegIo *io, UINT32 rscBase, const QcomRpmhTcsLayout *layout,
                      QcomRpmhPool *pool, const QcomRpmhResource *res, UINT32 voteLevel,
                      UINT32 timeoutUs, UINT32 pollUs, QcomRpmhResult *out);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_RPMH_H */
