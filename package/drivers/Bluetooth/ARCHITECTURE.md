# Bluetooth (L3) — WCN7860 Bluetooth over QUP2 SE6 / UART14

L3 clean-room driver for the WCN7860 "peach" Bluetooth side of Xiaomi Pad 8 Pro
(`piano`, SM8750). It matches the software-published BoardNub `xiaomi,piano-bluetooth`
with **11 windows** (registered in `package/services/Bootstrap/BootstrapDevices.def`).
No code is copied from any GPL source; hardware facts come from the stock DT/DTBO,
the SM8750 GCC/PMIC/SPMI register descriptions and the board truth tables, and the
QCA wire protocol is implemented from its opcode/reply layout.

## Hardware facts (`BtHardware.h`)

| Item | Value |
| --- | --- |
| SE | QUP2 SE6 = `qupv3_se14_4uart`, base `0x00898000`, 0x4000, GIC SPI 461 → INTID 493 |
| SMMU | Apps SMMU stream `0x423` (`BOARD_SMMU_SID_QUPV3_2`) |
| GCC vote | one set-only word at `0x52010`; bits core `0`, s-ahb `1`, m-ahb `2`, core2x `3`, s6 `10` (`0x40F`) |
| Branches | m-ahb `0x23298`, s-ahb `0x2329C`, core `0x232A0`, core2x `0x232B4`, s6 `0x1E76C` |
| SE6 RCG | `0x1E77C`; CFG/M/N/D/DFS at +0x04/+0x08/+0x0C/+0x10/+0x14; 16-rate table incl. **7372800 Hz** (115200 × 16 ÷ 4) and **51200000 Hz** (3.2 Mbaud × 16); 8 DFS levels |
| TLMM | UART pins CTS 24, RTS 25, TX 26, RX 27 (function 1, 2 mA); **WLAN_EN 16** and **SW_CTRL 18** read-only |
| BT_EN | PM8550VE "f" GPIO3 → SPMI SID 5, page 0x8A, PPID **0x58A**; PGPIO TYPE 0x04 / SUBTYPE 0x05 / STATUS1 0x08 / RT_STS 0x10 / MODE 0x40 / VIN 0x41 / PULL 0x42 / DIG_IN 0x43 / OUT_SRC 0x44 / DIG_OUT 0x45 / EN 0x46 |
| Rails | six shared PMU rails voted over the AOP cmd-db + APPS RSC DRV-2: `ldof3`, `ldof2`, `smpf5`, `smpd4`, `smpi7`, `smpg3` |

BoardNub window order (also `bt::Window`): 0 SE14 UART, 1 QUP2 wrapper, 2 GCC, 3 TLMM,
4 Apps SMMU, 5 cmd-db, 6 RSC DRV-2, 7 SPMI CORE, 8 SPMI0 CNFG, 9 SPMI OBSRVR,
10 SPMI CHNLS. This order is load-bearing and asserted by the build probes.

## Files

| File | Responsibility |
| --- | --- |
| `BtHardware.h` | facts only: constants, GCC/RCG/DFS tables, pins, PGPIO offsets, SMMU + rail facts, pure gates |
| `BtProtocol.{h,cpp}` | HCI H4 encoders + incremental bounded decoder (IBS, resync, max frame), HCI event views, QCA EDL opcodes/reply parsers, baud codes, firmware names, download plan, NVM tag patch, BD_ADDR validate/derive, QCA set-up state machine |
| `BtDriver.{h,cpp}` | staged driver C ABI over `BtOps` (11-window access + injected reader/address source), reusing L1 `QcomGeniUart`, `QcomSpmiV7`, `QcomBusArbiter`, `QcomClk`, `QcomRpmh` |
| `xnu/BtXnu.{h,cpp}` | `BluetoothService : IOService`; maps the BoardNub windows, binds `BtOps`, runs `bt_init`, publishes properties, creates no maps at stage 0 |
| `tests/` | `bt_fake_board.h` board model; `bt_test.cpp` protocol/driver suite; `bt_xnu_test.cpp` wrapper suite against `mock_xnu` |

## Stage ladder

