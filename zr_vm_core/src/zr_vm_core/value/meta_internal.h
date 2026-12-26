#ifndef ZR_VM_CORE_META_INTERNAL_H
#define ZR_VM_CORE_META_INTERNAL_H

#include "zr_vm_core/meta.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

/* Conversions of plain values without entering the native method. They apply only while meta is still
 * the method registered by the runtime and nothing observes native calls: no execution budget, debug
 * hook or profile of helpers or slow paths. Otherwise they decline, with nothing changed, and the
 * caller invokes meta. */
TZrBool meta_try_builtin_number_to_int(const SZrState *state,
                                       const SZrMeta *meta,
                                       const SZrTypeValue *self,
                                       TZrInt64 *outResult);

/* Returns null when declined. A failed string allocation throws, as the native method does. */
SZrString *meta_try_builtin_to_string(SZrState *state, const SZrMeta *meta, const SZrTypeValue *self);

#endif // ZR_VM_CORE_META_INTERNAL_H
