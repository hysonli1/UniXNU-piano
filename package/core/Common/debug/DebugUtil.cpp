/*
 * DebugUtil.cpp — logging framework implementation (L0).
 *
 * Zero heap, zero static constructors: every file-scope object is zero-initialised .bss.
 * The platform seams are weak symbols (kernel) / callbacks (host tests):
 *   - piano_bootarg_u64(key, &value)       boot-arg integer lookup
 *   - piano_console_log_write(str)          console / msgbuf writer
 *   - piano_panic_hook(str)                 unconditional diagnostics
 */
#include "types.h"
#include "debug/DebugUtil.h"
#include "PianoCoreBootArgs.h"

#if defined(DEBUGUTIL_HOSTED)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#else
extern "C" int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
extern "C" int snprintf(char *str, size_t size, const char *fmt, ...);
#endif

/* Weak platform seams; only referenced on a kernel build (the host uses callbacks). */
#if !defined(DEBUGUTIL_HOSTED)
extern "C" BOOL piano_bootarg_u64(const CHAR8 *key, UINT64 *out) __attribute__((weak_import));
extern "C" VOID piano_console_log_write(const CHAR8 *str) __attribute__((weak_import));
extern "C" VOID piano_panic_hook(const CHAR8 *str) __attribute__((weak_import));
#endif

/* ============================================================================
 * Static metadata tables (expanded from DebugTags.def)
 * ============================================================================ */
#define MODULE_TAG(id, name, arg)                                               \
    static const DebugUtil::SubMeta kSubs_##id[] = {
#define MODULE_SUB(sub, name, bit)                                              \
        { (name), static_cast<UINT8>(bit) },
#define MODULE_TAG_END()                                                        \
    };
#include "debug/DebugTags.def"
#undef MODULE_TAG
#undef MODULE_SUB
#undef MODULE_TAG_END

