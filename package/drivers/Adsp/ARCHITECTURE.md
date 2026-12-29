# package/drivers/Adsp (L3)

Clean-room ADSP (LPASS) subsystem driver for Xiaomi Pad 8 Pro (`piano`, SM8750 `"sun"`,
OS4.0.5.0). Reuses L1 `Qcom` IPC/PAS/RPMh primitives, L2 `Board/PasMap.h`, and L2.5
`Contracts` (`AdspContract.h`, `BootArgsContract.h`, `CrossDriverContract.h`,
`TimeContract.h`).

- `AdspQrtr.{h,cpp}` — portable QRTR v1 router (`HELLO`/`BYE`/`NEW_SERVER`/`DEL_SERVER`/
  `DEL_CLIENT`/`DATA`/deferred `RESUME_TX` retried on `poll()`), QMI 7-byte header + TLV
  codec, Service Locator (`0x40`, `GET_DOMAIN_LIST 0x21`) serving `charger_pd`,
  `audio_pd`, `sensor_pd`, `root_pd`, `cdsp`, and `modem`, plus the 8-slot client port
  broker implementing `QrtrServerInfo` with monotonic non-reused port numbers (`>= 16`),
  reserved router queue share (`4` slots), and immediate callback suppression on close.
- `AdspPmicGlink.{h,cpp}` — portable PMIC GLINK AltMode (`0x800C`, opcode `0x16`)
  decoder with explicit `portDone()` acknowledgement gate, truthful UCSI connector status
  decoder (`0x800B` authoritative owner + strict `0x800A` compat alias on `0x11`/`0x13`
  only), and Charger PD ServReg (`QMI 0x42`, instance `74`, `"msm/adsp/charger_pd"`)
  tracking `ADSP_CHARGER_PD_UP` (`0x1FFFFFFF`) and `chargerGeneration`.
- `AdspDriver.{h,cpp}` — 20-step bring-up state machine honoring `piano-adsp-stop=N`,
  write-gated read-only Stage 1 survey, PAS 36 + PAS 1 loader checking
  `unmappedBeforeAuth == TRUE`, `HANDOVER` RPMh proxy vote drop, 6-slot `QcomGlink`
  management (`IPCRTR`, `PMIC_RTR_ADSP_APPS`, 4 client slots), fail-closed fatal latch
  (SMEM item `423`, no auto-restart), sleep enter/exit, and 24-symbol C ABI.
- `xnu/AdspXnu.{h,cpp}` — `AdspService : IOService` matching `PianoBoardNub`
  `"xiaomi,piano-adsp"`, publishing truthful properties and handling both
  `callPlatformFunction` overloads without calling `unregisterService()` or
  `removeProperty()`.

## OS4.0.5.0 Hardware Constants (`Board/PasMap.h`, `QcomSocConfig.h`)

| Resource | Value |
| --- | --- |
| `adsp_dtb.mdt` | `BOARD_PAS_ADSP_DTB_ID` (`36`), `0x9ED80000`, `0x80000` |
| `adsp.mdt` | `BOARD_PAS_ADSP_ID` (`1`), `0xB8200000`, `0x5780000` (DTBO `fragment@59`) |
| SMEM | `0x81D00000`, TCSR mutex `3`; **only** APPS-ADSP `(0, 2)` and global `(0xFFFE, 0xFFFE)` |
| SMEM items | `443` SMP2P in (`slave-kernel`), `429` SMP2P out (`master-kernel`), `478` GLINK desc, `479` TX FIFO, `480` RX FIFO, `423` crash reason |
| IPCC | `0x00406000` (SPI `229`); LPASS client `3` (sig `0` GLINK, sig `2` SMP2P), AOP client `0` (sig `0` QMP) |
| AOSS QMP | `0x0C300000`; `"{class: image, res: load_state, name: adsp, val: on}"` |
| RPMh proxy votes | `apps_rsc` DRV2 `0x16520000` + `cmd-db` `0x81C60000` (`lcx.lvl`, `lmx.lvl`) |

## `BootstrapDevices.def` Windows (`piano-adsp`)

