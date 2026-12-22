#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library.h"

#include "native_binding/native_binding_dispatch_lanes.h"
#include "native_binding/native_binding_internal.h"

// 计数器证明原生回调中的扩容确实搬走了旧栈，而非仅原地扩展。
typedef struct TestPoisoningAllocatorContext {
    TZrUInt32 moveCount;
} TestPoisoningAllocatorContext;

// 两条分派路径通过同一回调输出，测试开始时须重置这些观测值。
static TZrUInt32 gNativeCallCount = 0u;
// 回调观测结果在分派返回后比较，不允许保留对已搬迁栈的旧地址。
static TZrBool gObservedInlineSpanResult = ZR_FALSE;
static ZrLibInlineSpan gObservedInlineSpan;

// 特意搬迁并毒化旧块，让使用扩容前 span 地址的错误在测试中可观察。
static TZrPtr test_poisoning_allocator(TZrPtr userData,
                                       TZrPtr pointer,
                                       TZrSize originalSize,
                                       TZrSize newSize,
                                       TZrInt64 flag) {
    TestPoisoningAllocatorContext *context = (TestPoisoningAllocatorContext *)userData;
    TZrPtr newPointer;

    ZR_UNUSED_PARAMETER(flag);

    // TODO: TZrPtr 是 void*；与 0x1000 的指针顺序比较依赖平台约定，需核对分配器哨兵契约。
    if (newSize == 0) {
        if (pointer != ZR_NULL && pointer >= (TZrPtr)0x1000) {
            free(pointer);
        }
        return ZR_NULL;
    }

    if (pointer == ZR_NULL || pointer < (TZrPtr)0x1000) {
        return malloc(newSize);
    }

    newPointer = malloc(newSize);
    if (newPointer == ZR_NULL) {
        return ZR_NULL;
    }

    if (originalSize > 0) {
        memcpy(newPointer, pointer, originalSize < newSize ? originalSize : newSize);
        memset(pointer, 0xE5, originalSize);
    }

    if (context != ZR_NULL) {
        context->moveCount++;
    }

    // 旧块故意保留为毒化内存，以便测试捕捉扩容后继续使用旧地址的调用方。
    return newPointer;
}

// 创建由毒化分配器驱动的完整运行时；返回的 mainThreadState 随 GlobalState 一同释放。
static SZrState *test_create_state_with_poisoning_allocator(TestPoisoningAllocatorContext *context) {
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *global = ZrCore_GlobalState_New(test_poisoning_allocator, context, 12345, &callbacks);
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

// 由 native descriptor 间接调用；先触发栈搬迁，再向 public call-context API 索取参数 span。
static TZrBool test_native_grow_stack_then_observe_inline_argument_span_callback(ZrLibCallContext *context,
                                                                                 SZrTypeValue *result) {
    TZrSize grownSize;

    TEST_ASSERT_NOT_NULL(context);
    TEST_ASSERT_NOT_NULL(context->state);
    TEST_ASSERT_NOT_NULL(result);

    grownSize = (TZrSize)(context->state->stackTail.valuePointer - context->state->stackBase.valuePointer) + 32u;
    TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(context->state, grownSize, ZR_TRUE));

    memset(&gObservedInlineSpan, 0, sizeof(gObservedInlineSpan));
    gObservedInlineSpanResult = ZrLib_CallContext_InlineArgumentSpan(context, 0u, &gObservedInlineSpan);
    gNativeCallCount++;
    ZrLib_Value_SetNull(result);
    return ZR_TRUE;
}

// 两个 descriptor 使用同一回调，但参数数量决定命中内联快路还是通用分派器。
static const ZrLibParameterDescriptor kInlineSpanParameters[] = {
        {"value", "InlineProbe", ZR_NULL},
};

