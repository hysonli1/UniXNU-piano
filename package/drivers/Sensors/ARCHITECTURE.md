# package/drivers/Sensors (L3)

ADSP SSC sensor-hub client for piano (Xiaomi Pad 8 Pro, SM8750 "sun"), matching BoardNub
`"xiaomi,piano-sensors"` with one window `[0]` = APPS_SMMU. It is a **strictly read-only
client of the running audio DSP**: it never starts, stops, restarts or votes the ADSP, and
never writes SMMU/MMIO registers.

## Verified facts (`SensorsHardware.h`)

| Fact | Constant | Value |
| --- | --- | --- |
| FastRPC reverse-file channel | `SNS_FASTRPC_CHANNEL` | `fastrpcglink-apps-dsp` |
| FastRPC protection domain | `SNS_FASTRPC_PD` | 2 (`ADSP_FASTRPC_PD_SENSORS`) |
| QMI service | `SNS_QRTR_SERVICE` | 400 (`0x190`), SSC/QSH `sns_client` |
| FastRPC context | `SNS_CONTEXT_BANK` | 3 (compute-cb@3) |
| Apps SMMU streams | `SNS_STREAM_A/B` | `0x1003` mask `0x80`, `0x1043` mask `0x20` |
| DSP arena | `SNS_ARENA_BASE/SIZE` | `0x9EE00000` + 8 MiB, inside `ADSP_DSP_MEM_BASE` + 70 MiB |
| Accelerometer | `SNS_ACCEL_AXES` | ST LSM6DSO, panel map `a+y+x+z` |
| Ambient light | `SNS_TYPE_LIGHT` | Sensortek STK3BCX front (`ambient_light`) |
| Runtime pack | `SNS_PACK_PATH` | `firmware/piano/sensors-pack.bin`, never bundled |

Arena/capability checks use `adspDspRangeInSlice()`. The calibration/registry pack is
supplied at runtime as a bounded buffer through `SensorsPlatformOps.pack`; a malformed
pack is refused fail-closed at stage 2.

## Stage ladder (`FEATURE_SW_SENSORS` = `"piano-sensors"`)

| Stage | Behaviour |
| --- | --- |
| 0 `INERT` (default) | `sensors_init()` returns TRUE; XNU `probe()` declines with zero maps; zero MMIO reads/writes and zero requests |
| 1 `SURVEY` | validate arena with `adspDspRangeInSlice()`; read-only Apps SMMU identification + per-stream bypass plan (`0x1003`/`0x1043`); observe guard state |
| 2 `INIT` | open the runtime pack and arm the read-only FastRPC `apps_std` listener; SMMU bypass plan only (no writes) |
| 3 `ACTIVE` | SNS lifecycle on QMI Service 400: SUID lookup -> attributes -> enable streams; publish ALS/orientation; sleep/strike teardown |

`FEATURE_PARAM_SENSORS_RATE` (`"piano-sensors-rate"`, default 10, range 1..100 Hz) selects
the accelerometer SNS stream rate (`sns_std_sensor_config`) and the inbound accel sample
period; out-of-range values fall back to the default. ALS is subscribed on-change and its
curve publishes at most every 250 ms.

## DSP safety governor (`SensorsPolicy.{h,cpp}`)

- **Charger-first admission**: `chargerPdState == ADSP_CHARGER_PD_UP`, then `settleMs`
  (default 20 s), or the explicit `allowWithoutCharger` policy flag.
- **Token bucket / backoff**: `bucket`/`refillPerSec` gate each request; a failed request
  enters exponential backoff (1 s doubling to 64 s); success resets it.
- **Boot-latched single strike**: ANY observation with `adspHealthIsUsable() == FALSE`
  (fatal bit, fatal reports, crash reason, DSP down, contract mismatch), any
  charger/link generation jump, or a charger drop after start latches `SNS_GUARD_OFF`
  for the rest of the boot. File calls are still answered immediately with an error.
- **Only `sensors_reset()` clears the latch** (re-init, re-binding ops, polling and sleep
  never do). The XNU wrapper calls it from stop()/free(); callers must re-init afterwards.

## Wire codecs (`SensorsWire.{h,cpp}`)

Freestanding, integer-only, allocation-free:

- **Protobuf**: varint (max 10 bytes, 10th <= 1), fixed32/64, length-delimited, nested
  open/close length shifting, packed/unpacked repeated values; strict bounds, groups and
  reserved wire types refused, overflow recorded.
