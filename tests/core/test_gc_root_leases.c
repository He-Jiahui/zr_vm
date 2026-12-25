#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <crtdbg.h>
typedef HANDLE TestThread;
typedef volatile LONG TestAtomic;
static CRITICAL_SECTION allocationLock;
static int atomic_get(TestAtomic *value) { return (int)InterlockedCompareExchange(value, 0, 0); }
static void atomic_set(TestAtomic *value, int next) { (void)InterlockedExchange(value, next); }
static void atomic_increment(TestAtomic *value) { (void)InterlockedIncrement(value); }
static void sleep_ms(void) { Sleep(1); }
static void allocation_lock(void) { EnterCriticalSection(&allocationLock); }
static void allocation_unlock(void) { LeaveCriticalSection(&allocationLock); }
#else
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
typedef pthread_t TestThread;
typedef _Atomic int TestAtomic;
static pthread_mutex_t allocationLock = PTHREAD_MUTEX_INITIALIZER;
static int atomic_get(TestAtomic *value) { return atomic_load_explicit(value, memory_order_acquire); }
static void atomic_set(TestAtomic *value, int next) { atomic_store_explicit(value, next, memory_order_release); }
static void atomic_increment(TestAtomic *value) { (void)atomic_fetch_add_explicit(value, 1, memory_order_acq_rel); }
static void sleep_ms(void) { struct timespec delay = {0, 1000000L}; (void)nanosleep(&delay, NULL); }
static void allocation_lock(void) { (void)pthread_mutex_lock(&allocationLock); }
static void allocation_unlock(void) { (void)pthread_mutex_unlock(&allocationLock); }
#endif

#include "zr_vm_core/call_binding.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/exception.h"
#include "gc/gc_temporary_roots.h"
#include "gc/gc_domain_internal.h"
#include "gc/gc_internal.h"
#include "object/object_internal.h"
#include "zr_vm_core/gc_domain.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/ownership_transfer.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/string.h"

typedef struct Allocation { void *pointer; TZrSize size; TZrInt64 flag; } Allocation;
static Allocation allocations[32768];
static size_t liveCount;
static int allocatorError;
static TZrSize failArrayBytes;
static int reserveFailures;
static int failures;

#define EXPECT(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); ++failures; \
} } while (0)

static TZrPtr tracked_allocator(TZrPtr data, TZrPtr old, TZrSize oldSize,
                               TZrSize newSize, TZrInt64 flag) {
    size_t index = 0;
    void *next = NULL;
    (void)data;
    allocation_lock();
    if (old != NULL) {
        for (; index < liveCount && allocations[index].pointer != old; ++index) {}
        if (index == liveCount || allocations[index].size != oldSize || allocations[index].flag != flag) {
            allocatorError = 1;
            goto done;
        }
    } else if (oldSize != 0) { allocatorError = 1; goto done; }
    if (newSize == 0) {
        if (old != NULL) { free(old); allocations[index] = allocations[--liveCount]; }
        goto done;
    }
    if (failArrayBytes != 0 && old == NULL && newSize == failArrayBytes &&
        flag == ZR_MEMORY_NATIVE_TYPE_ARRAY) {
        ++reserveFailures;
        fprintf(stderr, "ignored registry reserve OOM: category=%lld bytes=%zu ordinal=%d\n",
                (long long)flag, (size_t)newSize, reserveFailures);
        fflush(stderr);
        goto done;
    }
    next = realloc(old, newSize);
    if (next == NULL) goto done;
    if (old == NULL) {
        if (liveCount == sizeof(allocations) / sizeof(allocations[0])) abort();
        index = liveCount++;
    }
    allocations[index].pointer = next;
    allocations[index].size = newSize;
    allocations[index].flag = flag;
done:
    allocation_unlock();
    return next;
}

static SZrRawObject *new_object(SZrState *state) {
    SZrObject *object = ZrCore_Object_New(state, NULL);
    EXPECT(object != NULL);
    if (object != NULL) ZrCore_Object_Init(state, object);
    return (SZrRawObject *)object;
}

static void explicit_root(SZrState *state, int addDuringPin) {
    SZrRawObject *object = new_object(state);
    SZrGcNativeCallPin pin = {0};
    TZrUInt32 originalFlags;
    TZrBool pinned;
    if (object == NULL) return;
    originalFlags = object->garbageCollectMark.pinFlags;
    if (!addDuringPin) EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    pinned = ZrCore_Gc_NativeCallPinObject(state, object, &pin);
    EXPECT(pinned);
    if (addDuringPin) EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    if (pinned) ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(object->garbageCollectMark.pinFlags == originalFlags);
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
}

static void shared_ownership(SZrState *state) {
    SZrRawObject *object = new_object(state);
    SZrTypeValue plain = {0}, first = {0}, second = {0};
    SZrGcRootLease host = {0};
    TZrSize baseline = state->global->garbageCollector->ignoredObjectCount;
    if (!object) return;
    ZrCore_Value_InitAsRawObject(state, &plain, object);
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &host));
    EXPECT(ZrCore_Ownership_SharePlainValue(state, &first, &plain));
    EXPECT(ZrCore_Ownership_SharePlainValue(state, &second, &plain));
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 2);
    ZrCore_Gc_RootLeaseRelease(state->global, &host);
    ZrCore_Ownership_ReleaseValue(state, &first);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 1);
    ZrCore_Ownership_ReleaseValue(state, &second);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));

    /* Neither an explicit host root nor a control block may revoke the other. */
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    EXPECT(ZrCore_Ownership_SharePlainValue(state, &first, &plain));
    ZrCore_Ownership_ReleaseValue(state, &first);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    EXPECT(ZrCore_Ownership_SharePlainValue(state, &first, &plain));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_Ownership_ReturnToGcValue(state, &plain, &first));
    EXPECT(plain.value.object == object && object->ownershipControl == NULL);
    EXPECT(state->global->garbageCollector->ignoredObjectCount == baseline);
}

static int retained_after_full_gc(SZrState *state, uintptr_t address) {
    SZrGarbageCollector *gc = state->global->garbageCollector;
    gc->stopGcFlag = ZR_FALSE;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    gc->stopGcFlag = ZR_TRUE;
    for (SZrRawObject *live = gc->gcObjectList; live; live = live->next) {
        if ((uintptr_t)live == address) return 1;
    }
    return 0;
}

typedef enum { UNROOTED, EXPLICIT_ROOT, LEASED_ROOT } InitialRoot;

static void foreign_ignore(SZrState *owner, int fast, InitialRoot initial) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(foreign);
    uintptr_t address = (uintptr_t)object, sentinelAddress = (uintptr_t)sentinel;
    SZrGcRootLease lease = {0};
    SZrState worker = {0};
    TZrBool added = ZR_TRUE;
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    /* Foreign insertion would use index 1 instead of the owner's index 0. */
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    if (initial == EXPLICIT_ROOT) EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, object));
    if (initial == LEASED_ROOT) EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &lease));
    EXPECT(localGc->ignoredObjectCount == (TZrSize)(initial != UNROOTED));
    EXPECT(foreignGc->ignoredObjectCount == 1);
    if (failures) goto done;
    SZrRawObject **localTable = localGc->ignoredObjects, **foreignTable = foreignGc->ignoredObjects;
    TZrSize localCapacity = localGc->ignoredObjectCapacity, foreignCapacity = foreignGc->ignoredObjectCapacity;
    SZrGarbageCollectionObjectMark before, sentinelBefore;
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));

    TZrBool accepted = fast ? ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(other, foreign, object, &added)
                            : ZrCore_GarbageCollector_IgnoreObject(foreign, object);
    EXPECT(!accepted);
    if (fast) EXPECT(!added);
    EXPECT(object->garbageCollectMark.explicitIgnoredRoot == before.explicitIgnoredRoot);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == before.temporaryRootRefCount);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == before.ignoredRegistryIndex);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    EXPECT(localGc->ignoredObjects == localTable && localGc->ignoredObjectCapacity == localCapacity);
    EXPECT(foreignGc->ignoredObjects == foreignTable && foreignGc->ignoredObjectCapacity == foreignCapacity);
    EXPECT(localGc->ignoredObjectCount == (TZrSize)(initial != UNROOTED));
    if (initial != UNROOTED) EXPECT(localGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(other, object));
    if (failures) goto done;

    if (initial == UNROOTED) {
        if (fast) {
            added = ZR_FALSE;
            EXPECT(ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(owner->global, owner, object, &added));
            EXPECT(added);
        } else {
            EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, object));
        }
    }
    /* Borrowing an existing entry must not take explicit ownership of a lease. */
    ZrCore_RawObject_Construct(&worker.super, ZR_RAW_OBJECT_TYPE_THREAD);
    worker.global = owner->global;
    TZrBool attached = ZrCore_GcDomain_MutatorAttach(owner, &worker);
    EXPECT(attached);
    if (!attached) goto done;
    added = ZR_TRUE;
    EXPECT(ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(owner->global, &worker, object, &added));
    ZrCore_GcDomain_MutatorDetach(&worker);
    EXPECT(!added && localGc->ignoredObjectCount == 1);
    EXPECT(object->garbageCollectMark.explicitIgnoredRoot == (initial != LEASED_ROOT));
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == (TZrSize)(initial == LEASED_ROOT));
    EXPECT(retained_after_full_gc(owner, address));
    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    if (failures) goto done;
    if (initial == LEASED_ROOT) ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
    else EXPECT(ZrCore_GarbageCollector_UnignoreObject(owner->global, object));
    EXPECT(!object->garbageCollectMark.explicitIgnoredRoot && !object->garbageCollectMark.temporaryRootRefCount);
    EXPECT(localGc->ignoredObjectCount == 0 && object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(foreignGc->ignoredObjectCount == 0 && !retained_after_full_gc(foreign, sentinelAddress));
done:
    ZrCore_GlobalState_Free(other);
}

typedef enum { EXPLICIT_ONLY, EXPLICIT_FIRST, LEASE_FIRST, REMOVE_MISS_EMPTY, REMOVE_MISS_OCCUPIED } UnignoreCase;

static void foreign_unignore(SZrState *owner, UnignoreCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *tail = new_object(owner);
    SZrRawObject *sentinel = mode == REMOVE_MISS_EMPTY ? NULL : new_object(foreign);
    uintptr_t address = (uintptr_t)object, sentinelAddress = (uintptr_t)sentinel;
    SZrGcRootLease lease = {0};
    int leased = mode == EXPLICIT_FIRST || mode == LEASE_FIRST;
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, object));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, tail));
    if (leased) EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &lease));
    if (sentinel) EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    EXPECT(localGc->ignoredObjectCount == 2 && object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(foreignGc->ignoredObjectCount == (TZrSize)(sentinel != NULL));
    if (failures) goto done;

    SZrRawObject **localTable = localGc->ignoredObjects, **foreignTable = foreignGc->ignoredObjects;
    TZrSize localCapacity = localGc->ignoredObjectCapacity, foreignCapacity = foreignGc->ignoredObjectCapacity;
    SZrGarbageCollectionObjectMark before, tailBefore, sentinelBefore;
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    memcpy(&tailBefore, &tail->garbageCollectMark, sizeof(tailBefore));
    if (sentinel) memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));
    if (mode == REMOVE_MISS_EMPTY || mode == REMOVE_MISS_OCCUPIED) {
        /* Exercise the helper independently of the public release guard. */
        ZrCore_GcDomain_MutationLock(other->gcDomain);
        garbage_collector_ignore_registry_remove_object(foreignGc, object);
        ZrCore_GcDomain_MutationUnlock(other->gcDomain);
    } else {
        EXPECT(!ZrCore_GarbageCollector_UnignoreObject(other, object));
    }
    EXPECT(object->garbageCollectMark.explicitIgnoredRoot);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == (TZrSize)leased);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(memcmp(&tailBefore, &tail->garbageCollectMark, sizeof(tailBefore)) == 0);
    EXPECT(localGc->ignoredObjects == localTable && localGc->ignoredObjectCapacity == localCapacity);
    EXPECT(localGc->ignoredObjectCount == 2 && localTable[0] == object && localTable[1] == tail);
    EXPECT(foreignGc->ignoredObjects == foreignTable && foreignGc->ignoredObjectCapacity == foreignCapacity);
    EXPECT(foreignGc->ignoredObjectCount == (TZrSize)(sentinel != NULL));
    if (sentinel) {
        EXPECT(foreignTable[0] == sentinel);
        EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    }
    if (failures) goto done;

    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    if (mode == LEASE_FIRST) {
        ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
        EXPECT(!lease.object && object->garbageCollectMark.explicitIgnoredRoot);
        EXPECT(retained_after_full_gc(owner, address));
        if (failures) goto done;
    }
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(owner->global, object));
    EXPECT(!object->garbageCollectMark.explicitIgnoredRoot);
    if (mode == EXPLICIT_FIRST) {
        EXPECT(lease.object == object && object->garbageCollectMark.temporaryRootRefCount == 1);
        EXPECT(retained_after_full_gc(owner, address));
        if (failures) goto done;
        ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
    }
    EXPECT(!lease.object && object->garbageCollectMark.temporaryRootRefCount == 0);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(localGc->ignoredObjectCount == 1 && localGc->ignoredObjects[0] == tail);
    EXPECT(tail->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(owner->global, tail));
    EXPECT(localGc->ignoredObjectCount == 0);
    if (sentinel) {
        EXPECT(retained_after_full_gc(foreign, sentinelAddress));
        if (failures) goto done;
        EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
        EXPECT(foreignGc->ignoredObjectCount == 0 && !retained_after_full_gc(foreign, sentinelAddress));
    }
done:
    ZrCore_GlobalState_Free(other);
}

static void expect_empty_pin(const SZrGcNativeCallPin *pin) {
    EXPECT(pin->object == NULL && pin->pinKind == ZR_GARBAGE_COLLECT_PIN_KIND_NONE);
    EXPECT(!pin->ignoredAddedByCaller && !pin->pinKindAddedByCaller);
}

typedef struct {
    SZrRawObject *object;
    EZrGarbageCollectPinKind kind;
} PublicPinRequest;

static void public_pin_call(SZrState *state, TZrPtr data) {
    PublicPinRequest *request = (PublicPinRequest *)data;
    ZrCore_GarbageCollector_PinObject(state, request->object, request->kind);
}

static void foreign_public_pin(SZrState *owner, int alreadyPinned, EZrGarbageCollectPinKind kind) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *collectors[] = {owner->global->garbageCollector, other->garbageCollector};
    SZrGarbageCollectRegionDescriptor *regions[2] = {0};
    SZrGarbageCollector saved[2];
    collectors[1]->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    uintptr_t address = (uintptr_t)object;
    PublicPinRequest request = {object, kind};
    SZrGcNativeCallPin pin = {0};
    SZrGcRootLease lease = {0};
    SZrGarbageCollectionObjectMark before;
    if (!object) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    if (alreadyPinned) {
        EXPECT(ZrCore_Gc_NativeCallPinObject(owner, object, &pin));
        EXPECT(object->garbageCollectMark.nativeCallOwnsPinKind);
    }
    if (failures) goto done;

    /* A foreign pin can charge the wrong region or take over an existing native flag. */
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(&saved[i], collectors[i], sizeof(saved[i]));
        size_t bytes = saved[i].regionCount * sizeof(*regions[i]);
        if (!bytes) continue;
        regions[i] = malloc(bytes);
        EXPECT(regions[i] != NULL);
        if (!regions[i]) goto done;
        memcpy(regions[i], saved[i].regions, bytes);
    }
    EXPECT(ZrCore_Exception_TryRun(foreign, public_pin_call, &request) == ZR_THREAD_STATUS_FINE);
    EXPECT(object->garbageCollectMark.nativeCallOwnsPinKind == before.nativeCallOwnsPinKind);
    EXPECT(object->garbageCollectMark.pinFlags == before.pinFlags);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    for (unsigned i = 0; i < 2; ++i) {
        SZrGarbageCollector *gc = collectors[i];
        EXPECT(gc->regionCount == saved[i].regionCount && gc->regionCapacity == saved[i].regionCapacity);
        EXPECT(gc->regions == saved[i].regions && gc->nextRegionId == saved[i].nextRegionId);
        EXPECT(gc->currentEdenRegionUsedBytes == saved[i].currentEdenRegionUsedBytes);
        EXPECT(gc->currentSurvivorRegionUsedBytes == saved[i].currentSurvivorRegionUsedBytes);
        EXPECT(gc->currentOldRegionUsedBytes == saved[i].currentOldRegionUsedBytes);
        EXPECT(gc->ignoredObjectCount == saved[i].ignoredObjectCount);
        if (regions[i] && gc->regionCount == saved[i].regionCount)
            EXPECT(memcmp(regions[i], gc->regions, gc->regionCount * sizeof(*regions[i])) == 0);
    }
    if (failures) goto done;
    if (alreadyPinned) {
        EXPECT(retained_after_full_gc(owner, address));
        if (failures) goto done;
        ZrCore_Gc_NativeCallUnpin(owner->global, &pin);
        expect_empty_pin(&pin);
        EXPECT(!(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE));
    }

    /* Public pinning stabilizes an address; a separate root keeps it live. */
    EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &lease));
    EXPECT(ZrCore_Exception_TryRun(owner, public_pin_call, &request) == ZR_THREAD_STATUS_FINE);
    EXPECT(object->garbageCollectMark.pinFlags & kind);
    EXPECT(object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_PINNED);
    EXPECT(object->garbageCollectMark.regionKind == ZR_GARBAGE_COLLECT_REGION_KIND_PINNED);
    EXPECT(object->garbageCollectMark.regionId != 0);
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
    EXPECT(!collectors[0]->ignoredObjectCount && !collectors[1]->ignoredObjectCount);
    EXPECT(!retained_after_full_gc(owner, address));
