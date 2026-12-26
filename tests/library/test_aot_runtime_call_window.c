#include <string.h>

#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/call_binding.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/aot_runtime.h"
#include "aot_runtime/aot_runtime_internal.h"

#define DENSE_SLOTS 4u
#define STORAGE_SLOTS 8u
#define CALLS 200u

static TZrUInt32 gCalls;
static TZrBool gCalleeAboveCaller;

void setUp(void) {
    gCalls = 0u;
    gCalleeAboveCaller = ZR_TRUE;
}

void tearDown(void) {}

/* Returns its integer argument plus one, and records whether its frame starts above the caller's. */
static TZrInt64 add_one(SZrState *state) {
    const SZrCallInfo *callInfo = state->callInfoList;
    const SZrCallInfo *caller = callInfo->previous;
    TZrStackValuePointer base = callInfo->functionBase.valuePointer;
    TZrInt64 argument = ZrCore_Stack_GetValue(base + 1)->value.nativeObject.nativeInt64;

    gCalls++;
    if (base < caller->functionBase.valuePointer + 1 + STORAGE_SLOTS) {
        gCalleeAboveCaller = ZR_FALSE;
    }
    ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(base), argument + 1);
    state->stackTop.valuePointer = base + 1;
    return 1;
}

/* Four dense slots followed by the physical storage of the same four slots. */
static void use_value_slots(SZrFunction *function, SZrFunctionFrameSlotLayout *layouts) {
    for (TZrUInt32 slot = 0u; slot < DENSE_SLOTS; slot++) {
        layouts[slot].stackSlot = slot;
        layouts[slot].byteOffset = (TZrUInt32)((DENSE_SLOTS + slot) * sizeof(SZrTypeValueOnStack));
        layouts[slot].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[slot].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        layouts[slot].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
        layouts[slot].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        layouts[slot].reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE;
    }
    function->stackSize = DENSE_SLOTS;
    function->frameSlotLayouts = layouts;
    function->frameSlotLayoutLength = DENSE_SLOTS;
    function->frameByteSize = (TZrUInt32)(STORAGE_SLOTS * sizeof(SZrTypeValueOnStack));
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
}

static void test_call_keeps_the_callers_frame_storage(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrClosureNative *closure;
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layouts[DENSE_SLOTS] = {{0}};
    ZrAotGeneratedFrame frame = {0};
    TZrStackValuePointer base;
    TZrMemoryOffset frameTop;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(state, 128u, ZR_TRUE));
    closure = ZrCore_ClosureNative_New(state, 0u);
    TEST_ASSERT_NOT_NULL(closure);
    closure->nativeFunction = add_one;
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));

    use_value_slots(&function, layouts);

    base = state->stackBase.valuePointer + 8u;
    state->baseCallInfo.functionBase.valuePointer = base - 1u;
    state->baseCallInfo.functionTop.valuePointer = base + STORAGE_SLOTS;
    state->baseCallInfo.callStatus = ZR_CALL_STATUS_NONE;
    state->baseCallInfo.metadataFunction = &function;
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = base + STORAGE_SLOTS;
    frameTop = ZrCore_Stack_SavePointerAsOffset(state, state->stackTop.valuePointer);
    for (TZrUInt32 slot = 0u; slot < STORAGE_SLOTS; slot++) {
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(base + slot), 100 + (TZrInt64)slot);
    }
    frame.function = &function;
    frame.callInfo = &state->baseCallInfo;
    frame.slotBase = base;
    frame.generatedFrameSlotCount = DENSE_SLOTS;

    for (TZrUInt32 call = 0u; call < CALLS; call++) {
        SZrTypeValue *callable = ZrCore_Stack_GetValue(frame.slotBase + 1u);

        ZrCore_Value_InitAsRawObject(state, callable, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
        callable->type = ZR_VALUE_TYPE_CLOSURE;
        callable->isNative = ZR_TRUE;
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(frame.slotBase + 2u), (TZrInt64)call);

        TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_Call(state, &frame, 3u, 1u, 1u));
        TEST_ASSERT_EQUAL_INT64((TZrInt64)call + 1,
                                ZrCore_Stack_GetValue(frame.slotBase + 3u)->value.nativeObject.nativeInt64);
        for (TZrUInt32 slot = DENSE_SLOTS; slot < STORAGE_SLOTS; slot++) {
            const SZrTypeValue *stored = ZrCore_Stack_GetValue(frame.slotBase + slot);
            TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(stored->type));
            TEST_ASSERT_EQUAL_INT64(100 + (TZrInt64)slot, stored->value.nativeObject.nativeInt64);
        }
        /* A frame that grew with each call would overflow the stack in a loop. */
        TEST_ASSERT_EQUAL_INT64(frameTop, ZrCore_Stack_SavePointerAsOffset(
                state, state->baseCallInfo.functionTop.valuePointer));
        TEST_ASSERT_EQUAL_PTR(state->baseCallInfo.functionTop.valuePointer, state->stackTop.valuePointer);
    }
    TEST_ASSERT_EQUAL_UINT32(CALLS, gCalls);
    TEST_ASSERT_TRUE(gCalleeAboveCaller);
    ZrTests_Runtime_State_Destroy(state);
}

/* A caller and a callee whose frames hold four value slots, with the callable in caller slot 1,
 * its argument in slot 2 and the result in slot 3. */