- **QMI Service 400**: request `0x20` / report `0x21` / jumbo `0x22`; TLV 0x01/0x02/0x10/
  0x11; `sns_client_request_msg` with SUID, msg id, APSS delivery and optional batching;
  builders for SUID lookup (`512`), attribute (`1`), sensor config (`513`), on-change
  config (`514`) and disable (`10`); parsers for SUID events (`768`), sensor events
  (`1025`), error events (`130`) and attribute events (`128`).
- **Read-only pack listener**: pack magic `SSCPACK1`, header/table/names/checksum
  validated. `apps_std` methods: fopen (read mode only), fclose, fread, fseek, ftell,
  flen, rewind, feof, ferror, fileExists, stat. Write open modes (`w`/`a`/`+`) and
  mutation methods (fwrite, fremove, ftrunc, frename, mkdir, rmdir, setenv, unsetenv)
  are refused fail-closed. Paths are canonicalized; relative paths and any `..` segment
  are rejected. The pack buffer is never modified.
- `sensors_rpc_dispatch()` unpacks a FastRPC local-call blob, serves it and packs the
  answer (empty answer on error so the DSP listener thread never hangs). In `SNS_GUARD_OFF`
  it returns `SNS_RPC_EUNSUPPORTED` immediately without touching the pack.

## Policies

- **ALS**: piecewise-linear lux curve (0 lux -> 40 permille, valid darkness; 10000
  lux -> 1000), integer fixed-point smoothing with tau 1000 ms up / 4000 ms down,
  30 permille goal hysteresis, 10 permille minimum publish step, 250 ms cadence.
- **Orientation**: integer IEEE-754 decode, `-v/g` 16.16 sign reversal, axis map
  `a+y+x+z`; 4 edges (TOP/LEFT/BOTTOM/RIGHT), 250 ms dwell, 1.3x diagonal hysteresis,
  flat/face-up/face-down keep the previous edge; out-of-range/shake/NaN refused.
- **Rotation**: 0/90/180/270, 600 ms settle, 1000 ms minimum interval; keyboard cover
  attached or hall closed locks the normal landscape (0 degrees).

## XNU wrapper (`xnu/SensorsXnu.{h,cpp}`)

`SensorsService : IOService` matches `"xiaomi,piano-sensors"`, maps only window `[0]`
(APPS_SMMU) for stages 1..3, and
- consumes `CROSS_PFN_ADSP_HEALTH` from the injected health source and
  `CROSS_PROP_KEYBOARD_ATTACHED`/`CROSS_PROP_KEYBOARD_HALL` from the injected keyboard
  source (or provider);
- publishes `CROSS_PROP_SENSORS_LUX` (integer lux), `_LIGHT_TARGET` (permille), `_EDGE`
  (0..3, `0xFFFFFFFF` = none) and `_SEQ` (plus `sensors-stage`, `sensors-guard`,
  `sensors-sns-state`, `sensors-rate` diagnostic properties);
- notifies the injected targets with `callPlatformFunction(CROSS_PFN_ALS_LIGHT_TARGET |
  CROSS_PFN_DISPLAY_ROTATION, false, &UINT32 value, ...)` only when the value changes;
- stage 3 arms a 100 ms `IOTimerEventSource` on the work loop; `stop()`/`free()` cancel it,
  call `sensors_reset()`, unbind ops and release the mapping. It never calls
  `unregisterService()` or `removeProperty()`.

SNS transport and the runtime pack are injected through `setSnsSendCallback()` /
`setPackBuffer()`; the core does no IOKit includes and no heap allocation.

## Exported ABI (`build.mk`, 17 C symbols)

`sensors_init`, `sensors_reset`, `sensors_bind_ops`, `sensors_configure_guard`,
`sensors_stage`, `sensors_bringup_step`, `sensors_stage_name`, `sensors_survey`,
`sensors_get_survey`, `sensors_set_health`, `sensors_set_conditions`, `sensors_set_sleep`,
`sensors_poll`, `sensors_get_state`, `sensors_rate_hz`, `sensors_sns_receive`,
`sensors_rpc_dispatch`.

## Tests (`tests/`)

`run-host-tests.sh` (via `scripts/piano/host-test-common.sh`) builds the freestanding
archive gate and two ASan/UBSan binaries: `sensors_test.cpp` (554 checks: protobuf/QMI/
pack/RPC/policy/governor/staged driver) and `sensors_xnu_test.cpp` (100 checks: mock_xnu
property/PFN lifecycle and teardown). Total 654 checks.