// 一个原生参数使绑定入口选择内联快路。
static const ZrLibFunctionDescriptor kInlineSpanFastLaneFunctionDescriptor = {
        .name = "observeInlineAfterFastLaneGrow",
        .minArgumentCount = 1,
        .maxArgumentCount = 1,
        .callback = test_native_grow_stack_then_observe_inline_argument_span_callback,
        .returnTypeName = "null",
        .documentation = ZR_NULL,
        .parameters = kInlineSpanParameters,
        .parameterCount = ZR_ARRAY_COUNT(kInlineSpanParameters),
        .genericParameters = ZR_NULL,
        .genericParameterCount = 0u,
        .contractRole = 0u,
        .dispatchFlags = 0u,
};

// 参数数超过内联容量以强制走通用分派器，回调契约保持不变。
static const ZrLibFunctionDescriptor kInlineSpanGenericDispatcherFunctionDescriptor = {
        .name = "observeInlineAfterGenericDispatcherGrow",
        .minArgumentCount = ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY + 1u,
        .maxArgumentCount = ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY + 1u,
        .callback = test_native_grow_stack_then_observe_inline_argument_span_callback,
        .returnTypeName = "null",
        .documentation = ZR_NULL,
        .parameters = kInlineSpanParameters,
        .parameterCount = ZR_ARRAY_COUNT(kInlineSpanParameters),
        .genericParameters = ZR_NULL,
        .genericParameterCount = 0u,
        .contractRole = 0u,
        .dispatchFlags = 0u,
};

// 缓存绑定记录借用此静态模块描述符，寿命必须覆盖原生闭包的调用过程。
static const ZrLibModuleDescriptor kInlineSpanModule = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
        .moduleName = "probe.native_inline_span_dispatch",
        .constants = ZR_NULL,
        .constantCount = 0u,
        .functions = ZR_NULL,
        .functionCount = 0u,
        .types = ZR_NULL,
        .typeCount = 0u,
        .typeHints = ZR_NULL,
        .typeHintCount = 0u,
        .typeHintsJson = ZR_NULL,
        .documentation = ZR_NULL,
        .moduleLinks = ZR_NULL,
        .moduleLinkCount = 0u,
        .moduleVersion = "1.0.0",
        .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
        .requiredCapabilities = 0u,
        .onMaterialize = ZR_NULL,
};

// 每次分派前清空全局观察值，避免前一场景的成功结果掩盖未调用回调。
static void test_reset_observed_span(void) {
    gNativeCallCount = 0u;
    gObservedInlineSpanResult = ZR_FALSE;
    memset(&gObservedInlineSpan, 0, sizeof(gObservedInlineSpan));
}

// 构造和真实 native 入口一致的 CallInfo 与内联参数布局；函数接管分配出的布局表。
static void test_prepare_inline_native_frame(SZrState *state,
                                             SZrClosureNative *closure,
                                             SZrFunction *function,
                                             TZrSize rawArgumentCount,
                                             const TZrByte *payload,
                                             TZrSize payloadSize,
                                             TZrUInt32 typeLayoutId,
                                             TZrStackValuePointer *outFunctionBase,
                                             SZrStackFramePlace *outOriginalPlace) {
    SZrFunctionFrameSlotLayout *layouts;
    TZrStackValuePointer functionBase;
    TZrSize frameStorageSlotCount;
    TZrStackValuePointer slot;

    layouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(layouts);
    memset(layouts, 0, sizeof(*layouts));
    layouts[0].stackSlot = 0u;
    layouts[0].byteOffset = (TZrUInt32)(rawArgumentCount * sizeof(SZrTypeValueOnStack));
    layouts[0].byteSize = (TZrUInt32)payloadSize;
    layouts[0].byteAlign = 4u;
    layouts[0].typeLayoutId = typeLayoutId;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[0].isParameter = ZR_TRUE;

    function->frameSlotLayouts = layouts;
    function->frameSlotLayoutLength = 1u;
    function->frameByteSize = layouts[0].byteOffset + layouts[0].byteSize;
    function->frameByteAlign = 4u;

    functionBase = state->stackBase.valuePointer + 8;
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    TEST_ASSERT_TRUE(functionBase + frameStorageSlotCount + 1u < state->stackTail.valuePointer);

    for (slot = functionBase; slot < functionBase + frameStorageSlotCount + 1u; slot++) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(slot));
    }

    ZrCore_Stack_SetRawObjectValue(state, functionBase, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, function, functionBase + 1, 0u, outOriginalPlace));
    memcpy(outOriginalPlace->address, payload, payloadSize);

    state->baseCallInfo.functionBase.valuePointer = functionBase;
    state->baseCallInfo.functionTop.valuePointer = functionBase + frameStorageSlotCount + 1u;
    state->baseCallInfo.callStatus = ZR_CALL_STATUS_NATIVE_CALL;
    state->baseCallInfo.previous = ZR_NULL;
    state->baseCallInfo.next = ZR_NULL;
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = functionBase + 1u + rawArgumentCount;

    *outFunctionBase = functionBase;
}

