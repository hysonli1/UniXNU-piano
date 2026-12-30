# package/drivers/Audio (L3)

Clean-room audio driver for the target tablet (SM8750, OS4.0.5.0). It owns the four
FourSemi FS19xx speaker amplifiers, the AudioReach GPR/SPF client and the VA/LPI
survey seam, and it exposes the C ABI `audio_*` implemented by `AudioDriver.cpp`.
The XNU `IOService` wrapper is `xnu/AudioXnu.cpp` (host-tested against
`scripts/piano/mock_xnu`).

## Verified OS4.0.5.0 facts (`AudioHardware.h`)

| Fact | Value |
| --- | --- |
| Speaker codec path | `qcom,wcd-disabled = 1`; there is **no** WCD939x speaker path |
| Amplifiers | 4x FourSemi FS19xx on Hub I2C0 SE0 (`0x00980000`, GPIO 64 SDA / 65 SCL), 7-bit addresses `0x34..0x37` |
| DEVID / STATUS | reg `0x03` reads `0x2900`; STATUS reg `0x00`; registers are 16-bit big-endian on the wire |
| TDM slot order | TL `0x35` slot 0 (rst 129, irq 84), TR `0x37` slot 1 (rst 108, irq 67), BL `0x34` slot 2 (rst 128, irq 66), BR `0x36` slot 3 (rst 107, irq 81) |
| TDM frame | LPAIF secondary TDM (TDM1, GPIO 121 SCK, 122 DATA0, 123 WS, 124 DATA1): 48 kHz x 4 slots x 32 bit = **6,144,000 Hz** |
| Apps SMMU audio streams | SID `0x1001` mask `0x80`, SID `0x1041` mask `0x20` |
| LPASS blocks | VA macro `0x07660000 + 0x2000`; LPI TLMM `0x07760000 + 0x20000` — **PRM-gated** |
| BoardNub windows | `[0]` main TLMM `0x0F000000+0x202000`, `[1]` Apps SMMU `0x15000000+0x100000`, `[2]` VA macro, `[3]` LPI TLMM |
| Audio TLMM pins | exactly 14: 2 bus, 4 reset, 4 IRQ, 4 TDM |
| Gain / ceiling / tone | `piano-audio-gain` 0..192 (default 160), `piano-audio-ceiling` 1..60 dBFS down (default 20), `piano-audio-tone` 0/1 (default 0) |

The speaker path never touches the WCD939x/SoundWire windows. Windows `[2]` and `[3]`
are never read at stage 1; even at stage 2/3 a read is refused until
`audio_driver_prm_confirm(TRUE)` records that the PRM clock requests were answered.

## Files

| File | Role |
| --- | --- |
| `AudioHardware.h` | The facts above, `kAudioHwAmps` / `kAudioHwPins`, window indices and helpers |
| `AudioAmps.{h,cpp}` | FS19xx register codec over injected `QcomBitI2c` ops, DEVID verification, runtime preset container parser/filter, fail-closed group sequence |
| `AudioReach.{h,cpp}` | GPR packet helpers over L1 `QcomGpr`, single-step APM/PRM sequencer with reverse unwind, rotation remap, TDM plan and integer limiter |
| `AudioDriver.{h,cpp}` | Stage ladder, read-only survey, ADSP-health-gated SPF probe, PRM gate and 128-entry ring ledger |
| `xnu/AudioXnu.{h,cpp}` | `AudioService : IOService` for `xiaomi,piano-audio` |

## Amplifiers (`AudioAmps`)

- Transfers are `{reg, MSB, LSB}` writes and `{reg}`+2-byte reads over an injected
  bus. The production bus is a `QcomBitI2c` bound to Hub I2C0 GPIO 64/65 via
  `qcomBitI2cBindTlmm`; `QcomBitI2c` only ever releases a line or drives it low, so
  no push-pull-high transition is possible. Host tests inject the transfer callback.
- `audioAmpsProbe()` drives all four reset lines low for 10 ms, releases them, waits
  5 ms and polls DEVID (up to 20 times, 5 ms apart) then REVID. All four must match
  `0x2900`; otherwise `audioAmpsFailSafe()` runs.
- The runtime preset path is `firmware/piano/fs19xx.fsm`; it is never committed or
  embedded. `audioAmpsLoadPreset()` rejects missing input, sizes above 65,536 bytes,
  a bad size field/CRC/descriptor index, a block for another device or a missing
  block without applying any preset unit; the group is then driven fail-safe.
  Accepted blocks pass the unit safety filter:
  `PWRCTRL.PWDN` is forced set, `DACCTRL` keeps the mute bit, `VOLCTRL[15:8]` is
  capped at 192. Delays are capped at 100 ms. The group ends powered down, muted and
  with all four reset lines low.
- `audioAmpsFailSafe()` mutes every DAC, writes `PWDN` to every amplifier, delays,
  and drives all four reset lines low. Every step is attempted even when an earlier
  bus transfer fails.

## AudioReach (`AudioReach`)

- Packets are composed with `qcomGprEncode()` and parsed with `qcomGprDecode()` /
  `qcomGprBasicResult()`; the SPF probe wraps `qcomGprSpf*`. The channel is
  `ADSP_CH_AUDIO_GPR` (`"adsp_apps"`), APM/PRM ports are 1 and 2.
