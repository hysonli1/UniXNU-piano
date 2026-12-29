/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomIris35Power.cpp — Iris VPU 3.5 power sequence skeleton. */
#include "types.h"
#include "QcomIris35Power.h"

namespace {

VOID Delay(const QcomIris35Io *io, UINT32 us)
{
    if (io->udelay != 0 && us != 0u) {
        io->udelay(io->ctx, us);
    }
}

inline UINT32 Rd(const QcomIris35Power *p, UINT32 win, UINT32 off)
{
    return p->io.rd32(p->io.ctx, win, off);
}

inline VOID Wr(const QcomIris35Power *p, UINT32 win, UINT32 off, UINT32 value)
{
    p->io.wr32(p->io.ctx, win, off, value);
}

INT32 PollBit(const QcomIris35Power *p, UINT32 win, UINT32 off, UINT32 bit, BOOL wantSet,
              UINT32 timeoutUs)
{
    const UINT32 limit = (timeoutUs == 0u) ? 1u : timeoutUs;
    for (UINT32 i = 0; i < limit; ++i) {
        const BOOL set = ((Rd(p, win, off) & bit) != 0u) ? (BOOL)1 : (BOOL)0;
        if (set == wantSet) {
            return QCOM_OK;
        }
        Delay(&p->io, 1u);
    }
    return QCOM_ERR_TIMEOUT;
}

INT32 BranchOn(const QcomIris35Power *p, UINT32 win, UINT32 off, UINT32 timeoutUs)
{
    const UINT32 v = Rd(p, win, off);
    if ((v & 1u) == 0u) {
        Wr(p, win, off, v | 1u);
    }
    return PollBit(p, win, off, (UINT32)1u << 31, (BOOL)0, timeoutUs);
}

VOID BranchOff(const QcomIris35Power *p, UINT32 win, UINT32 off)
{
    Wr(p, win, off, Rd(p, win, off) & ~1u);
    Delay(&p->io, 10u);
}

/* GDSC on/off: only SW_COLLAPSE/HW_CONTROL are touched; CFG (+4) reports completion. */
INT32 GdscOn(const QcomIris35Power *p, UINT32 gdscOff, UINT32 timeoutUs)
{
    UINT32 v = Rd(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff);
    v &= ~(QCOM_GDSC_SW_COLLAPSE | QCOM_GDSC_HW_CONTROL);
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff, v);
    return PollBit(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff + QCOM_GDSC_CFG_OFF, QCOM_GDSC_CFG_UP, (BOOL)1, timeoutUs);
}

INT32 GdscOff(const QcomIris35Power *p, UINT32 gdscOff, UINT32 timeoutUs)
{
    UINT32 v = Rd(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff);
    v |= QCOM_GDSC_SW_COLLAPSE;
    v &= ~QCOM_GDSC_HW_CONTROL;
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff, v);
    return PollBit(p, QCOM_IRIS35_WIN_VIDEOCC, gdscOff + QCOM_GDSC_CFG_OFF, QCOM_GDSC_CFG_DOWN, (BOOL)1, timeoutUs);
}

INT32 Pll0On(QcomIris35Power *p, UINT32 timeoutUs)
{
    UINT32 mode = Rd(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0);
    if ((mode & QCOM_VIDEOCC_PLL_MODE_LOCK) != 0u && p->pllConfigured) {
        return QCOM_OK;
    }
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0_L, QCOM_VIDEOCC_PLL0_L_CONFIG);
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0_ALPHA, QCOM_VIDEOCC_PLL0_ALPHA_CONFIG);
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0_OPMODE, 1u); /* run */
    mode = Rd(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0);
    mode &= ~(QCOM_VIDEOCC_PLL_MODE_OUTCTRL | QCOM_VIDEOCC_PLL_MODE_PCAL_NOT_DONE);
    mode |= QCOM_VIDEOCC_PLL_MODE_OUTCTRL | QCOM_VIDEOCC_PLL_MODE_RESETN;
    Wr(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0, mode);
    const INT32 rc = PollBit(p, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0, QCOM_VIDEOCC_PLL_MODE_LOCK,
                             (BOOL)1, timeoutUs);
    if (rc == QCOM_OK) {
        p->pllConfigured = (BOOL)1;
    }
    return rc;
}

const UINT32 kCcBranches[4] = {QCOM_VIDEOCC_AHB_CLK, QCOM_VIDEOCC_XO_CLK, QCOM_VIDEOCC_SLEEP_CLK,
                               QCOM_VIDEOCC_MVS0C_CLK};

} /* namespace */

