#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/execution_budget.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/compiler.h"

static SZrState *state;
void setUp(void) {
    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
}
void tearDown(void) { ZrTests_Runtime_State_Destroy(state); }

static TZrUInt64 collections(void) {
    SZrGarbageCollector *gc = state->global->garbageCollector;
    return gc->collectionCounts[0] + gc->collectionCounts[1] + gc->collectionCounts[2];
}
static TZrSize live_strings(void) {
    TZrSize count = 0u;
    for (SZrRawObject *object = state->global->garbageCollector->gcObjectList;
         object != ZR_NULL; object = object->next)
        if (object->type == ZR_RAW_OBJECT_TYPE_STRING) count++;
    return count;
}
static SZrFunction *compile(const char *source) {
    SZrFunction *function = ZrParser_Source_Compile(state, source, strlen(source),
            ZrCore_String_CreateFromNative(state, "interpreter_gc.zr"));
    TEST_ASSERT_NOT_NULL(function);
    return function;
}
static void expect_int(SZrFunction *function, TZrInt64 expected) {
    TZrInt64 value = 0;
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &value));
    TEST_ASSERT_EQUAL_INT64(expected, value);
}
static void test_allocation_debt_is_repaid_at_interpreter_boundaries(void) {
    SZrFunction *function = compile(
        "var i = 0; while (i < 20000) { var o = { value: i, slot: i }; i = i + 1; } return i;");
    TZrUInt64 before = collections();
    expect_int(function, 20000);
    TEST_ASSERT_TRUE(collections() > before);
    TEST_ASSERT_TRUE(state->global->allocationPeakBytes < 64u * 1024u * 1024u);
    ZrCore_Function_Free(state, function);
}
static void test_user_disable_defers_automatic_collection(void) {
    SZrFunction *function = compile(
        "var i = 0; while (i < 2000) { var o = { value: i }; i = i + 1; } return i;");
    state->global->garbageCollector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    state->global->garbageCollector->stopGcFlag = ZR_TRUE;
    TZrUInt64 before = collections();
    expect_int(function, 2000);
    TEST_ASSERT_EQUAL_UINT64(before, collections());
    state->global->garbageCollector->stopGcFlag = ZR_FALSE;
    expect_int(function, 2000);
    TEST_ASSERT_TRUE(collections() > before);
    ZrCore_Function_Free(state, function);
}
static void test_native_reentry_defers_automatic_collection(void) {
    SZrFunction *function = compile(
        "var i = 0; while (i < 2000) { var o = { value: i }; i = i + 1; } return i;");
    TZrUInt64 before = collections();
    /* ExecuteExpectInt64 adds one native call. Simulate an outer callback. */
    state->nestedNativeCalls = 1u;
    expect_int(function, 2000);
    state->nestedNativeCalls = 0u;
    TEST_ASSERT_EQUAL_UINT64(before, collections());
    expect_int(function, 2000);
    TEST_ASSERT_TRUE(collections() > before);
    ZrCore_Function_Free(state, function);
}
static void test_generational_work_repays_debt_without_new_allocations(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    collector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    collector->gcDebtSize = 1;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_GetDebtSpace(collector) <= 0);
    TZrUInt64 after = collections();
    ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_EQUAL_UINT64(after, collections());
    collector->gcDebtSize = 1;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_GetDebtSpace(collector) <= 0);
}
static void test_automatic_major_reclaims_dropped_old_strings(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    collector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TZrSize baseline = live_strings();
    TZrUInt64 before = collector->collectionCounts[ZR_GARBAGE_COLLECT_COLLECTION_KIND_MAJOR];
    for (unsigned i = 0u; i < 16000u; ++i) {
        char text[64];
        SZrGcNativeCallPin pin = {0};
        snprintf(text, sizeof(text), "dropped-old-string-%u", i);
        SZrString *string = ZrCore_String_CreateFromNative(state, text);
        /* Native pins promote targets to stable old storage even after unpin. */
        TEST_ASSERT_TRUE(ZrCore_Gc_NativeCallPinObject(state, &string->super, &pin));
        ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    }
    ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_TRUE(collector->concurrentMajorActive);
    for (unsigned step = 0u; step < 10000u && collector->concurrentMajorActive; ++step)
        ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_FALSE(collector->concurrentMajorActive);
    TEST_ASSERT_TRUE(collector->collectionCounts[ZR_GARBAGE_COLLECT_COLLECTION_KIND_MAJOR] > before);
    TEST_ASSERT_TRUE(live_strings() <= baseline + 1u);
    TEST_ASSERT_TRUE(collector->managedMemories < 1024u * 1024u);
}
static void test_dropped_interpreter_strings_are_collectable(void) {
    SZrFunction *function = compile(
        "var i = 0; while (i < 5000) { var s = \"a-\" + <string> i + \"-b\"; i = i + 1; } return i;");
    expect_int(function, 5000);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_TRUE(live_strings() < 1500u);
    TEST_ASSERT_TRUE(state->global->allocationPeakBytes < 64u * 1024u * 1024u);
    ZrCore_Function_Free(state, function);
}
static void test_intern_identity_survives_only_while_referenced(void) {
    SZrString *kept = ZrCore_String_CreateFromNative(state, "intern-identity-live");
    SZrGcRootLease lease = {0};
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &kept->super, &lease));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TZrSize baseline = live_strings();
    for (int i = 0; i < 12000; i++) {
        char text[64];
        snprintf(text, sizeof(text), "weak-api-cache-%d", i);
        TEST_ASSERT_NOT_NULL(ZrCore_String_CreateTryHitCache(state, text));
    }
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_EQUAL_PTR(kept, ZrCore_String_CreateFromNative(state, "intern-identity-live"));
    state->global->garbageCollector->gcSweepSliceBudget = 1u;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_PTR(kept, ZrCore_String_CreateFromNative(state, "intern-identity-live"));
    TEST_ASSERT_TRUE(live_strings() <= baseline + 1u);
    ZrCore_Gc_RootLeaseRelease(state->global, &lease);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_TRUE(live_strings() < baseline);
}
static void test_function_metadata_context_is_a_traced_and_forwarded_edge(void) {
    SZrFunction *function = ZrCore_Function_New(state);
    SZrFunction *context = ZrCore_Function_New(state);
    SZrGcRootLease lease = {0};
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(context);
    context->functionName = ZrCore_String_CreateFromNative(state, "metadata-context");
    function->prototypeContextFunction = context;
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &function->super, &lease));
    state->global->garbageCollector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    for (unsigned i = 0u; i < 2u; ++i) {
        ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
        ZrCore_GarbageCollector_GcStep(state);
    }
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_INT(ZR_RAW_OBJECT_TYPE_FUNCTION, function->prototypeContextFunction->super.type);
    TEST_ASSERT_EQUAL_PTR(ZrCore_String_CreateFromNative(state, "metadata-context"),
                         function->prototypeContextFunction->functionName);
    ZrCore_Gc_RootLeaseRelease(state->global, &lease);
}
static SZrObject *new_initialized_object(void) {
    SZrObject *object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);
    return object;
}
static TZrBool heap_contains(const SZrRawObject *wanted) {
    for (SZrRawObject *object = state->global->garbageCollector->gcObjectList;
         object != ZR_NULL; object = object->next)
        if (object == wanted) return ZR_TRUE;
    return ZR_FALSE;
}
static void run_incremental_cycle(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    unsigned steps = 0u;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    do {
        TEST_ASSERT_TRUE(++steps < 10000u);
        ZrCore_GarbageCollector_GcStep(state);
    } while (collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
}
static void test_moving_a_gray_function_preserves_its_metadata(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrGcRootLease ownerLease = {0}, sourceLease = {0};
    SZrFunction *source = ZrCore_Function_New(state);
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &source->super, &sourceLease));
    source->localVariableList = ZrCore_Memory_RawMallocWithType(state->global,
            sizeof(*source->localVariableList), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(source->localVariableList);
    memset(source->localVariableList, 0, sizeof(*source->localVariableList));
    source->localVariableLength = 1;
    SZrString *name = ZrCore_String_CreateFromNative(state, "moved-function-local");
    source->localVariableList[0].name = name;
    SZrFunction *owner = ZrCore_Function_New(state);
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &owner->super, &ownerLease));
    collector->gcMode = ZR_GARBAGE_COLLECT_MODE_INCREMENTAL;
    collector->gcPauseBudget = 1;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    unsigned steps = 0;
    do {
        TEST_ASSERT_TRUE(++steps < 10000u);
        ZrCore_GarbageCollector_GcStep(state);
    } while (!ZrCore_RawObject_IsMarkReferenced(&owner->super));
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsMarkWaitToScan(&source->super));
    /* Module imports can move a still-gray compiler function into an owner
     * that was already scanned. Its new address needs independent gray work. */
    owner->childFunctionList = ZrCore_Memory_RawMallocWithType(state->global,
            sizeof(*owner->childFunctionList), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(owner->childFunctionList);
    owner->childFunctionLength = 1;
    ZrCore_Function_CopyToInline(owner->childFunctionList, source);
    ZrCore_Function_RebindConstantFunctionValuesToChildren(owner);
    ZrCore_RawObject_Barrier(state, &owner->super, &owner->childFunctionList[0].super);
    ZrCore_Function_DetachOwnedBuffers(source);
    ZrCore_Gc_RootLeaseRelease(state->global, &sourceLease);
    do {
        TEST_ASSERT_TRUE(++steps < 10000u);
        ZrCore_GarbageCollector_GcStep(state);
    } while (collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)name));
    TEST_ASSERT_EQUAL_STRING("moved-function-local", ZrCore_String_GetNativeString(name));
    run_incremental_cycle();
    TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)name));
    ZrCore_Gc_RootLeaseRelease(state->global, &ownerLease);
}
static void publish_child_graph(SZrObject *owner, SZrTypeValue *key,
                                 SZrObject **child, SZrObject **grandchild) {
    SZrTypeValue value;
    *child = new_initialized_object();
    *grandchild = new_initialized_object();
    ZrCore_Value_InitAsRawObject(state, &value, &(*grandchild)->super);
    ZrCore_Object_SetValue(state, *child, key, &value);
    ZrCore_Value_InitAsRawObject(state, &value, &(*child)->super);
    ZrCore_Object_SetValue(state, owner, key, &value);
}
static void test_idle_barrier_preserves_a_new_transitive_graph(void) {
    SZrObject *owner = new_initialized_object(), *child, *grandchild;
    SZrTypeValue key;
    ZrCore_Value_InitAsInt(state, &key, 0);
    ZrCore_RawObject_MarkAsPermanent(state, &owner->super);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    publish_child_graph(owner, &key, &child, &grandchild);
    for (unsigned cycle = 0u; cycle < 2u; ++cycle) {
        run_incremental_cycle();
        TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)child));
        TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)grandchild));
    }
}
static void test_sweep_barrier_preserves_graph_allocated_behind_cursor(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrObject *owner = new_initialized_object(), *child, *grandchild;
    SZrGcRootLease ownerLease = {0}, headLease = {0};
    SZrTypeValue key;
    ZrCore_Value_InitAsInt(state, &key, 0);
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &owner->super, &ownerLease));
    SZrObject *head = new_initialized_object();
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &head->super, &headLease));
    collector->gcPauseBudget = 1u;
    collector->gcSweepSliceBudget = 1u;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    unsigned steps = 0u;
    while (collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS) {
        TEST_ASSERT_TRUE(++steps < 10000u);
        ZrCore_GarbageCollector_GcStep(state);
    }
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_TRUE(collector->gcObjectListSweeper != &collector->gcObjectList);
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsMarkReferenced(&owner->super));
    publish_child_graph(owner, &key, &child, &grandchild);
    TEST_ASSERT_EQUAL_INT(ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED,
                          child->super.garbageCollectMark.status);
    while (collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED) {
        TEST_ASSERT_TRUE(++steps < 10000u);
        ZrCore_GarbageCollector_GcStep(state);
    }
    for (unsigned cycle = 0u; cycle < 2u; ++cycle) {
        run_incremental_cycle();
        TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)child));
        TEST_ASSERT_TRUE(heap_contains((SZrRawObject *)grandchild));
    }
    ZrCore_Gc_RootLeaseRelease(state->global, &headLease);
    ZrCore_Gc_RootLeaseRelease(state->global, &ownerLease);
}
static void test_incremental_linked_graph_survives_interpreter_churn(void) {
    SZrFunction *function = compile(
        "var queue = { first: null, last: null, count: 0 }; var i = 0;"
        "while (i < 4096) { var node = { value: i, next: null };"
        " if (queue.last != null) { queue.last.next = node; } else { queue.first = node; }"
        " queue.last = node; queue.count = queue.count + 1; i = i + 1; }"
        "var sum = 0; while (queue.count > 0) { var head = queue.first;"
        " queue.first = head.next; sum = sum + <int> head.value; head.next = null;"
        " queue.count = queue.count - 1; } return sum;");
    TZrUInt64 before = collections();
    expect_int(function, 8386560);
    TEST_ASSERT_TRUE(collections() > before);
    ZrCore_Function_Free(state, function);
}
static void test_idle_incremental_collector_waits_for_heap_growth(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    TZrUInt64 live, before;
    run_incremental_cycle();
    live = ZrCore_ExecutionBudget_MemoryCurrent(state->global);
    TEST_ASSERT_TRUE(collector->incrementalTriggerBytes >= live + live / 100u * 99u);
    before = collections();
    collector->gcDebtSize = 1024 * 1024;
    ZrCore_GarbageCollector_CheckGc(state);
#if defined(ZR_DEBUG_GARBAGE_COLLECT_MEM_TEST)
    /* Forced-GC builds never wait, and finish the cycle they start. */
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsWaitingForGrowth(state->global));
    TEST_ASSERT_TRUE(collections() > before);
