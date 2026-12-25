#include <string.h>

#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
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
    /* The result of the direct return path must match that of the general one. */
    for (TZrUInt32 general = 0u; general < 2u; general++) {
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
        if (general) call->callee.directValueFrameSlotCountPlusOne = 0u;
        ZrCore_Function_PostCall(state, callInfo, 1u);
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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_call_keeps_the_callers_frame_storage);
    RUN_TEST(test_plain_call_passes_arguments_and_result);
    RUN_TEST(test_plain_call_declines_without_side_effects);
    RUN_TEST(test_plain_return_declines_without_side_effects);
    return UNITY_END();
}
