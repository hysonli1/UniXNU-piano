/* DebugConsole.cpp — built-in log.* and trace.* routing + command-registry fallback (L0). */
#include "types.h"
#include "debug/DebugConsole.h"
#include "debug/DebugTrace.h"
#include "debug/PianoCmdRegistry.h"
#include "hwmonitor/HwMonitor.h"
#include <stdarg.h>

#if defined(DEBUGUTIL_HOSTED)
#include <cstdio>
#else
extern "C" int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
#endif

namespace {

VOID Emit(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *text)
{
    if (out != nullptr) {
        out(ctx, text);
    }
#if defined(DEBUGUTIL_HOSTED)
    else {
        fputs(text, stderr);
    }
#else
    (VOID)ctx;
#endif
}

VOID EmitFormat(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *fmt, ...)
{
    CHAR8 buf[192];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    buf[sizeof(buf) - 1u] = '\0';
    Emit(out, ctx, buf);
}

BOOL StrEq(const CHAR8 *a, const CHAR8 *b)
{
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return FALSE;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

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

UINT32 ParseUnsigned(const CHAR8 *s)
{
    UINT32 v = 0u;

    while (*s >= '0' && *s <= '9') {
        v = v * 10u + static_cast<UINT32>(*s - '0');
        ++s;
    }
    return v;
}

bool HandleTrace(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx)
{
    if (!Prefix(line, "trace.")) {
        return false;
    }
    if (StrEq(line, "trace.on") != FALSE) {
        DebugTrace::Enable(true);
        Emit(out, ctx, "trace.enabled=1\n");
        return true;
    }
    if (StrEq(line, "trace.off") != FALSE) {
        DebugTrace::Enable(false);
        Emit(out, ctx, "trace.enabled=0\n");
        return true;
    }
    if (StrEq(line, "trace.clear") != FALSE) {
        DebugTrace::Clear();
        Emit(out, ctx, "trace.cleared=1\n");
        return true;
    }
    if (StrEq(line, "trace.status") != FALSE) {
        EmitFormat(out, ctx, "trace.enabled=%u retained=%u recorded=%u lost=%u dropped=%u\n",
                   static_cast<UINT32>(DebugTrace::IsEnabled() ? 1 : 0),
                   static_cast<unsigned>(DebugTrace::GetTotalCount()),
                   static_cast<unsigned>(DebugTrace::GetTotalRecorded()),
                   static_cast<unsigned>(DebugTrace::GetLostCount()),
                   static_cast<unsigned>(DebugTrace::GetDroppedCount()));
        return true;
    }
    if (Prefix(line, "trace.dump")) {
        UINT32 n = 64u;
        const CHAR8 *arg = line + 10;
        while (*arg == ' ' || *arg == '\t') {
            ++arg;
        }
        if (*arg >= '0' && *arg <= '9') {
            n = ParseUnsigned(arg);
            if (n == 0u) {
                n = 64u;
            }
        }
        DebugTrace::Dump(n, out, ctx);
        return true;
    }
    Emit(out, ctx, "trace: unknown command (on|off|clear|status|dump [N])\n");
    return true;
}
struct HwMonEmitCtx {
    DebugUtil::OutFn out;
    VOID *ctx;
};

VOID HwMonEmitBridge(VOID *ctx, const CHAR8 *line)
{
    HwMonEmitCtx *b = static_cast<HwMonEmitCtx *>(ctx);
    Emit(b->out, b->ctx, line);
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
    if (Prefix(p, "trace.")) {
        return HandleTrace(p, out, ctx);
    }
    if (Prefix(p, "hwmon.")) {
        HwMonEmitCtx bridge = { out, ctx };
        return hw_mon_handle_command(p, HwMonEmitBridge, &bridge) != FALSE;
    }
    if (piano_cmd_dispatch(p, reinterpret_cast<PianoCmdEmitFn>(out), ctx) != FALSE) {
        return true;
    }
    return false;
}

extern "C" BOOL piano_console_handle_command(const CHAR8 *line, DebugUtil::OutFn out, VOID *ctx)
{
    return (DebugConsole::HandleCommand(line, out, ctx) == true) ? TRUE : FALSE;
}
