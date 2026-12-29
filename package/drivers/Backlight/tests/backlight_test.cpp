/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* backlight_test.cpp — host tests for the L3 Backlight module (dual KTZ8866).
 *
 * A register model of the two KTZ8866 ICs backs the injected BacklightBusOps. The model
 * hard-traps (abort) on ANY write outside {0x04, 0x05, 0x08}, on BL_EN bit 7, on BL_EN
 * bits 5:0 changing, and on a 0x05 (MSB) write not immediately preceded on the same IC
 * by a 0x04 (LSB) write. The C ABI stage ladder, survey reads, write ordering, floor,
 * full-range 11-bit reachability and the write fault latch are then checked.
 */
#include "types.h"
#include "BacklightDriver.h"
#include "Ktz8866.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Chip {
    UINT8 reg[0x16];
    BOOL  present;
    BOOL  failReads;
    BOOL  failWrites;
    UINT8 initialSinks;
};

struct ReadEvent {
    UINT32 ic;
    UINT8  reg;
};

struct WriteEvent {
    UINT32 ic;
    UINT8  reg;
    UINT8  val;
};

struct Mock {
    Chip       chip[2];
    INT32      panelLevel;
    UINT32     reads;
    UINT32     writes;
    UINT32     gpioReads;
    UINT32     doneCalls;
    UINT8      lastWriteReg[2];
    ReadEvent  readLog[256];
    WriteEvent writeLog[256];
};

static Mock gMock;
static int gChecks;
static int gFailures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(cond)) {                                                        \
            ++gFailures;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                     \
    } while (0)

static void trap(const char *why)
{
    printf("TRAP: %s\n", why);
    fflush(stdout);
    abort();
}

static void mockInit(UINT8 cfg1, UINT8 primaryEn, UINT8 secondaryEn, UINT16 code)
{
    memset(&gMock, 0, sizeof gMock);
    for (int i = 0; i < 2; ++i) {
        Chip &c = gMock.chip[i];
        memset(c.reg, 0, sizeof c.reg);
        c.reg[0x01] = 0x21u;                 /* KTZ8866 device ID */
        c.reg[0x02] = cfg1;                  /* BL_CFG1 (bit 3: 1 linear, 0 exponential) */
        c.reg[0x03] = 0x00u;                 /* BL_CFG2 */
        c.reg[0x04] = (UINT8)(code & 7u);    /* BL_BRT_LSB */
        c.reg[0x05] = (UINT8)(code >> 3);    /* BL_BRT_MSB */
        c.reg[0x08] = (i == 0) ? primaryEn : secondaryEn;
        c.reg[0x09] = 0x8Fu;                 /* LCD bias: read-only, never written */
        c.reg[0x0A] = 0x00u;
        c.reg[0x0B] = 0x00u;
        c.reg[0x0C] = 0x00u;
        c.reg[0x0D] = 0x00u;
        c.reg[0x0E] = 0x00u;
        c.reg[0x0F] = 0x01u;                 /* latched fault flag; reading clears it */
        c.reg[0x10] = 0x00u;
        c.reg[0x11] = 0x03u;
        c.reg[0x12] = 0x00u;
        c.reg[0x13] = 0x00u;
        c.reg[0x14] = 0x33u;
        c.reg[0x15] = 0xD9u;
        c.present = TRUE;
        c.failReads = FALSE;
        c.failWrites = FALSE;
        c.initialSinks = (UINT8)(c.reg[0x08] & 0x3Fu);
        gMock.lastWriteReg[i] = 0u;
    }
    gMock.panelLevel = 1; /* BOE strap */
}

static BOOL mockRead(VOID *ctx, UINT32 ic, UINT8 reg, UINT8 *outVal)
{
    Mock *m = (Mock *)ctx;
    Chip *c;
    UINT8 value;

    if (ic >= 2u || outVal == 0) {
        return FALSE;
    }
    if (m->reads < 256u) {
        m->readLog[m->reads].ic = ic;
        m->readLog[m->reads].reg = reg;
    }
    ++m->reads;
    c = &m->chip[ic];
    if (c->present == FALSE || c->failReads != FALSE || reg >= 0x16u) {
        return FALSE;
    }
    value = c->reg[reg];
    if (reg == 0x0Fu) {
        c->reg[0x0Fu] = 0u; /* reading FLAG clears the latched faults */
    }
    *outVal = value;
    return TRUE;
}