done:
    free(regions[0]);
    free(regions[1]);
    ZrCore_GlobalState_Free(other);
}

typedef enum { PERMANENT_FRESH, PERMANENT_ROOTED, PERMANENT_LEASED, PERMANENT_REGISTRY_FULL } PermanentCase;

/* A foreign permanent mark would leave the caller's collector scanning another domain's object. */
static void foreign_permanent(SZrState *owner, PermanentCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *collectors[] = {owner->global->garbageCollector, other->garbageCollector};
    SZrGarbageCollector *ownerGc = collectors[0], *foreignGc = collectors[1];
    SZrGarbageCollectRegionDescriptor *regions[2] = {0};
    SZrGarbageCollector saved[2];
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrGarbageCollectionObjectMark before;
    SZrGcRootLease lease = {0};
    SZrState worker = {0};
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    if (mode == PERMANENT_ROOTED) EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, object));
    if (mode == PERMANENT_LEASED) EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &lease));
    if (mode == PERMANENT_REGISTRY_FULL) {
        /* The next accepted mark has to grow the caller's registry. */
        while (!failures && foreignGc->permanentRootCount < foreignGc->permanentRootCapacity) {
            SZrRawObject *filler = new_object(foreign);
            if (filler) ZrCore_RawObject_MarkAsPermanent(foreign, filler);
        }
    }
    if (failures) goto done;

    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(&saved[i], collectors[i], sizeof(saved[i]));
        size_t bytes = saved[i].regionCount * sizeof(*regions[i]);
        if (!bytes) continue;
        regions[i] = malloc(bytes);
        EXPECT(regions[i] != NULL);
        if (!regions[i]) goto done;
        memcpy(regions[i], saved[i].regions, bytes);
    }
    ZrCore_RawObject_MarkAsPermanent(foreign, object);
    EXPECT(!ZrCore_RawObject_IsPermanent(owner, object));
    EXPECT(object->garbageCollectMark.regionId == before.regionId);
    EXPECT(object->garbageCollectMark.pinFlags == before.pinFlags);
    EXPECT(object->garbageCollectMark.escapeFlags == before.escapeFlags);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    for (unsigned i = 0; i < 2; ++i) {
        SZrGarbageCollector *gc = collectors[i];
        EXPECT(gc->permanentRootCount == saved[i].permanentRootCount);
        EXPECT(gc->permanentRootCapacity == saved[i].permanentRootCapacity);
        EXPECT(gc->permanentRoots == saved[i].permanentRoots);
        EXPECT(gc->permanentRootRegistryComplete == saved[i].permanentRootRegistryComplete);
        EXPECT(gc->ignoredObjectCount == saved[i].ignoredObjectCount);
        EXPECT(gc->regionCount == saved[i].regionCount && gc->regions == saved[i].regions);
        EXPECT(gc->nextRegionId == saved[i].nextRegionId);
        if (regions[i] && gc->regionCount == saved[i].regionCount)
            EXPECT(memcmp(regions[i], gc->regions, gc->regionCount * sizeof(*regions[i])) == 0);
        for (TZrSize root = 0; root < gc->permanentRootCount; ++root)
            EXPECT(gc->permanentRoots[root] != object);
    }
    if (failures) goto done;

    /* Any state attached to the owner's domain may still make the object permanent. */
    ZrCore_RawObject_Construct(&worker.super, ZR_RAW_OBJECT_TYPE_THREAD);
    worker.global = owner->global;
    TZrBool attached = ZrCore_GcDomain_MutatorAttach(owner, &worker);
    EXPECT(attached);
    if (!attached) goto done;
    ZrCore_RawObject_MarkAsPermanent(&worker, object);
    ZrCore_GcDomain_MutatorDetach(&worker);
    EXPECT(ZrCore_RawObject_IsPermanent(owner, object));
    EXPECT(object->garbageCollectMark.regionKind == ZR_GARBAGE_COLLECT_REGION_KIND_PERMANENT);
    EXPECT(object->garbageCollectMark.regionId != 0);
    EXPECT(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_PERSISTENT_ROOT);
    EXPECT(object->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_GLOBAL_ROOT);
    EXPECT(ownerGc->permanentRootCount == saved[0].permanentRootCount + 1);
    if (failures) goto done;
    EXPECT(ownerGc->permanentRoots[ownerGc->permanentRootCount - 1] == object);
    /* Repeating the request, from either domain, adds no second entry. */
    ZrCore_RawObject_MarkAsPermanent(owner, object);
    ZrCore_RawObject_MarkAsPermanent(foreign, object);
    EXPECT(ownerGc->permanentRootCount == saved[0].permanentRootCount + 1);
    EXPECT(foreignGc->permanentRootCount == saved[1].permanentRootCount);

    /* Permanence, not the earlier root, keeps the object alive. */
    if (mode == PERMANENT_ROOTED) EXPECT(ZrCore_GarbageCollector_UnignoreObject(owner->global, object));
    if (mode == PERMANENT_LEASED) ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(retained_after_full_gc(owner, address));
    EXPECT(!retained_after_full_gc(foreign, address));
done:
    free(regions[0]);
    free(regions[1]);
    ZrCore_GlobalState_Free(other);
}

typedef enum { BARRIER_FOREIGN_SOURCE, BARRIER_FOREIGN_VALUE, BARRIER_FOREIGN_MARKING } BarrierCase;

/* A barrier across domains must not remember, link or mark an object in the wrong collector. */
static void foreign_barrier(SZrState *owner, BarrierCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *ownerGc = owner->global->garbageCollector, *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *parent = new_object(owner), *value = new_object(owner), *outsider = new_object(foreign);
    uintptr_t parentAddress = (uintptr_t)parent, valueAddress = (uintptr_t)value;
    if (failures) goto done;
    /* Pinned storage makes each source an old-to-young edge without running a collection. */
    ZrCore_GarbageCollector_PinObject(owner, parent, ZR_GARBAGE_COLLECT_PIN_KIND_HOST_HANDLE);
    if (mode == BARRIER_FOREIGN_VALUE)
        ZrCore_GarbageCollector_PinObject(foreign, outsider, ZR_GARBAGE_COLLECT_PIN_KIND_HOST_HANDLE);
    SZrRawObject *source = mode == BARRIER_FOREIGN_SOURCE ? parent : outsider;
    EZrGarbageCollectRunningStatus running = foreignGc->gcRunningStatus;
    if (mode == BARRIER_FOREIGN_MARKING) {
        ZrCore_RawObject_MarkAsReferenced(outsider);
        foreignGc->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION;
        EXPECT(ZrCore_GarbageCollector_IsInvariant(other));
    }
    /* Differing generations would end the barrier early and hide the defect. */
    EXPECT(ownerGc->gcGeneration == foreignGc->gcGeneration);
    EXPECT(ownerGc->rememberedObjectCount == 0 && foreignGc->rememberedObjectCount == 0);
    SZrGarbageCollectionObjectMark sourceBefore, valueBefore;
    SZrRawObject *valueLink = value->gcList, *gray = foreignGc->waitToScanObjectList;
    memcpy(&sourceBefore, &source->garbageCollectMark, sizeof(sourceBefore));
    memcpy(&valueBefore, &value->garbageCollectMark, sizeof(valueBefore));

    ZrCore_GarbageCollector_Barrier(foreign, source, value);
    ZrCore_RawObject_Barrier(foreign, source, value);
    EXPECT(ownerGc->rememberedObjectCount == 0 && foreignGc->rememberedObjectCount == 0);
    EXPECT(source->garbageCollectMark.rememberedRegistryIndex == sourceBefore.rememberedRegistryIndex);
    EXPECT(value->garbageCollectMark.status == valueBefore.status && value->gcList == valueLink);
    EXPECT(memcmp(&sourceBefore, &source->garbageCollectMark, sizeof(sourceBefore)) == 0);
    EXPECT(memcmp(&valueBefore, &value->garbageCollectMark, sizeof(valueBefore)) == 0);
    EXPECT(foreignGc->waitToScanObjectList == gray);
    foreignGc->gcRunningStatus = running;
    if (mode == BARRIER_FOREIGN_MARKING) ZrCore_RawObject_MarkAsInit(foreign, outsider);
    if (failures) goto done;

    /* The owner's barrier still records the edge, and collection clears it. */
    ZrCore_GarbageCollector_Barrier(owner, parent, value);
    EXPECT(ownerGc->rememberedObjectCount == 1 && ownerGc->rememberedObjects[0] == parent);
    EXPECT(ZrCore_GarbageCollector_HasRememberedObject(owner->global, parent));
    EXPECT(value->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_PINNED_REFERENCE);
    EXPECT(foreignGc->rememberedObjectCount == 0);
    EXPECT(!retained_after_full_gc(owner, parentAddress) && !retained_after_full_gc(owner, valueAddress));
    EXPECT(ownerGc->rememberedObjectCount == 0);
done:
    ZrCore_GlobalState_Free(other);
}

typedef enum { ESCAPE_FRESH, ESCAPE_ROOTED, ESCAPE_CLOSURE } EscapeCase;

static void mark_escape(SZrState *state, SZrTypeValue *value, int byValue) {
    if (byValue) {
        ZrCore_GarbageCollector_MarkValueEscaped(state, value, ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN,
                                                3u, ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    } else {
        ZrCore_GarbageCollector_MarkRawObjectEscaped(state, value->value.object, ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN,
                                                    3u, ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    }
}

static void foreign_escape(SZrState *owner, int byValue, EscapeCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *ownerGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *sentinel = new_object(foreign);
    SZrRawObject *object = new_object(owner);
    SZrRawObject *captured = NULL;
    SZrClosureValue *cell = NULL;
    SZrTypeValue value = {0};
    SZrGarbageCollectionObjectMark before, sentinelBefore, cellBefore, capturedBefore;
    if (failures) goto done;
    if (mode == ESCAPE_CLOSURE) {
        SZrClosure *closure = ZrCore_Closure_New(owner, 1);
        ZrCore_Closure_InitValue(owner, closure);
        cell = closure->closureValuesExtend[0];
        ZrCore_ClosureValue_SetCaptureMetadata(cell, 7u, ZR_GARBAGE_COLLECT_ESCAPE_KIND_CLOSURE_CAPTURE);
        captured = object;
        ZrCore_Value_InitAsRawObject(owner, ZrCore_ClosureValue_GetValue(cell), captured);
        object = ZR_CAST_RAW_OBJECT_AS_SUPER(closure);
        memcpy(&cellBefore, &cell->super.garbageCollectMark, sizeof(cellBefore));
        memcpy(&capturedBefore, &captured->garbageCollectMark, sizeof(capturedBefore));
    }
    uintptr_t address = (uintptr_t)object, sentinelAddress = (uintptr_t)sentinel;
    ZrCore_Value_InitAsRawObject(owner, &value, object);
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    if (mode != ESCAPE_FRESH) EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, object));
    if (failures) goto done;
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));
    mark_escape(foreign, &value, byValue);
    EXPECT(object->garbageCollectMark.escapeFlags == before.escapeFlags);
    EXPECT(object->garbageCollectMark.anchorScopeDepth == before.anchorScopeDepth);
    EXPECT(object->garbageCollectMark.promotionReason == before.promotionReason);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    EXPECT(ownerGc->ignoredObjectCount == (TZrSize)(mode != ESCAPE_FRESH));
    if (mode != ESCAPE_FRESH) EXPECT(ownerGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    if (cell) {
        EXPECT(!cell->anchoredEscapeFlags && !cell->anchoredPromotionReason);
        EXPECT(memcmp(&cellBefore, &cell->super.garbageCollectMark, sizeof(cellBefore)) == 0);
        EXPECT(memcmp(&capturedBefore, &captured->garbageCollectMark, sizeof(capturedBefore)) == 0);
    }
    if (failures) goto done;

    /* Owner escape must still perform the explicit-root handoff and reach the capture. */
    mark_escape(owner, &value, byValue);
    EXPECT(object->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
    EXPECT(object->garbageCollectMark.anchorScopeDepth == 3u);
    EXPECT(object->garbageCollectMark.promotionReason == ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    EXPECT(!ownerGc->ignoredObjectCount && !object->garbageCollectMark.explicitIgnoredRoot);
    if (cell) {
        EXPECT(cell->anchoredEscapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
        EXPECT(cell->anchoredPromotionReason == ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
        EXPECT(captured->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
        EXPECT(captured->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_CLOSURE_CAPTURE);
        EXPECT(captured->garbageCollectMark.anchorScopeDepth == 7u);
    }
    ZrCore_Value_ResetAsNull(&value);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    if (failures) goto done;
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(!retained_after_full_gc(foreign, sentinelAddress));
done:
    ZrCore_GlobalState_Free(other);
}

/* Direct closure escape entry points must leave another domain's cells untouched. */
typedef enum { CLOSURE_ANCHOR, CLOSURE_PROPAGATE, CLOSURE_NATIVE } ClosureEscapeApi;

typedef struct CellSnapshot {
    TZrUInt32 scopeDepth, captureFlags, anchoredFlags, anchoredReason;
    SZrGarbageCollectionObjectMark mark;
} CellSnapshot;

static void snapshot_cell(const SZrClosureValue *cell, CellSnapshot *out) {
    memset(out, 0, sizeof(*out));
    out->scopeDepth = cell->captureScopeDepth;
    out->captureFlags = cell->captureEscapeFlags;
    out->anchoredFlags = cell->anchoredEscapeFlags;
    out->anchoredReason = cell->anchoredPromotionReason;
    memcpy(&out->mark, &cell->super.garbageCollectMark, sizeof(out->mark));
}

static void closure_escape(SZrState *state, ClosureEscapeApi api, SZrRawObject *closure, SZrClosureValue *cell) {
    if (api == CLOSURE_ANCHOR) {
        ZrCore_ClosureValue_AnchorEscape(state, cell, ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN,
                                         ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    } else {
        ZrCore_Closure_PropagateEscapeFromObject(state, closure, ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN,
                                                 ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    }
}

static SZrFunction *capture_metadata_function(SZrState *state) {
    SZrFunction *function = ZrCore_Function_New(state);
    SZrFunctionClosureVariable *variable;
    EXPECT(function != NULL);
    if (function == NULL) return NULL;
    variable = (SZrFunctionClosureVariable *)ZrCore_Memory_RawMallocWithType(
            state->global, sizeof(*variable), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    EXPECT(variable != NULL);
    if (variable == NULL) return function;
    memset(variable, 0, sizeof(*variable));
    variable->scopeDepth = 5u;
    variable->escapeFlags = ZR_GARBAGE_COLLECT_ESCAPE_KIND_CLOSURE_CAPTURE;
    function->closureValueList = variable;
    function->closureValueLength = 1;
    return function;
}

static SZrRawObject *capturing_closure(SZrState *state, ClosureEscapeApi api,
                                       SZrFunction *metadata, SZrClosureValue *cell) {
    SZrRawObject *object;
    if (api == CLOSURE_NATIVE) {
        SZrClosureNative *closure = ZrCore_ClosureNative_New(state, 1);
        EXPECT(closure != NULL);
        if (closure == NULL) return NULL;
        closure->aotShimFunction = metadata;
        closure->closureValuesExtend[0] = ZrCore_ClosureValue_GetValue(cell);
        ZrCore_ClosureNative_GetCaptureOwners(closure)[0] = ZR_CAST_RAW_OBJECT_AS_SUPER(cell);
        object = ZR_CAST_RAW_OBJECT_AS_SUPER(closure);
    } else {
        SZrClosure *closure = ZrCore_Closure_New(state, 1);
        EXPECT(closure != NULL);
        if (closure == NULL) return NULL;
        closure->function = metadata;
        closure->closureValuesExtend[0] = cell;
        object = ZR_CAST_RAW_OBJECT_AS_SUPER(closure);
    }
    ZrCore_RawObject_Barrier(state, object, ZR_CAST_RAW_OBJECT_AS_SUPER(metadata));
    ZrCore_RawObject_Barrier(state, object, ZR_CAST_RAW_OBJECT_AS_SUPER(cell));
    return object;
}

static void foreign_closure_escape(SZrState *owner, ClosureEscapeApi api, int open) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *ownerGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    TZrStackValuePointer slot = owner->stackTop.valuePointer;
    SZrRawObject *sentinel = new_object(foreign);
    SZrRawObject *captured = new_object(owner);
    SZrFunction *metadata = NULL;
    SZrClosureValue *cell = NULL;
    SZrRawObject *closure = NULL;
    SZrGarbageCollectionObjectMark closureBefore, capturedBefore, sentinelBefore;
    CellSnapshot cellBefore, cellAfter;
    int rooted = 0;
    if (failures) goto done;

    /* An open cell tracks the owner stack slot; closing it copies the value in. */
    ZrCore_Value_InitAsRawObject(owner, ZrCore_Stack_GetValue(slot), captured);
    owner->stackTop.valuePointer = slot + 1;
    cell = ZrCore_Closure_FindOrCreateValue(owner, slot);
    EXPECT(cell != NULL);
    if (failures) goto done;
    if (!open) {
        ZrCore_Closure_CloseStackValue(owner, slot);
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(slot));
        owner->stackTop.valuePointer = slot;
    }
    EXPECT(ZrCore_ClosureValue_IsClosed(cell) == (TZrBool)!open);
    metadata = capture_metadata_function(owner);
    if (failures) goto done;
    closure = capturing_closure(owner, api, metadata, cell);
    if (failures) goto done;
    uintptr_t closureAddress = (uintptr_t)closure, sentinelAddress = (uintptr_t)sentinel;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, closure));
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, ZR_CAST_RAW_OBJECT_AS_SUPER(cell)));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, closure));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, ZR_CAST_RAW_OBJECT_AS_SUPER(cell)));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, closure));
    rooted = !failures;
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    if (failures) goto done;

    snapshot_cell(cell, &cellBefore);
    memcpy(&closureBefore, &closure->garbageCollectMark, sizeof(closureBefore));
    memcpy(&capturedBefore, &captured->garbageCollectMark, sizeof(capturedBefore));
    memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));
    closure_escape(foreign, api, closure, cell);
    snapshot_cell(cell, &cellAfter);
    EXPECT(cellAfter.scopeDepth == cellBefore.scopeDepth);
    EXPECT(cellAfter.captureFlags == cellBefore.captureFlags);
    EXPECT(cellAfter.anchoredFlags == cellBefore.anchoredFlags);
    EXPECT(cellAfter.anchoredReason == cellBefore.anchoredReason);
    EXPECT(memcmp(&cellBefore, &cellAfter, sizeof(cellBefore)) == 0);
    EXPECT(memcmp(&closureBefore, &closure->garbageCollectMark, sizeof(closureBefore)) == 0);
    EXPECT(memcmp(&capturedBefore, &captured->garbageCollectMark, sizeof(capturedBefore)) == 0);
    EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    EXPECT(ZrCore_ClosureValue_IsClosed(cell) == (TZrBool)!open);
    EXPECT(owner->stackClosureValueList == (open ? cell : NULL));
    EXPECT(ownerGc->ignoredObjectCount == 1 && ownerGc->ignoredObjects[0] == closure);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    if (failures) goto done;

    /* The owner still anchors the cell, merges metadata and reaches the value. */
    closure_escape(owner, api, closure, cell);
    EXPECT(cell->anchoredEscapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
    EXPECT(cell->anchoredPromotionReason == ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    EXPECT(cell->super.garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
    if (api != CLOSURE_ANCHOR) {
        EXPECT(cell->captureScopeDepth == 5u);
        EXPECT(cell->captureEscapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_CLOSURE_CAPTURE);
    }
    if (open) {
        /* Open cells defer value marking until the slot closes. */
        EXPECT(memcmp(&capturedBefore, &captured->garbageCollectMark, sizeof(capturedBefore)) == 0);
        ZrCore_Closure_CloseStackValue(owner, slot);
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(slot));
        owner->stackTop.valuePointer = slot;
        EXPECT(ZrCore_ClosureValue_IsClosed(cell));
    }
    EXPECT(captured->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN);
    if (api != CLOSURE_ANCHOR) {
        EXPECT(captured->garbageCollectMark.escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_CLOSURE_CAPTURE);
        EXPECT(captured->garbageCollectMark.anchorScopeDepth == 5u);
    }
    EXPECT(ownerGc->ignoredObjectCount == 1 && ownerGc->ignoredObjects[0] == closure);
    if (failures) goto done;

    EXPECT(retained_after_full_gc(owner, closureAddress));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(owner->global, closure));
    rooted = 0;
    EXPECT(!retained_after_full_gc(owner, closureAddress));
    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    if (failures) goto done;
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(!retained_after_full_gc(foreign, sentinelAddress));
done:
    if (rooted) (void)ZrCore_GarbageCollector_UnignoreObject(owner->global, closure);
    if (owner->stackTop.valuePointer != slot) {
        ZrCore_Closure_CloseStackValue(owner, slot);
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(slot));
        owner->stackTop.valuePointer = slot;
    }
    ZrCore_GlobalState_Free(other);
}

