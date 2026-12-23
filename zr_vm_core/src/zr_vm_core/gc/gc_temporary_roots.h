#ifndef ZR_VM_CORE_GC_TEMPORARY_ROOTS_H
#define ZR_VM_CORE_GC_TEMPORARY_ROOTS_H
#include "zr_vm_core/state.h"
/* One counted registry reference per lease or ordinary ownership control block.
 * Callers track acquisition and must release exactly once for the same object. */
TZrBool ZrCore_Gc_AcquireRootReference(SZrState *state, SZrRawObject *object);
/* True only when this collector consumed a counted reference. */
TZrBool ZrCore_Gc_ReleaseRootReference(struct SZrGlobalState *global, SZrRawObject *object);

/* State-owner LIFO roots. Raw reserve never collects. Entries remain pinned
 * for the same native pointer contract as a temporary root lease. A null push
 * succeeds without an entry; foreign objects are rejected before reserve. */
TZrBool ZrCore_Gc_TemporaryRootPush(SZrState *state, SZrRawObject *object);
void ZrCore_Gc_TemporaryRootsRestore(SZrState *state, TZrSize depth);
void ZrCore_Gc_TemporaryRootsFree(SZrState *state);
#endif
