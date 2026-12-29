# `package/drivers/Usb/` — L3 USB0 driver (DWC3 device + xHCI host + bounded loan)

Authoritative design for the clean-room piano USB0 driver. One flat L3 module:
`libUsb.a` + `xnu/UsbXnu.cpp` (UsbService, matched on the `"xiaomi,piano-usb"` nub).
It depends only on L0–L2.5: `Common Contracts Qcom Board`.

The device is Xiaomi Pad 8 Pro (`piano`, SM8750). USB0 is a single DWC3 controller with
an M31 eUSB2 PHY and a QMP USB3/DP combo PHY; host mode is the same core switched to its
xHCI personality. The controller is shared with the boot firmware and the host-side port
role owner, so every "write" path is staged, gated and fail-closed.

## 1. Hardware truth table

Window indices are identical to the Bootstrap `piano-usb` PianoBoardNub (12 windows):

| # | Window | Base / size | Notes |
|---|--------|-------------|-------|
| 0 | DWC3 | `0x0A600000` / `0x100000` | xHCI regs below `0x8000`; global regs at `0xC100..`; QSCRATCH at `+0xF8800` |
| 1 | M31 eUSB2 PHY | `0x088E3000` / `0x1000` | byte registers, L1 init table |
| 2 | QMP combo PHY | `0x088E8000` / **`0x4000`** | DP_COM `+0x0000`, PCS `+0x1E00`, DP PHY `+0x3C00`, DP_POWER_DOWN `+0x3C18` |
| 3 | GCC | `0x00100000` / `0x1F4200` | USB30 GDSC `0x39004`, branches `0x39018/28/2C/64/68/6C/8C/90`, PHY GDSC `0x50018` |
| 4 | TCSR | **`0x0F204000`** / `0x4000` | page-aligned window; TCSRCC base is `0x0F204008` (+8) |
| 5 | Apps SMMU | `0x15000000` / `0x100000` | SID 0x40 stream guard |
| 6 | TLMM | `0x0F000000` / `0x1000000` | GPIO n cfg at `+0x100000 + n*0x1000`, io at `+4` |
| 7 | QUP1 SE3 | `0x00A8C000` / `0x4000` | never mapped (no I2C transaction is issued) |
| 8–11 | SPMI0 CORE / CNFG0 / OBSRVR / CHNLS | nub sizes | observer reads via `QcomBusArbiter`; EE0-gated writes via CNFG ownership |

Exact-offset rules enforced by this module (see `UsbHardware.h` comments):

* **TCSRCC bias.** The nub maps the window from `0x0F204000`; the USB2/USB3 clock
  references sit at window offsets **`0x2008` / `0x3008`** (`0x0F204008 + 0x2000/0x3000`).
  Stage 1 reads the raw window at `0x2008/0x3008`. The L1 `qcomUsbPhyClockInit` helper
  uses offsets `0x2000/0x3000`, so it is given a **+8-biased `QcomRegIo`**; the window
  base is never misrepresented as `0x0F204008`.
* **QMP window is 16 KiB.** `QCOM_SOC_USB0_QMP_DP_PHY_SIZE` (`0x3000`) is not a valid
  window length: DP PHY registers at `+0x3C00` need `0x4000`. The xnu wrapper requires
  at least `0x4000` and the survey/test use DP_POWER_DOWN `0x3C18` / DP_PHY_MODE `0x3C1C`.
* **DWC3 GSBUSCFG0 is `0xC100`, GCTL `0xC110`, GSTS `0xC118`, GSNPSID `0xC120`.** The
  L1 `QcomUsbHw.h` header uses the same Synopsys offsets. The driver's `ResetDeviceCore()`
  calls the L1 `qcomUsbDwc3Init()` (core soft reset + QSCRATCH defaults) and fails closed
  with `core-reset` when it returns non-OK; it then selects the device role and confirms
  it through GSTS.CURMOD. The L1 `qcomUsbDwc3Probe()` (GSNPSID `0xC120`) is authoritative
  for the core ID check.
* **Reserved GPIOs** `{36..39, 48..51, 74}` are refused by `usbGpioReadAllowed()` /
  `usb_read_gpio()` before any TLMM load. Orientation is GPIO 61 only.
