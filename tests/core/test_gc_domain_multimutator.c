#if !defined(ZR_PLATFORM_WIN) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "unity.h"

#include "harness/runtime_support.h"
#include "zr_vm_common/zr_aot_abi.h"
#include "zr_vm_common/zr_thread_conf.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/gc_domain.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/object.h"

#include <stdlib.h>
#include <string.h>

#if defined(ZR_PLATFORM_WIN)
#include <windows.h>
typedef HANDLE ZrTestThread;
typedef volatile LONG ZrTestAtomic;
#else
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
typedef pthread_t ZrTestThread;
typedef _Atomic int ZrTestAtomic;
#endif

typedef struct ZrMutatorWorkerContext {
    /* state 借用 ownerState->global；线程退出并 detach 前 ownerState 不可销毁。 */
    SZrState state;
    ZrTestThread thread;
    TZrBool started;
    ZrTestAtomic ready;
    ZrTestAtomic failed;
    ZrTestAtomic stop;
    ZrTestAtomic progress;
    EZrGcNativeSafepointMode nativeMode;
    TZrBool nestedEnterOnPause;
    SZrRawObject *barrierOwner;
    SZrRawObject *barrierTarget;
    TZrUInt64 mutatorId;
} ZrMutatorWorkerContext;

/* Unity may unwind a test through any assertion. Keep every registered state
 * and thread handle alive until tearDown has released the pause and joined it. */
static SZrState *g_state;
static SZrState *g_otherState;
static ZrMutatorWorkerContext g_worker;
static ZrMutatorWorkerContext g_otherWorker;

typedef struct ZrMutatorUnwindContext {
    TZrBool enteredExecution;
    TZrBool enteredNative;
} ZrMutatorUnwindContext;

static void mutator_unwind_try_body(SZrState *state, TZrPtr arguments) {
    ZrMutatorUnwindContext *context = (ZrMutatorUnwindContext *)arguments;

    context->enteredExecution = ZrCore_GcDomain_MutatorEnter(state);
    if (!context->enteredExecution) {
        return;
    }
    context->enteredNative = ZrCore_GcDomain_NativeEnter(
            state, ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL);
    if (!context->enteredNative) {
        return;
    }
    ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_RUNTIME_ERROR);
}

static int test_atomic_load(ZrTestAtomic *value) {
#if defined(ZR_PLATFORM_WIN)
    return (int)InterlockedCompareExchange(value, 0, 0);
#else
    return atomic_load_explicit(value, memory_order_acquire);
#endif
}

static void test_atomic_store(ZrTestAtomic *value, int next) {
#if defined(ZR_PLATFORM_WIN)
    InterlockedExchange(value, (LONG)next);
#else
    atomic_store_explicit(value, next, memory_order_release);
#endif
}

static void test_atomic_increment(ZrTestAtomic *value) {
#if defined(ZR_PLATFORM_WIN)
    InterlockedIncrement(value);
#else
    atomic_fetch_add_explicit(value, 1, memory_order_relaxed);
#endif
}

static void test_sleep_ms(TZrUInt32 milliseconds) {
#if defined(ZR_PLATFORM_WIN)
    Sleep(milliseconds);
#else
    struct timespec duration;
    duration.tv_sec = (time_t)(milliseconds / 1000u);
    duration.tv_nsec = (long)(milliseconds % 1000u) * 1000000L;
    nanosleep(&duration, ZR_NULL);
#endif
}

static void test_wait_ready(ZrMutatorWorkerContext *context) {
    TZrUInt32 attempts = 0u;
    while (!test_atomic_load(&context->ready) && attempts < 2000u) {
        test_sleep_ms(1u);
        attempts++;
    }
    TEST_ASSERT_TRUE(test_atomic_load(&context->ready));
}

