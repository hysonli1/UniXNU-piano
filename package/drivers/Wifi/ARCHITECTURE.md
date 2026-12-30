<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# package/drivers/Wifi — L3 WCN7860 Wi-Fi driver (Batch 3B)

## 1. Purpose and scope

Clean-room L3 driver for the Qualcomm **WCN7860** Wi-Fi endpoint (PCI `17cb:110e`) on
SM8750 PCIe0 of the Xiaomi Pad 8 Pro. It binds the `"xiaomi,piano-wifi"` `BoardNub`
(16 windows, indices `0..15` registered in `package/services/Bootstrap/BootstrapDevices.def`),
brings up the PCIe0 root complex / QMP PHY / endpoint link through the L1 `QcomPcieRc`,
`QcomAppsSmmu` and `QcomBusArbiter` APIs, boots the endpoint firmware over MHI from a
runtime-supplied `image/peach/amss20.bin`, and drives a host-testable QMI/CE/WMI passive
scan + association state machine.

The firmware image is **never** stored in this repository: stage 3 reads it through an
injected reader callback and verifies it against a caller-supplied SHA-256 with the L0
`sha256_*` implementation. No proprietary blob, MAC or key is present in the tree or logs.

- `build.mk`: `DEPS := Common Contracts Qcom Board`, `PROBE_TYPES := cxx,c`,
  `SRCS := WifiLinkModel.cpp WifiDriver.cpp`, `KERNEL_SRCS := xnu/WifiXnu.cpp`,
  15 explicit `wifi_*` `EXPORTS`. No `HOST_ONLY_SRCS` / `DEBUG_SHELL_SRCS` / `BRINGUP_SRCS`,
  no `weak_import`, no static constructors, no heap, no floating point.
- `WifiHardware.h` — pure data (window table, GCC/TCSR/TLMM/SMMU/PMIC/MHI/BHI facts).
- `WifiLinkModel.{h,cpp}` — freestanding arena + firmware verify/load, MHI/BHI/BHIe state
  machine, MHI context arrays, CE ring model, QMI/WMI scan/association state machine.
- `WifiDriver.{h,cpp}` — staged bring-up, fail-closed teardown, C ABI.
- `xnu/WifiXnu.{h,cpp}` — `WifiService : IOService` wrapper (real macOS SDK and
  `scripts/piano/mock_xnu`).
- `tests/` — `wifi_test.cpp` (portable), `wifi_xnu_test.cpp` (kernel wrapper against the
  mock), shared register-file fake `wifi_fake.h`, `run-host-tests.sh`.

No L3/L4 cross-module `#include`: only `types.h`, L0–L2.5 headers (`BootArgsContract.h`,
`CrossDriverContract.h`, `fs/Sha256.h`, `pcie/QcomPcieRc.h`, `smmu/QcomAppsSmmu.h`,
`arbiter/QcomBusArbiter.h`, `spmi/QcomSpmiV7.h`, `rpmh/QcomRpmh.h`, `clk/QcomClk.h`,
Board maps) and the module's own headers.

## 2. Hardware facts (`WifiHardware.h`)

| Window | Base / size | Use |
|---|---|---|
| 0 PARF | `0x01C00000` + `0x3000` | root complex, LTSSM, BDF-to-SID |
| 1 PHY | `0x01C06000` + `0x2000` | QMP Gen3x2 v7 PCS |
| 2 DM core | `0x40000000` + `0x0F1D` | DBI register block |
| 3 ELBI | `0x40000F20` + `0xA8` | (mapped at stage 2, not touched yet) |
| 4 iATU | `0x40001000` + `0x1000` | outbound windows 0 (CFG0) and 1 (MEM) |
| 5 CONF | `0x40100000` + `0x100000` | endpoint config space |
| 6 MEM | `0x40300000` + `0x03D00000` | 32-bit CPU→PCI memory window, BAR0 / MHI |
| 7 GCC | `0x00100000` + `0x1F4200` | GDSCs, BCRs, votes, RCGs, pipe mux |
| 8 TCSR | `0x0F204000` + `0x4000` | `tcsr_pcie_0_clkref_en` at `0x0F204008` (offset 8) |
| 9 TLMM | `0x0F000000` + `0x202000` | GPIO 16/18/102/103/104 |
| 10 Apps SMMU | `0x15000000` + `0x100000` | streams `0x1400` / `0x1401` |
| 11 cmd-db | `0x81C60000` + `0x20000` | VRM resource lookup |
| 12 Apps RSC DRV2 | `0x16520000` + `0x10000` | RPMh TCS (offset `0xD00`, stride `0x2A0`) |
| 13 SPMI0 CORE | `0x0C400000` + `0x3000` | APID map / probe |
| 14 SPMI0 CNFG0 | `0x0C42D000` + `0x4000` | EE ownership |
| 15 SPMI0 OBSRVR | `0x0C440000` + `0x80000` | read-only observer channel |

