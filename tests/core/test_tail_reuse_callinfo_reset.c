#include "unity.h"

#include <string.h>

#include "tests/harness/runtime_support.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "zr_vm_core/constant_reference.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/type_layout.h"
#include "zr_vm_core/value.h"

void setUp(void) {}

void tearDown(void) {}

// 函数对象析构会接管指令内存，夹具按运行时分配器创建一条可追踪的入口指令。
static TZrInstruction *test_tail_reuse_assign_owned_instructions(SZrState *state,
                                                                 SZrFunction *function) {
    TZrInstruction *instructions;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(function);
    instructions = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(TZrInstruction),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(instructions);
    ZrCore_Memory_RawSet(instructions, 0, sizeof(TZrInstruction));
    function->instructionsList = instructions;
    function->instructionsLength = 1u;
    return instructions;
}

// 内联槽析构读取编译期原型元数据；测试按生产二进制布局提供最小结构体字段描述。
static TZrUInt32 test_tail_reuse_write_compiled_prototype_data(TZrByte *buffer,
                                                               TZrUInt32 bufferSize,
                                                               const SZrCompiledPrototypeInfo *prototype,
                                                               const SZrCompiledMemberInfo *members,
                                                               TZrUInt32 memberCount) {
    TZrUInt32 prototypeCount = 1u;
    TZrUInt32 cursor = 0u;
    TZrUInt32 memberBytes = sizeof(SZrCompiledMemberInfo) * memberCount;

    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_NOT_NULL(prototype);
    TEST_ASSERT_TRUE(bufferSize >= sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + memberBytes);

    memcpy(buffer + cursor, &prototypeCount, sizeof(prototypeCount));
    cursor += (TZrUInt32)sizeof(prototypeCount);
    memcpy(buffer + cursor, prototype, sizeof(*prototype));
    cursor += (TZrUInt32)sizeof(*prototype);
    if (memberBytes > 0u) {
        TEST_ASSERT_NOT_NULL(members);
        memcpy(buffer + cursor, members, memberBytes);
        cursor += memberBytes;
    }

    return cursor;
}

// 为当前调用帧安装含托管值的内联槽，使尾调用复用路径必须先执行旧帧析构。
static void test_tail_reuse_install_managed_inline_frame_metadata(SZrState *state,
                                                                  SZrFunction *function,
                                                                  TZrUInt32 stackSlot,
                                                                  TZrUInt32 byteOffset) {
    SZrFunctionFrameSlotLayout *layouts;
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    TZrUInt32 prototypeDataLength =
            (TZrUInt32)(sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo));
    TZrByte *prototypeData;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(function);

    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);

    layouts[0].stackSlot = stackSlot;
    layouts[0].byteOffset = byteOffset;
    layouts[0].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    layouts[0].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    layouts[0].typeLayoutId = 0u;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[0].isParameter = ZR_FALSE;
    layouts[0].reserved0 = 0u;

    memset(&prototype, 0, sizeof(prototype));
    prototype.type = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
    prototype.membersCount = 1u;
    prototype.layoutByteSize = (TZrUInt32)sizeof(SZrTypeValue);
    prototype.layoutByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);

    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);
    member.ownershipQualifier = 1u;

    prototypeData = (TZrByte *)ZrCore_Memory_RawMallocWithType(
            state->global,
            prototypeDataLength,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(prototypeData);

    function->frameSlotLayouts = layouts;
    function->frameSlotLayoutLength = 1u;
    function->frameByteSize = byteOffset + (TZrUInt32)sizeof(SZrTypeValue);
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    function->prototypeData = prototypeData;
    function->prototypeDataLength = test_tail_reuse_write_compiled_prototype_data(
            prototypeData,
            prototypeDataLength,
            &prototype,
            &member,
            1u);
    function->prototypeCount = 1u;
}