static void mutator_worker_run(ZrMutatorWorkerContext *context) {
    /* 工作线程先登记为 domain mutator，再按 native mode 报告是否可停顿；
     * stop 后必须 Leave，主线程才可 join、detach 并销毁 global。 */
    if (!ZrCore_GcDomain_MutatorEnter(&context->state)) {
        test_atomic_store(&context->failed, 1);
        test_atomic_store(&context->ready, 1);
        return;
    }
    context->mutatorId = ZrCore_GcDomain_GetMutatorId(&context->state);
    if (context->nativeMode != ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE) {
        if (!ZrCore_GcDomain_NativeEnter(&context->state, context->nativeMode)) {
            test_atomic_store(&context->failed, 1);
            ZrCore_GcDomain_MutatorLeave(&context->state);
            test_atomic_store(&context->ready, 1);
            return;
        }
    }
    test_atomic_store(&context->ready, 1);
    while (!test_atomic_load(&context->stop)) {
        if (context->barrierOwner != ZR_NULL && ZrCore_GcDomain_HasPauseRequest(&context->state)) {
            if (!ZrCore_GcDomain_NativeEnter(&context->state, context->nativeMode)) {
                test_atomic_store(&context->failed, 1);
                break;
            }
            ZrCore_GarbageCollector_Barrier(&context->state, context->barrierOwner, context->barrierTarget);
            ZrCore_GcDomain_NativeLeave(&context->state);
            break;
        }
        if (context->nestedEnterOnPause) {
            SZrGcDomainMutatorSnapshot snapshot;
            ZrCore_GcDomain_GetMutatorSnapshot(&context->state, &snapshot);
            if (snapshot.pauseRequested) {
                if (!ZrCore_GcDomain_MutatorEnter(&context->state)) {
                    test_atomic_store(&context->failed, 1);
                    break;
                }
                ZrCore_GcDomain_MutatorLeave(&context->state);
                test_atomic_increment(&context->progress);
            }
        } else {
            test_atomic_increment(&context->progress);
            ZrCore_GcDomain_MutatorPoll(&context->state);
        }
    }
    if (context->nativeMode != ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE) {
        ZrCore_GcDomain_NativeLeave(&context->state);
    }
    ZrCore_GcDomain_MutatorLeave(&context->state);
}

#if defined(ZR_PLATFORM_WIN)
static DWORD WINAPI mutator_worker_entry(LPVOID argument) {
    mutator_worker_run((ZrMutatorWorkerContext *)argument);
    return 0;
}

static void test_thread_start(ZrMutatorWorkerContext *context) {
    context->thread = CreateThread(ZR_NULL, 0u, mutator_worker_entry, context, 0u, ZR_NULL);
    TEST_ASSERT_NOT_NULL(context->thread);
    context->started = ZR_TRUE;
}

static void test_thread_join(ZrTestThread thread) {
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) abort();
    CloseHandle(thread);
}
#else
static void *mutator_worker_entry(void *argument) {
    mutator_worker_run((ZrMutatorWorkerContext *)argument);
    return ZR_NULL;
}

static void test_thread_start(ZrMutatorWorkerContext *context) {
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&context->thread, ZR_NULL, mutator_worker_entry, context));
    context->started = ZR_TRUE;
}

static void test_thread_join(ZrTestThread thread) {
    if (pthread_join(thread, ZR_NULL) != 0) abort();
}
#endif

static void worker_context_init(
        ZrMutatorWorkerContext *context,
        SZrState *ownerState,
        EZrGcNativeSafepointMode nativeMode) {
    memset(context, 0, sizeof(*context));
    ZrCore_RawObject_Construct(
            &context->state.super, ZR_RAW_OBJECT_TYPE_THREAD);
    context->state.global = ownerState->global;
    context->nativeMode = nativeMode;
    TEST_ASSERT_TRUE(ZrCore_GcDomain_MutatorAttach(
            ownerState, &context->state));
}

static void worker_context_cleanup(ZrMutatorWorkerContext *context) {
    if (context->started) {
        test_atomic_store(&context->stop, 1);
        ZrCore_GcDomain_WakeMutators(&context->state);
        test_thread_join(context->thread);
        context->started = ZR_FALSE;
    }
    ZrCore_GcDomain_MutatorDetach(&context->state);
}

static void worker_context_stop(ZrMutatorWorkerContext *context) {
    worker_context_cleanup(context);
    TEST_ASSERT_FALSE(test_atomic_load(&context->failed));
}