Key values: endpoint `17cb:110e` (requester `0x0100`, root port `0x0000`); GCC
`PCIE0_GDSC 0x6B004`, `PCIE0_PHY_GDSC 0x6C000`, collapse `0x5214C` (bits 0 and 2),
BCRs `0x6B000`/`0x6C01C` (assert bit 0), vote registers `0x52008` (bits `0x7F`) /
`0x52000` (bits `0x00581800`), RCGs `0x6B084` (aux, TCXO) / `0x6B068` (rchng, 100 MHz) /
`0x6B080` (pipe mux, 0 = PHY, 2 = TCXO); TLMM pins `WLAN_EN=16`, `SW_CTRL=18`,
`PERST#=102`, `CLKREQ#=103` (function 1), `WAKE#=104`; SMMU streams `0x1400` (root port)
and `0x1401` (endpoint).

### PMU rails

Six **voted** WCN7860 PMU RPMh rails (mode 7 = NPM, voltage = low end of the board DT range,
enable = 1; one RPMh transaction per rail under the DRV-2 lock):

| # | supply | cmd-db | range (mV) | vote (mV) |
|---|---|---|---|---|
| 0 | pmu vddio | `ldof3` | 1800..1800 | 1800 |
| 1 | pmu vddio1p2 | `ldof2` | 1200..1200 | 1200 |
| 2 | pmu vddaon | `smpf5` | 876..1000 | 876 |
| 3 | pmu vdddig | `smpd4` | 876..1036 | 876 |
| 4 | pmu vddrfa1p2 | `smpi7` | 1312..1340 | 1312 |
| 5 | pmu vddrfa1p8 | `smpg3` | 1864..2000 | 1864 |

Two **read-only** PHY LDOs (`ldof1` 880 mV = UFS refgen, `ldog3` 1200 mV = UFS/DSI PHY PLL)
are surveyed but **never** voted, enabled or disabled: they are shared with other
subsystems. The driver's rail code only ever iterates indices `0..5`.

## 3. Stage ladder (`FEATURE_SW_WIFI`, boot arg `piano-wifi`)

| Stage | Core | XNU wrapper |
|---|---|---|
| 0 INERT | `wifi_init()` returns TRUE with zero ops/MMIO; `wifi_poll()`/`wifi_teardown()` FALSE | `probe()` nullptr, `start()` false, 0 `mapDeviceMemoryWithIndex()` |
| 1 SURVEY | `RunSurvey()`: read-only loads only. GCC state, TCSR, TLMM pins, PARF/PHY/DBI **gated** on the power-domain/clock/refclk state, SMMU IDR/SMR/S2CR, SPMI probe + 8 rails through the observer channel (the only stores are the observer read commands), cmd-db lookup | maps 12 survey windows, registers, publishes properties, no timer |
| 2 INIT | Stage 1 + `Bringup()` (below) | maps all 16 windows, runs bring-up, arms the 250 ms timer |
| 3 ACTIVE | Stage 2 + `RunLink()` (MHI boot + link model), `wifi_poll()` advances MHI/link | same maps + timer polls the link |

### Stage 2 sequence (`Bringup`)

1. `qcomArbiterWcnAcquire(QCOM_WCN_CLIENT_WIFI)` (refcount). On 0→1:
   `qcomRpmhRscProbe`/`qcomRpmhLayout` on DRV-2, cmd-db VRM lookup, six rail votes via
   `qcomArbiterRpmhSend` (mode 7, voltage, enable), PMIC readback before/after.
2. `PERST#` low, `CLKREQ#` to its PCIe function; `WLAN_EN` low 150 ms → high → 50 ms.
3. GCC: GDSC collapse bits 0/2 cleared under the shared GCC vote lock, poll `PWR_ON`;
   aux/rchng RCGs + update, pipe mux parked on TCXO; branch votes via
   `qcomArbiterGccVoteSet` (`0x52008`, `0x52000`); TCSR refclk gate; BCRs pulsed.
4. PARF set-up (root complex, PHY test power-down off, DBI/iATU bases, slave space,
   PM/AXI bits). L1 `qcomPcieProbe`.