Selected by `FEATURE_SW_BT` (`piano-bt=0..3`, default 0). Params: `FEATURE_PARAM_BT_BAUD`
(`piano-bt-baud`, default 3200000, range 115200..3200000).

- **0 INERT** — `bt_init()` returns TRUE immediately. Zero `BtOps` calls, zero MMIO, zero
  maps. `BluetoothService::probe()` returns `nullptr` before calling
  `mapDeviceMemoryWithIndex()`.
- **1 SURVEY** — strictly read-only. Reads the GCC vote word, five branch CBCRs, SE6 RCG/DFS,
  QUP wrapper version, SE6 FW revision (protocol only), six TLMM pins, Apps SMMU
  IDR/SMR/S2CR for stream 0x423, SPMI v7 version/count, the BT_EN APID/owner, and the ten
  PGPIO registers through the SPMI **observer** channel. It never reads a UART FIFO window
  (neither status nor data); the only bus store is the observer read command register.
  `valid` requires v7, BT_EN found and owned by EE0, TYPE=0x10 and SUBTYPE 0x10..0x15.
- **2 INIT** — survey valid → acquire `QCOM_WCN_CLIENT_BT` (if it is the first WCN client,
  vote the six rails over RPMh: voltage set point, enable, NPM mode), GCC vote word + five
  branch enables, configure the four UART pins, drive BT_EN through the gated PGPIO writes
  (100 ms low first if it was high, then 50 ms power-up wait), program the SE6 clock for
  115200 Hz with the 7.3728 MHz RCG entry (or a DFS level), and run the 115200 8N1 RTS/CTS
  internal loopback self-test. UART is left configured and idle.
- **3 ACTIVE** — stage 2 plus the QCA state machine (`BtProtocol.cpp`): HCI_Reset (a timeout
  is noted, not fatal), EDL version, WCN7860 peripheral baud frame, flow-control off,
  vendor baud command, host baud change (bounded selection ≤ requested), version verify,
  rampatch + NVM download from the injected runtime reader (`image/gngbtfw20.mbn`,
  `image/gngbtnv20.b*`), logging off, reset, build info, Read BD_ADDR + write/verify plan,
  reset, local version and address survival check. `FEATURE_PARAM_BT_BAUD` is clamped to a
  supported baud code ≤ the requested value (3200000/1000000/…; unsupported 200000 stays at
  115200).

Any stage 2/3 failure tears the radio down and reverts to INERT (the failed survey and the
last QCA step/error remain queryable). `bt_reset()` is idempotent, ordered teardown
(pre-shutdown when a controller is up, BT_EN low, WCN client release, rails withdrawn when
this client was the last owner), never clears shared GCC vote bits, and does zero bus access
when nothing is held. `bt_sleep()` performs the same teardown and remembers the sleep;
`bt_wake()` runs `bt_init()` again (survey + ladder).

## Reuse of L1

- **QcomGeniUart** for FIFO-mode configure (`qcom_geni_uart_configure`), polled `putc` and
  `flush`. Byte-level RX is unpacked from the 4-byte FIFO words (`RX_FIFO_STATUS` word count,
  `RX_FIFO_LAST` valid-byte field) because the L1 single-byte `getc` consumes one whole word
  per byte.
- **QcomSpmiV7** for `qcomSpmiProbe` / `qcomSpmiFindPpid` / observer reads (`qcomSpmiRead8`)
  and the gated write (`qcomSpmiWrite8`). The adapter maps only the CHNLS and OBSRVR windows
  for stores; CORE/CNFG stores are refused by construction.
- **QcomBusArbiter** for `QCOM_WCN_CLIENT_BT` refcount, `spmiLock`, `gccLock`
  (`qcomArbiterGccVoteSet`) and `rpmhLock` (`qcomArbiterRpmhSend`).
- **QcomClk / QcomRpmh** for branch enable polling, RSC probe/layout and cmd-db parsing
  (the driver replays one mapped cmd-db entry through `qcomRpmhCmdDbParse`).

## Defense-in-depth write gates

