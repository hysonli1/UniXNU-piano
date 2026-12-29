/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano-top.c — L5 Plan C+ userland telemetry CLI (truthful PowerTelemetryContract consumer). */
#include "types.h"
#include "PowerTelemetryContract.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

typedef struct PianoTopState {
    CHAR8            board[64];
    CHAR8            soc[64];
    BOOL             hasTempEacc;
    INT64            tempEaccMc;
    BOOL             hasTempPacc;
    INT64            tempPaccMc;
    BOOL             hasTempGpu;
    INT64            tempGpuMc;
    BOOL             hasTempBatt;
    INT64            tempBattMc;
    BOOL             hasFreqGpu;
    UINT64           freqGpuKhz;
    BOOL             hasDarkIdle;
    UINT64           darkIdleMask;
    PianoPowerSample power;
} PianoTopState;

static void copyStr(CHAR8 *dst, BYTES cap, const CHAR8 *src)
{
    BYTES i = 0u;
    if (dst == NULL || cap == 0u) {
        return;
    }
    if (src != NULL) {
        while (src[i] != '\0' && i + 1u < cap) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

static BOOL parseI64(const CHAR8 *s, INT64 *out)
{
    char *end = NULL;
    long long v;
    if (s == NULL || *s == '\0' || out == NULL) {
        return (BOOL)0;
    }
    errno = 0;
    v = strtoll(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') {
        return (BOOL)0;
    }
    *out = (INT64)v;
    return (BOOL)1;
}

static BOOL parseU64(const CHAR8 *s, UINT64 *out)
{
    char *end = NULL;
    unsigned long long v;
    if (s == NULL || *s == '\0' || *s == '-' || out == NULL) {
        return (BOOL)0;
    }
    errno = 0;
    v = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') {
        return (BOOL)0;
    }
    *out = (UINT64)v;
    return (BOOL)1;
}

static void trimLine(CHAR8 *line)
{
    BYTES len = strlen(line);
    while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r' ||
                        line[len - 1u] == ' ' || line[len - 1u] == '\t')) {
        line[--len] = '\0';
    }
}

static void applyKvLine(PianoTopState *st, CHAR8 *line)
{
    CHAR8 *eq;
    CHAR8 *key;
    CHAR8 *val;
    INT64 iv = 0;
    UINT64 uv = 0u;

    trimLine(line);
    key = line;
    while (*key == ' ' || *key == '\t') {
        ++key;
    }
    if (*key == '\0' || *key == '#') {
        return;
    }
    eq = strchr(key, '=');
    if (eq == NULL) {
        return;
    }
    *eq = '\0';
    val = eq + 1;

    if (strcmp(key, "board") == 0) {
        copyStr(st->board, sizeof(st->board), val);
    } else if (strcmp(key, "soc") == 0) {
        copyStr(st->soc, sizeof(st->soc), val);
    } else if (strcmp(key, "temp.eacc_mc") == 0 && parseI64(val, &iv)) {
        st->hasTempEacc = (BOOL)1;
        st->tempEaccMc = iv;
    } else if (strcmp(key, "temp.pacc_mc") == 0 && parseI64(val, &iv)) {
        st->hasTempPacc = (BOOL)1;
        st->tempPaccMc = iv;
    } else if (strcmp(key, "temp.gpu_mc") == 0 && parseI64(val, &iv)) {
        st->hasTempGpu = (BOOL)1;
        st->tempGpuMc = iv;
    } else if (strcmp(key, "temp.batt_mc") == 0 && parseI64(val, &iv)) {
        st->hasTempBatt = (BOOL)1;
        st->tempBattMc = iv;
    } else if (strcmp(key, "freq.gpu_khz") == 0 && parseU64(val, &uv)) {
        st->hasFreqGpu = (BOOL)1;
        st->freqGpuKhz = uv;
    } else if (strcmp(key, "dark_idle.mask") == 0 && parseU64(val, &uv)) {
        st->hasDarkIdle = (BOOL)1;
        st->darkIdleMask = uv;
    } else if (strcmp(key, "batt.source_known") == 0 && parseI64(val, &iv)) {
        st->power.sourceKnown = (BOOL)(iv != 0);
    } else if (strcmp(key, "batt.online") == 0 && parseI64(val, &iv)) {
        st->power.online = (BOOL)(iv != 0);
    } else if (strcmp(key, "batt.pack0_mv") == 0 && parseI64(val, &iv)) {
        st->power.pack0Valid = (BOOL)1;
        st->power.pack0Mv = (INT32)iv;
    } else if (strcmp(key, "batt.pack0_ma") == 0 && parseI64(val, &iv)) {
        st->power.pack0Valid = (BOOL)1;
        st->power.pack0Ma = (INT32)iv;
    } else if (strcmp(key, "batt.pack1_mv") == 0 && parseI64(val, &iv)) {
        st->power.pack1Valid = (BOOL)1;
        st->power.pack1Mv = (INT32)iv;
    } else if (strcmp(key, "batt.pack1_ma") == 0 && parseI64(val, &iv)) {
        st->power.pack1Valid = (BOOL)1;
        st->power.pack1Ma = (INT32)iv;
    } else if (strcmp(key, "power.input_measured") == 0 && parseI64(val, &iv)) {
        st->power.inputMeasured = (BOOL)(iv != 0);
    } else if (strcmp(key, "power.input_mv") == 0 && parseU64(val, &uv)) {
        st->power.inputMv = (UINT32)uv;
    } else if (strcmp(key, "power.input_ma") == 0 && parseU64(val, &uv)) {
        st->power.inputMa = (UINT32)uv;
    } else if (strcmp(key, "power.contract_mv") == 0 && parseU64(val, &uv)) {
        st->power.contractMv = (UINT32)uv;
    } else if (strcmp(key, "power.contract_ma") == 0 && parseU64(val, &uv)) {
        st->power.contractMa = (UINT32)uv;
    }
}