// 尾调用复用同一 CallInfo 时，调试陷阱、yield 传输范围及栈容量缓存不可泄漏给被调函数。
static void test_tail_reuse_reinitializes_reused_callinfo_state(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *currentFunction;
    SZrFunction *nextFunction;
    TZrInstruction *nextInstructions;
    TZrStackValuePointer callBase;
    TZrStackValuePointer tailCallableSlot;
    SZrTypeValue *currentCallableValue;
    SZrTypeValue *tailCallableValue;
    SZrTypeValue *preparedCallableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    currentFunction = ZrCore_Function_New(state);
    nextFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(currentFunction);
    TEST_ASSERT_NOT_NULL(nextFunction);

    test_tail_reuse_assign_owned_instructions(state, currentFunction);
    currentFunction->stackSize = 4;
    currentFunction->parameterCount = 0;

    nextInstructions = test_tail_reuse_assign_owned_instructions(state, nextFunction);
    nextFunction->stackSize = 2;
    nextFunction->parameterCount = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + currentFunction->stackSize, callBase);
    currentCallableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(currentCallableValue);

    ZrCore_Value_InitAsRawObject(state, currentCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(currentFunction));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, currentCallableValue->type);
    TEST_ASSERT_FALSE(currentCallableValue->isNative);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, currentCallableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(currentFunction->stackSize + 1u,
                             ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(callInfo));

    tailCallableSlot = callInfo->functionBase.valuePointer + 1;
    tailCallableValue = ZrCore_Stack_GetValue(tailCallableSlot);
    TEST_ASSERT_NOT_NULL(tailCallableValue);

    ZrCore_Value_InitAsRawObject(state, tailCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(nextFunction));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, tailCallableValue->type);
    TEST_ASSERT_FALSE(tailCallableValue->isNative);

    state->stackTop.valuePointer = tailCallableSlot + 1;
    callInfo->callStatus = ZR_CALL_STATUS_TAIL_CALL;
    callInfo->context.context.trap = ZR_DEBUG_HOOK_MASK_LINE;
    callInfo->yieldContext.transferStart = 7u;
    callInfo->yieldContext.transferCount = 3u;
    state->debugHookSignal = ZR_DEBUG_SIGNAL_NONE;

    TEST_ASSERT_TRUE(ZrCore_Function_TryReuseTailVmCall(state, callInfo, tailCallableSlot));

    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_PTR(callBase + 1 + nextFunction->stackSize, callInfo->functionTop.valuePointer);
    TEST_ASSERT_EQUAL_UINT32(nextFunction->stackSize + 1u,
                             ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(callInfo));
    TEST_ASSERT_EQUAL_PTR(callInfo->functionTop.valuePointer,
                          ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo));
    TEST_ASSERT_EQUAL_PTR(nextInstructions, callInfo->context.context.programCounter);
    TEST_ASSERT_EQUAL_INT(ZR_DEBUG_SIGNAL_NONE, callInfo->context.context.trap);
    TEST_ASSERT_EQUAL_UINT32(0u, (TZrUInt32)callInfo->context.context.variableArgumentCount);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u,
                                     callInfo->yieldContext.transferStart,
                                     "tail reuse must clear stale transfer start");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u,
                                     callInfo->yieldContext.transferCount,
                                     "tail reuse must clear stale transfer count");
    TEST_ASSERT_TRUE_MESSAGE((callInfo->callStatus & ZR_CALL_STATUS_TAIL_CALL) != 0,
                             "tail reuse must preserve tail-call status");
    TEST_ASSERT_TRUE(callInfo->hasReturnDestination);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->returnDestination);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, state->stackTop.valuePointer);

    preparedCallableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(preparedCallableValue);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, preparedCallableValue->type);
    TEST_ASSERT_FALSE(preparedCallableValue->isNative);
    TEST_ASSERT_NOT_NULL(nextFunction->cachedStatelessClosure);
    TEST_ASSERT_EQUAL_PTR(nextFunction->cachedStatelessClosure,
                          ZR_CAST_VM_CLOSURE(state, preparedCallableValue->value.object));

    ZrTests_Runtime_State_Destroy(state);
}