* **PMIH0108 eUSB2 repeater** is SPMI SID 7, PPID `0x7FD`: status `0x08`, enable `0x46`,
  FORCE_EN_5 `0xE8` / FORCE_VAL_5 `0xED` bit 6 (19.2 MHz). Host mode forces both bits and
  releases them on the way back. Any refusal of that write (bus lock busy, no PPID,
  owner != EE0, readback mismatch) aborts the role switch before GCTL is touched.

## 2. Files

| File | Contents |
|------|----------|
| `UsbHardware.h` | window indices/min sizes, DWC3/QMP/GCC/TCSR/TLMM/SPMI offset constants, shared portable enums, survey structs, pure helpers |
| `UsbDwc3Device.{h,cpp}` | composite 2-port CDC-ACM descriptor builder, EP0 chapter 9 + CDC-ACM state machine, DWC3 event-ring parser, TX FIFO planner, EP0 watchdog/recovery, idle tiers |
| `UsbXhciHost.{h,cpp}` | xHCI register/arena layout, halt/HCRST/CNR, DCBAA/command/event ring/ERST setup, No-Op execution, PORTSC inspect/reset, Apple DMA readback gate, DWC3↔xHCI role switch, bounded loan state machine |
| `UsbDriver.{h,cpp}` | C ABI, stage machine, read-only survey, SMMU guard, L1 clock/PHY/device bring-up, host hooks, SPMI EE0 gate, loan orchestration |
| `xnu/UsbXnu.{h,cpp}` | `UsbService : IOService`, window mapping per stage, properties, `CROSS_PFN_*` handlers, timer |
| `tests/usb_test.cpp` | portable driver/core/xHCI/loan tests over a fake register/SPMI/xHCI model |
| `tests/usb_xnu_test.cpp` | lifecycle/PFN/property tests against `scripts/piano/mock_xnu` |
| `tests/run-host-tests.sh` | shared host-test template (`TOTAL_CHECKS`) |

## 3. Stage ladder (`FEATURE_SW_USB` = boot arg `piano-usb`, default 0)

| Stage | Enum | Behaviour |
|-------|------|-----------|
| 0 | `DRV_STAGE_INERT` | `init()` returns TRUE with **zero** ops access; "probe()" (XNU) returns `nullptr` with zero maps; XNU start refuses |
| 1 | `DRV_STAGE_SURVEY` | read-only survey (below); zero configuration stores (the SPMI observer read command is the only store, to the OBS CMD register) |
| 2 | `DRV_STAGE_INIT` (device "safe" stage) | Stage 1 + SMMU SID 0x40 guard + L1 clock/PHY/M31/core bring-up + portable device core. Host switching stays disabled |
| 3 | `DRV_STAGE_ACTIVE` | Stage 2 + role switch, xHCI host bring-up and the bounded host loan with ordered teardown |

`FEATURE_PARAM_USB_MODE` (0 device, 1 host, 2 drd) and `FEATURE_PARAM_USB_HANDOFF`
(0 locked, 1 allow loan) gate the Stage 3 loan. `FEATURE_PARAM_USB_MODE` never overrides
the observer: a lease always requires the witness rules in §7.

### Stage 1 gated loads (all read-only)

* GCC: USB30 GDSC `0x39004`, master/sleep/mock-UTMI/PHY aux/com-aux/pipe/CFG-NOC-AXI/
  AGGRE-AXI branches, PHY GDSC `0x50018`.
* TCSR: USB2/USB3 clock-ref slices at `0x2008/0x3008`.
* DWC3: `qcomUsbDwc3Probe()` (GSNPSID), GCTL, GSTS, DCTL, DSTS, GUSB2PHYCFG0,
  GUSB3PIPECTL0, QSCRATCH GENERAL/HS/SS, GHWPARAMS0/1/6/7, GVERSION.
* **xHCI capability** registers (CAPLENGTH, HCSPARAMS1/2/3, HCCPARAMS1/2, DBOFF, RTSOFF)
  only when USB30 GDSC `PWR_ON` and the master clock is running (`CLK_OFF == 0`).
* **xHCI operational/port** registers (USBCMD, USBSTS, PAGESIZE, CONFIG, PORTSC[])
  additionally only when `GCTL.PRTCAPDIR` is host or OTG and the capability gate held.
* **QMP** DP_COM/PCS/DP registers only when PHY GDSC `PWR_ON` and both PHY aux and
  com-aux clocks are running.
