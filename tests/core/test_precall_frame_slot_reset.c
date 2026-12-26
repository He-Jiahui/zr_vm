#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/execution.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

// 记录强制搬迁次数，证明预调用的栈增长场景没有依赖偶然的原地扩容。
typedef struct TestDirtyAllocatorContext {
    TZrUInt32 moveCount;
} TestDirtyAllocatorContext;

void setUp(void) {}

void tearDown(void) {}

// 新空间以非零字节填充并搬迁旧块，用来暴露未初始化槽与陈旧栈指针。
static TZrPtr test_dirty_allocator(TZrPtr userData,
                                   TZrPtr pointer,
                                   TZrSize originalSize,
                                   TZrSize newSize,
                                   TZrInt64 flag) {
    TestDirtyAllocatorContext *context = (TestDirtyAllocatorContext *)userData;
    TZrPtr newPointer;

    ZR_UNUSED_PARAMETER(flag);

    // TODO: TZrPtr 是 void*；低地址哨兵的顺序比较需核对目标平台和分配器契约。
    if (newSize == 0) {
        if (pointer != ZR_NULL && pointer >= (TZrPtr)0x1000) {
            free(pointer);
        }
        return ZR_NULL;
    }

    if (pointer == ZR_NULL || pointer < (TZrPtr)0x1000) {
        TZrPtr freshPointer = malloc(newSize);
        if (freshPointer != ZR_NULL) {
            memset(freshPointer, 0xCD, newSize);
        }
        return freshPointer;
    }

    newPointer = malloc(newSize);
    if (newPointer == ZR_NULL) {
        return ZR_NULL;
    }

    memset(newPointer, 0xCD, newSize);
    if (originalSize > 0) {
        memcpy(newPointer, pointer, originalSize < newSize ? originalSize : newSize);
    }
    free(pointer);
    if (context != ZR_NULL) {
        context->moveCount++;
    }
    return newPointer;
}

// 返回由自定义分配器管理的主状态；销毁时仍通过运行时 harness 释放全局状态。
static SZrState *test_create_state_with_dirty_allocator(TestDirtyAllocatorContext *context) {
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *global = ZrCore_GlobalState_New(test_dirty_allocator, context, 12345, &callbacks);
    SZrState *state;

    if (global == ZR_NULL) {
        return ZR_NULL;
    }

    state = global->mainThreadState;
    if (state != ZR_NULL) {
        ZrCore_GlobalState_InitRegistry(state, global);
    }
    return state;
}

// 函数对象在释放时接管指令缓冲区；用运行时分配器准备有效入口范围。
static TZrInstruction *assign_owned_instructions(SZrState *state,
                                                 SZrFunction *function,
                                                 TZrUInt32 instructionCount) {
    TZrInstruction *instructions;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, instructionCount);

    instructions = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(TZrInstruction) * instructionCount,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(instructions);
    ZrCore_Memory_RawSet(instructions, 0, sizeof(TZrInstruction) * instructionCount);
    function->instructionsList = instructions;
    function->instructionsLength = instructionCount;
    return instructions;
}

// VM 入口清理范围由活跃局部变量元数据推导，测试用此夹具指定需要重置的槽。
static void assign_entry_local_metadata(SZrState *state,
                                        SZrFunction *function,
                                        const TZrUInt32 *stackSlots,
                                        TZrSize localCount) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(function);

    if (localCount == 0) {
        function->localVariableList = ZR_NULL;
        function->localVariableLength = 0;
        return;
    }

    function->localVariableList = (SZrFunctionLocalVariable *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionLocalVariable) * localCount,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(function->localVariableList);
    function->localVariableLength = (TZrUInt32)localCount;

    for (TZrSize index = 0; index < localCount; index++) {
        SZrFunctionLocalVariable *local = &function->localVariableList[index];
        ZrCore_Memory_RawSet(local, 0, sizeof(*local));
        local->stackSlot = stackSlots[index];
        local->offsetActivate = 0;
        local->offsetDead = function->instructionsLength;
    }
}

// 在 VM 函数槽写入直接函数表示，供普通与已解析预调用路径复用。
static SZrTypeValue *init_function_callable_value(SZrState *state,
                                                  TZrStackValuePointer callBase,
                                                  SZrFunction *function) {
    SZrTypeValue *callableValue = ZrCore_Stack_GetValue(callBase);

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(callBase);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);
    TEST_ASSERT_FALSE(callableValue->isNative);
    return callableValue;
}

// 字节帧占用须向上取整到物理栈槽；仅声明的逻辑 stackSize 不足以预留内联值空间。
static TZrSize test_frame_storage_slots_for_bytes(TZrUInt32 byteSize) {
    TZrSize slotByteSize = sizeof(SZrTypeValueOnStack);
    return (byteSize + slotByteSize - 1u) / slotByteSize;
}

// CallInfo 的缓存字段占用现有对齐空隙，保持供栈帧和调试路径共享的结构尺寸。
static void test_call_info_frame_storage_cache_uses_legacy_padding(void) {
    TZrSize legacySize;
    TZrSize returnFlagEnd =
            offsetof(SZrCallInfo, hasReturnDestination) +
            sizeof(((SZrCallInfo *)0)->hasReturnDestination);
    TZrSize cacheOffset = offsetof(SZrCallInfo, frameStorageSlotCountPlusOne);
    TZrSize cacheEnd =
            cacheOffset + sizeof(((SZrCallInfo *)0)->frameStorageSlotCountPlusOne);
    TZrSize nextLegacyFieldOffset =
            offsetof(SZrCallInfo, argumentSourceFrameBase);
    TZrSize debugGenerationEnd =
            offsetof(SZrCallInfo, debugFrameGeneration) +
            sizeof(((SZrCallInfo *)0)->debugFrameGeneration);

    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(returnFlagEnd, cacheOffset);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(nextLegacyFieldOffset, cacheEnd);
    legacySize = (debugGenerationEnd + _Alignof(SZrCallInfo) - 1u) /
                 _Alignof(SZrCallInfo) * _Alignof(SZrCallInfo);
    TEST_ASSERT_EQUAL_UINT32(legacySize, sizeof(SZrCallInfo));
}

// 在 VM 函数槽保留现有闭包身份，验证预调用不能将其改写为缓存闭包。
static SZrTypeValue *init_vm_closure_callable_value(SZrState *state,
                                                    TZrStackValuePointer callBase,
                                                    SZrClosure *closure) {
    SZrTypeValue *callableValue = ZrCore_Stack_GetValue(callBase);

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(callBase);
    TEST_ASSERT_NOT_NULL(closure);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    callableValue->type = ZR_VALUE_TYPE_CLOSURE;
    callableValue->isGarbageCollectable = ZR_TRUE;
    callableValue->isNative = ZR_FALSE;
    return callableValue;
}

// 故意附带待关闭偏移，让实参保留检查同时覆盖值和槽元数据。
static void write_int_argument_slot(SZrState *state,
                                    TZrStackValuePointer callBase,
                                    TZrSize argumentIndex,
                                    TZrInt64 value,
                                    TZrUInt32 toBeClosedOffset) {
    SZrTypeValueOnStack *slot = callBase + 1 + argumentIndex;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(callBase);
    TEST_ASSERT_NOT_NULL(slot);

    ZrCore_Value_InitAsInt(state, &slot->value, value);
    slot->toBeClosedValueOffset = toBeClosedOffset;
}

// 实参值与关闭链元数据必须在清理局部槽时一同保留。
static void assert_int_argument_slot(TZrStackValuePointer functionBase,
                                     TZrSize argumentIndex,
                                     TZrInt64 expectedValue,
                                     TZrUInt32 expectedOffset,
                                     const char *valueMessage,
                                     const char *offsetMessage) {
    SZrTypeValueOnStack *slot = functionBase + 1 + argumentIndex;

    TEST_ASSERT_NOT_NULL(slot);
    TEST_ASSERT_EQUAL_INT64_MESSAGE(expectedValue,
                                    ZrCore_Stack_GetValue(slot)->value.nativeObject.nativeInt64,
                                    valueMessage);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(expectedOffset,
                                     slot->toBeClosedValueOffset,
                                     offsetMessage);
}

// 对入口应清理区间逐槽检查空值及关闭链元数据，避免只修复可见值。
static void assert_reset_frame_slots(TZrStackValuePointer functionBase,
                                     TZrSize firstResetSlot,
                                     TZrSize stackSize,
                                     const char *offsetMessage,
                                     const char *valueMessage) {
    for (TZrSize slotIndex = firstResetSlot; slotIndex < stackSize; slotIndex++) {
        SZrTypeValueOnStack *slot = functionBase + 1 + slotIndex;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, slot->toBeClosedValueOffset, offsetMessage);
        TEST_ASSERT_TRUE_MESSAGE(ZR_VALUE_IS_TYPE_NULL(slot->value.type), valueMessage);
    }
}