static void native_pin_null_and_handoff(SZrState *owner) {
    SZrState worker = {0};
    SZrRawObject *object = new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue value = {0};
    SZrGcNativeCallPin first = {0}, second = {0};
    if (!object) return;
    memset(&first, 0xff, sizeof(first));
    EXPECT(ZrCore_Gc_NativeCallPinObject(owner, NULL, &first));
    expect_empty_pin(&first);
    memset(&second, 0xff, sizeof(second));
    EXPECT(ZrCore_Gc_NativeCallPinValue(owner, NULL, &second));
    expect_empty_pin(&second);
    EXPECT(owner->global->garbageCollector->ignoredObjectCount == 0);

    ZrCore_RawObject_Construct(&worker.super, ZR_RAW_OBJECT_TYPE_THREAD);
    worker.global = owner->global;
    EXPECT(ZrCore_GcDomain_MutatorAttach(owner, &worker));
    if (failures) return;
    ZrCore_Value_InitAsRawObject(owner, &value, object);
    EXPECT(ZrCore_Gc_NativeCallPinObject(owner, object, &first));
    EXPECT(ZrCore_Gc_NativeCallPinValue(&worker, &value, &second));
    EXPECT(object->garbageCollectMark.nativeCallPinRefCount == 2);
    ZrCore_Gc_NativeCallUnpin(owner->global, &first);
    ZrCore_GcDomain_MutatorDetach(&worker);
    ZrCore_Value_ResetAsNull(&value);
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) return;
    EXPECT(second.object == object && object->garbageCollectMark.nativeCallPinRefCount == 1);
    EXPECT(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
    ZrCore_Gc_NativeCallUnpin(owner->global, &second);
    expect_empty_pin(&second);
    EXPECT(!retained_after_full_gc(owner, address));
}

static void foreign_native_pin(SZrState *owner, int byValue, int alreadyPinned) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(foreign);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue value = {0};
    SZrGcNativeCallPin pin = {0}, rejected = {0};
    SZrGarbageCollectionObjectMark before;
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    ZrCore_Value_InitAsRawObject(owner, &value, object);
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    if (alreadyPinned) EXPECT(ZrCore_Gc_NativeCallPinObject(owner, object, &pin));
    EXPECT(localGc->ignoredObjectCount == (TZrSize)alreadyPinned && foreignGc->ignoredObjectCount == 1);
    if (failures) goto done;

    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    TZrSize localRegions = localGc->regionCount, foreignRegions = foreignGc->regionCount;
    SZrRawObject **localRoots = localGc->ignoredObjects, **foreignRoots = foreignGc->ignoredObjects;
    memset(&rejected, 0xff, sizeof(rejected));
    TZrBool acquired = byValue ? ZrCore_Gc_NativeCallPinValue(foreign, &value, &rejected)
                               : ZrCore_Gc_NativeCallPinObject(foreign, object, &rejected);
    EXPECT(!acquired);
    expect_empty_pin(&rejected);
    EXPECT(object->garbageCollectMark.nativeCallPinRefCount == before.nativeCallPinRefCount);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == before.temporaryRootRefCount);
    /* Includes the registry index, pin/escape flags, storage and region identity. */
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(localGc->regionCount == localRegions && foreignGc->regionCount == foreignRegions);
    EXPECT(localGc->ignoredObjects == localRoots && localGc->ignoredObjectCount == (TZrSize)alreadyPinned);
    if (alreadyPinned) EXPECT(pin.object == object && localGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjects == foreignRoots && foreignGc->ignoredObjectCount == 1);
    EXPECT(foreignGc->ignoredObjects[0] == sentinel && sentinel->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(other, object));
    if (failures) goto done;

    if (!alreadyPinned) EXPECT(ZrCore_Gc_NativeCallPinValue(owner, &value, &pin));
    ZrCore_Value_ResetAsNull(&value);
    EXPECT(!retained_after_full_gc(foreign, address));
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    EXPECT(pin.object == object && ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(object->garbageCollectMark.nativeCallPinRefCount == 1 && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
    ZrCore_Gc_NativeCallUnpin(owner->global, &pin);
    expect_empty_pin(&pin);
    EXPECT(!object->garbageCollectMark.nativeCallPinRefCount && !object->garbageCollectMark.temporaryRootRefCount);
    EXPECT(!(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE));
    EXPECT(localGc->ignoredObjectCount == 0 && !retained_after_full_gc(owner, address));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(foreignGc->ignoredObjectCount == 0);
done:
    ZrCore_GlobalState_Free(other);
}

static void foreign_native_unpin(SZrState *owner, unsigned count, int preexisting) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(foreign);
    uintptr_t address = (uintptr_t)object, sentinelAddress = (uintptr_t)sentinel;
    SZrGcNativeCallPin pins[2] = {{0}}, foreignPin = {0};
    unsigned char tokens[sizeof(pins)];
    SZrGarbageCollectionObjectMark before, sentinelBefore;
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    if (preexisting) ZrCore_GarbageCollector_PinObject(owner, object, ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
    TZrUInt32 originalFlags = object->garbageCollectMark.pinFlags;
    EXPECT(!!(originalFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE) == preexisting);

    /* Both registries have a live native pin at index zero, but for different objects. */
    EXPECT(ZrCore_Gc_NativeCallPinObject(foreign, sentinel, &foreignPin));
    for (unsigned i = 0; i < count; ++i)
        EXPECT(ZrCore_Gc_NativeCallPinObject(owner, object, &pins[i]));
    EXPECT(localGc->ignoredObjectCount == 1 && object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(foreignGc->ignoredObjectCount == 1 && sentinel->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(object->garbageCollectMark.nativeCallPinRefCount == count);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == count);
    EXPECT(object->garbageCollectMark.nativeCallOwnsPinKind == !preexisting);
    if (failures) goto done;
    memcpy(tokens, pins, sizeof(tokens));
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));

    ZrCore_Gc_NativeCallUnpin(other, &pins[0]);
    EXPECT(memcmp(tokens, pins, sizeof(tokens)) == 0);
    EXPECT(object->garbageCollectMark.nativeCallPinRefCount == count);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == count);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(object->garbageCollectMark.pinFlags == before.pinFlags);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    EXPECT(localGc->ignoredObjectCount == 1 && localGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    if (failures) goto done;

    for (unsigned i = 0; i < count; ++i) {
        EXPECT(retained_after_full_gc(owner, address));
        if (failures) goto done;
        EXPECT(pins[i].object == object && ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
        EXPECT(object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
        ZrCore_Gc_NativeCallUnpin(owner->global, &pins[i]);
        expect_empty_pin(&pins[i]);
        ZrCore_Gc_NativeCallUnpin(owner->global, &pins[i]);
        expect_empty_pin(&pins[i]);
        EXPECT(object->garbageCollectMark.nativeCallPinRefCount == count - i - 1);
        EXPECT(object->garbageCollectMark.temporaryRootRefCount == count - i - 1);
    }
    EXPECT(object->garbageCollectMark.pinFlags == originalFlags && !object->garbageCollectMark.nativeCallOwnsPinKind);
    EXPECT(localGc->ignoredObjectCount == 0 && object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    if (failures) goto done;
    ZrCore_Gc_NativeCallUnpin(other, &foreignPin);
    expect_empty_pin(&foreignPin);
    EXPECT(foreignGc->ignoredObjectCount == 0 && !retained_after_full_gc(foreign, sentinelAddress));
done:
    ZrCore_GlobalState_Free(other);
}

static void foreign_root_lease(SZrState *owner, int alreadyLeased) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(foreign);
    uintptr_t address = (uintptr_t)object;
    SZrGcRootLease original = {0}, rejected = {0}, retry = {0};
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    EXPECT(localGc->ignoredObjectCount == 0 && foreignGc->ignoredObjectCount == 0);
    /* A foreign insertion would use index 1, distinct from the owner's index 0. */
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, sentinel));
    if (alreadyLeased) EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &original));
    TZrSize index = object->garbageCollectMark.ignoredRegistryIndex;
    TZrSize count = object->garbageCollectMark.temporaryRootRefCount;
    EXPECT(index == (alreadyLeased ? 0u : ZR_MAX_SIZE));
    EXPECT(count == (TZrSize)alreadyLeased && localGc->ignoredObjectCount == count);
    if (failures) goto done;

    EXPECT(!ZrCore_Gc_RootLeaseAcquire(foreign, object, &rejected));
    EXPECT(rejected.object == NULL);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == index);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == count);
    EXPECT(!object->garbageCollectMark.explicitIgnoredRoot);
    EXPECT(localGc->ignoredObjectCount == count);
    if (alreadyLeased) EXPECT(original.object == object && localGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    EXPECT(sentinel->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(other, object));
    if (failures) goto done;

    EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &retry));
    EXPECT(retry.object == object && object->garbageCollectMark.temporaryRootRefCount == count + 1);
    EXPECT(localGc->ignoredObjectCount == 1 && localGc->ignoredObjects[0] == object);
    if (alreadyLeased) ZrCore_Gc_RootLeaseRelease(owner->global, &original);
    EXPECT(!original.object && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(!retained_after_full_gc(foreign, address));
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    ZrCore_Gc_RootLeaseRelease(owner->global, &retry);
    EXPECT(!retry.object && object->garbageCollectMark.temporaryRootRefCount == 0);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(localGc->ignoredObjectCount == 0);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(foreignGc->ignoredObjectCount == 0);
done:
    ZrCore_GlobalState_Free(other);
}

static void foreign_lease_release(SZrState *owner, unsigned count) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(foreign);
    uintptr_t address = (uintptr_t)object;
    uintptr_t sentinelAddress = (uintptr_t)sentinel;
    SZrGcRootLease leases[2] = {{0}}, foreignLease = {0};
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));

    /* The same index in the other collector belongs to a different live lease. */
    EXPECT(ZrCore_Gc_RootLeaseAcquire(foreign, sentinel, &foreignLease));
    for (unsigned i = 0; i < count; ++i)
        EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &leases[i]));
    EXPECT(localGc->ignoredObjectCount == 1 && object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(foreignGc->ignoredObjectCount == 1 && sentinel->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == count);
    if (failures) goto done;

    ZrCore_Gc_RootLeaseRelease(other, &leases[0]);
    EXPECT(leases[0].object == object);
    if (count == 2) EXPECT(leases[1].object == object);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == count);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == 0);
    EXPECT(localGc->ignoredObjectCount == 1 && localGc->ignoredObjects[0] == object);
    EXPECT(foreignGc->ignoredObjectCount == 1 && foreignGc->ignoredObjects[0] == sentinel);
    EXPECT(foreignLease.object == sentinel && sentinel->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(sentinel->garbageCollectMark.ignoredRegistryIndex == 0);
    if (failures) goto done;

    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    for (unsigned i = 0; i < count; ++i) {
        ZrCore_Gc_RootLeaseRelease(owner->global, &leases[i]);
        EXPECT(leases[i].object == NULL);
        ZrCore_Gc_RootLeaseRelease(owner->global, &leases[i]);
        EXPECT(object->garbageCollectMark.temporaryRootRefCount == count - i - 1);
        if (i + 1 < count) {
            EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
            EXPECT(retained_after_full_gc(owner, address));
            if (failures) goto done;
        }
    }
    EXPECT(localGc->ignoredObjectCount == 0 && object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(!retained_after_full_gc(owner, address));
    ZrCore_Gc_RootLeaseRelease(other, &foreignLease);
    EXPECT(!foreignLease.object && foreignGc->ignoredObjectCount == 0);
    EXPECT(!retained_after_full_gc(foreign, sentinelAddress));
done:
    ZrCore_GlobalState_Free(other);
}

static void foreign_first_ownership(SZrState *owner, EZrOwnershipValueKind kind) {
    TZrBool (*acquire)(SZrState *, SZrTypeValue *, SZrTypeValue *) =
            kind == ZR_OWNERSHIP_VALUE_KIND_SHARED ? ZrCore_Ownership_SharePlainValue : ZrCore_Ownership_UniqueValue;
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *localGc = owner->global->garbageCollector;
    SZrGarbageCollector *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *localRoot = new_object(owner);
    SZrRawObject *foreignRoot = new_object(foreign);
    SZrRawObject *object = new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue plain = {0}, result = {0};
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(foreign, object));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(owner, localRoot));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(foreign, foreignRoot));
    TZrSize localCount = localGc->ignoredObjectCount;
    TZrSize foreignCount = foreignGc->ignoredObjectCount;
    if (failures) goto done;

    ZrCore_Value_InitAsRawObject(owner, &plain, object);
    EXPECT(!acquire(foreign, &result, &plain));
    EXPECT(ZR_VALUE_IS_TYPE_NULL(result.type) && !result.ownershipControl);
    EXPECT(plain.value.object == object && plain.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE);
    EXPECT(!object->ownershipControl && !plain.ownershipControl);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == 0);
    EXPECT(!object->garbageCollectMark.explicitIgnoredRoot);
    EXPECT(object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
    EXPECT(localGc->ignoredObjectCount == localCount && localGc->ignoredObjects[localCount - 1] == localRoot);
    EXPECT(foreignGc->ignoredObjectCount == foreignCount && foreignGc->ignoredObjects[foreignCount - 1] == foreignRoot);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(other, object));
    if (failures) {
        ZrCore_Ownership_ReleaseValue(foreign, &result);
        goto done;
    }

    EXPECT(acquire(owner, &result, &plain));
    EXPECT(result.ownershipKind == kind && result.value.object == object);
    EXPECT(result.ownershipControl && result.ownershipControl == object->ownershipControl);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 1);
    EXPECT(localGc->ignoredObjectCount == localCount + 1 && foreignGc->ignoredObjectCount == foreignCount);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(other, object));
    ZrCore_Value_ResetAsNull(&plain);
    EXPECT(!retained_after_full_gc(foreign, address));
    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    ZrCore_Ownership_ReleaseValue(owner, &result);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(result.type) && !object->ownershipControl);
    EXPECT(!object->garbageCollectMark.temporaryRootRefCount);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(localGc->ignoredObjectCount == localCount && foreignGc->ignoredObjectCount == foreignCount);