typedef struct PlainCall {
    SZrState *state;
    SZrFunction caller;
    SZrFunction callee;
    SZrFunctionFrameSlotLayout callerLayouts[DENSE_SLOTS];
    SZrFunctionFrameSlotLayout calleeLayouts[DENSE_SLOTS];
    SZrClosureNative *closure;
    ZrAotGeneratedFrame frame;
    TZrStackValuePointer base;
    SZrTypeValueOnStack before[64];
    TZrStackValuePointer topBefore;
} PlainCall;

static PlainCall gPlain;

static PlainCall *plain_call_begin(void) {
    PlainCall *call = &gPlain;
    SZrState *state;
    SZrTypeValue *callable;

    memset(call, 0, sizeof(*call));
    state = call->state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(state, 256u, ZR_TRUE));
    use_value_slots(&call->caller, call->callerLayouts);
    use_value_slots(&call->callee, call->calleeLayouts);
    call->caller.directValueFrameSlotCountPlusOne = DENSE_SLOTS + 1u;
    call->callee.directValueFrameSlotCountPlusOne = DENSE_SLOTS + 1u;
    call->callee.parameterCount = 1u;
    call->callee.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION;
    call->closure = ZrCore_ClosureNative_New(state, 0u);
    TEST_ASSERT_NOT_NULL(call->closure);
    call->closure->nativeFunction = add_one;
    call->closure->aotShimFunction = &call->callee;
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(call->closure));

    call->base = state->stackBase.valuePointer + 8u;
    state->baseCallInfo.functionBase.valuePointer = call->base - 1u;
    state->baseCallInfo.functionTop.valuePointer = call->base + STORAGE_SLOTS;
    state->baseCallInfo.callStatus = ZR_CALL_STATUS_NONE;
    state->baseCallInfo.metadataFunction = &call->caller;
    state->callInfoList = &state->baseCallInfo;
    if (state->baseCallInfo.next == ZR_NULL) TEST_ASSERT_NOT_NULL(ZrCore_CallInfo_Extend(state));
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = call->base + STORAGE_SLOTS;
    for (TZrUInt32 slot = 0u; slot < 64u; slot++) {
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(call->base - 1 + slot), 100 + (TZrInt64)slot);
    }
    callable = ZrCore_Stack_GetValue(call->base + 1u);
    ZrCore_Value_InitAsRawObject(state, callable, ZR_CAST_RAW_OBJECT_AS_SUPER(call->closure));
    callable->type = ZR_VALUE_TYPE_CLOSURE;
    callable->isNative = ZR_TRUE;
    ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(call->base + 2u), 41);
    call->frame.function = &call->caller;
    call->frame.callInfo = &state->baseCallInfo;
    call->frame.slotBase = call->base;
    call->frame.generatedFrameSlotCount = DENSE_SLOTS;
    return call;
}

static void plain_call_snapshot(PlainCall *call) {
    memcpy(call->before, call->base - 1, sizeof(call->before));
    call->topBefore = call->state->stackTop.valuePointer;
}

static void plain_call_assert_unchanged(PlainCall *call, const SZrCallInfo *active) {
    TEST_ASSERT_EQUAL_MEMORY(call->before, call->base - 1, sizeof(call->before));
    TEST_ASSERT_EQUAL_PTR(call->topBefore, call->state->stackTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(active, call->state->callInfoList);
}

static SZrCallInfo *plain_call_enter(PlainCall *call, TZrUInt32 argumentCount, TZrSize slotCount) {
    return aot_runtime_try_enter_plain_call(
            call->state, &call->frame, 3u, 1u, argumentCount, &call->callee, add_one, slotCount);
}

static void plain_call_end(PlainCall *call) {
    /* The functions belong to this test and not to the collector. */
    call->state->callInfoList = &call->state->baseCallInfo;
    call->state->baseCallInfo.metadataFunction = ZR_NULL;
    call->state->baseCallInfo.next->metadataFunction = ZR_NULL;
    call->closure->aotShimFunction = ZR_NULL;
    call->state->stackTop.valuePointer = call->base;
    ZrTests_Runtime_State_Destroy(call->state);
}

static TZrInt64 int_at(TZrStackValuePointer slot) {
    const SZrTypeValue *value = ZrCore_Stack_GetValue(slot);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(value->type));
    return value->value.nativeObject.nativeInt64;
}