static BOOL mockWrite(VOID *ctx, UINT32 ic, UINT8 reg, UINT8 val)
{
    Mock *m = (Mock *)ctx;
    Chip *c;

    if (ic >= 2u) {
        return FALSE;
    }
    if (m->writes < 256u) {
        m->writeLog[m->writes].ic = ic;
        m->writeLog[m->writes].reg = reg;
        m->writeLog[m->writes].val = val;
    }
    ++m->writes;

    /* ---- hard safety traps: the driver must never get here with an illegal write ---- */
    if (!(reg == 0x04u || reg == 0x05u || reg == 0x08u)) {
        trap("write outside {0x04, 0x05, 0x08} (LCD bias/config/FLAG must never be written)");
    }
    if (reg == 0x08u) {
        if ((val & 0x80u) != 0u) {
            trap("BL_EN bit 7 (SOFTWARE_RESET) set");
        }
        if ((val & 0x3Fu) != m->chip[ic].initialSinks) {
            trap("BL_EN bits 5:0 changed relative to this IC's surveyed value");
        }
    }
    if (reg == 0x05u && m->lastWriteReg[ic] != 0x04u) {
        trap("BL_BRT_MSB (0x05) not immediately preceded on the same IC by BL_BRT_LSB (0x04)");
    }
    m->lastWriteReg[ic] = reg;

    c = &m->chip[ic];
    if (c->present == FALSE || c->failWrites != FALSE) {
        return FALSE; /* NAK / failed write: the model state is not changed */
    }
    c->reg[reg] = val;
    return TRUE;
}

static VOID mockDone(VOID *ctx)
{
    ((Mock *)ctx)->doneCalls++;
}

static INT32 mockGpio(VOID *ctx)
{
    ((Mock *)ctx)->gpioReads++;
    return ((Mock *)ctx)->panelLevel;
}

static BacklightBusOps gOps = { &gMock, mockRead, mockWrite, mockDone, mockGpio };

static BOOL boot(const char *args, BOOL expectInit)
{
    BOOL rc;
    CHECK(pianoBootArgsStoreInit(args, "") == TRUE);
    piano_backlight_reset();
    piano_backlight_bind_ops(&gOps);
    rc = piano_backlight_init();
    CHECK(rc == expectInit);
    return rc;
}

static BOOL isWrite(UINT32 idx, UINT32 ic, UINT8 reg, UINT8 val)
{
    if (idx >= 256u) {
        return FALSE;
    }
    return (gMock.writeLog[idx].ic == ic && gMock.writeLog[idx].reg == reg &&
            gMock.writeLog[idx].val == val) ? TRUE : FALSE;
}

/* ---------------------------------------------------------------------------------------- */

static void testHelpers(void)
{
    using namespace pianobacklight;

    /* Board wiring comes straight from Board/PianoBusMap.h + PianoPinMap.h. */
    CHECK(kAddress == 0x11u);
    CHECK(kAddress == PIANO_BOARD_I2C_ADDR_KTZ8866);
    CHECK(kPrimaryBusBase == 0x0098C000ULL);
    CHECK(kPrimaryBusBase == PIANO_BOARD_BUS_HUB_I2C3_BASE);
    CHECK(kSecondaryBusBase == 0x00880000ULL);
    CHECK(kSecondaryBusBase == PIANO_BOARD_BUS_SE8_I2C_BASE);
    CHECK(kHwenGpio == 2u);
    CHECK(kHwenGpio == PIANO_BOARD_PIN_BL_HWEN_GPIO);
    CHECK(kPanelIdGpio == 100u);
    CHECK(kPanelIdGpio == PIANO_BOARD_PIN_LCD_ID_GPIO);
    CHECK(kSurveyCount == 18u);
    CHECK(kFullScale == 2047u);
    CHECK(kDefaultFloor == 32u);
    CHECK(kErrorLimit == 8u);

    CHECK(idIsKtz8866(0x21u) == TRUE);
    CHECK(idIsKtz8866(0x20u) == TRUE);
    CHECK(idIsKtz8866(0x27u) == TRUE);
    CHECK(idIsKtz8866(0x28u) == FALSE);
    CHECK(idIsKtz8866(0x00u) == FALSE);
    CHECK(idIsKtz8866(0x40u) == FALSE);
    CHECK(idIsKtz8866(0xFFu) == FALSE);

    /* Whitelist: exactly 0x04, 0x05 and 0x08 out of the whole 0x00..0x1F space. */
    {
        UINT32 allowed = 0u;
        for (UINT32 r = 0u; r < 0x20u; ++r) {
            const BOOL w = isWritableRegister((UINT8)r);
            if (r == 0x04u || r == 0x05u || r == 0x08u) {
                CHECK(w == TRUE);
                ++allowed;
            } else {
                CHECK(w == FALSE);
            }
        }
        CHECK(allowed == 3u);
    }

    /* BL_EN: bit 7 always 0, bits 5:0 preserved verbatim, only bit 6 follows `on`. */
    for (UINT32 sinks = 0u; sinks <= 0x3Fu; ++sinks) {
        const UINT8 found = (UINT8)(0x80u | 0x40u | sinks);
        const UINT8 on = enableValue(found, TRUE);
        const UINT8 off = enableValue(found, FALSE);
        CHECK((on & 0x80u) == 0u);
        CHECK((off & 0x80u) == 0u);
        CHECK((on & 0x3Fu) == sinks);
        CHECK((off & 0x3Fu) == sinks);
        CHECK((on & 0x40u) == 0x40u);
        CHECK((off & 0x40u) == 0u);
    }

    /* 11-bit code packing and percent round trip. */
    CHECK(codeOf(0x07u, 0xFFu) == 2047u);
    CHECK(codeOf(0x00u, 0x00u) == 0u);
    CHECK(codeOf(0x03u, 0x01u) == 11u);
    CHECK(percentOf(0u) == 0u);
    CHECK(percentOf(2047u) == 100u);
    CHECK(percentOf(1024u) == 50u);
}