#else
    TZrPtr native;
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IsWaitingForGrowth(state->global));
    TEST_ASSERT_EQUAL_INT(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED, collector->gcRunningStatus);
    TEST_ASSERT_EQUAL_UINT64(before, collections());
    /* Native buffers count as growth even though they carry no object debt. */
    native = ZrCore_Memory_RawMalloc(state->global, (TZrSize)(live * 2u));
    TEST_ASSERT_NOT_NULL(native);
    ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_TRUE(collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    ZrCore_Memory_RawFree(state->global, native, (TZrSize)(live * 2u));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    /* A host request does not wait for growth. */
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IsWaitingForGrowth(state->global));
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_TRUE(collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
#endif
}
#if defined(ZR_DEBUG_GARBAGE_COLLECT_MEM_TEST)
/* Forced-GC builds mark the whole live list at every step. */
#define LIVE_OBJECTS "1000"
#define GARBAGE_OBJECTS "3000"
#else
#define LIVE_OBJECTS "20000"
#define GARBAGE_OBJECTS "60000"
#endif
static void test_incremental_cycles_follow_the_live_heap(void) {
    SZrFunction *function = compile(
        "var keep = { first: null }; var i = 0;"
        "while (i < " LIVE_OBJECTS ") { keep.first = { value: i, next: keep.first }; i = i + 1; }"
        "i = 0; while (i < " GARBAGE_OBJECTS ") { var o = { value: i, slot: i }; i = i + 1; } return i;");
    TZrUInt64 before = collections();
    expect_int(function, atoi(GARBAGE_OBJECTS));
    /* Three heaps of garbage: a fixed 128 KiB step would start dozens of cycles. */
    TEST_ASSERT_TRUE(collections() > before);
#if !defined(ZR_DEBUG_GARBAGE_COLLECT_MEM_TEST)
    TEST_ASSERT_TRUE(collections() - before < 20u);
#endif
    TEST_ASSERT_TRUE(state->global->allocationPeakBytes < 128u * 1024u * 1024u);
    ZrCore_Function_Free(state, function);
}
static SZrString *finalizerKey;
static unsigned finalizerCalls;
static TZrBool finalizerSawValue;
static void inspect_finalizer_graph(SZrState *vm, SZrRawObject *raw) {
    SZrTypeValue key;
    ZrCore_Value_InitAsRawObject(vm, &key, &finalizerKey->super);
    const SZrTypeValue *value = ZrCore_Object_GetValue(vm, (SZrObject *)raw, &key);
    finalizerSawValue = value != ZR_NULL && value->type == ZR_VALUE_TYPE_INT64 &&
                       value->value.nativeObject.nativeInt64 == 42;
    ++finalizerCalls;
}
static void start_incremental_cycle(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    collector->gcPauseBudget = 1u;
    collector->gcSweepSliceBudget = 1u;
    collector->gcWeakStringSliceBudget = 1u;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_GcStep(state);
}
static void step_until_status(EZrGarbageCollectRunningStatus status) {
    unsigned steps = 0u;
    while (state->global->garbageCollector->gcRunningStatus != status) {
        TEST_ASSERT_TRUE(++steps < 1000000u);
        ZrCore_GarbageCollector_GcStep(state);
    }
}
static SZrString *numbered_string(const char *prefix, unsigned index) {
    char text[64];
    snprintf(text, sizeof(text), "%s-%u", prefix, index);
    SZrString *string = ZrCore_String_CreateFromNative(state, text);
    TEST_ASSERT_NOT_NULL(string);
    return string;
}
static void test_lookup_revives_a_string_the_cleanup_has_not_reached(void) {
    enum { COUNT = 32 };
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrString *before[COUNT], *after[COUNT];
    unsigned revived = 0u;
    run_incremental_cycle();
    for (unsigned i = 0u; i < COUNT; ++i) before[i] = numbered_string("revived", i);
    start_incremental_cycle();
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS);
    TEST_ASSERT_TRUE(collector->weakStringPruneActive);
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_TRUE(collector->weakStringPruneActive);
    for (unsigned i = 0u; i < COUNT; ++i) {
        after[i] = numbered_string("revived", i);
        if (after[i] == before[i]) revived++;
    }
    TEST_ASSERT_TRUE(revived > 0u);
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    TEST_ASSERT_FALSE(collector->weakStringPruneActive);
    for (unsigned i = 0u; i < COUNT; ++i) {
        TEST_ASSERT_TRUE(heap_contains(&after[i]->super));
        TEST_ASSERT_EQUAL_PTR(after[i], numbered_string("revived", i));
    }
}
static void test_string_cleanup_restarts_when_the_table_grows(void) {
    enum { DEAD = 256 };
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrHashSet *set = &state->global->stringTable->stringHashSet;
    SZrString *dead[DEAD];
    TZrSize capacity;
    unsigned added = 0u;
    run_incremental_cycle();
    for (unsigned i = 0u; i < DEAD; ++i) dead[i] = numbered_string("dropped", i);
    start_incremental_cycle();
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS);
    /* Stop part way through the buckets, then make the table rehash. */
    while (collector->weakStringPruneBucket < set->capacity / 2u) ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_TRUE(collector->weakStringPruneActive);
    capacity = set->capacity;
    while (set->capacity == capacity) {
        TEST_ASSERT_TRUE(added < 1000000u);
        (void)numbered_string("added", added++);
    }
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    for (unsigned i = 0u; i < DEAD; ++i) TEST_ASSERT_FALSE(heap_contains(&dead[i]->super));
    for (TZrSize bucket = 0u; bucket < set->capacity; ++bucket)
        for (SZrHashKeyValuePair *pair = set->buckets[bucket]; pair != ZR_NULL; pair = pair->next)
            for (unsigned i = 0u; i < DEAD; ++i)
                TEST_ASSERT_TRUE(pair->key.value.object != &dead[i]->super);
    for (SZrString *string = state->global->stringTable->shortStringListHead; string != ZR_NULL;
         string = string->nextShortString)
        for (unsigned i = 0u; i < DEAD; ++i) TEST_ASSERT_TRUE(string != dead[i]);
    (void)numbered_string("added", 0u);
}
static TZrSize spare_pair_count(void) {
    const SZrStringTable *table = state->global->stringTable;
    TZrSize count = 0u;
    for (const SZrHashKeyValuePair *pair = table->sparePairs; pair != ZR_NULL; pair = pair->next) count++;
    TEST_ASSERT_EQUAL_UINT64(table->sparePairCount, count);
    return count;
}
static void test_new_strings_reuse_the_table_entries_of_dead_ones(void) {
    enum { COUNT = 64 };
    SZrStringTable *table = state->global->stringTable;
    SZrHashKeyValuePair *spare;
    SZrString *string;
    TZrSize count, elements;
    run_incremental_cycle();
    for (unsigned i = 0u; i < COUNT; ++i) (void)numbered_string("replaced", i);
    start_incremental_cycle();
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    count = spare_pair_count();
    TEST_ASSERT_TRUE(count >= COUNT);

    spare = table->sparePairs;
    elements = table->stringHashSet.elementCount;
    string = numbered_string("replacement", 0u);
    TEST_ASSERT_EQUAL_PTR(&string->super, spare->key.value.object);
    TEST_ASSERT_EQUAL_UINT64(count - 1u, spare_pair_count());
    TEST_ASSERT_EQUAL_UINT64(elements + 1u, table->stringHashSet.elementCount);
    /* A string that is already there takes no entry. */
    TEST_ASSERT_EQUAL_PTR(string, numbered_string("replacement", 0u));
    TEST_ASSERT_EQUAL_UINT64(count - 1u, spare_pair_count());

    /* A full collection gives the rest back. */
    ZrCore_GarbageCollector_GcFull(state, ZR_FALSE);
    TEST_ASSERT_EQUAL_UINT64(0u, spare_pair_count());
    (void)numbered_string("replacement", 1u);
}
static void count_finalizer(SZrState *vm, SZrRawObject *raw) {
    (void)vm;
    (void)raw;
    ++finalizerCalls;
}
static void test_finalizers_found_while_marking_run_before_the_sweep(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrGcRootLease liveLease = {0};
    SZrObject *live = new_initialized_object();
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &live->super, &liveLease));
    live->super.scanMarkGcFunction = count_finalizer;
    /* More than one growth of the candidate array. */
    for (unsigned i = 0u; i < 200u; ++i) new_initialized_object()->super.scanMarkGcFunction = count_finalizer;
    finalizerCalls = 0u;
    start_incremental_cycle();
    TEST_ASSERT_EQUAL_INT(ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION, collector->gcRunningStatus);
    new_initialized_object()->super.scanMarkGcFunction = count_finalizer;
    TEST_ASSERT_EQUAL_UINT(0u, finalizerCalls);
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS);
    TEST_ASSERT_EQUAL_UINT(201u, finalizerCalls);
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    TEST_ASSERT_EQUAL_UINT(201u, finalizerCalls);
    TEST_ASSERT_TRUE(heap_contains(&live->super));
    ZrCore_Gc_RootLeaseRelease(state->global, &liveLease);
    run_incremental_cycle();
    TEST_ASSERT_EQUAL_UINT(202u, finalizerCalls);
}
static void test_full_collection_replaces_an_unfinished_string_cleanup(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrGcRootLease lease = {0};
    SZrString *kept;
    run_incremental_cycle();
    kept = numbered_string("kept", 0u);
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, &kept->super, &lease));
    start_incremental_cycle();
    step_until_status(ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS);
    TEST_ASSERT_TRUE(collector->weakStringPruneActive);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_INT(ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED, collector->gcRunningStatus);
    TEST_ASSERT_FALSE(collector->weakStringPruneActive);
    TEST_ASSERT_EQUAL_PTR(kept, numbered_string("kept", 0u));
    ZrCore_Gc_RootLeaseRelease(state->global, &lease);
}
static void test_finalizers_run_with_their_object_graph_intact(void) {
    for (unsigned minor = 0u; minor < 2u; ++minor) {
        SZrObject *owner = ZrCore_Object_New(state, ZR_NULL);
        SZrTypeValue key, value;
        TEST_ASSERT_NOT_NULL(owner);
        ZrCore_Object_Init(state, owner);
        finalizerKey = ZrCore_String_CreateFromNative(state, "finalizer-graph-key");
        ZrCore_Value_InitAsRawObject(state, &key, &finalizerKey->super);
        ZrCore_Value_InitAsInt(state, &value, 42);
        ZrCore_Object_SetValue(state, owner, &key, &value);
        owner->super.scanMarkGcFunction = inspect_finalizer_graph;
        finalizerCalls = 0u;
        finalizerSawValue = ZR_FALSE;
        if (minor) {
            state->global->garbageCollector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
            ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
            ZrCore_GarbageCollector_GcStep(state);
        } else {
            ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        }
        TEST_ASSERT_EQUAL_UINT(1u, finalizerCalls);
        TEST_ASSERT_TRUE(finalizerSawValue);
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        TEST_ASSERT_EQUAL_UINT(1u, finalizerCalls);
    }
}
static void test_automatic_minor_waits_for_nursery_occupancy(void) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    collector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TZrUInt64 before = collector->collectionCounts[ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR];
    collector->gcDebtSize = 1;
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_EQUAL_UINT64(before, collector->collectionCounts[ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR]);
    TEST_ASSERT_TRUE(collector->nextStepDebtBytes > 128u * 1024u);
    TEST_ASSERT_EQUAL(ZR_GARBAGE_COLLECT_COLLECTION_PHASE_IDLE, collector->collectionPhase);
    /* Explicit host requests bypass occupancy and remain accurately counted. */
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_CheckGc(state);
    TEST_ASSERT_EQUAL_UINT64(before + 1u, collector->collectionCounts[ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR]);
    TEST_ASSERT_NOT_NULL(collector->minorOldBoundary);
}
static void test_gc_coverage_summary_tracks_sparse_and_cross_slot_layouts(void) {
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layouts[2] = {{0}};
    SZrTypeValueOnStack stack[6] = {0};
    function.stackSize = 6u;
    function.frameByteSize = sizeof(stack);
    function.frameSlotLayouts = layouts;
    function.frameSlotLayoutLength = 2u;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    layouts[0].byteOffset = sizeof(stack[0]) + 8u;
    layouts[0].byteSize = sizeof(SZrTypeValue);
    layouts[1].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[1].byteOffset = 3u * sizeof(stack[0]) + 32u;
    layouts[1].byteSize = sizeof(stack[0]) + 16u;
    ZrCore_Function_FinalizeDirectFrameValueSlots(&function);
    TEST_ASSERT_TRUE(function.frameGcSummaryValid);
    TEST_ASSERT_NOT_NULL(function.frameGcSlotBitmap);
    for (unsigned i = 0u; i < 6u; ++i)
        TEST_ASSERT_EQUAL(i == 1u || i == 3u || i == 4u,
                ZrCore_Function_FrameStackSlotIntersectsFrameGcValue(&function, stack, stack + i));
    layouts[1].byteOffset = 4u * sizeof(stack[0]);
    ZrCore_Function_FinalizeDirectFrameValueSlots(&function);
    TEST_ASSERT_FALSE(ZrCore_Function_FrameStackSlotIntersectsFrameGcValue(&function, stack, stack + 3u));
    TEST_ASSERT_TRUE(ZrCore_Function_FrameStackSlotIntersectsFrameGcValue(&function, stack, stack + 5u));
    free(function.frameGcSlotBitmap);
}
static void test_deep_frame_scan_has_linear_coverage_work(void) {
    SZrFunction *function = compile(
        "fn rec(n: int): int { if (n == 0) { var i = 0;"
        "while (i < 600) { var o = { value: i }; i = i + 1; } return i; }"
        "return rec(n - 1) + 0; } return rec(80);");
#ifdef ZR_DEBUG
    TZrUInt64 scans = state->gcThreadScanCount;
    TZrUInt64 slots = state->gcThreadScanSlots;
    TZrUInt64 checks = state->gcThreadScanCoverageChecks;
#endif
    expect_int(function, 600);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
#ifdef ZR_DEBUG
    TEST_ASSERT_TRUE(state->gcThreadScanCount > scans);
    TEST_ASSERT_TRUE(state->gcThreadScanCoverageChecks > checks);
    TEST_ASSERT_TRUE(state->gcThreadScanCoverageChecks - checks <= state->gcThreadScanSlots - slots);
#endif
    ZrCore_Function_Free(state, function);
}