static void test_plain_call_passes_arguments_and_result(void) {
    /* All ways to hand over the result must match: through PostCall, through its general path, directly. */
    for (TZrUInt32 variant = 0u; variant < 3u; variant++) {
        PlainCall *call = plain_call_begin();
        SZrState *state = call->state;
        SZrCallInfo *callInfo;
        TZrStackValuePointer calleeBase;

        callInfo = plain_call_enter(call, 1u, 12u);
        TEST_ASSERT_NOT_NULL(callInfo);
        calleeBase = callInfo->functionBase.valuePointer;
        TEST_ASSERT_EQUAL_PTR(callInfo, state->callInfoList);
        TEST_ASSERT_EQUAL_PTR(&state->baseCallInfo, callInfo->previous);
        TEST_ASSERT_TRUE(calleeBase >= call->base + STORAGE_SLOTS);
        TEST_ASSERT_TRUE(callInfo->functionTop.valuePointer >= calleeBase + 1 + 12);
        /* The closure is reused, and the argument fills its dense slot and its frame slot. */
        TEST_ASSERT_EQUAL_PTR(call->closure, ZrCore_Stack_GetValue(calleeBase)->value.object);
        TEST_ASSERT_EQUAL_INT64(41, int_at(calleeBase + 1));
        TEST_ASSERT_EQUAL_INT64(41, int_at(calleeBase + 1 + DENSE_SLOTS));

        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(calleeBase + 2), 42);
        {
            ZrAotGeneratedFrame callee = {0};
            callee.function = &call->callee;
            callee.callInfo = callInfo;
            callee.slotBase = calleeBase + 1;
            callee.generatedFrameSlotCount = DENSE_SLOTS;
            TEST_ASSERT_TRUE(aot_runtime_try_return_plain(state, &callee, 1u));
        }
        TEST_ASSERT_EQUAL_INT64(42, int_at(calleeBase));
        TEST_ASSERT_EQUAL_PTR(calleeBase + 1, state->stackTop.valuePointer);
        if (variant == 1u) call->callee.directValueFrameSlotCountPlusOne = 0u;
        if (variant == 2u) {
            ZrAotGeneratedDirectCall directCall = {0};
            directCall.callerCallInfo = &state->baseCallInfo;
            directCall.calleeCallInfo = callInfo;
            directCall.prepared = ZR_TRUE;
            call->frame.slotBase = ZR_NULL;
            TEST_ASSERT_TRUE(aot_runtime_try_finish_plain(state, &call->frame, &directCall));
            TEST_ASSERT_EQUAL_PTR(call->base, call->frame.slotBase);
            TEST_ASSERT_EQUAL_PTR(state->baseCallInfo.functionTop.valuePointer, state->stackTop.valuePointer);
            state->stackTop.valuePointer = call->base + 4;
        } else {
            ZrCore_Function_PostCall(state, callInfo, 1u);
        }
        TEST_ASSERT_EQUAL_PTR(&state->baseCallInfo, state->callInfoList);
        TEST_ASSERT_EQUAL_INT64(42, int_at(call->base + 3));
        TEST_ASSERT_EQUAL_INT64(42, int_at(call->base + DENSE_SLOTS + 3));
        TEST_ASSERT_EQUAL_PTR(call->base + 4, state->stackTop.valuePointer);
        TEST_ASSERT_EQUAL_INT64(41, int_at(call->base + 2));
        TEST_ASSERT_EQUAL_INT64(101, int_at(call->base));
        for (TZrUInt32 slot = 0u; slot < 3u; slot++) {
            TEST_ASSERT_EQUAL_INT64(105 + (TZrInt64)slot, int_at(call->base + DENSE_SLOTS + slot));
        }
        plain_call_end(call);
    }
}