static TZrBool wait_for_progress(ZrMutatorWorkerContext *context, int previous) {
    for (unsigned attempt = 0; attempt < 2000u; ++attempt) {
        if (test_atomic_load(&context->progress) > previous) return ZR_TRUE;
        test_sleep_ms(1u);
    }
    return ZR_FALSE;
}

static TZrBool collector_contains_object(
        const SZrGarbageCollector *collector,
        const SZrRawObject *expected) {
    const SZrRawObject *object = collector != ZR_NULL
                                        ? collector->gcObjectList
                                        : ZR_NULL;
    while (object != ZR_NULL) {
        if (object == expected) {
            return ZR_TRUE;
        }
        object = object->next;
    }
    return ZR_FALSE;
}

static SZrObject *create_plain_object(void) {
    SZrObject *object = ZrCore_Object_New(g_state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(g_state, object);
    return object;
}

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
}

void tearDown(void) {
    ZrCore_GcDomain_StopTheWorldEnd(g_state);
    worker_context_cleanup(&g_worker);
    worker_context_cleanup(&g_otherWorker);
    if (g_otherState != ZR_NULL) {
        ZrTests_Runtime_State_Destroy(g_otherState);
        g_otherState = ZR_NULL;
    }
    if (g_state != ZR_NULL) {
        ZrTests_Runtime_State_Destroy(g_state);
        g_state = ZR_NULL;
    }
}

static void test_domain_local_pause_parks_only_current_domain_mutators(void) {
    /* 两个独立 global 分别拥有一个 worker；暂停只应改变本 domain 的
     * safepoint 状态，另一 domain 的进度继续前进。 */
    g_otherState = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrGcDomainPauseDiagnostic diagnostic;
    SZrGcDomainMutatorSnapshot snapshot;
    int localProgress;
    int otherProgress;

    TEST_ASSERT_NOT_NULL(g_otherState);
    worker_context_init(&g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);
    worker_context_init(&g_otherWorker, g_otherState, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);
    test_thread_start(&g_worker);
    test_thread_start(&g_otherWorker);
    test_wait_ready(&g_worker);
    test_wait_ready(&g_otherWorker);

    memset(&diagnostic, 0, sizeof(diagnostic));
    TEST_ASSERT_TRUE(ZrCore_GcDomain_StopTheWorldBegin(g_state, 1000u, &diagnostic));
    TEST_ASSERT_FALSE(diagnostic.timedOut);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &snapshot);
    TEST_ASSERT_TRUE(snapshot.pauseRequested);
    TEST_ASSERT_EQUAL_UINT32(1u, snapshot.parkedMutatorCount);
    localProgress = test_atomic_load(&g_worker.progress);
    otherProgress = test_atomic_load(&g_otherWorker.progress);
    TEST_ASSERT_TRUE(wait_for_progress(&g_otherWorker, otherProgress));
    TEST_ASSERT_EQUAL_INT(localProgress, test_atomic_load(&g_worker.progress));
    ZrCore_GcDomain_StopTheWorldEnd(g_state);
    TEST_ASSERT_TRUE(wait_for_progress(&g_worker, localProgress));

    worker_context_stop(&g_worker);
    worker_context_stop(&g_otherWorker);
}

static void test_no_safepoint_native_reports_exact_blocking_mutator(void) {
    SZrGcDomainPauseDiagnostic diagnostic;

    worker_context_init(
            &g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL);
    test_thread_start(&g_worker);
    test_wait_ready(&g_worker);

    memset(&diagnostic, 0, sizeof(diagnostic));
    TEST_ASSERT_FALSE(ZrCore_GcDomain_StopTheWorldBegin(g_state, 20u, &diagnostic));
    TEST_ASSERT_TRUE(diagnostic.timedOut);
    TEST_ASSERT_EQUAL_UINT64(g_worker.mutatorId, diagnostic.blockingMutatorId);
    TEST_ASSERT_NULL(diagnostic.blockingNativeFrame);
    TEST_ASSERT_EQUAL_INT(
            ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL,
            diagnostic.blockingNativeMode);

    worker_context_stop(&g_worker);
}