// 普通预调用进入已用过的帧时，局部槽的值和待关闭链标记都必须重置。
static void test_precall_clears_reused_frame_slot_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;
    const TZrUInt32 localSlots[] = {0u, 1u, 2u};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 3;
    function->parameterCount = 0;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    for (TZrSize index = 0; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callBase + 1 + index;
        ZrCore_Value_InitAsInt(state, &slot->value, (TZrInt64)(100 + index));
        slot->toBeClosedValueOffset = (TZrUInt32)(index + 1);
    }

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, callableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(4u, function->vmEntryClearStackSizePlusOne);

    for (TZrSize index = 0; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callInfo->functionBase.valuePointer + 1 + index;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u,
                                         slot->toBeClosedValueOffset,
                                         "precall must clear stale to-be-closed metadata");
        TEST_ASSERT_TRUE_MESSAGE(ZR_VALUE_IS_TYPE_NULL(slot->value.type),
                                 "precall must reset frame locals to null");
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 已解析 VM 目标的显式参数个数决定保留前缀；仅其后的入口局部槽可被清理。
static void test_resolved_vm_precall_clears_reused_frame_slot_metadata_with_explicit_argument_count(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;
    const TZrUInt32 localSlots[] = {1u, 2u};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 3;
    function->parameterCount = 1;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 77);
    callBase[1].toBeClosedValueOffset = 9u;
    ZrCore_Value_InitAsInt(state, &callBase[2].value, 88);
    callBase[2].toBeClosedValueOffset = 10u;
    ZrCore_Value_InitAsInt(state, &callBase[3].value, 99);
    callBase[3].toBeClosedValueOffset = 11u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 1, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(4u, function->vmEntryClearStackSizePlusOne);

    TEST_ASSERT_EQUAL_INT64_MESSAGE(77,
                                    ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1)->value.nativeObject.nativeInt64,
                                    "resolved precall must preserve explicit argument slots");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(9u,
                                     (callInfo->functionBase.valuePointer + 1)->toBeClosedValueOffset,
                                     "resolved precall must leave explicit argument metadata intact");

    for (TZrSize index = 1; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callInfo->functionBase.valuePointer + 1 + index;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u,
                                         slot->toBeClosedValueOffset,
                                         "resolved precall must clear stale to-be-closed metadata past arguments");
        TEST_ASSERT_TRUE_MESSAGE(ZR_VALUE_IS_TYPE_NULL(slot->value.type),
                                 "resolved precall must reset frame locals past explicit arguments to null");
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 无入口局部变量时，复用帧中的暂存槽不能被过宽的 null 清理破坏。
static void test_resolved_vm_precall_keeps_transient_temp_slots_intact_when_no_entry_locals_need_null_reset(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 4;
    function->parameterCount = 1;
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 77);
    callBase[1].toBeClosedValueOffset = 9u;
    ZrCore_Value_InitAsInt(state, &callBase[2].value, 88);
    callBase[2].toBeClosedValueOffset = 10u;
    ZrCore_Value_InitAsInt(state, &callBase[3].value, 99);
    callBase[3].toBeClosedValueOffset = 11u;
    ZrCore_Value_InitAsInt(state, &callBase[4].value, 111);
    callBase[4].toBeClosedValueOffset = 12u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 1, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(2u, function->vmEntryClearStackSizePlusOne);

    TEST_ASSERT_EQUAL_INT64(77,
                            ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1)->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(9u, (callInfo->functionBase.valuePointer + 1)->toBeClosedValueOffset);

    for (TZrSize index = 1; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callInfo->functionBase.valuePointer + 1 + index;
        TZrInt64 expectedValue = ((TZrInt64[]){88, 99, 111})[index - 1];
        TZrUInt32 expectedOffset = ((TZrUInt32[]){10u, 11u, 12u})[index - 1];
        TEST_ASSERT_EQUAL_INT64_MESSAGE(expectedValue,
                                        ZrCore_Stack_GetValue(slot)->value.nativeObject.nativeInt64,
                                        "resolved precall should leave transient temp slot values untouched");
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(expectedOffset,
                                         slot->toBeClosedValueOffset,
                                         "resolved precall should not scrub transient temp slot metadata");
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 已声明类型化帧布局时，逻辑临时槽属于新入口，需清除旧帧的值和关闭元数据。
static void test_resolved_vm_precall_clears_logical_temps_when_typed_frame_layout_is_present(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrFunctionFrameSlotLayout *layouts;
    TZrStackValuePointer callBase;
    SZrCallInfo *callInfo;
    TZrSize frameStorageSlotCount;
    TZrUInt32 layoutOffset;

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 4u;
    function->parameterCount = 1u;
    function->vmEntryClearStackSizePlusOne = 2u;
    function->frameSlotLayoutLength = function->stackSize;
    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*layouts) * function->frameSlotLayoutLength,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);
    ZrCore_Memory_RawSet(layouts, 0, sizeof(*layouts) * function->frameSlotLayoutLength);
    function->frameSlotLayouts = layouts;
    layoutOffset = (TZrUInt32)(sizeof(SZrTypeValueOnStack) * function->stackSize);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        layouts[index].stackSlot = index;
        layouts[index].byteOffset = layoutOffset;
        layouts[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[index].byteAlign = ZR_ALIGN_SIZE;
        layouts[index].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
        layouts[index].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        layoutOffset += (TZrUInt32)sizeof(SZrTypeValue);
    }
    function->frameByteSize = layoutOffset;
    function->frameByteAlign = ZR_ALIGN_SIZE;

    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1u + frameStorageSlotCount, callBase);
    init_function_callable_value(state, callBase, function);
    for (TZrUInt32 index = 0u; index < function->stackSize; index++) {
        ZrCore_Value_InitAsInt(state, &callBase[1u + index].value, (TZrInt64)(70u + index));
        callBase[1u + index].toBeClosedValueOffset = 10u + index;
    }

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2u;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 1u, 1u, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_UINT32(function->stackSize + 1u, function->vmEntryClearStackSizePlusOne);
    TEST_ASSERT_EQUAL_INT64(70, ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1u)
                                          ->value.nativeObject.nativeInt64);
    for (TZrUInt32 index = 1u; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callInfo->functionBase.valuePointer + 1u + index;
        TEST_ASSERT_EQUAL_UINT32(0u, slot->toBeClosedValueOffset);
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(slot->value.type));
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 精确实参缓存路径复用 CallInfo，必须刷新程序计数器、可变参数计数和返回目的地。
static void test_resolved_vm_precall_exact_args_cached_path_reinitializes_dirty_reused_call_info(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInstruction *instructions;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2;
    function->parameterCount = 1;
    instructions = assign_owned_instructions(state, function, 1u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 77);
    callBase[1].toBeClosedValueOffset = 9u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_UINT32(2u, function->vmEntryClearStackSizePlusOne);

    callInfo->callStatus = (EZrCallStatus)(ZR_CALL_STATUS_NATIVE_CALL | ZR_CALL_STATUS_ALLOW_HOOK);
    callInfo->context.nativeContext.previousErrorFunction = 77u;
    callInfo->context.nativeContext.continuationArguments = (TZrNativePtr)0x1234;
    callInfo->yieldContext.returnValueCount = 99u;
    callInfo->returnDestinationReusableOffset = 55u;
    callInfo->hasReturnDestination = ZR_FALSE;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);

    TEST_ASSERT_EQUAL_INT(ZR_CALL_STATUS_NONE, callInfo->callStatus);
    TEST_ASSERT_EQUAL_PTR(instructions, callInfo->context.context.programCounter);
    TEST_ASSERT_EQUAL_INT(ZR_DEBUG_SIGNAL_NONE, callInfo->context.context.trap);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->context.context.variableArgumentCount);
    TEST_ASSERT_EQUAL_UINT64(0u, callInfo->yieldContext.returnValueCount);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, callInfo->returnDestination);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->returnDestinationReusableOffset);
    TEST_ASSERT_TRUE(callInfo->hasReturnDestination);

    ZrTests_Runtime_State_Destroy(state);
}