// 比对锚点恢复后的新帧地址与插件获得的 span，禁止插件继续使用已毒化的旧栈地址。
static void test_assert_observed_relocated_inline_span(SZrState *state,
                                                       const SZrFunction *function,
                                                       const SZrFunctionFrameSlotLayout *layout,
                                                       const TZrByte *payload,
                                                       TZrSize payloadSize,
                                                       const SZrFunctionStackAnchor *functionBaseAnchor,
                                                       const SZrStackFramePlace *originalPlace) {
    ZrLibInlineSpan span = gObservedInlineSpan;
    TZrStackValuePointer relocatedFunctionBase;
    SZrStackFramePlace relocatedPlace;

    TEST_ASSERT_TRUE(gObservedInlineSpanResult);
    TEST_ASSERT_TRUE(span.available);
    TEST_ASSERT_EQUAL_UINT32(layout->byteSize, span.byteSize);
    TEST_ASSERT_EQUAL_UINT32(layout->byteAlign, span.byteAlign);
    TEST_ASSERT_EQUAL_UINT32(layout->typeLayoutId, span.typeLayoutId);

    relocatedFunctionBase = ZrCore_Function_StackAnchorRestore(state, functionBaseAnchor);
    TEST_ASSERT_NOT_NULL(relocatedFunctionBase);
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, function, relocatedFunctionBase + 1, 0u, &relocatedPlace));
    TEST_ASSERT_TRUE(originalPlace->address != relocatedPlace.address);
    TEST_ASSERT_EQUAL_PTR(relocatedPlace.address, span.address);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, span.address, payloadSize);
}

// 单参数绑定命中 native 快路；栈搬迁后 callback 仍需读到原内联字节。
static void test_native_fast_lane_inline_argument_span_refreshes_after_stack_growth(void) {
    TestPoisoningAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_poisoning_allocator(&allocatorContext);
    SZrFunction *function;
    SZrClosureNative *closure;
    ZrLibBindingEntry entry = {0};
    ZrLibCallContext context = {0};
    SZrFunctionStackAnchor functionBaseAnchor;
    SZrTypeValue result;
    SZrStackFramePlace originalPlace;
    TZrStackValuePointer functionBase;
    TZrBool success;
    TZrByte payload[12] = {
            0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x65u,
            0x76u, 0x87u, 0x98u, 0xa9u, 0xbau, 0xcbu};

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    closure = ZrCore_ClosureNative_New(state, 0u);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(closure);
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    closure->aotShimFunction = function;
    native_binding_closure_store_cached_binding(closure,
                                                0u,
                                                ZR_LIB_RESOLVED_BINDING_FUNCTION,
                                                &kInlineSpanModule,
                                                ZR_NULL,
                                                ZR_NULL,
                                                &kInlineSpanFastLaneFunctionDescriptor);

    test_prepare_inline_native_frame(state,
                                     closure,
                                     function,
                                     1u,
                                     payload,
                                     sizeof(payload),
                                     73u,
                                     &functionBase,
                                     &originalPlace);

    native_binding_init_cached_stack_root_context_from_closure(&context, state, closure, functionBase, 1u, ZR_FALSE);
    TEST_ASSERT_EQUAL_PTR(function, context.inlineFrameFunction);
    TEST_ASSERT_EQUAL_PTR(functionBase + 1, context.inlineFrameBase);

    entry.closure = closure;
    entry.bindingKind = ZR_LIB_RESOLVED_BINDING_FUNCTION;
    entry.moduleDescriptor = &kInlineSpanModule;
    entry.descriptor.functionDescriptor = &kInlineSpanFastLaneFunctionDescriptor;

    ZrCore_Function_StackAnchorInit(state, functionBase, &functionBaseAnchor);
    ZrLib_Value_SetNull(&result);
    test_reset_observed_span();

    success = native_binding_dispatch_fast_lane(state, &entry, &context, &functionBaseAnchor, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_UINT32(1u, gNativeCallCount);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, allocatorContext.moveCount);
    test_assert_observed_relocated_inline_span(state,
                                               function,
                                               &function->frameSlotLayouts[0],
                                               payload,
                                               sizeof(payload),
                                               &functionBaseAnchor,
                                               &originalPlace);

    ZrTests_Runtime_State_Destroy(state);
}