static void parseBuffer(PianoTopState *st, const CHAR8 *text)
{
    CHAR8 line[256];
    const CHAR8 *p = text;

    while (p != NULL && *p != '\0') {
        BYTES n = 0u;
        while (p[n] != '\0' && p[n] != '\n' && n + 1u < sizeof(line)) {
            line[n] = p[n];
            ++n;
        }
        line[n] = '\0';
        applyKvLine(st, line);
        p += n;
        if (*p == '\n') {
            ++p;
        } else if (n + 1u >= sizeof(line)) {
            while (*p != '\0' && *p != '\n') {
                ++p;
            }
            if (*p == '\n') {
                ++p;
            }
        }
    }
}

static BOOL parseStream(PianoTopState *st, FILE *fp)
{
    CHAR8 line[256];
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        applyKvLine(st, line);
    }
    return ferror(fp) ? (BOOL)0 : (BOOL)1;
}

static const CHAR8 *powerSourceName(PianoPowerSource src)
{
    switch (src) {
    case PIANO_POWER_SRC_INPUT: return "input";
    case PIANO_POWER_SRC_LOAD:  return "load";
    case PIANO_POWER_SRC_NET:   return "net";
    default:                    return "unknown";
    }
}

static void printJsonStrOrNull(FILE *out, const CHAR8 *s)
{
    const CHAR8 *p = s;
    if (s == NULL || s[0] == '\0') {
        fputs("null", out);
        return;
    }
    fputc('"', out);
    while (*p != '\0') {
        if (*p == '"' || *p == '\\') {
            fputc('\\', out);
            fputc(*p, out);
        } else if ((unsigned char)*p >= 0x20u) {
            fputc(*p, out);
        }
        ++p;
    }
    fputc('"', out);
}

