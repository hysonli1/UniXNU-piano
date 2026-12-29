/*
 * DebugUtil.h — UniXNU-piano common logging framework v2.
 *
 * Usage:
 *   // One-time module setup: masks start all-zero (quiet). A module sets its defaults and
 *   // lets the `piano-log-<arg>-{v,d,i,w,e}=<hex64>` boot args override them.
 *   DebugUtil::SetMasks(TAG_CORE, MASK_I | MASK_W | MASK_E, MASK_SUB_ALL);
 *   DebugUtil::ApplyBootArgs(TAG_CORE, MASK_ALL);
 *
 *   LOG_INFO(TAG_CORE, CORE_INIT, "mapped iova=0x%llx\n", iova);
 *   LOG_ALWAYS(TAG_CORE, CORE_INIT, "desktop ready\n");
 *
 * Design:
 *   - strong typing: ModuleTag + per-module submodule enum (DebugTags.def), so a wrong
 *     module/submodule pair is a compile error;
 *   - the hot path is one relaxed 64-bit load + bit test on eff[mod][lvl];
 *   - zero heap, zero static constructors (all globals are zero-initialised .bss);
 *   - output is a callback (OutFn), so L0 has no dependency on kprintf / IOKit / USB;
 *   - host tests compile the same code with DEBUGUTIL_HOSTED and install an OutFn.
 */
#ifndef DEBUGUTIL_H
#define DEBUGUTIL_H

#include "types.h"
#include <stdarg.h>

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__GNUC__) || defined(__clang__)
#  define DEBUGUTIL_UNLIKELY(x)     __builtin_expect(!!(x), 0)
#  define DEBUGUTIL_PRINTFLIKE(f,a) __attribute__((format(printf, f, a)))
#else
#  define DEBUGUTIL_UNLIKELY(x)     (x)
#  define DEBUGUTIL_PRINTFLIKE(f,a)
#endif

#define DEBUGUTIL_STR_(x)           #x
#define DEBUGUTIL_STR(x)            DEBUGUTIL_STR_(x)

/* ============================================================================
 * 0. Boot-arg format constants (formerly PianoCoreBootArgs.h)
 *
 * macOS 27's legacy `kern.bootargs` sysctl exposes the command line through a
 * fixed 1024-byte buffer (1023 usable bytes + NUL).  Keep the total requested
 * command line within PIANO_BOOTARG_LEGACY_TEXT_MAX bytes and leave headroom
 * for XNU's own appended arguments.
 * ============================================================================ */
#define PIANO_BOOTARG_LEGACY_TEXT_MAX    1023u /* usable characters before truncation */
#define PIANO_BOOTARG_LEGACY_BUFFER_MAX  1024u /* including the terminating NUL */
#define PIANO_BOOTARG_KEY_MAX            40u   /* longest key we construct, including NUL */

/* `piano-log-<module>-<v|d|i|w|e>=<hex64>`: per-module, per-level submodule bitmask.
 * `<module>` is the third column of debug/DebugTags.def (the short argName). */
#define PIANO_BOOTARG_LOG_PREFIX         "piano-log-"
#define PIANO_BOOTARG_LOG_LEVEL_V        'v'
#define PIANO_BOOTARG_LOG_LEVEL_D        'd'
#define PIANO_BOOTARG_LOG_LEVEL_I        'i'
#define PIANO_BOOTARG_LOG_LEVEL_W        'w'
#define PIANO_BOOTARG_LOG_LEVEL_E        'e'

/* Submodule bit number -> single-bit 64-bit mask, for module default masks. */
#define DEBUGUTIL_SUB_BIT(sub)      (1ULL << static_cast<UINT32>(sub))

/* ============================================================================
 * 1. Module and submodule enums (expanded from DebugTags.def)
 * ============================================================================ */
enum ModuleTag : UINT32 {
#define MODULE_TAG(id, name, arg)   id,
#define MODULE_SUB(sub, name, bit)
#define MODULE_TAG_END()
#include "DebugTags.def"
#undef MODULE_TAG
#undef MODULE_SUB
#undef MODULE_TAG_END
    MODULE_MAX
};

template <ModuleTag Mod>
struct ModuleSubTrait;

#define MODULE_TAG(id, name, arg)                                               \
    enum SubOf_##id : UINT32 {
#define MODULE_SUB(sub, name, bit)                                              \
        sub = (bit),
#define MODULE_TAG_END()                                                        \
    };
#include "DebugTags.def"
#undef MODULE_TAG
#undef MODULE_SUB
#undef MODULE_TAG_END