// 参数数超出内联容量时走通用分派器；其参数视图也必须在栈搬迁后重建。
static void test_native_generic_dispatcher_inline_argument_span_refreshes_after_stack_growth(void) {
    TestPoisoningAllocatorContext allocatorContext = {0};
    SZrState *state = test_create_state_with_poisoning_allocator(&allocatorContext);
    SZrFunction *function;
    SZrClosureNative *closure;
    SZrFunctionStackAnchor functionBaseAnchor;
    SZrStackFramePlace originalPlace;
    TZrStackValuePointer functionBase;
    TZrInt64 resultCount;
    TZrByte payload[12] = {
            0xd0u, 0xc1u, 0xb2u, 0xa3u, 0x94u, 0x85u,
            0x76u, 0x67u, 0x58u, 0x49u, 0x3au, 0x2bu};

    TEST_ASSERT_NOT_NULL(state);
    function = ZrCore_Function_New(state);
    closure = ZrCore_ClosureNative_New(state, 0u);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(closure);
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    closure->aotShimFunction = function;
    native_binding_closure_store_cached_binding(closure,
                                                0u,
                                                ZR_LIB_RESOLVED_BINDING_FUNCTION,
                                                &kInlineSpanModule,
                                                ZR_NULL,
                                                ZR_NULL,
                                                &kInlineSpanGenericDispatcherFunctionDescriptor);

    test_prepare_inline_native_frame(state,
                                     closure,
                                     function,
                                     ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY + 1u,
                                     payload,
                                     sizeof(payload),
                                     91u,
                                     &functionBase,
                                     &originalPlace);
    ZrCore_Function_StackAnchorInit(state, functionBase, &functionBaseAnchor);
    test_reset_observed_span();

    resultCount = native_binding_dispatcher(state);

    TEST_ASSERT_EQUAL_INT64(1, resultCount);
    TEST_ASSERT_EQUAL_UINT32(1u, gNativeCallCount);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, allocatorContext.moveCount);
    test_assert_observed_relocated_inline_span(state,
                                               function,
                                               &function->frameSlotLayouts[0],
                                               payload,
                                               sizeof(payload),
                                               &functionBaseAnchor,
                                               &originalPlace);

    ZrTests_Runtime_State_Destroy(state);
}

