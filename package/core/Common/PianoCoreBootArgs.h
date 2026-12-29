/* PianoCoreBootArgs.h — UniXNU-piano core boot-arg keys and debug/feature bitmasks.
 *
 * Pure header (no XNU headers), C11 and C++20 compatible, zero static constructors.
 *
 * macOS 27 boot-arg budget.  The legacy `kern.bootargs` sysctl (bsd/kern/kern_sysctl.c)
 * exposes the command-line string through a fixed 1024-byte buffer, i.e. 1023 usable bytes
 * plus the terminating NUL.  Kernel command-line arguments are appended in order, so
 * anything past that boundary is silently truncated: DebugUtil's log keys and the optional
 * piano switches below MUST be short and MUST NOT assume the whole board.toml kernel_args
 * string survives.  Keep the total requested command line (board.toml kernel_args plus all
 * `piano-*` keys) at or below PIANO_BOOTARG_LEGACY_TEXT_MAX bytes and leave headroom for
 * XNU's own appended arguments.  Switches that only need PE_parse_boot_argn (not the
 * kern.bootargs sysctl) belong in the firmware/PE built-in list, not on the long command line.
 */
#ifndef PIANO_CORE_BOOTARGS_H
#define PIANO_CORE_BOOTARGS_H

#include "types.h"

/* ---------------------------------------------------------------------------------------
 * Command-line budget (see file header).
 * --------------------------------------------------------------------------------------- */
#define PIANO_BOOTARG_LEGACY_TEXT_MAX    1023u /* usable characters before truncation */
#define PIANO_BOOTARG_LEGACY_BUFFER_MAX  1024u /* including the terminating NUL */
#define PIANO_BOOTARG_KEY_MAX            40u   /* longest key we construct, including NUL */

/* ---------------------------------------------------------------------------------------
 * `piano-core=<hex>`: cross-module feature bits (absent = 0, all off).
 * XNU's PE_parse_boot_argn accepts hex only after a lowercase `0x` prefix.
 * --------------------------------------------------------------------------------------- */
#define PIANO_CORE_BOOTARG              "piano-core"
#define PIANO_CORE_BOOT_WATCH           BIT(0) /* persistent bootlog heartbeat */
#define PIANO_CORE_BOOT_HUD             BIT(1) /* deprecated/unused under Plan C+ (no kernel framebuffer OSD HUD) */
#define PIANO_CORE_BOOT_DEFAULT         0u

/* ---------------------------------------------------------------------------------------
 * `piano-log-<module>-<v|d|i|w|e>=<hex64>`: per-module, per-level submodule bitmask.
 * `<module>` is the third column of debug/DebugTags.def (the short argName).
 * Example: piano-log-core-i=0xffffffffffffffff
 * --------------------------------------------------------------------------------------- */
#define PIANO_BOOTARG_LOG_PREFIX        "piano-log-"
#define PIANO_BOOTARG_LOG_LEVEL_V       'v'
#define PIANO_BOOTARG_LOG_LEVEL_D       'd'
#define PIANO_BOOTARG_LOG_LEVEL_I       'i'
#define PIANO_BOOTARG_LOG_LEVEL_W       'w'
#define PIANO_BOOTARG_LOG_LEVEL_E       'e'

/* ---------------------------------------------------------------------------------------
 * Console / display / log-writer switches.  All are optional and default to the safe,
 * quiet behaviour documented next to the key.
 * --------------------------------------------------------------------------------------- */
/* 0 = never draw early logs on the framebuffer; 1 = draw while the video console is up. */
#define PIANO_BOOTARG_FB_CONSOLE        "piano-fb-console"
/* Deprecated/unused under Plan C+ (no kernel framebuffer OSD HUD); kept for ABI/test compatibility. */
#define PIANO_BOOTARG_HUD_POS           "piano-hud-pos"
#define PIANO_BOOTARG_HUD_POS_MAX       3u
/* Persistent bootlog commit period in milliseconds; valid range [50, 5000], default 400. */
#define PIANO_BOOTARG_BOOTLOG_PERIOD_MS "piano-bootlog-period-ms"
#define PIANO_BOOTARG_BOOTLOG_PERIOD_DEFAULT 400u
#define PIANO_BOOTARG_BOOTLOG_PERIOD_MIN     50u
#define PIANO_BOOTARG_BOOTLOG_PERIOD_MAX     5000u
/* 1 = enable the persistent bootlog writer (off by default). */
#define PIANO_BOOTARG_BOOTLOG           "piano-bootlog"

#endif /* PIANO_CORE_BOOTARGS_H */