// 覆盖旧帧存储前应析构内联值，否则尾调用会遗留其托管引用和所有权状态。
static void test_tail_reuse_drops_inline_frame_values_before_reusing_storage(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *currentFunction;
    SZrFunction *nextFunction;
    SZrString *text;
    TZrStackValuePointer callBase;
    TZrStackValuePointer frameBase;
    TZrStackValuePointer tailCallableSlot;
    SZrStackFramePlace inlinePlace;
    SZrTypeValue *currentCallableValue;
    SZrTypeValue *tailCallableValue;
    SZrTypeValue *inlineValue;
    SZrTypeValue retained;
    SZrCallInfo *callInfo;
    TZrUInt32 inlineByteOffset =
            3u * (TZrUInt32)sizeof(SZrTypeValueOnStack) - ZR_ALIGN_SIZE;

    TEST_ASSERT_NOT_NULL(state);

    currentFunction = ZrCore_Function_New(state);
    nextFunction = ZrCore_Function_New(state);
    text = ZrCore_String_CreateFromNative(state, "tail-reuse-inline-drop");
    TEST_ASSERT_NOT_NULL(currentFunction);
    TEST_ASSERT_NOT_NULL(nextFunction);
    TEST_ASSERT_NOT_NULL(text);

    test_tail_reuse_assign_owned_instructions(state, currentFunction);
    currentFunction->stackSize = 4;
    currentFunction->parameterCount = 0;
    test_tail_reuse_install_managed_inline_frame_metadata(state, currentFunction, 2u, inlineByteOffset);

    test_tail_reuse_assign_owned_instructions(state, nextFunction);
    nextFunction->stackSize = 1;
    nextFunction->parameterCount = 0;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(
            state,
            1u + ZrCore_Function_GetFrameStorageSlotCount(currentFunction),
            callBase);
    currentCallableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(currentCallableValue);
    ZrCore_Value_InitAsRawObject(state, currentCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(currentFunction));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, currentCallableValue->type);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, currentCallableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);

    frameBase = callInfo->functionBase.valuePointer + 1;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, currentFunction, frameBase, 2u, &inlinePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_FrameStackSlotIntersectsInlineStruct(currentFunction, frameBase, frameBase + 2));
    TEST_ASSERT_TRUE(ZrCore_Function_FrameStackSlotIntersectsInlineStruct(currentFunction, frameBase, frameBase + 3));

    memset(frameBase + 2, 0xA5, 2u * sizeof(SZrTypeValueOnStack));
    inlineValue = (SZrTypeValue *)inlinePlace.address;
    ZrCore_Value_InitAsRawObject(state, inlineValue, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    inlineValue->type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_ResetAsNull(&retained);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &retained, inlineValue));
    ZrCore_Value_Copy(state, inlineValue, &retained);
    TEST_ASSERT_EQUAL_UINT32(2u, ZrCore_Ownership_GetStrongRefCount(&text->super));

    tailCallableSlot = callInfo->functionBase.valuePointer + 1;
    tailCallableValue = ZrCore_Stack_GetValue(tailCallableSlot);
    TEST_ASSERT_NOT_NULL(tailCallableValue);
    ZrCore_Value_InitAsRawObject(state, tailCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(nextFunction));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, tailCallableValue->type);

    state->stackTop.valuePointer = tailCallableSlot + 1;
    callInfo->callStatus = ZR_CALL_STATUS_TAIL_CALL;
    state->debugHookSignal = ZR_DEBUG_SIGNAL_NONE;

    TEST_ASSERT_TRUE(ZrCore_Function_TryReuseTailVmCall(state, callInfo, tailCallableSlot));

    /* Reuse replaces the old partial-slot payload with dense null slots.
     * Observe its released ownership rather than reading that inactive view. */
    TEST_ASSERT_EQUAL_UINT32(1u, ZrCore_Ownership_GetStrongRefCount(&text->super));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, frameBase[2].value.type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, frameBase[3].value.type);
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_PTR(callBase + 1, state->stackTop.valuePointer);

    ZrCore_Ownership_ReleaseValue(state, &retained);
    ZrTests_Runtime_State_Destroy(state);
}

