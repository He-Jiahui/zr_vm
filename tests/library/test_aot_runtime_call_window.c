#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/aot_runtime.h"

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

    for (TZrUInt32 slot = 0u; slot < DENSE_SLOTS; slot++) {
        layouts[slot].stackSlot = slot;
        layouts[slot].byteOffset = (TZrUInt32)((DENSE_SLOTS + slot) * sizeof(SZrTypeValueOnStack));
        layouts[slot].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[slot].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        layouts[slot].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
        layouts[slot].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        layouts[slot].reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE;
    }
    function.stackSize = DENSE_SLOTS;
    function.frameSlotLayouts = layouts;
    function.frameSlotLayoutLength = DENSE_SLOTS;
    function.frameByteSize = (TZrUInt32)(STORAGE_SLOTS * sizeof(SZrTypeValueOnStack));
    function.frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);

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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_call_keeps_the_callers_frame_storage);
    return UNITY_END();
}