done:
    if (localRoot) ZrCore_GarbageCollector_UnignoreObject(owner->global, localRoot);
    if (foreignRoot) ZrCore_GarbageCollector_UnignoreObject(other, foreignRoot);
    ZrCore_GlobalState_Free(other);
}

static SZrRawObject *new_resource(SZrState *state) {
    SZrString *name = ZrCore_String_CreateFromNative(state, "DomainGuardResource");
    SZrObjectPrototype *prototype =
            name ? ZrCore_ObjectPrototype_New(state, name, ZR_OBJECT_PROTOTYPE_TYPE_CLASS) : NULL;
    EXPECT(prototype != NULL);
    if (prototype == NULL) return NULL;
    prototype->modifierFlags |= ZR_TYPE_MODIFIER_FLAG_RESOURCE;
    SZrObject *object = ZrCore_Object_New(state, prototype);
    EXPECT(object != NULL);
    if (object != NULL) ZrCore_Object_Init(state, object);
    return (SZrRawObject *)object;
}

static void release_value_call(SZrState *state, TZrPtr data) {
    ZrCore_Ownership_ReleaseValue(state, (SZrTypeValue *)data);
}

/* A foreign release must not empty the slot: the owner would lose its only way to release the object. */
static void foreign_release_exclusive(SZrState *owner, int resource, int loaned) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    TZrSize roots = ZrCore_GcDomain_GetOwnershipRootCount(owner);
    SZrRawObject *object = resource ? new_resource(owner) : new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue held = {0}, loan = {0}, before;
    if (failures) goto done;
    EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &held, object));
    if (loaned) {
        EXPECT(ZrCore_Ownership_LoanValue(owner, &loan, &held));
        held = loan;
    }
    EXPECT(held.ownershipKind == (loaned ? ZR_OWNERSHIP_VALUE_KIND_LOANED : ZR_OWNERSHIP_VALUE_KIND_UNIQUE));
    EXPECT((held.ownershipControl == NULL) == resource);
    if (failures) goto done;
    memcpy(&before, &held, sizeof(before));

    EXPECT(ZrCore_Exception_TryRun(foreign, release_value_call, &held) == ZR_THREAD_STATUS_FINE);
    EXPECT(held.value.object == object && held.ownershipKind == before.ownershipKind);
    EXPECT(memcmp(&before, &held, sizeof(before)) == 0);
    EXPECT(object->ownershipControl == before.ownershipControl);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == (TZrUInt32)!resource);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object) == (TZrBool)!resource);
    EXPECT(ZrCore_GcDomain_IsOwnershipRoot(owner, object) == (TZrBool)resource);
    if (resource) EXPECT(object->resourceLifecycleState == ZR_RESOURCE_LIFECYCLE_ALIVE);
    if (failures) goto done;

    EXPECT(retained_after_full_gc(owner, address));
    if (failures) goto done;
    EXPECT(ZrCore_Exception_TryRun(owner, release_value_call, &held) == ZR_THREAD_STATUS_FINE);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(held.type) && !held.ownershipControl && !object->ownershipControl);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(owner->global, object));
    EXPECT(ZrCore_GcDomain_GetOwnershipRootCount(owner) == roots);
    if (resource) EXPECT(object->resourceLifecycleState == ZR_RESOURCE_LIFECYCLE_DROPPED);
    EXPECT(!retained_after_full_gc(owner, address));
done:
    ZrCore_GlobalState_Free(other);
}

static int destructorCalls;

static TZrInt64 count_destructor(SZrState *state) {
    (void)state;
    ++destructorCalls;
    return 0;
}

static void count_strong_ref_change(SZrState *state, SZrRawObject *object, TZrInt32 delta, TZrPtr data) {
    (void)state;
    (void)object;
    (void)delta;
    ++*(int *)data;
}

static void notify_released_call(SZrState *state, TZrPtr data) {
    ZrCore_Ownership_NotifyObjectReleased(state, (SZrRawObject *)data);
}

/* A foreign notification must not cancel a pending resource drop or report references it does not hold. */
static void foreign_notify_released(SZrState *owner, int gcBox) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    int observed = 0;
    SZrRawObject *object = gcBox ? new_resource(owner) : new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue unique = {0}, held = {0};
    SZrGarbageCollectionObjectMark before;
    if (failures) goto done;
    if (gcBox) {
        SZrClosureNative *destructor = ZrCore_ClosureNative_New(owner, 0);
        EXPECT(destructor != NULL);
        if (!destructor) goto done;
        destructor->nativeFunction = count_destructor;
        ZrCore_RawObject_MarkAsPermanent(owner, ZR_CAST_RAW_OBJECT_AS_SUPER(destructor));
        ZrCore_ObjectPrototype_AddMeta(owner, ((SZrObject *)object)->prototype, ZR_META_DESTRUCTOR,
                                       ZR_CAST(SZrFunction *, ZR_CAST_RAW_OBJECT_AS_SUPER(destructor)));
    }
    EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &unique, object));
    EXPECT(gcBox ? ZrCore_Ownership_IntoGcBoxValue(owner, &held, &unique)
                 : ZrCore_Ownership_ShareValue(owner, &held, &unique));
    EXPECT(ZrCore_Ownership_IsGcBoxObject(object) == (TZrBool)gcBox);
    if (failures) goto done;
    SZrOwnershipControl *control = object->ownershipControl;
    ZrCore_GlobalState_SetOwnershipStrongRefObserver(other, count_strong_ref_change, &observed);
    memcpy(&before, &object->garbageCollectMark, sizeof(before));

    EXPECT(ZrCore_Exception_TryRun(foreign, notify_released_call, object) == ZR_THREAD_STATUS_FINE);
    EXPECT(ZrCore_Ownership_IsGcBoxObject(object) == (TZrBool)gcBox);
    EXPECT(observed == 0 && destructorCalls == 0);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(object->ownershipControl == control);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == (TZrUInt32)!gcBox);
    EXPECT(!ZrCore_GcDomain_IsOwnershipRoot(owner, object) && !ZrCore_GcDomain_IsOwnershipRoot(foreign, object));
    if (failures) goto done;

    if (gcBox) {
        /* The owner's collector still runs the destructor of an unreachable box. */
        ZrCore_Value_ResetAsNull(&held);
        (void)retained_after_full_gc(owner, address);
        EXPECT(destructorCalls == 1);
    } else {
        EXPECT(retained_after_full_gc(owner, address));
        ZrCore_Ownership_ReleaseValue(owner, &held);
        EXPECT(ZR_VALUE_IS_TYPE_NULL(held.type));
    }
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(destructorCalls == gcBox && observed == 0);
done:
    ZrCore_GlobalState_Free(other);
}

/* A foreign release must leave the handle usable, or the owner can never drop its root slot. */
static void foreign_root_handle_release(SZrState *owner, int cloned) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    TZrSize ownerRoots = ZrCore_GcDomain_GetRootCount(owner), foreignRoots = ZrCore_GcDomain_GetRootCount(foreign);
    SZrRawObject *object = new_object(owner), *sentinel = new_object(foreign), *resolved = NULL;
    uintptr_t address = (uintptr_t)object, sentinelAddress = (uintptr_t)sentinel;
    SZrGcRootHandle handle, clone, guard, before;
    memset(&handle, 0, sizeof(handle));
    memset(&clone, 0, sizeof(clone));
    memset(&guard, 0, sizeof(guard));
    if (failures) goto done;
    EXPECT(ZrCore_GcRootHandle_Create(owner, object, &handle));
    if (cloned) EXPECT(ZrCore_GcRootHandle_Clone(owner, &handle, &clone));
    EXPECT(ZrCore_GcRootHandle_Create(foreign, sentinel, &guard));
    if (failures) goto done;
    memcpy(&before, &handle, sizeof(before));

    ZrCore_GcRootHandle_Release(foreign, &handle);
    EXPECT(memcmp(&before, &handle, sizeof(before)) == 0);
    EXPECT(ZrCore_GcRootHandle_Resolve(owner, &handle, &resolved) && resolved == object);
    EXPECT(ZrCore_GcRootHandle_Resolve(foreign, &guard, &resolved) && resolved == sentinel);
    EXPECT(ZrCore_GcDomain_GetRootCount(owner) == ownerRoots + 1);
    EXPECT(ZrCore_GcDomain_GetRootCount(foreign) == foreignRoots + 1);
    if (failures) goto done;

    EXPECT(retained_after_full_gc(owner, address));
    ZrCore_GcRootHandle_Release(owner, &handle);
    EXPECT(memcmp(&before, &handle, sizeof(before)) != 0);
    EXPECT(!ZrCore_GcRootHandle_Resolve(owner, &handle, &resolved));
    if (cloned) {
        EXPECT(ZrCore_GcDomain_GetRootCount(owner) == ownerRoots + 1);
        EXPECT(retained_after_full_gc(owner, address));
        ZrCore_GcRootHandle_Release(owner, &clone);
    }
    EXPECT(ZrCore_GcDomain_GetRootCount(owner) == ownerRoots);
    EXPECT(!retained_after_full_gc(owner, address));
    EXPECT(retained_after_full_gc(foreign, sentinelAddress));
    ZrCore_GcRootHandle_Release(foreign, &guard);
    EXPECT(ZrCore_GcDomain_GetRootCount(foreign) == foreignRoots);
    EXPECT(!retained_after_full_gc(foreign, sentinelAddress));
done:
    ZrCore_GlobalState_Free(other);
}

/* Writing a result over another domain's owner would lose the only record of its reference. */
static void foreign_destination(SZrState *owner, EZrOwnershipValueKind kind) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    int resource = kind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE;
    SZrRawObject *object = resource ? new_resource(owner) : new_object(owner), *candidate = new_object(foreign);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue unique = {0}, shared = {0}, held = {0}, empty = {0}, number = {0}, before;
    if (failures) goto done;
    ZrCore_Value_ResetAsNull(&unique);
    ZrCore_Value_ResetAsNull(&shared);
    ZrCore_Value_ResetAsNull(&held);
    ZrCore_Value_ResetAsNull(&empty);
    ZrCore_Value_InitAsInt(foreign, &number, 7);
    if (resource) {
        EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &held, object));
    } else {
        EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &unique, object));
        EXPECT(ZrCore_Ownership_ShareValue(owner, kind == ZR_OWNERSHIP_VALUE_KIND_SHARED ? &held : &shared, &unique));
        if (kind == ZR_OWNERSHIP_VALUE_KIND_WEAK) EXPECT(ZrCore_Ownership_DegradeValue(owner, &held, &shared));
    }
    EXPECT(held.ownershipKind == kind);
    if (failures) goto done;
    memcpy(&before, &held, sizeof(before));

    for (int operation = 0; operation < 11 && !failures; ++operation) {
        TZrBool accepted = ZR_FALSE;
        switch (operation) {
            case 0: accepted = ZrCore_Ownership_InitUniqueValue(foreign, &held, candidate); break;
            case 1: accepted = ZrCore_Ownership_UniqueValue(foreign, &held, &empty); break;
            case 2: accepted = ZrCore_Ownership_BorrowValue(foreign, &held, &empty); break;
            case 3: accepted = ZrCore_Ownership_LoanValue(foreign, &held, &empty); break;
            case 4: accepted = ZrCore_Ownership_ReturnLoanValue(foreign, &held, &empty); break;
            case 5: accepted = ZrCore_Ownership_ShareValue(foreign, &held, &empty); break;
            case 6: accepted = ZrCore_Ownership_SharePlainValue(foreign, &held, &empty); break;
            case 7: accepted = ZrCore_Ownership_DegradeValue(foreign, &held, &empty); break;
            case 8: accepted = ZrCore_Ownership_WakeValue(foreign, &held, &empty); break;
            case 9: accepted = ZrCore_Ownership_ReturnToGcValue(foreign, &held, &empty); break;
            default: ZrCore_Ownership_AssignValue(foreign, &held, &number); break;
        }
        EXPECT(!accepted);
        EXPECT(memcmp(&before, &held, sizeof(before)) == 0);
        if (failures) fprintf(stderr, "destination operation %d\n", operation);
    }
    EXPECT(ZrCore_Ownership_GetStrongRefCount(candidate) == 0);
    if (failures) goto done;

    EXPECT(retained_after_full_gc(owner, address));
    ZrCore_Ownership_ReleaseValue(owner, &held);
    ZrCore_Ownership_ReleaseValue(owner, &shared);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(held.type) && ZR_VALUE_IS_TYPE_NULL(shared.type));
    EXPECT(!retained_after_full_gc(owner, address));
done:
    ZrCore_GlobalState_Free(other);
}

/* Moving or borrowing through another domain would hand it a value that only the owner can release. */
static void foreign_source(SZrState *owner, int resource, int loaned) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = resource ? new_resource(owner) : new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue unique = {0}, held = {0}, result = {0}, before;
    if (failures) goto done;
    ZrCore_Value_ResetAsNull(&unique);
    ZrCore_Value_ResetAsNull(&held);
    ZrCore_Value_ResetAsNull(&result);
    EXPECT(ZrCore_Ownership_InitUniqueValue(owner, loaned ? &unique : &held, object));
    if (loaned) EXPECT(ZrCore_Ownership_LoanValue(owner, &held, &unique));
    EXPECT(held.ownershipKind == (loaned ? ZR_OWNERSHIP_VALUE_KIND_LOANED : ZR_OWNERSHIP_VALUE_KIND_UNIQUE));
    if (failures) goto done;
    memcpy(&before, &held, sizeof(before));

    for (int operation = 0; operation < 5 && !failures; ++operation) {
        TZrBool accepted = ZR_FALSE;
        switch (operation) {
            case 0: accepted = ZrCore_Ownership_LoanValue(foreign, &result, &held); break;
            case 1: accepted = ZrCore_Ownership_ReturnLoanValue(foreign, &result, &held); break;
            case 2: accepted = ZrCore_Ownership_UniqueValue(foreign, &result, &held); break;
            case 3: accepted = ZrCore_Ownership_ShareValue(foreign, &result, &held); break;
            default: accepted = ZrCore_Ownership_BorrowValue(foreign, &result, &held); break;
        }
        EXPECT(!accepted);
        EXPECT(ZR_VALUE_IS_TYPE_NULL(result.type) && result.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE);
        EXPECT(memcmp(&before, &held, sizeof(before)) == 0);
        if (failures) fprintf(stderr, "source operation %d\n", operation);
    }
    if (failures) goto done;

    /* The owner can still borrow, move and release the same value. */
    EXPECT(ZrCore_Ownership_BorrowValue(owner, &result, &held) && result.value.object == object);
    ZrCore_Ownership_ReleaseValue(owner, &result);
    EXPECT(loaned ? ZrCore_Ownership_ReturnLoanValue(owner, &result, &held)
                  : ZrCore_Ownership_LoanValue(owner, &result, &held));
    EXPECT(ZR_VALUE_IS_TYPE_NULL(held.type));
    EXPECT(retained_after_full_gc(owner, address));
    ZrCore_Ownership_ReleaseValue(owner, &result);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(result.type));
    EXPECT(!retained_after_full_gc(owner, address));
done:
    ZrCore_GlobalState_Free(other);
}

/* Resetting or requeuing another domain's object would desynchronize its owner's collector. */
static void foreign_mark_reset(SZrState *owner, int barrierBack) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    SZrGarbageCollector *ownerGc = owner->global->garbageCollector, *foreignGc = other->garbageCollector;
    foreignGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    uintptr_t address = (uintptr_t)object;
    SZrGarbageCollectionObjectMark original, before;
    EZrGarbageCollectMode ownerMode = ownerGc->gcMode;
    SZrGcRootHandle handle;
    memset(&handle, 0, sizeof(handle));
    if (failures) goto done;
    EXPECT(ZrCore_GcRootHandle_Create(owner, object, &handle));
    if (failures) goto done;
    memcpy(&original, &object->garbageCollectMark, sizeof(original));
    ZrCore_RawObject_MarkAsReferenced(object);
    if (barrierBack) {
        /* In this state the barrier marks the object as queued, so its collector would skip it. */
        ownerGc->gcMode = foreignGc->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
        ZrCore_RawObject_SetGenerationalStatus(object, ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_SCANNED_PREVIOUS);
    }
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    SZrRawObject *link = object->gcList;
    SZrRawObject *ownerGray = ownerGc->waitToScanAgainObjectList, *foreignGray = foreignGc->waitToScanAgainObjectList;

    if (barrierBack) ZrCore_GarbageCollector_BarrierBack(foreign, object);
    else ZrCore_RawObject_MarkAsInit(foreign, object);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(object->gcList == link);
    EXPECT(ownerGc->waitToScanAgainObjectList == ownerGray);
    EXPECT(foreignGc->waitToScanAgainObjectList == foreignGray);
    foreignGc->waitToScanAgainObjectList = foreignGray;
    if (failures) goto done;

    /* The owner's own calls still take effect. */
    if (barrierBack) {
        ZrCore_GarbageCollector_BarrierBack(owner, object);
        EXPECT(object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_WAIT_TO_SCAN);
        EXPECT(object->garbageCollectMark.generationalStatus == ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_SCANNED);
        ownerGc->gcMode = ownerMode;
    } else {
        ZrCore_RawObject_MarkAsInit(owner, object);
        EXPECT(object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED);
        EXPECT(object->garbageCollectMark.generation == ownerGc->gcGeneration);
    }
    memcpy(&object->garbageCollectMark, &original, sizeof(original));
    EXPECT(retained_after_full_gc(owner, address));
    ZrCore_GcRootHandle_Release(owner, &handle);
    EXPECT(!retained_after_full_gc(owner, address));
done:
    ZrCore_GlobalState_Free(other);
}