// 帧内联局部值不属于原生函数参数；按参数索引请求 span 应失败且清空输出。
static void test_native_inline_argument_span_rejects_inline_non_parameter_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layout = {0};
    ZrLibCallContext context = {0};
    ZrLibInlineSpan span;
    SZrStackFramePlace place;
    TZrStackValuePointer frameBase;
    TZrByte payload[8] = {0x01u, 0x23u, 0x45u, 0x67u, 0x89u, 0xabu, 0xcdu, 0xefu};

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    layout.stackSlot = 0u;
    layout.byteOffset = 0u;
    layout.byteSize = sizeof(payload);
    layout.byteAlign = 4u;
    layout.typeLayoutId = 109u;
    layout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layout.isParameter = ZR_FALSE;

    function.frameSlotLayouts = &layout;
    function.frameSlotLayoutLength = 1u;
    function.frameByteSize = layout.byteSize;
    function.frameByteAlign = layout.byteAlign;

    frameBase = state->stackBase.valuePointer + 8;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &function, frameBase, 0u, &place));
    memcpy(place.address, payload, sizeof(payload));

    context.state = state;
    context.argumentCount = 1u;
    context.inlineFrameFunction = &function;
    context.inlineFrameBase = frameBase;
    context.inlineArgumentStartSlot = 0u;

    memset(&span, 0xcc, sizeof(span));
    TEST_ASSERT_FALSE(ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &span));
    TEST_ASSERT_FALSE(span.available);
    TEST_ASSERT_NULL(span.address);
    TEST_ASSERT_EQUAL_UINT32(0u, span.byteSize);
    TEST_ASSERT_EQUAL_UINT32(0u, span.byteAlign);
    TEST_ASSERT_EQUAL_UINT32(0u, span.typeLayoutId);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, place.address, sizeof(payload));

    /* The same local is valid only while forwarded by the matching caller frame. */
    SZrCallInfo caller = {0}, native = {0};
    SZrCallInfo *saved = state->callInfoList;
    caller.metadataFunction = &function;
    caller.functionBase.valuePointer = frameBase - 1;
    native.previous = &caller;
    native.hasArgumentSourceFrame = ZR_TRUE;
    native.argumentSourceFrameBase.valuePointer = frameBase;
    state->callInfoList = &native;
    TZrBool forwarded = ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &span);
    native.argumentSourceStartSlot = 1u;
    ZrLibInlineSpan mismatch;
    TZrBool unrelated = ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &mismatch);
    state->callInfoList = saved;
    TEST_ASSERT_TRUE(forwarded);
    TEST_ASSERT_EQUAL_PTR(place.address, span.address);
    TEST_ASSERT_FALSE(unrelated);
    TEST_ASSERT_NULL(mismatch.address);

    ZrTests_Runtime_State_Destroy(state);
}

// 内联结构参数只提供带布局的字节 span，装箱值访问接口不得返回伪造的参数对象。
static void test_native_inline_parameter_requires_span_not_plain_argument_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layout = {0};
    ZrLibCallContext context = {0};
    ZrLibInlineSpan span;
    SZrStackFramePlace place;
    SZrTypeValue stableArgumentCopy;
    TZrStackValuePointer frameBase;
    TZrByte payload[8] = {0xfeu, 0xdcu, 0xbau, 0x98u, 0x76u, 0x54u, 0x32u, 0x10u};

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    layout.stackSlot = 0u;
    layout.byteOffset = 0u;
    layout.byteSize = sizeof(payload);
    layout.byteAlign = 4u;
    layout.typeLayoutId = 211u;
    layout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layout.isParameter = ZR_TRUE;

    function.frameSlotLayouts = &layout;
    function.frameSlotLayoutLength = 1u;
    function.frameByteSize = layout.byteSize;
    function.frameByteAlign = layout.byteAlign;

    frameBase = state->stackBase.valuePointer + 8;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &function, frameBase, 0u, &place));
    memcpy(place.address, payload, sizeof(payload));

    ZrLib_Value_SetInt(state, &stableArgumentCopy, 42);

    context.state = state;
    context.argumentCount = 1u;
    context.argumentValues = &stableArgumentCopy;
    context.inlineFrameFunction = &function;
    context.inlineFrameBase = frameBase;
    context.inlineArgumentStartSlot = 0u;

    memset(&span, 0, sizeof(span));
    TEST_ASSERT_TRUE(ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &span));
    TEST_ASSERT_TRUE(span.available);
    TEST_ASSERT_EQUAL_PTR(place.address, span.address);
    TEST_ASSERT_EQUAL_UINT32(layout.byteSize, span.byteSize);
    TEST_ASSERT_NULL(ZrLib_CallContext_Argument(&context, 0u));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, place.address, sizeof(payload));

    ZrTests_Runtime_State_Destroy(state);
}