const DebugUtil::ModuleMeta DebugUtil::kModuleTable[MODULE_MAX] = {
#define MODULE_TAG(id, name, arg)                                               \
    { (name), (arg), kSubs_##id,                                                \
      static_cast<UINT32>(sizeof(kSubs_##id) / sizeof(kSubs_##id[0])) },
#define MODULE_SUB(sub, name, bit)
#define MODULE_TAG_END()
#include "debug/DebugTags.def"
#undef MODULE_TAG
#undef MODULE_SUB
#undef MODULE_TAG_END
};

/* ============================================================================
 * State (all zero/constant initialised: no dynamic constructors)
 * ============================================================================ */
UINT32 DebugUtil::enabled = 1u;
alignas(64) UINT64 DebugUtil::eff[MODULE_MAX][LVL_COUNT] = {};
UINT64 DebugUtil::saved_[MODULE_MAX][LVL_COUNT] = {};
volatile UINT64 DebugUtil::spins = 0;
DebugUtil::OutFn DebugUtil::g_out = nullptr;
VOID *DebugUtil::g_outCtx = nullptr;
DebugUtil::BootArgLookupFn DebugUtil::g_bootArgLookup = nullptr;
bool DebugUtil::g_videoConsole = false;

namespace {

constexpr UINTN kKeyMax  = PIANO_BOOTARG_KEY_MAX;

BOOL ValidMod(ModuleTag mod)
{
    return (static_cast<UINT32>(mod) < static_cast<UINT32>(MODULE_MAX)) ? TRUE : FALSE;
}

BOOL ValidLvl(LevelIdx lvl)
{
    return (static_cast<UINT32>(lvl) < static_cast<UINT32>(LVL_COUNT)) ? TRUE : FALSE;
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

CHAR8 Lower(CHAR8 c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<CHAR8>(c + ('a' - 'A')) : c;
}

BOOL StrEqNoCase(const CHAR8 *a, const CHAR8 *b)
{
    while (*a != '\0' && *b != '\0') {
        if (Lower(*a) != Lower(*b)) {
            return FALSE;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

UINTN StrLenBounded(const CHAR8 *s, UINTN limit)
{
    UINTN n = 0u;
    while (n < limit && s[n] != '\0') {
        ++n;
    }
    return n;
}

BOOL ParseLevelChar(CHAR8 c, LevelIdx *out)
{
    switch (Lower(c)) {
    case 'v': *out = LVL_V; return TRUE;
    case 'd': *out = LVL_D; return TRUE;
    case 'i': *out = LVL_I; return TRUE;
    case 'w': *out = LVL_W; return TRUE;
    case 'e': *out = LVL_E; return TRUE;
    default:  return FALSE;
    }
}

BOOL ParseU64(const CHAR8 *text, UINT64 *out)
{
    UINT64 value = 0u;
    UINT32 digits = 0u;
    const CHAR8 *p = text;

    if (text == nullptr || out == nullptr) {
        return FALSE;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    if (*p == '\0') {
        return FALSE;
    }
    while (*p != '\0') {
        UINT32 nibble;
        if (*p >= '0' && *p <= '9') {
            nibble = static_cast<UINT32>(*p - '0');
        } else if (*p >= 'a' && *p <= 'f') {
            nibble = static_cast<UINT32>(*p - 'a') + 10u;
        } else if (*p >= 'A' && *p <= 'F') {
            nibble = static_cast<UINT32>(*p - 'A') + 10u;
        } else {
            return FALSE;
        }
        if ((value >> 60) != 0u) {
            return FALSE; /* overflow */
        }
        value = (value << 4) | static_cast<UINT64>(nibble);
        ++digits;
        ++p;
    }
    *out = value;
    return (digits > 0u) ? TRUE : FALSE;
}

VOID EmitTo(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *str)
{
    if (out != nullptr) {
        out(ctx, str);
        return;
    }
#if defined(DEBUGUTIL_HOSTED)
    (VOID)ctx;
    fputs(str, stderr);
#else
    if (piano_console_log_write != nullptr) {
        piano_console_log_write(str);
    }
#endif
}

VOID EmitFormat(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *fmt, ...) DEBUGUTIL_PRINTFLIKE(3, 4);
VOID EmitFormat(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *fmt, ...)
{
    CHAR8 buf[512];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    buf[sizeof(buf) - 1u] = '\0';
    EmitTo(out, ctx, buf);
}

/* Split `line` in place into at most `max` whitespace-separated tokens. */
UINT32 Tokenize(CHAR8 *line, CHAR8 **tokens, UINT32 max)
{
    UINT32 count = 0u;
    CHAR8 *p = line;

    while (*p != '\0' && count < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        tokens[count++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            ++p;
        }
        if (*p != '\0') {
            *p = '\0';
            ++p;
        }
    }
    return count;
}

const CHAR8 kLevelChars[LVL_COUNT] = { 'v', 'd', 'i', 'w', 'e' };

} /* namespace */

/* ============================================================================
 * Public API
 * ============================================================================ */

VOID DebugUtil::Init()
{
    /* Nothing to allocate or initialise: state is static and the default boot-arg lookup
     * checks the weak piano_bootarg_u64 symbol lazily.  Kept for call-site compatibility. */
}

VOID DebugUtil::Enable(bool on)
{
    const UINT32 en = on ? 1u : 0u;
    __atomic_store_n(&enabled, en, __ATOMIC_RELAXED);
    for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
        for (UINT32 l = 0u; l < static_cast<UINT32>(LVL_COUNT); ++l) {
            const UINT64 val = on ? saved_[m][l] : MASK_SUB_NONE;
            __atomic_store_n(&eff[m][l], val, __ATOMIC_RELAXED);
        }
    }
}

VOID DebugUtil::SetMask(ModuleTag mod, LevelIdx lvl, UINT64 subMask)
{
    if (ValidMod(mod) == FALSE || ValidLvl(lvl) == FALSE) {
        return;
    }
    saved_[mod][lvl] = subMask;
    const UINT64 val = IsEnabled() ? subMask : MASK_SUB_NONE;
    __atomic_store_n(&eff[mod][lvl], val, __ATOMIC_RELAXED);
}

VOID DebugUtil::SetMasks(ModuleTag mod, UINT32 levelMask, UINT64 subMask)
{
    if (ValidMod(mod) == FALSE) {
        return;
    }
    for (UINT32 l = 0u; l < static_cast<UINT32>(LVL_COUNT); ++l) {
        if ((levelMask & (1u << l)) != 0u) {
            SetMask(mod, static_cast<LevelIdx>(l), subMask);
        }
    }
}

UINT64 DebugUtil::GetMask(ModuleTag mod, LevelIdx lvl)
{
    if (ValidMod(mod) == FALSE || ValidLvl(lvl) == FALSE) {
        return MASK_SUB_NONE;
    }
    return saved_[mod][lvl];
}

VOID DebugUtil::SetBootArgLookup(BootArgLookupFn fn)
{
    __atomic_store_n(&g_bootArgLookup, fn, __ATOMIC_RELEASE);
}

VOID DebugUtil::ApplyBootArgs(ModuleTag mod, UINT32 levelMask)
{
    if (ValidMod(mod) == FALSE) {
        return;
    }
    const CHAR8 *argName = kModuleTable[mod].argName;
    BootArgLookupFn lookup = __atomic_load_n(&g_bootArgLookup, __ATOMIC_ACQUIRE);
#if !defined(DEBUGUTIL_HOSTED)
    if (lookup == nullptr && piano_bootarg_u64 != nullptr) {
        lookup = piano_bootarg_u64;
    }
#endif
    if (lookup == nullptr) {
        return;
    }

    for (UINT32 l = 0u; l < static_cast<UINT32>(LVL_COUNT); ++l) {
        CHAR8 key[kKeyMax];
        UINT64 value = 0u;
        int n;

        if ((levelMask & (1u << l)) == 0u) {
            continue;
        }
        n = snprintf(key, sizeof(key), "%s%s-%c", PIANO_BOOTARG_LOG_PREFIX, argName,
                     kLevelChars[l]);
        if (n <= 0 || static_cast<UINTN>(n) >= sizeof(key)) {
            continue;
        }
        if (lookup(key, &value) != FALSE) {
            SetMask(mod, static_cast<LevelIdx>(l), value);
        }
    }
}

VOID DebugUtil::ApplyAllBootArgs(UINT32 levelMask)
{
    for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
        ApplyBootArgs(static_cast<ModuleTag>(m), levelMask);
    }
}

VOID DebugUtil::SetOutput(OutFn out, VOID *ctx)
{
    __atomic_store_n(&g_outCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&g_out, out, __ATOMIC_RELEASE);
}

VOID DebugUtil::SetVideoConsole(bool on)
{
    __atomic_store_n(&g_videoConsole, on, __ATOMIC_RELEASE);
}

bool DebugUtil::IsVideoConsoleActive()
{
    return __atomic_load_n(&g_videoConsole, __ATOMIC_ACQUIRE);
}

const CHAR8 *DebugUtil::ModuleName(ModuleTag mod)
{
    if (ValidMod(mod) == FALSE) {
        return "?";
    }
    return kModuleTable[mod].name;
}

const CHAR8 *DebugUtil::SubName(ModuleTag mod, UINT32 subBit)
{
    if (ValidMod(mod) == FALSE) {
        return "?";
    }
    const ModuleMeta &meta = kModuleTable[mod];
    if (subBit < meta.subCount && meta.subs[subBit].bit == subBit) {
        return meta.subs[subBit].name;
    }
    for (UINT32 i = 0u; i < meta.subCount; ++i) {
        if (meta.subs[i].bit == subBit) {
            return meta.subs[i].name;
        }
    }
    return "?";
}

const DebugUtil::ModuleMeta *DebugUtil::GetModuleMeta(ModuleTag mod)
{
    if (ValidMod(mod) == FALSE) {
        return nullptr;
    }
    return &kModuleTable[mod];
}

VOID DebugUtil::LogPrintV(const CHAR8 *fmt, va_list ap)
{
    CHAR8 buf[512];
    OutFn out;
    VOID *ctx;
    int n;

    if (fmt == nullptr) {
        return;
    }
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0) {
        return;
    }
    buf[sizeof(buf) - 1u] = '\0';
    out = __atomic_load_n(&g_out, __ATOMIC_ACQUIRE);
    ctx = __atomic_load_n(&g_outCtx, __ATOMIC_ACQUIRE);
    EmitTo(out, ctx, buf);
}

VOID DebugUtil::LogPrint(const CHAR8 *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    LogPrintV(fmt, ap);
    va_end(ap);
}

VOID DebugUtil::spin(bool enable, const CHAR8 *str)
{
    if (!enable) {
        return;
    }
    LOG_ALWAYS(TAG_DEBUG, DEBUG_CORE, "spinning %s\n", (str != nullptr) ? str : "?");
    for (;;) {
        spins = static_cast<UINT64>(__atomic_add_fetch(&spins, 1u, __ATOMIC_RELAXED));
    }
}

VOID DebugUtil::panic_now(const CHAR8 *str)
{
    LOG_ALWAYS(TAG_DEBUG, DEBUG_CORE, "unconditional panic request: %s\n",
               (str != nullptr) ? str : "?");
#if defined(DEBUGUTIL_HOSTED)
    abort();
#else
    if (piano_panic_hook != nullptr) {
        piano_panic_hook((str != nullptr) ? str : "?");
    }
#endif
}

/* ============================================================================
 * Console commands: log.level / log.status / log.list / log.enable / log.screen / log.help
 * ============================================================================ */
bool DebugUtil::HandleCommand(const CHAR8 *line, OutFn out, VOID *ctx)
{
    CHAR8 copy[256];
    CHAR8 *tok[6];
    UINT32 ntok;
    const CHAR8 *p = line;

    if (line == nullptr) {
        return false;
    }
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (!(p[0] == 'l' && p[1] == 'o' && p[2] == 'g' && p[3] == '.')) {
        return false;
    }
    UINTN len = StrLenBounded(p, sizeof(copy) - 1u);
    for (UINTN i = 0u; i <= len; ++i) {
        copy[i] = p[i];
    }
    ntok = Tokenize(copy, tok, 6u);
    if (ntok == 0u) {
        return false;
    }

    if (StrEq(tok[0], "log.help") != FALSE) {
        EmitTo(out, ctx,
               "log.level <module> <v|d|i|w|e> <hex64>  set a submodule mask\n"
               "log.status                             show enabled/module state\n"
               "log.list                               list modules and submodules\n"
               "log.enable <0|1>                       master switch\n"
               "log.screen <0|1>                       early video-console mirror\n");
        return true;
    }
    if (StrEq(tok[0], "log.status") != FALSE) {
        EmitFormat(out, ctx, "log.enable=%u log.screen=%u modules=%u\n",
                   static_cast<UINT32>(IsEnabled() ? 1 : 0),
                   static_cast<UINT32>(IsVideoConsoleActive() ? 1 : 0),
                   static_cast<UINT32>(MODULE_MAX));
        return true;
    }
    if (StrEq(tok[0], "log.list") != FALSE) {
        for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
            const ModuleMeta &meta = kModuleTable[m];
            EmitFormat(out, ctx, "%s (%s):", meta.name, meta.argName);
            for (UINT32 s = 0u; s < meta.subCount; ++s) {
                EmitFormat(out, ctx, " %s=%u", meta.subs[s].name,
                           static_cast<UINT32>(meta.subs[s].bit));
            }
            EmitTo(out, ctx, "\n");
        }
        return true;
    }
    if (StrEq(tok[0], "log.enable") != FALSE) {
        if (ntok >= 2u) {
            Enable(tok[1][0] != '0');
            EmitFormat(out, ctx, "log.enable=%u\n",
                       static_cast<UINT32>(IsEnabled() ? 1 : 0));
        } else {
            EmitTo(out, ctx, "usage: log.enable <0|1>\n");
        }
        return true;
    }
    if (StrEq(tok[0], "log.screen") != FALSE) {
        if (ntok >= 2u) {
            SetVideoConsole(tok[1][0] != '0');
            EmitFormat(out, ctx, "log.screen=%u\n",
                       static_cast<UINT32>(IsVideoConsoleActive() ? 1 : 0));
        } else {
            EmitTo(out, ctx, "usage: log.screen <0|1>\n");
        }
        return true;
    }
    if (StrEq(tok[0], "log.level") != FALSE) {
        UINT64 mask = 0u;
        LevelIdx lvl = LVL_I;
        UINT32 m;
        BOOL found = FALSE;

        if (ntok < 4u || ParseLevelChar(tok[2][0], &lvl) == FALSE ||
            ParseU64(tok[3], &mask) == FALSE) {
            EmitTo(out, ctx, "usage: log.level <module> <v|d|i|w|e> <hex64>\n");
            return true;
        }
        for (m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
            if (StrEqNoCase(kModuleTable[m].argName, tok[1]) != FALSE ||
                StrEqNoCase(kModuleTable[m].name, tok[1]) != FALSE) {
                found = TRUE;
                break;
            }
        }
        if (found == FALSE) {
            EmitFormat(out, ctx, "log.level: unknown module '%s'\n", tok[1]);
            return true;
        }
        SetMask(static_cast<ModuleTag>(m), lvl, mask);
        EmitFormat(out, ctx, "log.level %s %c = 0x%llx\n", tok[1], kLevelChars[lvl],
                   static_cast<unsigned long long>(mask));
        return true;
    }
    return false;
}