typedef enum {
    PROTOTYPE_SUPER,
    PROTOTYPE_META_TABLE,
    PROTOTYPE_FIELD,
    PROTOTYPE_META,
    PROTOTYPE_MANAGED_FIELD,
    PROTOTYPE_MEMBER
} PrototypeCase;

typedef struct {
    SZrStructPrototype *prototype;
    SZrObjectPrototype *super;
    SZrString *name;
    SZrFunction *function;
} PrototypeFixture;

static PrototypeFixture new_prototype_fixture(SZrState *state) {
    PrototypeFixture fixture = {0};
    SZrString *superName = ZrCore_String_CreateFromNative(state, "DomainGuardSuper");
    SZrClosureNative *closure = ZrCore_ClosureNative_New(state, 0);
    fixture.name = ZrCore_String_CreateFromNative(state, "domainGuardMember");
    fixture.prototype = fixture.name ? ZrCore_StructPrototype_New(state, fixture.name) : NULL;
    fixture.super = superName ? ZrCore_ObjectPrototype_New(state, superName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS) : NULL;
    fixture.function = ZR_CAST(SZrFunction *, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    EXPECT(fixture.prototype != NULL && fixture.super != NULL && closure != NULL);
    if (failures) return fixture;
    closure->nativeFunction = count_destructor;
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    return fixture;
}

static void change_prototype(SZrState *state, PrototypeCase mode, SZrStructPrototype *target,
                             const PrototypeFixture *source) {
    SZrObjectPrototype *prototype = &target->super;
    SZrMemberDescriptor descriptor;
    switch (mode) {
        case PROTOTYPE_SUPER: ZrCore_ObjectPrototype_SetSuper(state, prototype, source->super); break;
        case PROTOTYPE_META_TABLE: ZrCore_ObjectPrototype_InitMetaTable(state, prototype); break;
        case PROTOTYPE_FIELD: ZrCore_StructPrototype_AddField(state, target, source->name, 8); break;
        case PROTOTYPE_META:
            ZrCore_ObjectPrototype_AddMeta(state, prototype, ZR_META_DESTRUCTOR, source->function);
            break;
        case PROTOTYPE_MANAGED_FIELD:
            ZrCore_ObjectPrototype_AddManagedField(state, prototype, source->name, 0, sizeof(SZrTypeValue), 0,
                                                   ZR_FALSE, ZR_FALSE, 0);
            break;
        default:
            memset(&descriptor, 0, sizeof(descriptor));
            descriptor.name = source->name;
            descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_METHOD;
            descriptor.methodFunction = source->function;
            (void)ZrCore_ObjectPrototype_AddMemberDescriptor(state, prototype, &descriptor);
            break;
    }
}

/* A prototype's tables belong to its owner's allocator and are scanned only by its owner's collector. */
static void foreign_prototype(SZrState *owner, PrototypeCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    PrototypeFixture mine = new_prototype_fixture(owner), theirs = new_prototype_fixture(foreign);
    SZrStructPrototype before;
    if (failures) goto done;
    memcpy(&before, mine.prototype, sizeof(before));

    change_prototype(foreign, mode, mine.prototype, &mine);
    EXPECT(memcmp(&before, mine.prototype, sizeof(before)) == 0);
    if (failures || mode == PROTOTYPE_META_TABLE) goto done;
    change_prototype(owner, mode, mine.prototype, &theirs);
    EXPECT(memcmp(&before, mine.prototype, sizeof(before)) == 0);
    if (failures) goto done;

    change_prototype(owner, mode, mine.prototype, &mine);
    EXPECT(mine.prototype->super.shapeGeneration != before.super.shapeGeneration);
    switch (mode) {
        case PROTOTYPE_SUPER: EXPECT(mine.prototype->super.superPrototype == mine.super); break;
        case PROTOTYPE_FIELD:
            EXPECT(mine.prototype->keyOffsetMap.elementCount == before.keyOffsetMap.elementCount + 1);
            break;
        case PROTOTYPE_META:
            EXPECT(mine.prototype->super.metaTable.metas[ZR_META_DESTRUCTOR] != NULL &&
                   mine.prototype->super.metaTable.metas[ZR_META_DESTRUCTOR]->function == mine.function);
            break;
        case PROTOTYPE_MANAGED_FIELD: EXPECT(mine.prototype->super.managedFieldCount == 1); break;
        default: EXPECT(mine.prototype->super.memberDescriptorCount == 1); break;
    }
done:
    ZrCore_GlobalState_Free(other);
}

typedef enum { MODULE_INFO, MODULE_PRO_EXPORT, MODULE_DESCRIPTOR } ModuleCase;

static void change_module(SZrState *state, ModuleCase mode, SZrObjectModule *module, SZrString *name,
                          const SZrTypeValue *value) {
    SZrModuleExportDescriptor descriptor;
    switch (mode) {
        case MODULE_INFO: ZrCore_Module_SetInfo(state, module, name, 7, name); break;
        case MODULE_PRO_EXPORT: ZrCore_Module_AddProExport(state, module, name, value); break;
        default:
            memset(&descriptor, 0, sizeof(descriptor));
            descriptor.name = name;
            (void)ZrCore_Module_RegisterExportDescriptor(state, module, &descriptor);
            break;
    }
}

/* A module's export tables belong to its owner's allocator and are scanned only by its owner's collector. */
static void foreign_module(SZrState *owner, ModuleCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    SZrObjectModule *module = ZrCore_Module_Create(owner), before;
    SZrString *name = ZrCore_String_CreateFromNative(owner, "domainGuardExport");
    SZrString *foreignName = ZrCore_String_CreateFromNative(foreign, "domainGuardExport");
    SZrRawObject *object = new_object(owner), *outsider = new_object(foreign);
    SZrTypeValue value, foreignValue;
    EXPECT(module != NULL && name != NULL && foreignName != NULL);
    if (failures) goto done;
    ZrCore_Value_InitAsRawObject(owner, &value, object);
    ZrCore_Value_InitAsRawObject(foreign, &foreignValue, outsider);
    memcpy(&before, module, sizeof(before));

    change_module(foreign, mode, module, name, &value);
    EXPECT(memcmp(&before, module, sizeof(before)) == 0);
    if (failures) goto done;
    change_module(owner, mode, module, foreignName, &value);
    EXPECT(memcmp(&before, module, sizeof(before)) == 0);
    if (mode == MODULE_PRO_EXPORT) {
        change_module(owner, mode, module, name, &foreignValue);
        EXPECT(memcmp(&before, module, sizeof(before)) == 0);
    }
    if (failures) goto done;

    change_module(owner, mode, module, name, &value);
    switch (mode) {
        case MODULE_INFO: EXPECT(module->moduleName == name && module->fullPath == name && module->pathHash == 7); break;
        case MODULE_DESCRIPTOR:
            EXPECT(module->exportDescriptorLength == 1 && module->exportDescriptors[0].name == name);
            break;
        default: {
            const SZrTypeValue *exported = ZrCore_Module_GetProExport(owner, module, name);
            EXPECT(exported != NULL && exported->value.object == object);
            break;
        }
    }
done:
    ZrCore_GlobalState_Free(other);
}

typedef void (*PairWrite)(SZrState *, SZrObject *, SZrHashKeyValuePair *, const SZrTypeValue *);

/* The pair writers that skip the fast path must apply the same domain rule as the checked one. */
static void foreign_pair_write(SZrState *owner, PairWrite write) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    SZrObject *holder = (SZrObject *)new_object(owner);
    SZrString *name = ZrCore_String_CreateFromNative(owner, "domainGuardPair");
    SZrRawObject *first = new_object(owner), *second = new_object(owner), *outsider = new_object(foreign);
    SZrTypeValue key, value, next, foreignValue, before;
    SZrHashKeyValuePair *pair = NULL;
    EXPECT(name != NULL);
    if (failures) goto done;
    ZrCore_Value_InitAsRawObject(owner, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    ZrCore_Value_InitAsRawObject(owner, &value, first);
    ZrCore_Value_InitAsRawObject(owner, &next, second);
    ZrCore_Value_InitAsRawObject(foreign, &foreignValue, outsider);
    EXPECT(ZrCore_Object_TrySetValue(owner, holder, &key, &value));
    if (!failures) pair = ZrCore_HashSet_Find(owner, &holder->nodeMap, &key);
    EXPECT(pair != NULL);
    if (failures) goto done;
    before = pair->value;

    write(foreign, holder, pair, &next);
    EXPECT(memcmp(&before, &pair->value, sizeof(before)) == 0);
    pair->value = before;
    write(owner, holder, pair, &foreignValue);
    EXPECT(memcmp(&before, &pair->value, sizeof(before)) == 0);
    pair->value = before;
    write(owner, holder, pair, &next);
    EXPECT(pair->value.value.object == second);
done:
    ZrCore_GlobalState_Free(other);
}

typedef enum { FUNCTION_FREE, FUNCTION_LAYOUT_CACHE, FUNCTION_BINDING, FUNCTION_LINK } FunctionCase;

static TZrBool change_function(SZrState *state, FunctionCase mode, SZrFunction *function) {
    switch (mode) {
        case FUNCTION_FREE: ZrCore_Function_Free(state, function); return ZR_TRUE;
        case FUNCTION_LAYOUT_CACHE: ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, function); return ZR_TRUE;
        case FUNCTION_BINDING: return ZrCore_Function_UpsertModuleMetadataBinding(state, function, 5) != NULL;
        default: return ZrCore_CallBinding_LinkFunction(state, function, NULL);
    }
}

/* A function's buffers come from its owner's allocator, so another domain must not free or grow them. */
static void foreign_function(SZrState *owner, FunctionCase mode) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    SZrFunction *function = ZrCore_Function_New(owner), before;
    EXPECT(function != NULL);
    if (failures) goto done;
    if (mode == FUNCTION_LINK) {
        function->callBindingInstructionMap = ZrCore_Memory_RawMallocWithType(
                owner->global, sizeof(TZrUInt32), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        EXPECT(function->callBindingInstructionMap != NULL);
        if (failures) goto done;
        function->callBindingInstructionMap[0] = 0;
        function->callBindingInstructionMapLength = 1;
    } else if (mode == FUNCTION_BINDING) {
        for (TZrMetadataToken token = 1; token <= 4; token++) {
            SZrMetadataTokenBinding *binding = ZrCore_Function_UpsertModuleMetadataBinding(owner, function, token);
            EXPECT(binding != NULL);
            if (failures) goto done;
            binding->refToken = token;
        }
    } else {
        function->prototypeFrameTypeLayoutStates = ZrCore_Memory_RawMallocWithType(
                owner->global, sizeof(TZrUInt8), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        EXPECT(function->prototypeFrameTypeLayoutStates != NULL);
        if (failures) goto done;
        function->prototypeFrameTypeLayoutStates[0] = 0;
        function->prototypeFrameTypeLayoutLength = 1;
    }
    memcpy(&before, function, sizeof(before));

    TZrBool changed = change_function(foreign, mode, function);
    EXPECT(memcmp(&before, function, sizeof(before)) == 0);
    if (mode == FUNCTION_BINDING || mode == FUNCTION_LINK) EXPECT(!changed);
    if (failures) goto done;

    EXPECT(change_function(owner, mode, function));
    if (mode == FUNCTION_BINDING) EXPECT(function->moduleMetadataBindingLength == 5);
    else if (mode == FUNCTION_LINK) EXPECT(function->callBindingInstructionMap == NULL);
    else EXPECT(function->prototypeFrameTypeLayoutStates == NULL);
done:
    ZrCore_GlobalState_Free(other);
}

/* Child functions live inside their parent's block. Freeing the parent must drop them from the remembered set. */
static void inline_child_function_free(SZrState *state) {
    SZrGarbageCollector *gc = state->global->garbageCollector;
    SZrFunction *parent = ZrCore_Function_New(state), *source = ZrCore_Function_New(state), *children;
    SZrRawObject *other = new_object(state), *value = new_object(state);
    EXPECT(parent != NULL && source != NULL);
    if (failures) return;
    children = ZrCore_Memory_RawMallocWithType(state->global, sizeof(*children), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    EXPECT(children != NULL);
    if (failures) return;
    ZrCore_Function_CopyToInline(children, source);
    parent->childFunctionList = children;
    parent->childFunctionLength = 1;
    children->super.garbageCollectMark.storageKind = ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_PINNED;
    ZrCore_GarbageCollector_PinObject(state, other, ZR_GARBAGE_COLLECT_PIN_KIND_HOST_HANDLE);

    ZrCore_GarbageCollector_Barrier(state, &children->super, value);
    ZrCore_GarbageCollector_Barrier(state, other, value);
    EXPECT(gc->rememberedObjectCount == 2 && gc->rememberedObjects[0] == &children->super);

    ZrCore_Function_Free(state, parent);
    EXPECT(gc->rememberedObjectCount == 1 && gc->rememberedObjects[0] == other);
    EXPECT(other->garbageCollectMark.rememberedRegistryIndex == 0);
}

typedef struct TransferCalls {
    int prepared, committed, aborted;
    SZrTypeValue *target;
} TransferCalls;

static EZrDomainTransferStatus transfer_prepare(SZrState *state, SZrGcDomainIdentity targetDomain, SZrTypeValue *source,
                                                SZrDomainTransferProviderToken *token, TZrPtr data) {
    (void)targetDomain;
    ((TransferCalls *)data)->prepared++;
    memset(token, 0, sizeof(*token));
    token->words[0] = 1;
    if (source->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE) ZrCore_Ownership_ReleaseValue(state, source);
    return ZR_DOMAIN_TRANSFER_STATUS_OK;
}

static EZrDomainTransferStatus transfer_commit(SZrState *state, SZrDomainTransferProviderToken *token,
                                               SZrTypeValue *target, TZrPtr data) {
    TransferCalls *calls = data;
    (void)state;
    (void)token;
    calls->committed++;
    *target = *calls->target;
    return ZR_DOMAIN_TRANSFER_STATUS_OK;
}

static void transfer_abort(SZrDomainTransferProviderToken *token, TZrPtr data) {
    (void)token;
    ((TransferCalls *)data)->aborted++;
}

/* A provider must only see values of the source domain and only publish values of the target domain. */
static void foreign_transfer(SZrState *owner, int resource, int commit) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *foreign = other->mainThreadState;
    other->garbageCollector->stopGcFlag = ZR_TRUE;
    TransferCalls calls = {0};
    SZrDomainTransferProvider provider = {0};
    SZrDomainTransferContract contract = {0};
    SZrDomainTransferDiagnostic diagnostic = {0};
    SZrOwnershipTransferEnvelope *envelope = NULL;
    SZrTypeValue held = {0}, source = {0}, target = {0}, before;
    SZrRawObject *object = resource ? new_resource(owner) : new_object(owner);
    SZrRawObject *local = commit ? (resource ? new_resource(foreign) : new_object(foreign)) : NULL;
    if (failures) goto done;
    provider.providerToken = contract.providerToken = 7;
    provider.providerContractHash = contract.providerContractHash = 11;
    provider.prepare = transfer_prepare;
    provider.commit = transfer_commit;
    provider.abort = transfer_abort;
    provider.userData = &calls;
    contract.kind = resource ? ZR_DOMAIN_TRANSFER_KIND_RESOURCE_MOVE : ZR_DOMAIN_TRANSFER_KIND_IMMUTABLE_HANDLE;
    contract.schemaVersion = 1;
    contract.schemaHash = 13;
    contract.flags = ZR_DOMAIN_TRANSFER_FLAG_DROP_ON_FAILURE;
    contract.provider = &provider;
    ZrCore_Value_ResetAsNull(&held);
    ZrCore_Value_ResetAsNull(&source);
    ZrCore_Value_ResetAsNull(&target);
    if (resource) EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &held, object));
    else ZrCore_Value_InitAsRawObject(owner, &held, object);
    if (commit && resource) EXPECT(ZrCore_Ownership_InitUniqueValue(foreign, &source, local));
    else if (commit) ZrCore_Value_InitAsRawObject(foreign, &source, local);
    if (failures) goto done;
    memcpy(&before, &held, sizeof(before));

    if (!commit) {
        envelope = ZrCore_OwnershipTransfer_PrepareCrossDomain(
                foreign, ZrCore_GcDomain_GetIdentity(owner), &contract, &held, &diagnostic);
        EXPECT(envelope == NULL && calls.prepared == 0 && calls.aborted == 0);
        EXPECT(diagnostic.status == ZR_DOMAIN_TRANSFER_STATUS_SOURCE_GC_EDGE);
        EXPECT(memcmp(&before, &held, sizeof(before)) == 0);
        if (envelope) ZrCore_OwnershipTransfer_Free(foreign, envelope);
        if (failures) goto done;
        envelope = ZrCore_OwnershipTransfer_PrepareCrossDomain(
                owner, ZrCore_GcDomain_GetIdentity(foreign), &contract, &held, &diagnostic);
        EXPECT(envelope != NULL && calls.prepared == 1);
        if (envelope) ZrCore_OwnershipTransfer_Free(owner, envelope);
        EXPECT(calls.aborted == 1);
        goto done;
    }

    /* The provider first answers with a value of the source domain, then with one of the target domain. */
    envelope = ZrCore_OwnershipTransfer_PrepareCrossDomain(
            owner, ZrCore_GcDomain_GetIdentity(foreign), &contract, &held, &diagnostic);
    EXPECT(envelope != NULL);
    if (!envelope) goto done;
    EXPECT(ZrCore_OwnershipTransfer_Publish(envelope));
    EXPECT(ZrCore_OwnershipTransfer_Claim(envelope, foreign, 3, 5));
    SZrRawObject *kept = resource ? new_resource(owner) : new_object(owner);
    SZrTypeValue wrong = {0};
    ZrCore_Value_ResetAsNull(&wrong);
    if (resource) EXPECT(ZrCore_Ownership_InitUniqueValue(owner, &wrong, kept));
    else ZrCore_Value_InitAsRawObject(owner, &wrong, kept);
    calls.target = &wrong;
    if (!failures) {
        EXPECT(!ZrCore_OwnershipTransfer_CommitCrossDomain(envelope, foreign, 3, 5, &target, &diagnostic));
        EXPECT(diagnostic.status == ZR_DOMAIN_TRANSFER_STATUS_PROVIDER_COMMIT_FAILED && calls.committed == 1);
        EXPECT(ZR_VALUE_IS_TYPE_NULL(target.type) == (TZrBool)!resource);
        if (resource) EXPECT(ZrCore_GcDomain_IsOwnershipRoot(owner, kept));
    }
    if (resource) {
        /* The domain that owns the rejected value can still release it. */
        ZrCore_Ownership_ReleaseValue(owner, &wrong);
        EXPECT(kept->resourceLifecycleState == ZR_RESOURCE_LIFECYCLE_DROPPED);
    }
    ZrCore_Value_ResetAsNull(&target);
    if (!failures) {
        calls.target = &source;
        EXPECT(ZrCore_OwnershipTransfer_CommitCrossDomain(envelope, foreign, 3, 5, &target, &diagnostic));
        EXPECT(target.value.object == local && calls.committed == 2 && calls.aborted == 0);
        ZrCore_Ownership_ReleaseValue(foreign, &target);
    }
    ZrCore_OwnershipTransfer_Free(owner, envelope);
