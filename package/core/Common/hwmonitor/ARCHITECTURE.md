# package/core/Common/hwmonitor (Plan C+ — Out-of-Band Diagnostic Track)

Lightweight L0 hardware-monitoring backbone for early bring-up and post-mortem forensics:

- **Lock-free SeqLock telemetry table** (`HwMonitor.{h,cpp}`): 32 fixed slots, zero heap,
  zero static constructors, stale-safe `hw_mon_withdraw()`, tolerant `key=value` formatting,
  and serial console `hwmon.status` / `hwmon.dump` / `hwmon.help` commands.
- **Cross-boot `SHPREV01` snapshot** (`PrevLog.{h,cpp}`): packs `BootLog` checkpoints +
  oldest-first ring bytes with CRC32 validation for crash/hang recovery.
- **NO framebuffer OSD HUD**: intentionally omitted to avoid competing with DPU, UBWC, and
  WindowServer scanout. End-user telemetry uses L2.5 `HidSensorContract` / `SmcBridgeContract`
  / `PowerTelemetryContract` and L5 `userland/piano-top` (+ future `PianoStatus.app`).
