# Touch (L3) — NT36532E touch driver

L3 driver module (`libTouch.a`) for the Xiaomi Pad 8 Pro (`piano`, SM8750) Novatek
NT36532E TDDI touch controller.  Pure freestanding C++20 / C11: no heap, no libc/STL in
production code, no floating point, no static constructors, no MMIO/I2C/SPI/GPIO of its
own — all bus traffic goes through an injected `TouchPlatformOps`.

## Wiring (authoritative Board truth tables)

| Item | Value |
| --- | --- |
| Bus | `qupv3_se2_spi`, `PIANO_BOARD_BUS_SE2_SPI_BASE` = `0x00A88000` |
| Framing | SPI CS0, 19.2 MHz, mode 0, 8-bit frames, chip-select-framed full-duplex |
| Interrupt | `PIANO_BOARD_PIN_TOUCH_IRQ_GPIO` = GPIO162 (GIC SPI 0x163) |
| Panel ID | `PIANO_BOARD_PIN_LCD_ID_GPIO` = GPIO100 (1 = BOE, 0 = CSOT) |
| Panel | 3200 x 2136 (`PIANO_BOARD_DISPLAY_WIDTH/HEIGHT`) |

`Nt36532Protocol.h` reuses the Board constants (`kTouchSpiSeBase`, `kTouchIrqGpio`,
`kTouchPanelIdGpio`, static_asserted) and implements the vendor host-download / THP
protocol over `TouchSpiBus`.

## Files

| File | Role |
| --- | --- |
| `Nt36532Protocol.h` | Page-select / chunked write / chunked read framing, Trim-ID identify, TOUCH-001 firmware validator, host download, host commands, THP transport + packet checksum |
| `TouchMatrix.h` | 40 x 60 int16 matrix decoder: type lock, median reference, line-noise removal, drift, 8-connected blobs, saddle merge, centroid, orientation |
| `TouchTracker.h` | 8-slot multi-touch tracker: velocity-predicted matching, hysteresis, adaptive EMA, palm rejection, monotonic timestamp guard |
| `TouchScreenHid.h` | HID 1.11 standard Touch Screen descriptor + 49-byte report builder, identity, UUID check |
| `TouchDriver.h` / `TouchDriver.cpp` | Public C ABI, stage ladder, static `.bss` state, IRQ-first frame path |

## TOUCH-001 firmware gate

The controller has no touch-firmware flash.  `validateFirmwareImage()` (called at stage 2
and 3 before any download write) enforces:

- NULL and truncated images rejected; hard floor **65536 bytes**, and the historical
  **864-byte all-zero stub** is rejected explicitly;
- a trailing 4 KiB sector ending in `"NVT"` or `"MOD"` bounds the image;
- version + complement (`ver ^ comp == 0xFF`) in that sector;
- ILM/DLM records (offsets, sizes, non-zero sizes) and computed word-wise CRC-32
  (`0x04C11DB7`, no reflection) for the golden bank descriptors;
- info/overlay partition bounds and stored CRC-32 verification.

The download sequence writes the ILM/DLM bank descriptors + golden CRCs
(`0x1FB528/0x1FB518/0x1FB500`, `0x1FB52C/0x1FB530/0x1FB504`), auto-copies a cascaded
second header (`0x1FC925 <- 0x56`, polled back to 0), uploads every partition as
`size + 1` bytes, clears the reset state (`event + 0x60`), enables the firmware CRC
(`{0xAE, 0}` at `event + 0x50`), sets `BOOT_RDY` (`0x1FB50D <- 1`) and polls reset state
`0xA0..0xAF`.  Start then reads payload/firmware info, waits for calibrated `0xA3`, and
sends the three host commands in order: stylus off `0x04 = 0`, idle baseline `0x19 = 1`,
operating mode `0x01 = 2`.

## TOUCH-002 connected-domain centroid + adaptive EMA + IRQ-first