* TLMM GPIO 61 (guarded, see §1).
* SPMI: `QcomSpmiV7` discovery (PMIH REVID, charger subtype search, Type-C block PPID
  and repeater PPID `0x7FD`) under `QcomBusArbiter.spmiLock`, then stable observer reads
  with owner tag **`'USBC'`** (`QCOM_ARBITER_TAG('U','S','B','C')`) for repeater
  status/enable and the Type-C status block (`0x06..0x0B`). The survey never writes a
  PMIC register; the lock acquire is fail-closed (busy → no observer command).

Orientation witnesses: PMIC `MISC` (attached, bit 1 = CC2 → reverse) and GPIO 61
(high = reverse). Missing witnesses → unknown; conflicting witnesses → unknown plus
`orientationConflict`. Type-C attached + source mode → proposed HOST; attached + sink →
DEVICE; detach → NONE; no Type-C block → unknown.

## 4. SMMU SID 0x40 single-initializer guard

`RunSmmuGuard()` runs once per driver instance before any clock write:

1. `qcomAppsSmmuInit()` validates the SMMU-500 geometry (AArch64 stage 1, 4 KiB pages,
   1..128 SMRs/CBs, table pages, IAS bits).
2. Every valid SMR is scanned: any `(sid ^ 0x40) & ~mask & 0x7FFF == 0` is an
   overlapping stream → refuse (`smmu-overlap`, slot recorded). No SMR is modified.
3. Every context bank's `SCTLR.M` is read; a live firmware translation → refuse
   (`smmu-firmware-bank`, bank recorded). Free banks are counted; zero → refuse.
4. On success the module records `smmuClaimed` (single initializer for SID 0x40 until
   driver reset). Any failure is fatal to Stage 2 init and no GCC/DWC3 store is made.

The guard is read-only: it never installs a stream-match entry. With no page-table
allocator at this layer, the actual SMR/S2CR takeover (bypass bank) is deliberately not
programmed; the guard exists to prove the stream is unclaimed and to refuse live firmware
translations.

## 5. Stage 2 device core

* `qcomClkGdscSet(USB30 GDSC)` → `qcomUsbPhyClockInit` (TCSR refs, PHY GDSC, eight
  branches) → `qcomUsbM31Init` → `qcomUsbDwc3Probe` core-ID check → `ResetDeviceCore()`
  → L1 `qcomUsbDwc3Init()` (core soft reset at `GCTL 0xC110` + QSCRATCH defaults, return
  checked: failure → `deviceError = "core-reset"`) → GCTL.PRTCAPDIR = device and
  GSTS.CURMOD poll (`0xC118`) → `PrepareDeviceCore()`.
* PHY quirks: `GUSB2PHYCFG0.SUSPHY/ENBLSLPM` and `GUSB3PIPECTL0.SUSPHY` cleared.
* DCFG high-speed / 16 receive endpoints; DEVTEN 0 (polled; SPI 133 stays quiet).
* With a bound DMA arena: event ring at arena base (GEVNTADR, GEVNTSIZ with INTMASK,
  GEVNTCOUNT), then `DCTL.RUN_STOP`. Without an arena the core stays initialized but not
  running (`deviceDmaReady == FALSE`, `deviceHwRunning == FALSE`) — no untrusted address
  is ever programmed.
* Portable core (`UsbDwc3Device`):
  * Device descriptor (VID `0x1209`, PID `0x0001`, class `EF/02/01`, 64-byte EP0),
    qualifier, two-port composite configuration (141 bytes, 2 IADs, 4 interfaces, 6
    endpoints: per port notify IN `1+2p`, bulk OUT `2+2p`, bulk IN `0x80|(2+2p)`),
    high-speed 512-byte / full-speed 64-byte bulk MPS, type-7 other-speed variants, six
    fixed strings (no unit serial).
  * EP0: `GET_DESCRIPTOR` (device/config/string/qualifier/other-speed),
    `SET_ADDRESS` (applied only after a successful status stage), `SET_CONFIGURATION`
    (0/1), `GET_CONFIGURATION`, `GET_STATUS` (device/interface/endpoint),
    `SET/CLEAR_FEATURE` `ENDPOINT_HALT` only, `GET/SET_INTERFACE` alt 0,
    CDC-ACM `SET_LINE_CODING` (7-byte OUT), `GET_LINE_CODING`,
    `SET_CONTROL_LINE_STATE` (DTR/RTS/open), `SEND_BREAK`; unknown requests stall.
  * Event-ring parser: 16-byte events, device (`DEVT_*`) vs endpoint (`DEPEVT`) decode
    from dword 0, wrap at the ring size, pending-bytes clamp, `maxEvents` cap.
  * `usbPlanTxFifos`: `GTXFIFOSIZn` values from MDWIDTH/RAM depth, DWC31 15-bit depth.
  * Watchdog: arm → RESYNC (first timeout, `usbEp0Resync`) → SOFT_RESET (second,
    `usbEp0BusReset`; driver issues the core soft reset) → WEDGED (third; commands stop,
    only reset/recovery clears it). Progress clears the timeout count.
  * Idle tiers: busy (EP0 active / TX pending / activity < 200 ms) → 1 ms;
    configured+port open → 20 ms; configured → 50 ms; not configured → 250 ms
    (`no_host`).