// 已准备调用的精确实参入口与普通入口共享重置契约，且要留下正确的栈顶。
static void test_prepared_resolved_vm_precall_exact_args_cached_path_reinitializes_dirty_reused_call_info(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInstruction *instructions;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2;
    function->parameterCount = 1;
    instructions = assign_owned_instructions(state, function, 1u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 177);
    callBase[1].toBeClosedValueOffset = 19u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_UINT32(2u, function->vmEntryClearStackSizePlusOne);

    callInfo->callStatus = (EZrCallStatus)(ZR_CALL_STATUS_NATIVE_CALL | ZR_CALL_STATUS_ALLOW_HOOK);
    callInfo->context.nativeContext.previousErrorFunction = 177u;
    callInfo->context.nativeContext.continuationArguments = (TZrNativePtr)0x5678;
    callInfo->yieldContext.returnValueCount = 199u;
    callInfo->returnDestinationReusableOffset = 75u;
    callInfo->hasReturnDestination = ZR_FALSE;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);

    TEST_ASSERT_EQUAL_INT(ZR_CALL_STATUS_NONE, callInfo->callStatus);
    TEST_ASSERT_EQUAL_PTR(instructions, callInfo->context.context.programCounter);
    TEST_ASSERT_EQUAL_INT(ZR_DEBUG_SIGNAL_NONE, callInfo->context.context.trap);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->context.context.variableArgumentCount);
    TEST_ASSERT_EQUAL_UINT64(0u, callInfo->yieldContext.returnValueCount);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, callInfo->returnDestination);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->returnDestinationReusableOffset);
    TEST_ASSERT_TRUE(callInfo->hasReturnDestination);
    TEST_ASSERT_EQUAL_PTR(callBase + 2, state->stackTop.valuePointer);

    ZrTests_Runtime_State_Destroy(state);
}

// 热路径探测命中已缓存 CallInfo 时，不应退化为完整预调用或保留旧帧状态。
static void test_prepared_resolved_vm_precall_try_exact_args_steady_state_hits_on_cached_path(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInstruction *instructions;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2;
    function->parameterCount = 1;
    instructions = assign_owned_instructions(state, function, 1u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + function->stackSize, callBase);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 177);
    callBase[1].toBeClosedValueOffset = 19u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_UINT32(2u, function->vmEntryClearStackSizePlusOne);

    callInfo->callStatus = (EZrCallStatus)(ZR_CALL_STATUS_NATIVE_CALL | ZR_CALL_STATUS_ALLOW_HOOK);
    callInfo->context.nativeContext.previousErrorFunction = 177u;
    callInfo->context.nativeContext.continuationArguments = (TZrNativePtr)0x5678;
    callInfo->yieldContext.returnValueCount = 199u;
    callInfo->returnDestinationReusableOffset = 75u;
    callInfo->hasReturnDestination = ZR_FALSE;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_TryPreCallPreparedResolvedVmFunctionExactArgsSteadyState(
            state, callBase, function, 1, 1, callBase + 1);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_INT(ZR_CALL_STATUS_NONE, callInfo->callStatus);
    TEST_ASSERT_EQUAL_PTR(instructions, callInfo->context.context.programCounter);
    TEST_ASSERT_EQUAL_INT(ZR_DEBUG_SIGNAL_NONE, callInfo->context.context.trap);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->context.context.variableArgumentCount);
    TEST_ASSERT_EQUAL_UINT64(0u, callInfo->yieldContext.returnValueCount);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, callInfo->returnDestination);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->returnDestinationReusableOffset);
    TEST_ASSERT_TRUE(callInfo->hasReturnDestination);
    TEST_ASSERT_EQUAL_PTR(callBase + 2, state->stackTop.valuePointer);

    ZrTests_Runtime_State_Destroy(state);
}

// 内联字节帧可能大于逻辑栈槽数；调用帧上界和清理范围必须覆盖额外物理槽。
static void test_resolved_vm_precall_reserves_byte_frame_storage_beyond_logical_slots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    TZrSize expectedStorageSlots;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 1;
    function->parameterCount = 0;
    assign_owned_instructions(state, function, 1u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;
    function->vmEntryClearStackSizePlusOne = 1u;
    function->frameByteSize = (TZrUInt32)(sizeof(SZrTypeValueOnStack) * 4u - 1u);
    function->frameByteAlign = ZR_ALIGN_SIZE;

    expectedStorageSlots = test_frame_storage_slots_for_bytes(function->frameByteSize);
    TEST_ASSERT_EQUAL_UINT32(4u, expectedStorageSlots);
    TEST_ASSERT_GREATER_THAN_UINT32(function->stackSize, expectedStorageSlots);

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + expectedStorageSlots, callBase);
    init_function_callable_value(state, callBase, function);
    for (TZrSize index = function->stackSize; index < expectedStorageSlots; index++) {
        ZrCore_Value_InitAsInt(state, &callBase[1 + index].value, (TZrInt64)(900 + index));
        callBase[1 + index].toBeClosedValueOffset = (TZrUInt32)(30u + index);
    }

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 0, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase + 1 + expectedStorageSlots, callInfo->functionTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, state->stackTop.valuePointer);
    for (TZrSize index = function->stackSize; index < expectedStorageSlots; index++) {
        TEST_ASSERT_EQUAL_UINT32(0u, callBase[1 + index].toBeClosedValueOffset);
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(callBase[1 + index].value.type));
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 指令生成的临时槽可超出函数声明 stackSize，预调用必须按生成摘要预留完整空间。
static void test_resolved_vm_precall_reserves_generated_temp_slots_beyond_declared_stack_size(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInstruction *instructions;
    TZrStackValuePointer callBase;
    TZrSize expectedStorageSlots;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2;
    function->parameterCount = 0;
    instructions = assign_owned_instructions(state, function, 4u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;
    function->vmEntryClearStackSizePlusOne = 1u;

    instructions[0].instruction.operationCode = (TZrUInt16)ZR_INSTRUCTION_ENUM(GET_GLOBAL);
    instructions[0].instruction.operandExtra = 32u;
    instructions[1].instruction.operationCode = (TZrUInt16)ZR_INSTRUCTION_ENUM(SET_MEMBER);
    instructions[1].instruction.operandExtra = 3u;
    instructions[1].instruction.operand.operand1[0] = 32u;
    instructions[2].instruction.operationCode = (TZrUInt16)ZR_INSTRUCTION_ENUM(RESET_STACK_NULL);
    instructions[2].instruction.operandExtra = 31u;
    instructions[3].instruction.operationCode = (TZrUInt16)ZR_INSTRUCTION_ENUM(FUNCTION_RETURN);
    instructions[3].instruction.operandExtra = 1u;
    instructions[3].instruction.operand.operand1[0] = 31u;

    expectedStorageSlots = 33u;
    TEST_ASSERT_EQUAL_UINT32(expectedStorageSlots, ZrCore_Function_GetGeneratedFrameSlotCount(function));
    TEST_ASSERT_EQUAL_UINT32(expectedStorageSlots, ZrCore_Function_GetFrameStorageSlotCount(function));

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + expectedStorageSlots, callBase);
    init_function_callable_value(state, callBase, function);
    for (TZrSize index = function->stackSize; index < expectedStorageSlots; index++) {
        ZrCore_Value_InitAsInt(state, &callBase[1 + index].value, (TZrInt64)(700 + index));
        callBase[1 + index].toBeClosedValueOffset = (TZrUInt32)(90u + index);
    }

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 0, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase + 1 + expectedStorageSlots, callInfo->functionTop.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(expectedStorageSlots + 1u,
                             ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(callInfo));
    function->instructionsLength = 0u;
    TEST_ASSERT_EQUAL_PTR(callBase + 1 + expectedStorageSlots,
                          ZrCore_Function_GetCallInfoFrameStorageTop(
                                  state, callInfo));
    function->instructionsLength = 4u;
    TEST_ASSERT_EQUAL_PTR(callBase + 1, state->stackTop.valuePointer);
    for (TZrSize index = function->stackSize; index < expectedStorageSlots; index++) {
        TEST_ASSERT_EQUAL_UINT32(0u, callBase[1 + index].toBeClosedValueOffset);
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(callBase[1 + index].value.type));
    }

    ZrTests_Runtime_State_Destroy(state);
}