static void testInert(void)
{
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=0", "") == TRUE);
    piano_backlight_reset();
    piano_backlight_bind_ops(&gOps);
    CHECK(piano_backlight_init() == TRUE);
    CHECK(gMock.reads == 0u);
    CHECK(gMock.writes == 0u);
    CHECK(gMock.gpioReads == 0u);
    CHECK(gMock.doneCalls == 0u);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(2047u) == FALSE);
    CHECK(piano_backlight_set_power(TRUE) == FALSE);
    CHECK(piano_backlight_set_power(FALSE) == FALSE);
    CHECK(gMock.reads == 0u && gMock.writes == 0u && gMock.gpioReads == 0u);
    CHECK(piano_backlight_get_code() == 0u);
    CHECK(piano_backlight_is_lit() == FALSE);
    CHECK(piano_backlight_panel_variant() == PIANO_PANEL_UNKNOWN);

    /* No bootargs at all: the default stage is INERT as well. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    pianoBootArgsStoreReset();
    piano_backlight_reset();
    piano_backlight_bind_ops(&gOps);
    CHECK(piano_backlight_init() == TRUE);
    CHECK(gMock.reads == 0u && gMock.writes == 0u && gMock.gpioReads == 0u);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);

    /* reset() itself touches no bus and clears the cached state. */
    CHECK(piano_backlight_get_code() == 0u);
    piano_backlight_reset();
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(gMock.reads == 0u && gMock.writes == 0u && gMock.gpioReads == 0u);
}

static void testSurvey(void)
{
    /* flags=0: FLAG (0x0F) is NOT read, so the latched faults stay set. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    boot("piano-backlight=1", TRUE);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(gMock.reads == 36u); /* 18 safe registers per IC */
    CHECK(gMock.writes == 0u);
    CHECK(gMock.gpioReads == 1u);
    CHECK(gMock.doneCalls == 1u);
    CHECK(gMock.chip[0].reg[0x0Fu] == 0x01u);
    CHECK(gMock.chip[1].reg[0x0Fu] == 0x01u);
    {
        BOOL sawFlag = FALSE;
        for (UINT32 i = 0u; i < 256u && i < gMock.reads; ++i) {
            if (gMock.readLog[i].reg == 0x0Fu) {
                sawFlag = TRUE;
            }
        }
        CHECK(sawFlag == FALSE);
    }
    CHECK(piano_backlight_get_code() == 400u);
    CHECK(piano_backlight_is_lit() == TRUE);
    CHECK(piano_backlight_panel_variant() == PIANO_PANEL_BOE_NT36532E);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(100u) == FALSE);
    CHECK(piano_backlight_set_power(FALSE) == FALSE);
    CHECK(gMock.writes == 0u);

    /* flags=1: FLAG is read on both ICs and the latched faults clear. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    boot("piano-backlight=1 piano-backlight-flags=1", TRUE);
    CHECK(gMock.reads == 38u);
    CHECK(gMock.writes == 0u);
    CHECK(gMock.chip[0].reg[0x0Fu] == 0u);
    CHECK(gMock.chip[1].reg[0x0Fu] == 0u);
    {
        UINT32 flagReads = 0u;
        for (UINT32 i = 0u; i < 256u && i < gMock.reads; ++i) {
            if (gMock.readLog[i].reg == 0x0Fu) {
                ++flagReads;
            }
        }
        CHECK(flagReads == 2u);
    }

    /* Panel variant from the read-only GPIO100 strap: 1 BOE, 0 CSOT, <0 unknown. */
    {
        const INT32 levels[4] = { 1, 0, -1, -7 };
        const PianoPanelVariant expected[4] = {
            PIANO_PANEL_BOE_NT36532E, PIANO_PANEL_CSOT,
            PIANO_PANEL_UNKNOWN, PIANO_PANEL_UNKNOWN,
        };
        for (UINT32 i = 0u; i < 4u; ++i) {
            mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
            gMock.panelLevel = levels[i];
            boot("piano-backlight=1", TRUE);
            CHECK(gMock.gpioReads == 1u);
            CHECK(piano_backlight_panel_variant() == expected[i]);
        }
    }

    /* Missing readGpio100 callback: unknown panel, still a read-only survey. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    {
        BacklightBusOps noGpio = gOps;
        noGpio.readGpio100 = 0;
        CHECK(pianoBootArgsStoreInit("piano-backlight=1", "") == TRUE);
        piano_backlight_reset();
        piano_backlight_bind_ops(&noGpio);
        CHECK(piano_backlight_init() == TRUE);
        CHECK(gMock.gpioReads == 0u);
        CHECK(piano_backlight_panel_variant() == PIANO_PANEL_UNKNOWN);
        CHECK(gMock.writes == 0u);
    }
}

static void testInitStage(void)
{
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    boot("piano-backlight=2", TRUE);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(gMock.reads == 36u);
    CHECK(gMock.writes == 0u);
    CHECK(gMock.gpioReads == 1u);
    CHECK(piano_backlight_get_code() == 400u);
    CHECK(piano_backlight_is_lit() == TRUE);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(2047u) == FALSE);
    CHECK(piano_backlight_set_power(FALSE) == FALSE);
    CHECK(gMock.writes == 0u);

    /* Found off: the code is cached, lit state is FALSE, still zero writes. */
    mockInit(0x08u, 0x3Fu, 0x1Fu, 123u);
    boot("piano-backlight=2", TRUE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_get_code() == 123u);
    CHECK(piano_backlight_is_lit() == FALSE);

    /* piano-backlight-boot=50 is NOT applied in stage 2 (no brightness write during init). */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    boot("piano-backlight=2 piano-backlight-boot=50", TRUE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_get_code() == 400u);
    CHECK(piano_backlight_is_lit() == TRUE);
}