static void emitJson(FILE *out, const PianoTopState *st, const PianoPowerDisplay *d)
{
    fputs("{\n", out);
    fputs("  \"board\": ", out);
    printJsonStrOrNull(out, st->board);
    fputs(",\n  \"soc\": ", out);
    printJsonStrOrNull(out, st->soc);

    fputs(",\n  \"temp_eacc_mc\": ", out);
    if (st->hasTempEacc) fprintf(out, "%lld", (long long)st->tempEaccMc); else fputs("null", out);
    fputs(",\n  \"temp_pacc_mc\": ", out);
    if (st->hasTempPacc) fprintf(out, "%lld", (long long)st->tempPaccMc); else fputs("null", out);
    fputs(",\n  \"temp_gpu_mc\": ", out);
    if (st->hasTempGpu) fprintf(out, "%lld", (long long)st->tempGpuMc); else fputs("null", out);
    fputs(",\n  \"temp_batt_mc\": ", out);
    if (st->hasTempBatt) fprintf(out, "%lld", (long long)st->tempBattMc); else fputs("null", out);
    fputs(",\n  \"freq_gpu_khz\": ", out);
    if (st->hasFreqGpu) fprintf(out, "%llu", (unsigned long long)st->freqGpuKhz); else fputs("null", out);
    fputs(",\n  \"dark_idle_mask\": ", out);
    if (st->hasDarkIdle) fprintf(out, "%llu", (unsigned long long)st->darkIdleMask); else fputs("null", out);

    fprintf(out, ",\n  \"primary_source\": \"%s\"", powerSourceName(d->primarySource));
    fputs(",\n  \"primary_mw\": ", out);
    if (d->primarySource != PIANO_POWER_SRC_UNKNOWN) fprintf(out, "%d", (int)d->primaryMw); else fputs("null", out);
    fputs(",\n  \"battery_known\": ", out);
    fputs(d->batteryKnown ? "true" : "false", out);
    fputs(",\n  \"battery_power_mw\": ", out);
    if (d->batteryKnown) fprintf(out, "%d", (int)d->batteryPowerMw); else fputs("null", out);
    fputs(",\n  \"system_power_in_mw\": ", out);
    if (d->systemPowerInMw > 0u) fprintf(out, "%u", (unsigned)d->systemPowerInMw); else fputs("null", out);
    fprintf(out, ",\n  \"show_system_load\": %s", d->showSystemLoad ? "true" : "false");
    fputs(",\n  \"system_load_mw\": ", out);
    if (d->showSystemLoad) fprintf(out, "%u", (unsigned)d->systemLoadMw); else fputs("null", out);
    fprintf(out, ",\n  \"show_contract\": %s", d->showContract ? "true" : "false");
    fputs(",\n  \"contract_mw\": ", out);
    if (d->showContract) {
        const UINT32 cmw = (UINT32)(((UINT64)st->power.contractMv * (UINT64)st->power.contractMa + 500u) / 1000u);
        fprintf(out, "%u", (unsigned)cmw);
    } else {
        fputs("null", out);
    }
    fputs("\n}\n", out);
}

static void emitText(FILE *out, const PianoTopState *st, const PianoPowerDisplay *d)
{
    fprintf(out, "piano-top: board=%s soc=%s\n",
            st->board[0] ? st->board : "unknown",
            st->soc[0] ? st->soc : "unknown");
    fprintf(out, "thermals: eacc=");
    if (st->hasTempEacc) fprintf(out, "%lldmC", (long long)st->tempEaccMc); else fputs("n/a", out);
    fputs(" pacc=", out);
    if (st->hasTempPacc) fprintf(out, "%lldmC", (long long)st->tempPaccMc); else fputs("n/a", out);
    fputs(" gpu=", out);
    if (st->hasTempGpu) fprintf(out, "%lldmC", (long long)st->tempGpuMc); else fputs("n/a", out);
    fputs(" batt=", out);
    if (st->hasTempBatt) fprintf(out, "%lldmC", (long long)st->tempBattMc); else fputs("n/a", out);
    fputc('\n', out);

    fputs("gpu: freq=", out);
    if (st->hasFreqGpu) fprintf(out, "%llukHz", (unsigned long long)st->freqGpuKhz); else fputs("n/a", out);
    fputs(" dark_idle=", out);
    if (st->hasDarkIdle) fprintf(out, "0x%llx", (unsigned long long)st->darkIdleMask); else fputs("n/a", out);
    fputc('\n', out);

    fprintf(out, "power: primary=%s", powerSourceName(d->primarySource));
    if (d->primarySource != PIANO_POWER_SRC_UNKNOWN) {
        fprintf(out, "(%dmW)", (int)d->primaryMw);
    }
    if (d->batteryKnown) {
        fprintf(out, " batt=%dmW", (int)d->batteryPowerMw);
    } else {
        fputs(" batt=unknown", out);
    }
    if (d->systemPowerInMw > 0u) {
        fprintf(out, " in=%umW", (unsigned)d->systemPowerInMw);
    }
    if (d->showSystemLoad) {
        fprintf(out, " load=%umW", (unsigned)d->systemLoadMw);
    }
    if (d->showContract) {
        const UINT32 cmw = (UINT32)(((UINT64)st->power.contractMv * (UINT64)st->power.contractMa + 500u) / 1000u);
        fprintf(out, " contract=%umW(unmeasured-ibus)", (unsigned)cmw);
    }
    fputc('\n', out);
}

