/* Shared ignored-root registry and independently owned temporary leases. */
#include "gc/gc_internal.h"
#include "gc/gc_domain_internal.h"
#include "gc/gc_temporary_roots.h"

/* Acquiring a root must not park before registration: the input may be a
 * newly allocated object held only in a C local. The mutation lock serializes
 * publication; interpreter/native boundaries provide the actual safepoints. */
/* All helpers below require the domain mutation lock. Raw allocations here
 * neither collect nor poll; reserve finishes before object metadata changes. */
static TZrBool root_insert(SZrState *state, SZrRawObject *object) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    TZrSize index;
    if (garbage_collector_ignore_registry_contains(collector, object)) return ZR_TRUE;
    if (collector->ignoredObjectCount == ZR_MAX_SIZE ||
        !garbage_collector_ensure_ignore_registry_capacity(state->global,
                collector->ignoredObjectCount + 1)) return ZR_FALSE;
    index = collector->ignoredObjectCount++;
    collector->ignoredObjects[index] = object;
    object->garbageCollectMark.ignoredRegistryIndex = index;
    garbage_collector_mark_ignored_root_if_needed_fast(state, object);
    return ZR_TRUE;
}

static TZrBool root_acquire(SZrState *state, SZrRawObject *object) {
    if (object->garbageCollectMark.temporaryRootRefCount == ZR_MAX_SIZE ||
        !root_insert(state, object)) return ZR_FALSE;
    object->garbageCollectMark.temporaryRootRefCount++;
    return ZR_TRUE;
}

static TZrBool root_registered_in_global(SZrGlobalState *global, SZrRawObject *object) {
    return gc_domain_object_matches(global->gcDomain, object) &&
           garbage_collector_ignore_registry_contains(global->garbageCollector, object);
}

static TZrBool root_release(SZrGlobalState *global, SZrRawObject *object) {
    if (object->garbageCollectMark.temporaryRootRefCount == 0) return ZR_FALSE;
    object->garbageCollectMark.temporaryRootRefCount--;
    if (object->garbageCollectMark.temporaryRootRefCount == 0 &&
        !object->garbageCollectMark.explicitIgnoredRoot)
        garbage_collector_ignore_registry_remove_object(global->garbageCollector, object);
    return ZR_TRUE;
}

