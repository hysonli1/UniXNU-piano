# Touch (L3) — NT36532E touch driver

L3 driver module (`libTouch.a`) for the Xiaomi Pad 8 Pro (`piano`, SM8750) Novatek
NT36532E TDDI touch controller.  Pure freestanding C++20 / C11: no heap, no libc/STL in
production code, no floating point, no static constructors, no MMIO/I2C/SPI/GPIO of its
own — all bus traffic goes through an injected `TouchPlatformOps`.  `TouchHwAdapter`
binds those ops to the real Qcom GENI SPI / TLMM / FirmwareLoader blocks, and
`xnu/TouchXnu.cpp` is the XNU `IOService` wrapper that maps the device windows.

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
| `TouchHwAdapter.h` / `TouchHwAdapter.cpp` | `TouchPlatformOps` -> `QcomGeniSpi` (keep-CS FIFO chunking), optional `QcomTlmm` GPIO100/GPIO162, external firmware via `Common/fs/FirmwareLoader.h` |
| `xnu/TouchXnu.h` / `xnu/TouchXnu.cpp` | XNU `IOService` wrapper (`PianoTouchService`): stage-0 probe decline, device-memory maps, DT firmware paths, HID/panel properties, `handleInterruptFrame()` |
| `tests/touch_test.cpp` | Host tests: chip model, driver/protocol/matrix/tracker/HID, adapter GENI+TLMM+firmware, XNU wrapper against `scripts/piano/mock_xnu` |

## Hardware adapter (`TouchHwAdapter`)

- `touchHwInit()` binds `QcomGeniSpi` to an already-mapped SE2 window through a
  `QcomGeniIo` callback pair (`0x00A88000`, CS0, mode 0, 19.2 MHz, 100 MHz QUP source,
  clkSel 0) and optionally binds `QcomTlmm` to a GPIO control window.  The Board
  `kPianoReservedGpios` are marked reserved with `qcomTlmmReserve()` before any use.
- `touchHwSpiXfer()` segments arbitrary full-duplex transfers into `txFifoDepth * 4`
  byte GENI chunks (16 words when the depth reads zero), calling
  `qcom_geni_spi_transfer(..., keepCs=TRUE)` on every intermediate chunk and
  `keepCs=FALSE` on the final chunk so CS stays asserted for one logical NT36532E
  transaction.
- GPIO100 is the panel strap (1 = BOE, 0 = CSOT; unknown defaults to CSOT, matching the
  driver's auto-flip default).  GPIO162 helpers read `INTR_STATUS` and write-1-clear it.
- Firmware is never embedded: `touchHwLoadFirmware()` picks
  `PIANO_TOUCH_FW_BOE_PATH` / `PIANO_TOUCH_FW_CSOT_PATH` (`firmware/piano/nt36532_boe.bin`
  / `firmware/piano/nt36532_csot.bin`), streams through a `PianoFirmwareReader` into the
  caller's buffer (max 1 MiB) and optionally verifies SHA-256 with
  `pianoFirmwareVerifySha256()`.  No heap allocation happens in the adapter.

## XNU wrapper (`xnu/TouchXnu.cpp`)

- `PianoTouchService : IOService` (`OSDeclareDefaultStructors` /
  `OSDefineMetaClassAndStructors`).  `probe()` returns `nullptr` immediately when
  `pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INERT`; no
  `mapDeviceMemoryWithIndex()` call happens at stage 0.
- `start()` maps device memory index 0 (SE2, >= 0x4000) and optional index 1 (TLMM;
  a full 0x0F000000 window is shifted by `0x100000` to the GPIO control block), reads DT
  properties `firmware-boe` / `firmware-csot` (defaulting to the canonical ESP paths),
  initializes `TouchHwAdapter`, binds `TouchPlatformOps` (plus injected/loaded firmware
  at stage >= 2), runs `piano_touch_init()`, publishes `kScreenVendorId`,
  `kScreenReportBytes`, the HID descriptor and panel-variant properties, then calls
  `registerService()`.
- `handleInterruptFrame(thpBlock, blockLen, nowMs)` forwards to
  `piano_touch_process_frame()` and latches the 49-byte report from
  `piano_touch_latest_hid_report()`; `latestHidReport()` returns it to the IRQ consumer.
- `stop()` / `free()` call `piano_touch_reset()` and release both memory maps.  Optional
  `setRegisterIo()` / `setFirmwareImage()` / `setFirmwareReader()` / `setFirmwareSha256()`
  seams let host tests drive the wrapper without real MMIO or a FAT volume.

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
| 0 INERT | `piano_touch_init()` returns FALSE immediately; zero SPI/GPIO/I2C/MMIO traffic; `process_frame` FALSE; XNU `probe()` returns `nullptr` with zero device-memory maps |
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
`build.mk` compiles `TouchDriver.cpp` and `TouchHwAdapter.cpp` into `libTouch.a` and
lists `KERNEL_SRCS := xnu/TouchXnu.cpp` for the XNU build.  No `HOST_ONLY_SRCS` /
`DEBUG_SHELL_SRCS` / `BRINGUP_SRCS` are defined.

Host tests live in `tests/` (`tests/run-host-tests.sh`) and are compiled only there.
The script builds both production sources freestanding, runs `archive-gate.sh` on
`libTouch.a`, and links the ASan/UBSan test binary against `Contracts.c`,
`QcomGeniSe.c`, `QcomGeniSpi.c`, `QcomTlmm.cpp`, `FatFs.c`, `Sha256.c`, the adapter and
`xnu/TouchXnu.cpp` compiled with `-DPIANO_KERNEL_BUILD=1` against
`scripts/piano/mock_xnu`.