static int runSelfTest(void)
{
    int checks = 0;
    int fails = 0;
    PianoTopState st;
    PianoPowerDisplay d;

#define ST_CHECK(expr) do { ++checks; if (!(expr)) { ++fails; fprintf(stderr, "FAIL: %s\n", #expr); } } while (0)

    /* 1. Unknown snapshot never fabricates 0 W. */
    memset(&st, 0, sizeof(st));
    parseBuffer(&st, "board=piano\nsoc=SM8750\n");
    pianoPowerCompute(&st.power, &d);
    ST_CHECK(strcmp(st.board, "piano") == 0);
    ST_CHECK(strcmp(st.soc, "SM8750") == 0);
    ST_CHECK(!d.batteryKnown);
    ST_CHECK(d.primarySource == PIANO_POWER_SRC_UNKNOWN);
    ST_CHECK(!d.showSystemLoad);

    /* 2. Online contract-only (no measured IBUS): never claims contract as input or load. */
    memset(&st, 0, sizeof(st));
    parseBuffer(&st,
                "batt.source_known=1\nbatt.online=1\n"
                "batt.pack0_mv=4000\nbatt.pack0_ma=-1000\n"
                "batt.pack1_mv=4000\nbatt.pack1_ma=-500\n"
                "power.contract_mv=9000\npower.contract_ma=3000\n");
    pianoPowerCompute(&st.power, &d);
    ST_CHECK(d.batteryKnown && d.batteryPowerMw == -6000);
    ST_CHECK(d.systemPowerInMw == 0u && !d.showSystemLoad && d.showContract);
    ST_CHECK(d.primarySource == PIANO_POWER_SRC_NET && d.primaryMw == -6000);

    /* 3. Online with measured IBUS + thermals/GPU/dark-idle. */
    memset(&st, 0, sizeof(st));
    parseBuffer(&st,
                "temp.eacc_mc=41000\ntemp.pacc_mc=44500\ntemp.gpu_mc=39000\ntemp.batt_mc=31200\n"
                "freq.gpu_khz=600000\ndark_idle.mask=0x5\n"
                "batt.source_known=1\nbatt.online=1\n"
                "batt.pack0_mv=4000\nbatt.pack0_ma=1000\n"
                "batt.pack1_mv=4000\nbatt.pack1_ma=1000\n"
                "power.input_measured=1\npower.input_mv=9000\npower.input_ma=2000\n");
    pianoPowerCompute(&st.power, &d);
    ST_CHECK(st.hasTempEacc && st.tempEaccMc == 41000);
    ST_CHECK(st.hasTempPacc && st.tempPaccMc == 44500);
    ST_CHECK(st.hasTempGpu && st.tempGpuMc == 39000);
    ST_CHECK(st.hasTempBatt && st.tempBattMc == 31200);
    ST_CHECK(st.hasFreqGpu && st.freqGpuKhz == 600000u);
    ST_CHECK(st.hasDarkIdle && st.darkIdleMask == 0x5u);
    ST_CHECK(d.systemPowerInMw == 18000u && d.batteryPowerMw == 8000);
    ST_CHECK(d.showSystemLoad && d.systemLoadMw == 10000u && !d.showContract);
    ST_CHECK(d.primarySource == PIANO_POWER_SRC_INPUT && d.primaryMw == 18000);

    /* 4. Offline battery discharge. */
    memset(&st, 0, sizeof(st));
    parseBuffer(&st,
                "batt.source_known=1\nbatt.online=0\n"
                "batt.pack0_mv=4000\nbatt.pack0_ma=-1500\n"
                "batt.pack1_mv=4000\nbatt.pack1_ma=-500\n");
    pianoPowerCompute(&st.power, &d);
    ST_CHECK(d.batteryKnown && d.batteryPowerMw == -8000);
    ST_CHECK(d.showSystemLoad && d.systemLoadMw == 8000u);
    ST_CHECK(d.primarySource == PIANO_POWER_SRC_LOAD && d.primaryMw == 8000);

#undef ST_CHECK
    if (fails != 0) {
        fprintf(stderr, "piano-top self-test: %d of %d checks failed\n", fails, checks);
        return 1;
    }
    printf("piano-top self-test: PASS: %d checks\n", checks);
    return 0;
}