done:
    ZrCore_GlobalState_Free(other);
}

static void unique_acquire_with_shared_owners(SZrState *state, unsigned count) {
    SZrGarbageCollector *gc = state->global->garbageCollector;
    TZrSize baseline = gc->ignoredObjectCount;
    SZrRawObject *object = new_object(state);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue plain = {0}, shared[2] = {0}, unique = {0};
    SZrGcRootLease host = {0};
    if (!object) return;
    ZrCore_Value_InitAsRawObject(state, &plain, object);
    ZrCore_Value_InitAsInt(state, &unique, 17);
    for (unsigned i = 0; i < count; ++i)
        EXPECT(ZrCore_Ownership_SharePlainValue(state, &shared[i], &plain));
    SZrOwnershipControl *control = object->ownershipControl;
    EXPECT(control && control->strongRefCount == count && control->ownsGcIgnore);
    EXPECT(gc->ignoredObjectCount == baseline + 1);
    if (failures) return;

    /* The owners alone must keep the plain object alive through rejection. */
    EXPECT(!ZrCore_Ownership_UniqueValue(state, &unique, &plain));
    EXPECT(unique.type == ZR_VALUE_TYPE_INT64 && unique.value.nativeObject.nativeInt64 == 17);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == count);
    EXPECT(retained_after_full_gc(state, address));
    if (failures) return;
    EXPECT(!ZrCore_Ownership_UniqueValue(state, &shared[0], &plain));
    EXPECT(!ZrCore_Ownership_InitUniqueValue(state, &shared[0], object));
    EXPECT(retained_after_full_gc(state, address));
    if (failures) return;
    EXPECT(plain.value.object == object && plain.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE);
    EXPECT(!plain.ownershipControl && object->ownershipControl == control);
    for (unsigned i = 0; i < count; ++i) {
        EXPECT(shared[i].ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED);
        EXPECT(shared[i].value.object == object && shared[i].ownershipControl == control);
    }
    EXPECT(control->object == object && control->objectIsAlive && control->strongRefCount == count);
    EXPECT(control->ownsGcIgnore && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(gc->ignoredObjectCount == baseline + 1 && ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    if (failures) return;

    /* Only now add an independent root for the gap between ownership modes. */
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &host));
    for (unsigned i = 0; i < count; ++i) {
        ZrCore_Ownership_ReleaseValue(state, &shared[i]);
        EXPECT(ZR_VALUE_IS_TYPE_NULL(shared[i].type) && !shared[i].ownershipControl);
        EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == count - i - 1);
    }
    EXPECT(!object->ownershipControl && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(retained_after_full_gc(state, address));
    if (failures) return;
    EXPECT(ZrCore_Ownership_UniqueValue(state, &unique, &plain));
    EXPECT(plain.value.object == object && !plain.ownershipControl);
    EXPECT(unique.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE && unique.value.object == object);
    EXPECT(unique.ownershipControl && unique.ownershipControl == object->ownershipControl);
    ZrCore_Gc_RootLeaseRelease(state->global, &host);
    EXPECT(retained_after_full_gc(state, address));
    if (failures) return;
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 1);
    ZrCore_Ownership_ReleaseValue(state, &unique);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(unique.type) && !object->ownershipControl);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(gc->ignoredObjectCount == baseline);
    ZrCore_Value_ResetAsNull(&plain);
    EXPECT(!retained_after_full_gc(state, address));
}

static void unique_return_with_alias(SZrState *state, int aliasDestination) {
    SZrGarbageCollector *gc = state->global->garbageCollector;
    TZrSize baseline = gc->ignoredObjectCount;
    SZrRawObject *object = new_object(state);
    uintptr_t address = (uintptr_t)object;
    SZrTypeValue unique = {0}, alias = {0}, result = {0};
    if (!object) return;
    EXPECT(ZrCore_Ownership_InitUniqueValue(state, &unique, object));
    ZrCore_Value_Copy(state, &alias, &unique);
    SZrOwnershipControl *control = unique.ownershipControl;
    EXPECT(control && control == alias.ownershipControl);
    EXPECT(unique.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE);
    EXPECT(alias.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 2);
    EXPECT(gc->ignoredObjectCount == baseline + 1);
    if (failures) return;

    /* Preparing an alias destination must not consume the second owner. */
    ZrCore_Value_InitAsInt(state, &result, 17);
    EXPECT(!ZrCore_Ownership_ReturnToGcValue(state, aliasDestination ? &alias : &result, &unique));
    EXPECT(result.type == ZR_VALUE_TYPE_INT64 && result.value.nativeObject.nativeInt64 == 17);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 2);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(retained_after_full_gc(state, address));
    if (failures) return; /* Never inspect a collected object after a broken handoff. */
    EXPECT(unique.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE && unique.value.object == object);
    EXPECT(alias.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED && alias.value.object == object);
    EXPECT(unique.ownershipControl == control && alias.ownershipControl == control);
    EXPECT(object->ownershipControl == control && control->object == object && control->objectIsAlive);
    EXPECT(control->strongRefCount == 2 && control->ownsGcIgnore);
    EXPECT(gc->ignoredObjectCount == baseline + 1 && ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    if (failures) return;

    ZrCore_Ownership_ReleaseValue(state, &alias);
    EXPECT(ZR_VALUE_IS_TYPE_NULL(alias.type) && !alias.ownershipControl);
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 1);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_Ownership_ReturnToGcValue(state, &result, &unique));
    EXPECT(ZR_VALUE_IS_TYPE_NULL(unique.type) && !unique.ownershipControl);
    EXPECT(result.value.object == object && result.isGarbageCollectable);
    EXPECT(result.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE && !result.ownershipControl);
    EXPECT(!object->ownershipControl && ZrCore_Ownership_GetStrongRefCount(object) == 0);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(gc->ignoredObjectCount == baseline);
    ZrCore_Value_ResetAsNull(&result);
    EXPECT(!retained_after_full_gc(state, address));
}

static void unique_return_detach_result(SZrState *state) {
    SZrRawObject *object = new_object(state), *previous = new_object(state);
    SZrTypeValue unique = {0}, alias = {0}, result = {0};
    if (!object || !previous) return;
    EXPECT(ZrCore_Ownership_InitUniqueValue(state, &unique, object));
    EXPECT(ZrCore_Ownership_InitUniqueValue(state, &result, previous));
    ZrCore_Value_Copy(state, &alias, &unique);
    EXPECT(!ZrCore_Ownership_DetachValue(state, &result, &unique));
    EXPECT(ZR_VALUE_IS_TYPE_NULL(result.type) && !previous->ownershipControl);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, previous));
    EXPECT(ZrCore_Ownership_GetStrongRefCount(object) == 2);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    if (failures) return;
    ZrCore_Ownership_ReleaseValue(state, &alias);
    EXPECT(ZrCore_Ownership_DetachValue(state, &result, &unique));
    EXPECT(result.value.object == object && !object->ownershipControl);
}

static void temporary_roots(SZrState *state) {
    SZrRawObject *object = new_object(state);
    SZrGcRootLease first = {0}, second = {0}, empty = {0};
    SZrGarbageCollectionObjectMark before;
    TZrSize count = state->global->garbageCollector->ignoredObjectCount;
    if (object == NULL) return;
    before = object->garbageCollectMark;
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, NULL, &empty) && empty.object == NULL);
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &first));
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &second));
    EXPECT(!ZrCore_Gc_RootLeaseAcquire(state, object, &first));
    EXPECT(state->global->garbageCollector->ignoredObjectCount == count + 1);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == 2);
    EXPECT(object->garbageCollectMark.storageKind == before.storageKind);
    EXPECT(object->garbageCollectMark.regionKind == before.regionKind);
    EXPECT(object->garbageCollectMark.regionId == before.regionId);
    EXPECT(object->garbageCollectMark.regionDescriptorIndex == before.regionDescriptorIndex);
    EXPECT(object->garbageCollectMark.pinFlags == before.pinFlags);
    EXPECT(object->garbageCollectMark.escapeFlags == before.escapeFlags);
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    ZrCore_Gc_RootLeaseRelease(state->global, &first);
    ZrCore_Gc_RootLeaseRelease(state->global, &first);
    EXPECT(first.object == NULL && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    ZrCore_Gc_RootLeaseRelease(state->global, &second);
    EXPECT(second.object == NULL && object->garbageCollectMark.temporaryRootRefCount == 0);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    EXPECT(state->global->garbageCollector->ignoredObjectCount == count);
    /* A pre-existing explicit owner also survives both temporary releases. */
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, object));
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &first));
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &second));
    ZrCore_Gc_RootLeaseRelease(state->global, &second);
    ZrCore_Gc_RootLeaseRelease(state->global, &first);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, object));
    if (ZrCore_Gc_RootLeaseAcquire(state, object, &first)) {
        state->global->garbageCollector->stopGcFlag = ZR_FALSE;
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        state->global->garbageCollector->stopGcFlag = ZR_TRUE;
        EXPECT(first.object == object);
        EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, first.object));
        ZrCore_Gc_RootLeaseRelease(state->global, &first);
    } else ++failures;
}

#define DISTINCT_ROOTS_PER_WORKER 96
typedef struct Worker {
    SZrState state;
    SZrRawObject *object;
    int second;
    int failed;
    int protectedAfterFirstRelease;
    int distinct;
    int foreignOnly;
    SZrRawObject *objects[DISTINCT_ROOTS_PER_WORKER];
} Worker;
static TestAtomic stage;
static TestAtomic cancelled;

static int wait_stage(int target) {
    for (int attempt = 0; attempt < 5000; ++attempt) {
        if (atomic_get(&cancelled)) return 0;
        if (atomic_get(&stage) >= target) return 1;
        sleep_ms();
    }
    atomic_set(&cancelled, 1);
    return 0;
}

static void worker_run(Worker *worker) {
    SZrGcNativeCallPin pin = {0};
    int entered = 0;
    if (worker->foreignOnly) {
        SZrGcRootLease lease = {0};
        atomic_set(&stage, 1);
        worker->failed = !ZrCore_Gc_RootLeaseAcquire(&worker->state, worker->object, &lease);
        ZrCore_Gc_RootLeaseRelease(worker->state.global, &lease);
        atomic_set(&stage, 2);
        return;
    }
    TZrBool pinned = ZR_FALSE;
    if (!ZrCore_GcDomain_MutatorEnter(&worker->state)) goto failed;
    entered = 1;
    if (worker->distinct) {
        SZrGcRootLease leases[DISTINCT_ROOTS_PER_WORKER] = {{0}};
        atomic_increment(&stage);
        if (!wait_stage(4)) goto failed;
        for (int round = 0; round < 12; ++round) {
            for (int index = 0; index < DISTINCT_ROOTS_PER_WORKER; ++index) {
                if (!ZrCore_Gc_RootLeaseAcquire(&worker->state, worker->objects[index], &leases[index])) {
                    worker->failed = 1;
                    goto distinct_cleanup;
                }
                if (!ZrCore_GarbageCollector_IsObjectIgnoredFast(worker->state.global, worker->objects[index]))
                    worker->failed = 1;
            }
            /* Interleaved deletes force swap-index repair while peers query/grow. */
            for (int parity = 0; parity < 2; ++parity)
                for (int index = parity; index < DISTINCT_ROOTS_PER_WORKER; index += 2)
                    ZrCore_Gc_RootLeaseRelease(worker->state.global, &leases[index]);
        }
distinct_cleanup:
        for (int index = 0; index < DISTINCT_ROOTS_PER_WORKER; ++index)
            ZrCore_Gc_RootLeaseRelease(worker->state.global, &leases[index]);
        goto cleanup;
    }
    if (worker->second && !wait_stage(1)) goto failed;
    pinned = ZrCore_Gc_NativeCallPinObject(&worker->state, worker->object, &pin);
    if (!pinned) goto failed;
    if (worker->second) {
        atomic_set(&stage, 2);
        if (!wait_stage(3)) goto failed;
        worker->protectedAfterFirstRelease =
                ZrCore_GarbageCollector_IsObjectIgnored(worker->state.global, worker->object) &&
                (worker->object->garbageCollectMark.pinFlags & ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE) != 0;
    } else {
        atomic_set(&stage, 1);
        if (!wait_stage(2)) goto failed;
        ZrCore_Gc_NativeCallUnpin(worker->state.global, &pin);
        pinned = ZR_FALSE;
        atomic_set(&stage, 3);
    }
    goto cleanup;
failed:
    worker->failed = 1;
    atomic_set(&cancelled, 1);
cleanup:
    if (pinned) ZrCore_Gc_NativeCallUnpin(worker->state.global, &pin);
    if (entered) ZrCore_GcDomain_MutatorLeave(&worker->state);
}