extern "C" {

INT32 qcomIris35PowerInit(QcomIris35Power *power, const QcomIris35Io *io)
{
    if (power == 0 || io == 0 || io->rd32 == 0 || io->wr32 == 0) {
        return QCOM_ERR_ARG;
    }
    UINT8 *zp = (UINT8 *)power;
    for (UINTN i = 0; i < sizeof(*power); ++i) {
        zp[i] = 0u;
    }
    power->io = *io;
    power->stage = QCOM_IRIS35_STAGE_IDLE;
    return QCOM_OK;
}

INT32 qcomIris35PowerOn(QcomIris35Power *power, UINT32 timeoutUs)
{
    if (power == 0 || power->io.rd32 == 0 || power->io.wr32 == 0) {
        return QCOM_ERR_ARG;
    }
    if (power->powered) {
        return QCOM_OK;
    }
    INT32 rc = QCOM_OK;

    power->stage = QCOM_IRIS35_STAGE_PLL;
    rc = Pll0On(power, timeoutUs);
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_CC_BRANCHES;
        for (UINT32 i = 0; i < 4u && rc == QCOM_OK; ++i) {
            rc = BranchOn(power, QCOM_IRIS35_WIN_VIDEOCC, kCcBranches[i], timeoutUs);
        }
    }
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_MVS0C_GDSC;
        rc = GdscOn(power, QCOM_VIDEOCC_MVS0C_GDSC, timeoutUs);
    }
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_MVS0C_CLK;
        rc = BranchOn(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_MVS0C_CLK, timeoutUs);
    }
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_MVS0_GDSC;
        rc = GdscOn(power, QCOM_VIDEOCC_MVS0_GDSC, timeoutUs);
    }
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_MVS0_CLK;
        rc = BranchOn(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_MVS0_CLK, timeoutUs);
    }
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_BOOT;
        Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_WRAPPER_SPARE0, 1u);       /* VPU 3.5 boot register */
        Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_QTBL_INFO, 0u);
        Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_X2RPMH, QCOM_IRIS_X2RPMH_MASK_ALL);
        Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_CTRL_INIT, 1u);
        rc = PollBit(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_CTRL_STATUS, QCOM_IRIS_CTRL_STATUS_DONE,
                     (BOOL)1, timeoutUs);
        if (rc == QCOM_OK) {
            Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_X2RPMH, 0u);
        }
    }
    if (rc != QCOM_OK) {
        (VOID)qcomIris35PowerOff(power, timeoutUs);
        return rc;
    }
    power->powered = (BOOL)1;
    power->stage = QCOM_IRIS35_STAGE_ON;
    power->steps++;
    return QCOM_OK;
}

INT32 qcomIris35PowerOff(QcomIris35Power *power, UINT32 timeoutUs)
{
    if (power == 0 || power->io.rd32 == 0 || power->io.wr32 == 0) {
        return QCOM_ERR_ARG;
    }
    INT32 rc = QCOM_OK;
    power->stage = QCOM_IRIS35_STAGE_OFF_BRANCH;
    Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_X2RPMH, QCOM_IRIS_X2RPMH_MASK_ALL);
    Wr(power, QCOM_IRIS35_WIN_IRIS, QCOM_IRIS_CTRL_INIT, 0u);

    power->stage = QCOM_IRIS35_STAGE_OFF_BRANCH;
    BranchOff(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_MVS0_CLK);
    rc = GdscOff(power, QCOM_VIDEOCC_MVS0_GDSC, timeoutUs);
    if (rc == QCOM_OK) {
        power->stage = QCOM_IRIS35_STAGE_OFF_GDSC;
        BranchOff(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_MVS0C_CLK);
        rc = GdscOff(power, QCOM_VIDEOCC_MVS0C_GDSC, timeoutUs);
    }
    if (rc == QCOM_OK) {
        for (UINT32 i = 0; i < 4u; ++i) {
            BranchOff(power, QCOM_IRIS35_WIN_VIDEOCC, kCcBranches[i]);
        }
        power->stage = QCOM_IRIS35_STAGE_OFF_PLL;
        Wr(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0_OPMODE, 0u);
        UINT32 mode = Rd(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0);
        Wr(power, QCOM_IRIS35_WIN_VIDEOCC, QCOM_VIDEOCC_PLL0,
           mode & ~(QCOM_VIDEOCC_PLL_MODE_OUTCTRL | QCOM_VIDEOCC_PLL_MODE_RESETN));
        power->pllConfigured = (BOOL)0;
        power->stage = QCOM_IRIS35_STAGE_OFF;
    }
    power->powered = (BOOL)0; /* even on timeout no codec power is live after MVS0 collapses */
    return rc;
}

} /* extern "C" */