## 6. Stage 3 role switch and xHCI host

`usbRoleSwitchToHost()` (strict order, every DWC3 store behind a fresh glue-clock read):

1. `glueClocked()` — USB30 GDSC `PWR_ON` + master/sleep/mock-UTMI/CFG-NOC/AGGRE branches
   running; else `glue-off` with **no store**.
2. `phyReady()` — PHY GDSC + aux/com-aux/pipe clocks; else `phy-off`.
3. QMP combo: `qcomUsbQmpComboInit(fourLane=FALSE, reverse = orientation)`: DP_COM mode
   DP|USB3, TYPEC lane select with reversal, reset release, PCS power/start, wait
   PHYSTATUS clear.
4. **EE0-gated repeater force** (SPMI lock + PPID `0x7FD` owner == EE0 + FORCE_EN_5/
   FORCE_VAL_5 bit 6 read-modify-write + readback). Refusal → `repeater-refused`, GCTL
   untouched, quiesce not called.
5. `gadgetQuiesce()` — `DCTL.RUN_STOP=0`, wait `DSTS.DEVCTRLHLT`.
6. QSCRATCH UTMI-as-PIPE (clock dis, select UTMI/PIPE + PIPE3 PHY status sw, clock on),
   each store gated and verified.
7. `GCTL.PRTCAPDIR = HOST` (plus DSBLCLKGTNG for DWC31 2.00a), readback, poll
   `GSTS.CURMOD == HOST`.

`usbRoleSwitchToDevice()` moves `GCTL.PRTCAPDIR` back to DEVICE, polls CURMOD, restores
the QSCRATCH mux, then releases the repeater force. A refused release is reported as
`repeater-restore` (the role has already moved; the caller must pin).

xHCI bring-up (`UsbXhciHost`): read capabilities (fail-closed on scratchpads, bad
CAPLENGTH/HCSPARAMS/DBOFF/RTSOFF, no 4 KiB page size, or 64-bit-only regime), halt,
HCRST + CNR poll, ring setup, start. Rings live in a caller-supplied 16 KiB page-aligned
arena: DCBAA page, 64-TRB command ring with a Link TRB, 256-event ring, ERST entry.
**All 64-bit registers are written low dword first, then high dword** (DCBAAP, CRCR,
ERSTBA, ERDP) — the driver contract tested by the write log.

No-Op: a No-Op command TRB (type 23, cycle 1, IOC) is written, a compiler barrier
(`__sync_synchronize`) precedes doorbell 0, and the Command Completion Event is verified
(type 33, completion code 1, command-TRB pointer match). ERDP is advanced with EHB on
every consumed event. A completion with a wrong code fails (`noop-failed`); no answer
times out (`noop-timeout`).

PORTSC: inspection decodes CCS/PED/PP/PLS/speed. A port reset writes
`(portsc & neutral) | PR` (PED is W1C and is **never** set), polls PR clear, then writes
only the change bits to clear them. Unconnected ports get no reset.

**Apple DMA readback gate** (`usbXhciAppleDmaReadback`): DCBAAP, ERSTBA and ERDP are
read back and must (a) equal the programmed bases (ERDP inside the event ring) and
(b) lie inside the 16 KiB identity DMA window. **CRCR is status-only**: xHCI 1.2 §5.4.5
Table 5-24 says CRCR[63:6] reads zero, so `CRCR == 0` is recorded (`crcrZero`) and is
never a failure. Failure strings: `apple-dma-dcbaap`, `apple-dma-erstba`,
`apple-dma-erdp`.

## 7. Bounded controller loan (pure state machine in `UsbXhciHost`)

