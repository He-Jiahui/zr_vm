/* Run each cutoff in a separate process; a crash must retain its phase and N. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zr_vm_core/exception.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/state.h"

typedef struct { size_t calls, cutoff, live; int armed; } Budget;
static void *budget_alloc(void *context, void *old, size_t oldSize, size_t size, TZrInt64 flag) {
    Budget *b = context;
    (void)oldSize; (void)flag;
    if (!size) { if (old) { --b->live; free(old); } return NULL; }
    if (b->armed && ++b->calls > b->cutoff) return NULL;
    int fresh = old == NULL;
    void *next = realloc(old, size);
    if (fresh && next) ++b->live;
    return next;
}
static void collect(SZrState *state, TZrPtr data) {
    (void)data;
    for (unsigned i = 0; i < 16; ++i) {
        if (!ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_OBJECT))
            ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
    }
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
}
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    Budget budget = {0};
    int init = strcmp(argv[1], "init") == 0;
    if (!init && strcmp(argv[1], "gc") != 0) return 2;
    budget.cutoff = (size_t)strtoull(argv[2], NULL, 10);
    budget.armed = init;
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *global = ZrCore_GlobalState_New(budget_alloc, &budget, 19, &callbacks);
    if (!init && !global) return 1;
    EZrThreadStatus status = ZR_THREAD_STATUS_FINE;
    if (global && !init) {
        budget.armed = 1;
        status = ZrCore_Exception_TryRun(global->mainThreadState, collect, NULL);
    }
    budget.armed = 0;
    if (global) ZrCore_GlobalState_Free(global);
    printf("calls=%zu live=%zu status=%d\n", budget.calls, budget.live, (int)status);
    return (!global && budget.calls <= budget.cutoff) || budget.live || (status != ZR_THREAD_STATUS_FINE && status != ZR_THREAD_STATUS_MEMORY_ERROR);
}