// 指令变化时摘要应在 finalize 后重建；调用方不能把旧缓存当作当前帧容量。
static void test_generated_frame_slot_count_summary_is_finalize_only_and_refreshable(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInstruction *instructions;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2u;
    instructions = assign_owned_instructions(state, function, 1u);
    instructions[0].instruction.operationCode =
            (TZrUInt16)ZR_INSTRUCTION_ENUM(GET_GLOBAL);
    instructions[0].instruction.operandExtra = 32u;

    TEST_ASSERT_EQUAL_UINT32(
            33u, ZrCore_Function_GetGeneratedFrameSlotCount(function));
    instructions[0].instruction.operandExtra = 9u;
    TEST_ASSERT_EQUAL_UINT32(
            10u, ZrCore_Function_GetGeneratedFrameSlotCount(function));

    instructions[0].instruction.operandExtra = 32u;
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    function->instructionsLength = 0u;
    TEST_ASSERT_EQUAL_UINT32(
            33u, ZrCore_Function_GetGeneratedFrameSlotCount(function));

    function->instructionsLength = 1u;
    instructions[0].instruction.operandExtra = 7u;
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    TEST_ASSERT_EQUAL_UINT32(
            8u, ZrCore_Function_GetGeneratedFrameSlotCount(function));

    ZrTests_Runtime_State_Destroy(state);
}

// GC 访客只借用槽地址，验证类型化帧会扫描字节布局中的真实值槽。
typedef struct TestFrameGcVisitContext {
    TZrSize count;
    SZrTypeValue *lastValue;
} TestFrameGcVisitContext;

// VisitFrameGcValues 经回调提供实际被扫描的物理值地址，夹具仅在本次遍历中借用该地址。
static void test_frame_gc_visit_value_slot(SZrState *state, SZrTypeValue *value, TZrPtr userData) {
    TestFrameGcVisitContext *context = (TestFrameGcVisitContext *)userData;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(value);
    TEST_ASSERT_NOT_NULL(context);

    context->count++;
    context->lastValue = value;
}

// 帧内联布局与逻辑栈槽可能重叠；GC 必须访问实际的类型化值地址。
static void test_frame_gc_visitor_includes_value_layout_slots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrFunctionFrameSlotLayout *layout;
    TZrStackValuePointer callBase;
    TZrStackValuePointer frameBase;
    SZrStackFramePlace place;
    TestFrameGcVisitContext context = {0u, ZR_NULL};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2;
    function->parameterCount = 0;
    function->frameByteSize = (TZrUInt32)(sizeof(SZrTypeValueOnStack) * 4u);
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    function->frameSlotLayoutLength = 1u;
    layout = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*layout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layout);
    memset(layout, 0, sizeof(*layout));
    layout->stackSlot = 1u;
    layout->byteOffset = (TZrUInt32)(sizeof(SZrTypeValueOnStack) * 3u);
    layout->byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    layout->byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    layout->slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    function->frameSlotLayouts = layout;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1u + ZrCore_Function_GetFrameStorageSlotCount(function), callBase);
    TEST_ASSERT_NOT_NULL(callBase);
    frameBase = callBase + 1;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, layout->stackSlot, &place));

    ZrCore_Value_InitAsInt(state, (SZrTypeValue *)place.address, 4242);
    ZrCore_Value_InitAsInt(state, &frameBase[layout->stackSlot].value, 7);

    TEST_ASSERT_TRUE(ZrCore_Function_VisitFrameGcValues(state,
                                                        function,
                                                        frameBase,
                                                        ZR_NULL,
                                                        ZR_NULL,
                                                        test_frame_gc_visit_value_slot,
                                                        &context));
    TEST_ASSERT_EQUAL_UINT64(1u, context.count);
    TEST_ASSERT_EQUAL_PTR(place.address, context.lastValue);
    TEST_ASSERT_EQUAL_INT64(4242, context.lastValue->value.nativeObject.nativeInt64);

    ZrTests_Runtime_State_Destroy(state);
}

// 热路径探测因帧容量不足失败后，完整预调用仍须预留字节帧并恢复正确栈界。
static void test_prepared_resolved_vm_precall_reserves_byte_frame_storage_after_fast_probe_fallback(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    TZrSize expectedStorageSlots;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 1;
    function->parameterCount = 0;
    assign_owned_instructions(state, function, 1u);
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;
    function->vmEntryClearStackSizePlusOne = 1u;
    function->frameByteSize = (TZrUInt32)(sizeof(SZrTypeValueOnStack) * 3u + 1u);
    function->frameByteAlign = ZR_ALIGN_SIZE;

    expectedStorageSlots = test_frame_storage_slots_for_bytes(function->frameByteSize);
    TEST_ASSERT_EQUAL_UINT32(4u, expectedStorageSlots);

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + expectedStorageSlots, callBase);
    init_function_callable_value(state, callBase, function);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    TEST_ASSERT_NULL(ZrCore_Function_TryPreCallPreparedResolvedVmFunctionExactArgsSteadyState(
            state,
            callBase,
            function,
            0,
            1,
            ZR_NULL));
    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(state, callBase, function, 0, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase + 1 + expectedStorageSlots, callInfo->functionTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, state->stackTop.valuePointer);

    ZrTests_Runtime_State_Destroy(state);
}

// packed/direct 入口同时初始化物理帧布局与逻辑槽，旧值及关闭链不能穿透新帧。
static void test_packed_direct_prepared_precall_clears_and_initializes_complete_frame(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrFunctionFrameSlotLayout *layouts;
    TZrStackValuePointer callBase;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            2u * sizeof(*layouts),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);
    memset(layouts, 0, 2u * sizeof(*layouts));

    function->stackSize = 2u;
    function->parameterCount = 1u;
    function->frameByteSize =
            4u * (TZrUInt32)sizeof(SZrTypeValueOnStack);
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValueOnStack);
    function->frameSlotLayouts = layouts;
    function->frameSlotLayoutLength = 2u;
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        layouts[index].stackSlot = index;
        layouts[index].byteOffset =
                (2u + index) * (TZrUInt32)sizeof(SZrTypeValueOnStack);
        layouts[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[index].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        layouts[index].slotKind =
                (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        layouts[index].isParameter = index == 0u;
    }
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    TEST_ASSERT_TRUE(ZrCore_Function_HasDirectValueFrameSlotSummary(function));

    callBase = ZrCore_Function_CheckStackAndGc(
            state, 5u, state->stackTop.valuePointer);
    init_function_callable_value(state, callBase, function);
    write_int_argument_slot(state, callBase, 0u, 73, 0u);
    ZrCore_Value_InitAsInt(state, &callBase[2].value, 91);
    ZrCore_Value_InitAsInt(state, &callBase[3].value, 92);
    ZrCore_Value_InitAsInt(state, &callBase[4].value, 93);
    callBase[2].toBeClosedValueOffset = 12u;
    callBase[3].toBeClosedValueOffset = 13u;
    callBase[4].toBeClosedValueOffset = 14u;
    state->callInfoList = &state->baseCallInfo;
    TEST_ASSERT_NOT_NULL(ZrCore_CallInfo_Extend(state));
    state->stackTop.valuePointer = callBase + 2u;

    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(
            state, callBase, function, 1u, 1u, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase + 5u, callInfo->functionTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(function, callInfo->metadataFunction);
    TEST_ASSERT_EQUAL_PTR(callInfo, state->callInfoList);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(callBase[2].value.type));
    TEST_ASSERT_EQUAL_INT64(73, callBase[3].value.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(callBase[4].value.type));
    TEST_ASSERT_EQUAL_UINT32(0u, callBase[2].toBeClosedValueOffset);
    TEST_ASSERT_EQUAL_UINT32(0u, callBase[3].toBeClosedValueOffset);
    TEST_ASSERT_EQUAL_UINT32(0u, callBase[4].toBeClosedValueOffset);

    ZrTests_Runtime_State_Destroy(state);
}