/* A typed frame keeps values both in dense slots and in frame storage. Reuse has
 * to release each of them once and leave every old slot null. */
static void check_tail_reuse_releases_typed_frame(TZrUInt32 slotCount) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *currentFunction;
    SZrFunction *nextFunction;
    SZrFunctionFrameSlotLayout *layouts;
    SZrString *text;
    TZrStackValuePointer callBase;
    TZrStackValuePointer frameBase;
    SZrTypeValue *callableValue;
    SZrTypeValue plain;
    SZrTypeValue retained;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);
    currentFunction = ZrCore_Function_New(state);
    nextFunction = ZrCore_Function_New(state);
    text = ZrCore_String_CreateFromNative(state, "tail-reuse-typed-frame");
    TEST_ASSERT_NOT_NULL(currentFunction);
    TEST_ASSERT_NOT_NULL(nextFunction);
    TEST_ASSERT_NOT_NULL(text);

    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global, slotCount * sizeof(*layouts), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);
    memset(layouts, 0, slotCount * sizeof(*layouts));
    for (TZrUInt32 index = 0u; index < slotCount; index++) {
        layouts[index].stackSlot = index;
        layouts[index].byteOffset = (slotCount + index) * (TZrUInt32)sizeof(SZrTypeValueOnStack);
        layouts[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        layouts[index].byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
        layouts[index].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    }
    test_tail_reuse_assign_owned_instructions(state, currentFunction);
    currentFunction->stackSize = slotCount;
    currentFunction->parameterCount = 0;
    currentFunction->frameSlotLayouts = layouts;
    currentFunction->frameSlotLayoutLength = slotCount;
    currentFunction->frameByteSize = 2u * slotCount * (TZrUInt32)sizeof(SZrTypeValueOnStack);
    currentFunction->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    ZrCore_Function_FinalizeDirectFrameValueSlots(currentFunction);
    TEST_ASSERT_TRUE(ZrCore_Function_IsDirectFrameValueSlot(currentFunction, slotCount - 1u));

    test_tail_reuse_assign_owned_instructions(state, nextFunction);
    nextFunction->stackSize = 1;
    nextFunction->parameterCount = 0;

    callBase = ZrCore_Function_CheckStackAndGc(
            state,
            1u + ZrCore_Function_GetFrameStorageSlotCount(currentFunction),
            state->stackTop.valuePointer);
    callableValue = ZrCore_Stack_GetValue(callBase);
    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(currentFunction));
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, callableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);

    frameBase = callInfo->functionBase.valuePointer + 1;
    ZrCore_Value_InitAsRawObject(state, &plain, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    plain.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_ResetAsNull(&retained);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &retained, &plain));
    ZrCore_Value_Copy(state, ZrCore_Stack_GetValue(frameBase + slotCount - 1u), &retained);
    ZrCore_Value_Copy(state, ZrCore_Stack_GetValue(frameBase + slotCount), &retained);
    ZrCore_Value_Copy(state, ZrCore_Stack_GetValue(frameBase + 2u * slotCount - 1u), &retained);
    TEST_ASSERT_EQUAL_UINT32(4u, ZrCore_Ownership_GetStrongRefCount(&text->super));

    ZrCore_Value_InitAsRawObject(state, ZrCore_Stack_GetValue(frameBase),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(nextFunction));
    state->stackTop.valuePointer = frameBase + 1;
    callInfo->callStatus = ZR_CALL_STATUS_TAIL_CALL;
    TEST_ASSERT_TRUE(ZrCore_Function_TryReuseTailVmCall(state, callInfo, frameBase));

    frameBase = callInfo->functionBase.valuePointer + 1;
    TEST_ASSERT_EQUAL_UINT32(1u, ZrCore_Ownership_GetStrongRefCount(&text->super));
    for (TZrUInt32 index = 0u; index < 2u * slotCount; index++) {
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, frameBase[index].value.type);
    }

    ZrCore_Ownership_ReleaseValue(state, &retained);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_tail_reuse_releases_typed_frame_values_once(void) {
    check_tail_reuse_releases_typed_frame(4u);
    check_tail_reuse_releases_typed_frame(64u);
}

