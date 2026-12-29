/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NullEthernetService.h — L4 piano null Ethernet service ABI (freestanding, no IOKit).
 *
 * A built-in, hardware-less en0-style identity for piano (Xiaomi Pad 8 Pro, SM8750):
 * fixed locally administered MAC 02:50:49:41:4e:01, 1 Gbps full-duplex link, every TX
 * packet dropped.  The XNU adapter (xnu/NullEthernetXnu.cpp) owns the IOService and
 * publishes the IORegistry properties; this header exposes only the platform-independent
 * stage ladder, state and the boot-wide stand-down latch.
 *
 * Zero heap, zero static constructors, no floating point, C11/C++20 compatible.
 * Clean-room reconstruction; reference: mccding/Snapdragon8Elite-Hackintosh
 * drivers/PianoNullEthernet (BSD-2-Clause-Patent).
 */
#pragma once
#ifndef PIANO_NULLETH_SERVICE_H
#define PIANO_NULLETH_SERVICE_H

#include "types.h"
#include "BootArgsContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed identity: locally administered unicast MAC ("PIAN" + 0x01). */
#define PIANO_NULLETH_MAC_LENGTH          ((UINT32)6u)
#define PIANO_NULLETH_LINK_SPEED          1000000000ULL /* 1 Gbps, full duplex */

/* IONetworkController feature flag: disable the IOBSD wait inside start() (avoids the
 * IOResources self-match deadlock; value of kIONetworkFeatureNoBSDWait). */
#define PIANO_NULLETH_FEATURE_NO_BSD_WAIT ((UINT32)0x001u)

/* IONetworkMedium link-status bits (IFM_AVALID / IFM_ACTIVE). */
#define PIANO_NULLETH_LINK_STATUS_VALID   ((UINT32)0x00000001u)
#define PIANO_NULLETH_LINK_STATUS_ACTIVE  ((UINT32)0x00000002u)

/* IORegistry property keys published by PianoNullEthernetService. */
#define PIANO_NULLETH_PROP_MAC            "IOMACAddress"
#define PIANO_NULLETH_PROP_BUILTIN        "IOBuiltin"
#define PIANO_NULLETH_PROP_LINK_STATUS    "IOLinkStatus"
#define PIANO_NULLETH_PROP_LINK_SPEED     "IOLinkSpeed"
#define PIANO_NULLETH_PROP_FEATURES       "IOFeatures"
#define PIANO_NULLETH_PROP_ACTIVE         "PianoNullEthernetActive"
#define PIANO_NULLETH_PROP_STOOD_DOWN     "PianoNullEthernetStoodDown"
#define PIANO_NULLETH_PROP_TX_DROPS       "PianoNullEthernetTxDrops"

/* Platform function name handled by PianoNullEthernetService::callPlatformFunction. */
#define PIANO_NULLETH_PFN_STAND_DOWN      "PianoNullEthernetStandDown"

/* Read the FEATURE_SW_NULL_ETH switch ("piano-nulleth"), apply the stage ladder and
 * prepare the interface state:
 *   stage 0 INERT   -> returns TRUE, stage stays INERT, link down (XNU probe/start decline);
 *   stage 1 SURVEY  -> validates the fixed MAC/config only, link down;
 *   stage 2 INIT    -> prepares interface state, link down;
 *   stage 3 ACTIVE  -> active == TRUE, link up == TRUE, TX drops are counted.
 * Refuses (returns FALSE, stays inert) while the boot-wide stand-down latch is set. */
BOOL piano_nulleth_init(VOID);

/* Explicit reset for host tests: clears the stand-down latch and the TX drop counter. */
VOID piano_nulleth_reset(VOID);

/* Deactivate runtime link/active state and TX accounting input without touching the
 * boot-wide stand-down latch (used by XNU stop()/free()). */
VOID piano_nulleth_stop(VOID);

/* Boot-wide latch: synchronously deactivate link/active state and refuse every later
 * init()/start() until piano_nulleth_reset().  Idempotent. */
VOID piano_nulleth_stand_down(VOID);

/* Current stage (DRV_STAGE_INERT after reset/stop/stand-down). */
DriverStage piano_nulleth_stage(VOID);

BOOL piano_nulleth_is_active(VOID);
BOOL piano_nulleth_is_link_up(VOID);
BOOL piano_nulleth_is_stood_down(VOID);

/* Account one dropped TX packet while the link is active (stage 3) and return the new
 * total.  Outside stage 3 the counter is unchanged. */
UINT64 piano_nulleth_drop_tx(VOID);

/* Current TX drop total; survives stop() and stand-down until piano_nulleth_reset(). */
UINT64 piano_nulleth_tx_drops(VOID);

/* Link status bits (PIANO_NULLETH_LINK_STATUS_VALID, plus ACTIVE when the link is up). */
UINT32 piano_nulleth_link_status(VOID);

/* Fixed link speed and feature flags (1 Gbps; PIANO_NULLETH_FEATURE_NO_BSD_WAIT). */
UINT64 piano_nulleth_link_speed(VOID);
UINT32 piano_nulleth_features(VOID);

/* Fixed 6-byte MAC.  piano_nulleth_mac() returns the internal immutable array;
 * piano_nulleth_get_mac() copies it when outCapacity >= 6. */
const UINT8 *piano_nulleth_mac(VOID);
BOOL piano_nulleth_get_mac(UINT8 *outMac, UINT32 outCapacity);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_NULLETH_SERVICE_H */