/* The collector must wait for a critical callback. The callback must still
 * be able to record an old-to-young write before it leaves that scope. */
static void test_critical_worker_finishes_barrier_before_parking(void) {
    SZrRawObject *owner = &create_plain_object()->super;
    ZrCore_RawObject_MarkAsPermanent(g_state, owner);
    SZrRawObject *target = &create_plain_object()->super;
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_HasRememberedObject(g_state->global, owner));
    worker_context_init(&g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL);
    g_worker.barrierOwner = owner;
    g_worker.barrierTarget = target;
    test_thread_start(&g_worker);
    test_wait_ready(&g_worker);
    TEST_ASSERT_TRUE(ZrCore_GcDomain_StopTheWorldBegin(g_state, 2000u, ZR_NULL));
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_HasRememberedObject(g_state->global, owner));
    ZrCore_GcDomain_StopTheWorldEnd(g_state);
    worker_context_stop(&g_worker);
}

static void test_blocking_detached_native_does_not_block_domain_pause(void) {
    SZrGcDomainPauseDiagnostic diagnostic;
    SZrGcDomainMutatorSnapshot snapshot;

    worker_context_init(
            &g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_BLOCKING_DETACHED);
    test_thread_start(&g_worker);
    test_wait_ready(&g_worker);

    memset(&diagnostic, 0, sizeof(diagnostic));
    TEST_ASSERT_TRUE(ZrCore_GcDomain_StopTheWorldBegin(g_state, 100u, &diagnostic));
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &snapshot);
    TEST_ASSERT_EQUAL_UINT32(1u, snapshot.blockingDetachedMutatorCount);
    TEST_ASSERT_EQUAL_UINT32(0u, snapshot.parkedMutatorCount);
    ZrCore_GcDomain_StopTheWorldEnd(g_state);

    worker_context_stop(&g_worker);
}

static void test_mutator_registry_tracks_attach_detach_and_pause_epoch(void) {
    SZrGcDomainMutatorSnapshot before;
    SZrGcDomainMutatorSnapshot paused;
    SZrGcDomainMutatorSnapshot after;

    worker_context_init(&g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &before);
    TEST_ASSERT_EQUAL_UINT32(2u, before.registeredMutatorCount);
    test_thread_start(&g_worker);
    test_wait_ready(&g_worker);

    TEST_ASSERT_TRUE(ZrCore_GcDomain_StopTheWorldBegin(g_state, 1000u, ZR_NULL));
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &paused);
    TEST_ASSERT_TRUE(paused.safepointEpoch > before.safepointEpoch);
    TEST_ASSERT_EQUAL_UINT32(1u, paused.parkedMutatorCount);
    ZrCore_GcDomain_StopTheWorldEnd(g_state);

    worker_context_stop(&g_worker);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &after);
    TEST_ASSERT_EQUAL_UINT32(1u, after.registeredMutatorCount);
    TEST_ASSERT_FALSE(after.pauseRequested);
}