// 帧槽按整块复制清空；跨越多块的帧必须逐槽归零，且不得写到帧外。
static void test_packed_direct_prepared_precall_clears_frames_longer_than_one_block(void) {
    enum { FRAME_SLOTS = 100u, STORAGE_SLOTS = 2u * FRAME_SLOTS };
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrFunctionFrameSlotLayout *layouts;
    TZrStackValuePointer callBase;
    SZrTypeValueOnStack untouched;

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global, FRAME_SLOTS * sizeof(*layouts), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);
    memset(layouts, 0, FRAME_SLOTS * sizeof(*layouts));
    function->stackSize = FRAME_SLOTS;
    function->parameterCount = 1u;
    function->frameByteSize = STORAGE_SLOTS * (TZrUInt32)sizeof(SZrTypeValueOnStack);
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValueOnStack);
    function->frameSlotLayouts = layouts;
    function->frameSlotLayoutLength = FRAME_SLOTS;
    for (TZrUInt32 index = 0u; index < FRAME_SLOTS; index++) {
        layouts[index].stackSlot = index;
        layouts[index].byteOffset = (FRAME_SLOTS + index) * (TZrUInt32)sizeof(SZrTypeValueOnStack);
        layouts[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[index].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        layouts[index].slotKind = (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        layouts[index].isParameter = index == 0u;
    }
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    TEST_ASSERT_TRUE(ZrCore_Function_HasDirectValueFrameSlotSummary(function));

    callBase = ZrCore_Function_CheckStackAndGc(state, STORAGE_SLOTS + 2u, state->stackTop.valuePointer);
    init_function_callable_value(state, callBase, function);
    write_int_argument_slot(state, callBase, 0u, 73, 0u);
    memset(callBase + 2u, 0xCD, STORAGE_SLOTS * sizeof(*callBase));
    memset(&untouched, 0xCD, sizeof(untouched));
    state->callInfoList = &state->baseCallInfo;
    TEST_ASSERT_NOT_NULL(ZrCore_CallInfo_Extend(state));
    state->stackTop.valuePointer = callBase + 2u;

    TEST_ASSERT_NOT_NULL(ZrCore_Function_PreCallPreparedResolvedVmFunction(
            state, callBase, function, 1u, 1u, ZR_NULL));

    TEST_ASSERT_EQUAL_INT64(73, callBase[1u].value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT64(73, callBase[1u + FRAME_SLOTS].value.value.nativeObject.nativeInt64);
    for (TZrUInt32 slot = 1u; slot < STORAGE_SLOTS; slot++) {
        const SZrTypeValueOnStack *cleared = &callBase[1u + slot];

        if (slot == FRAME_SLOTS) {
            continue;
        }
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(cleared->value.type));
        TEST_ASSERT_EQUAL_UINT64(0u, cleared->value.value.nativeObject.nativeUInt64);
        TEST_ASSERT_FALSE(cleared->value.isGarbageCollectable);
        TEST_ASSERT_TRUE(cleared->value.isNative);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, cleared->value.ownershipKind);
        TEST_ASSERT_NULL(cleared->value.ownershipControl);
        TEST_ASSERT_NULL(cleared->value.ownershipWeakRef);
        TEST_ASSERT_EQUAL_UINT32(0u, cleared->toBeClosedValueOffset);
    }
    TEST_ASSERT_EQUAL_MEMORY(&untouched, &callBase[1u + STORAGE_SLOTS], sizeof(untouched));

    /* The poisoned slot past the frame must not reach a stack scan. */
    ZrCore_Value_ResetAsNull(&callBase[1u + STORAGE_SLOTS].value);
    callBase[1u + STORAGE_SLOTS].toBeClosedValueOffset = 0u;
    ZrTests_Runtime_State_Destroy(state);
}

// 栈扩容后新露出的入口局部槽来自非零内存，预调用必须主动归零。
/* Give every slot a packed copy after the dense slots, as the compiler does for plain functions. */
static void test_use_packed_value_frame(SZrState *state, SZrFunction *function) {
    TZrUInt32 slotCount = function->stackSize;
    SZrFunctionFrameSlotLayout *slots = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global, sizeof(*slots) * slotCount, ZR_MEMORY_NATIVE_TYPE_FUNCTION);

    TEST_ASSERT_NOT_NULL(slots);
    memset(slots, 0, sizeof(*slots) * slotCount);
    for (TZrUInt32 index = 0u; index < slotCount; index++) {
        slots[index].stackSlot = index;
        slots[index].byteOffset = (TZrUInt32)((slotCount + index) * sizeof(SZrTypeValueOnStack));
        slots[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        slots[index].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        slots[index].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        slots[index].isParameter = (TZrBool)(index < function->parameterCount);
    }
    function->frameByteSize = (TZrUInt32)(2u * slotCount * sizeof(SZrTypeValueOnStack));
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValueOnStack);
    function->frameSlotLayouts = slots;
    function->frameSlotLayoutLength = slotCount;
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    TEST_ASSERT_TRUE(ZrCore_Function_HasDirectValueFrameSlotSummary(function));
}

static TZrInstruction test_instruction(EZrInstructionCode opcode,
                                       TZrUInt16 operandExtra,
                                       TZrUInt16 operand0,
                                       TZrUInt16 operand1) {
    TZrInstruction instruction;

    memset(&instruction, 0, sizeof(instruction));
    instruction.instruction.operationCode = (TZrUInt16)opcode;
    instruction.instruction.operandExtra = operandExtra;
    instruction.instruction.operand.operand1[0] = operand0;
    instruction.instruction.operand.operand1[1] = operand1;
    return instruction;
}

static SZrFunction *test_new_packed_function(SZrState *state,
                                             const TZrInstruction *instructions,
                                             TZrUInt32 instructionCount,
                                             TZrUInt32 stackSize,
                                             TZrUInt16 parameterCount) {
    SZrFunction *function = ZrCore_Function_New(state);

    TEST_ASSERT_NOT_NULL(function);
    function->instructionsList = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(
            state->global, sizeof(*instructions) * instructionCount, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(function->instructionsList);
    memcpy(function->instructionsList, instructions, sizeof(*instructions) * instructionCount);
    function->instructionsLength = instructionCount;
    function->stackSize = stackSize;
    function->parameterCount = parameterCount;
    test_use_packed_value_frame(state, function);
    return function;
}

static const SZrTypeValue *g_observed_owner;
static TZrUInt32 g_owner_count_after_call;

static TZrInt64 test_observe_owner_count(SZrState *state) {
    ZR_UNUSED_PARAMETER(state);
    g_owner_count_after_call = g_observed_owner->ownershipControl->strongRefCount;
    return 0;
}

/* The callee returns its argument. An owner in the caller's dense slot must be gone when the call
 * returns, not only when the caller's frame ends, so the caller then calls a native observer. */
static void test_function_call_packed_frames_pass_arguments_and_release_dense_owners(void) {
    const TZrInstruction returnArgument = test_instruction(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 0u, 0u);
    const TZrInstruction calls[] = {
            test_instruction(ZR_INSTRUCTION_ENUM(FUNCTION_CALL), 0u, 0u, 1u),
            test_instruction(ZR_INSTRUCTION_ENUM(FUNCTION_CALL), 2u, 2u, 0u),
    };
    enum { PACKED_CALLER_SLOTS = 3, PACKED_FRAME_SLOTS = 2 * PACKED_CALLER_SLOTS };

    for (TZrUInt32 round = 0u; round < 3u; round++) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        SZrFunction *callee;
        SZrFunction *caller;
        SZrCallInfo *callInfo;
        SZrTypeValue plain;
        SZrTypeValue keeper;
        SZrObject *object;
        TZrStackValuePointer frame;
        TZrBool withOwner = (TZrBool)(round == 2u);

        TEST_ASSERT_NOT_NULL(state);
        callee = test_new_packed_function(state, &returnArgument, 1u, 2u, 1u);
        caller = test_new_packed_function(state, calls, withOwner ? 2u : 1u, PACKED_CALLER_SLOTS, 0u);
        object = ZrCore_Object_New(state, ZR_NULL);
        TEST_ASSERT_NOT_NULL(object);
        ZrCore_Object_Init(state, object);

        frame = ZrCore_Function_CheckStackAndGc(state, 32u, state->stackTop.valuePointer);
        TEST_ASSERT_NOT_NULL(frame);
        ZrCore_Value_InitAsRawObject(state, &frame->value, ZR_CAST_RAW_OBJECT_AS_SUPER(caller));
        frame->value.type = ZR_VALUE_TYPE_FUNCTION;
        frame++;
        state->stackTop.valuePointer = frame + PACKED_FRAME_SLOTS;
        callInfo = ZrCore_CallInfo_Extend(state);
        TEST_ASSERT_NOT_NULL(callInfo);
        ZrCore_CallInfo_EntryNativeInit(state, callInfo, state->stackBase, state->stackTop, state->callInfoList);
        callInfo->functionBase.valuePointer = frame - 1;
        callInfo->functionTop.valuePointer = frame + PACKED_FRAME_SLOTS;
        callInfo->context.context.programCounter = caller->instructionsList;
        callInfo->callStatus = ZR_CALL_STATUS_CREATE_FRAME;
        callInfo->expectedReturnCount = 1u;
        state->callInfoList = callInfo;
        /* The direct entry only reuses an existing record. */
        TEST_ASSERT_NOT_NULL(ZrCore_CallInfo_Extend(state));
        state->threadStatus = ZR_THREAD_STATUS_FINE;
        for (TZrUInt32 slot = 0u; slot < PACKED_FRAME_SLOTS; slot++) {
            ZrCore_Value_ResetAsNull(&frame[slot].value);
        }
        ZrCore_Value_InitAsRawObject(
                state, &frame[PACKED_CALLER_SLOTS].value, ZR_CAST_RAW_OBJECT_AS_SUPER(callee));
        frame[PACKED_CALLER_SLOTS].value.type = ZR_VALUE_TYPE_FUNCTION;
        ZrCore_Value_InitAsRawObject(state, &plain, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
        ZrCore_Value_ResetAsNull(&keeper);
        if (round == 0u) {
            ZrCore_Value_InitAsInt(state, &frame[PACKED_CALLER_SLOTS + 1].value, 41);
        } else {
            frame[PACKED_CALLER_SLOTS + 1].value = plain;
        }
        if (withOwner) {
            TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &keeper, &plain));
            ZrCore_Value_Copy(state, &frame[1].value, &keeper);
            TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_SHARED, frame[1].value.ownershipKind);
            TEST_ASSERT_EQUAL_UINT32(2u, keeper.ownershipControl->strongRefCount);
            SZrClosureNative *observer = ZrCore_ClosureNative_New(state, 0u);
            TEST_ASSERT_NOT_NULL(observer);
            observer->nativeFunction = test_observe_owner_count;
            ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(observer));
            ZrCore_Value_InitAsRawObject(
                    state, &frame[PACKED_CALLER_SLOTS + 2].value, ZR_CAST_RAW_OBJECT_AS_SUPER(observer));
            frame[PACKED_CALLER_SLOTS + 2].value.type = ZR_VALUE_TYPE_CLOSURE;
            frame[PACKED_CALLER_SLOTS + 2].value.isNative = ZR_TRUE;
            g_observed_owner = &keeper;
            g_owner_count_after_call = 0u;
        }

        ZrCore_Execute(state, callInfo);

        TEST_ASSERT_EQUAL_INT(ZR_THREAD_STATUS_FINE, state->threadStatus);
        if (round == 0u) {
            TEST_ASSERT_EQUAL_INT64(41, frame[PACKED_CALLER_SLOTS].value.value.nativeObject.nativeInt64);
        } else {
            TEST_ASSERT_EQUAL_PTR(object, frame[PACKED_CALLER_SLOTS].value.value.object);
        }
        if (withOwner) {
            TEST_ASSERT_EQUAL_UINT32(1u, g_owner_count_after_call);
            TEST_ASSERT_EQUAL_UINT32(1u, keeper.ownershipControl->strongRefCount);
            g_observed_owner = ZR_NULL;
            ZrCore_Ownership_ReleaseValue(state, &keeper);
        }
        ZrTests_Runtime_State_Destroy(state);
    }
}