5. Root port: bus numbers `0/1/1`, 32-bit memory window base/limit, closed I/O and
   prefetchable windows, command memory+master, target link speed from
   `FEATURE_PARAM_WIFI_GEN` (default **2** = Gen2 cap; `piano-wifi-gen=3` requests Gen3).
6. L1 `qcomPciePhyInit` (QMP v7 PCS: reset release, power-down 3, start 3, PHYSTATUS
   clear), pipe mux → PHY.
7. BDF-to-SID: table cleared, bypass bit clear, requester `0x0100` → stream `0x1401`
   entry at `hash(0x100)` (CRC-8 poly 0x07).
8. `PERST#` released at least 100 ms after it went low; L1 `qcomPcieWaitLink` (LTSSM
   enable, L0 / PORT_DEBUG1.LINK_UP).
9. iATU region 0 = CFG0 to bus 1 dev 0, poll endpoint ID `17cb:110e`; iATU region 1 =
   MEM window; BAR0 size probe/placement inside the 32-bit window; endpoint command
   memory+master.
10. Apps SMMU stream `0x1401` bypass: `qcomAppsSmmuInit`, scan all SMRs (refuse a
    protected overlapping match; keep an existing exact bypass/VA64 bypass bank), pick a
    free context bank not referenced by another translating SMR and with SCTLR.M=0,
    program SCTLR=0, CBA2R=VA64, CBAR=0x10000, S2CR=bank, SMR=valid|0x1401, per-context
    TLBIALL/TLBSYNC poll. The slot/bank are recorded; teardown restores the original
    SMR/S2CR (or clears/faults a new one).

### Fail-closed teardown (`wifi_teardown()`)

Idempotent. Before any hardware write it is a no-op (`hwOwned`/`railsAcquired` false).
Otherwise it restores the SMMU entry, drives `PERST#` low and `WLAN_EN` low, asserts both
PCIe0 BCRs, sets both GDSC collapse bits (under the GCC vote lock), calls
`qcomArbiterWcnRelease(QCOM_WCN_CLIENT_WIFI)` and — only when the last client leaves and
this driver enabled them — sends enable=0 to the six voted rails. The two shared PHY LDOs
are never touched. Any bring-up or link failure calls the same path.

### `wifi_reset()` contract

Pure software reset: zeroes all driver state and sets stage INERT. It performs **no MMIO**
and does **not** release rails or change pins. Callers must call `wifi_teardown()` first
for hardware safe-off (the XNU wrapper does `wifi_teardown()` then `wifi_bind_ops(nullptr)`
in `stop()`/`free()`).

## 4. Stage 3 link model (`WifiLinkModel`)

- **Arena** (`wifiArenaInit`/`wifiArenaAlloc`): bump allocator over a caller-supplied
  contiguous DMA window; every allocation aligned to its own size rounded up to a power of
  two (≥ 64 B; page-aligned from 4 KiB) and zeroed.
- **Firmware**: `wifiFirmwareInspect` (size + ELF magic at 512 KiB → split vs single
  image), `wifiFirmwareVerify` (streaming SHA-256 with `sha256_*`, constant-time compare),
  `wifiFirmwareLoad` (SBL over BHI, 512 KiB segment table over BHIe, both in the arena).
  Image is `image/peach/amss20.bin`, read only at run time.
- **MHI/BHI/BHIe** (`WifiMhiModel`): idle → resetting → SBL loading → wait READY →
  need contexts → wait SBL → image loading → wait mission → done/failed. BHI status clear
  and error words, READY/M0 state transitions, BHIe vector status sequence check,
  system-error/RDDM/not-PBL failures, owner timeout. `WifiMhiContexts` lays out the 32 KiB
  context block (channel contexts @0, event contexts @0x2000, command context @0x3000,
  rings @0x4000 aligned to their own length) and programs the CCABAP/ECABAP/CRCBAP,
  control/data base+limit, CFG event-ring count and ERDB doorbells.
- **QMI/CE/WMI state machine** (`WifiLinkModel`): offline → MHI boot → MHI ready → ready
  → scanning → associating → associated / failed. Requests are 32-byte little-endian
  envelopes (magic `WIFI`, version 1, op, seq, arg) queued in a 16-element CE descriptor
  ring; firmware events are decoded from the same envelope (`QMI_READY`, `SCAN_DONE` with
  up to 16 60-byte entries, `ASSOC_DONE`, `DISCONNECTED`, `ERROR`). Sequence mismatch,
  wrong state and malformed envelopes are refused; scan/association deadlines time out to
  READY with `WIFI_LINK_ERR_TIMEOUT`. No SSID/BSSID is logged or published.