static void testSingleIcFailure(void)
{
    /* Secondary NAKs the survey. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[1].present = FALSE;
    CHECK(boot("piano-backlight=3", FALSE) == FALSE);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(2047u) == FALSE);
    CHECK(piano_backlight_set_power(TRUE) == FALSE);
    CHECK(piano_backlight_set_power(FALSE) == FALSE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_get_code() == 400u); /* primary's surveyed code */
    CHECK(piano_backlight_is_lit() == FALSE);

    /* Secondary answers but with a bad device ID; boot=50 must not write either. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[1].reg[0x01] = 0x40u;
    CHECK(boot("piano-backlight=3 piano-backlight-boot=50", FALSE) == FALSE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_set_percent(100u) == FALSE);
    CHECK(gMock.writes == 0u);

    /* Primary bad device ID. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[0].reg[0x01] = 0x28u;
    CHECK(boot("piano-backlight=3", FALSE) == FALSE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_set_code(1000u) == FALSE);
    CHECK(gMock.writes == 0u);

    /* Primary NAKs. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[0].present = FALSE;
    CHECK(boot("piano-backlight=3 piano-backlight-boot=50", FALSE) == FALSE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(gMock.writes == 0u);

    /* Stage 2 also refuses takeover when an IC is missing. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[1].present = FALSE;
    CHECK(boot("piano-backlight=2", FALSE) == FALSE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_set_percent(50u) == FALSE);

    /* No ops bound: stage 3 init fails cleanly with zero bus access. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=3", "") == TRUE);
    piano_backlight_reset();
    piano_backlight_bind_ops(0);
    CHECK(piano_backlight_init() == FALSE);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(gMock.reads == 0u && gMock.writes == 0u);
}

static void testWriteOrderAndPower(void)
{
    UINT32 base;

    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u); /* lit, code 400, sinks 0x3F / 0x1F */
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    CHECK(gMock.writes == 0u); /* boot=0 preserves the found state */
    CHECK(piano_backlight_get_code() == 400u);
    CHECK(piano_backlight_is_lit() == TRUE);

    /* set_code(2047): primary first, LSB before MSB, per IC. */
    base = gMock.writes;
    CHECK(piano_backlight_set_code(2047u) == TRUE);
    CHECK(gMock.writes == base + 4u);
    CHECK(isWrite(base + 0u, 0u, 0x04u, 0x07u));
    CHECK(isWrite(base + 1u, 0u, 0x05u, 0xFFu));
    CHECK(isWrite(base + 2u, 1u, 0x04u, 0x07u));
    CHECK(isWrite(base + 3u, 1u, 0x05u, 0xFFu));
    CHECK(piano_backlight_get_code() == 2047u);
    CHECK(gMock.chip[0].reg[0x04] == 0x07u && gMock.chip[0].reg[0x05] == 0xFFu);
    CHECK(gMock.chip[1].reg[0x04] == 0x07u && gMock.chip[1].reg[0x05] == 0xFFu);
    CHECK(piano_backlight_is_lit() == TRUE);

    /* set_percent(50) -> 1024 (0x400): LSB 0, MSB 0x80. */
    base = gMock.writes;
    CHECK(piano_backlight_set_percent(50u) == TRUE);
    CHECK(gMock.writes == base + 4u);
    CHECK(isWrite(base + 0u, 0u, 0x04u, 0x00u));
    CHECK(isWrite(base + 1u, 0u, 0x05u, 0x80u));
    CHECK(isWrite(base + 2u, 1u, 0x04u, 0x00u));
    CHECK(isWrite(base + 3u, 1u, 0x05u, 0x80u));
    CHECK(piano_backlight_get_code() == 1024u);

    /* set_power(FALSE): only BL_EN, bit 6 cleared, asymmetric sinks kept, bit 7 clear. */
    base = gMock.writes;
    CHECK(piano_backlight_set_power(FALSE) == TRUE);
    CHECK(gMock.writes == base + 2u);
    CHECK(isWrite(base + 0u, 0u, 0x08u, 0x3Fu)); /* 0x7F -> 0x3F */
    CHECK(isWrite(base + 1u, 1u, 0x08u, 0x1Fu)); /* 0x5F -> 0x1F */
    CHECK(piano_backlight_is_lit() == FALSE);
    CHECK(piano_backlight_get_code() == 1024u); /* the code stays */
    /* Power off again: already dark, no writes. */
    CHECK(piano_backlight_set_power(FALSE) == TRUE);
    CHECK(gMock.writes == base + 2u);

    /* set_power(TRUE): code first (primary then secondary), then BL_EN bit 6 on both. */
    base = gMock.writes;
    CHECK(piano_backlight_set_power(TRUE) == TRUE);
    CHECK(gMock.writes == base + 6u);
    CHECK(isWrite(base + 0u, 0u, 0x04u, 0x00u));
    CHECK(isWrite(base + 1u, 0u, 0x05u, 0x80u));
    CHECK(isWrite(base + 2u, 1u, 0x04u, 0x00u));
    CHECK(isWrite(base + 3u, 1u, 0x05u, 0x80u));
    CHECK(isWrite(base + 4u, 0u, 0x08u, 0x7Fu)); /* bit 6 set, sinks 0x3F, bit 7 0 */
    CHECK(isWrite(base + 5u, 1u, 0x08u, 0x5Fu)); /* bit 6 set, sinks 0x1F, bit 7 0 */
    CHECK(piano_backlight_is_lit() == TRUE);
    /* Every code write precedes the BL_EN writes. */
    for (UINT32 i = base; i < base + 4u; ++i) {
        CHECK(gMock.writeLog[i].reg == 0x04u || gMock.writeLog[i].reg == 0x05u);
    }
    for (UINT32 i = base + 4u; i < base + 6u; ++i) {
        CHECK(gMock.writeLog[i].reg == 0x08u);
    }
    /* set_power(TRUE) while already lit is a no-op. */
    CHECK(piano_backlight_set_power(TRUE) == TRUE);
    CHECK(gMock.writes == base + 6u);
}

