/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspContract.h — pure header-only ADSP/QRTR/USB-C cross-driver contract (L2.5).
 *
 * Shared between L3 Adsp and L3 Usb (and future Audio/Sensors consumers) without
 * introducing any cross-module #include or compile-time symbol dependency.
 *
 * Pure C11/C++20: types.h widths only, fixed-size structs, zero pointers/heap.
 */
#pragma once
#ifndef CORE_CONTRACTS_ADSP_CONTRACT_H
#define CORE_CONTRACTS_ADSP_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADSP_CONTRACT_VERSION     ((UINT32)1u)
#define ADSP_MAX_MESSAGE          ((UINT32)1056u)
#define ADSP_MAX_CHANNELS         ((UINT32)6u)
#define QRTR_PORT_ANY             ((UINT32)0xFFFFFFFFu)
#define QRTR_MAX_CLIENT_PORTS     ((UINT32)8u)
#define QRTR_FIRST_CLIENT_PORT    ((UINT32)16u)
#define QRTR_MAX_PAYLOAD          ((UINT32)1024u)
#define ADSP_HEALTH_CRASH_MAX     ((UINT32)80u)
#define ADSP_QUIET_SLEEP          BIT(0)
#define ADSP_QUIET_THERMAL        BIT(1)
#define ADSP_CHARGER_PD_UP        ((UINT32)0x1FFFFFFFu)

typedef enum UsbcOrientation {
    USBC_ORIENT_UNKNOWN = 0,
    USBC_ORIENT_NORMAL  = 1,
    USBC_ORIENT_REVERSE = 2,
} UsbcOrientation;

typedef enum UsbcRole {
    USBC_ROLE_NONE   = 0,
    USBC_ROLE_DEVICE = 1,
    USBC_ROLE_HOST   = 2,
} UsbcRole;

typedef enum UsbcMuxMode {
    USBC_MUX_SAFE        = 0,
    USBC_MUX_USB_ONLY    = 1,
    USBC_MUX_DP_4LANE    = 2,
    USBC_MUX_USB_DP_2LANE = 3,
} UsbcMuxMode;

typedef struct AdspHealthSnapshot {
    UINT32 version;
    INT32  stage;
    BOOL   dspUp;
    BOOL   fatal;
    UINT32 fatalReports;
    UINT32 linkGeneration;
    UINT32 chargerPdState;
    UINT32 chargerGeneration;
    UINT32 quietMask;
    CHAR8  crashReason[ADSP_HEALTH_CRASH_MAX];
} AdspHealthSnapshot;

typedef struct QrtrServerInfo {
    BOOL   up;
    UINT32 node;
    UINT32 port;
    UINT32 instance;
    UINT32 generation;
} QrtrServerInfo;

typedef struct UsbcPortEvent {
    UINT32          connectorId;
    UsbcOrientation orientation;
    UsbcMuxMode     muxMode;
    UINT8           pinAssign;
    BOOL            hpdAsserted;
    BOOL            altModeActive;
    UINT32          generation;
} UsbcPortEvent;

typedef struct UsbcConnectorSnapshot {
    BOOL            valid;
    UINT32          connectorId;
    BOOL            connected;
    UsbcRole        role;
    UsbcOrientation orientation;
    BOOL            sourcingVbus;
    UINT32          contractMv;
    UINT32          contractMa;
    UINT32          generation;
    UINT64          updatedContinuousUs;
} UsbcConnectorSnapshot;

/* Returns TRUE only when the snapshot version matches, the DSP is up, no fatal
 * latch has ever tripped, and no crash reason is recorded. */
static inline BOOL adspHealthIsUsable(const AdspHealthSnapshot *h)
{
    if (h == 0) {
        return (BOOL)0;
    }
    if (h->version != ADSP_CONTRACT_VERSION) {
        return (BOOL)0;
    }
    if (h->dspUp == (BOOL)0 || h->fatal != (BOOL)0 || h->fatalReports != 0u) {
        return (BOOL)0;
    }
    if (h->crashReason[0] != '\0') {
        return (BOOL)0;
    }
    return (BOOL)1;
}

#ifdef __cplusplus
}
#endif
#endif /* CORE_CONTRACTS_ADSP_CONTRACT_H */