#define MODULE_TAG(id, name, arg)                                               \
    template <> struct ModuleSubTrait<id> { typedef SubOf_##id Type; };
#define MODULE_SUB(sub, name, bit)
#define MODULE_TAG_END()
#include "DebugTags.def"
#undef MODULE_TAG
#undef MODULE_SUB
#undef MODULE_TAG_END

/* ============================================================================
 * 2. Levels: array row (LevelIdx) vs multi-level bitmask (LevelMask)
 * ============================================================================ */
enum LevelIdx : UINT32 {
    LVL_V     = 0,
    LVL_D     = 1,
    LVL_I     = 2,
    LVL_W     = 3,
    LVL_E     = 4,
    LVL_COUNT = 5
};

enum LevelMask : UINT32 {
    MASK_NONE = 0u,
    MASK_V    = (1u << LVL_V),
    MASK_D    = (1u << LVL_D),
    MASK_I    = (1u << LVL_I),
    MASK_W    = (1u << LVL_W),
    MASK_E    = (1u << LVL_E),
    MASK_ALL  = MASK_V | MASK_D | MASK_I | MASK_W | MASK_E
};

static constexpr UINT64 MASK_SUB_NONE = 0ULL;
static constexpr UINT64 MASK_SUB_ALL  = ~0ULL;

/* ============================================================================
 * 3. Compile-time pruning of VERBOSE / DEBUG.
 *    Debug/Development/host builds keep them; Release strips the call and its format string.
 * ============================================================================ */
#if defined(DEBUGUTIL_RELEASE) ||                                                \
    (!defined(DEBUG) && !defined(DEVELOPMENT) && !defined(DEBUGUTIL_HOSTED))
#  ifndef PIANO_COMPILE_LOG_V
#    define PIANO_COMPILE_LOG_V 0
#  endif
#  ifndef PIANO_COMPILE_LOG_D
#    define PIANO_COMPILE_LOG_D 0
#  endif
#else
#  ifndef PIANO_COMPILE_LOG_V
#    define PIANO_COMPILE_LOG_V 1
#  endif
#  ifndef PIANO_COMPILE_LOG_D
#    define PIANO_COMPILE_LOG_D 1
#  endif
#endif

/* ============================================================================
 * 4. DebugUtil
 * ============================================================================ */
class DebugUtil {
public:
    struct SubMeta {
        const CHAR8 *name;
        UINT8        bit;
    };

    struct ModuleMeta {
        const CHAR8   *name;    /* log name, e.g. "GPU" */
        const CHAR8   *argName; /* boot-arg short name, e.g. "gpu" */
        const SubMeta *subs;
        UINT32         subCount;
    };

    /* Console output callback; L0 never calls kprintf directly. */
    typedef VOID (*OutFn)(VOID *ctx, const CHAR8 *str);
    /* Looks up an integer-valued boot argument. Returns TRUE and sets *out on a hit. */
    typedef BOOL (*BootArgLookupFn)(const CHAR8 *key, UINT64 *out);

    /* Global master switch (1 = obey per-module masks; 0 = silence all controlled logs). */
    static UINT32 enabled;

    /* Hot-path table: eff[mod][lvl] bit k == 1 allows submodule bit k at that level. */
    alignas(64) static UINT64 eff[MODULE_MAX][LVL_COUNT];

    static volatile UINT64 spins;

    template <ModuleTag Mod>
    static inline bool ShouldLog(LevelIdx lvl, typename ModuleSubTrait<Mod>::Type sub)
    {
        const UINT32 bit = static_cast<UINT32>(sub);
        if (static_cast<UINT32>(Mod) >= static_cast<UINT32>(MODULE_MAX) ||
            static_cast<UINT32>(lvl) >= static_cast<UINT32>(LVL_COUNT) || bit >= 64u) {
            return false;
        }
        return ((__atomic_load_n(&eff[Mod][lvl], __ATOMIC_RELAXED) >> bit) & 1ULL) != 0ULL;
    }

    static inline bool ShouldLog(ModuleTag mod, LevelIdx lvl, UINT32 subBit)
    {
        if (static_cast<UINT32>(mod) >= static_cast<UINT32>(MODULE_MAX) ||
            static_cast<UINT32>(lvl) >= static_cast<UINT32>(LVL_COUNT) || subBit >= 64u) {
            return false;
        }
        return ((__atomic_load_n(&eff[mod][lvl], __ATOMIC_RELAXED) >> subBit) & 1ULL) != 0ULL;
    }

    static inline bool IsEnabled()
    {
        return __atomic_load_n(&enabled, __ATOMIC_RELAXED) != 0u;
    }

    /* Idempotent global init; installs the default boot-arg lookup on a kernel build. */
    static VOID Init();

    /* Master switch; disabling clears eff (saved_ keeps the configuration for re-enable). */
    static VOID Enable(bool on);

    /* Single-level / multi-level submodule mask. */
    static VOID   SetMask(ModuleTag mod, LevelIdx lvl, UINT64 subMask);
    static VOID   SetMasks(ModuleTag mod, UINT32 levelMask, UINT64 subMask);
    static UINT64 GetMask(ModuleTag mod, LevelIdx lvl);

    /* Query `piano-log-<argName>-<v|d|i|w|e>` and override the matching level masks. */
    static VOID ApplyBootArgs(ModuleTag mod, UINT32 levelMask = MASK_ALL);

    /* Apply the precise per-module boot-arg masks for every registered module. */
    static VOID ApplyAllBootArgs(UINT32 levelMask = MASK_ALL);

    /* Boot-arg lookup seam (host tests install a table; kernel default uses the weak
     * piano_bootarg_u64 symbol when the platform provides it). */
    static VOID SetBootArgLookup(BootArgLookupFn fn);

    /* Output seam: NULL restores the default (host stderr / kernel weak console writer). */
    static VOID SetOutput(OutFn out, VOID *ctx);

    /* Early on-screen console mirror flag. */
    static VOID SetVideoConsole(bool on);
    static bool IsVideoConsoleActive();

    /* Metadata. */
    static const CHAR8      *ModuleName(ModuleTag mod);
    static const CHAR8      *SubName(ModuleTag mod, UINT32 subBit);
    static const ModuleMeta *GetModuleMeta(ModuleTag mod);

    /* Uniform output entry point (formats into a stack buffer, then calls the OutFn). */
    static VOID LogPrint(const CHAR8 *fmt, ...) DEBUGUTIL_PRINTFLIKE(1, 2);
    static VOID LogPrintV(const CHAR8 *fmt, va_list ap);

    /* Console commands: log.level / log.status / log.list / log.enable / log.screen / log.help.
     * Returns true when `line` was a log.* command. */
    static bool HandleCommand(const CHAR8 *line, OutFn out, VOID *ctx);

    /* Breakpoint helper: logs and increments spins forever when enable is true. */
    static VOID spin(bool enable, const CHAR8 *str);

    /* Unconditional diagnostic (host: abort; kernel: weak piano_panic_hook or no-op). */
    static VOID panic_now(const CHAR8 *str);

private:
    static UINT64           saved_[MODULE_MAX][LVL_COUNT];
    static const ModuleMeta kModuleTable[MODULE_MAX];
    static OutFn            g_out;
    static VOID            *g_outCtx;
    static BootArgLookupFn  g_bootArgLookup;
    static bool             g_videoConsole;
};

/* ============================================================================
 * 5. Logging macros (always carry module + submodule; no legacy variants)
 * ============================================================================ */
#if defined(__FILE_NAME__)
#  define PIANO_DEBUG_FILE() (__FILE_NAME__)
#else
static inline const CHAR8 *pianoDebugFileBase(const CHAR8 *path)
{
    const CHAR8 *base = path;
    while (*path != '\0') {
        if (*path == '/' || *path == '\\') {
            base = path + 1;
        }
        path++;
    }
    return base;
}
#  define PIANO_DEBUG_FILE() pianoDebugFileBase(__FILE__)
#endif

#define LOG_AT_(MOD, LVL_IDX, LVL_STR, SUB, FMT, ...)                            \
    do {                                                                         \
        const ::ModuleSubTrait<(MOD)>::Type piano_log_sub_ = (SUB);              \
        if (DEBUGUTIL_UNLIKELY(::DebugUtil::ShouldLog<(MOD)>((LVL_IDX), piano_log_sub_))) { \
            ::DebugUtil::LogPrint(                                               \
                "[" LVL_STR " %s::%s] %s:" DEBUGUTIL_STR(__LINE__) " %s() " FMT, \
                ::DebugUtil::ModuleName((MOD)),                                  \
                ::DebugUtil::SubName((MOD), static_cast<UINT32>(piano_log_sub_)),\
                PIANO_DEBUG_FILE(), __func__, ##__VA_ARGS__);                    \
        }                                                                        \
    } while (0)

#define LOG_ALWAYS(MOD, SUB, FMT, ...)                                           \
    do {                                                                         \
        const ::ModuleSubTrait<(MOD)>::Type piano_log_sub_ = (SUB);              \
        ::DebugUtil::LogPrint(                                                   \
            "[A %s::%s] %s:" DEBUGUTIL_STR(__LINE__) " %s() " FMT,               \
            ::DebugUtil::ModuleName((MOD)),                                      \
            ::DebugUtil::SubName((MOD), static_cast<UINT32>(piano_log_sub_)),    \
            PIANO_DEBUG_FILE(), __func__, ##__VA_ARGS__);                        \
    } while (0)

#if PIANO_COMPILE_LOG_V
#  define LOG_VERBOSE(MOD, SUB, FMT, ...) LOG_AT_(MOD, LVL_V, "V", SUB, FMT, ##__VA_ARGS__)
#else
#  define LOG_VERBOSE(MOD, SUB, FMT, ...) do { } while (0)
#endif

#if PIANO_COMPILE_LOG_D
#  define LOG_DEBUG(MOD, SUB, FMT, ...)   LOG_AT_(MOD, LVL_D, "D", SUB, FMT, ##__VA_ARGS__)
#else
#  define LOG_DEBUG(MOD, SUB, FMT, ...)   do { } while (0)
#endif

#define LOG_INFO(MOD, SUB, FMT, ...)      LOG_AT_(MOD, LVL_I, "I", SUB, FMT, ##__VA_ARGS__)
#define LOG_WARN(MOD, SUB, FMT, ...)      LOG_AT_(MOD, LVL_W, "W", SUB, FMT, ##__VA_ARGS__)
#define LOG_ERROR(MOD, SUB, FMT, ...)     LOG_AT_(MOD, LVL_E, "E", SUB, FMT, ##__VA_ARGS__)

#endif /* DEBUGUTIL_H */