- Single-peak blobs use the connected-domain + 4-neighbour fringe centroid
  (`inBlobOrFringe` carries the foreign-label guard), so a heavy-press flat-top plateau
  (~25..29 nodes) no longer collapses to a 3 x 3 window around a flickering peak node
  (the old ~47 px jitter).  Multi-peak blobs keep the widened 3 x 3 centroid.
- The tracker's adaptive EMA: `jitterPx = 2`; steps <= 6 px get 6/16; 6..19 px ramp
  linearly 6/16 -> 15/16; >= 20 px follow raw with zero lag.
- IRQ-first: the driver exposes `piano_touch_process_frame()` for the IRQ handler path
  (GPIO162); it never blocks on a rest gate and increments IRQ-first service counters.
  Handshake `0x77` is a no-op; watchdog `0xFD/0xFE` lifts contacts and re-arms learning.

## HID identity

Standard HID 1.11 Touch Screen (Digitizer page `0x0D`, usage Touch Screen `0x04`, 8
Finger collections, report ID 1, 49 bytes = 1 + 8 x 6).  Non-Apple vendor ID **0x1AF4**
(never 0x05AC), product `0x5453` ('TS'), location `'PTS\0'` (`0x50545300`).  Each slot:
flags (`Tip | InRange | Valid | Untouch` + 4 padding bits), ContactId `1..8` (`0` empty),
LE16 X/Y `0..32767`.  Physical extent 2368 x 1581 (0.1 mm).  `screenScale`,
`screenUuidValid`, `screenReport` are provided.

## Stage ladder (PIANO_SW_TOUCH / `piano-touch`, default 0)

| Stage | Behaviour |
| --- | --- |
| 0 INERT | `piano_touch_init()` returns FALSE immediately; zero SPI/GPIO/I2C/MMIO traffic; `process_frame` FALSE |
| 1 SURVEY | read-only GPIO100 panel variant + Trim-ID identify only; no download, no host commands, no HID |
| 2 INIT | identify + TOUCH-001 validation + host download + calibration check (`0xA3`) + host commands; no frame processing |
| 3 ACTIVE | full IRQ-first THP decode -> matrix -> tracker -> 49-byte HID report |

Parameters: `piano-touch-native` (`PIANO_PARAM_TOUCH_NATIVE`, 0..2) and
`piano-touch-flip` (`PIANO_PARAM_TOUCH_FLIP`: 0 = auto, 1 = flipX, 2 = flipY,
3 = flipX|flipY).  Auto: BOE -> flipY = 0, CSOT -> flipY = 1 (unknown assumes CSOT).
Explicit 1/2/3 override X/Y directly.  The matrix is row-major 40 rows x 60 columns; X
runs along columns, Y along rows.

## Exported ABI (extern "C")

```
BOOL piano_touch_init(VOID);
VOID piano_touch_reset(VOID);
VOID piano_touch_bind_ops(const TouchPlatformOps *ops);
PianoDriverStage piano_touch_stage(VOID);
UINT32 piano_touch_native_mode(VOID);
UINT32 piano_touch_flip_mask(VOID);
PianoPanelVariant piano_touch_panel_variant(VOID);
BOOL piano_touch_process_frame(const UINT8 *thpBlock, UINT32 blockLen, UINT64 nowMs);
BOOL piano_touch_latest_hid_report(UINT8 outReport[49], UINT32 *outLen);
```

`thpBlock` is one 257-byte transport block (byte 0 zero prefix, bytes 1..256 transport)
followed by the THP packet at offset 257.  The driver state (matrix, tracker, SPI tx/rx
staging buffers, report, counters) is a single zero-initialised static `.bss` object.

## Dependencies

`DEPS := Common Contracts Qcom Board` only.  No other driver/service is included.
Host tests live in `tests/` (`tests/run-host-tests.sh`) and are compiled only there;
`build.mk` lists production sources only and defines no `HOST_ONLY_SRCS` /
`DEBUG_SHELL_SRCS` / `BRINGUP_SRCS`.