/* Frames past the reuse bitmap take the per-slot path. */
static void test_tail_reuse_releases_large_typed_frame_values_once(void) {
    check_tail_reuse_releases_typed_frame(300u);
}

// 已存在的零捕获闭包仍有独立对象身份；复用帧不能把它替换成函数缓存的另一个对象。
static void test_tail_reuse_with_existing_vm_closure_keeps_callable_object_and_cache_state(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *currentFunction;
    SZrFunction *nextFunction;
    SZrClosure *closure;
    TZrStackValuePointer callBase;
    TZrStackValuePointer tailCallableSlot;
    SZrTypeValue *currentCallableValue;
    SZrTypeValue *tailCallableValue;
    SZrTypeValue *preparedCallableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    currentFunction = ZrCore_Function_New(state);
    nextFunction = ZrCore_Function_New(state);
    closure = ZrCore_Closure_New(state, 0);
    TEST_ASSERT_NOT_NULL(currentFunction);
    TEST_ASSERT_NOT_NULL(nextFunction);
    TEST_ASSERT_NOT_NULL(closure);

    test_tail_reuse_assign_owned_instructions(state, currentFunction);
    currentFunction->stackSize = 4;
    currentFunction->parameterCount = 0;

    test_tail_reuse_assign_owned_instructions(state, nextFunction);
    nextFunction->stackSize = 2;
    nextFunction->parameterCount = 0;
    nextFunction->closureValueLength = 0;
    closure->function = nextFunction;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1 + currentFunction->stackSize, callBase);
    currentCallableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(currentCallableValue);

    ZrCore_Value_InitAsRawObject(state, currentCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(currentFunction));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, currentCallableValue->type);
    TEST_ASSERT_FALSE(currentCallableValue->isNative);

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, currentCallableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);

    tailCallableSlot = callInfo->functionBase.valuePointer + 1;
    tailCallableValue = ZrCore_Stack_GetValue(tailCallableSlot);
    TEST_ASSERT_NOT_NULL(tailCallableValue);

    ZrCore_Value_InitAsRawObject(state, tailCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    tailCallableValue->type = ZR_VALUE_TYPE_CLOSURE;
    tailCallableValue->isGarbageCollectable = ZR_TRUE;
    tailCallableValue->isNative = ZR_FALSE;

    state->stackTop.valuePointer = tailCallableSlot + 1;
    callInfo->callStatus = ZR_CALL_STATUS_TAIL_CALL;

    TEST_ASSERT_TRUE(ZrCore_Function_TryReuseTailVmCall(state, callInfo, tailCallableSlot));

    preparedCallableValue = ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer);
    TEST_ASSERT_NOT_NULL(preparedCallableValue);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, preparedCallableValue->type);
    TEST_ASSERT_FALSE(preparedCallableValue->isNative);
    TEST_ASSERT_EQUAL_PTR(closure, ZR_CAST_VM_CLOSURE(state, preparedCallableValue->value.object));
    TEST_ASSERT_NULL_MESSAGE(nextFunction->cachedStatelessClosure,
                             "tail reuse on an existing VM closure must not backfill the stateless function cache");

    ZrTests_Runtime_State_Destroy(state);
}