- `AudioReachSequencer` holds one in-flight command. `audioReachSeqNext()` returns
  the next forward packet, or the next undo packet while unwinding. `audioReachSeqReceive()`
  only accepts the awaited token, application port and opcode. The first forward
  error (non-zero status, timeout, encode/local failure) starts an unwind of the
  completed steps **including the failed step**, in strict reverse index order. A
  failed undo is counted but the remaining undos still run. `audioReachSeqAbort(...,
  dspDown=TRUE)` skips remote undo packets while still running local undo actions.
- `audioReachChannelRemap()`: the cross-driver property value is quarter turns
  (`0..3`) or degrees (`0/90/180/270`). One quarter turn clockwise rotates the
  logical four-channel field by one TDM slot: physical slot `i` carries
  `{FL,FR,LS,RS}[(i + q) & 3]`.
- `AudioReachTdmPlan` records the verified frame, clamped gain/ceiling, rotation and
  the `toneEnabled` flag. Tone is admitted only when the parameter is exactly `1`.
- `audioReachDspRangeValid()` checks a DMA range with `adspDspRangeInSlice()` against
  `ADSP_DSP_MEM_AUDIO_BASE/SIZE` (2 MiB at `0x9F600000`), rejecting zero-size,
  underflow, overflow and out-of-slice ranges.
- `AudioReachLimiter` is integer-only: a Q30 gain table (0.375 dB per code, 255 =
  0 dB, capped at code 192) followed by a brick-wall ceiling table (1..60 dBFS down).

## Driver (`AudioDriver`)

Stage ladder (`FEATURE_SW_AUDIO`, `"piano-audio"`, default 0):

| Stage | Work |
| --- | --- |
| 0 INERT | `audio_init()` returns TRUE with zero MMIO, I2C, GPIO or DSP access |
| 1 SURVEY | read-only CFG+IO of the 14 main TLMM pads and Apps SMMU global IDR/SMR/S2CR table for `0x1001`/`0x1041`; no VA macro/LPI TLMM access, no DSP send |
| 2 INIT | stage 1 + read-only ADSP health check + FS19xx probe + runtime preset + TDM plan |
| 3 ACTIVE | stage 2 + SPF probe over an injected GPR transport |

Strict read-only ADSP client: there is no DSP start/stop/restart or rail vote in this
module. `AudioDriverDspSend()` is the only send path; it calls `CheckHealth()` —
which reads the injected snapshot and applies `adspHealthIsUsable()` — immediately
before every packet. Any anomaly (missing callback, unavailable snapshot, wrong
version, `dspUp == FALSE`, `fatal`, `fatalReports != 0`, non-empty crash reason)
latches fail-closed once: no further DSP send is possible, the amplifiers are muted,
powered down and held in reset, and `audio_poll()` returns FALSE. The latch is only
cleared by `audio_reset()`.

`audio_reset()` clears all software state and drops bound ops; **it performs no
hardware access**. Callers that may have live amplifiers call `audio_fail_safe()`
first (the XNU wrapper does). The ledger is preserved across reset so its monotonic
counters stay meaningful.

The ledger is a fixed 128-entry ring (`AudioLedgerEntry`, scalar metadata only — no
PCM data). `written` is an atomic monotonically increasing event count; `overwritten`
is incremented atomically once the ring has wrapped. Entries are stored at
`(seq - 1) % 128`.

## XNU wrapper (`xnu/AudioXnu`)

- `probe()` declines at stage 0 before any evidence lookup.
- Stage 1 maps only windows `[0..1]`; stage 2/3 maps `[0..3]`. Stage 1 never maps the
  VA macro / LPI TLMM.
- Stage 2/3 builds a `QcomTlmm` view over the TLMM window (reserving the board's
  firmware-reserved pads), binds `QcomBitI2c` to Hub I2C0, and provides:
  - `CROSS_PFN_ADSP_HEALTH` through `provider->callPlatformFunction(...)` (read-only
    snapshot), and
  - `CROSS_PROP_SPEAKER_ROTATION` read from the provider property (number or decimal
    string).
- The runtime preset is read through an injected `FirmwareReader` (or a test image);
  with no reader the driver reports the preset missing and fails closed.
- Publishes `CROSS_PROP_AUDIO_ACTIVE` (1 only at stage 3 with SPF ready, healthy and
  all four amplifiers configured) plus `piano-audio-stage`, `-health`, `-fault`,
  `-tone`, `-spf`, `-amps`, `-preset`, `-rotation`, `-gain`, `-ceiling` and
  `-dsp-commands`. A 100 ms timer drives `audio_poll()` at stage 2/3.

Integration seams not wired by this batch: no production GPR transport is created
inside the wrapper (a GLINK `"adsp_apps"` channel is injected through
`setGprTransport`; without it, stage 3 reports SPF unsupported and stays inactive).
The full AudioReach speaker topology/PCM period pump is not part of this module yet;
the tone switch only gates the plan's `toneEnabled` flag and no amplifier is ever
unmuted by this batch.

## Tests

`tests/run-host-tests.sh` uses `scripts/piano/host-test-common.sh`:

- `audio_test.cpp`: 925 checks — hardware facts, codec/probe/preset/safety,
  sequencer reverse unwind with a failing undo, timeout and DSP-down abort, rotation,
  gain/ceiling clamping, limiter, DMA bounds, packet builders, stages 0..3, PRM gate,
  ADSP health latch with zero further DSP sends, and ledger wrap.
- `audio_xnu_test.cpp`: 85 checks — stage 0 zero maps, stage 1 two maps/no timer,
  health-unavailable stage 2, stage 3 active via provider PFN + firmware reader +
  injected transport, and health-fault fail-safe with reset-low TLMM pads.

Host results only; no on-device audio playback has been validated in this batch.