static void test_precall_growth_clears_newly_exposed_entry_local_slots_with_dirty_allocator(void) {
    TestDirtyAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_dirty_allocator(&allocatorContext);
    SZrFunction *function;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrCallInfo *callInfo;
    const TZrUInt32 localSlots[] = {1u, 2u, 3u};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 4;
    function->parameterCount = 1;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));

    callBase = state->stackTail.valuePointer - 2;
    TEST_ASSERT_TRUE(callBase >= state->stackBase.valuePointer);
    callableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(callableValue);

    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    ZrCore_Value_InitAsInt(state, &callBase[1].value, 77);
    callBase[1].toBeClosedValueOffset = 55u;

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, callableValue, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, allocatorContext.moveCount);
    TEST_ASSERT_EQUAL_UINT32(5u, function->vmEntryClearStackSizePlusOne);
    TEST_ASSERT_EQUAL_INT64(77,
                            ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1)->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(55u, (callInfo->functionBase.valuePointer + 1)->toBeClosedValueOffset);

    for (TZrSize index = 1; index < function->stackSize; index++) {
        SZrTypeValueOnStack *slot = callInfo->functionBase.valuePointer + 1 + index;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u,
                                         slot->toBeClosedValueOffset,
                                         "growth path must clear stale to-be-closed metadata for activated locals");
        TEST_ASSERT_TRUE_MESSAGE(ZR_VALUE_IS_TYPE_NULL(slot->value.type),
                                 "growth path must reset newly exposed entry locals to null");
    }

    ZrCore_GlobalState_Free(state->global);
}

// 零捕获闭包缓存需跨多次栈搬迁保持身份，不能持有扩容前的函数槽地址。
static void test_precall_growth_reuses_cached_zero_capture_closure_across_repeated_growths_with_dirty_allocator(void) {
    TestDirtyAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_dirty_allocator(&allocatorContext);
    SZrFunction *function;
    TZrStackValuePointer firstCallBase;
    TZrStackValuePointer secondCallBase;
    SZrTypeValue *firstCallableValue;
    SZrTypeValue *secondCallableValue;
    SZrTypeValue *firstPreparedCallable;
    SZrTypeValue *secondPreparedCallable;
    SZrCallInfo *firstCallInfo;
    SZrCallInfo *secondCallInfo;
    TZrUInt32 previousMoveCount;
    const TZrUInt32 localSlots[] = {1u, 2u, 3u};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 4;
    function->parameterCount = 1;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));

    firstCallBase = state->stackTail.valuePointer - 2;
    TEST_ASSERT_TRUE(firstCallBase >= state->stackBase.valuePointer);
    firstCallableValue = init_function_callable_value(state, firstCallBase, function);
    write_int_argument_slot(state, firstCallBase, 0, 77, 55u);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = firstCallBase + 2;
    firstCallInfo = ZrCore_Function_PreCallKnownValue(state, firstCallBase, firstCallableValue, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(firstCallInfo);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, allocatorContext.moveCount);
    TEST_ASSERT_NOT_NULL(function->cachedStatelessClosure);
    firstPreparedCallable = ZrCore_Stack_GetValue(firstCallInfo->functionBase.valuePointer);
    TEST_ASSERT_NOT_NULL(firstPreparedCallable);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, firstPreparedCallable->type);
    TEST_ASSERT_FALSE(firstPreparedCallable->isNative);
    TEST_ASSERT_EQUAL_PTR(function->cachedStatelessClosure,
                          ZR_CAST_VM_CLOSURE(state, firstPreparedCallable->value.object));
    assert_int_argument_slot(firstCallInfo->functionBase.valuePointer,
                             0,
                             77,
                             55u,
                             "first growth must preserve the explicit argument value",
                             "first growth must preserve the explicit argument metadata");
    assert_reset_frame_slots(firstCallInfo->functionBase.valuePointer,
                             1,
                             function->stackSize,
                             "first growth must clear stale to-be-closed metadata past the explicit argument",
                             "first growth must reset newly exposed entry locals past the explicit argument");

    previousMoveCount = allocatorContext.moveCount;
    secondCallBase = state->stackTail.valuePointer - 2;
    TEST_ASSERT_TRUE(secondCallBase >= state->stackBase.valuePointer);
    secondCallableValue = init_function_callable_value(state, secondCallBase, function);
    write_int_argument_slot(state, secondCallBase, 0, 88, 66u);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = secondCallBase + 2;
    secondCallInfo = ZrCore_Function_PreCallKnownValue(state, secondCallBase, secondCallableValue, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(secondCallInfo);
    TEST_ASSERT_GREATER_THAN_UINT32(previousMoveCount, allocatorContext.moveCount);
    secondPreparedCallable = ZrCore_Stack_GetValue(secondCallInfo->functionBase.valuePointer);
    TEST_ASSERT_NOT_NULL(secondPreparedCallable);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, secondPreparedCallable->type);
    TEST_ASSERT_FALSE(secondPreparedCallable->isNative);
    TEST_ASSERT_EQUAL_PTR(function->cachedStatelessClosure,
                          ZR_CAST_VM_CLOSURE(state, secondPreparedCallable->value.object));
    assert_int_argument_slot(secondCallInfo->functionBase.valuePointer,
                             0,
                             88,
                             66u,
                             "cached-closure growth must preserve the explicit argument value",
                             "cached-closure growth must preserve the explicit argument metadata");
    assert_reset_frame_slots(secondCallInfo->functionBase.valuePointer,
                             1,
                             function->stackSize,
                             "cached-closure growth must clear stale to-be-closed metadata past the explicit argument",
                             "cached-closure growth must reset newly exposed entry locals past the explicit argument");

    ZrCore_GlobalState_Free(state->global);
}