#ifdef _WIN32
static DWORD WINAPI worker_entry(LPVOID argument) { worker_run((Worker *)argument); return 0; }
static int start_thread(TestThread *thread, Worker *worker) {
    *thread = CreateThread(NULL, 0, worker_entry, worker, 0, NULL);
    return *thread != NULL;
}
static void join_thread(TestThread thread) {
    /* Never detach/free a worker while it is running; CTest bounds a deadlock. */
    EXPECT(WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(thread);
}
#else
static void *worker_entry(void *argument) { worker_run((Worker *)argument); return NULL; }
static int start_thread(TestThread *thread, Worker *worker) { return pthread_create(thread, NULL, worker_entry, worker) == 0; }
static void join_thread(TestThread thread) { EXPECT(pthread_join(thread, NULL) == 0); }
#endif

static void same_object_threads(SZrState *state) {
    Worker workers[2];
    TestThread threads[2];
    int attached = 0;
    int started = 0;
    SZrRawObject *object = new_object(state);
    TZrUInt32 originalFlags;
    if (object == NULL) return;
    originalFlags = object->garbageCollectMark.pinFlags;
    memset(workers, 0, sizeof(workers));
    atomic_set(&stage, 0);
    atomic_set(&cancelled, 0);
    for (int index = 0; index < 2; ++index) {
        Worker *worker = &workers[index];
        ZrCore_RawObject_Construct(&worker->state.super, ZR_RAW_OBJECT_TYPE_THREAD);
        worker->state.global = state->global;
        worker->object = object;
        worker->second = index;
        if (!ZrCore_GcDomain_MutatorAttach(state, &worker->state)) {
            ++failures;
            goto cleanup;
        }
        ++attached;
    }
    for (int index = 0; index < 2; ++index) {
        if (!start_thread(&threads[index], &workers[index])) {
            ++failures;
            atomic_set(&cancelled, 1);
            goto cleanup;
        }
        ++started;
    }
cleanup:
    /* Join every started worker before touching its record or checking results. */
    for (int index = 0; index < started; ++index) join_thread(threads[index]);
    for (int index = 0; index < attached; ++index) ZrCore_GcDomain_MutatorDetach(&workers[index].state);
    if (started == 2) {
        EXPECT(!workers[0].failed && !workers[1].failed);
        EXPECT(workers[1].protectedAfterFirstRelease);
        EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
        EXPECT(object->garbageCollectMark.pinFlags == originalFlags);
    }
}

static void distinct_root_threads(SZrState *state) {
    Worker workers[4];
    TestThread threads[4];
    int attached = 0, started = 0;
    TZrSize originalCount = state->global->garbageCollector->ignoredObjectCount;
    memset(workers, 0, sizeof(workers));
    atomic_set(&stage, 0);
    atomic_set(&cancelled, 0);
    for (int index = 0; index < 4; ++index) {
        Worker *worker = &workers[index];
        worker->distinct = 1;
        for (int item = 0; item < DISTINCT_ROOTS_PER_WORKER; ++item) {
            worker->objects[item] = new_object(state);
            if (worker->objects[item] == NULL) goto cleanup;
        }
        ZrCore_RawObject_Construct(&worker->state.super, ZR_RAW_OBJECT_TYPE_THREAD);
        worker->state.global = state->global;
        if (!ZrCore_GcDomain_MutatorAttach(state, &worker->state)) { ++failures; goto cleanup; }
        ++attached;
    }
    for (int index = 0; index < 4; ++index) {
        if (!start_thread(&threads[index], &workers[index])) {
            ++failures;
            atomic_set(&cancelled, 1);
            goto cleanup;
        }
        ++started;
    }
cleanup:
    for (int index = 0; index < started; ++index) join_thread(threads[index]);
    for (int index = 0; index < attached; ++index) ZrCore_GcDomain_MutatorDetach(&workers[index].state);
    for (int index = 0; index < started; ++index) {
        EXPECT(!workers[index].failed);
        for (int item = 0; item < DISTINCT_ROOTS_PER_WORKER; ++item) {
            SZrRawObject *object = workers[index].objects[item];
            EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
            EXPECT(object->garbageCollectMark.ignoredRegistryIndex == ZR_MAX_SIZE);
            EXPECT(object->garbageCollectMark.temporaryRootRefCount == 0);
        }
    }
    EXPECT(state->global->garbageCollector->ignoredObjectCount == originalCount);
}

static void reserve_oom(SZrState *state) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrRawObject *warm = new_object(state);
    SZrRawObject *target = new_object(state);
    SZrGcNativeCallPin warmPin = {0};
    SZrGcNativeCallPin pin = {0};
    SZrRawObject **roots = NULL;
    SZrRawObject **oldTable;
    SZrGarbageCollectionObjectMark before;
    TZrSize oldCount, oldCapacity;
    TZrBool pinned;
    if (warm == NULL || target == NULL) return;
    /* Establish the pinned region before arming the registry-array fault. */
    pinned = ZrCore_Gc_NativeCallPinObject(state, warm, &warmPin);
    EXPECT(pinned);
    if (!pinned) return;
    ZrCore_Gc_NativeCallUnpin(state->global, &warmPin);
    oldCapacity = collector->ignoredObjectCapacity;
    EXPECT(oldCapacity > 0 && collector->ignoredObjectCount == 0);
    if (oldCapacity == 0 || collector->ignoredObjectCount != 0) return;
    roots = (SZrRawObject **)calloc((size_t)oldCapacity, sizeof(*roots));
    EXPECT(roots != NULL);
    if (roots == NULL) return;
    for (TZrSize index = 0; index < oldCapacity; ++index) {
        roots[index] = new_object(state);
        if (roots[index] == NULL || !ZrCore_GarbageCollector_IgnoreObject(state, roots[index])) {
            ++failures;
            goto cleanup;
        }
    }
    oldCount = collector->ignoredObjectCount;
    oldTable = collector->ignoredObjects;
    before = target->garbageCollectMark;
    /* Current registry growth seam doubles pointer capacity; this selects its
     * ARRAY allocation, not an object or GC-region descriptor allocation. */
    failArrayBytes = oldCapacity * 2 * sizeof(*oldTable);
    pinned = ZrCore_Gc_NativeCallPinObject(state, target, &pin);
    failArrayBytes = 0;
    EXPECT(reserveFailures == 1 && !pinned && pin.object == NULL);
    EXPECT(collector->ignoredObjects == oldTable);
    EXPECT(collector->ignoredObjectCount == oldCount && collector->ignoredObjectCapacity == oldCapacity);
    EXPECT(target->garbageCollectMark.ignoredRegistryIndex == before.ignoredRegistryIndex);
    EXPECT(target->garbageCollectMark.pinFlags == before.pinFlags);
    EXPECT(target->garbageCollectMark.temporaryRootRefCount == before.temporaryRootRefCount);
    EXPECT(target->garbageCollectMark.nativeCallPinRefCount == before.nativeCallPinRefCount);
    EXPECT(target->garbageCollectMark.explicitIgnoredRoot == before.explicitIgnoredRoot);
    EXPECT(target->garbageCollectMark.nativeCallOwnsPinKind == before.nativeCallOwnsPinKind);
    EXPECT(target->garbageCollectMark.storageKind == before.storageKind);
    EXPECT(target->garbageCollectMark.heapGenerationKind == before.heapGenerationKind);
    EXPECT(target->garbageCollectMark.regionKind == before.regionKind);
    EXPECT(target->garbageCollectMark.regionId == before.regionId);
    EXPECT(target->garbageCollectMark.regionDescriptorIndex == before.regionDescriptorIndex);
    EXPECT(target->garbageCollectMark.escapeFlags == before.escapeFlags);
    EXPECT(target->garbageCollectMark.anchorScopeDepth == before.anchorScopeDepth);
    EXPECT(target->garbageCollectMark.promotionReason == before.promotionReason);
    for (TZrSize index = 0; index < oldCount; ++index) {
        EXPECT(collector->ignoredObjects[index] == roots[index]);
        EXPECT(roots[index]->garbageCollectMark.ignoredRegistryIndex == index);
        EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, roots[index]));
    }
    if (pinned) ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    pinned = ZrCore_Gc_NativeCallPinObject(state, target, &pin);
    EXPECT(pinned);
    if (pinned) {
        EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, target));
        ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    }
cleanup:
    failArrayBytes = 0;
    for (TZrSize index = 0; index < oldCapacity; ++index) {
        if (roots[index] != NULL) (void)ZrCore_GarbageCollector_UnignoreObject(state->global, roots[index]);
    }
    free(roots);
}


/* Fill the real descriptor table using live native pins. No collector field is
 * forged; all object allocations finish before the descriptor growth fault. */
static void region_reserve_oom(SZrState *state) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrRawObject *target = new_object(state);
    SZrRawObject **objects = NULL;
    SZrGcNativeCallPin *pins = NULL;
    SZrGcNativeCallPin pin = {0};
    SZrGcRootLease lease = {0};
    SZrGarbageCollectionObjectMark before;
    SZrGarbageCollectRegionDescriptor *savedRegions = NULL;
    SZrGarbageCollectRegionDescriptor *oldRegions;
    SZrRawObject **oldRoots;
    TZrSize poolCount, used = 0, oldCount, oldCapacity, oldRootCount, oldRootCapacity;
    TZrUInt32 oldNextId;
    int failuresBefore = reserveFailures;
    TZrBool pinned;
    if (target == NULL) return;
    EXPECT(collector->regionCapacity > 0 && collector->regionCapacity < 1024);
    if (collector->regionCapacity == 0 || collector->regionCapacity >= 1024) return;
    /* Existing ordinary and explicit owners must survive the failed pin. */
    if (!ZrCore_Gc_RootLeaseAcquire(state, target, &lease)) { ++failures; return; }
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(state, target));
    poolCount = collector->regionCapacity * 2 + 16;
    objects = (SZrRawObject **)calloc((size_t)poolCount, sizeof(*objects));
    pins = (SZrGcNativeCallPin *)calloc((size_t)poolCount, sizeof(*pins));
    EXPECT(objects != NULL && pins != NULL);
    if (objects == NULL || pins == NULL) goto cleanup;
    for (TZrSize i = 0; i < poolCount; ++i) {
        objects[i] = new_object(state);
        if (objects[i] == NULL) goto cleanup;
    }
    while (collector->regionCount < collector->regionCapacity && used < poolCount) {
        if (!ZrCore_Gc_NativeCallPinObject(state, objects[used], &pins[used])) {
            ++failures;
            goto cleanup;
        }
        ++used;
    }
    EXPECT(collector->regionCount == collector->regionCapacity);
    if (collector->regionCount != collector->regionCapacity) goto cleanup;
    /* Live pinned descriptors cannot be reused. Target root insertion already
     * exists, so the armed ARRAY request can only be region metadata growth. */
    oldCount = collector->regionCount;
    oldCapacity = collector->regionCapacity;
    oldRegions = collector->regions;
    oldNextId = collector->nextRegionId;
    oldRoots = collector->ignoredObjects;
    oldRootCount = collector->ignoredObjectCount;
    oldRootCapacity = collector->ignoredObjectCapacity;
    before = target->garbageCollectMark;
    savedRegions = (SZrGarbageCollectRegionDescriptor *)malloc(
            (size_t)oldCount * sizeof(*savedRegions));
    EXPECT(savedRegions != NULL);
    if (savedRegions == NULL) goto cleanup;
    memcpy(savedRegions, oldRegions, (size_t)oldCount * sizeof(*savedRegions));
    failArrayBytes = oldCapacity * 2 * sizeof(*oldRegions);
    fprintf(stderr, "arm region metadata reserve: count=%zu capacity=%zu bytes=%zu\n",
            (size_t)oldCount, (size_t)oldCapacity, (size_t)failArrayBytes);
    pinned = ZrCore_Gc_NativeCallPinObject(state, target, &pin);
    failArrayBytes = 0;
    EXPECT(reserveFailures == failuresBefore + 1 && !pinned);
    EXPECT(pin.object == NULL && pin.pinKind == ZR_GARBAGE_COLLECT_PIN_KIND_NONE &&
           !pin.ignoredAddedByCaller && !pin.pinKindAddedByCaller);
    EXPECT(lease.object == target);
    EXPECT(memcmp(&before, &target->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(collector->regions == oldRegions && collector->regionCount == oldCount &&
           collector->regionCapacity == oldCapacity && collector->nextRegionId == oldNextId);
    EXPECT(memcmp(savedRegions, collector->regions,
                  (size_t)oldCount * sizeof(*savedRegions)) == 0);
    EXPECT(collector->ignoredObjects == oldRoots && collector->ignoredObjectCount == oldRootCount &&
           collector->ignoredObjectCapacity == oldRootCapacity);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, target));
    if (pinned) ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    pinned = ZrCore_Gc_NativeCallPinObject(state, target, &pin);
    EXPECT(pinned && pin.object == target);
    if (pinned) {
        EXPECT(target->garbageCollectMark.nativeCallPinRefCount == 1 &&
               target->garbageCollectMark.temporaryRootRefCount == 2);
        ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    }
    EXPECT(target->garbageCollectMark.nativeCallPinRefCount == 0 &&
           target->garbageCollectMark.temporaryRootRefCount == 1 &&
           target->garbageCollectMark.explicitIgnoredRoot);
cleanup:
    failArrayBytes = 0;
    for (TZrSize i = 0; i < used; ++i)
        ZrCore_Gc_NativeCallUnpin(state->global, &pins[i]);
    ZrCore_Gc_RootLeaseRelease(state->global, &lease);
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(state->global, target));
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, target));
    free(savedRegions);
    free(pins);
    free(objects);
}

typedef enum { STACK_EMPTY, STACK_PARTIAL, STACK_FULL } RootStackShape;

static void foreign_temporary_push(SZrState *owner, int leased, RootStackShape shape) {
    SZrGlobalState *other = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(other != NULL);
    if (!other) return;
    SZrState *target = other->mainThreadState;
    SZrGarbageCollector *ownerGc = owner->global->garbageCollector;
    SZrGarbageCollector *targetGc = other->garbageCollector;
    targetGc->stopGcFlag = ZR_TRUE;
    SZrRawObject *object = new_object(owner);
    SZrRawObject *sentinel = new_object(target);
    SZrRawObject *entry = shape == STACK_EMPTY ? NULL : new_object(target);
    uintptr_t address = (uintptr_t)object, entryAddress = (uintptr_t)entry;
    SZrGcRootLease lease = {0};
    if (failures) goto done;
    EXPECT(ZrCore_GcDomain_ObjectBelongsToState(owner, object));
    EXPECT(!ZrCore_GcDomain_ObjectBelongsToState(target, object));
    EXPECT(ZrCore_GarbageCollector_IgnoreObject(target, sentinel));
    if (leased) EXPECT(ZrCore_Gc_RootLeaseAcquire(owner, object, &lease));
    EXPECT(target->temporaryRootLength == 0 && owner->temporaryRootLength == 0);
    if (failures) goto done;

    /* Force the empty and full cases onto the allocation boundary. */
    ZrCore_Gc_TemporaryRootsFree(target);
    if (entry) EXPECT(ZrCore_Gc_TemporaryRootPush(target, entry));
    if (shape == STACK_FULL) {
        while (!failures && target->temporaryRootLength < target->temporaryRootCapacity) {
            SZrRawObject *next = target->temporaryRootLength % 2 ? sentinel : entry;
            EXPECT(ZrCore_Gc_TemporaryRootPush(target, next));
        }
    }
    TZrSize depth = target->temporaryRootLength, capacity = target->temporaryRootCapacity;
    SZrRawObject **stack = target->temporaryRoots;
    if (shape == STACK_EMPTY) EXPECT(!stack && !capacity);
    if (shape == STACK_PARTIAL) EXPECT(depth == 1 && depth < capacity);
    if (shape == STACK_FULL) EXPECT(depth > 0 && depth == capacity);
    if (failures) goto done;
    SZrRawObject **ownerTable = ownerGc->ignoredObjects, **targetTable = targetGc->ignoredObjects;
    TZrSize ownerCapacity = ownerGc->ignoredObjectCapacity, targetCapacity = targetGc->ignoredObjectCapacity;
    SZrGarbageCollectionObjectMark before, sentinelBefore, entryBefore;
    memcpy(&before, &object->garbageCollectMark, sizeof(before));
    memcpy(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore));
    if (entry) memcpy(&entryBefore, &entry->garbageCollectMark, sizeof(entryBefore));

    EXPECT(ZrCore_Gc_TemporaryRootPush(target, NULL));
    EXPECT(target->temporaryRootLength == depth && target->temporaryRootCapacity == capacity);
    EXPECT(!ZrCore_Gc_TemporaryRootPush(target, object));
    EXPECT(target->temporaryRootLength == depth);
    EXPECT(target->temporaryRootCapacity == capacity && target->temporaryRoots == stack);
    for (TZrSize i = 0; i < depth; ++i) EXPECT(target->temporaryRoots[i] == (i % 2 ? sentinel : entry));
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == (TZrSize)leased);
    EXPECT(memcmp(&before, &object->garbageCollectMark, sizeof(before)) == 0);
    EXPECT(memcmp(&sentinelBefore, &sentinel->garbageCollectMark, sizeof(sentinelBefore)) == 0);
    if (entry) EXPECT(memcmp(&entryBefore, &entry->garbageCollectMark, sizeof(entryBefore)) == 0);
    EXPECT(ownerGc->ignoredObjects == ownerTable && ownerGc->ignoredObjectCapacity == ownerCapacity);
    EXPECT(targetGc->ignoredObjects == targetTable && targetGc->ignoredObjectCapacity == targetCapacity);
    EXPECT(ownerGc->ignoredObjectCount == (TZrSize)leased && owner->temporaryRootLength == 0);
    if (leased) EXPECT(lease.object == object && ownerGc->ignoredObjects[0] == object);
    EXPECT(targetGc->ignoredObjectCount == 1 && targetGc->ignoredObjects[0] == sentinel);
    if (failures) goto done;

    EXPECT(ZrCore_Gc_TemporaryRootPush(owner, object));
    EXPECT(owner->temporaryRootLength == 1 && owner->temporaryRoots[0] == object);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == (TZrSize)leased + 1);
    EXPECT(retained_after_full_gc(owner, address));
    if (entry) EXPECT(retained_after_full_gc(target, entryAddress));
    if (failures) goto done;
    ZrCore_Gc_TemporaryRootsRestore(owner, 0);
    EXPECT(!owner->temporaryRootLength && object->garbageCollectMark.temporaryRootRefCount == (TZrSize)leased);
    if (leased) {
        EXPECT(retained_after_full_gc(owner, address));
        if (failures) goto done;
        ZrCore_Gc_RootLeaseRelease(owner->global, &lease);
    }
    EXPECT(!ownerGc->ignoredObjectCount && !retained_after_full_gc(owner, address));
    ZrCore_Gc_TemporaryRootsRestore(target, 0);
    EXPECT(!target->temporaryRootLength && !sentinel->garbageCollectMark.temporaryRootRefCount);
    EXPECT(ZrCore_GarbageCollector_UnignoreObject(other, sentinel));
    EXPECT(!targetGc->ignoredObjectCount && !retained_after_full_gc(target, (uintptr_t)sentinel));
    if (shape != STACK_EMPTY) EXPECT(!retained_after_full_gc(target, entryAddress));
done:
    ZrCore_GlobalState_Free(other);
}