| Index | Region | Minimum size |
| --- | --- | --- |
| `[0]` | `QCOM_SOC_SMEM_BASE` | `0x2000` |
| `[1]` | `QCOM_SOC_TCSR_MUTEX_BASE` | `0x4000` |
| `[2]` | `QCOM_SOC_IPCC_BASE` | `0x1000` |
| `[3]` | `QCOM_SOC_AOSS_QMP_BASE` | `0x400` |
| `[4]` | `QCOM_SOC_APPS_RSC_DRV2_BASE` | `0x14E0` |
| `[5]` | `QCOM_SOC_CMD_DB_BASE` | `144` |

## Stage Ladder & 20-Step Bring-up (`FeatureSwitches.def`)

| Stage | Boot arg (`piano-adsp`) | Behavior |
| --- | --- | --- |
| `0` `DRV_STAGE_INERT` | default / `0` | `probe()` returns `nullptr`, `start()` returns `false`, 0 maps, 0 reads/writes |
| `1` `DRV_STAGE_SURVEY` | `1` | Write-gated read-only survey of `(0, 2)` and global SMEM, items, SMP2P, QMP, RSC DRV2, item `423` |
| `2` `DRV_STAGE_INIT` | `2` | 20-step bring-up honoring `piano-adsp-stop=N`, PAS 36 + PAS 1, `HANDOVER` drop, GLINK, QRTR/ServLoc/broker |
| `3` `DRV_STAGE_ACTIVE` | `3` | Stage 2 + 20 ms timer + PMIC GLINK AltMode/UCSI/ServReg + fail-closed fatal latch + sleep enter/exit |

20 steps (`piano-adsp-stop=N` halts cleanly **before** step `N`; `0` runs all):
`1` Mapped, `2` Surveyed, `3` Firmware, `4` Smp2p, `5` Doorbells, `6` LoadState, `7` Rails,
`8..12` DtbMeta/Init/Setup/Load/Auth, `13..17` Meta/Init/Setup/Load/Auth, `18` Ready,
`19` Glink, `20` ChannelUp.

## PMIC GLINK Owners

| Owner | Role |
| --- | --- |
| `0x800A` (32778) | Battery Manager / MCA; read-only UCSI compat alias strictly on opcode `0x11` (64/544B) or `0x13` (`>=16B`) |
| `0x800B` (32779) | Authoritative SM8750 / Linux UCSI owner (used for all outbound UCSI read requests) |
| `0x800C` (32780) | USB-C AltMode / port notifications (`0x15` write enable/ack, `0x16` notify) |

## Hard Safety Invariants

- **Strict SMEM partition isolation**: survey only ever queries `(0, 2)` and `(0xFFFE, 0xFFFE)`; arbitrary partitions are never scanned.
- **Stage 1 zero writes**: MMIO write gate blocks and counts any write attempt while surveying.
- **PAS unmap-before-auth**: both PAS 36 and PAS 1 explicitly require `unmappedBeforeAuth == TRUE && authIssued == TRUE`; early stops before auth always unmap the carveout.
- **Fail-closed fatal latch**: SMP2P `FATAL` captures item `423` (max 79 chars + NUL), increments `fatalReports` and `linkGeneration`, clears `dspUp`, sets `ADSP_QUIET_FATAL`, invalidates `UsbcConnectorSnapshot`, drops held proxy votes, and refuses auto-restart (`adsp_init()` returns `FALSE`, `adspHealthIsUsable()` returns `FALSE`).
- **Freestanding**: zero heap, zero static constructors, zero `weak_import`, `-Wall -Wextra -Werror -fno-exceptions -fno-rtti -Wframe-larger-than=2048`.

## XNU Properties & Platform Functions

Properties (`OSNumber`, 32-bit): `PianoAdspStage`, `PianoAdspUp`, `PianoAdspFatal`,
`PianoAdspFatalReports`, `PianoAdspChargerPd`, `PianoAdspLinkGen`, `PianoAdspQuietMask`.

Platform functions (both `const OSSymbol *` and `const char *` overloads):
`CROSS_PFN_ADSP_HEALTH`, `CROSS_PFN_USBC_SNAPSHOT`, `CROSS_PFN_ADSP_PORT_EVENT`,
`"IOPlatformSleepAction"`, `"IOPlatformWakeAction"`.

## Build and Host Tests

```sh
make -f scripts/piano/piano.mk Adsp
bash package/drivers/Adsp/tests/run-host-tests.sh
bash scripts/check-device.sh --only Adsp --full
```
