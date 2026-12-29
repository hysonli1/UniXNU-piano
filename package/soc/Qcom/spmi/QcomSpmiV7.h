/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomSpmiV7.h — SM8750 SPMI PMIC Arbiter v7, dual bus, AP (EE 0).
 *
 * Firmware-verified windows (OS4.0.5.0.XPYCNXM DTB/DTBO):
 *   CORE   @ 0x0C400000 (0x3000)  shared: version @+0, APID count @+4, APID map @+0x2000
 *   CNFG0  @ 0x0C42D000 (0x4000)  bus0 ownership table (owner of APID n at +4*n, bits 2:0)
 *   CNFG1  @ 0x0C432000 (0x4000)  bus1 ownership table
 *   CHNLS  @ 0x0C500000 (0x400000) shared: one 0x1000 page per APID (write channels)
 *   OBSRVR @ 0x0C440000 (0x80000) shared: one 0x20 observer channel per APID (reads)
 *   INTR0  @ 0x0C4C0000 (0x10000), INTR1 @ 0x0C4D0000 (0x10000)
 *
 * v7 geometry versus older arbiters: APID map moves to CORE+0x2000 with up to 1024
 * APIDs; write channel stride is 0x1000 and the observer stride 0x20. The ownership test
 * is CNFG+4*apid, not the v5 0x700-based table.
 *
 * COMMAND word: opcode [31:27] (0 = extended write, 1 = extended read), register [11:4],
 * byte-count-1 [2:0]. One transaction carries 1..8 bytes; data words are little endian
 * in WDATA0/WDATA1 (write) or RDATA0/RDATA1 (read). STATUS: bit0 done, bit1 failure,
 * bit2 denied, bit3 dropped, bits 3:1 error.
 *
 * Red lines encoded here (not left to documentation):
 *   - writes are refused unless CNFG owner(apid) == EE 0 (AP), after the PPID lookup;
 *   - no command is ever issued to an APID >= count or to a zero/unmapped PPID;
 *   - bus index is validated against QCOM_SOC_SPMI_BUS_COUNT;
 *   - reads are split into <= 8-byte transactions and ReadStable never returns a value
 *     that two consecutive reads disagreed on.
 *
 * All access goes through QcomSpmiIo callbacks: rd32/wr32 take (bus, window, byte offset)
 * so one binding covers both buses of the same arbiter and host tests can fake the whole
 * arbiter. The module holds no state and no lock; the caller owns the bus lock that makes
 * "command store .. status poll .. data read" one atomic sequence.
 */
#pragma once
#ifndef QCOM_SPMI_V7_H
#define QCOM_SPMI_V7_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- core / windows -------------------------------------------------------------------- */
#define QCOM_SPMI_MAX_APIDS           1024u
#define QCOM_SPMI_CORE_BYTES          QCOM_SOC_SPMI_CORE_SIZE
#define QCOM_SPMI_APID_MAP_OFF        0x2000u
#define QCOM_SPMI_CORE_VERSION_OFF    0x0000u
#define QCOM_SPMI_CORE_COUNT_OFF      0x0004u
#define QCOM_SPMI_APID_COUNT_MASK     0x7FFu
#define QCOM_SPMI_VERSION_V7_MIN      0x70000000u
#define QCOM_SPMI_VERSION_V8_MIN      0x80000000u
#define QCOM_SPMI_PPID_MASK           0x0FFFu
#define QCOM_SPMI_PPID_SHIFT          8u

#define QCOM_SPMI_CNFG_BYTES          QCOM_SOC_SPMI_CNFG_SIZE
#define QCOM_SPMI_OBS_BYTES           QCOM_SOC_SPMI_OBSRVR_SIZE
#define QCOM_SPMI_CHNLS_BYTES         QCOM_SOC_SPMI_CHNLS_SIZE
#define QCOM_SPMI_INTR_BYTES          QCOM_SOC_SPMI_INTR_SIZE

/* ---- channel geometry ------------------------------------------------------------------ */
#define QCOM_SPMI_CHNL_STRIDE         0x00001000u
#define QCOM_SPMI_OBS_STRIDE          0x00000020u
#define QCOM_SPMI_CH_CMD              0x00u
#define QCOM_SPMI_CH_CFG              0x04u
#define QCOM_SPMI_CH_STATUS           0x08u
#define QCOM_SPMI_CH_WDATA0           0x10u
#define QCOM_SPMI_CH_WDATA1           0x14u
#define QCOM_SPMI_CH_RDATA0           0x18u
#define QCOM_SPMI_CH_RDATA1           0x1Cu
#define QCOM_SPMI_OBS_CMD             0x00u
#define QCOM_SPMI_OBS_STATUS          0x08u
#define QCOM_SPMI_OBS_RDATA0          0x18u
#define QCOM_SPMI_OBS_RDATA1          0x1Cu
#define QCOM_SPMI_CH_PAGE_BYTES       0x00001000u
/* OBSRVR page an EE=0 reader must address is the APID's 0x20 channel directly. */