static void test_registered_mutator_publishes_vm_and_aot_roots(void) {
    /* 手工构造的次 mutator 同时持有异常槽和 AOT frame 槽，覆盖
     * domain collector 扫描登记线程时的两类 root 发布入口。 */
    SZrGarbageCollector *collector = g_state->global->garbageCollector;
    SZrObject *vmObject = create_plain_object();
    SZrObject *aotObject = create_plain_object();
    SZrRawObject *oldVmObject = ZR_CAST_RAW_OBJECT_AS_SUPER(vmObject);
    SZrRawObject *oldAotObject = ZR_CAST_RAW_OBJECT_AS_SUPER(aotObject);
    TZrUInt64 vmHash = oldVmObject->hash;
    TZrUInt64 aotHash = oldAotObject->hash;
    /* A real VM stack reserves extra slots beyond its logical tail. */
    SZrTypeValueOnStack stack[1 + ZR_THREAD_STACK_SIZE_EXTRA] = {0};
    SZrTypeValueOnStack *aotSlot = stack;
    SZrAotGcRootSlot rootSlot;
    SZrAotGcRootMap rootMap;
    SZrAotGcRootFrame rootFrame;

    worker_context_init(
            &g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);
    ZrCore_Value_InitAsRawObject(
            g_state, &g_worker.state.currentException, oldVmObject);
    g_worker.state.hasCurrentException = ZR_TRUE;
    ZrCore_Value_InitAsRawObject(g_state, &aotSlot->value, oldAotObject);
    aotSlot->toBeClosedValueOffset = 0u;
    g_worker.state.stackBase.valuePointer = aotSlot;
    g_worker.state.stackTop.valuePointer = aotSlot;
    g_worker.state.stackTail.valuePointer = aotSlot + 1;
    memset(&rootSlot, 0, sizeof(rootSlot));
    rootSlot.locationKind =
            (TZrUInt8)ZR_AOT_GC_ROOT_LOCATION_FRAME_BYTE_OFFSET;
    rootMap.rootCount = 1u;
    rootMap.roots = &rootSlot;
    TEST_ASSERT_TRUE(ZrCore_Gc_AotRootFramePush(
            &g_worker.state, &rootFrame, aotSlot, &rootMap));

    collector->gcMode = ZR_GARBAGE_COLLECT_MODE_GENERATIONAL;
    collector->gcDebtSize = 4096;
    ZrCore_GarbageCollector_GcStep(g_state);

    TEST_ASSERT_TRUE(g_worker.state.currentException.isGarbageCollectable);
    TEST_ASSERT_TRUE(aotSlot->value.isGarbageCollectable);
    TEST_ASSERT_TRUE(collector_contains_object(
            collector, g_worker.state.currentException.value.object));
    TEST_ASSERT_TRUE(collector_contains_object(
            collector, aotSlot->value.value.object));
    /* The source storage may have been freed by evacuation. Ordinary objects
     * retain their identity hash in the copied header. */
    TEST_ASSERT_EQUAL_UINT64(vmHash, g_worker.state.currentException.value.object->hash);
    TEST_ASSERT_EQUAL_UINT64(aotHash, aotSlot->value.value.object->hash);

    TEST_ASSERT_TRUE(ZrCore_Gc_AotRootFramePop(
            &g_worker.state, &rootFrame));
    ZrCore_Value_ResetAsNull(&g_worker.state.currentException);
    g_worker.state.hasCurrentException = ZR_FALSE;
    g_worker.state.stackBase.valuePointer = ZR_NULL;
    g_worker.state.stackTop.valuePointer = ZR_NULL;
    g_worker.state.stackTail.valuePointer = ZR_NULL;
    ZrCore_GcDomain_MutatorDetach(&g_worker.state);
}

static void test_same_domain_mutator_uses_shared_write_barrier_domain(void) {
    g_otherState = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *owner = create_plain_object();
    SZrObject *localTarget = create_plain_object();
    SZrObject *foreignTarget;
    SZrTypeValue localValue;
    SZrTypeValue foreignValue;

    TEST_ASSERT_NOT_NULL(g_otherState);
    foreignTarget = ZrCore_Object_New(g_otherState, ZR_NULL);
    TEST_ASSERT_NOT_NULL(foreignTarget);
    ZrCore_Object_Init(g_otherState, foreignTarget);
    worker_context_init(
            &g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);

    /* Test a black-to-white edge during marking. An idle collector must not
     * enqueue gray work that the next cycle will discard. */
    g_state->global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION;
    ZR_GC_SET_REFERENCED(ZR_CAST_RAW_OBJECT_AS_SUPER(owner));
    ZrCore_Value_InitAsRawObject(
            g_state, &localValue, ZR_CAST_RAW_OBJECT_AS_SUPER(localTarget));
    TEST_ASSERT_TRUE(ZrCore_GcDomain_ValidateValueWrite(
            &g_worker.state,
            ZR_CAST_RAW_OBJECT_AS_SUPER(owner),
            &localValue));
    ZrCore_Value_Barrier(
            &g_worker.state, ZR_CAST_RAW_OBJECT_AS_SUPER(owner), &localValue);
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsMarkWaitToScan(
            ZR_CAST_RAW_OBJECT_AS_SUPER(localTarget)));

    ZrCore_Value_InitAsRawObject(
            g_otherState,
            &foreignValue,
            ZR_CAST_RAW_OBJECT_AS_SUPER(foreignTarget));
    TEST_ASSERT_FALSE(ZrCore_GcDomain_ValidateValueWrite(
            &g_worker.state,
            ZR_CAST_RAW_OBJECT_AS_SUPER(owner),
            &foreignValue));
    ZrCore_Value_Barrier(
            &g_worker.state, ZR_CAST_RAW_OBJECT_AS_SUPER(owner), &foreignValue);
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsMarkInited(
            ZR_CAST_RAW_OBJECT_AS_SUPER(foreignTarget)));

    ZrCore_GcDomain_MutatorDetach(&g_worker.state);
}

