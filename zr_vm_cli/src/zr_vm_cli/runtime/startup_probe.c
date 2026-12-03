#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "runtime/startup_probe.h"
#include "zr_vm_parser/compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static double time_us(void) {
#ifdef _WIN32
    LARGE_INTEGER tick, hz;
    if (!QueryPerformanceFrequency(&hz) || !QueryPerformanceCounter(&tick)) return 0;
    return (double)tick.QuadPart * 1e6 / (double)hz.QuadPart;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1000;
#endif
}

/* The CLI starts and compiles its entry on one thread. Keep a worker or
 * nested compiler invocation from duplicating the entry interval. */
#ifdef _MSC_VER
#define PROBE_LOCAL __declspec(thread)
#else
#define PROBE_LOCAL _Thread_local
#endif
static PROBE_LOCAL double start;
static PROBE_LOCAL unsigned depth;
static PROBE_LOCAL int reported;
void ZrCli_StartupProbe_Begin(void) {
    const char *value = getenv("ZR_VM_MEASURE_STARTUP");
    start = value && !strcmp(value, "1") ? time_us() : 0;
    depth = 0; reported = 0;
}
static SZrFunction *compile_timed(SZrState *state, const char *source, TZrSize length, SZrString *name) {
    if (!start || reported) return ZrParser_Source_Compile(state, source, length, name);
    double enter = time_us();
    ++depth;
    SZrFunction *fn = ZrParser_Source_Compile(state, source, length, name);
    if (!--depth && fn) {
        double end = time_us();
        fprintf(stderr, "zr.startup entry_ready_us=%.0f parse_compile_us=%.0f\n", end - start, end - enter);
        reported = 1;
    }
    return fn;
}
void ZrCli_StartupProbe_Attach(SZrGlobalState *global) {
    if (start && global->compileSource == ZrParser_Source_Compile) global->compileSource = compile_timed;
}
