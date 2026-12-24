#pragma once
#include "zr_vm_jit/tiered.h"
#ifdef __cplusplus
extern "C" {
#endif
TZrPtr zr_tiered_create(const SZrJitOptions *options, TZrUInt64 domain);
void zr_tiered_flush(TZrPtr runtime);
void zr_tiered_account(TZrPtr runtime, TZrUInt64 interpreted);
void zr_tiered_skip(TZrPtr runtime);
void zr_tiered_destroy(TZrPtr runtime);
TZrBool zr_tiered_dispatch(TZrPtr runtime, const SZrJitBodyView *view, SZrJitExecutionContext *ctx,
                           SZrJitExitState *out);
TZrBool zr_tiered_stats(TZrPtr runtime, SZrJitStats *stats);
TZrBool zr_tiered_invalidate(TZrPtr runtime, TZrUInt64 module, TZrUInt64 generation);
#ifdef __cplusplus
}
#endif
