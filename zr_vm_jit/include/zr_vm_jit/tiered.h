#ifndef ZR_VM_JIT_TIERED_H
#define ZR_VM_JIT_TIERED_H
#include "zr_vm_core/jit_entry.h"
#ifdef __cplusplus
extern "C" {
#endif
struct SZrGlobalState;
typedef enum EZrJitMode { ZR_JIT_OFF, ZR_JIT_QUICK, ZR_JIT_TIERED } EZrJitMode;
typedef struct SZrJitOptions {
    TZrUInt32 abi, mode, threshold, queueCapacity, workers;
    TZrUInt64 codeBudget;
} SZrJitOptions;
typedef struct SZrJitStats {
    TZrUInt64 submitted[2], published[2], calls[2], compileMicros[2];
    TZrUInt64 fallbacks, failures, guardExits, polls, codeBytes, branches, backedges;
    TZrUInt64 nativeInstructions, promotionMicros, rejected;
    TZrUInt64 interpretedInstructions, osrEntries, nativeResumes, fieldHits, fieldMisses, callResumes;
    TZrUInt64 queueWaitMicros, cacheEvictions, pending, unsupported, tierInstructions[2];
} SZrJitStats;
/* Configure and detach only while the host owns a quiescent global. Compilation
 * is always asynchronous. A failed attach leaves the interpreter available. */
ZR_API SZrJitOptions ZrJit_DefaultOptions(void);
ZR_API TZrBool ZrJit_Configure(struct SZrGlobalState *, const SZrJitOptions *);
#define ZR_JIT_STATS_VERSION 1u
ZR_API TZrBool ZrJit_ReadStats(struct SZrGlobalState *, TZrUInt32 version, TZrUInt32 bytes, SZrJitStats *);
static inline TZrBool ZrJit_Stats(struct SZrGlobalState *global, SZrJitStats *stats) {
    return ZrJit_ReadStats(global, ZR_JIT_STATS_VERSION, sizeof(SZrJitStats), stats);
}
ZR_API TZrBool ZrJit_Invalidate(struct SZrGlobalState *, TZrUInt64 module, TZrUInt64 generation);
#ifdef __cplusplus
}
#endif
#endif