static void test_plain_call_declines_without_side_effects(void) {
    for (TZrUInt32 reason = 0u; reason < 7u; reason++) {
        PlainCall *call = plain_call_begin();
        SZrState *state = call->state;
        TZrSize slotCount = DENSE_SLOTS;
        SZrFunction other = {0};
        SZrCallInfo *entered;

        switch (reason) {
            case 0u: ZrCore_Stack_GetValue(call->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            case 1u: state->debugHookSignal = ZR_DEBUG_HOOK_MASK_LINE; break;
            case 2u: call->callee.parameterCount = 2u; break;
            case 3u: call->caller.directValueFrameSlotCountPlusOne = 0u; break;
            case 4u: call->callee.directValueFrameSlotCountPlusOne = 0u; break;
            case 5u: call->closure->aotShimFunction = &other; other.super.type = ZR_RAW_OBJECT_TYPE_FUNCTION; break;
            default: slotCount = (TZrSize)(state->stackTail.valuePointer - state->stackTop.valuePointer); break;
        }
        plain_call_snapshot(call);
        entered = plain_call_enter(call, 1u, slotCount);
        TEST_ASSERT_NULL_MESSAGE(entered, "the call needs the general path");
        plain_call_assert_unchanged(call, &state->baseCallInfo);
        state->debugHookSignal = 0u;
        ZrCore_Stack_GetValue(call->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        plain_call_end(call);
    }
}

static void test_plain_finish_declines_without_side_effects(void) {
    for (TZrUInt32 reason = 0u; reason < 8u; reason++) {
        PlainCall *call = plain_call_begin();
        SZrState *state = call->state;
        SZrCallInfo *callInfo = plain_call_enter(call, 1u, DENSE_SLOTS);
        ZrAotGeneratedDirectCall directCall = {0};
        TZrStackValuePointer calleeBase;
        SZrTypeValue *result;

        TEST_ASSERT_NOT_NULL(callInfo);
        calleeBase = callInfo->functionBase.valuePointer;
        result = ZrCore_Stack_GetValue(calleeBase);
        ZrCore_Value_InitAsInt(state, result, 42);
        state->stackTop.valuePointer = calleeBase + 1;
        directCall.callerCallInfo = &state->baseCallInfo;
        directCall.calleeCallInfo = callInfo;
        directCall.prepared = ZR_TRUE;
        switch (reason) {
            case 0u: result->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            case 1u: TEST_ASSERT_NOT_NULL(ZrCore_Closure_FindOrCreateValue(state, calleeBase + 1)); break;
            case 2u: state->debugHookSignal = ZR_DEBUG_HOOK_MASK_RETURN; break;
            case 3u: directCall.prepared = ZR_FALSE; break;
            case 4u: directCall.callerCallInfo = callInfo; break;
            case 5u: call->caller.directValueFrameSlotCountPlusOne = 0u; break;
            case 6u: callInfo->hasReturnDestination = ZR_FALSE; break;
            default: callInfo->expectedReturnCount = 0u; break;
        }
        plain_call_snapshot(call);
        TEST_ASSERT_FALSE(aot_runtime_try_finish_plain(state, &call->frame, &directCall));
        plain_call_assert_unchanged(call, callInfo);
        TEST_ASSERT_EQUAL_PTR(call->base, call->frame.slotBase);
        state->debugHookSignal = 0u;
        result->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        if (reason == 1u) ZrCore_Closure_CloseStackValue(state, calleeBase + 1);
        plain_call_end(call);
    }
}

/* Only the exact name marks a constructor. */
static void test_plain_return_accepts_names_like_constructor(void) {
    static const char *const names[] = {"construct", "constructed", "constructors", "Constructor"};

    for (TZrUInt32 row = 0u; row < sizeof(names) / sizeof(names[0]); row++) {
        PlainCall *call = plain_call_begin();

        call->caller.functionName = ZrCore_String_CreateFromNative(call->state, names[row]);
        TEST_ASSERT_NOT_NULL(call->caller.functionName);
        TEST_ASSERT_TRUE_MESSAGE(aot_runtime_try_return_plain(call->state, &call->frame, 2u), names[row]);
        TEST_ASSERT_EQUAL_INT64(41, int_at(call->base - 1));
        plain_call_end(call);
    }
}

static void test_plain_return_declines_without_side_effects(void) {
    for (TZrUInt32 reason = 0u; reason < 5u; reason++) {
        PlainCall *call = plain_call_begin();
        SZrState *state = call->state;
        TZrUInt32 escapeSlot = 1u;
        TZrUInt32 sourceSlot = 2u;
        SZrTypeValue *source = ZrCore_Stack_GetValue(call->base + 2);

        switch (reason) {
            case 0u: source->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            case 1u: TEST_ASSERT_NOT_NULL(ZrCore_Closure_FindOrCreateValue(state, call->base)); break;
            case 2u:
                call->caller.functionName = ZrCore_String_CreateFromNative(state, "constructor");
                TEST_ASSERT_NOT_NULL(call->caller.functionName);
                break;
            case 3u:
                /* Slot 1 holds the closure; the general path has to mark it as escaped. */
                call->caller.returnEscapeSlots = &escapeSlot;
                call->caller.returnEscapeSlotCount = 1u;
                sourceSlot = 1u;
                break;
            default: call->caller.directValueFrameSlotCountPlusOne = 0u; break;
        }
        plain_call_snapshot(call);
        TEST_ASSERT_FALSE(aot_runtime_try_return_plain(state, &call->frame, sourceSlot));
        plain_call_assert_unchanged(call, &state->baseCallInfo);
        TEST_ASSERT_EQUAL_INT(reason == 1u, aot_runtime_frame_has_open_values(state, call->base));
        TEST_ASSERT_FALSE(aot_runtime_frame_has_open_values(state, call->base + 1));

        /* An integer cannot escape, so the same frame may still return one directly. */
        if (reason == 3u) TEST_ASSERT_TRUE(aot_runtime_try_return_plain(state, &call->frame, 2u));
        source->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        if (reason == 1u) ZrCore_Closure_CloseStackValue(state, call->base);
        plain_call_end(call);
    }
}

/* The same call as a method call: instruction 0 looks the method up and calls it through one call site, and
 * the receiver is in caller slot 0. The callee is function 1 of the caller's module. */
typedef struct LinkedCall {
    PlainCall *plain;
    SZrFunctionCallSiteCacheEntry site;
    TZrUInt32 instructionMap[1];
    SZrObjectPrototype *owner;
    SZrFunction *functions[2];
    FZrAotEntryThunk thunks[2];
    ZrAotFunctionState states[2];
    SZrAotMethodInfo method;
    SZrAotMethodInfo otherMethod;
    const SZrAotMethodInfo *methods[2];
    SZrAotCodeRegistration registration;
} LinkedCall;

static LinkedCall gLinked;

static void never_invoked(SZrState *state, FZrAotEntryThunk target, const struct SZrAotMethodInfo *method,
                          SZrTypeValue *self, SZrTypeValue *args, SZrTypeValue *outReturn) {
    (void)state;
    (void)target;
    (void)method;
    (void)self;
    (void)args;
    (void)outReturn;
    TEST_FAIL_MESSAGE("a linked call does not use the reflection invoker");
}

static SZrObjectPrototype *make_class(SZrState *state, const char *name) {
    SZrObjectPrototype *prototype = ZrCore_ObjectPrototype_New(
            state, ZrCore_String_CreateFromNative(state, (TZrNativeString)name), ZR_OBJECT_PROTOTYPE_TYPE_CLASS);

    TEST_ASSERT_NOT_NULL(prototype);
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    return prototype;
}

static void put_object(SZrState *state, TZrStackValuePointer slot, SZrObjectPrototype *prototype) {
    SZrObject *object = ZrCore_Object_New(state, prototype);

    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Value_InitAsRawObject(state, ZrCore_Stack_GetValue(slot), ZR_CAST_RAW_OBJECT_AS_SUPER(object));
}

/* A method without captures is linked as its function, and others as a closure. */
static void link_function_itself(LinkedCall *call) {
    SZrTypeValue *callable = ZrCore_Stack_GetValue(call->plain->base + 1);

    call->site.binding.target.callableObject = ZR_CAST_RAW_OBJECT_AS_SUPER(&call->plain->callee);
    ZrCore_Value_ResetAsNull(callable);
    callable->type = ZR_VALUE_TYPE_FUNCTION;
    callable->isGarbageCollectable = ZR_TRUE;
    callable->isNative = ZR_FALSE;
    callable->value.object = call->site.binding.target.callableObject;
}

static LinkedCall *linked_call_begin(void) {
    LinkedCall *call = &gLinked;
    PlainCall *plain = plain_call_begin();
    SZrCallBindingTarget *target;

    memset(call, 0, sizeof(*call));
    call->plain = plain;
    call->owner = make_class(plain->state, "Owner");
    call->owner->shapeId = 7u;
    call->owner->layoutGeneration = 3u;
    put_object(plain->state, plain->base, call->owner);

    plain->caller.callBindingGeneration = 5u;
    plain->callee.callBindingGeneration = 6u;
    call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    call->site.runtimeHitCount = 1u;
    call->site.picSlotCount = 1u;
    call->site.picSlots[0].cachedOwnerPrototype = call->owner;
    call->site.picSlots[0].cachedOwnerShapeId = 7u;
    call->site.binding.contract.bindingKind = ZR_CALL_BINDING_DIRECT;
    call->site.binding.contract.ownerTypeToken = 1u;
    call->site.binding.generation = 5u;
    call->method.functionIndex = 1u;
    target = &call->site.binding.target;
    target->targetKind = ZR_CALL_BINDING_TARGET_AOT;
    target->ownerLayoutGeneration = 3u;
    target->targetGeneration = 6u;
    target->aot.thunk = add_one;
    target->aot.methodInfo = &call->method;
    target->aot.invoker = never_invoked;
    target->callableObject = ZR_CAST_RAW_OBJECT_AS_SUPER(plain->closure);
    call->instructionMap[0] = 1u;
    plain->caller.callSiteCaches = &call->site;
    plain->caller.callSiteCacheLength = 1u;
    plain->caller.callBindingInstructionMap = call->instructionMap;
    plain->caller.callBindingInstructionMapLength = 1u;

    call->functions[0] = &plain->caller;
    call->functions[1] = &plain->callee;
    call->thunks[0] = call->thunks[1] = add_one;
    call->states[0].frameSlotCount = call->states[1].frameSlotCount = DENSE_SLOTS;
    call->methods[0] = &call->otherMethod;
    call->methods[1] = &call->method;
    call->registration.functionCount = 2u;
    call->registration.functionPointers = call->thunks;
    call->registration.methodInfos = call->methods;
    call->registration.methodInfoCount = 2u;
    plain->frame.functionTable = call->functions;
    plain->frame.functionCount = 2u;
    plain->frame.functionStates = call->states;
    plain->frame.codeRegistration = &call->registration;
    return call;
}

static void linked_call_end(LinkedCall *call) {
    SZrFunction *caller = &call->plain->caller;

    caller->callSiteCaches = ZR_NULL;
    caller->callSiteCacheLength = 0u;
    caller->callBindingInstructionMap = ZR_NULL;
    caller->callBindingInstructionMapLength = 0u;
    plain_call_end(call->plain);
}

static TZrBool linked_lookup(LinkedCall *call) {
    TZrStackValuePointer base = call->plain->base;

    return aot_runtime_try_repeat_method_lookup(call->plain->state, &call->plain->caller, 0u,
                                                ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET,
                                                ZrCore_Stack_GetValue(base), ZrCore_Stack_GetValue(base + 1));
}

/* The same call as a property access: the receiver is in caller slot 0 and a value to assign in slot 2. */
static LinkedCall *accessor_begin(TZrBool setter) {
    LinkedCall *call = linked_call_begin();

    call->site.kind = setter ? ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET : ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET;
    call->plain->callee.parameterCount = setter ? 2u : 1u;
    call->plain->callee.nativeFunctionIndex = 1u;
    return call;
}

static void test_accessor_enters_with_the_receiver_and_the_assigned_value(void) {
    const TZrUInt32 assignedSlot = 2u;

    for (TZrUInt32 setter = 0u; setter < 2u; setter++) {
        LinkedCall *call = accessor_begin((TZrBool)setter);
        SZrState *state = call->plain->state;
        SZrRawObject *receiver = ZrCore_Stack_GetValue(call->plain->base)->value.object;
        SZrRawObject *untouched = ZrCore_Stack_GetValue(call->plain->base + 1)->value.object;
        TZrUInt32 index = 0u;
        SZrCallInfo *callInfo = aot_runtime_try_enter_accessor(
                state, &call->plain->frame, 3u, 0u, setter ? &assignedSlot : ZR_NULL, 0u, &index);

        TEST_ASSERT_NOT_NULL(callInfo);
        TEST_ASSERT_EQUAL_UINT32(1u, index);
        TEST_ASSERT_EQUAL_PTR(callInfo, state->callInfoList);
        TEST_ASSERT_EQUAL_PTR(&call->plain->callee, callInfo->metadataFunction);
        TEST_ASSERT_EQUAL_PTR(call->plain->closure, ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer)->value.object);
        TEST_ASSERT_EQUAL_PTR(receiver, ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1)->value.object);
        if (setter) TEST_ASSERT_EQUAL_INT64(41, int_at(callInfo->functionBase.valuePointer + 2));
        TEST_ASSERT_EQUAL_PTR(call->plain->base + 3, callInfo->returnDestination);
        TEST_ASSERT_EQUAL_PTR(receiver, ZrCore_Stack_GetValue(call->plain->base)->value.object);
        TEST_ASSERT_EQUAL_PTR(untouched, ZrCore_Stack_GetValue(call->plain->base + 1)->value.object);
        TEST_ASSERT_EQUAL_INT64(41, int_at(call->plain->base + 2));
        linked_call_end(call);
    }
}