static void testBootLevels(void)
{
    UINT32 base;

    /* boot=0 preserves the found code/lit with zero writes. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-boot=0", TRUE) == TRUE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_get_code() == 400u);
    CHECK(piano_backlight_is_lit() == TRUE);

    /* boot=50 applies 1024 once; the panel was lit so only the code is written. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-boot=50", TRUE) == TRUE);
    CHECK(gMock.writes == 4u);
    CHECK(isWrite(0u, 0u, 0x04u, 0x00u));
    CHECK(isWrite(1u, 0u, 0x05u, 0x80u));
    CHECK(isWrite(2u, 1u, 0x04u, 0x00u));
    CHECK(isWrite(3u, 1u, 0x05u, 0x80u));
    CHECK(piano_backlight_get_code() == 1024u);
    CHECK(piano_backlight_is_lit() == TRUE);

    /* boot=50 with the panel found dark: code first, then BL_EN bit 6 on both. */
    mockInit(0x08u, 0x3Fu, 0x1Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-boot=50", TRUE) == TRUE);
    CHECK(gMock.writes == 6u);
    CHECK(isWrite(0u, 0u, 0x04u, 0x00u));
    CHECK(isWrite(1u, 0u, 0x05u, 0x80u));
    CHECK(isWrite(2u, 1u, 0x04u, 0x00u));
    CHECK(isWrite(3u, 1u, 0x05u, 0x80u));
    CHECK(isWrite(4u, 0u, 0x08u, 0x7Fu));
    CHECK(isWrite(5u, 1u, 0x08u, 0x5Fu));
    CHECK(piano_backlight_get_code() == 1024u);
    CHECK(piano_backlight_is_lit() == TRUE);

    /* boot=100 reaches 2047 on the linear map. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-boot=100", TRUE) == TRUE);
    CHECK(gMock.writes == 4u);
    CHECK(isWrite(0u, 0u, 0x04u, 0x07u));
    CHECK(isWrite(1u, 0u, 0x05u, 0xFFu));
    CHECK(isWrite(2u, 1u, 0x04u, 0x07u));
    CHECK(isWrite(3u, 1u, 0x05u, 0xFFu));
    CHECK(piano_backlight_get_code() == 2047u);

    /* boot=100 reaches 2047 on the exponential map (BL_CFG1 bit 3 clear) too. */
    mockInit(0x00u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-boot=100", TRUE) == TRUE);
    CHECK(gMock.writes == 4u);
    CHECK(isWrite(0u, 0u, 0x04u, 0x07u));
    CHECK(isWrite(1u, 0u, 0x05u, 0xFFu));
    CHECK(isWrite(2u, 1u, 0x04u, 0x07u));
    CHECK(isWrite(3u, 1u, 0x05u, 0xFFu));
    CHECK(piano_backlight_get_code() == 2047u);

    /* boot=0, found dark: preserved until a setter lights it (code then BL_EN). */
    mockInit(0x08u, 0x3Fu, 0x1Fu, 400u);
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    CHECK(gMock.writes == 0u);
    CHECK(piano_backlight_is_lit() == FALSE);
    base = gMock.writes;
    CHECK(piano_backlight_set_percent(100u) == TRUE);
    CHECK(gMock.writes == base + 6u);
    CHECK(isWrite(base + 0u, 0u, 0x04u, 0x07u));
    CHECK(isWrite(base + 1u, 0u, 0x05u, 0xFFu));
    CHECK(isWrite(base + 2u, 1u, 0x04u, 0x07u));
    CHECK(isWrite(base + 3u, 1u, 0x05u, 0xFFu));
    CHECK(isWrite(base + 4u, 0u, 0x08u, 0x7Fu));
    CHECK(isWrite(base + 5u, 1u, 0x08u, 0x5Fu));
    CHECK(piano_backlight_is_lit() == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);
}

static void testFloor(void)
{
    UINT32 base;

    /* Default floor 32. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    base = gMock.writes;
    CHECK(piano_backlight_set_code(1u) == TRUE);
    CHECK(gMock.writes == base + 4u);
    CHECK(isWrite(base + 0u, 0u, 0x04u, 0x00u));
    CHECK(isWrite(base + 1u, 0u, 0x05u, 0x04u)); /* 32 = 0x20 -> LSB 0, MSB 4 */
    CHECK(isWrite(base + 2u, 1u, 0x04u, 0x00u));
    CHECK(isWrite(base + 3u, 1u, 0x05u, 0x04u));
    CHECK(piano_backlight_get_code() == 32u);
    /* set_code(0) and set_percent(0/1) are clamped to the floor too. */
    CHECK(piano_backlight_set_code(0u) == TRUE);
    CHECK(piano_backlight_get_code() == 32u);
    CHECK(piano_backlight_set_percent(0u) == TRUE);
    CHECK(piano_backlight_get_code() == 32u);
    CHECK(piano_backlight_set_percent(1u) == TRUE);
    CHECK(piano_backlight_get_code() == 32u);
    /* percent > 100 clamps to 100 -> 2047. */
    CHECK(piano_backlight_set_percent(150u) == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);
    /* set_code > 2047 clamps to 2047. */
    CHECK(piano_backlight_set_code(0xFFFFu) == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);

    /* Custom floor 64. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-min=64", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(1u) == TRUE);
    CHECK(piano_backlight_get_code() == 64u);
    CHECK(piano_backlight_set_code(63u) == TRUE);
    CHECK(piano_backlight_get_code() == 64u);
    CHECK(piano_backlight_set_code(65u) == TRUE);
    CHECK(piano_backlight_get_code() == 65u);

    /* Custom floor 512: 10 % = 205 -> 512; 50 % = 1024 stays. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-min=512", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(10u) == TRUE);
    CHECK(piano_backlight_get_code() == 512u);
    CHECK(piano_backlight_set_percent(50u) == TRUE);
    CHECK(piano_backlight_get_code() == 1024u);

    /* Out-of-range floor (0 / 2048) falls back to the .def default 32. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-min=0", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(1u) == TRUE);
    CHECK(piano_backlight_get_code() == 32u);
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3 piano-backlight-min=2048", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(1u) == TRUE);
    CHECK(piano_backlight_get_code() == 32u);
}

static void testFullRange(void)
{
    using namespace pianobacklight;

    /* DISPLAY-003: 100 % reaches the exact 11-bit endpoint 2047 on both maps. */
    CHECK(codeForPercent(100u, 32u, FALSE) == 2047u);
    CHECK(codeForPercent(100u, 32u, TRUE) == 2047u);
    CHECK(codeForPercent(50u, 32u, FALSE) == 1024u);
    CHECK(codeForPercent(50u, 32u, TRUE) == 1024u);
    CHECK(codeForPercent(0u, 32u, FALSE) == 32u);
    CHECK(codeForPercent(0u, 32u, TRUE) == 32u);
    CHECK(codeForPercent(1u, 32u, FALSE) == 32u);
    CHECK(codeForPercent(1u, 32u, TRUE) == 32u);
    CHECK(codeForPercent(99u, 32u, FALSE) == 2027u);
    CHECK(codeForPercent(100u, 2047u, FALSE) == 2047u);
    CHECK(codeForPercent(50u, 2047u, FALSE) == 2047u);
    CHECK(codeForPercent(100u, 1u, FALSE) == 2047u);
    CHECK(codeForPercent(100u, 1u, TRUE) == 2047u);

    /* DISPLAY-003 pa_full_* endpoint mapping: SDR 178..1952 -> full 178..2047. */
    CHECK(fullRangeCode(0u) == 178u);
    CHECK(fullRangeCode(178u) == 178u);
    CHECK(fullRangeCode(1952u) == 2047u);
    CHECK(fullRangeCode(2047u) == 2047u);
    {
        UINT16 prev = fullRangeCode(178u);
        BOOL monotonic = TRUE;
        for (UINT32 c = 179u; c <= 1952u; ++c) {
            const UINT16 v = fullRangeCode((UINT16)c);
            if (v < prev) {
                monotonic = FALSE;
            }
            prev = v;
        }
        CHECK(monotonic == TRUE);
        CHECK(fullRangeCode(1951u) >= 2046u);
    }

    /* Controller: 100 % reaches 2047 on both maps and set_code(2047) is exact. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(100u) == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);
    CHECK(gMock.chip[0].reg[0x04] == 0x07u && gMock.chip[0].reg[0x05] == 0xFFu);
    CHECK(gMock.chip[1].reg[0x04] == 0x07u && gMock.chip[1].reg[0x05] == 0xFFu);
    mockInit(0x00u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    CHECK(piano_backlight_set_percent(100u) == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);
    CHECK(gMock.chip[0].reg[0x04] == 0x07u && gMock.chip[0].reg[0x05] == 0xFFu);
    CHECK(gMock.chip[1].reg[0x04] == 0x07u && gMock.chip[1].reg[0x05] == 0xFFu);
}

static void testFaultIsolation(void)
{
    UINT32 base;

    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    CHECK(boot("piano-backlight=3", TRUE) == TRUE);
    CHECK(gMock.writes == 0u);

    /* 7 consecutive failed writes do not latch yet; a success resets the count. */
    gMock.chip[0].failWrites = TRUE;
    gMock.chip[1].failWrites = TRUE;
    base = gMock.writes;
    for (UINT32 i = 0u; i < 7u; ++i) {
        CHECK(piano_backlight_set_percent(50u) == FALSE);
    }
    CHECK(gMock.writes == base + 7u);
    gMock.chip[0].failWrites = FALSE;
    gMock.chip[1].failWrites = FALSE;
    CHECK(piano_backlight_set_percent(50u) == TRUE);
    CHECK(gMock.writes == base + 11u);
    CHECK(piano_backlight_get_code() == 1024u);

    /* 7 more failures after the success: still not latched. */
    gMock.chip[0].failWrites = TRUE;
    gMock.chip[1].failWrites = TRUE;
    base = gMock.writes;
    for (UINT32 i = 0u; i < 7u; ++i) {
        CHECK(piano_backlight_set_code(2047u) == FALSE);
    }
    CHECK(gMock.writes == base + 7u);
    gMock.chip[0].failWrites = FALSE;
    gMock.chip[1].failWrites = FALSE;
    CHECK(piano_backlight_set_code(2047u) == TRUE);
    CHECK(piano_backlight_get_code() == 2047u);
    CHECK(gMock.writes == base + 11u);

    /* 8 consecutive failed writes latch writes disabled. */
    gMock.chip[0].failWrites = TRUE;
    gMock.chip[1].failWrites = TRUE;
    base = gMock.writes;
    for (UINT32 i = 0u; i < 8u; ++i) {
        CHECK(piano_backlight_set_percent(50u) == FALSE);
    }
    CHECK(gMock.writes == base + 8u);
    /* The bus recovers, but the latch holds: no more writes and every setter fails. */
    gMock.chip[0].failWrites = FALSE;
    gMock.chip[1].failWrites = FALSE;
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(1000u) == FALSE);
    CHECK(piano_backlight_set_power(FALSE) == FALSE);
    CHECK(piano_backlight_set_power(TRUE) == FALSE);
    CHECK(gMock.writes == base + 8u);
    CHECK(piano_backlight_get_code() == 2047u); /* last good code, not corrupted */

    /* A fresh init re-surveys and clears the latch (boot=0, zero writes). */
    CHECK(pianoBootArgsStoreInit("piano-backlight=3", "") == TRUE);
    CHECK(piano_backlight_init() == TRUE);
    CHECK(gMock.writes == base + 8u);
    CHECK(piano_backlight_set_percent(50u) == TRUE);
    CHECK(gMock.writes == base + 12u);
    CHECK(piano_backlight_get_code() == 1024u);
}

static void testControllerDirect(void)
{
    using namespace pianobacklight;
    Config cfg;
    cfg.floor = 32u;
    cfg.bootPercent = 0u;
    cfg.readFlags = FALSE;
    cfg.errorLimit = kErrorLimit;

    /* safeWrite: whitelist enforced before the bus ops are touched. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    Controller c;
    c.configure(&gOps, cfg);
    CHECK(c.survey() == TRUE);
    CHECK(c.takeoverReady() == TRUE);
    CHECK(c.start() == TRUE);
    CHECK(c.readCount() == 36u);
    CHECK(c.writeCount() == 0u);
    CHECK(c.failedWriteCount() == 0u);
    CHECK(c.faulted() == FALSE);
    CHECK(c.code() == 400u);
    CHECK(c.isLit() == TRUE);
    CHECK(c.panel() == PIANO_PANEL_BOE_NT36532E);
    CHECK(c.exponential() == FALSE);
    CHECK(c.floor() == 32u);
    {
        const UINT8 forbidden[] = { 0x00u, 0x02u, 0x03u, 0x06u, 0x07u, 0x09u, 0x0Au, 0x0Bu,
                                    0x0Cu, 0x0Du, 0x0Eu, 0x0Fu, 0x10u, 0x11u, 0x12u, 0x13u,
                                    0x14u, 0x15u, 0x16u, 0x17u, 0xFFu };
        for (UINT32 i = 0u; i < (UINT32)(sizeof forbidden / sizeof forbidden[0]); ++i) {
            CHECK(c.safeWrite(0u, forbidden[i], 0xAAu) == FALSE);
            CHECK(c.safeWrite(1u, forbidden[i], 0xAAu) == FALSE);
        }
        CHECK(gMock.writes == 0u);
        CHECK(c.writeCount() == 0u);
    }
    /* BL_EN invariants are enforced inside safeWrite too. */
    CHECK(c.safeWrite(0u, kRegEn, 0x80u | 0x3Fu) == FALSE);
    CHECK(c.safeWrite(0u, kRegEn, 0x00u) == FALSE);
    CHECK(c.safeWrite(0u, kRegEn, 0x40u) == FALSE);
    CHECK(c.safeWrite(0u, kRegEn, 0x7Fu | 0x80u) == FALSE);
    CHECK(gMock.writes == 0u);
    /* The only accepted writes reach the bus. */
    CHECK(c.safeWrite(0u, kRegBrtLsb, 0x01u) == TRUE);
    CHECK(c.safeWrite(0u, kRegBrtMsb, 0x00u) == TRUE);
    CHECK(c.safeWrite(0u, kRegEn, 0x7Fu) == TRUE);
    CHECK(gMock.writes == 3u);

    /* Takeover refused -> safeWrite is read-only. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[1].present = FALSE;
    Controller d;
    d.configure(&gOps, cfg);
    CHECK(d.survey() == FALSE);
    CHECK(d.takeoverReady() == FALSE);
    CHECK(d.start() == FALSE);
    CHECK(d.safeWrite(0u, kRegBrtLsb, 0x01u) == FALSE);
    CHECK(d.safeWrite(0u, kRegBrtMsb, 0x00u) == FALSE);
    CHECK(d.safeWrite(0u, kRegEn, 0x7Fu) == FALSE);
    CHECK(gMock.writes == 0u);

    /* Exponential / linear detection from the primary BL_CFG1 bit 3. */
    mockInit(0x00u, 0x7Fu, 0x5Fu, 400u);
    Controller e;
    e.configure(&gOps, cfg);
    CHECK(e.survey() == TRUE);
    CHECK(e.exponential() == TRUE);
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    Controller l;
    l.configure(&gOps, cfg);
    CHECK(l.survey() == TRUE);
    CHECK(l.exponential() == FALSE);
    /* The secondary's BL_CFG1 is irrelevant: detection uses the primary only. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[1].reg[0x02] = 0x00u;
    Controller p;
    p.configure(&gOps, cfg);
    CHECK(p.survey() == TRUE);
    CHECK(p.exponential() == FALSE);

    /* Flags survey reads 0x0F on both ICs and clears the latched faults. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    {
        Config withFlags = cfg;
        withFlags.readFlags = TRUE;
        Controller f;
        f.configure(&gOps, withFlags);
        CHECK(f.survey() == TRUE);
        CHECK(f.readCount() == 38u);
        CHECK(gMock.chip[0].reg[0x0Fu] == 0u);
        CHECK(gMock.chip[1].reg[0x0Fu] == 0u);
        CHECK(f.writeCount() == 0u);
    }

    /* Survey with a bad ID is not takeover-ready. */
    mockInit(0x08u, 0x7Fu, 0x5Fu, 400u);
    gMock.chip[0].reg[0x01] = 0x00u;
    Controller b;
    b.configure(&gOps, cfg);
    CHECK(b.survey() == FALSE);
    CHECK(b.start() == FALSE);
    CHECK(b.takeoverReady() == FALSE);
}

int main(void)
{
    testHelpers();
    testInert();
    testSurvey();
    testInitStage();
    testSingleIcFailure();
    testWriteOrderAndPower();
    testBootLevels();
    testFloor();
    testFullRange();
    testFaultIsolation();
    testControllerDirect();

    if (gFailures != 0) {
        fprintf(stderr, "backlight_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("backlight_test: PASS: %d checks\n", gChecks);
    return 0;
}