static void check_other_mutator_frame_roots(TZrBool generatedNative) {
    SZrFunction *function = ZrCore_Function_New(state);
    SZrFunctionFrameSlotLayout layout = {0};
    SZrState *worker;
    SZrCallInfo *frame;
    TZrStackValuePointer base;
    SZrTypeValue *root;
    SZrObject *object;

    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrCore_Function_AcquireHostRoot(state, function));
    worker = ZrCore_State_New(state->global);
    TEST_ASSERT_NOT_NULL(worker);
    TEST_ASSERT_TRUE(ZrCore_State_MutatorLaunch(worker));
    frame = ZrCore_CallInfo_Extend(worker);
    TEST_ASSERT_NOT_NULL(frame);
    base = worker->stackTop.valuePointer + 1;
    layout.stackSlot = 0u;
    layout.byteOffset = (TZrUInt32)(2u * sizeof(SZrTypeValueOnStack) + 16u);
    layout.byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    layout.byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    layout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    function->stackSize = 1u;
    function->frameSlotLayouts = &layout;
    function->frameSlotLayoutLength = 1u;
    function->frameByteSize = layout.byteOffset + layout.byteSize;
    function->frameByteAlign = layout.byteAlign;
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    for (TZrSize i = 0u; i < 5u; ++i) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(base + i));
    }
    frame->functionBase.valuePointer = base;
    frame->functionTop.valuePointer = base + 5;
    frame->metadataFunction = function;
    frame->callStatus = generatedNative
            ? ZR_CALL_STATUS_NATIVE_CALL | ZR_CALL_STATUS_GENERATED_FRAME_LAYOUT
            : ZR_CALL_STATUS_NONE;
    frame->previous = worker->callInfoList;
    frame->previous->next = frame;
    worker->callInfoList = frame;
    worker->stackTop.valuePointer = frame->functionTop.valuePointer;
    object = new_initialized_object();
    root = (SZrTypeValue *)((TZrByte *)(base + 1) + layout.byteOffset);
    ZrCore_Value_InitAsRawObject(worker, root, &object->super);
    ZrCore_State_MutatorExit(worker);

    /* The partial-slot span is the object's sole root. Both marking and
     * forwarding must use the scanned mutator's active physical layout. */
    state->global->garbageCollector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    ZrCore_GarbageCollector_ScheduleCollection(state->global, ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR);
    ZrCore_GarbageCollector_GcStep(state);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, root->type);
    TEST_ASSERT_TRUE(heap_contains(root->value.object));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, root->type);
    TEST_ASSERT_TRUE(heap_contains(root->value.object));

    ZrCore_State_Free(state->global, worker);
    function->frameSlotLayouts = ZR_NULL;
    function->frameSlotLayoutLength = 0u;
    function->frameByteSize = 0u;
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    ZrCore_Function_ReleaseHostRoot(state, function);
    ZrCore_Function_Free(state, function);
}
static void test_other_mutator_frame_uses_its_own_stack_bounds(void) {
    check_other_mutator_frame_roots(ZR_FALSE);
}
static void test_generated_native_layout_traces_and_forwards_partial_slots(void) {
    check_other_mutator_frame_roots(ZR_TRUE);
}
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_generated_native_layout_traces_and_forwards_partial_slots);
    RUN_TEST(test_other_mutator_frame_uses_its_own_stack_bounds);
    RUN_TEST(test_automatic_minor_waits_for_nursery_occupancy);
    RUN_TEST(test_gc_coverage_summary_tracks_sparse_and_cross_slot_layouts);
    RUN_TEST(test_deep_frame_scan_has_linear_coverage_work);
    RUN_TEST(test_idle_barrier_preserves_a_new_transitive_graph);
    RUN_TEST(test_sweep_barrier_preserves_graph_allocated_behind_cursor);
    RUN_TEST(test_incremental_linked_graph_survives_interpreter_churn);
    RUN_TEST(test_idle_incremental_collector_waits_for_heap_growth);
    RUN_TEST(test_incremental_cycles_follow_the_live_heap);
    RUN_TEST(test_finalizers_run_with_their_object_graph_intact);
    RUN_TEST(test_lookup_revives_a_string_the_cleanup_has_not_reached);
    RUN_TEST(test_string_cleanup_restarts_when_the_table_grows);
    RUN_TEST(test_new_strings_reuse_the_table_entries_of_dead_ones);
    RUN_TEST(test_finalizers_found_while_marking_run_before_the_sweep);
    RUN_TEST(test_full_collection_replaces_an_unfinished_string_cleanup);
    RUN_TEST(test_allocation_debt_is_repaid_at_interpreter_boundaries);
    RUN_TEST(test_user_disable_defers_automatic_collection);
    RUN_TEST(test_native_reentry_defers_automatic_collection);
    RUN_TEST(test_generational_work_repays_debt_without_new_allocations);
    RUN_TEST(test_automatic_major_reclaims_dropped_old_strings);
    RUN_TEST(test_dropped_interpreter_strings_are_collectable);
    RUN_TEST(test_intern_identity_survives_only_while_referenced);
    RUN_TEST(test_function_metadata_context_is_a_traced_and_forwarded_edge);
    RUN_TEST(test_moving_a_gray_function_preserves_its_metadata);
    return UNITY_END();
}