static void test_accessor_declines_without_side_effects(void) {
    for (TZrUInt32 reason = 0u; reason < 11u; reason++) {
        TZrBool setter = (TZrBool)(reason >= 9u);
        LinkedCall *call = accessor_begin(setter);
        PlainCall *plain = call->plain;
        SZrState *state = plain->state;
        SZrFunction other = {0};
        TZrUInt32 receiverSlot = 0u;
        TZrUInt32 assignedSlot = 2u;
        TZrUInt32 index = 0u;

        switch (reason) {
            case 0u: call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET_STATIC; break;
            case 1u: call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET; break;
            case 2u: ZrCore_Stack_GetValue(plain->base)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            case 3u: call->functions[1] = &other; break;
            case 4u: call->thunks[1] = ZR_NULL; break;
            case 5u: state->debugHookSignal = ZR_DEBUG_HOOK_MASK_LINE; break;
            case 6u: plain->callee.parameterCount = 2u; break;
            case 7u: receiverSlot = DENSE_SLOTS; break;
            case 8u: plain->callee.callBindingGeneration++; break;
            case 9u: ZrCore_Stack_GetValue(plain->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            default: assignedSlot = DENSE_SLOTS; break;
        }
        plain_call_snapshot(plain);
        TEST_ASSERT_NULL_MESSAGE(aot_runtime_try_enter_accessor(state, &plain->frame, 3u, receiverSlot,
                                                                setter ? &assignedSlot : ZR_NULL, 0u, &index),
                                 "the accessor needs the general path");
        plain_call_assert_unchanged(plain, &state->baseCallInfo);
        state->debugHookSignal = 0u;
        ZrCore_Stack_GetValue(plain->base)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        ZrCore_Stack_GetValue(plain->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        linked_call_end(call);
    }
}

static void test_repeated_method_call_uses_the_linked_method(void) {
    LinkedCall *call = linked_call_begin();
    SZrState *state = call->plain->state;
    SZrObjectPrototype *derived = make_class(state, "Derived");
    TZrUInt32 index = 0u;
    SZrCallInfo *callInfo;

    /* The same class, and then a class that inherits the method. */
    for (TZrUInt32 inherited = 0u; inherited < 2u; inherited++) {
        derived->superPrototype = call->owner;
        if (inherited) put_object(state, call->plain->base, derived);
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(call->plain->base + 1), 0);
        TEST_ASSERT_TRUE(linked_lookup(call));
        TEST_ASSERT_EQUAL_UINT32(2u + inherited, call->site.runtimeHitCount);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, ZrCore_Stack_GetValue(call->plain->base + 1)->type);
        TEST_ASSERT_EQUAL_PTR(call->plain->closure, ZrCore_Stack_GetValue(call->plain->base + 1)->value.object);
    }

    callInfo = aot_runtime_try_enter_module_call(state, &call->plain->frame, 3u, 1u, 1u, &index);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_UINT32(1u, index);
    TEST_ASSERT_EQUAL_PTR(callInfo, state->callInfoList);
    TEST_ASSERT_EQUAL_PTR(&state->baseCallInfo, callInfo->previous);
    TEST_ASSERT_EQUAL_PTR(&call->plain->callee, callInfo->metadataFunction);
    TEST_ASSERT_EQUAL_INT64(41, int_at(callInfo->functionBase.valuePointer + 1));
    TEST_ASSERT_EQUAL_INT64(41, int_at(callInfo->functionBase.valuePointer + 1 + DENSE_SLOTS));
    linked_call_end(call);

    call = linked_call_begin();
    state = call->plain->state;
    link_function_itself(call);
    callInfo = aot_runtime_try_enter_module_call(state, &call->plain->frame, 3u, 1u, 1u, &index);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(&call->plain->callee, callInfo->metadataFunction);
    TEST_ASSERT_EQUAL_PTR(&call->plain->callee, ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer)->value.object);
    TEST_ASSERT_EQUAL_INT64(41, int_at(callInfo->functionBase.valuePointer + 1));
    /* The stack must not keep a function that belongs to this test. */
    ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer));
    ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(call->plain->base + 1));
    linked_call_end(call);

    /* The lookup reads the object's own header, so the function must look like a live one. */
    call = linked_call_begin();
    link_function_itself(call);
    TEST_ASSERT_TRUE(linked_lookup(call));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, ZrCore_Stack_GetValue(call->plain->base + 1)->type);
    TEST_ASSERT_EQUAL_PTR(&call->plain->callee, ZrCore_Stack_GetValue(call->plain->base + 1)->value.object);
    ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(call->plain->base + 1));
    linked_call_end(call);
}