// 无内联布局的普通参数仍可经 Argument/ReadInt 使用，不受 span 拒绝逻辑影响。
static void test_native_boxed_argument_stays_available_when_no_inline_frame_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    ZrLibCallContext context = {0};
    ZrLibInlineSpan span;
    SZrTypeValue stableArgumentCopy;
    SZrTypeValue *argument;
    TZrInt64 readValue = 0;

    TEST_ASSERT_NOT_NULL(state);

    ZrLib_Value_SetInt(state, &stableArgumentCopy, 64);

    context.state = state;
    context.argumentCount = 1u;
    context.argumentValues = &stableArgumentCopy;

    memset(&span, 0xcc, sizeof(span));
    TEST_ASSERT_FALSE(ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &span));
    TEST_ASSERT_FALSE(span.available);
    TEST_ASSERT_NULL(span.address);
    TEST_ASSERT_EQUAL_UINT32(0u, span.byteSize);
    argument = ZrLib_CallContext_Argument(&context, 0u);
    TEST_ASSERT_EQUAL_PTR(&stableArgumentCopy, argument);
    TEST_ASSERT_TRUE(ZrLib_CallContext_ReadInt(&context, 0u, &readValue));
    TEST_ASSERT_EQUAL_INT64(64, readValue);

    ZrTests_Runtime_State_Destroy(state);
}

// 即使帧有布局，VALUE 槽也属于装箱参数，不能被误判为内联结构参数。
static void test_native_plain_value_frame_slot_stays_boxed_argument(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layout = {0};
    ZrLibCallContext context = {0};
    ZrLibInlineSpan span;
    SZrTypeValue stableArgumentCopy;
    SZrTypeValue *argument;
    TZrStackValuePointer frameBase;
    TZrInt64 readValue = 0;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    layout.stackSlot = 0u;
    layout.byteOffset = 0u;
    layout.byteSize = sizeof(SZrTypeValue);
    layout.byteAlign = 8u;
    layout.typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    layout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    layout.isParameter = ZR_TRUE;

    function.frameSlotLayouts = &layout;
    function.frameSlotLayoutLength = 1u;
    function.frameByteSize = layout.byteSize;
    function.frameByteAlign = layout.byteAlign;

    frameBase = state->stackBase.valuePointer + 8;
    ZrLib_Value_SetInt(state, &stableArgumentCopy, 77);

    context.state = state;
    context.argumentCount = 1u;
    context.argumentValues = &stableArgumentCopy;
    context.inlineFrameFunction = &function;
    context.inlineFrameBase = frameBase;
    context.inlineArgumentStartSlot = 0u;

    memset(&span, 0xcc, sizeof(span));
    TEST_ASSERT_FALSE(ZrLib_CallContext_InlineArgumentSpan(&context, 0u, &span));
    TEST_ASSERT_FALSE(span.available);
    TEST_ASSERT_NULL(span.address);
    TEST_ASSERT_EQUAL_UINT32(0u, span.typeLayoutId);
    argument = ZrLib_CallContext_Argument(&context, 0u);
    TEST_ASSERT_EQUAL_PTR(&stableArgumentCopy, argument);
    TEST_ASSERT_TRUE(ZrLib_CallContext_ReadInt(&context, 0u, &readValue));
    TEST_ASSERT_EQUAL_INT64(77, readValue);

    ZrTests_Runtime_State_Destroy(state);
}

