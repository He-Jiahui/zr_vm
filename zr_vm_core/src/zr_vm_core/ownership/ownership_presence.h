#ifndef ZR_VM_CORE_OWNERSHIP_PRESENCE_H
#define ZR_VM_CORE_OWNERSHIP_PRESENCE_H

#include "zr_vm_core/value.h"

/* Raised before the first value with an owner is made in this process, and never cleared. While it is down,
 * no value anywhere has an owner, so a frame need not be searched for one.
 *
 * All code that gives a plain value an owner kind has to call ownership_note_owned_value first. Copying a
 * value or changing the kind of one that already has an owner needs no call. Another thread can only reach
 * an owned value through synchronization that also makes the flag visible, so relaxed access is enough. */
extern volatile TZrUInt32 gOwnershipOwnedValueMade;

static ZR_FORCE_INLINE void ownership_note_owned_value(void) {
#if defined(__GNUC__) || defined(__clang__)
    if (__atomic_load_n(&gOwnershipOwnedValueMade, __ATOMIC_RELAXED) == 0u) {
        __atomic_store_n(&gOwnershipOwnedValueMade, 1u, __ATOMIC_RELAXED);
    }
#else
    if (gOwnershipOwnedValueMade == 0u) {
        gOwnershipOwnedValueMade = 1u;
    }
#endif
}

static ZR_FORCE_INLINE TZrBool ownership_owned_value_may_exist(void) {
#if defined(__GNUC__) || defined(__clang__)
    return (TZrBool)(__atomic_load_n(&gOwnershipOwnedValueMade, __ATOMIC_RELAXED) != 0u);
#else
    return (TZrBool)(gOwnershipOwnedValueMade != 0u);
#endif
}

#endif