static void test_method_lookup_leaves_changes_to_the_full_lookup(void) {
    for (TZrUInt32 reason = 0u; reason < 13u; reason++) {
        LinkedCall *call = linked_call_begin();
        SZrCallBinding *binding = &call->site.binding;
        SZrTypeValue *receiver = ZrCore_Stack_GetValue(call->plain->base);

        switch (reason) {
            case 0u: call->site.runtimeHitCount = 0u; break;
            case 1u: call->plain->caller.callBindingGeneration++; break;
            case 2u: call->plain->callee.callBindingGeneration++; break;
            case 3u: call->owner->layoutGeneration++; break;
            case 4u: call->owner->shapeId++; break;
            case 5u: put_object(call->plain->state, call->plain->base, make_class(call->plain->state, "Other")); break;
            case 6u: ZrCore_Value_ResetAsNull(receiver); break;
            case 7u: binding->contract.bindingKind = ZR_CALL_BINDING_VIRTUAL; break;
            case 8u: binding->contract.bindingKind = ZR_CALL_BINDING_INTERFACE; break;
            case 9u: binding->contract.bindingKind = ZR_CALL_BINDING_NONE; break;
            case 10u: binding->target.targetKind = ZR_CALL_BINDING_TARGET_NONE; break;
            case 11u: call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET; break;
            default: call->plain->caller.callSiteCacheLength = 0u; break;
        }
        plain_call_snapshot(call->plain);
        TEST_ASSERT_FALSE_MESSAGE(linked_lookup(call), "the full lookup has to decide");
        plain_call_assert_unchanged(call->plain, &call->plain->state->baseCallInfo);
        TEST_ASSERT_EQUAL_UINT32(reason == 0u ? 0u : 1u, call->site.runtimeHitCount);
        linked_call_end(call);
    }
}

