/* DebugConsole.h — L0 console line dispatcher (UniXNU-piano).
 *
 * Routes one line, in order:
 *   1. log.*     -> DebugUtil::HandleCommand (log.level/status/list/enable/screen/help)
 *   2. trace.*   -> DebugTrace (trace.on/off/clear/status/dump [N])
 *   3. anything else -> the decoupled command-family registry (piano_cmd_dispatch)
 *
 * The transport (USB CDC, msgbuf mirror, host test) owns the line buffering and supplies the
 * output callback; this unit does no I/O itself.  Zero heap, zero static constructors.
 */
#ifndef DEBUGCONSOLE_H
#define DEBUGCONSOLE_H

#include "types.h"
#include "debug/DebugUtil.h"

#ifdef __cplusplus
class DebugConsole {
public:
    /* Returns true when the line was claimed by a built-in or registered handler. */
    static bool HandleCommand(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx);
};
#endif

#ifdef __cplusplus
extern "C" {
#endif
BOOL piano_console_handle_command(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx);
#ifdef __cplusplus
}
#endif

#endif /* DEBUGCONSOLE_H */