// 结构体 view 只能由匹配的 AOT 布局注册表构成；缺表或尺寸漂移都需清空输出。
static void test_native_inline_argument_view_validates_canonical_layout_registry(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout slotLayout = {0};
    SZrTypeLayout typeLayout;
    const SZrTypeLayout *layouts[1];
    SZrAotCodeRegistration registration = {0};
    ZrLibCallContext context = {0};
    ZrLibInlineArgumentView view;
    TZrStackValuePointer frameBase;
    SZrStackFramePlace place;

    TEST_ASSERT_NOT_NULL(state);
    ZrCore_TypeLayout_InitStruct(
            &typeLayout,
            (TZrUInt32)(sizeof(TZrInt64) * 2u),
            (TZrUInt32)_Alignof(TZrInt64),
            ZR_TYPE_LAYOUT_COPY_KIND_BITWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&typeLayout));
    layouts[0] = &typeLayout;
    registration.typeLayouts = layouts;
    registration.typeLayoutCount = ZR_ARRAY_COUNT(layouts);
    function.metadataCodeRegistration = &registration;
    function.metadataTypeLayoutCount = ZR_ARRAY_COUNT(layouts);

    slotLayout.stackSlot = 0u;
    slotLayout.byteOffset = 0u;
    slotLayout.byteSize = typeLayout.byteSize;
    slotLayout.byteAlign = typeLayout.byteAlign;
    slotLayout.typeLayoutId = 0u;
    slotLayout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    slotLayout.isParameter = ZR_TRUE;
    function.frameSlotLayouts = &slotLayout;
    function.frameSlotLayoutLength = 1u;
    function.frameByteSize = slotLayout.byteSize;
    function.frameByteAlign = slotLayout.byteAlign;

    frameBase = state->stackBase.valuePointer + 8;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state, &function, frameBase, 0u, &place));
    context.state = state;
    context.argumentCount = 1u;
    context.inlineFrameFunction = &function;
    context.inlineFrameBase = frameBase;
    context.inlineArgumentStartSlot = 0u;

    memset(&view, 0xcc, sizeof(view));
    TEST_ASSERT_TRUE(ZrLib_CallContext_InlineArgumentView(
            &context, 0u, &view));
    TEST_ASSERT_TRUE(view.span.available);
    TEST_ASSERT_EQUAL_PTR(place.address, view.span.address);
    TEST_ASSERT_EQUAL_UINT32(0u, view.span.typeLayoutId);
    TEST_ASSERT_EQUAL_PTR(&typeLayout, view.typeLayout);
    TEST_ASSERT_EQUAL_PTR(layouts, view.registry.layouts);
    TEST_ASSERT_EQUAL_UINT32(1u, view.registry.count);

    function.metadataCodeRegistration = ZR_NULL;
    memset(&view, 0xcc, sizeof(view));
    TEST_ASSERT_FALSE(ZrLib_CallContext_InlineArgumentView(
            &context, 0u, &view));
    TEST_ASSERT_FALSE(view.span.available);
    TEST_ASSERT_NULL(view.span.address);
    TEST_ASSERT_NULL(view.typeLayout);
    TEST_ASSERT_NULL(view.registry.layouts);
    TEST_ASSERT_EQUAL_UINT32(0u, view.registry.count);

    function.metadataCodeRegistration = &registration;
    slotLayout.byteSize = typeLayout.byteSize / 2u;
    memset(&view, 0xcc, sizeof(view));
    TEST_ASSERT_FALSE(ZrLib_CallContext_InlineArgumentView(
            &context, 0u, &view));
    TEST_ASSERT_FALSE(view.span.available);
    TEST_ASSERT_NULL(view.span.address);
    TEST_ASSERT_NULL(view.typeLayout);
    TEST_ASSERT_NULL(view.registry.layouts);
    TEST_ASSERT_EQUAL_UINT32(0u, view.registry.count);

    ZrTests_Runtime_State_Destroy(state);
}

void setUp(void) {}

void tearDown(void) {}

// BUG: tests/CMakeLists.txt:429,594 只创建并链接目标，未在本仓注册到 add_test 或维护列表；
// 常规 CTest 不执行栈搬迁后的原生参数视图回归。应在 tests/CMakeLists.txt 补查注册意图。
int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_native_fast_lane_inline_argument_span_refreshes_after_stack_growth);
    RUN_TEST(test_native_generic_dispatcher_inline_argument_span_refreshes_after_stack_growth);
    RUN_TEST(test_native_inline_argument_span_rejects_inline_non_parameter_slot);
    RUN_TEST(test_native_inline_parameter_requires_span_not_plain_argument_value);
    RUN_TEST(test_native_boxed_argument_stays_available_when_no_inline_frame_layout);
    RUN_TEST(test_native_plain_value_frame_slot_stays_boxed_argument);
    RUN_TEST(test_native_inline_argument_view_validates_canonical_layout_registry);

    return UNITY_END();
}