States: `LOCKED` (handoff 0), `DEVICE`, `HOST`, `RETURNING`, `PINNED`.
Inputs: observer freshness, connected, role, alt-mode, port-event role loss, generation,
now. `BEGIN` is allowed only from `DEVICE`, with handoff allowed, mode != 0, fresh
observer, connected, role HOST, no alt mode and no newer port event dropping the role.
The budget defaults to 60 s and is clamped to 1 h; `deadline = now + budget` (µs).

`usbLoanEvaluate()` only acts in `HOST`: observer loss → OBSERVER_LOSS; unplug →
UNPLUG; role != HOST or alt mode or port-event role loss → ROLE_LOSS; `now >= deadline`
→ DEADLINE. Each starts the strict ordered teardown:

```
DEVICE_HALT -> HOST_STOP -> XHCI_RESET -> DEVICE_ROLE -> GADGET_RECLAIM
```

Steps must be confirmed in order. An out-of-order call returns FALSE and changes
nothing. **Any unconfirmed step pins the controller**: `pinned = TRUE`, state `PINNED`,
`loansPinned++`; no new loan can begin, `BeginHost`/`Abort` are no-ops, and only a driver
reset (next boot) clears it. A confirmed sequence returns to `DEVICE` (or `LOCKED` if
handoff is off) and increments `loansCompleted`. `usbLoanAbortHost()` exists only for a
host attempt that never quiesced or switched the controller (nothing to confirm): it
returns to `DEVICE` without pinning.

Driver integration (`UpdateLoan`/`ExecuteTeardown`): a fresh `UsbcConnectorSnapshot`
with `valid/connected/role == HOST` auto-starts the loan; a manual
`CROSS_PFN_USB_HANDOFF ACQUIRE` is an explicit witness (subject to a fresh snapshot that
explicitly says "device/unplugged" vetoing it) and holds until RELEASE or the deadline.
`UsbcPortEvent` generations at or above the snapshot generation are honoured: alt mode or
a mux other than `USBC_MUX_USB_ONLY` counts as role loss. Host failure after quiesce
starts the same teardown with `host-failure`; failure before quiesce aborts cleanly.

## 8. C ABI (`UsbDriver.h`)

`UsbOps` provides window-addressed `rd32/wr32`, optional `udelay`,
`nowContinuousUs` (absent → nominal 1 ms per poll) and `getDmaArena` (optional 16 KiB
page-aligned arena).

15 exports: `usb_init`, `usb_reset`, `usb_bind_ops`,
`usb_stage`, `usb_poll`, `usb_get_survey`, `usb_get_status`,
`usb_get_device`, `usb_get_host`, `usb_get_loan`,
`usb_read_gpio`, `usb_adsp_snapshot`, `usb_adsp_port_event`,
`usb_handoff_acquire`, `usb_handoff_release`.

`usb_poll()` runs the survey every poll (read-only), performs Stage 2 init once
(`deviceAttempted`), ticks the device watchdog/idle tier, and in Stage 3 advances the
loan. Its return value is Stage 1 survey validity, otherwise `deviceReady`.

## 9. XNU wrapper (`xnu/UsbXnu.*`)

* `probe()`: Stage 0 → `nullptr` with zero `mapDeviceMemoryWithIndex` calls; else
  `this` with score 1000.
* `start()`: pre-validates every window required by the stage (minimum sizes, including
  QMP `0x4000`) **before** creating mappings, then maps:
  * Stage 1: 8 windows — DWC3, QMP, GCC, TCSR, TLMM, SPMI CORE/CNFG/OBSRVR.
  * Stage 2/3: adds EUSB2, Apps SMMU, SPMI CHNLS → 11 maps. Window 7 (SE3) is never
    mapped (no I2C transaction).
  * Builds `UsbOps` (window bounds/alignment checked, volatile 32-bit accesses,
    `IODelay`), binds, calls `usb_init()`.
  * Stage ≥ 2 arms a 250 ms `IOTimerEventSource` on the work loop; the callback polls
    and re-arms. `registerService()` once.
* `stop()` / `free()`: cancel timer / detach from work loop, `usb_reset()`,
  `usb_bind_ops(nullptr)`, release every `IOMemoryMap`, clear `started_`.
  No `unregisterService()` and no `removeProperty()` are used (works with both real
  Kernel.framework headers and `scripts/piano/mock_xnu`).