#define QCOM_SPMI_OP_EXT_WRITEL       0u
#define QCOM_SPMI_OP_EXT_READL        1u
#define QCOM_SPMI_CMD_OPCODE_SHIFT    27u
#define QCOM_SPMI_CMD_ADDR_SHIFT      4u
#define QCOM_SPMI_CMD_ADDR_MASK       0x0FFu
#define QCOM_SPMI_CMD_BC_MASK         0x07u
#define QCOM_SPMI_MAX_TRANS_BYTES     8u
#define QCOM_SPMI_PERIPH_BYTES        0x100u

#define QCOM_SPMI_STATUS_DONE         0x01u
#define QCOM_SPMI_STATUS_FAILURE      0x02u
#define QCOM_SPMI_STATUS_DENIED       0x04u
#define QCOM_SPMI_STATUS_DROPPED      0x08u
#define QCOM_SPMI_STATUS_ERROR_MASK   0x0Eu
#define QCOM_SPMI_POLL_TRIES          1000u
#define QCOM_SPMI_DEFAULT_RETRIES     4u
#define QCOM_SPMI_STABLE_BYTES        64u

#define QCOM_SPMI_EE_AP                0u
#define QCOM_SPMI_OWNER_MASK           0x7u

typedef enum QcomSpmiWindow {
    QCOM_SPMI_WIN_CORE = 0,
    QCOM_SPMI_WIN_CNFG = 1,
    QCOM_SPMI_WIN_CHNLS = 2,
    QCOM_SPMI_WIN_OBSRVR = 3,
    QCOM_SPMI_WIN_INTR = 4,
    QCOM_SPMI_WIN_COUNT = 5
} QcomSpmiWindow;

typedef struct QcomSpmiIo {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    VOID   (*wr32)(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value);
    VOID   (*udelay)(VOID *ctx, UINT32 microseconds); /* optional */
} QcomSpmiIo;

typedef struct QcomSpmiArbiter {
    UINT32 version;
    UINT32 count;    /* number of mapped APIDs */
    BOOL   v7;
} QcomSpmiArbiter;

typedef struct QcomSpmiApid {
    UINT32 apid;
    UINT32 owner;    /* EE that owns the chosen APID */
    UINT32 matches;  /* number of map entries with this PPID */
    BOOL   found;
} QcomSpmiApid;

/* Validates the arbiters and bus index, reads VERSION/COUNT. */
INT32 qcomSpmiProbe(const QcomSpmiIo *io, UINT32 bus, QcomSpmiArbiter *out);

/* PPID is ((sid? << 8) | peripheral_page) as the PMIC DT describes it; an EE0-owned
 * match is preferred. QCOM_ERR_NODEV when no entry matches. */
INT32 qcomSpmiFindPpid(const QcomSpmiIo *io, UINT32 bus, UINT16 ppid, QcomSpmiApid *out);

/* Reads 1..8 bytes from `reg` of APID using the EE0 observer channel. `bus` selects the
 * ownership table only (shared CORE/CHNLS/OBSRVR are bus-independent in this layout). */
INT32 qcomSpmiRead(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                   UINT8 *dst, UINT32 len, UINT32 *outStatus);
INT32 qcomSpmiRead8(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                    UINT8 *outValue, UINT32 *outStatus);

/* Writes 1..8 bytes; refused (QCOM_ERR_PERM) unless CNFG owner(apid) == EE0. */
INT32 qcomSpmiWrite(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                    const UINT8 *src, UINT32 len, UINT32 *outStatus);
INT32 qcomSpmiWrite8(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                     UINT8 value, UINT32 *outStatus);

/* Reads `len` (1..QCOM_SPMI_STABLE_BYTES) bytes, repeating until two consecutive reads
 * agree. Transient failure/timeout/denied reads are retried, `tries` total reads (min 2).
 * Returns QCOM_ERR_IO if no two consecutive reads agreed (dst then holds the last read). */
INT32 qcomSpmiReadStable(const QcomSpmiIo *io, UINT32 bus, UINT32 apid, UINT8 reg,
                         UINT8 *dst, UINT32 len, UINT32 tries, UINT32 *outStatus);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_SPMI_V7_H */