static void test_native_scope_temporarily_enters_inactive_main_mutator(void) {
    SZrGcDomainMutatorSnapshot before;
    SZrGcDomainMutatorSnapshot entered;
    SZrGcDomainMutatorSnapshot after;

    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &before);
    TEST_ASSERT_EQUAL_UINT32(0u, before.runningMutatorCount);
    TEST_ASSERT_TRUE(ZrCore_GcDomain_NativeEnter(
            g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE));
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &entered);
    TEST_ASSERT_EQUAL_UINT32(1u, entered.runningMutatorCount);
    ZrCore_GcDomain_NativeLeave(g_state);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &after);
    TEST_ASSERT_EQUAL_UINT32(0u, after.runningMutatorCount);
}

static void test_nested_vm_mutator_scope_leaves_only_at_outer_boundary(void) {
    SZrGcDomainMutatorSnapshot nested;
    SZrGcDomainMutatorSnapshot innerLeft;
    SZrGcDomainMutatorSnapshot outerLeft;

    TEST_ASSERT_TRUE(ZrCore_GcDomain_MutatorEnter(g_state));
    TEST_ASSERT_TRUE(ZrCore_GcDomain_MutatorEnter(g_state));
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &nested);
    TEST_ASSERT_EQUAL_UINT32(1u, nested.runningMutatorCount);
    ZrCore_GcDomain_MutatorLeave(g_state);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &innerLeft);
    TEST_ASSERT_EQUAL_UINT32(1u, innerLeft.runningMutatorCount);
    ZrCore_GcDomain_MutatorLeave(g_state);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &outerLeft);
    TEST_ASSERT_EQUAL_UINT32(0u, outerLeft.runningMutatorCount);
}

static void test_nested_vm_enter_parks_at_active_pause_boundary(void) {
    SZrGcDomainMutatorSnapshot paused;
    TZrBool pauseSucceeded;

    worker_context_init(
            &g_worker, g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_GC_AWARE);
    g_worker.nestedEnterOnPause = ZR_TRUE;
    memset(&paused, 0, sizeof(paused));
    test_thread_start(&g_worker);
    test_wait_ready(&g_worker);

    pauseSucceeded = ZrCore_GcDomain_StopTheWorldBegin(g_state, 200u, ZR_NULL);
    if (pauseSucceeded) {
        ZrCore_GcDomain_GetMutatorSnapshot(g_state, &paused);
        ZrCore_GcDomain_StopTheWorldEnd(g_state);
    }
    TZrBool resumed = pauseSucceeded && wait_for_progress(&g_worker, 0);

    worker_context_stop(&g_worker);
    TEST_ASSERT_TRUE(pauseSucceeded);
    TEST_ASSERT_TRUE(resumed);
    TEST_ASSERT_EQUAL_UINT32(1u, paused.parkedMutatorCount);
}