* Properties (OSNumber 32-bit): required `UsbStage`, `UsbRole`,
  `UsbOrientation`, `UsbDwc3Known`, `UsbLoanState`, `UsbLoanPinned`;
  plus `UsbProbeOk`, `UsbDeviceReady`, `UsbSmmuOk`, `UsbHostReady`,
  `UsbHostFailed`, `UsbLoanEndReason`, `UsbLoanCompleted`,
  `UsbLoanPinnedCount`.
* `callPlatformFunction` (both overloads; OSSymbol delegates to the char* form):
  * `CROSS_PFN_USBC_SNAPSHOT` (`param1 = const UsbcConnectorSnapshot *`)
  * `CROSS_PFN_ADSP_PORT_EVENT` (`param1 = const UsbcPortEvent *`)
  * `CROSS_PFN_USB_HANDOFF` (`param1 = const UsbHandoffRequest *`, `param2` for
    QUERY result; actions QUERY / ACQUIRE / RELEASE; version 1)
  * Unknown names are delegated to `IOService`. Missing/invalid args →
    `kIOReturnBadArgument`; not started → `kIOReturnNotReady`; a refused acquire/release
    → `kIOReturnNotPermitted`.
* **DMA arena:** in host/mock builds (`DEBUGUTIL_HOSTED`) the service supplies its
  16 KiB page-aligned buffer as an identity arena so the portable xHCI path is
  exercisable; real kernel builds return "no arena" and the host loan fails closed
  (`no-dma-arena`) rather than programming an untrusted physical address.

## 10. Tests and verification

* `tests/usb_test.cpp` (654 checks): Stage 0 zero-access; Stage 1 survey and every gating
  combination; reserved GPIO guard (zero TLMM reads for the nine reserved pins); SPMI
  observer/EE0 behaviour; orientation witness conflicts; SMMU guard (overlap with and
  without masks, live firmware bank, malformed geometry, no clock writes on refusal);
  Stage 2 bring-up (corrected 0xC110/0xC118 offsets, L1 `qcomUsbDwc3Init()` failure
  fails closed with `core-reset`); descriptors, full EP0 chapter 9 + CDC-ACM sequence, event ring wrap,
  TX FIFO plan, watchdog escalation, idle tiers; xHCI halt/reset/rings (64-bit lo-hi
  order)/No-Op success-failure-timeout/PORTSC (no PED write)/Apple gate incl. `CRCR == 0`;
  role switch happy paths + glue/PHY/repeater/quiesce refusals; loan machine (all end
  reasons, deadline, budget clamp, ordering, pin, abort); Stage 3 driver integration:
  successful manual loan then unconfirmed `DEVICE_ROLE` teardown pins for the rest of
  the boot, and snapshot-driven auto-loan with clean unplug/role-loss teardowns.
* `tests/usb_xnu_test.cpp` (132 checks): Stage 0 zero maps; Stage 1 8 maps, properties,
  read-only window checksums, missing/undersized-window pre-validation (QMP 0x3000
  refused); Stage 2 11 maps + timer arm/fire/re-arm + properties + short EUSB2 refused;
  Stage 3 start, both PFN overloads (snapshot/port event/handoff QUERY/ACQUIRE/RELEASE),
  argument validation, unknown PFN delegation, locked-handoff acquire refusal, clean
  stop/free.
* `TOTAL_CHECKS: 786`.

Required commands (from the device repo root):

```sh
make -f scripts/piano/piano.mk Usb
bash package/drivers/Usb/tests/run-host-tests.sh
bash scripts/check-device.sh --only Usb --full
```

## 11. Known limits (kept honest)

* The hardware event-ring / EP0 TRB programming of the DWC3 is not issued by this
  module; the device core is a portable protocol implementation bound to the L1 bring-up.
  Hardware EP0 scheduling and the real DMA-backed gadget data path are future work.
* The SMMU guard is read-only: it proves SID 0x40 is unclaimed and refuses live firmware
  translations, but does not install a bypass stream-match entry (no page-table
  allocator at this layer).
* Production XNU builds have no DMA-arena allocator yet: Stage 3 host loans fail closed
  with `no-dma-arena`. Host-mode success is exercised against the portable xHCI model in
  host tests.
* `nowContinuousUs` is not supplied by the XNU wrapper; the driver advances a nominal
  1 ms per poll so loan deadlines still bound the lease, but wall-clock precision is
  approximate until a real continuous clock is bound.