static void temporary_roots_throw(SZrState *state, TZrPtr data) {
    SZrRawObject *object = (SZrRawObject *)data;
    for (unsigned i = 0u; i < 33u; ++i) EXPECT(ZrCore_Gc_TemporaryRootPush(state, object));
    ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_YIELD);
}
static void state_temporary_roots(SZrState *state) {
    SZrRawObject *object = new_object(state);
    SZrGcRootLease lease = {0};
    EXPECT(object != NULL);
    if (object == NULL) return;
    TZrSize registryCount = state->global->garbageCollector->ignoredObjectCount;
    EXPECT(ZrCore_Gc_TemporaryRootPush(state, object));
    EXPECT(state->temporaryRootLength == 1 && object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(state->global->garbageCollector->ignoredObjectCount == registryCount);
    EXPECT(ZrCore_Gc_RootLeaseAcquire(state, object, &lease));
    EXPECT(ZrCore_Exception_TryRun(state, temporary_roots_throw, object) == ZR_THREAD_STATUS_YIELD);
    EXPECT(state->temporaryRootLength == 1 && object->garbageCollectMark.temporaryRootRefCount == 2);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    EXPECT(object->type == ZR_RAW_OBJECT_TYPE_OBJECT);
    ZrCore_Gc_TemporaryRootsRestore(state, 0u);
    EXPECT(object->garbageCollectMark.temporaryRootRefCount == 1);
    EXPECT(ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    ZrCore_Gc_RootLeaseRelease(state->global, &lease);
    EXPECT(state->temporaryRootLength == 0 && object->garbageCollectMark.temporaryRootRefCount == 0);
    EXPECT(!ZrCore_GarbageCollector_IsObjectIgnored(state->global, object));
    for (TZrSize i = 0u; i < state->temporaryRootCapacity; ++i) EXPECT(ZrCore_Gc_TemporaryRootPush(state, object));
    TZrSize depth = state->temporaryRootLength;
    failArrayBytes = state->temporaryRootCapacity * 2u * sizeof(*state->temporaryRoots);
    EXPECT(!ZrCore_Gc_TemporaryRootPush(state, object));
    failArrayBytes = 0u;
    EXPECT(state->temporaryRootLength == depth && object->garbageCollectMark.temporaryRootRefCount == depth);
    ZrCore_Gc_TemporaryRootsRestore(state, 0u);
}
static int elision_mode(SZrGcDomain *domain) {
#ifdef _WIN32
    return (int)InterlockedCompareExchange((volatile LONG *)&domain->elisionMode, 0, 0);
#else
    return (int)__atomic_load_n(&domain->elisionMode, __ATOMIC_ACQUIRE);
#endif
}
static void elision_foreign_handoff(SZrState *state) {
    Worker worker = {0};
    TestThread thread;
    worker.foreignOnly = 1;
    worker.state.global = state->global;
    worker.state.gcDomain = state->gcDomain;
    worker.object = new_object(state);
    atomic_set(&stage, 0);
    atomic_set(&cancelled, 0);
    EXPECT(elision_mode(state->gcDomain) == 1);
    ZrCore_GcDomain_MutationLock(state->gcDomain);
    int started = start_thread(&thread, &worker);
    EXPECT(started);
    if (started) {
        EXPECT(wait_stage(1));
        for (unsigned i = 0; i < 5000 && elision_mode(state->gcDomain) == 1; ++i) sleep_ms();
        EXPECT(elision_mode(state->gcDomain) == 2 && atomic_get(&stage) == 1);
        /* A draining owner can finish nested work needed to exit its scope. */
        ZrCore_GcDomain_MutationLock(state->gcDomain);
        ZrCore_GcDomain_Lock(state->gcDomain);
        ZrCore_GcDomain_Unlock(state->gcDomain);
        ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    }
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    if (started) { join_thread(thread); EXPECT(!worker.failed && atomic_get(&stage) == 2); }
    EXPECT(elision_mode(state->gcDomain) == 0);
}

int main(int argc, char **argv) {
    SZrGlobalState *global;
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    InitializeCriticalSection(&allocationLock);
#endif
    if (argc != 2) return 2;
    global = ZrCore_GlobalState_New(tracked_allocator, NULL, 1, NULL);
    EXPECT(global != NULL);
    if (global != NULL) {
        /* These tests retain native fixture addresses and do not request GC. */
        global->garbageCollector->stopGcFlag = ZR_TRUE;
        if (strcmp(argv[1], "state_temporary_roots") == 0) state_temporary_roots(global->mainThreadState);
        else if (strcmp(argv[1], "foreign_push_unrooted_empty") == 0) foreign_temporary_push(global->mainThreadState, 0, STACK_EMPTY);
        else if (strcmp(argv[1], "foreign_push_unrooted_partial") == 0) foreign_temporary_push(global->mainThreadState, 0, STACK_PARTIAL);
        else if (strcmp(argv[1], "foreign_push_unrooted_full") == 0) foreign_temporary_push(global->mainThreadState, 0, STACK_FULL);
        else if (strcmp(argv[1], "foreign_push_leased_empty") == 0) foreign_temporary_push(global->mainThreadState, 1, STACK_EMPTY);
        else if (strcmp(argv[1], "foreign_push_leased_partial") == 0) foreign_temporary_push(global->mainThreadState, 1, STACK_PARTIAL);
        else if (strcmp(argv[1], "foreign_push_leased_full") == 0) foreign_temporary_push(global->mainThreadState, 1, STACK_FULL);
        else if (strcmp(argv[1], "elision_foreign_handoff") == 0) elision_foreign_handoff(global->mainThreadState);
        else if (strcmp(argv[1], "explicit_before_pin") == 0) explicit_root(global->mainThreadState, 0);
        else if (strcmp(argv[1], "explicit_during_pin") == 0) explicit_root(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_ignore_direct_unrooted") == 0) foreign_ignore(global->mainThreadState, 0, UNROOTED);
        else if (strcmp(argv[1], "foreign_ignore_direct_explicit") == 0) foreign_ignore(global->mainThreadState, 0, EXPLICIT_ROOT);
        else if (strcmp(argv[1], "foreign_ignore_direct_leased") == 0) foreign_ignore(global->mainThreadState, 0, LEASED_ROOT);
        else if (strcmp(argv[1], "foreign_ignore_fast_unrooted") == 0) foreign_ignore(global->mainThreadState, 1, UNROOTED);
        else if (strcmp(argv[1], "foreign_ignore_fast_explicit") == 0) foreign_ignore(global->mainThreadState, 1, EXPLICIT_ROOT);
        else if (strcmp(argv[1], "foreign_ignore_fast_leased") == 0) foreign_ignore(global->mainThreadState, 1, LEASED_ROOT);
        else if (strcmp(argv[1], "foreign_unignore_explicit") == 0) foreign_unignore(global->mainThreadState, EXPLICIT_ONLY);
        else if (strcmp(argv[1], "foreign_unignore_explicit_first") == 0) foreign_unignore(global->mainThreadState, EXPLICIT_FIRST);
        else if (strcmp(argv[1], "foreign_unignore_lease_first") == 0) foreign_unignore(global->mainThreadState, LEASE_FIRST);
        else if (strcmp(argv[1], "remove_miss_empty") == 0) foreign_unignore(global->mainThreadState, REMOVE_MISS_EMPTY);
        else if (strcmp(argv[1], "remove_miss_occupied") == 0) foreign_unignore(global->mainThreadState, REMOVE_MISS_OCCUPIED);
        else if (strcmp(argv[1], "same_object_threads") == 0) same_object_threads(global->mainThreadState);
        else if (strcmp(argv[1], "temporary_roots") == 0) temporary_roots(global->mainThreadState);
        else if (strcmp(argv[1], "native_pin_null_and_handoff") == 0) native_pin_null_and_handoff(global->mainThreadState);
        else if (strcmp(argv[1], "foreign_escape_raw_fresh") == 0) foreign_escape(global->mainThreadState, 0, ESCAPE_FRESH);
        else if (strcmp(argv[1], "foreign_escape_raw_rooted") == 0) foreign_escape(global->mainThreadState, 0, ESCAPE_ROOTED);
        else if (strcmp(argv[1], "foreign_escape_raw_closure") == 0) foreign_escape(global->mainThreadState, 0, ESCAPE_CLOSURE);
        else if (strcmp(argv[1], "foreign_escape_value_fresh") == 0) foreign_escape(global->mainThreadState, 1, ESCAPE_FRESH);
        else if (strcmp(argv[1], "foreign_escape_value_rooted") == 0) foreign_escape(global->mainThreadState, 1, ESCAPE_ROOTED);
        else if (strcmp(argv[1], "foreign_escape_value_closure") == 0) foreign_escape(global->mainThreadState, 1, ESCAPE_CLOSURE);
        else if (strcmp(argv[1], "foreign_closure_anchor_open") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_ANCHOR, 1);
        else if (strcmp(argv[1], "foreign_closure_anchor_closed") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_ANCHOR, 0);
        else if (strcmp(argv[1], "foreign_closure_propagate_open") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_PROPAGATE, 1);
        else if (strcmp(argv[1], "foreign_closure_propagate_closed") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_PROPAGATE, 0);
        else if (strcmp(argv[1], "foreign_closure_native_open") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_NATIVE, 1);
        else if (strcmp(argv[1], "foreign_closure_native_closed") == 0) foreign_closure_escape(global->mainThreadState, CLOSURE_NATIVE, 0);
        else if (strcmp(argv[1], "foreign_permanent_fresh") == 0) foreign_permanent(global->mainThreadState, PERMANENT_FRESH);
        else if (strcmp(argv[1], "foreign_permanent_rooted") == 0) foreign_permanent(global->mainThreadState, PERMANENT_ROOTED);
        else if (strcmp(argv[1], "foreign_permanent_leased") == 0) foreign_permanent(global->mainThreadState, PERMANENT_LEASED);
        else if (strcmp(argv[1], "foreign_permanent_registry_full") == 0) foreign_permanent(global->mainThreadState, PERMANENT_REGISTRY_FULL);
        else if (strcmp(argv[1], "foreign_barrier_source") == 0) foreign_barrier(global->mainThreadState, BARRIER_FOREIGN_SOURCE);
        else if (strcmp(argv[1], "foreign_barrier_value") == 0) foreign_barrier(global->mainThreadState, BARRIER_FOREIGN_VALUE);
        else if (strcmp(argv[1], "foreign_barrier_marking") == 0) foreign_barrier(global->mainThreadState, BARRIER_FOREIGN_MARKING);
        else if (strcmp(argv[1], "foreign_release_unique") == 0) foreign_release_exclusive(global->mainThreadState, 0, 0);
        else if (strcmp(argv[1], "foreign_release_loaned") == 0) foreign_release_exclusive(global->mainThreadState, 0, 1);
        else if (strcmp(argv[1], "foreign_release_resource_unique") == 0) foreign_release_exclusive(global->mainThreadState, 1, 0);
        else if (strcmp(argv[1], "foreign_release_resource_loaned") == 0) foreign_release_exclusive(global->mainThreadState, 1, 1);
        else if (strcmp(argv[1], "foreign_notify_gc_box") == 0) foreign_notify_released(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_notify_shared") == 0) foreign_notify_released(global->mainThreadState, 0);
        else if (strcmp(argv[1], "foreign_root_handle_single") == 0) foreign_root_handle_release(global->mainThreadState, 0);
        else if (strcmp(argv[1], "foreign_root_handle_cloned") == 0) foreign_root_handle_release(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_destination_shared") == 0) foreign_destination(global->mainThreadState, ZR_OWNERSHIP_VALUE_KIND_SHARED);
        else if (strcmp(argv[1], "foreign_destination_weak") == 0) foreign_destination(global->mainThreadState, ZR_OWNERSHIP_VALUE_KIND_WEAK);
        else if (strcmp(argv[1], "foreign_destination_resource") == 0) foreign_destination(global->mainThreadState, ZR_OWNERSHIP_VALUE_KIND_UNIQUE);
        else if (strcmp(argv[1], "foreign_source_unique") == 0) foreign_source(global->mainThreadState, 0, 0);
        else if (strcmp(argv[1], "foreign_source_loaned") == 0) foreign_source(global->mainThreadState, 0, 1);
        else if (strcmp(argv[1], "foreign_source_resource_unique") == 0) foreign_source(global->mainThreadState, 1, 0);
        else if (strcmp(argv[1], "foreign_source_resource_loaned") == 0) foreign_source(global->mainThreadState, 1, 1);
        else if (strcmp(argv[1], "foreign_mark_init") == 0) foreign_mark_reset(global->mainThreadState, 0);
        else if (strcmp(argv[1], "foreign_mark_barrier_back") == 0) foreign_mark_reset(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_prototype_super") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_SUPER);
        else if (strcmp(argv[1], "foreign_prototype_meta_table") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_META_TABLE);
        else if (strcmp(argv[1], "foreign_prototype_field") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_FIELD);
        else if (strcmp(argv[1], "foreign_prototype_meta") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_META);
        else if (strcmp(argv[1], "foreign_prototype_managed_field") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_MANAGED_FIELD);
        else if (strcmp(argv[1], "foreign_prototype_member") == 0) foreign_prototype(global->mainThreadState, PROTOTYPE_MEMBER);
        else if (strcmp(argv[1], "foreign_module_info") == 0) foreign_module(global->mainThreadState, MODULE_INFO);
        else if (strcmp(argv[1], "foreign_module_pro_export") == 0) foreign_module(global->mainThreadState, MODULE_PRO_EXPORT);
        else if (strcmp(argv[1], "foreign_module_descriptor") == 0) foreign_module(global->mainThreadState, MODULE_DESCRIPTOR);
        else if (strcmp(argv[1], "foreign_pair_no_barrier") == 0)
            foreign_pair_write(global->mainThreadState, ZrCore_Object_SetExistingPairValueNoWriteBarrierUnchecked);
        else if (strcmp(argv[1], "foreign_pair_after_fast_miss") == 0)
            foreign_pair_write(global->mainThreadState, ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked);
        else if (strcmp(argv[1], "foreign_function_free") == 0) foreign_function(global->mainThreadState, FUNCTION_FREE);
        else if (strcmp(argv[1], "inline_child_function_free") == 0) inline_child_function_free(global->mainThreadState);
        else if (strcmp(argv[1], "foreign_function_layout_cache") == 0) foreign_function(global->mainThreadState, FUNCTION_LAYOUT_CACHE);
        else if (strcmp(argv[1], "foreign_function_binding") == 0) foreign_function(global->mainThreadState, FUNCTION_BINDING);
        else if (strcmp(argv[1], "foreign_function_link") == 0) foreign_function(global->mainThreadState, FUNCTION_LINK);
        else if (strcmp(argv[1], "foreign_transfer_source_handle") == 0) foreign_transfer(global->mainThreadState, 0, 0);
        else if (strcmp(argv[1], "foreign_transfer_source_resource") == 0) foreign_transfer(global->mainThreadState, 1, 0);
        else if (strcmp(argv[1], "foreign_transfer_target_handle") == 0) foreign_transfer(global->mainThreadState, 0, 1);
        else if (strcmp(argv[1], "foreign_transfer_target_resource") == 0) foreign_transfer(global->mainThreadState, 1, 1);
        else if (strcmp(argv[1], "foreign_public_pin_fresh_host") == 0) foreign_public_pin(global->mainThreadState, 0, ZR_GARBAGE_COLLECT_PIN_KIND_HOST_HANDLE);
        else if (strcmp(argv[1], "foreign_public_pin_fresh_native") == 0) foreign_public_pin(global->mainThreadState, 0, ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
        else if (strcmp(argv[1], "foreign_public_pin_pinned_host") == 0) foreign_public_pin(global->mainThreadState, 1, ZR_GARBAGE_COLLECT_PIN_KIND_HOST_HANDLE);
        else if (strcmp(argv[1], "foreign_public_pin_pinned_native") == 0) foreign_public_pin(global->mainThreadState, 1, ZR_GARBAGE_COLLECT_PIN_KIND_NATIVE_HANDLE);
        else if (strcmp(argv[1], "foreign_pin_object_unpinned") == 0) foreign_native_pin(global->mainThreadState, 0, 0);
        else if (strcmp(argv[1], "foreign_pin_object_pinned") == 0) foreign_native_pin(global->mainThreadState, 0, 1);
        else if (strcmp(argv[1], "foreign_pin_value_unpinned") == 0) foreign_native_pin(global->mainThreadState, 1, 0);
        else if (strcmp(argv[1], "foreign_pin_value_pinned") == 0) foreign_native_pin(global->mainThreadState, 1, 1);
        else if (strcmp(argv[1], "foreign_unpin_one") == 0) foreign_native_unpin(global->mainThreadState, 1, 0);
        else if (strcmp(argv[1], "foreign_unpin_two") == 0) foreign_native_unpin(global->mainThreadState, 2, 0);
        else if (strcmp(argv[1], "foreign_unpin_one_preexisting") == 0) foreign_native_unpin(global->mainThreadState, 1, 1);
        else if (strcmp(argv[1], "foreign_unpin_two_preexisting") == 0) foreign_native_unpin(global->mainThreadState, 2, 1);
        else if (strcmp(argv[1], "foreign_lease_unrooted") == 0) foreign_root_lease(global->mainThreadState, 0);
        else if (strcmp(argv[1], "foreign_lease_leased") == 0) foreign_root_lease(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_release_one") == 0) foreign_lease_release(global->mainThreadState, 1);
        else if (strcmp(argv[1], "foreign_release_two") == 0) foreign_lease_release(global->mainThreadState, 2);
        else if (strcmp(argv[1], "shared_ownership") == 0) shared_ownership(global->mainThreadState);
        else if (strcmp(argv[1], "foreign_first_shared") == 0) foreign_first_ownership(global->mainThreadState, ZR_OWNERSHIP_VALUE_KIND_SHARED);
        else if (strcmp(argv[1], "foreign_first_unique") == 0) foreign_first_ownership(global->mainThreadState, ZR_OWNERSHIP_VALUE_KIND_UNIQUE);
        else if (strcmp(argv[1], "unique_acquire_one_shared") == 0) unique_acquire_with_shared_owners(global->mainThreadState, 1);
        else if (strcmp(argv[1], "unique_acquire_two_shared") == 0) unique_acquire_with_shared_owners(global->mainThreadState, 2);
        else if (strcmp(argv[1], "unique_return_live_alias") == 0) unique_return_with_alias(global->mainThreadState, 0);
        else if (strcmp(argv[1], "unique_return_alias_destination") == 0) unique_return_with_alias(global->mainThreadState, 1);
        else if (strcmp(argv[1], "unique_return_detach_result") == 0) unique_return_detach_result(global->mainThreadState);
        else if (strcmp(argv[1], "distinct_root_threads") == 0) distinct_root_threads(global->mainThreadState);
        else if (strcmp(argv[1], "reserve_oom") == 0) reserve_oom(global->mainThreadState);
        else if (strcmp(argv[1], "region_reserve_oom") == 0) region_reserve_oom(global->mainThreadState);
        else ++failures;
        ZrCore_GlobalState_Free(global);
    }
    EXPECT(liveCount == 0 && !allocatorError);
#ifdef _WIN32
    DeleteCriticalSection(&allocationLock);
#else
    (void)pthread_mutex_destroy(&allocationLock);
#endif
    return failures == 0 ? 0 : 1;
}
