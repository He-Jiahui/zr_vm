#include "tiered_bridge.h"
#include <string.h>
#include "zr_vm_core/gc_domain.h"
#include "zr_vm_core/global.h"

SZrJitOptions ZrJit_DefaultOptions(void) {
    SZrJitOptions result = {ZR_JIT_ENTRY_ABI, ZR_JIT_OFF, 30, 256, 1, 64u * 1024u * 1024u};
    return result;
}
#if ZR_VM_JIT_HAS_ORC
static void detach(SZrGlobalState *global, TZrPtr runtime) {
    global->jitDispatch = NULL;
    global->jitSkip = NULL;
    global->jitAccount = NULL;
    global->jitFlush = NULL;
    global->jitRuntime = NULL;
    global->jitCleanup = NULL;
    zr_tiered_destroy(runtime);
}
#endif
TZrBool ZrJit_Configure(SZrGlobalState *global, const SZrJitOptions *options) {
    if (!global || !options || options->abi != ZR_JIT_ENTRY_ABI || options->mode > ZR_JIT_TIERED)
        return ZR_FALSE;
    if (options->mode == ZR_JIT_OFF) {
        if (global->jitCleanup)
            global->jitCleanup(global, global->jitRuntime);
        return ZR_TRUE;
    }
#if ZR_VM_JIT_HAS_ORC && (defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64))
    if (global->jitRuntime || !options->threshold || !options->queueCapacity || options->queueCapacity > 4096 ||
        !options->workers || options->workers > 16 || !options->codeBudget || sizeof(void *) != 8)
        return ZR_FALSE;
    global->jitRuntime = zr_tiered_create(options, ZrCore_GcDomain_GetIdentity(global->mainThreadState).id);
    if (!global->jitRuntime)
        return ZR_FALSE;
    global->jitDispatch = zr_tiered_dispatch;
    global->jitSkip = zr_tiered_skip;
    global->jitAccount = zr_tiered_account;
    global->jitFlush = zr_tiered_flush;
    global->jitCleanup = detach;
    return ZR_TRUE;
#else
    return ZR_FALSE;
#endif
}
TZrBool ZrJit_ReadStats(SZrGlobalState *global, TZrUInt32 version, TZrUInt32 bytes, SZrJitStats *stats) {
    if (!stats || !global || version != ZR_JIT_STATS_VERSION || bytes < sizeof(*stats))
        return ZR_FALSE;
    memset(stats, 0, sizeof(*stats));
#if ZR_VM_JIT_HAS_ORC
    if (global->jitRuntime)
        return zr_tiered_stats(global->jitRuntime, stats);
#endif
    return ZR_FALSE;
}
TZrBool ZrJit_Invalidate(SZrGlobalState *global, TZrUInt64 module, TZrUInt64 generation) {
#if ZR_VM_JIT_HAS_ORC
    if (global && global->jitRuntime)
        return zr_tiered_invalidate(global->jitRuntime, module, generation);
#else
    (void) global;
    (void) module;
    (void) generation;
#endif
    return ZR_FALSE;
}