static int readSysctlSnapshot(const CHAR8 *name, PianoTopState *st)
{
#if defined(__APPLE__)
    size_t sz = 0u;
    CHAR8 *buf = NULL;
    if (sysctlbyname(name, NULL, &sz, NULL, 0u) != 0 || sz == 0u || sz > 65536u) {
        fprintf(stderr, "piano-top: sysctl '%s' unavailable: %s\n", name, strerror(errno));
        return 1;
    }
    buf = (CHAR8 *)malloc(sz + 1u);
    if (buf == NULL) {
        fprintf(stderr, "piano-top: out of memory\n");
        return 1;
    }
    if (sysctlbyname(name, buf, &sz, NULL, 0u) != 0) {
        fprintf(stderr, "piano-top: failed to read sysctl '%s': %s\n", name, strerror(errno));
        free(buf);
        return 1;
    }
    buf[sz] = '\0';
    parseBuffer(st, buf);
    free(buf);
    return 0;
#else
    (VOID)name;
    (VOID)st;
    fprintf(stderr, "piano-top: --sysctl is only supported on macOS/Darwin\n");
    return 1;
#endif
}

int main(int argc, char **argv)
{
    const CHAR8 *inputPath = NULL;
    const CHAR8 *sysctlName = "machdep.piano.observe";
    BOOL useStdin = (BOOL)0;
    BOOL useJson = (BOOL)0;
    BOOL useSysctl = (BOOL)0;
    BOOL selfTest = (BOOL)0;
    int i;
    PianoTopState st;
    PianoPowerDisplay d;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--stdin") == 0) {
            useStdin = (BOOL)1;
        } else if (strcmp(argv[i], "--json") == 0) {
            useJson = (BOOL)1;
        } else if (strcmp(argv[i], "--self-test") == 0) {
            selfTest = (BOOL)1;
        } else if (strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
            inputPath = argv[++i];
        } else if (strcmp(argv[i], "--sysctl") == 0 && i + 1 < argc) {
            sysctlName = argv[++i];
            useSysctl = (BOOL)1;
        } else {
            fprintf(stderr, "usage: piano-top [--input <file> | --stdin | --sysctl <name>] [--json] [--self-test]\n");
            return 2;
        }
    }

    if (selfTest) {
        return runSelfTest();
    }

    memset(&st, 0, sizeof(st));
    if (useStdin) {
        if (!parseStream(&st, stdin)) {
            fprintf(stderr, "piano-top: read error on stdin\n");
            return 1;
        }
    } else if (inputPath != NULL) {
        FILE *fp = fopen(inputPath, "r");
        if (fp == NULL) {
            fprintf(stderr, "piano-top: cannot open '%s': %s\n", inputPath, strerror(errno));
            return 1;
        }
        if (!parseStream(&st, fp)) {
            fclose(fp);
            fprintf(stderr, "piano-top: read error on '%s'\n", inputPath);
            return 1;
        }
        fclose(fp);
    } else {
        (VOID)useSysctl;
        if (readSysctlSnapshot(sysctlName, &st) != 0) {
            return 1;
        }
    }

    pianoPowerCompute(&st.power, &d);
    if (useJson) {
        emitJson(stdout, &st, &d);
    } else {
        emitText(stdout, &st, &d);
    }
    return 0;
}