// 已有 VM 闭包应保留其身份；新露出的局部槽仍须在搬迁后独立清理。
static void test_precall_growth_with_existing_vm_closure_clears_newly_exposed_entry_local_slots_with_dirty_allocator(void) {
    TestDirtyAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_dirty_allocator(&allocatorContext);
    SZrFunction *function;
    SZrClosure *closure;
    TZrStackValuePointer callBase;
    SZrTypeValue *callableValue;
    SZrTypeValue *preparedCallable;
    SZrCallInfo *callInfo;
    const TZrUInt32 localSlots[] = {1u, 2u, 3u};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    closure = ZrCore_Closure_New(state, 0);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(closure);
    function->stackSize = 4;
    function->parameterCount = 1;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));
    closure->function = function;

    callBase = state->stackTail.valuePointer - 2;
    TEST_ASSERT_TRUE(callBase >= state->stackBase.valuePointer);
    callableValue = init_vm_closure_callable_value(state, callBase, closure);
    write_int_argument_slot(state, callBase, 0, 177, 155u);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 2;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, callableValue, 1, ZR_NULL);

    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, allocatorContext.moveCount);
    preparedCallable = ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer);
    TEST_ASSERT_NOT_NULL(preparedCallable);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, preparedCallable->type);
    TEST_ASSERT_FALSE(preparedCallable->isNative);
    TEST_ASSERT_EQUAL_PTR(closure, ZR_CAST_VM_CLOSURE(state, preparedCallable->value.object));
    TEST_ASSERT_NULL_MESSAGE(function->cachedStatelessClosure,
                             "existing VM closure growth must not backfill the stateless function cache");
    assert_int_argument_slot(callInfo->functionBase.valuePointer,
                             0,
                             177,
                             155u,
                             "existing VM closure growth must preserve the explicit argument value",
                             "existing VM closure growth must preserve the explicit argument metadata");
    assert_reset_frame_slots(callInfo->functionBase.valuePointer,
                             1,
                             function->stackSize,
                             "existing VM closure growth must clear stale to-be-closed metadata past the explicit argument",
                             "existing VM closure growth must reset newly exposed entry locals past the explicit argument");

    ZrCore_GlobalState_Free(state->global);
}

// 多实参跨重复搬迁后保持原顺序和值，清理范围只能从实参末尾开始。
static void test_resolved_vm_precall_preserves_multiple_explicit_arguments_across_repeated_growth_with_dirty_allocator(void) {
    TestDirtyAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_dirty_allocator(&allocatorContext);
    SZrFunction *function;
    const TZrUInt32 localSlots[] = {2u, 3u, 4u};
    const TZrInt64 argumentValues[2][2] = {{770, 880}, {771, 881}};
    const TZrUInt32 argumentOffsets[2][2] = {{55u, 66u}, {56u, 67u}};

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 5;
    function->parameterCount = 2;
    assign_entry_local_metadata(state, function, localSlots, ZR_ARRAY_COUNT(localSlots));

    for (TZrSize pass = 0; pass < 2; pass++) {
        TZrStackValuePointer callBase = state->stackTail.valuePointer - 3;
        SZrTypeValue *preparedCallable;
        SZrCallInfo *callInfo;
        TZrUInt32 previousMoveCount = allocatorContext.moveCount;
        SZrRawObject *expectedCallableObject = ZR_CAST_RAW_OBJECT_AS_SUPER(function);

        TEST_ASSERT_TRUE(callBase >= state->stackBase.valuePointer);
        init_function_callable_value(state, callBase, function);
        write_int_argument_slot(state, callBase, 0, argumentValues[pass][0], argumentOffsets[pass][0]);
        write_int_argument_slot(state, callBase, 1, argumentValues[pass][1], argumentOffsets[pass][1]);

        state->callInfoList = &state->baseCallInfo;
        state->stackTop.valuePointer = callBase + 3;
        callInfo = ZrCore_Function_PreCallResolvedVmFunction(state, callBase, function, 2, 1, ZR_NULL);

        TEST_ASSERT_NOT_NULL(callInfo);
        TEST_ASSERT_GREATER_THAN_UINT32(previousMoveCount, allocatorContext.moveCount);
        TEST_ASSERT_EQUAL_UINT32(6u, function->vmEntryClearStackSizePlusOne);
        preparedCallable = ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer);
        TEST_ASSERT_NOT_NULL(preparedCallable);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, preparedCallable->type);
        TEST_ASSERT_FALSE(preparedCallable->isNative);
        TEST_ASSERT_EQUAL_PTR(expectedCallableObject, preparedCallable->value.object);
        assert_int_argument_slot(callInfo->functionBase.valuePointer,
                                 0,
                                 argumentValues[pass][0],
                                 argumentOffsets[pass][0],
                                 "resolved vm growth must preserve the first explicit argument value",
                                 "resolved vm growth must preserve the first explicit argument metadata");
        assert_int_argument_slot(callInfo->functionBase.valuePointer,
                                 1,
                                 argumentValues[pass][1],
                                 argumentOffsets[pass][1],
                                 "resolved vm growth must preserve the second explicit argument value",
                                 "resolved vm growth must preserve the second explicit argument metadata");
        assert_reset_frame_slots(callInfo->functionBase.valuePointer,
                                 2,
                                 function->stackSize,
                                 "resolved vm growth must clear stale to-be-closed metadata past explicit arguments",
                                 "resolved vm growth must reset newly exposed entry locals past explicit arguments");
    }

    ZrCore_GlobalState_Free(state->global);
}

/* A reset can reuse bytes from a packed frame as native scratch roots. */
static void test_reset_thread_initializes_native_reserved_roots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TZrStackValuePointer reservedEnd;

    TEST_ASSERT_NOT_NULL(state);
    reservedEnd = state->stackBase.valuePointer + 1 + ZR_STACK_NATIVE_CALL_RESERVED_MIN;
    TEST_ASSERT_TRUE(reservedEnd <= state->stackTail.valuePointer);
    /* Retired byte frames need not contain valid tagged values at slot boundaries. */
    memset(state->stackBase.valuePointer + 1, 0xa5,
           ZR_STACK_NATIVE_CALL_RESERVED_MIN * sizeof(SZrTypeValueOnStack));
    TEST_ASSERT_EQUAL_INT(ZR_THREAD_STATUS_FINE,
                          ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE));
    TEST_ASSERT_EQUAL_PTR(reservedEnd, state->callInfoList->functionTop.valuePointer);
    for (TZrStackValuePointer slot = state->stackTop.valuePointer; slot < reservedEnd; ++slot) {
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, slot->value.type);
        TEST_ASSERT_FALSE(slot->value.isGarbageCollectable);
        TEST_ASSERT_TRUE(slot->value.isNative);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, slot->value.ownershipKind);
        TEST_ASSERT_NULL(slot->value.ownershipControl);
        TEST_ASSERT_NULL(slot->value.ownershipWeakRef);
        TEST_ASSERT_EQUAL_UINT32(0u, slot->toBeClosedValueOffset);
    }
    /* A host call above functionTop exposes the entire reserved gap to GC. */
    state->stackTop.valuePointer = reservedEnd;
    ZrCore_GarbageCollector_GcFull(state, ZR_FALSE);
    ZrTests_Runtime_State_Destroy(state);
}

typedef enum TestBorrowedPrecallVariant {
    TEST_BORROWED_PRECALL_GENERIC,
    TEST_BORROWED_PRECALL_KNOWN_VALUE,
    TEST_BORROWED_PRECALL_KNOWN_VM,
    TEST_BORROWED_PRECALL_ARGUMENT_SOURCE,
    TEST_BORROWED_PRECALL_RECEIVER_SOURCE,
    TEST_BORROWED_PRECALL_RESOLVED,
    TEST_BORROWED_PRECALL_PREPARED,
    TEST_BORROWED_PRECALL_PREPARED_ARGUMENT_SOURCE,
    TEST_BORROWED_PRECALL_STEADY_STATE_FALLBACK
} TestBorrowedPrecallVariant;

typedef struct TestBorrowedPrecall {
    TestBorrowedPrecallVariant variant;
    SZrFunction *function;
    TZrStackValuePointer callBase;
    TZrStackValuePointer sourceFrameBase;
    TZrBool returnedNormally;
} TestBorrowedPrecall;

/* A boxed/untyped call window cannot supply the frame place required by a
 * borrowed struct receiver. Every public VM precall entry must propagate it. */