// TODO: function.c:3906-3916 先准备 callable 再拒绝内联参数；本用例只验证 CallInfo/栈边界未变。
// 拒绝前函数槽已物化为零捕获闭包；需核对返回 false 后调用方能否接受该副作用。
static void test_tail_reuse_declines_inline_parameter_callee_until_layout_move_is_available(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *currentFunction;
    SZrFunction *nextFunction;
    SZrFunctionFrameSlotLayout *nextLayouts;
    TZrInstruction *currentInstructions;
    TZrStackValuePointer callBase;
    TZrStackValuePointer tailCallableSlot;
    SZrTypeValue *currentCallableValue;
    SZrTypeValue *tailCallableValue;
    SZrCallInfo *callInfo;

    TEST_ASSERT_NOT_NULL(state);

    currentFunction = ZrCore_Function_New(state);
    nextFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(currentFunction);
    TEST_ASSERT_NOT_NULL(nextFunction);

    nextLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(nextLayouts);
    memset(nextLayouts, 0, sizeof(SZrFunctionFrameSlotLayout));

    currentInstructions = test_tail_reuse_assign_owned_instructions(state, currentFunction);
    currentFunction->stackSize = 4;
    currentFunction->parameterCount = 0;

    nextLayouts[0].stackSlot = 0u;
    nextLayouts[0].byteOffset = 16u;
    nextLayouts[0].byteSize = 12u;
    nextLayouts[0].byteAlign = 4u;
    nextLayouts[0].typeLayoutId = 0u;
    nextLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    nextLayouts[0].isParameter = ZR_TRUE;

    test_tail_reuse_assign_owned_instructions(state, nextFunction);
    nextFunction->stackSize = 1;
    nextFunction->parameterCount = 1;
    nextFunction->frameSlotLayouts = nextLayouts;
    nextFunction->frameSlotLayoutLength = 1u;
    nextFunction->frameByteSize = 28u;
    nextFunction->frameByteAlign = 4u;

    callBase = state->stackTop.valuePointer;
    callBase = ZrCore_Function_CheckStackAndGc(state, 1u + currentFunction->stackSize, callBase);
    currentCallableValue = ZrCore_Stack_GetValue(callBase);
    TEST_ASSERT_NOT_NULL(currentCallableValue);
    ZrCore_Value_InitAsRawObject(state, currentCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(currentFunction));

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = callBase + 1;
    callInfo = ZrCore_Function_PreCallKnownValue(state, callBase, currentCallableValue, 1, ZR_NULL);
    TEST_ASSERT_NOT_NULL(callInfo);

    tailCallableSlot = callInfo->functionBase.valuePointer + 1;
    tailCallableValue = ZrCore_Stack_GetValue(tailCallableSlot);
    TEST_ASSERT_NOT_NULL(tailCallableValue);
    ZrCore_Value_InitAsRawObject(state, tailCallableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(nextFunction));

    state->stackTop.valuePointer = tailCallableSlot + 2;
    callInfo->callStatus = ZR_CALL_STATUS_TAIL_CALL;
    state->debugHookSignal = ZR_DEBUG_SIGNAL_NONE;

    TEST_ASSERT_FALSE(ZrCore_Function_TryReuseTailVmCall(state, callInfo, tailCallableSlot));
    TEST_ASSERT_EQUAL_PTR(callBase, callInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_PTR(tailCallableSlot + 2, state->stackTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(currentInstructions, callInfo->context.context.programCounter);
    TEST_ASSERT_TRUE((callInfo->callStatus & ZR_CALL_STATUS_TAIL_CALL) != 0u);

    ZrTests_Runtime_State_Destroy(state);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_tail_reuse_reinitializes_reused_callinfo_state);
    RUN_TEST(test_tail_reuse_drops_inline_frame_values_before_reusing_storage);
    RUN_TEST(test_tail_reuse_releases_typed_frame_values_once);
    RUN_TEST(test_tail_reuse_releases_large_typed_frame_values_once);
    RUN_TEST(test_tail_reuse_with_existing_vm_closure_keeps_callable_object_and_cache_state);
    RUN_TEST(test_tail_reuse_declines_inline_parameter_callee_until_layout_move_is_available);

    return UNITY_END();
}
