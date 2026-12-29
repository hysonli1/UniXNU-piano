/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 board console command manifest.
 *
 * Registers the read-only `board.*` command family into Layer 0's PianoCmdRegistry:
 *
 *   board.info   - board identity / SoC / CPU layout / GPU / display / firmware baseline
 *   board.pins   - TLMM pins, reserved GPIOs and the TLMM geometry
 *   board.buses  - QUPv3 SEs, I2C/SPI devices, PCIe0 and SoundWire windows
 *   board.pas    - PAS carveouts (ID, base, size, firmware, enabled)
 *   board.power  - SPMI PMICs, ADC5-Gen3 channels, RPMh resources, reserved memory / XNU window
 *   board.help   - command usage
 *
 * All five commands are strictly read-only (no MMIO, no state changes).
 * Zero IOKit, zero heap allocation, zero static constructors.
 */
#pragma once
#ifndef PIANO_BOARD_CMDS_H
#define PIANO_BOARD_CMDS_H

#include "types.h"
#include "debug/PianoCmdRegistry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_BOARD_CMD_FAMILY "board"
#define PIANO_BOARD_CMD_PREFIX "board."

/* Register the `board.` family into PianoCmdRegistry. Idempotent. */
VOID piano_board_cmds_register_all(VOID);

/* Read-only handler for board.info / board.pins / board.buses / board.pas / board.power /
 * board.help. Exported for direct console dispatch and host tests; returns TRUE when it
 * claimed the command, FALSE otherwise. */
BOOL piano_board_handle_command(const CHAR8 *cmd, PianoCmdEmitFn emit, VOID *ctx);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_CMDS_H */
