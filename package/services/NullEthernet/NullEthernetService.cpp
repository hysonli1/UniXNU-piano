/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NullEthernetService.cpp — portable L4 null Ethernet state machine (freestanding).
 *
 * The stage comes from Contracts (BootArgsContract.h / FeatureSwitches.def):
 *   piano-nulleth  0 = INERT (default), 1 = SURVEY, 2 = INIT, 3 = ACTIVE.
 *
 * All state is static zero-initialised .bss: no heap, no static constructors, no
 * floating point, no IOKit includes.  The boot-wide stoodDown latch is never cleared by
 * stop(): only the explicit host-test reset() re-arms the service.
 */
#include "types.h"
#include "NullEthernetService.h"

namespace {

/* 02:50:49:41:4e:01 — locally administered unicast ("PIAN", last byte 0x01). */
constexpr UINT8 kMac[NULLETH_MAC_LENGTH] = {
    0x02u, 0x50u, 0x49u, 0x41u, 0x4Eu, 0x01u
};

static_assert(NULLETH_MAC_LENGTH == 6u, "MAC must be six bytes");
static_assert((kMac[0] & 0x01u) == 0u, "MAC must be unicast (I/G bit clear)");
static_assert((kMac[0] & 0x02u) != 0u, "MAC must be locally administered (U/L bit set)");
static_assert(NULLETH_LINK_SPEED == 1000000000ULL, "link speed is 1 Gbps");
static_assert(NULLETH_FEATURE_NO_BSD_WAIT == 0x001u, "NoBSDWait feature flag");

/* Zero-initialised .bss state.  gStage == DRV_STAGE_INERT (0) is the inert default. */
DriverStage gStage = DRV_STAGE_INERT;
BOOL gStoodDown = FALSE;
BOOL gActive = FALSE;
BOOL gLinkUp = FALSE;
UINT64 gTxDrops = 0u;

/* Stage 1 validation: fixed MAC must be a unicast locally administered address and the
 * advertised speed / feature flag must be usable. */
BOOL NullEthernetConfigValid(VOID)
{
    const UINT32 octet0 = (UINT32)kMac[0];

    return (((octet0 & 0x01u) == 0u) &&
            ((octet0 & 0x02u) != 0u) &&
            (NULLETH_MAC_LENGTH == 6u) &&
            (NULLETH_LINK_SPEED != 0u) &&
            (NULLETH_FEATURE_NO_BSD_WAIT == 0x001u)) ? TRUE : FALSE;
}

} /* namespace */

extern "C" BOOL nulleth_init(VOID)
{
    gStage = DRV_STAGE_INERT;
    gActive = FALSE;
    gLinkUp = FALSE;

    if (gStoodDown != FALSE) {
        return FALSE; /* boot-wide latch: en0 belongs to Wi-Fi for this boot */
    }

    /* Absent, invalid or out-of-range switch values map to INERT in Contracts. */
    gStage = featureGetStage(FEATURE_SW_NULL_ETH);
    if (gStage == DRV_STAGE_INERT) {
        return TRUE; /* inert: no validation, no link, no TX accounting */
    }
    if ((gStage != DRV_STAGE_SURVEY) && (gStage != DRV_STAGE_INIT) &&
        (gStage != DRV_STAGE_ACTIVE)) {
        gStage = DRV_STAGE_INERT;
        return FALSE;
    }
    if (NullEthernetConfigValid() == FALSE) {
        gStage = DRV_STAGE_INERT;
        return FALSE;
    }
    /* Stages 1 (SURVEY) and 2 (INIT) validate/prepare the software interface state,
     * but only stage 3 (ACTIVE) brings the link up. */
    if (gStage == DRV_STAGE_ACTIVE) {
        gActive = TRUE;
        gLinkUp = TRUE;
    }
    return TRUE;
}

extern "C" VOID nulleth_reset(VOID)
{
    gStage = DRV_STAGE_INERT;
    gStoodDown = FALSE;
    gActive = FALSE;
    gLinkUp = FALSE;
    gTxDrops = 0u;
}

extern "C" VOID nulleth_stop(VOID)
{
    /* Runtime off; the boot-wide latch and the TX drop total are preserved. */
    gStage = DRV_STAGE_INERT;
    gActive = FALSE;
    gLinkUp = FALSE;
}

extern "C" VOID nulleth_stand_down(VOID)
{
    /* Boot-wide latch: stays set until the explicit host-test reset(). */
    gStoodDown = TRUE;
    gStage = DRV_STAGE_INERT;
    gActive = FALSE;
    gLinkUp = FALSE;
}

extern "C" DriverStage nulleth_stage(VOID)
{
    return gStage;
}

extern "C" BOOL nulleth_is_active(VOID)
{
    return gActive;
}

extern "C" BOOL nulleth_is_link_up(VOID)
{
    return gLinkUp;
}

extern "C" BOOL nulleth_is_stood_down(VOID)
{
    return gStoodDown;
}

extern "C" UINT64 nulleth_drop_tx(VOID)
{
    /* Only the active stage-3 link accepts TX packets; every one is dropped. */
    if ((gActive != FALSE) && (gLinkUp != FALSE)) {
        ++gTxDrops;
    }
    return gTxDrops;
}

extern "C" UINT64 nulleth_tx_drops(VOID)
{
    return gTxDrops;
}

extern "C" UINT32 nulleth_link_status(VOID)
{
    UINT32 status = NULLETH_LINK_STATUS_VALID;

    if (gLinkUp != FALSE) {
        status |= NULLETH_LINK_STATUS_ACTIVE;
    }
    return status;
}

extern "C" UINT64 nulleth_link_speed(VOID)
{
    return NULLETH_LINK_SPEED;
}

extern "C" UINT32 nulleth_features(VOID)
{
    return NULLETH_FEATURE_NO_BSD_WAIT;
}

extern "C" const UINT8 *nulleth_mac(VOID)
{
    return kMac;
}

extern "C" BOOL nulleth_get_mac(UINT8 *outMac, UINT32 outCapacity)
{
    if ((outMac == nullptr) || (outCapacity < NULLETH_MAC_LENGTH)) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < NULLETH_MAC_LENGTH; ++i) {
        outMac[i] = kMac[i];
    }
    return TRUE;
}