static void test_native_critical_scope_cannot_collect_its_own_domain(void) {
    SZrGcDomainPauseDiagnostic diagnostic;

    TEST_ASSERT_TRUE(ZrCore_GcDomain_NativeEnter(
            g_state, ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL));
    memset(&diagnostic, 0, sizeof(diagnostic));
    TZrBool paused = ZrCore_GcDomain_StopTheWorldBegin(g_state, 20u, &diagnostic);
    if (paused) ZrCore_GcDomain_StopTheWorldEnd(g_state);
    ZrCore_GcDomain_NativeLeave(g_state);
    TEST_ASSERT_FALSE(paused);
    TEST_ASSERT_TRUE(diagnostic.timedOut);
    TEST_ASSERT_EQUAL_UINT64(
            ZrCore_GcDomain_GetMutatorId(g_state), diagnostic.blockingMutatorId);
    TEST_ASSERT_EQUAL_INT(
            ZR_GC_NATIVE_SAFEPOINT_MODE_NO_SAFEPOINT_CRITICAL,
            diagnostic.blockingNativeMode);
}

static void test_native_unwind_resets_abandoned_vm_and_native_scopes(void) {
    /* TryRun 的异常跨过匹配的 Leave，运行时 unwind 必须清除两层
     * mutator/native 状态，否则后续 safepoint 会把主线程当作阻塞者。 */
    ZrMutatorUnwindContext context;
    SZrGcDomainMutatorSnapshot afterUnwind;
    EZrThreadStatus status;

    memset(&context, 0, sizeof(context));
    status = ZrCore_Exception_TryRun(
            g_state, mutator_unwind_try_body, &context);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &afterUnwind);

    TEST_ASSERT_TRUE(context.enteredExecution);
    TEST_ASSERT_TRUE(context.enteredNative);
    TEST_ASSERT_EQUAL_INT(ZR_THREAD_STATUS_RUNTIME_ERROR, status);
    TEST_ASSERT_EQUAL_UINT32(0u, afterUnwind.runningMutatorCount);
    TEST_ASSERT_EQUAL_UINT32(0u, afterUnwind.noSafepointCriticalMutatorCount);
    TEST_ASSERT_TRUE(ZrCore_GcDomain_MutatorEnter(g_state));
    ZrCore_GcDomain_MutatorLeave(g_state);
}

static void test_local_worker_error_preserves_outer_execution_scope(void) {
    ZrMutatorUnwindContext context = {0};
    SZrGcDomainMutatorSnapshot caught, left;
    TEST_ASSERT_TRUE(ZrCore_GcDomain_MutatorEnter(g_state));
    EZrThreadStatus status = ZrCore_Exception_TryRun(g_state, mutator_unwind_try_body, &context);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &caught);
    ZrCore_GcDomain_MutatorLeave(g_state);
    ZrCore_GcDomain_GetMutatorSnapshot(g_state, &left);
    TEST_ASSERT_EQUAL_INT(ZR_THREAD_STATUS_RUNTIME_ERROR, status);
    TEST_ASSERT_TRUE(context.enteredExecution);
    TEST_ASSERT_TRUE(context.enteredNative);
    TEST_ASSERT_EQUAL_UINT32(1u, caught.runningMutatorCount);
    TEST_ASSERT_EQUAL_UINT32(0u, caught.noSafepointCriticalMutatorCount);
    TEST_ASSERT_EQUAL_UINT32(0u, left.runningMutatorCount);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_domain_local_pause_parks_only_current_domain_mutators);
    RUN_TEST(test_no_safepoint_native_reports_exact_blocking_mutator);
    RUN_TEST(test_critical_worker_finishes_barrier_before_parking);
    RUN_TEST(test_blocking_detached_native_does_not_block_domain_pause);
    RUN_TEST(test_mutator_registry_tracks_attach_detach_and_pause_epoch);
    RUN_TEST(test_registered_mutator_publishes_vm_and_aot_roots);
    RUN_TEST(test_same_domain_mutator_uses_shared_write_barrier_domain);
    RUN_TEST(test_native_scope_temporarily_enters_inactive_main_mutator);
    RUN_TEST(test_nested_vm_mutator_scope_leaves_only_at_outer_boundary);
    RUN_TEST(test_nested_vm_enter_parks_at_active_pause_boundary);
    RUN_TEST(test_native_critical_scope_cannot_collect_its_own_domain);
    RUN_TEST(test_native_unwind_resets_abandoned_vm_and_native_scopes);
    RUN_TEST(test_local_worker_error_preserves_outer_execution_scope);
    return UNITY_END();
}