- `bt_spmi_write_allowed(ppid, reg, apidOwner)` admits **only** PPID `0x58A`, PGPIO registers
  `{0x41,0x42,0x40,0x44,0x46}` and APID owner EE 0. Every BT_EN store goes through it *and*
  through `qcomSpmiWrite8`, which re-checks the CNFG ownership table. Non-EE0 owners, other
  PPIDs and all other registers are refused and counted (`blockedWrites`).
- `bt_gpio_write_allowed(gpio)` admits **only** TLMM 24..27. **TLMM 16 (WLAN_EN) and TLMM 18
  (SW_CTRL) are never writable by this driver** — not by configuration, not at sleep and not
  on reset; the tests assert both gates and zero writes to those pads across the full ladder,
  sleep, wake and teardown.
- SPMI adapter refuses stores to CORE and CNFG; only the CHNLS write channel and the
  observer command are reachable.

## BD_ADDR privacy

`bt::addressValid()` rejects multicast, all-zero and all-ones addresses.
`bt::addressDeriveLocal()` is FNV-1a 64 over the domain `"unixnu-bluetooth"` + seed; byte 0
is forced unicast + locally administered. A private address or chip seed may be supplied by
the injected `BtAddressSource`; otherwise a fixed non-secret domain seed is used for the
fallback. The target address lives only in `QcaState` (stack-free static state), is scrubbed
when set-up completes, and is never copied into `BtStatus`/`BtSurvey`, formatted into a log,
or published as an IORegistry property. The tests scan the log buffer for raw, hex and
colon-separated forms (both byte orders) and scan the status/survey snapshots for the raw
bytes.

## Firmware and the runtime reader

No firmware blob is in this repository. Stage 3 reads the tablet's `bluetooth_a` `image/`
directory (`gngbtfw20.mbn`, `gngbtnv20.b<board>` or `gngbtnv20.bin`) only through the injected
`BtFirmwareReader`. `BluetoothService` exposes `setFirmwareSource()` (plus
`setAddressSource()` / `setOpsOverride()` test seams) for the integration that supplies the
runtime reader. Without a reader stage 3 fails closed, the service does not reach ACTIVE and
`piano-bt-ready` stays 0 — no proprietary data is ever bundled.

## XNU wrapper (`BluetoothService`)

- `probe()`: returns `nullptr` at stage 0 with zero maps; otherwise score 1000.
- `start()`: maps 8 read-only windows at stage 1 and all 11 at stage 2/3 (minimum sizes from
  `BtHardware.h`), binds `BtOps`, runs `bt_init()`, publishes `piano-bt-ready`
  (`CROSS_PROP_BT_READY`) plus stage/status/clock/baud/address-kind properties, then calls
  `registerService()` (return value ignored, no `unregisterService()`).
- `stop()`/`free()`: `bt_reset()`, unbind ops, release all maps.
- `sleepRadio()` / `wakeRadio()` republish the ready property after the driver transitions.
- Never publishes or logs BD_ADDR bytes.
- Compiles against real `Kernel.framework` headers (`-DKERNEL -DKERNEL_PRIVATE`, IOLib
  included) and against `scripts/piano/mock_xnu`.

## Verification

`tests/run-host-tests.sh` sources `scripts/piano/host-test-common.sh`: C11/C++20 probes
(11 windows, vote word, branch CBCRs, RCG table, PPID, gates), freestanding archive gate
(zero static constructors, 11 exported `bt_*` symbols, no `weak_import`), kernel-wrapper
production compile, then two ASan/UBSan binaries:

- `bt_test` — H4 codec (incremental, IBS, resync, oversized, ACL), QCA replies, baud
  selection, names/plans/NVM patch, address validation/derivation, gates (non-0x58A PPID,
  non-allowed PGPIO registers, non-EE0 owner, WLAN_EN/SW_CTRL), full stage ladder 0..3
  against `FakeBoard`, shared rails with Wi-Fi, loopback/silent-controller failure paths,
  bounded baud upgrade, sleep/wake/reset teardown, BD_ADDR never in logs/status/survey.
- `bt_xnu_test` — stage 0 zero maps, stage 1 eight-window survey through mapped memory and
  published properties, stage 3 through an injected `BtOps` (ready property, sleep/wake),
  and the fail-closed stage 3 without a firmware reader.