static void test_linked_call_declines_without_side_effects(void) {
    for (TZrUInt32 reason = 0u; reason < 11u; reason++) {
        LinkedCall *call = linked_call_begin();
        PlainCall *plain = call->plain;
        SZrState *state = plain->state;
        SZrFunction other = {0};
        TZrUInt32 index = 0u;

        switch (reason) {
            case 0u: call->instructionMap[0] = 2u; break; /* Past the last call site. */
            case 1u: call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL; break;
            case 2u: plain->caller.callBindingGeneration++; break;
            case 3u: ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(plain->base + 1), 1); break;
            case 4u: call->methods[1] = &call->otherMethod; break;
            case 5u: call->thunks[1] = ZR_NULL; break;
            case 6u: call->functions[1] = &other; break;
            case 7u: plain->frame.functionStates = ZR_NULL; break;
            case 8u: call->method.functionIndex = 2u; break;
            case 9u: ZrCore_Stack_GetValue(plain->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE; break;
            default: state->debugHookSignal = ZR_DEBUG_HOOK_MASK_LINE; break;
        }
        plain_call_snapshot(plain);
        TEST_ASSERT_NULL_MESSAGE(aot_runtime_try_enter_module_call(state, &plain->frame, 3u, 1u, 1u, &index),
                                 "the call needs the general path");
        plain_call_assert_unchanged(plain, &state->baseCallInfo);
        state->debugHookSignal = 0u;
        ZrCore_Stack_GetValue(plain->base + 2)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        linked_call_end(call);
    }
}

/* The lookup before the call chose the method of a virtual site, so the site itself names no target. */
static void test_virtual_call_uses_the_method_that_the_lookup_stored(void) {
    for (TZrUInt32 variant = 0u; variant < 7u; variant++) {
        LinkedCall *call = linked_call_begin();
        PlainCall *plain = call->plain;
        SZrCallBinding *binding = &call->site.binding;
        TZrUInt32 index = 0u;
        SZrCallInfo *callInfo;

        plain->callee.nativeFunctionIndex = 1u;
        binding->contract.bindingKind = variant == 1u ? ZR_CALL_BINDING_INTERFACE : ZR_CALL_BINDING_VIRTUAL;
        binding->contract.dispatchSlot = 0u;
        memset(&binding->target, 0, sizeof(binding->target));
        binding->target.targetKind = variant == 1u ? ZR_CALL_BINDING_TARGET_VM : ZR_CALL_BINDING_TARGET_NONE;
        switch (variant) {
            case 2u: plain->caller.callBindingGeneration++; break;
            case 3u: binding->contract.bindingKind = ZR_CALL_BINDING_DIRECT; break;
            case 4u: call->site.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL; break;
            case 5u: plain->callee.nativeFunctionIndex = 0u; break;
            case 6u: binding->target.targetKind = ZR_CALL_BINDING_TARGET_AOT; break;
            default: break;
        }
        plain_call_snapshot(plain);
        callInfo = aot_runtime_try_enter_module_call(plain->state, &plain->frame, 3u, 1u, 1u, &index);
        if (variant < 2u) {
            TEST_ASSERT_NOT_NULL(callInfo);
            TEST_ASSERT_EQUAL_UINT32(1u, index);
            TEST_ASSERT_EQUAL_PTR(&plain->callee, callInfo->metadataFunction);
        } else {
            TEST_ASSERT_NULL_MESSAGE(callInfo, "the call needs the general path");
            plain_call_assert_unchanged(plain, &plain->state->baseCallInfo);
        }
        linked_call_end(call);
    }
}