**Honest limits**: this is a host-tested *model*. The message envelope, CE rings and QMI/WMI
opcodes are model-level, not a verified WCN7860 firmware wire protocol; the PHY sequence is
the L1 `qcomPciePhyInit` PCS sequence, not the vendor 128-write table; no on-device evidence
exists yet (see §7).

## 5. XNU wrapper (`xnu/WifiXnu`)

- `WifiService : IOService`; `probe()` refuses stage 0 and any provider that is not the
  16-window `"xiaomi,piano-wifi"` nub (window lengths ≥ `WifiHardware.h` minima) with zero
  `mapDeviceMemoryWithIndex()` calls; `start()` maps the 12 survey windows (stage 1) or
  all 16 (stage 2/3), calls `wifi_bind_ops`/`wifi_init`, arms a 250 ms `IOTimerEventSource`
  from stage 2, publishes properties, `registerService()` (return value ignored, no
  `unregisterService()`).
- `stop()`/`free()`: timer cancelled/removed, `wifi_teardown()`, `wifi_bind_ops(nullptr)`,
  all maps released.
- Properties: `WifiStage`, `WifiGen`, `WifiBringupOk`, `WifiEndpointOk/Id`,
  `WifiBarAddress/Bytes`, `WifiSmmuBypassOk`, `WifiRailsVoted`, `WifiMhiPhase/Error`,
  `WifiLinkPhase/Error`, `WifiScanCount`, `WifiAssociated`, `WifiAid/Channel/Band`,
  `WifiPollCount`, `WifiSurveyRuns`, `WifiTeardowns`, `WifiError`, and the cross-driver
  contract property `CROSS_PROP_WIFI_ASSOCIATED` (`"piano-wifi-associated"`, 0/1).
- On the false→true associated transition it calls
  `provider->callPlatformFunction(CROSS_PFN_NULLETH_STAND_DOWN, …)`; if the provider does
  not service it, it tries the provider's parent once. Repeated polls do not call again
  until the link disconnects and re-associates.
- Test/integration seams: `setFirmwareSource()` (reader callbacks + expected SHA-256),
  `setDmaArena()` (override; a 256 KiB host arena exists under `DEBUGUTIL_HOSTED`),
  `setPlatformOpsOverride()` (bind alternate `WifiOps`; windows are still validated and
  mapped).

## 6. Host tests (measured, host only)

`bash package/drivers/Wifi/tests/run-host-tests.sh`:
- C11 and C++20 header probes (`-Wall -Wextra -Werror`).
- freestanding `-O2` production compile with `-Wframe-larger-than=2048`,
  `-mgeneral-regs-only`; archive gate: 0 static constructors, 15 `wifi_*` exports, no
  `weak_import`; kernel wrapper compiled with 0 static constructors.
- ASan/UBSan `wifi_test` (849 checks) and `wifi_xnu_test` (151 checks) → **TOTAL_CHECKS: 1000**.
  Coverage: stage 0 zero MMIO; stage 1 read-only/gating/SPMI/cmd-db/SMMU/GPIO guard;
  stage 2 rails/pins/GCC/PHY/LTSSM/BDF-SID/iATU/BAR0/endpoint/SMMU bypass; teardown and
  re-init; SMMU/endpoint/firmware-hash fail-closed paths; stage 3 split-firmware MHI boot,
  QMI ready, passive scan, association, disconnect, scan timeout; direct model unit checks;
  XNU stage 0/1/2/3 mapping counts, timer, properties, stand-down (provider and parent
  fallback), stop/free cleanup.

## 7. Evidence status and next steps

- **measured (host)**: all checks above pass; `check-modules.py` clean for this module;
  `WifiXnu.cpp` passes a real macOS SDK `Kernel.framework` syntax check.
- **not yet on device**: no hardware boot, PCIe link, firmware load, scan or association
  has been observed. Next steps: run stage 1 on the tablet and compare the survey with the
  stock DT; then stage 2 and inspect LTSSM/endpoint/BAR0/SMMU; then integrate a FAT-backed
  firmware reader + stock SHA-256, run stage 3 and capture MHI phase transitions; replace
  the model envelope with the verified WCN7860 QMI/WMI wire format; add the vendor QMP v7
  PHY sequence once its tables are verified.
