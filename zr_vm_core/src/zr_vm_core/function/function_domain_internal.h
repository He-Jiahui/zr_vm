#ifndef ZR_VM_CORE_FUNCTION_DOMAIN_INTERNAL_H
#define ZR_VM_CORE_FUNCTION_DOMAIN_INTERNAL_H

#include "zr_vm_core/function.h"
#include "zr_vm_core/gc_domain.h"

/* A function's buffers use its owner's allocator. Functions built outside the GC carry no
 * domain and stay usable from any state. */
static inline TZrBool function_held_by_other_domain(const struct SZrState *state, const SZrFunction *function) {
    return function->super.gcDomainId != 0u && !ZrCore_GcDomain_ObjectBelongsToState(state, &function->super);
}

#endif
