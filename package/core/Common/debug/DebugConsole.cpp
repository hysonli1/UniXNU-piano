/* DebugConsole.cpp — built-in log.* routing + command-registry fallback (L0). */
#include "types.h"
#include "debug/DebugConsole.h"
#include "debug/CmdRegistry.h"

namespace {

BOOL Prefix(const CHAR8 *s, const CHAR8 *prefix)
{
    while (*prefix != '\0') {
        if (*s != *prefix) {
            return FALSE;
        }
        ++s;
        ++prefix;
    }
    return TRUE;
}

} /* namespace */

bool DebugConsole::HandleCommand(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx)
{
    const CHAR8 *p = line;

    if (line == nullptr) {
        return false;
    }
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (Prefix(p, "log.")) {
        return DebugUtil::HandleCommand(p, out, ctx);
    }
    if (cmd_reg_dispatch(p, reinterpret_cast<CmdEmitFn>(out), ctx) != FALSE) {
        return true;
    }
    return false;
}

extern "C" BOOL debug_console_handle_command(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx)
{
    return (DebugConsole::HandleCommand(line, out, ctx) == true) ? TRUE : FALSE;
}
