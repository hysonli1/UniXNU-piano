#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/services/AppleSmc (L4 AppleSMC bridge).
# C11 + C++20 header probes, production compile + archive gate (0 ctors, 14 exports, no
# weak_import), and ASan/UBSan binaries: the portable core (0x50/0xA8 codec, stage ladder,
# caller gate, charge-limit sink) and the XNU adapter against scripts/piano/mock_xnu
# (DT collision guard, properties, kIOReturn mapping, PowerBattery PFN forwarding).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"

read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "AppleSmcProtocol.h"
#include "AppleSmcService.h"
_Static_assert(sizeof(PianoSmcKeyData) == 0x50u, "0x50 SMCKeyData");
_Static_assert(sizeof(PianoSmcKeyDataV2) == 0xA8u, "0xA8 SMCKeyDataV2");
_Static_assert(offsetof(PianoSmcKeyData, dataSize) == 0x1cu, "keyInfo.dataSize at 0x1c");
_Static_assert(offsetof(PianoSmcKeyData, dataType) == 0x20u, "keyInfo.dataType at 0x20");
_Static_assert(offsetof(PianoSmcKeyData, result) == 0x28u, "result at 0x28");
_Static_assert(offsetof(PianoSmcKeyData, data8) == 0x2au, "command data8 at 0x2a");
_Static_assert(offsetof(PianoSmcKeyData, data32) == 0x2cu, "data32 at 0x2c");
_Static_assert(offsetof(PianoSmcKeyData, bytes) == 0x30u, "bytes at 0x30");
_Static_assert(offsetof(PianoSmcKeyData, bytes) + 120u == 0xA8u, "0xA8 payload extent");
int piano_smc_c11_probe(void) {
    PianoSmcChargeLimitSink sink = 0;
    PianoSmcCallStatus status = PIANO_SMC_CALL_OK;
    CallerCreds creds = { (BOOL)0, (BOOL)0, (BOOL)0, (BOOL)0, (BOOL)0 };
    SmcState state = { (BOOL)0, 0u, 0u, 0u, 0u };
    (void)sink;
    (void)state;
    return (int)((UINT32)status + (UINT32)piano_smc_stage() +
                 (UINT32)sizeof(creds) + (UINT32)sizeof(PianoSmcKeyDataV2));
}
PROBE

read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "AppleSmcProtocol.h"
#include "AppleSmcService.h"
static_assert(sizeof(PianoSmcKeyData) == 0x50u, "0x50 SMCKeyData");
static_assert(sizeof(PianoSmcKeyDataV2) == 0xA8u, "0xA8 SMCKeyDataV2");
static_assert(PIANO_SMC_WIRE_OFF_RESULT == 0x28u && PIANO_SMC_WIRE_OFF_DATA8 == 0x2au &&
              PIANO_SMC_WIRE_OFF_DATA32 == 0x2cu && PIANO_SMC_WIRE_OFF_BYTES == 0x30u,
              "SMCKeyData offsets");
static_assert(FEATURE_SW_SMC >= 0, "FEATURE_SW_SMC is declared");
int piano_smc_cxx_probe(void) {
    PianoSmcKeyData key = {};
    return (int)((UINT32)sizeof(key) + pianoSmcWireSizeValid(0x50u) +
                 pianoSmcWireSizeValid(0xA8u));
}
PROBE

HOST_TEST_BINS=(
    "applesmc_test:applesmc_test.cpp"
    "applesmc_xnu_test:applesmc_xnu_test.cpp:kernel"
)

piano_run_host_tests