static void test_unlinked_call_uses_the_functions_own_index(void) {
    /* A closure and a function value that can be entered, and then seven that cannot. */
    for (TZrUInt32 variant = 0u; variant < 9u; variant++) {
        LinkedCall *call = linked_call_begin();
        PlainCall *plain = call->plain;
        SZrState *state = plain->state;
        SZrTypeValue *callable = ZrCore_Stack_GetValue(plain->base + 1);
        TZrUInt32 index = 0u;
        SZrCallInfo *callInfo;

        call->instructionMap[0] = 0u;
        plain->callee.nativeFunctionIndex = 1u;
        switch (variant) {
            case 0u: break;
            case 1u: link_function_itself(call); break;
            case 2u: plain->callee.nativeFunctionIndex = 0u; break; /* The caller has this index. */
            case 3u: plain->callee.nativeFunctionIndex = 2u; break;
            case 4u: plain->closure->nativeFunction = ZR_NULL; break;
            case 5u: plain->closure->aotShimFunction = ZR_NULL; break;
            case 6u: call->thunks[1] = ZR_NULL; break;
            case 7u: ZrCore_Value_ResetAsNull(callable); break;
            default: put_object(state, plain->base + 1, call->owner); break;
        }
        plain_call_snapshot(plain);
        callInfo = aot_runtime_try_enter_module_call(state, &plain->frame, 3u, 1u, 1u, &index);
        if (variant < 2u) {
            TEST_ASSERT_NOT_NULL(callInfo);
            TEST_ASSERT_EQUAL_UINT32(1u, index);
            TEST_ASSERT_EQUAL_PTR(&plain->callee, callInfo->metadataFunction);
            TEST_ASSERT_EQUAL_INT64(41, int_at(callInfo->functionBase.valuePointer + 1));
            ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer));
        } else {
            TEST_ASSERT_NULL_MESSAGE(callInfo, "the call needs the general path");
            plain_call_assert_unchanged(plain, &state->baseCallInfo);
        }
        ZrCore_Value_ResetAsNull(callable);
        linked_call_end(call);
    }
}

static void test_plain_captures_are_copied_directly(void) {
    PlainCall *call = plain_call_begin();
    SZrState *state = call->state;
    SZrClosureNative *running = ZrCore_ClosureNative_New(state, 1u);
    SZrTypeValue *callable = ZrCore_Stack_GetValue(call->base - 1);
    SZrTypeValue capture;

    TEST_ASSERT_NOT_NULL(running);
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(running));
    ZrCore_Value_InitAsInt(state, &capture, 7);
    running->closureValuesExtend[0] = &capture;

    /* The running function is not a native closure. */
    TEST_ASSERT_FALSE(aot_runtime_try_read_capture(state, &call->frame, 0u, 0u));
    TEST_ASSERT_FALSE(aot_runtime_try_write_capture(state, &call->frame, 2u, 0u));
    ZrCore_Value_InitAsRawObject(state, callable, ZR_CAST_RAW_OBJECT_AS_SUPER(running));

    TEST_ASSERT_TRUE(aot_runtime_try_read_capture(state, &call->frame, 0u, 0u));
    TEST_ASSERT_EQUAL_INT64(7, int_at(call->base));
    TEST_ASSERT_TRUE(aot_runtime_try_write_capture(state, &call->frame, 2u, 0u));
    TEST_ASSERT_EQUAL_INT64(41, capture.value.nativeObject.nativeInt64);

    /* No such capture or slot, an object to store, and values with an owner. */
    TEST_ASSERT_FALSE(aot_runtime_try_read_capture(state, &call->frame, 0u, 1u));
    TEST_ASSERT_FALSE(aot_runtime_try_write_capture(state, &call->frame, 2u, 1u));
    TEST_ASSERT_FALSE(aot_runtime_try_read_capture(state, &call->frame, DENSE_SLOTS, 0u));
    TEST_ASSERT_FALSE(aot_runtime_try_write_capture(state, &call->frame, DENSE_SLOTS, 0u));
    TEST_ASSERT_FALSE(aot_runtime_try_write_capture(state, &call->frame, 1u, 0u));
    capture.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE;
    TEST_ASSERT_FALSE(aot_runtime_try_read_capture(state, &call->frame, 0u, 0u));
    TEST_ASSERT_FALSE(aot_runtime_try_write_capture(state, &call->frame, 2u, 0u));
    capture.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
    TEST_ASSERT_EQUAL_INT64(41, capture.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT64(7, int_at(call->base));

    running->closureValuesExtend[0] = ZR_NULL;
    ZrCore_Value_ResetAsNull(callable);
    plain_call_end(call);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_call_keeps_the_callers_frame_storage);
    RUN_TEST(test_plain_call_passes_arguments_and_result);
    RUN_TEST(test_plain_call_declines_without_side_effects);
    RUN_TEST(test_plain_finish_declines_without_side_effects);
    RUN_TEST(test_plain_return_accepts_names_like_constructor);
    RUN_TEST(test_plain_return_declines_without_side_effects);
    RUN_TEST(test_repeated_method_call_uses_the_linked_method);
    RUN_TEST(test_method_lookup_leaves_changes_to_the_full_lookup);
    RUN_TEST(test_accessor_enters_with_the_receiver_and_the_assigned_value);
    RUN_TEST(test_accessor_declines_without_side_effects);
    RUN_TEST(test_linked_call_declines_without_side_effects);
    RUN_TEST(test_virtual_call_uses_the_method_that_the_lookup_stored);
    RUN_TEST(test_unlinked_call_uses_the_functions_own_index);
    RUN_TEST(test_plain_captures_are_copied_directly);
    return UNITY_END();
}