TZrBool ZrCore_Gc_AcquireRootReference(SZrState *state, SZrRawObject *object) {
    TZrBool succeeded;
    if (object == ZR_NULL || state == ZR_NULL || state->global == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL ||
        state->gcDomain == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    succeeded = ZrCore_GcDomain_ObjectBelongsToState(state, object) && root_acquire(state, object);
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return succeeded;
}

TZrBool ZrCore_Gc_ReleaseRootReference(SZrGlobalState *global, SZrRawObject *object) {
    TZrBool released;
    if (global == ZR_NULL || global->garbageCollector == ZR_NULL ||
        global->gcDomain == ZR_NULL || object == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(global->gcDomain);
    released = root_registered_in_global(global, object) && root_release(global, object);
    ZrCore_GcDomain_MutationUnlock(global->gcDomain);
    return released;
}

TZrBool ZrCore_Gc_RootLeaseAcquire(SZrState *state, SZrRawObject *object, SZrGcRootLease *lease) {
    if (lease == ZR_NULL || lease->object != ZR_NULL) return ZR_FALSE;
    if (object == ZR_NULL) return ZR_TRUE;
    if (!ZrCore_Gc_AcquireRootReference(state, object)) return ZR_FALSE;
    lease->object = object;
    return ZR_TRUE;
}

void ZrCore_Gc_RootLeaseRelease(SZrGlobalState *global, SZrGcRootLease *lease) {
    if (lease != ZR_NULL && ZrCore_Gc_ReleaseRootReference(global, lease->object)) {
        lease->object = ZR_NULL;
    }
}

TZrBool ZrCore_GarbageCollector_IgnoreObject(SZrState *state, SZrRawObject *object) {
    TZrBool succeeded;
    if (state == ZR_NULL || state->global == ZR_NULL || object == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL ||
        state->gcDomain == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    succeeded = ZrCore_GcDomain_ObjectBelongsToState(state, object) && root_insert(state, object);
    if (succeeded) object->garbageCollectMark.explicitIgnoredRoot = ZR_TRUE;
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return succeeded;
}

TZrBool ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(SZrGlobalState *global,
        SZrState *state, SZrRawObject *object, TZrBool *outAddedByCaller) {
    TZrBool succeeded;
    if (outAddedByCaller != ZR_NULL) *outAddedByCaller = ZR_FALSE;
    if (global == ZR_NULL || state == ZR_NULL || state->global != global ||
        global->garbageCollector == ZR_NULL || object == ZR_NULL ||
        state->gcDomain == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    succeeded = ZrCore_GcDomain_ObjectBelongsToState(state, object);
    if (succeeded && !garbage_collector_ignore_registry_contains(global->garbageCollector, object)) {
        succeeded = root_insert(state, object);
        if (succeeded) {
            object->garbageCollectMark.explicitIgnoredRoot = ZR_TRUE;
            if (outAddedByCaller != ZR_NULL) *outAddedByCaller = ZR_TRUE;
        }
    }
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return succeeded;
}

TZrBool ZrCore_GarbageCollector_UnignoreObject(SZrGlobalState *global, SZrRawObject *object) {
    TZrBool contained;
    if (global == ZR_NULL || global->garbageCollector == ZR_NULL ||
        global->gcDomain == ZR_NULL || object == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(global->gcDomain);
    contained = root_registered_in_global(global, object);
    if (contained) {
        object->garbageCollectMark.explicitIgnoredRoot = ZR_FALSE;
        if (object->garbageCollectMark.temporaryRootRefCount == 0)
            garbage_collector_ignore_registry_remove_object(global->garbageCollector, object);
    }
    ZrCore_GcDomain_MutationUnlock(global->gcDomain);
    return contained;
}

TZrBool ZrCore_GarbageCollector_IsObjectIgnored(SZrGlobalState *global, SZrRawObject *object) {
    TZrBool contained;
    if (global == ZR_NULL || global->garbageCollector == ZR_NULL || object == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(global->gcDomain);
    contained = garbage_collector_ignore_registry_contains(global->garbageCollector, object);
    ZrCore_GcDomain_MutationUnlock(global->gcDomain);
    return contained;
}

static void reset_native_pin(SZrGcNativeCallPin *pin) {
    pin->object = ZR_NULL;
    pin->pinKind = ZR_GARBAGE_COLLECT_PIN_KIND_NONE;
    pin->ignoredAddedByCaller = ZR_FALSE;
    pin->pinKindAddedByCaller = ZR_FALSE;
}

TZrBool ZrCore_Gc_NativeCallPinObject(SZrState *state, SZrRawObject *object, SZrGcNativeCallPin *pin) {
    TZrBool succeeded = ZR_FALSE;
    TZrBool addedRoot;
    TZrBool ownsPin;
    if (pin == ZR_NULL) return ZR_FALSE;
    /* Native callers historically pass uninitialized stack tokens. */
    reset_native_pin(pin);
    if (object == ZR_NULL) return ZR_TRUE;
    if (state == ZR_NULL || state->global == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL ||
        state->gcDomain == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    if (!ZrCore_GcDomain_ObjectBelongsToState(state, object)) goto done;
    if (object->garbageCollectMark.nativeCallPinRefCount == ZR_MAX_SIZE) goto done;
    addedRoot = !garbage_collector_ignore_registry_contains(state->global->garbageCollector, object);
    if (!root_acquire(state, object)) goto done;
    ownsPin = (TZrBool)((object->garbageCollectMark.pinFlags &
                        ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE) == 0);
    if (object->garbageCollectMark.nativeCallPinRefCount == 0) {
        if (!garbage_collector_try_pin_object_locked(state, object,
                    ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE)) {
            root_release(state->global, object);
            goto done;
        }
        object->garbageCollectMark.nativeCallOwnsPinKind = ownsPin;
    }
    object->garbageCollectMark.nativeCallPinRefCount++;
    pin->object = object;
    pin->pinKind = ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE;
    pin->ignoredAddedByCaller = addedRoot;
    pin->pinKindAddedByCaller = ownsPin;
    succeeded = ZR_TRUE;
done:
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return succeeded;
}

TZrBool ZrCore_Gc_NativeCallPinValue(SZrState *state, const SZrTypeValue *value,
                                    SZrGcNativeCallPin *pin) {
    return ZrCore_Gc_NativeCallPinObject(state,
            value != ZR_NULL && ZrCore_Value_IsGarbageCollectable(value)
                    ? ZrCore_Value_GetRawObject(value) : ZR_NULL, pin);
}

void ZrCore_Gc_NativeCallUnpin(SZrGlobalState *global, SZrGcNativeCallPin *pin) {
    SZrRawObject *object;
    if (pin == ZR_NULL || pin->object == ZR_NULL || global == ZR_NULL ||
        global->garbageCollector == ZR_NULL || global->gcDomain == ZR_NULL) return;
    ZrCore_GcDomain_MutationLock(global->gcDomain);
    object = pin->object;
    if (root_registered_in_global(global, object) &&
        object->garbageCollectMark.nativeCallPinRefCount > 0 &&
        object->garbageCollectMark.temporaryRootRefCount > 0) {
        object->garbageCollectMark.nativeCallPinRefCount--;
        if (object->garbageCollectMark.nativeCallPinRefCount == 0) {
            if (object->garbageCollectMark.nativeCallOwnsPinKind)
                object->garbageCollectMark.pinFlags &=
                        (TZrUInt32)~(TZrUInt32)ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE;
            object->garbageCollectMark.nativeCallOwnsPinKind = ZR_FALSE;
        }
        root_release(global, object);
        reset_native_pin(pin);
    }
    ZrCore_GcDomain_MutationUnlock(global->gcDomain);
}

TZrBool ZrCore_Gc_TemporaryRootPush(SZrState *state, SZrRawObject *object) {
    if (object == ZR_NULL) return ZR_TRUE;
    if (state == ZR_NULL || state->global == ZR_NULL || state->gcDomain == ZR_NULL) return ZR_FALSE;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    if (!ZrCore_GcDomain_ObjectBelongsToState(state, object)) {
        ZrCore_GcDomain_MutationUnlock(state->gcDomain);
        return ZR_FALSE;
    }
    if (state->temporaryRootLength == state->temporaryRootCapacity) {
        TZrSize capacity = state->temporaryRootCapacity == 0u ? 8u : state->temporaryRootCapacity * 2u;
        if (capacity <= state->temporaryRootCapacity || capacity > ZR_MAX_SIZE / sizeof(*state->temporaryRoots)) {
            ZrCore_GcDomain_MutationUnlock(state->gcDomain);
            return ZR_FALSE;
        }
        SZrRawObject **roots = (SZrRawObject **)ZrCore_Memory_RawMallocWithType(
                state->global, capacity * sizeof(*roots), ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (roots == ZR_NULL) { ZrCore_GcDomain_MutationUnlock(state->gcDomain); return ZR_FALSE; }
        if (state->temporaryRoots != ZR_NULL) {
            ZrCore_Memory_RawCopy(roots, state->temporaryRoots, state->temporaryRootLength * sizeof(*roots));
            ZrCore_Memory_RawFreeWithType(state->global, state->temporaryRoots,
                    state->temporaryRootCapacity * sizeof(*roots), ZR_MEMORY_NATIVE_TYPE_ARRAY);
        }
        state->temporaryRoots = roots;
        state->temporaryRootCapacity = capacity;
    }
    if (object->garbageCollectMark.temporaryRootRefCount == ZR_MAX_SIZE) {
        ZrCore_GcDomain_MutationUnlock(state->gcDomain);
        return ZR_FALSE;
    }
    state->temporaryRoots[state->temporaryRootLength++] = object;
    object->garbageCollectMark.temporaryRootRefCount++;
    garbage_collector_mark_ignored_root_if_needed_fast(state, object);
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return ZR_TRUE;
}
void ZrCore_Gc_TemporaryRootsRestore(SZrState *state, TZrSize depth) {
    if (state == ZR_NULL || depth >= state->temporaryRootLength) return;
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    while (state->temporaryRootLength > depth) {
        SZrRawObject *object = state->temporaryRoots[--state->temporaryRootLength];
        root_release(state->global, object);
        state->temporaryRoots[state->temporaryRootLength] = ZR_NULL;
    }
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
}
void ZrCore_Gc_TemporaryRootsFree(SZrState *state) {
    ZrCore_Gc_TemporaryRootsRestore(state, 0u);
    if (state->temporaryRoots != ZR_NULL) ZrCore_Memory_RawFreeWithType(state->global, state->temporaryRoots,
            state->temporaryRootCapacity * sizeof(*state->temporaryRoots), ZR_MEMORY_NATIVE_TYPE_ARRAY);
    state->temporaryRoots = ZR_NULL;
    state->temporaryRootCapacity = 0u;
}