static void invoke_borrowed_precall(SZrState *state, TZrPtr arguments) {
    TestBorrowedPrecall *call = (TestBorrowedPrecall *)arguments;
    SZrTypeValue *callable = ZrCore_Stack_GetValue(call->callBase);

    switch (call->variant) {
        case TEST_BORROWED_PRECALL_GENERIC:
            (void)ZrCore_Function_PreCall(state, call->callBase, 1u, ZR_NULL);
            break;
        case TEST_BORROWED_PRECALL_KNOWN_VALUE:
            (void)ZrCore_Function_PreCallKnownValue(state, call->callBase, callable, 1u, ZR_NULL);
            break;
        case TEST_BORROWED_PRECALL_KNOWN_VM:
            (void)ZrCore_Function_PreCallKnownVmValue(state, call->callBase, callable, 1u, ZR_NULL);
            break;
        case TEST_BORROWED_PRECALL_ARGUMENT_SOURCE:
            (void)ZrCore_Function_PreCallKnownVmValueWithArgumentSource(
                    state, call->callBase, callable, 1u, ZR_NULL, call->sourceFrameBase, 0u);
            break;
        case TEST_BORROWED_PRECALL_RECEIVER_SOURCE:
            (void)ZrCore_Function_PreCallKnownVmValueWithReceiverSource(
                    state, call->callBase, callable, 1u, ZR_NULL, call->sourceFrameBase, 0u);
            break;
        case TEST_BORROWED_PRECALL_RESOLVED:
            (void)ZrCore_Function_PreCallResolvedVmFunction(
                    state, call->callBase, call->function, 1u, 1u, ZR_NULL);
            break;
        case TEST_BORROWED_PRECALL_PREPARED:
            (void)ZrCore_Function_PreCallPreparedResolvedVmFunction(
                    state, call->callBase, call->function, 1u, 1u, ZR_NULL);
            break;
        case TEST_BORROWED_PRECALL_PREPARED_ARGUMENT_SOURCE:
            (void)ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
                    state, call->callBase, call->function, 1u, 1u, ZR_NULL, call->sourceFrameBase, 0u);
            break;
        case TEST_BORROWED_PRECALL_STEADY_STATE_FALLBACK:
            if (ZrCore_Function_TryPreCallPreparedResolvedVmFunctionExactArgsSteadyState(
                        state, call->callBase, call->function, 1u, 1u, ZR_NULL) == ZR_NULL) {
                (void)ZrCore_Function_PreCallPreparedResolvedVmFunction(
                        state, call->callBase, call->function, 1u, 1u, ZR_NULL);
            }
            break;
    }
    call->returnedNormally = ZR_TRUE;
}

static void assert_borrowed_precall_fails_closed(TestBorrowedPrecallVariant variant) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrFunctionFrameSlotLayout *layout;
    TestBorrowedPrecall call = {0};
    SZrTypeValue messageKey;
    const SZrTypeValue *message;
    EZrThreadStatus status;

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->stackSize = 2u;
    function->parameterCount = 1u;
    assign_owned_instructions(state, function, 1u)[0].instruction.operationCode =
            ZR_INSTRUCTION_ENUM(FUNCTION_RETURN);
    layout = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global, sizeof(*layout), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layout);
    memset(layout, 0, sizeof(*layout));
    layout->stackSlot = 0u;
    layout->byteOffset = 2u * (TZrUInt32)sizeof(SZrTypeValueOnStack);
    layout->byteSize = (TZrUInt32)sizeof(TZrUInt64);
    layout->byteAlign = (TZrUInt32)_Alignof(SZrFunctionFrameBorrowedAliasBinding);
    layout->slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layout->isParameter = 1u;
    layout->reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS;
    function->frameSlotLayouts = layout;
    function->frameSlotLayoutLength = 1u;
    function->frameByteSize = layout->byteOffset + (TZrUInt32)sizeof(SZrFunctionFrameBorrowedAliasBinding);
    function->frameByteAlign = layout->byteAlign;

    call.variant = variant;
    call.function = function;
    call.callBase = ZrCore_Function_CheckStackAndGc(
            state, 4u + ZrCore_Function_GetFrameStorageSlotCount(function), state->stackTop.valuePointer);
    TEST_ASSERT_NOT_NULL(call.callBase);
    init_function_callable_value(state, call.callBase, function);
    write_int_argument_slot(state, call.callBase, 0u, 42, 0u);
    state->stackTop.valuePointer = call.callBase + 2u;
    function->functionName = ZrCore_String_CreateFromNative(state, "borrowed_accessor_probe");
    TEST_ASSERT_NOT_NULL(function->functionName);
    call.sourceFrameBase = state->baseCallInfo.functionBase.valuePointer + 1u;

    status = ZrCore_Exception_TryRun(state, invoke_borrowed_precall, &call);
    TEST_ASSERT_EQUAL_INT(ZR_THREAD_STATUS_RUNTIME_ERROR, status);
    TEST_ASSERT_FALSE(call.returnedNormally);
    TEST_ASSERT_EQUAL_PTR(&state->baseCallInfo, state->callInfoList);
    TEST_ASSERT_TRUE(state->hasCurrentException);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, state->currentException.type);
    ZrCore_Value_InitAsRawObject(state, &messageKey,
            ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_String_CreateFromNative(state, "message")));
    message = ZrCore_Object_GetValue(state, (SZrObject *)state->currentException.value.object, &messageKey);
    TEST_ASSERT_NOT_NULL(message);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, message->type);
    TEST_ASSERT_NOT_NULL(strstr(ZrCore_String_GetNativeString((SZrString *)message->value.object),
                              "failed to bind inline receiver/parameters for 'borrowed_accessor_probe'"));
    ZrTests_Runtime_State_Destroy(state);
}

static void test_generic_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_GENERIC);
}
static void test_known_value_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_KNOWN_VALUE);
}
static void test_known_vm_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_KNOWN_VM);
}
static void test_argument_source_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_ARGUMENT_SOURCE);
}
static void test_receiver_source_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_RECEIVER_SOURCE);
}
static void test_resolved_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_RESOLVED);
}
static void test_prepared_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_PREPARED);
}
static void test_prepared_argument_source_precall_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_PREPARED_ARGUMENT_SOURCE);
}
static void test_precall_steady_state_fallback_rejects_unbound_borrowed_receiver(void) {
    assert_borrowed_precall_fails_closed(TEST_BORROWED_PRECALL_STEADY_STATE_FALLBACK);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_reset_thread_initializes_native_reserved_roots);

    RUN_TEST(test_call_info_frame_storage_cache_uses_legacy_padding);
    RUN_TEST(test_precall_clears_reused_frame_slot_metadata);
    RUN_TEST(test_resolved_vm_precall_clears_reused_frame_slot_metadata_with_explicit_argument_count);
    RUN_TEST(test_resolved_vm_precall_keeps_transient_temp_slots_intact_when_no_entry_locals_need_null_reset);
    RUN_TEST(test_resolved_vm_precall_clears_logical_temps_when_typed_frame_layout_is_present);
    RUN_TEST(test_resolved_vm_precall_exact_args_cached_path_reinitializes_dirty_reused_call_info);
    RUN_TEST(test_prepared_resolved_vm_precall_exact_args_cached_path_reinitializes_dirty_reused_call_info);
    RUN_TEST(test_prepared_resolved_vm_precall_try_exact_args_steady_state_hits_on_cached_path);
    RUN_TEST(test_resolved_vm_precall_reserves_byte_frame_storage_beyond_logical_slots);
    RUN_TEST(test_resolved_vm_precall_reserves_generated_temp_slots_beyond_declared_stack_size);
    RUN_TEST(test_generated_frame_slot_count_summary_is_finalize_only_and_refreshable);
    RUN_TEST(test_frame_gc_visitor_includes_value_layout_slots);
    RUN_TEST(test_prepared_resolved_vm_precall_reserves_byte_frame_storage_after_fast_probe_fallback);
    RUN_TEST(test_packed_direct_prepared_precall_clears_and_initializes_complete_frame);
    RUN_TEST(test_packed_direct_prepared_precall_clears_frames_longer_than_one_block);
    RUN_TEST(test_function_call_packed_frames_pass_arguments_and_release_dense_owners);
    RUN_TEST(test_precall_growth_clears_newly_exposed_entry_local_slots_with_dirty_allocator);
    RUN_TEST(test_precall_growth_reuses_cached_zero_capture_closure_across_repeated_growths_with_dirty_allocator);
    RUN_TEST(test_precall_growth_with_existing_vm_closure_clears_newly_exposed_entry_local_slots_with_dirty_allocator);
    RUN_TEST(test_resolved_vm_precall_preserves_multiple_explicit_arguments_across_repeated_growth_with_dirty_allocator);
    RUN_TEST(test_generic_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_known_value_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_known_vm_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_argument_source_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_receiver_source_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_resolved_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_prepared_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_prepared_argument_source_precall_rejects_unbound_borrowed_receiver);
    RUN_TEST(test_precall_steady_state_fallback_rejects_unbound_borrowed_receiver);

    return UNITY_END();
}
