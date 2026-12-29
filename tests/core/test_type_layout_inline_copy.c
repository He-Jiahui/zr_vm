#include "unity.h"

#include <string.h>

#include "tests/harness/runtime_support.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "zr_vm_common/zr_io_conf.h"
#include "zr_vm_common/zr_object_conf.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/constant_reference.h"
#include "zr_vm_core/execution.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/metadata_runtime.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/type_layout.h"

/* 从布局构造器一路验证栈帧地址、调用前参数传递和调用后清理。
 * 测试自行构造的帧与原型元数据只在相应 Unity 用例期间有效。 */
void setUp(void) {}

void tearDown(void) {}

static TZrUInt32 test_align_up(TZrUInt32 offset, TZrUInt32 align) {
    TZrUInt32 remainder = align > 0u ? offset % align : 0u;
    return remainder == 0u ? offset : offset + (align - remainder);
}

/* 构造 dense 登记槽与 byte 物理槽分离的帧，供 close 注册测试覆盖双位置所有权。 */
static void test_prepare_distinct_value_frame_slot(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionFrameSlotLayout *layout,
        TZrStackValuePointer *outFrameBase,
        SZrTypeValue **outRegisteredValue,
        SZrTypeValue **outPhysicalValue) {
    const TZrUInt32 byteOffset = (TZrUInt32)(8u * sizeof(SZrTypeValueOnStack));
    TZrStackValuePointer frameBase;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_NOT_NULL(outFrameBase);
    TEST_ASSERT_NOT_NULL(outRegisteredValue);
    TEST_ASSERT_NOT_NULL(outPhysicalValue);

    memset(function, 0, sizeof(*function));
    memset(layout, 0, sizeof(*layout));
    frameBase = state->stackBase.valuePointer + 2u;
    layout->stackSlot = 0u;
    layout->byteOffset = byteOffset;
    layout->byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    layout->byteAlign = (TZrUInt32)_Alignof(SZrTypeValue);
    layout->typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    layout->slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    function->stackSize = 1u;
    function->frameSlotLayouts = layout;
    function->frameSlotLayoutLength = 1u;
    function->frameByteSize = byteOffset + (TZrUInt32)sizeof(SZrTypeValue);
    function->frameByteAlign = (TZrUInt32)_Alignof(SZrTypeValue);

    state->baseCallInfo.functionBase.valuePointer = frameBase - 1u;
    state->baseCallInfo.functionTop.valuePointer = frameBase + 1u;
    state->baseCallInfo.metadataFunction = function;
    state->baseCallInfo.previous = ZR_NULL;
    state->baseCallInfo.next = ZR_NULL;
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = frameBase + 12u;

    *outFrameBase = frameBase;
    *outRegisteredValue = &frameBase->value;
    *outPhysicalValue = (SZrTypeValue *)((TZrByte *)frameBase + byteOffset);
    ZrCore_Value_ResetAsNull(*outRegisteredValue);
    ZrCore_Value_ResetAsNull(*outPhysicalValue);
}

/* 注册 close 后必须同时清除登记镜像和对应的物理值。 */
static void test_register_distinct_physical_owner(
        SZrState *state,
        TZrStackValuePointer frameBase,
        SZrTypeValue *registeredValue,
        SZrTypeValue *physicalValue) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(frameBase);
    TEST_ASSERT_NOT_NULL(registeredValue);
    TEST_ASSERT_NOT_NULL(physicalValue);

    ZrCore_Value_Copy(state, registeredValue, physicalValue);
    ZrCore_Closure_ToBeClosedValueClosureNew(state, frameBase);
    TEST_ASSERT_EQUAL_UINT64(
            1u,
            ZrCore_Closure_CloseRegisteredValues(
                    state, 1u, ZR_THREAD_STATUS_INVALID, ZR_FALSE));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(registeredValue->type));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(physicalValue->type));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, registeredValue->ownershipKind);
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, physicalValue->ownershipKind);
}

/* 普通对象、资源、借出值及栈迁移复用同一分离帧模型，防止 close 只释放登记镜像。 */
static void test_distinct_frame_cleanup_releases_physical_and_registered_owners(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function;
    SZrFunction nestedFunction;
    SZrFunctionFrameSlotLayout layout;
    SZrCallInfo nestedCallInfo;
    TZrStackValuePointer frameBase;
    SZrTypeValue *registeredValue;
    SZrTypeValue *physicalValue;
    SZrString *ordinaryName;
    SZrObjectPrototype *ordinaryPrototype;
    SZrObject *ordinaryObject;
    SZrString *resourceName;
    SZrObjectPrototype *resourcePrototype;
    SZrObject *resourceObject;
    SZrTypeValue loanSource;
    SZrTypeValue shared;
    SZrTypeValue weak;
    TZrSize grownSize;

    TEST_ASSERT_NOT_NULL(state);
    test_prepare_distinct_value_frame_slot(
            state,
            &function,
            &layout,
            &frameBase,
            &registeredValue,
            &physicalValue);
    memset(&nestedFunction, 0, sizeof(nestedFunction));
    memset(&nestedCallInfo, 0, sizeof(nestedCallInfo));
    nestedFunction.stackSize = 1u;
    nestedCallInfo.functionBase.valuePointer = frameBase + 5u;
    nestedCallInfo.functionTop.valuePointer = frameBase + 7u;
    nestedCallInfo.metadataFunction = &nestedFunction;
    nestedCallInfo.previous = &state->baseCallInfo;
    state->baseCallInfo.next = &nestedCallInfo;
    state->callInfoList = &nestedCallInfo;

    ordinaryName = ZrCore_String_CreateFromNative(state, "FrameOwnedObject");
    ordinaryPrototype = ZrCore_ObjectPrototype_New(
            state, ordinaryName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    ordinaryObject = ZrCore_Object_New(state, ordinaryPrototype);
    TEST_ASSERT_NOT_NULL(ordinaryObject);
    ZrCore_Object_Init(state, ordinaryObject);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, physicalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(ordinaryObject)));
    TEST_ASSERT_NOT_NULL(physicalValue->ownershipControl);
    test_register_distinct_physical_owner(
            state, frameBase, registeredValue, physicalValue);
    TEST_ASSERT_NULL(ordinaryObject->super.ownershipControl);

    resourceName = ZrCore_String_CreateFromNative(state, "FrameOwnedResource");
    resourcePrototype = ZrCore_ObjectPrototype_New(
            state, resourceName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(resourcePrototype);
    resourcePrototype->modifierFlags |= ZR_TYPE_MODIFIER_FLAG_RESOURCE;
    resourceObject = ZrCore_Object_New(state, resourcePrototype);
    TEST_ASSERT_NOT_NULL(resourceObject);
    ZrCore_Object_Init(state, resourceObject);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, physicalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(resourceObject)));
    TEST_ASSERT_NULL(physicalValue->ownershipControl);
    test_register_distinct_physical_owner(
            state, frameBase, registeredValue, physicalValue);
    TEST_ASSERT_EQUAL_INT(
            ZR_RESOURCE_LIFECYCLE_DROPPED,
            resourceObject->super.resourceLifecycleState);

    resourceObject = ZrCore_Object_New(state, resourcePrototype);
    TEST_ASSERT_NOT_NULL(resourceObject);
    ZrCore_Object_Init(state, resourceObject);
    ZrCore_Value_ResetAsNull(&loanSource);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, &loanSource, ZR_CAST_RAW_OBJECT_AS_SUPER(resourceObject)));
    TEST_ASSERT_TRUE(ZrCore_Ownership_LoanValue(state, physicalValue, &loanSource));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(loanSource.type));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_LOANED, physicalValue->ownershipKind);
    test_register_distinct_physical_owner(
            state, frameBase, registeredValue, physicalValue);
    TEST_ASSERT_EQUAL_INT(
            ZR_RESOURCE_LIFECYCLE_DROPPED,
            resourceObject->super.resourceLifecycleState);

    ordinaryObject = ZrCore_Object_New(state, ordinaryPrototype);
    TEST_ASSERT_NOT_NULL(ordinaryObject);
    ZrCore_Object_Init(state, ordinaryObject);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, physicalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(ordinaryObject)));
    ZrCore_Value_Copy(state, registeredValue, physicalValue);
    ZrCore_Closure_ToBeClosedValueClosureNew(state, frameBase);
    ZrCore_Ownership_ReleaseValue(state, physicalValue);
    ZrCore_Value_InitAsInt(state, physicalValue, 42);
    TEST_ASSERT_EQUAL_UINT64(
            1u,
            ZrCore_Closure_CloseRegisteredValues(
                    state, 1u, ZR_THREAD_STATUS_INVALID, ZR_FALSE));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(registeredValue->type));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(physicalValue->type));
    TEST_ASSERT_NULL(ordinaryObject->super.ownershipControl);

    ordinaryObject = ZrCore_Object_New(state, ordinaryPrototype);
    TEST_ASSERT_NOT_NULL(ordinaryObject);
    ZrCore_Object_Init(state, ordinaryObject);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, physicalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(ordinaryObject)));
    ZrCore_Value_ResetAsNull(&shared);
    ZrCore_Value_ResetAsNull(&weak);
    TEST_ASSERT_TRUE(ZrCore_Ownership_ShareValue(state, &shared, physicalValue));
    TEST_ASSERT_TRUE(ZrCore_Ownership_DegradeValue(state, &weak, &shared));
    ZrCore_Value_Copy(state, physicalValue, &shared);
    ZrCore_Ownership_ReleaseValue(state, &shared);
    ZrCore_Value_Copy(state, registeredValue, physicalValue);
    ZrCore_Closure_ToBeClosedValueClosureNew(state, frameBase);

    grownSize = (TZrSize)(state->stackTail.valuePointer - state->stackBase.valuePointer) + 32u;
    TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(state, grownSize, ZR_TRUE));
    frameBase = state->baseCallInfo.functionBase.valuePointer + 1u;
    registeredValue = &frameBase->value;
    physicalValue = (SZrTypeValue *)((TZrByte *)frameBase + layout.byteOffset);
    TEST_ASSERT_EQUAL_UINT64(
            1u,
            ZrCore_Closure_CloseRegisteredValues(
                    state, 1u, ZR_THREAD_STATUS_INVALID, ZR_FALSE));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(registeredValue->type));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(physicalValue->type));
    TEST_ASSERT_TRUE(ZrCore_Ownership_WakeValue(state, &shared, &weak));
    ZrCore_Ownership_ReleaseValue(state, &shared);
    ZrCore_Ownership_ReleaseValue(state, &weak);

    state->callInfoList = &state->baseCallInfo;
    state->baseCallInfo.next = ZR_NULL;
    ZrTests_Runtime_State_Destroy(state);
}

/* 析构回调只能以栈偏移重新定位登记值；增长栈后原始指针不再可靠。 */
typedef struct TestRelocatingResourceDropRecord {
    TZrMemoryOffset registeredValueOffset;
    TZrUInt32 callCount;
    TZrBool observedClearedAlias;
    TZrBool grewStack;
} TestRelocatingResourceDropRecord;

/* 原生析构签名没有 userData；本指针仅在单个同步 Unity 用例的 close 期间有效。 */
static TestRelocatingResourceDropRecord *g_relocating_resource_drop_record;

static TZrInt64 test_relocating_resource_drop(SZrState *state) {
    TestRelocatingResourceDropRecord *record = g_relocating_resource_drop_record;
    TZrStackValuePointer registeredPointer;
    TZrSize grownSize;

    if (state == ZR_NULL || record == ZR_NULL) {
        return 0;
    }

    registeredPointer = ZrCore_Stack_LoadOffsetToPointer(
            state, record->registeredValueOffset);
    record->callCount++;
    record->observedClearedAlias =
            (TZrBool)(registeredPointer != ZR_NULL &&
                      ZR_VALUE_IS_TYPE_NULL(registeredPointer->value.type));
    grownSize = (TZrSize)(state->stackTail.valuePointer -
                          state->stackBase.valuePointer) +
                32u;
    record->grewStack = ZrCore_Stack_GrowTo(state, grownSize, ZR_TRUE);
    return 0;
}

/* close 可重入用户析构且析构可扩容栈，所以别名须先失效再触发析构。 */
static void test_distinct_resource_cleanup_clears_alias_before_reentrant_stack_growth(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function;
    SZrFunctionFrameSlotLayout layout;
    TZrStackValuePointer frameBase;
    SZrTypeValue *registeredValue;
    SZrTypeValue *physicalValue;
    SZrString *resourceName;
    SZrObjectPrototype *resourcePrototype;
    SZrClosureNative *destructor;
    SZrObject *resourceObject;
    TestRelocatingResourceDropRecord record = {0};

    TEST_ASSERT_NOT_NULL(state);
    test_prepare_distinct_value_frame_slot(
            state,
            &function,
            &layout,
            &frameBase,
            &registeredValue,
            &physicalValue);

    resourceName = ZrCore_String_CreateFromNative(
            state, "RelocatingFrameOwnedResource");
    resourcePrototype = ZrCore_ObjectPrototype_New(
            state, resourceName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    destructor = ZrCore_ClosureNative_New(state, 0u);
    TEST_ASSERT_NOT_NULL(resourcePrototype);
    TEST_ASSERT_NOT_NULL(destructor);
    resourcePrototype->modifierFlags |= ZR_TYPE_MODIFIER_FLAG_RESOURCE;
    destructor->nativeFunction = test_relocating_resource_drop;
    ZrCore_RawObject_MarkAsPermanent(
            state, ZR_CAST_RAW_OBJECT_AS_SUPER(destructor));
    ZrCore_ObjectPrototype_AddMeta(
            state,
            resourcePrototype,
            ZR_META_DESTRUCTOR,
            ZR_CAST(
                    SZrFunction *,
                    ZR_CAST_RAW_OBJECT_AS_SUPER(destructor)));

    resourceObject = ZrCore_Object_New(state, resourcePrototype);
    TEST_ASSERT_NOT_NULL(resourceObject);
    ZrCore_Object_Init(state, resourceObject);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, physicalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(resourceObject)));
    TEST_ASSERT_NULL(physicalValue->ownershipControl);
    ZrCore_Value_Copy(state, registeredValue, physicalValue);
    record.registeredValueOffset = ZrCore_Stack_SavePointerAsOffset(
            state, frameBase);
    g_relocating_resource_drop_record = &record;
    ZrCore_Closure_ToBeClosedValueClosureNew(state, frameBase);

    TEST_ASSERT_EQUAL_UINT64(
            1u,
            ZrCore_Closure_CloseRegisteredValues(
                    state, 1u, ZR_THREAD_STATUS_INVALID, ZR_FALSE));
    g_relocating_resource_drop_record = ZR_NULL;

    frameBase = state->baseCallInfo.functionBase.valuePointer + 1u;
    registeredValue = &frameBase->value;
    physicalValue = (SZrTypeValue *)((TZrByte *)frameBase + layout.byteOffset);
    TEST_ASSERT_EQUAL_UINT32(1u, record.callCount);
    TEST_ASSERT_TRUE(record.observedClearedAlias);
    TEST_ASSERT_TRUE(record.grewStack);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(registeredValue->type));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(physicalValue->type));
    TEST_ASSERT_EQUAL_INT(
            ZR_RESOURCE_LIFECYCLE_DROPPED,
            resourceObject->super.resourceLifecycleState);

    ZrTests_Runtime_State_Destroy(state);
}

typedef struct TestCustomDropRecord {
    TZrUInt32 callCount;
    TZrBool observedFieldsBeforeFieldDrop;
} TestCustomDropRecord;

typedef struct TestNestedDropRecord {
    TZrUInt32 callCount;
    TZrUInt32 order[4];
} TestNestedDropRecord;

/* 每个嵌套字段有独立上下文，回调顺序用于证明只析构已初始化字段。 */
typedef struct TestNestedDropContext {
    TestNestedDropRecord *record;
    TZrUInt32 fieldId;
} TestNestedDropContext;

static void test_nested_drop_record(SZrState *state, TZrPtr storage, TZrPtr userData) {
    TestNestedDropContext *context = (TestNestedDropContext *)userData;

    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(storage);
    if (context == ZR_NULL || context->record == ZR_NULL ||
        context->record->callCount >= ZR_ARRAY_COUNT(context->record->order)) {
        return;
    }
    context->record->order[context->record->callCount++] = context->fieldId;
}

static void test_custom_drop_before_fields(SZrState *state, TZrPtr storage, TZrPtr userData) {
    TestCustomDropRecord *record = (TestCustomDropRecord *)userData;
    SZrTypeValue *values = (SZrTypeValue *)storage;

    ZR_UNUSED_PARAMETER(state);
    if (record == ZR_NULL || values == ZR_NULL) {
        return;
    }

    record->callCount++;
    record->observedFieldsBeforeFieldDrop =
            (TZrBool)(values[0].type != ZR_VALUE_TYPE_NULL &&
                      values[1].type != ZR_VALUE_TYPE_NULL);
}

static void test_custom_drop_runs_before_reverse_field_teardown(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrTypeLayoutField fields[2];
    SZrTypeLayoutContract contract;
    SZrTypeLayout layout;
    SZrTypeValue storage[2];
    TestCustomDropRecord record = {0};

    TEST_ASSERT_NOT_NULL(state);
    memset(fields, 0, sizeof(fields));
    memset(&contract, 0, sizeof(contract));
    ZrCore_Value_InitAsInt(state, &storage[0], 11);
    ZrCore_Value_InitAsInt(state, &storage[1], 22);

    fields[0].byteOffset = 0u;
    fields[0].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    fields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;
    fields[1].byteOffset = (TZrUInt32)sizeof(SZrTypeValue);
    fields[1].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    fields[1].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;

    contract.customDrop = test_custom_drop_before_fields;
    contract.customDropUserData = &record;
    ZrCore_TypeLayout_InitStructWithContract(
            &layout,
            (TZrUInt32)sizeof(storage),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_MOVE_ONLY,
            ZR_TYPE_LAYOUT_DROP_KIND_CUSTOM_THEN_FIELDS,
            fields,
            ZR_ARRAY_COUNT(fields),
            &contract);

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&layout));
    ZrCore_TypeLayout_DropInline(state, &layout, storage);

    TEST_ASSERT_EQUAL_UINT32(1u, record.callCount);
    TEST_ASSERT_TRUE(record.observedFieldsBeforeFieldDrop);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, storage[0].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, storage[1].type);

    ZrTests_Runtime_State_Destroy(state);
}

/* 外层看似可逐字段复制时，递归布局仍须阻止内部 move-only 字段被复制。 */
static void test_registry_aware_nested_copy_rejects_move_only_field(void) {
    SZrTypeLayoutField nestedFields[1] = {0};
    SZrTypeLayoutField outerFields[1] = {0};
    SZrTypeLayout nestedLayout;
    SZrTypeLayout outerLayout;
    const SZrTypeLayout *layouts[2] = {ZR_NULL, &nestedLayout};
    SZrTypeLayoutRegistryView registry = {layouts, ZR_ARRAY_COUNT(layouts)};
    SZrTypeValue source;
    SZrTypeValue destination;

    nestedFields[0].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    nestedFields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                            ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;
    ZrCore_TypeLayout_InitStruct(
            &nestedLayout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_MOVE_ONLY,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELDWISE,
            nestedFields,
            ZR_ARRAY_COUNT(nestedFields));

    outerFields[0].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    outerFields[0].typeLayoutIndex = 1u;
    outerFields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT;
    ZrCore_TypeLayout_InitStruct(
            &outerLayout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELDWISE,
            outerFields,
            ZR_ARRAY_COUNT(outerFields));

    memset(&source, 0x3c, sizeof(source));
    memset(&destination, 0xa5, sizeof(destination));
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&nestedLayout));
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&outerLayout));
    TEST_ASSERT_FALSE(ZrCore_TypeLayout_CopyInlineWithRegistry(
            ZR_NULL, &outerLayout, &registry, &destination, &source));
}

/* 构造失败回收以 bitmap 为准，且按正常析构的逆字段顺序执行。 */
static void test_partial_drop_uses_initialized_bitmap_in_reverse_field_order(void) {
    SZrTypeLayoutField outerFields[3] = {0};
    SZrTypeLayoutContract nestedContracts[3] = {0};
    SZrTypeLayout nestedLayouts[3];
    SZrTypeLayout outerLayout;
    const SZrTypeLayout *layouts[4] = {ZR_NULL, &nestedLayouts[0], &nestedLayouts[1], &nestedLayouts[2]};
    SZrTypeLayoutRegistryView registry = {layouts, ZR_ARRAY_COUNT(layouts)};
    TestNestedDropRecord record = {0};
    TestNestedDropContext contexts[3] = {{&record, 0u}, {&record, 1u}, {&record, 2u}};
    TZrUInt64 initializedFields[1] = {(TZrUInt64)(1u << 0u) | (TZrUInt64)(1u << 2u)};
    TZrByte storage[3] = {0};

    for (TZrUInt32 index = 0u; index < ZR_ARRAY_COUNT(nestedLayouts); index++) {
        nestedContracts[index].customDrop = test_nested_drop_record;
        nestedContracts[index].customDropUserData = &contexts[index];
        ZrCore_TypeLayout_InitStructWithContract(
                &nestedLayouts[index],
                1u,
                1u,
                ZR_TYPE_LAYOUT_COPY_KIND_MOVE_ONLY,
                ZR_TYPE_LAYOUT_DROP_KIND_CUSTOM_THEN_FIELDS,
                ZR_NULL,
                0u,
                &nestedContracts[index]);
        outerFields[index].byteOffset = index;
        outerFields[index].byteSize = 1u;
        outerFields[index].typeLayoutIndex = index + 1u;
        outerFields[index].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT;
    }
    ZrCore_TypeLayout_InitStruct(
            &outerLayout,
            (TZrUInt32)sizeof(storage),
            1u,
            ZR_TYPE_LAYOUT_COPY_KIND_MOVE_ONLY,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELDWISE,
            outerFields,
            ZR_ARRAY_COUNT(outerFields));

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_DropPartialInlineWithRegistry(
            ZR_NULL,
            &outerLayout,
            &registry,
            storage,
            initializedFields,
            ZR_ARRAY_COUNT(initializedFields)));
    TEST_ASSERT_EQUAL_UINT32(2u, record.callCount);
    TEST_ASSERT_EQUAL_UINT32(2u, record.order[0]);
    TEST_ASSERT_EQUAL_UINT32(0u, record.order[1]);
}

static void test_pod_struct_inline_copy_uses_byte_span_and_handles_overlap(void) {
    SZrTypeLayout layout;
    TZrByte buffer[32];
    TZrByte expected[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};

    memset(buffer, 0, sizeof(buffer));
    memcpy(buffer, expected, sizeof(expected));

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(expected),
            4u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CanRawCopy(&layout));
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CopyInline(ZR_NULL, &layout, buffer + 4u, buffer));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, buffer + 4u, sizeof(expected));
}

static void test_managed_struct_inline_copy_copies_and_drops_value_fields_by_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *text;
    SZrTypeLayoutField fields[1];
    SZrTypeLayout layout;
    union {
        TZrByte bytes[sizeof(SZrTypeValue)];
        SZrTypeValue value;
    } source;
    union {
        TZrByte bytes[sizeof(SZrTypeValue)];
        SZrTypeValue value;
    } destination;
    SZrTypeValue *sourceValue = &source.value;
    SZrTypeValue *destinationValue = &destination.value;

    TEST_ASSERT_NOT_NULL(state);

    text = ZrCore_String_CreateFromNative(state, "inline-managed-field");
    TEST_ASSERT_NOT_NULL(text);

    ZrCore_Value_InitAsRawObject(state, sourceValue, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    sourceValue->type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_ResetAsNull(destinationValue);

    fields[0].byteOffset = 0u;
    fields[0].byteSize = sizeof(SZrTypeValue);
    fields[0].typeLayoutIndex = 0u;
    fields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(SZrTypeValue),
            ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP,
            fields,
            1u);

    TEST_ASSERT_FALSE(ZrCore_TypeLayout_CanRawCopy(&layout));
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CopyInline(state, &layout, destination.bytes, source.bytes));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, destinationValue->type);
    TEST_ASSERT_EQUAL_PTR(sourceValue->value.object, destinationValue->value.object);

    ZrCore_TypeLayout_DropInline(state, &layout, destination.bytes);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, destinationValue->type);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_gc_only_value_field_drop_keeps_non_owned_reference_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *text;
    SZrTypeLayoutField fields[1];
    SZrTypeLayout layout;
    union {
        TZrByte bytes[sizeof(SZrTypeValue)];
        SZrTypeValue value;
    } storage;
    SZrTypeValue *value = &storage.value;

    TEST_ASSERT_NOT_NULL(state);

    text = ZrCore_String_CreateFromNative(state, "inline-gc-only-field");
    TEST_ASSERT_NOT_NULL(text);

    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    value->type = ZR_VALUE_TYPE_STRING;

    fields[0].byteOffset = 0u;
    fields[0].byteSize = sizeof(SZrTypeValue);
    fields[0].typeLayoutIndex = 0u;
    fields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(SZrTypeValue),
            ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP,
            fields,
            1u);

    TEST_ASSERT_EQUAL_UINT32(1u, layout.gcFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout.ownershipFieldCount);

    ZrCore_TypeLayout_DropInline(state, &layout, storage.bytes);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, value->type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(text), value->value.object);

    ZrCore_Value_ResetAsNull(value);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_value_layout_inline_copy_uses_value_semantics_for_struct_objects(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *prototypeName;
    SZrStructPrototype *prototype;
    SZrObject *sourceObject;
    SZrObject *copiedObject;
    SZrTypeLayout valueLayout;
    SZrTypeValue source;
    SZrTypeValue destination;

    TEST_ASSERT_NOT_NULL(state);

    prototypeName = ZrCore_String_CreateFromNative(state, "InlineValueStruct");
    TEST_ASSERT_NOT_NULL(prototypeName);
    prototype = ZrCore_StructPrototype_New(state, prototypeName);
    TEST_ASSERT_NOT_NULL(prototype);

    sourceObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    TEST_ASSERT_NOT_NULL(sourceObject);
    sourceObject->prototype = &prototype->super;
    ZrCore_Object_Init(state, sourceObject);

    ZrCore_Value_InitAsRawObject(state, &source, ZR_CAST_RAW_OBJECT_AS_SUPER(sourceObject));
    source.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Value_ResetAsNull(&destination);
    ZrCore_TypeLayout_InitValue(&valueLayout);

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CopyInline(state, &valueLayout, &destination, &source));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, destination.type);
    TEST_ASSERT_NOT_EQUAL(source.value.object, destination.value.object);

    copiedObject = ZR_CAST_OBJECT(state, destination.value.object);
    TEST_ASSERT_NOT_NULL(copiedObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_STRUCT, copiedObject->internalType);
    TEST_ASSERT_EQUAL_PTR(sourceObject->prototype, copiedObject->prototype);

    ZrCore_TypeLayout_DropInline(state, &valueLayout, &destination);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, destination.type);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_frame_layout_assigns_aligned_byte_offsets_for_inline_structs(void) {
    SZrTypeLayout valueLayout;
    SZrTypeLayout structLayout;
    SZrStackFrameLayoutSlot slots[3];
    SZrStackFrameLayout frameLayout;
    TZrUInt32 expectedSlot1;
    TZrUInt32 expectedSlot2;
    TZrUInt32 expectedFrameSize;
    TZrUInt32 expectedMaxAlign;

    ZrCore_TypeLayout_InitValue(&valueLayout);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)_Alignof(SZrTypeValue), valueLayout.byteAlign);
    ZrCore_TypeLayout_InitStruct(
            &structLayout,
            12u,
            8u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);

    slots[0].typeLayout = &valueLayout;
    slots[1].typeLayout = &structLayout;
    slots[2].typeLayout = &valueLayout;

    TEST_ASSERT_TRUE(ZrCore_StackFrameLayout_BuildSequential(&frameLayout, slots, 3u));

    expectedMaxAlign = valueLayout.byteAlign > structLayout.byteAlign ? valueLayout.byteAlign : structLayout.byteAlign;
    expectedSlot1 = test_align_up(valueLayout.byteSize, structLayout.byteAlign);
    expectedSlot2 = test_align_up(expectedSlot1 + structLayout.byteSize, valueLayout.byteAlign);
    expectedFrameSize = test_align_up(expectedSlot2 + valueLayout.byteSize, expectedMaxAlign);

    TEST_ASSERT_EQUAL_UINT32(0u, slots[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(expectedSlot1, slots[1].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(expectedSlot2, slots[2].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(expectedFrameSize, frameLayout.byteSize);
    TEST_ASSERT_EQUAL_UINT32(expectedMaxAlign, frameLayout.maxAlign);
}

static void test_stack_inline_copy_uses_byte_offsets_from_stack_base(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrTypeLayout layout;
    TZrByte pattern[8] = {0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u, 0x80u};
    TZrByte *stackBytes;
    TZrMemoryOffset sourceOffset = 3u;
    TZrMemoryOffset destinationOffset = 19u;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    stackBytes = (TZrByte *)state->stackBase.valuePointer;
    memcpy(stackBytes + sourceOffset, pattern, sizeof(pattern));

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(pattern),
            1u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);

    TEST_ASSERT_EQUAL_PTR(stackBytes + sourceOffset, ZrCore_Stack_LoadByteOffsetToAddress(state, sourceOffset));
    TEST_ASSERT_EQUAL_UINT32(sourceOffset, ZrCore_Stack_SaveByteAddressAsOffset(state, stackBytes + sourceOffset));
    TEST_ASSERT_TRUE(ZrCore_Stack_CopyInline(state, &layout, destinationOffset, sourceOffset));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pattern, stackBytes + destinationOffset, sizeof(pattern));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_stack_frame_place_resolves_byte_offset_from_frame_base(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TZrStackValuePointer frameBase;
    TZrByte *expectedAddress;
    SZrStackFramePlace place;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    frameBase = state->stackBase.valuePointer + 2;
    expectedAddress = (TZrByte *)frameBase + 12u;

    TEST_ASSERT_TRUE(ZrCore_Stack_MakeFramePlace(state, frameBase, 12u, 8u, 4u, &place));
    TEST_ASSERT_EQUAL_PTR(expectedAddress, place.address);
    TEST_ASSERT_EQUAL_UINT32(8u, place.byteSize);
    TEST_ASSERT_EQUAL_UINT32(4u, place.byteAlign);
    TEST_ASSERT_EQUAL_INT(ZrCore_Stack_SaveByteAddressAsOffset(state, expectedAddress), place.byteOffset);

    TEST_ASSERT_FALSE(ZrCore_Stack_MakeFramePlace(state, frameBase, 13u, 8u, 4u, &place));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_stack_inline_place_copy_uses_resolved_frame_places(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrTypeLayout layout;
    TZrStackValuePointer frameBase;
    SZrStackFramePlace source;
    SZrStackFramePlace destination;
    TZrByte pattern[8] = {0x90u, 0x81u, 0x72u, 0x63u, 0x54u, 0x45u, 0x36u, 0x27u};

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    frameBase = state->stackBase.valuePointer + 1;
    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(pattern),
            1u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);

    TEST_ASSERT_TRUE(ZrCore_Stack_MakeFramePlace(state, frameBase, 3u, sizeof(pattern), 1u, &source));
    TEST_ASSERT_TRUE(ZrCore_Stack_MakeFramePlace(state, frameBase, 19u, sizeof(pattern), 1u, &destination));

    memcpy(source.address, pattern, sizeof(pattern));

    TEST_ASSERT_TRUE(ZrCore_Stack_CopyInlinePlace(state, &layout, &destination, &source));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pattern, destination.address, sizeof(pattern));

    destination.byteSize = 4u;
    TEST_ASSERT_FALSE(ZrCore_Stack_CopyInlinePlace(state, &layout, &destination, &source));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_frame_slot_place_uses_function_layout_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layouts[2];
    TZrStackValuePointer frameBase;
    TZrByte *expectedAddress;
    SZrStackFramePlace place;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    layouts[0].stackSlot = 0u;
    layouts[0].byteOffset = 0u;
    layouts[0].byteSize = sizeof(SZrTypeValue);
    layouts[0].byteAlign = ZR_ALIGN_SIZE;
    layouts[0].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    layouts[0].isParameter = ZR_TRUE;
    layouts[0].reserved0 = 0u;

    layouts[1].stackSlot = 2u;
    layouts[1].byteOffset = 32u;
    layouts[1].byteSize = 16u;
    layouts[1].byteAlign = 8u;
    layouts[1].typeLayoutId = 7u;
    layouts[1].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[1].isParameter = ZR_TRUE;
    layouts[1].reserved0 = 0u;

    function.frameSlotLayouts = layouts;
    function.frameSlotLayoutLength = ZR_ARRAY_COUNT(layouts);
    function.frameByteSize = 48u;
    function.frameByteAlign = 8u;

    frameBase = state->stackBase.valuePointer + 2;
    expectedAddress = (TZrByte *)frameBase + layouts[1].byteOffset;

    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &function, frameBase, 2u, &place));
    TEST_ASSERT_EQUAL_PTR(expectedAddress, place.address);
    TEST_ASSERT_EQUAL_UINT32(layouts[1].byteSize, place.byteSize);
    TEST_ASSERT_EQUAL_UINT32(layouts[1].byteAlign, place.byteAlign);
    TEST_ASSERT_EQUAL_INT(ZrCore_Stack_SaveByteAddressAsOffset(state, expectedAddress), place.byteOffset);

    TEST_ASSERT_FALSE(ZrCore_Function_MakeFrameSlotPlace(state, &function, frameBase, 1u, &place));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_frame_slot_inline_copy_uses_source_and_destination_layouts(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction sourceFunction = {0};
    SZrFunction destinationFunction = {0};
    SZrFunctionFrameSlotLayout sourceLayouts[1];
    SZrFunctionFrameSlotLayout destinationLayouts[1];
    SZrTypeLayout layout;
    SZrStackFramePlace sourcePlace;
    SZrStackFramePlace destinationPlace;
    TZrStackValuePointer sourceFrameBase;
    TZrStackValuePointer destinationFrameBase;
    TZrByte pattern[12] = {
            0x01u, 0x13u, 0x25u, 0x37u, 0x49u, 0x5bu,
            0x6du, 0x7fu, 0x91u, 0xa3u, 0xb5u, 0xc7u};

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(pattern),
            4u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);

    sourceLayouts[0].stackSlot = 3u;
    sourceLayouts[0].byteOffset = 16u;
    sourceLayouts[0].byteSize = sizeof(pattern);
    sourceLayouts[0].byteAlign = 4u;
    sourceLayouts[0].typeLayoutId = 3u;
    sourceLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    sourceLayouts[0].isParameter = ZR_FALSE;
    sourceLayouts[0].reserved0 = 0u;

    destinationLayouts[0].stackSlot = 0u;
    destinationLayouts[0].byteOffset = 64u;
    destinationLayouts[0].byteSize = sizeof(pattern);
    destinationLayouts[0].byteAlign = 4u;
    destinationLayouts[0].typeLayoutId = 9u;
    destinationLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    destinationLayouts[0].isParameter = ZR_TRUE;
    destinationLayouts[0].reserved0 = 0u;

    sourceFunction.frameSlotLayouts = sourceLayouts;
    sourceFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(sourceLayouts);
    sourceFunction.frameByteSize = 32u;
    sourceFunction.frameByteAlign = 4u;
    destinationFunction.frameSlotLayouts = destinationLayouts;
    destinationFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(destinationLayouts);
    destinationFunction.frameByteSize = 80u;
    destinationFunction.frameByteAlign = 4u;

    sourceFrameBase = state->stackBase.valuePointer + 1;
    destinationFrameBase = state->stackBase.valuePointer + 6;

    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &sourceFunction, sourceFrameBase, 3u, &sourcePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            &destinationFunction,
            destinationFrameBase,
            0u,
            &destinationPlace));
    memcpy(sourcePlace.address, pattern, sizeof(pattern));

    TEST_ASSERT_TRUE(ZrCore_Function_CopyFrameSlotInline(
            state,
            &layout,
            &destinationFunction,
            destinationFrameBase,
            0u,
            &sourceFunction,
            sourceFrameBase,
            3u));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pattern, destinationPlace.address, sizeof(pattern));

    destinationLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    TEST_ASSERT_FALSE(ZrCore_Function_CopyFrameSlotInline(
            state,
            &layout,
            &destinationFunction,
            destinationFrameBase,
            0u,
            &sourceFunction,
            sourceFrameBase,
            3u));

    destinationLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    destinationLayouts[0].byteSize = 4u;
    TEST_ASSERT_FALSE(ZrCore_Function_CopyFrameSlotInline(
            state,
            &layout,
            &destinationFunction,
            destinationFrameBase,
            0u,
            &sourceFunction,
            sourceFrameBase,
            3u));

    ZrTests_Runtime_State_Destroy(state);
}

/* 测试解析器把帧槽的 typeLayoutId 绑定到唯一布局，用于模拟生产解析回调。 */
typedef struct TestFrameLayoutResolver {
    TZrUInt32 typeLayoutId;
    const SZrTypeLayout *layout;
} TestFrameLayoutResolver;

static const SZrTypeLayout *test_resolve_function_frame_layout(
        const SZrFunction *function,
        TZrUInt32 typeLayoutId,
        TZrPtr userData);

typedef struct TestGcValueVisit {
    TZrUInt32 count;
    SZrTypeValue *value;
} TestGcValueVisit;

/* 写入与运行时原型解析器一致的二进制视图；buffer 由调用用例持有。 */
static TZrUInt32 test_write_compiled_prototype_data(TZrByte *buffer,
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

/* 两个原型必须按解码器读取顺序相邻，才能检验嵌套字段解析。 */
static TZrUInt32 test_write_two_compiled_prototype_data(TZrByte *buffer,
                                                        TZrUInt32 bufferSize,
                                                        const SZrCompiledPrototypeInfo *firstPrototype,
                                                        const SZrCompiledMemberInfo *firstMembers,
                                                        TZrUInt32 firstMemberCount,
                                                        const SZrCompiledPrototypeInfo *secondPrototype,
                                                        const SZrCompiledMemberInfo *secondMembers,
                                                        TZrUInt32 secondMemberCount) {
    TZrUInt32 prototypeCount = 2u;
    TZrUInt32 cursor = 0u;
    TZrUInt32 firstMemberBytes = sizeof(SZrCompiledMemberInfo) * firstMemberCount;
    TZrUInt32 secondMemberBytes = sizeof(SZrCompiledMemberInfo) * secondMemberCount;

    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_NOT_NULL(firstPrototype);
    TEST_ASSERT_NOT_NULL(secondPrototype);
    TEST_ASSERT_TRUE(bufferSize >= sizeof(TZrUInt32) +
                                         sizeof(SZrCompiledPrototypeInfo) * 2u +
                                         firstMemberBytes +
                                         secondMemberBytes);

    memcpy(buffer + cursor, &prototypeCount, sizeof(prototypeCount));
    cursor += (TZrUInt32)sizeof(prototypeCount);
    memcpy(buffer + cursor, firstPrototype, sizeof(*firstPrototype));
    cursor += (TZrUInt32)sizeof(*firstPrototype);
    if (firstMemberBytes > 0u) {
        TEST_ASSERT_NOT_NULL(firstMembers);
        memcpy(buffer + cursor, firstMembers, firstMemberBytes);
        cursor += firstMemberBytes;
    }
    memcpy(buffer + cursor, secondPrototype, sizeof(*secondPrototype));
    cursor += (TZrUInt32)sizeof(*secondPrototype);
    if (secondMemberBytes > 0u) {
        TEST_ASSERT_NOT_NULL(secondMembers);
        memcpy(buffer + cursor, secondMembers, secondMemberBytes);
        cursor += secondMemberBytes;
    }
    return cursor;
}

static void test_init_compiled_struct_prototype(SZrCompiledPrototypeInfo *prototype,
                                                TZrUInt32 byteSize,
                                                TZrUInt32 byteAlign,
                                                TZrUInt32 memberCount) {
    memset(prototype, 0, sizeof(*prototype));
    prototype->type = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
    prototype->membersCount = memberCount;
    prototype->layoutByteSize = byteSize;
    prototype->layoutByteAlign = byteAlign;
}

static void test_init_string_constant(SZrState *state, SZrTypeValue *value, const char *text) {
    SZrString *string;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(value);
    TEST_ASSERT_NOT_NULL(text);

    string = ZrCore_String_CreateFromNative(state, (TZrNativeString)text);
    TEST_ASSERT_NOT_NULL(string);
    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(string));
    value->type = ZR_VALUE_TYPE_STRING;
}

/* 拒绝坏布局时输出参数也要复位，避免调用方误用上一次解析的 bitmap。 */
static void assert_constructor_bitmap_layout_rejected_and_outputs_reset(
        SZrState *state,
        const SZrFunction *function) {
    TZrUInt32 bitmapByteOffset = UINT32_MAX;
    TZrUInt32 initializedFieldWordCount = UINT32_MAX;

    TEST_ASSERT_FALSE(ZrCore_Function_GetInlineConstructorInitializedFieldBitmapLayout(
            state,
            function,
            &bitmapByteOffset,
            &initializedFieldWordCount));
    TEST_ASSERT_EQUAL_UINT32(0u, bitmapByteOffset);
    TEST_ASSERT_EQUAL_UINT32(0u, initializedFieldWordCount);
}

/* 构造器字段写入只在原型布局、帧槽及 bitmap 空间相互一致时留下初始化记录。 */
static void test_constructor_field_store_marks_runtime_initialization_bitmap(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout frameLayouts[2] = {0};
    SZrFunctionFrameSlotLayout *receiverLayout = &frameLayouts[0];
    SZrTypeLayout *receiverTypeLayout;
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[3];
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;
    TZrStackValuePointer frameBase;
    const TZrUInt64 *initializedFieldWords = ZR_NULL;
    TZrUInt32 initializedFieldWordCount = 0u;
    TZrUInt32 layoutBitmapOffset = 0u;
    TZrUInt32 layoutWordCount = 0u;
    TZrUInt32 bitmapOffset;

    TEST_ASSERT_NOT_NULL(state);
    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "x");
    test_init_string_constant(state, &constants[2], "i32");

    test_init_compiled_struct_prototype(
            &prototype,
            (TZrUInt32)sizeof(TZrInt32),
            (TZrUInt32)_Alignof(TZrInt32),
            1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.nameStringIndex = 1u;
    member.fieldTypeNameStringIndex = 2u;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(TZrInt32);

    receiverLayout->stackSlot = 0u;
    receiverLayout->byteOffset = 64u;
    receiverLayout->byteSize = (TZrUInt32)sizeof(TZrInt32);
    receiverLayout->byteAlign = (TZrUInt32)_Alignof(TZrInt32);
    receiverLayout->typeLayoutId = 0u;
    receiverLayout->slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    receiverLayout->isParameter = ZR_TRUE;
    receiverLayout->reserved0 =
            ZR_FUNCTION_FRAME_SLOT_FLAG_CONSTRUCTOR_INITIALIZATION_BITMAP;

    function.functionName = ZrCore_String_CreateFromNative(state, "constructor");
    function.stackSize = 2u;
    function.frameSlotLayouts = frameLayouts;
    function.frameSlotLayoutLength = 1u;
    bitmapOffset = test_align_up(
            receiverLayout->byteOffset + receiverLayout->byteSize,
            (TZrUInt32)_Alignof(TZrUInt64));
    function.frameByteSize = bitmapOffset + (TZrUInt32)sizeof(TZrUInt64);
    function.frameByteAlign = (TZrUInt32)_Alignof(TZrUInt64);
    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    TEST_ASSERT_TRUE(ZrCore_Function_GetInlineConstructorInitializedFieldBitmapLayout(
            state, &function, &layoutBitmapOffset, &layoutWordCount));
    TEST_ASSERT_EQUAL_UINT32(bitmapOffset, layoutBitmapOffset);
    TEST_ASSERT_EQUAL_UINT32(1u, layoutWordCount);

    receiverTypeLayout = &function.prototypeFrameTypeLayouts[0];
    receiverTypeLayout->layoutHash ^= UINT64_C(1);
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    receiverTypeLayout->layoutHash ^= UINT64_C(1);

    receiverTypeLayout->cTypeId = receiverLayout->typeLayoutId + 1u;
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    receiverTypeLayout->cTypeId = receiverLayout->typeLayoutId;

    receiverTypeLayout->byteSize += receiverTypeLayout->byteAlign;
    receiverTypeLayout->layoutHash = ZrCore_TypeLayout_ComputeHash(receiverTypeLayout);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(receiverTypeLayout));
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    receiverTypeLayout->byteSize = receiverLayout->byteSize;
    receiverTypeLayout->layoutHash = ZrCore_TypeLayout_ComputeHash(receiverTypeLayout);

    receiverTypeLayout->byteAlign = receiverLayout->byteAlign == 1u
            ? 2u
            : receiverLayout->byteAlign / 2u;
    receiverTypeLayout->layoutHash = ZrCore_TypeLayout_ComputeHash(receiverTypeLayout);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(receiverTypeLayout));
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    receiverTypeLayout->byteAlign = receiverLayout->byteAlign;
    receiverTypeLayout->layoutHash = ZrCore_TypeLayout_ComputeHash(receiverTypeLayout);

    function.frameByteSize = bitmapOffset;
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    initializedFieldWords = (const TZrUInt64 *)(const void *)&function;
    initializedFieldWordCount = UINT32_MAX;
    TEST_ASSERT_FALSE(ZrCore_Function_GetInlineConstructorInitializedFieldBitmap(
            state,
            &function,
            state->stackBase.valuePointer,
            &initializedFieldWords,
            &initializedFieldWordCount));
    TEST_ASSERT_NULL(initializedFieldWords);
    TEST_ASSERT_EQUAL_UINT32(0u, initializedFieldWordCount);
    function.frameByteSize = bitmapOffset + (TZrUInt32)sizeof(TZrUInt64);

    frameLayouts[1].stackSlot = 1u;
    frameLayouts[1].byteOffset = receiverLayout->byteOffset + receiverLayout->byteSize;
    frameLayouts[1].byteSize = receiverLayout->byteSize;
    frameLayouts[1].byteAlign = receiverLayout->byteAlign;
    frameLayouts[1].typeLayoutId = receiverLayout->typeLayoutId;
    frameLayouts[1].slotKind = receiverLayout->slotKind;
    function.frameSlotLayoutLength = 2u;
    TEST_ASSERT_TRUE(ZrCore_Function_GetInlineConstructorInitializedFieldBitmapLayout(
            state, &function, &layoutBitmapOffset, &layoutWordCount));
    frameLayouts[1].reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                                ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS;
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    frameLayouts[1].reserved0 |= ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS;
    assert_constructor_bitmap_layout_rejected_and_outputs_reset(state, &function);
    frameLayouts[1].reserved0 = 0u;
    function.frameSlotLayoutLength = 1u;

    frameBase = state->stackBase.valuePointer + 2u;
    memset((TZrByte *)frameBase, 0, function.frameByteSize);
    TEST_ASSERT_TRUE(ZrCore_Function_MarkInlineConstructorFieldInitialized(
            state,
            &function,
            frameBase,
            0u,
            ZR_CAST_STRING(state, constants[1].value.object)));
    TEST_ASSERT_TRUE(ZrCore_Function_GetInlineConstructorInitializedFieldBitmap(
            state,
            &function,
            frameBase,
            &initializedFieldWords,
            &initializedFieldWordCount));
    TEST_ASSERT_EQUAL_UINT32(1u, initializedFieldWordCount);
    TEST_ASSERT_NOT_NULL(initializedFieldWords);
    TEST_ASSERT_EQUAL_HEX64(UINT64_C(1), initializedFieldWords[0]);

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

/* 异常退出的半成品结构只回收已写字段，不能调用要求完整对象的自定义析构。 */
static void test_constructor_unwind_drops_only_initialized_fields_without_custom_drop(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout receiverLayout = {0};
    SZrFunctionFrameSlotLayout duplicateBitmapLayouts[2];
    SZrTypeLayoutField fields[3] = {0};
    SZrTypeLayoutContract contract = {0};
    SZrTypeLayout layout;
    TestFrameLayoutResolver resolver;
    TestCustomDropRecord customDrop = {0};
    TZrStackValuePointer frameBase;
    SZrTypeValue *storage;
    TZrUInt64 *initializedFieldWords;
    TZrUInt32 bitmapOffset;

    TEST_ASSERT_NOT_NULL(state);
    for (TZrUInt32 index = 0u; index < ZR_ARRAY_COUNT(fields); index++) {
        fields[index].byteOffset = index * (TZrUInt32)sizeof(SZrTypeValue);
        fields[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        fields[index].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                              ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;
    }
    contract.customDrop = test_custom_drop_before_fields;
    contract.customDropUserData = &customDrop;
    ZrCore_TypeLayout_InitStructWithContract(
            &layout,
            (TZrUInt32)(sizeof(SZrTypeValue) * ZR_ARRAY_COUNT(fields)),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_MOVE_ONLY,
            ZR_TYPE_LAYOUT_DROP_KIND_CUSTOM_THEN_FIELDS,
            fields,
            ZR_ARRAY_COUNT(fields),
            &contract);

    receiverLayout.stackSlot = 0u;
    receiverLayout.byteOffset = 64u;
    receiverLayout.byteSize = layout.byteSize;
    receiverLayout.byteAlign = layout.byteAlign;
    receiverLayout.typeLayoutId = 41u;
    receiverLayout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    receiverLayout.isParameter = ZR_TRUE;
    receiverLayout.reserved0 =
            ZR_FUNCTION_FRAME_SLOT_FLAG_CONSTRUCTOR_INITIALIZATION_BITMAP;
    bitmapOffset = test_align_up(
            receiverLayout.byteOffset + receiverLayout.byteSize,
            (TZrUInt32)_Alignof(TZrUInt64));

    function.functionName = ZrCore_String_CreateFromNative(state, "constructor");
    function.stackSize = 2u;
    function.frameSlotLayouts = &receiverLayout;
    function.frameSlotLayoutLength = 1u;
    function.frameByteSize = bitmapOffset + (TZrUInt32)sizeof(TZrUInt64);
    function.frameByteAlign = (TZrUInt32)ZR_ALIGN_SIZE;
    resolver.typeLayoutId = receiverLayout.typeLayoutId;
    resolver.layout = &layout;

    frameBase = state->stackBase.valuePointer + 2u;
    memset((TZrByte *)frameBase, 0, function.frameByteSize);
    storage = (SZrTypeValue *)((TZrByte *)frameBase + receiverLayout.byteOffset);
    ZrCore_Value_InitAsInt(state, &storage[0], 10);
    ZrCore_Value_InitAsInt(state, &storage[1], 20);
    ZrCore_Value_InitAsInt(state, &storage[2], 30);
    initializedFieldWords = (TZrUInt64 *)((TZrByte *)frameBase + bitmapOffset);
    initializedFieldWords[0] = UINT64_C(1) | (UINT64_C(1) << 2u);

    layout.byteSize += layout.byteAlign;
    layout.layoutHash = ZrCore_TypeLayout_ComputeHash(&layout);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&layout));
    TEST_ASSERT_FALSE(ZrCore_Function_DropInlineFrameValuesOnUnwind(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT32(0u, customDrop.callCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[0].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[1].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[2].type);
    layout.byteSize = receiverLayout.byteSize;
    layout.layoutHash = ZrCore_TypeLayout_ComputeHash(&layout);

    layout.byteAlign = receiverLayout.byteAlign == 1u
            ? 2u
            : receiverLayout.byteAlign / 2u;
    layout.layoutHash = ZrCore_TypeLayout_ComputeHash(&layout);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&layout));
    TEST_ASSERT_FALSE(ZrCore_Function_DropInlineFrameValuesOnUnwind(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT32(0u, customDrop.callCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[0].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[1].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[2].type);
    layout.byteAlign = receiverLayout.byteAlign;
    layout.layoutHash = ZrCore_TypeLayout_ComputeHash(&layout);

    duplicateBitmapLayouts[0] = receiverLayout;
    duplicateBitmapLayouts[1] = receiverLayout;
    duplicateBitmapLayouts[1].stackSlot = 1u;
    duplicateBitmapLayouts[1].byteOffset = 0u;
    function.frameSlotLayouts = duplicateBitmapLayouts;
    function.frameSlotLayoutLength = ZR_ARRAY_COUNT(duplicateBitmapLayouts);
    TEST_ASSERT_FALSE(ZrCore_Function_DropInlineFrameValuesOnUnwind(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT32(0u, customDrop.callCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[0].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[1].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[2].type);
    function.frameSlotLayouts = &receiverLayout;
    function.frameSlotLayoutLength = 1u;

    TEST_ASSERT_TRUE(ZrCore_Function_DropInlineFrameValuesOnUnwind(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT32(0u, customDrop.callCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, storage[0].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storage[1].type);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, storage[2].type);

    ZrTests_Runtime_State_Destroy(state);
}

/* 给由 VM 持有的函数安装字段布局元数据；分配的布局随函数释放。 */
static void test_install_managed_value_inline_frame_metadata(SZrState *state,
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
    layouts[0].byteAlign = ZR_ALIGN_SIZE;
    layouts[0].typeLayoutId = 0u;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[0].isParameter = ZR_FALSE;
    layouts[0].reserved0 = 0u;

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(SZrTypeValue), ZR_ALIGN_SIZE, 1u);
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
    function->frameByteAlign = ZR_ALIGN_SIZE;
    function->stackSize = stackSlot + 1u;
    function->prototypeData = prototypeData;
    function->prototypeDataLength = test_write_compiled_prototype_data(
            prototypeData,
            prototypeDataLength,
            &prototype,
            &member,
            1u);
    function->prototypeCount = 1u;
}

/* 帧 GC、复制和回收通过此回调取得测试构造的布局，ID 不匹配时拒绝解析。 */
static const SZrTypeLayout *test_resolve_function_frame_layout(const SZrFunction *function,
                                                               TZrUInt32 typeLayoutId,
                                                               TZrPtr userData) {
    const TestFrameLayoutResolver *resolver = (const TestFrameLayoutResolver *)userData;
    (void)function;

    if (resolver == ZR_NULL || resolver->typeLayoutId != typeLayoutId) {
        return ZR_NULL;
    }

    return resolver->layout;
}

static void test_visit_gc_value(struct SZrState *state, SZrTypeValue *value, TZrPtr userData) {
    TestGcValueVisit *visit = (TestGcValueVisit *)userData;
    (void)state;

    if (visit == ZR_NULL) {
        return;
    }

    visit->count++;
    visit->value = value;
}

static void test_count_frame_alias_drop(
        struct SZrState *state,
        TZrPtr storage,
        TZrPtr userData) {
    TZrUInt32 *count = (TZrUInt32 *)userData;
    (void)state;
    (void)storage;
    if (count != ZR_NULL) {
        (*count)++;
    }
}

static void test_registry_aware_nested_gc_visit_reaches_nested_value_storage(void) {
    SZrTypeLayoutField nestedField = {0};
    SZrTypeLayoutField outerField = {0};
    SZrTypeLayoutContract nestedContract = {0};
    SZrTypeLayout nestedLayout;
    SZrTypeLayout outerLayout;
    const SZrTypeLayout *layouts[2] = {ZR_NULL, &nestedLayout};
    SZrTypeLayoutRegistryView registry = {layouts, ZR_ARRAY_COUNT(layouts)};
    TZrUInt32 nestedGcOffset = 0U;
    SZrTypeValue storage;
    TestGcValueVisit visit = {0};

    nestedField.byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    nestedField.flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                        ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;
    nestedContract.gcScanKind = ZR_TYPE_LAYOUT_GC_SCAN_MAPPED;
    nestedContract.gcFieldOffsets = &nestedGcOffset;
    nestedContract.gcFieldCount = 1U;
    ZrCore_TypeLayout_InitStructWithContract(
            &nestedLayout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            &nestedField,
            1U,
            &nestedContract);

    outerField.byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    outerField.typeLayoutIndex = 1U;
    outerField.flags = ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT;
    ZrCore_TypeLayout_InitStruct(
            &outerLayout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            &outerField,
            1U);
    ZrCore_Value_ResetAsNull(&storage);

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_VisitGcValuesWithRegistry(
            ZR_NULL,
            &outerLayout,
            &registry,
            &storage,
            test_visit_gc_value,
            &visit));
    TEST_ASSERT_EQUAL_UINT32(1U, visit.count);
    TEST_ASSERT_EQUAL_PTR(&storage, visit.value);
}

/* A table with the managed fields of the layout itself does not hide those of a nested union. */
static void test_gc_visit_reaches_nested_union_after_direct_field(void) {
    SZrTypeLayoutField unionFields[2] = {0};
    SZrTypeLayoutField outerFields[2] = {0};
    SZrTypeLayoutContract outerContract = {0};
    SZrTypeLayout unionLayout;
    SZrTypeLayout outerLayout;
    const SZrTypeLayout *layouts[2] = {ZR_NULL, &unionLayout};
    SZrTypeLayoutRegistryView registry = {layouts, ZR_ARRAY_COUNT(layouts)};
    TZrUInt32 directGcOffset = 0u;
    SZrTypeValue storage[3];
    TestGcValueVisit visit = {0};

    /* Two variants use the same place. The tag of the union is in front of it. */
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        unionFields[index].byteOffset = (TZrUInt32)sizeof(SZrTypeValue);
        unionFields[index].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
        unionFields[index].activeTag = index;
        unionFields[index].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT | ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;
    }
    ZrCore_TypeLayout_InitUnion(&unionLayout, (TZrUInt32)(2u * sizeof(SZrTypeValue)), (TZrUInt32)ZR_ALIGN_SIZE, 0u, 1u,
                                ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE, ZR_TYPE_LAYOUT_DROP_KIND_NONE, unionFields, 2u);

    outerFields[0].byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    outerFields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT | ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;
    outerFields[1].byteOffset = (TZrUInt32)sizeof(SZrTypeValue);
    outerFields[1].byteSize = (TZrUInt32)(2u * sizeof(SZrTypeValue));
    outerFields[1].typeLayoutIndex = 1u;
    outerFields[1].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT;
    outerContract.gcScanKind = ZR_TYPE_LAYOUT_GC_SCAN_MAPPED;
    outerContract.gcFieldOffsets = &directGcOffset;
    outerContract.gcFieldCount = 1u;
    ZrCore_TypeLayout_InitStructWithContract(&outerLayout, (TZrUInt32)sizeof(storage), (TZrUInt32)ZR_ALIGN_SIZE,
                                             ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE, ZR_TYPE_LAYOUT_DROP_KIND_NONE,
                                             outerFields, 2u, &outerContract);
    memset(storage, 0, sizeof(storage));
    *(TZrUInt8 *)&storage[1] = 1u;

    TEST_ASSERT_TRUE(ZrCore_TypeLayout_Validate(&outerLayout));
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_VisitGcValuesWithRegistry(
            ZR_NULL, &outerLayout, &registry, storage, test_visit_gc_value, &visit));
    TEST_ASSERT_EQUAL_UINT32(2u, visit.count);
    TEST_ASSERT_EQUAL_PTR(&storage[2], visit.value);
}

static const SZrTypeLayout *test_resolve_metadata_registry_layout(
        const SZrFunction *function,
        TZrUInt32 typeLayoutId,
        TZrPtr userData) {
    ZR_UNUSED_PARAMETER(userData);
    return ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(function, typeLayoutId);
}

/* AOT 注册表与函数元数据须共同解析嵌套布局，供帧 GC 和析构递归使用。 */
static void test_function_frame_uses_metadata_registry_for_nested_gc_and_drop(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout frameSlot = {0};
    SZrTypeLayoutField nestedField = {0};
    SZrTypeLayoutField outerField = {0};
    SZrTypeLayoutContract nestedContract = {0};
    SZrTypeLayout nestedLayout;
    SZrTypeLayout outerLayout;
    const SZrTypeLayout *layouts[2] = {&outerLayout, &nestedLayout};
    SZrAotCodeRegistration registration = {0};
    TZrUInt32 nestedGcOffset = 0U;
    TZrUInt32 dropCount = 0U;
    TZrStackValuePointer frameBase;
    SZrTypeValue *nestedValue;
    TestGcValueVisit visit = {0};

    TEST_ASSERT_NOT_NULL(state);
    nestedField.byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    nestedField.flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                        ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;
    nestedContract.gcScanKind = ZR_TYPE_LAYOUT_GC_SCAN_MAPPED;
    nestedContract.gcFieldOffsets = &nestedGcOffset;
    nestedContract.gcFieldCount = 1U;
    nestedContract.customDrop = test_count_frame_alias_drop;
    nestedContract.customDropUserData = &dropCount;
    ZrCore_TypeLayout_InitStructWithContract(
            &nestedLayout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_CUSTOM_THEN_FIELDS,
            &nestedField,
            1U,
            &nestedContract);

    outerField.byteSize = nestedLayout.byteSize;
    outerField.typeLayoutIndex = 1U;
    outerField.flags = ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT;
    ZrCore_TypeLayout_InitStruct(
            &outerLayout,
            nestedLayout.byteSize,
            nestedLayout.byteAlign,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELDWISE,
            &outerField,
            1U);

    registration.typeLayouts = layouts;
    registration.typeLayoutCount = ZR_ARRAY_COUNT(layouts);
    function.metadataCodeRegistration = &registration;
    function.metadataTypeLayoutCount = ZR_ARRAY_COUNT(layouts);
    frameSlot.byteOffset = 64U;
    frameSlot.byteSize = outerLayout.byteSize;
    frameSlot.byteAlign = outerLayout.byteAlign;
    frameSlot.typeLayoutId = 0U;
    frameSlot.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    function.frameSlotLayouts = &frameSlot;
    function.frameSlotLayoutLength = 1U;
    function.frameByteSize = frameSlot.byteOffset + frameSlot.byteSize;
    function.frameByteAlign = frameSlot.byteAlign;
    frameBase = state->stackBase.valuePointer + 2U;
    nestedValue = (SZrTypeValue *)((TZrByte *)frameBase + frameSlot.byteOffset);
    ZrCore_Value_ResetAsNull(nestedValue);

    TEST_ASSERT_TRUE(ZrCore_Function_VisitInlineFrameGcValues(
            state,
            &function,
            frameBase,
            test_resolve_metadata_registry_layout,
            ZR_NULL,
            test_visit_gc_value,
            &visit));
    TEST_ASSERT_EQUAL_UINT32(1U, visit.count);
    TEST_ASSERT_EQUAL_PTR(nestedValue, visit.value);
    TEST_ASSERT_TRUE(ZrCore_Function_DropInlineFrameValues(
            state,
            &function,
            frameBase,
            test_resolve_metadata_registry_layout,
            ZR_NULL));
    TEST_ASSERT_EQUAL_UINT32(1U, dropCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* 同一物理结构的别名槽不应重复参与 GC 遍历或析构。 */
static void test_function_frame_alias_is_not_scanned_or_dropped_twice(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layouts[2];
    SZrTypeLayoutField field;
    SZrTypeLayoutContract contract;
    SZrTypeLayout layout;
    TestFrameLayoutResolver resolver;
    TestGcValueVisit visit = {0};
    TZrUInt32 gcOffset = 0U;
    TZrUInt32 dropCount = 0U;
    TZrStackValuePointer frameBase;

    TEST_ASSERT_NOT_NULL(state);
    memset(layouts, 0, sizeof(layouts));
    memset(&field, 0, sizeof(field));
    memset(&contract, 0, sizeof(contract));
    field.byteSize = (TZrUInt32)sizeof(SZrTypeValue);
    field.flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                  ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE;
    contract.gcScanKind = ZR_TYPE_LAYOUT_GC_SCAN_MAPPED;
    contract.gcFieldOffsets = &gcOffset;
    contract.gcFieldCount = 1U;
    contract.customDrop = test_count_frame_alias_drop;
    contract.customDropUserData = &dropCount;
    ZrCore_TypeLayout_InitStructWithContract(
            &layout,
            (TZrUInt32)sizeof(SZrTypeValue),
            (TZrUInt32)ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELDWISE,
            ZR_TYPE_LAYOUT_DROP_KIND_CUSTOM_THEN_FIELDS,
            &field,
            1U,
            &contract);

    layouts[0].stackSlot = 0U;
    layouts[0].byteOffset = 64U;
    layouts[0].byteSize = layout.byteSize;
    layouts[0].byteAlign = layout.byteAlign;
    layouts[0].typeLayoutId = 7U;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[1] = layouts[0];
    layouts[1].stackSlot = 1U;
    layouts[1].reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS;
    function.frameSlotLayouts = layouts;
    function.frameSlotLayoutLength = ZR_ARRAY_COUNT(layouts);
    function.frameByteSize = layouts[0].byteOffset + layouts[0].byteSize;
    function.frameByteAlign = layout.byteAlign;
    frameBase = state->stackBase.valuePointer + 2U;
    ZrCore_Value_ResetAsNull((SZrTypeValue *)((TZrByte *)frameBase + layouts[0].byteOffset));

    resolver.typeLayoutId = 7U;
    resolver.layout = &layout;
    TEST_ASSERT_TRUE(ZrCore_Function_VisitInlineFrameGcValues(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver,
            test_visit_gc_value,
            &visit));
    TEST_ASSERT_EQUAL_UINT32(1U, visit.count);
    TEST_ASSERT_TRUE(ZrCore_Function_DropInlineFrameValues(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT32(1U, dropCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_accepts_pod_struct_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo)];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    test_init_compiled_struct_prototype(&prototype, 24u, 8u, 0u);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            ZR_NULL,
            0u);
    function.prototypeCount = 1u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_KIND_STRUCT, layout->kind);
    TEST_ASSERT_EQUAL_UINT32(24u, layout->byteSize);
    TEST_ASSERT_EQUAL_UINT32(8u, layout->byteAlign);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->fieldCount);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CanRawCopy(layout));
    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 1u, state));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

typedef struct TestVisitedFields {
    TZrUInt32 count;
    SZrFunctionFrameFieldLayout layouts[2];
} TestVisitedFields;

static TZrBool test_record_visited_field(SZrState *state,
                                         const SZrFunction *function,
                                         TZrUInt32 typeLayoutId,
                                         SZrString *fieldName,
                                         const SZrFunctionFrameFieldLayout *fieldLayout,
                                         TZrPtr userData) {
    TestVisitedFields *visited = (TestVisitedFields *)userData;

    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(function);
    ZR_UNUSED_PARAMETER(typeLayoutId);
    TEST_ASSERT_LESS_THAN_UINT32(2u, visited->count);
    TEST_ASSERT_EQUAL_STRING(visited->count == 0u ? "x" : "s", ZrCore_String_GetNativeString(fieldName));
    visited->layouts[visited->count++] = *fieldLayout;
    return ZR_TRUE;
}

/* Fields are resolved once and then read from the cache, which goes away with the type layouts. */
static void test_function_prototype_field_layouts_are_cached(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo members[2];
    SZrTypeValue constants[6];
    SZrFunctionFrameFieldLayout field;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + 2u * sizeof(SZrCompiledMemberInfo)];
    } data;

    TEST_ASSERT_NOT_NULL(state);
    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "x");
    test_init_string_constant(state, &constants[2], "i64");
    test_init_string_constant(state, &constants[3], "s");
    test_init_string_constant(state, &constants[4], "string");
    test_init_string_constant(state, &constants[5], "missing");
    memset(members, 0, sizeof(members));
    members[0].memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    members[0].nameStringIndex = 1u;
    members[0].fieldTypeNameStringIndex = 2u;
    members[0].fieldSize = (TZrUInt32)sizeof(TZrInt64);
    members[1].memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    members[1].nameStringIndex = 3u;
    members[1].fieldTypeNameStringIndex = 4u;
    members[1].fieldOffset = (TZrUInt32)ZR_ALIGN_SIZE;
    members[1].fieldSize = (TZrUInt32)sizeof(SZrTypeValue);
    test_init_compiled_struct_prototype(
            &prototype, (TZrUInt32)(ZR_ALIGN_SIZE + sizeof(SZrTypeValue)), (TZrUInt32)ZR_ALIGN_SIZE, 2u);
    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes, (TZrUInt32)sizeof(data.bytes), &prototype, members, 2u);
    function.prototypeCount = 1u;

    TEST_ASSERT_NULL(function.prototypeFrameFieldCaches);
    for (TZrUInt32 round = 0u; round < 2u; round++) {
        TestVisitedFields visited = {0};
        struct SZrFunctionFrameFieldCache *cache;

        TEST_ASSERT_TRUE(ZrCore_Function_VisitPrototypeFrameFieldLayouts(
                state, &function, 0u, test_record_visited_field, &visited));
        TEST_ASSERT_EQUAL_UINT32(2u, visited.count);
        TEST_ASSERT_TRUE(visited.layouts[0].isPrimitivePod);
        TEST_ASSERT_EQUAL_UINT32(0u, visited.layouts[0].byteOffset);
        TEST_ASSERT_TRUE(visited.layouts[1].isValueSlot);
        TEST_ASSERT_EQUAL_UINT32(ZR_ALIGN_SIZE, visited.layouts[1].byteOffset);
        TEST_ASSERT_NOT_NULL(function.prototypeFrameFieldCaches);
        cache = function.prototypeFrameFieldCaches[0];
        TEST_ASSERT_NOT_NULL(cache);

        TEST_ASSERT_TRUE(ZrCore_Function_ResolvePrototypeFrameFieldLayout(
                state, &function, 0u, ZR_CAST_STRING(state, constants[3].value.object), &field));
        TEST_ASSERT_EQUAL_UINT32(ZR_ALIGN_SIZE, field.byteOffset);
        TEST_ASSERT_TRUE(field.isValueSlot);
        TEST_ASSERT_FALSE(ZrCore_Function_ResolvePrototypeFrameFieldLayout(
                state, &function, 0u, ZR_CAST_STRING(state, constants[5].value.object), &field));
        TEST_ASSERT_EQUAL_PTR(cache, function.prototypeFrameFieldCaches[0]);
        if (round == 0u) {
            ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
            TEST_ASSERT_NULL(function.prototypeFrameFieldCaches);
        }
    }

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static SZrObjectPrototype *test_cast_to_struct(SZrState *state, SZrFunction *caller, SZrTypeValue *typeName) {
    SZrObject *sourceObject = ZrCore_Object_New(state, ZR_NULL);
    SZrTypeValue source;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(sourceObject);
    ZrCore_Object_Init(state, sourceObject);
    ZrCore_Value_InitAsRawObject(state, &source, ZR_CAST_RAW_OBJECT_AS_SUPER(sourceObject));
    source.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Value_ResetAsNull(&result);
    state->callInfoList->metadataFunction = caller;
    TEST_ASSERT_TRUE(ZrCore_Execution_ToStruct(state, state->callInfoList, &result, &source, typeName));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    return ZR_CAST_OBJECT(state, result.value.object)->prototype;
}

/* A cast finds the caller's own private type, and sets the caller's types up only when that is needed. */
static void test_cast_reuses_the_types_of_the_calling_function(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *functions[2];
    SZrObjectPrototype *prototypes[2];
    SZrCompiledPrototypeInfo info;
    SZrTypeValue constants[2];
    SZrCallInfo callInfo;
    TZrStackValuePointer base;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo)];
    } data;
    TZrUInt32 dataLength;

    TEST_ASSERT_NOT_NULL(state);
    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "PrivatePair");
    test_init_compiled_struct_prototype(&info, 8u, 8u, 0u);
    info.nameStringIndex = 1u;
    info.accessModifier = ZR_ACCESS_CONSTANT_PRIVATE;
    dataLength = test_write_compiled_prototype_data(data.bytes, (TZrUInt32)sizeof(data.bytes), &info, ZR_NULL, 0u);
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        functions[index] = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(functions[index]);
        functions[index]->constantValueList = constants;
        functions[index]->constantValueLength = ZR_ARRAY_COUNT(constants);
        functions[index]->prototypeData = data.bytes;
        functions[index]->prototypeDataLength = dataLength;
        functions[index]->prototypeCount = 1u;
    }

    base = ZrCore_Function_CheckStackAndGc(state, 4u, state->stackTop.valuePointer);
    memset(&callInfo, 0, sizeof(callInfo));
    callInfo.functionBase.valuePointer = base;
    callInfo.functionTop.valuePointer = base + 2;
    callInfo.callStatus = ZR_CALL_STATUS_NONE;
    callInfo.previous = &state->baseCallInfo;
    state->callInfoList = &callInfo;
    state->stackTop.valuePointer = base + 2;

    prototypes[0] = test_cast_to_struct(state, functions[0], &constants[1]);
    TEST_ASSERT_NOT_NULL(prototypes[0]);
    TEST_ASSERT_EQUAL_PTR(functions[0]->prototypeInstances[0], prototypes[0]);

    /* Setting the types up again would restore this number from the compiled data. */
    prototypes[0]->nextPropertyIdentity = 77u;
    TEST_ASSERT_EQUAL_PTR(prototypes[0], test_cast_to_struct(state, functions[0], &constants[1]));
    TEST_ASSERT_EQUAL_UINT32(77u, prototypes[0]->nextPropertyIdentity);

    /* Another file's private type has the same name, so the two replace each other in the global table. */
    prototypes[1] = test_cast_to_struct(state, functions[1], &constants[1]);
    TEST_ASSERT_NOT_NULL(prototypes[1]);
    TEST_ASSERT_EQUAL_PTR(functions[1]->prototypeInstances[0], prototypes[1]);
    TEST_ASSERT_TRUE(prototypes[0] != prototypes[1]);
    TEST_ASSERT_EQUAL_PTR(prototypes[0], test_cast_to_struct(state, functions[0], &constants[1]));
    TEST_ASSERT_EQUAL_PTR(prototypes[1], test_cast_to_struct(state, functions[1], &constants[1]));

    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = base;
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        functions[index]->constantValueList = ZR_NULL;
        functions[index]->constantValueLength = 0u;
        functions[index]->prototypeData = ZR_NULL;
        functions[index]->prototypeDataLength = 0u;
        functions[index]->prototypeCount = 0u;
    }
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_accepts_primitive_scalar_field_as_pod(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[3];
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "i32");

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(TZrInt32), (TZrUInt32)sizeof(TZrInt32), 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldTypeNameStringIndex = 1u;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(TZrInt32);

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->fieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->fields[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(sizeof(TZrInt32), layout->fields[0].byteSize);
    TEST_ASSERT_TRUE(ZrCore_TypeLayout_CanRawCopy(layout));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_builds_managed_value_field_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(SZrTypeValue), ZR_ALIGN_SIZE, 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);
    member.ownershipQualifier = 1u;
    member.callsClose = 1u;
    member.callsDestructor = 1u;

    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_KIND_STRUCT, layout->kind);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY, layout->copyKind);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP, layout->dropKind);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->fieldCount);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->gcFieldCount);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->ownershipFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->fields[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(sizeof(SZrTypeValue), layout->fields[0].byteSize);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT) != 0u);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE) != 0u);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE) != 0u);

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_builds_gc_value_field_for_value_sized_reference_type(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[3];
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "string");

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(SZrTypeValue), ZR_ALIGN_SIZE, 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldTypeNameStringIndex = 1u;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY, layout->copyKind);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_DROP_KIND_NONE, layout->dropKind);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->fieldCount);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->gcFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->ownershipFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->fields[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(sizeof(SZrTypeValue), layout->fields[0].byteSize);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT) != 0u);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE) != 0u);
    TEST_ASSERT_FALSE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE) != 0u);

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

/* 管理字段在嵌套结构中的偏移要投影到父布局，供父帧直接扫描和释放。 */
static void test_function_prototype_type_layout_resolver_flattens_nested_managed_struct_fields(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo parentPrototype;
    SZrCompiledPrototypeInfo childPrototype;
    SZrCompiledMemberInfo parentMember;
    SZrCompiledMemberInfo childMember;
    SZrTypeValue constants[3];
    SZrString *parentName;
    SZrString *childName;
    enum {
        parentFieldOffset = 8u
    };
    TZrUInt32 parentLayoutByteSize = parentFieldOffset + (TZrUInt32)sizeof(SZrTypeValue);
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) +
                      sizeof(SZrCompiledPrototypeInfo) * 2u +
                      sizeof(SZrCompiledMemberInfo) * 2u];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    parentName = ZrCore_String_CreateFromNative(state, "NestedInlineParent");
    childName = ZrCore_String_CreateFromNative(state, "NestedInlineChild");
    TEST_ASSERT_NOT_NULL(parentName);
    TEST_ASSERT_NOT_NULL(childName);
    ZrCore_Value_InitAsRawObject(state, &constants[0], ZR_CAST_RAW_OBJECT_AS_SUPER(parentName));
    constants[0].type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &constants[1], ZR_CAST_RAW_OBJECT_AS_SUPER(childName));
    constants[1].type = ZR_VALUE_TYPE_STRING;
    test_init_string_constant(state, &constants[2], "int");

    test_init_compiled_struct_prototype(&parentPrototype, parentLayoutByteSize, ZR_ALIGN_SIZE, 1u);
    parentPrototype.nameStringIndex = 0u;
    test_init_compiled_struct_prototype(&childPrototype, (TZrUInt32)sizeof(SZrTypeValue), ZR_ALIGN_SIZE, 1u);
    childPrototype.nameStringIndex = 1u;

    memset(&parentMember, 0, sizeof(parentMember));
    parentMember.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    parentMember.fieldTypeNameStringIndex = 1u;
    parentMember.fieldOffset = parentFieldOffset;
    parentMember.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);

    memset(&childMember, 0, sizeof(childMember));
    childMember.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    childMember.fieldOffset = 0u;
    childMember.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);
    childMember.ownershipQualifier = 1u;

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_two_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &parentPrototype,
            &parentMember,
            1u,
            &childPrototype,
            &childMember,
            1u);
    function.prototypeCount = 2u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY, layout->copyKind);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP, layout->dropKind);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->fieldCount);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->gcFieldCount);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->ownershipFieldCount);
    TEST_ASSERT_EQUAL_UINT32(parentFieldOffset, layout->fields[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(sizeof(SZrTypeValue), layout->fields[0].byteSize);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT) != 0u);

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

/* POD 子结构保留嵌套布局身份，但不凭子结构的字节宽度误判为托管值槽。 */
static void test_function_prototype_type_layout_resolver_marks_nested_inline_struct_field(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo parentPrototype;
    SZrCompiledPrototypeInfo childPrototype;
    SZrCompiledMemberInfo parentMember;
    SZrCompiledMemberInfo childMember;
    SZrTypeValue constants[3];
    SZrString *parentName;
    SZrString *childName;
    enum {
        childLayoutIndex = 1u,
        pointByteSize = sizeof(TZrInt64) * 2u
    };
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) +
                      sizeof(SZrCompiledPrototypeInfo) * 2u +
                      sizeof(SZrCompiledMemberInfo) * 2u];
    } data;
    const SZrTypeLayout *layout;

    TEST_ASSERT_NOT_NULL(state);

    parentName = ZrCore_String_CreateFromNative(state, "InlineBox");
    childName = ZrCore_String_CreateFromNative(state, "InlinePoint");
    TEST_ASSERT_NOT_NULL(parentName);
    TEST_ASSERT_NOT_NULL(childName);
    ZrCore_Value_InitAsRawObject(state, &constants[0], ZR_CAST_RAW_OBJECT_AS_SUPER(parentName));
    constants[0].type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &constants[1], ZR_CAST_RAW_OBJECT_AS_SUPER(childName));
    constants[1].type = ZR_VALUE_TYPE_STRING;
    test_init_string_constant(state, &constants[2], "int");

    test_init_compiled_struct_prototype(&parentPrototype, pointByteSize, ZR_ALIGN_SIZE, 1u);
    parentPrototype.nameStringIndex = 0u;
    test_init_compiled_struct_prototype(&childPrototype, pointByteSize, ZR_ALIGN_SIZE, 1u);
    childPrototype.nameStringIndex = 1u;

    memset(&parentMember, 0, sizeof(parentMember));
    parentMember.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    parentMember.fieldTypeNameStringIndex = 1u;
    parentMember.fieldOffset = 0u;
    parentMember.fieldSize = pointByteSize;

    memset(&childMember, 0, sizeof(childMember));
    childMember.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    childMember.fieldTypeNameStringIndex = 2u;
    childMember.fieldOffset = 0u;
    childMember.fieldSize = (TZrUInt32)sizeof(TZrInt64);

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_two_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &parentPrototype,
            &parentMember,
            1u,
            &childPrototype,
            &childMember,
            1u);
    function.prototypeCount = 2u;

    layout = ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_COPY_KIND_BITWISE, layout->copyKind);
    TEST_ASSERT_EQUAL_UINT32(ZR_TYPE_LAYOUT_DROP_KIND_NONE, layout->dropKind);
    TEST_ASSERT_EQUAL_UINT32(1u, layout->fieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->gcFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->ownershipFieldCount);
    TEST_ASSERT_EQUAL_UINT32(0u, layout->fields[0].byteOffset);
    TEST_ASSERT_EQUAL_UINT32(pointByteSize, layout->fields[0].byteSize);
    TEST_ASSERT_EQUAL_UINT32(childLayoutIndex, layout->fields[0].typeLayoutIndex);
    TEST_ASSERT_FALSE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT) != 0u);
    TEST_ASSERT_FALSE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE) != 0u);
    TEST_ASSERT_FALSE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE) != 0u);
    TEST_ASSERT_TRUE((layout->fields[0].flags & ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT) != 0u);

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_fails_when_managed_field_is_not_value_sized(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;

    TEST_ASSERT_NOT_NULL(state);

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(TZrPtr), ZR_ALIGN_SIZE, 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(TZrPtr);
    member.ownershipQualifier = 1u;

    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_fails_reference_pointer_field_without_value_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[2];
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "string");

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(TZrPtr), ZR_ALIGN_SIZE, 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldTypeNameStringIndex = 1u;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(TZrPtr);

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_fails_unknown_nonlocal_field_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[2];
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&constants[0]);
    test_init_string_constant(state, &constants[1], "external.UnknownStruct");

    test_init_compiled_struct_prototype(&prototype, 16u, ZR_ALIGN_SIZE, 1u);
    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldTypeNameStringIndex = 1u;
    member.fieldOffset = 0u;
    member.fieldSize = 16u;

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_function_prototype_type_layout_resolver_fails_recursive_struct_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction function = {0};
    SZrCompiledPrototypeInfo prototype;
    SZrCompiledMemberInfo member;
    SZrTypeValue constants[2];
    SZrString *selfName;
    union {
        TZrUInt64 align;
        TZrByte bytes[sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo) + sizeof(SZrCompiledMemberInfo)];
    } data;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&constants[0]);
    selfName = ZrCore_String_CreateFromNative(state, "RecursiveInlineNode");
    TEST_ASSERT_NOT_NULL(selfName);
    ZrCore_Value_InitAsRawObject(state, &constants[1], ZR_CAST_RAW_OBJECT_AS_SUPER(selfName));
    constants[1].type = ZR_VALUE_TYPE_STRING;

    test_init_compiled_struct_prototype(&prototype, (TZrUInt32)sizeof(SZrTypeValue), ZR_ALIGN_SIZE, 1u);
    prototype.nameStringIndex = 1u;

    memset(&member, 0, sizeof(member));
    member.memberType = ZR_AST_CONSTANT_STRUCT_FIELD;
    member.fieldTypeNameStringIndex = 1u;
    member.fieldOffset = 0u;
    member.fieldSize = (TZrUInt32)sizeof(SZrTypeValue);

    function.constantValueList = constants;
    function.constantValueLength = ZR_ARRAY_COUNT(constants);
    function.prototypeData = data.bytes;
    function.prototypeDataLength = test_write_compiled_prototype_data(
            data.bytes,
            (TZrUInt32)sizeof(data.bytes),
            &prototype,
            &member,
            1u);
    function.prototypeCount = 1u;

    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state));
    TEST_ASSERT_NULL(ZrCore_Function_ResolvePrototypeFrameTypeLayout(&function, 0u, state));

    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, &function);
    ZrTests_Runtime_State_Destroy(state);
}

/* 跨帧结构参数以源、目标各自的 byte 偏移定位；解析器缺失时失败。 */
static void test_function_inline_parameters_copy_by_frame_layout_copies_byte_payloads(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction callerFunction = {0};
    SZrFunction calleeFunction = {0};
    SZrFunctionFrameSlotLayout callerLayouts[1];
    SZrFunctionFrameSlotLayout calleeLayouts[2];
    SZrTypeLayout layout;
    TestFrameLayoutResolver resolver;
    SZrStackFramePlace sourcePlace;
    SZrStackFramePlace destinationPlace;
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer calleeFrameBase;
    TZrByte payload[12] = {
            0x41u, 0x52u, 0x63u, 0x74u, 0x85u, 0x96u,
            0xa7u, 0xb8u, 0xc9u, 0xdau, 0xebu, 0xfcu};

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(payload),
            4u,
            ZR_TYPE_LAYOUT_COPY_KIND_POD,
            ZR_TYPE_LAYOUT_DROP_KIND_NONE,
            ZR_NULL,
            0u);
    resolver.typeLayoutId = 23u;
    resolver.layout = &layout;

    callerLayouts[0].stackSlot = 4u;
    callerLayouts[0].byteOffset = 40u;
    callerLayouts[0].byteSize = sizeof(payload);
    callerLayouts[0].byteAlign = 4u;
    callerLayouts[0].typeLayoutId = resolver.typeLayoutId;
    callerLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    callerLayouts[0].isParameter = ZR_FALSE;
    callerLayouts[0].reserved0 = 0u;

    calleeLayouts[0].stackSlot = 0u;
    calleeLayouts[0].byteOffset = 16u;
    calleeLayouts[0].byteSize = sizeof(payload);
    calleeLayouts[0].byteAlign = 4u;
    calleeLayouts[0].typeLayoutId = resolver.typeLayoutId;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    calleeLayouts[0].isParameter = ZR_TRUE;
    calleeLayouts[0].reserved0 = 0u;

    calleeLayouts[1].stackSlot = 1u;
    calleeLayouts[1].byteOffset = 32u;
    calleeLayouts[1].byteSize = sizeof(SZrTypeValue);
    calleeLayouts[1].byteAlign = ZR_ALIGN_SIZE;
    calleeLayouts[1].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    calleeLayouts[1].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    calleeLayouts[1].isParameter = ZR_TRUE;
    calleeLayouts[1].reserved0 = 0u;

    callerFunction.frameSlotLayouts = callerLayouts;
    callerFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(callerLayouts);
    callerFunction.frameByteSize = 64u;
    callerFunction.frameByteAlign = 4u;
    calleeFunction.frameSlotLayouts = calleeLayouts;
    calleeFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(calleeLayouts);
    calleeFunction.frameByteSize = 48u;
    calleeFunction.frameByteAlign = ZR_ALIGN_SIZE;

    callerFrameBase = state->stackBase.valuePointer + 1;
    calleeFrameBase = state->stackBase.valuePointer + 8;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &callerFunction, callerFrameBase, 4u, &sourcePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &calleeFunction, calleeFrameBase, 0u, &destinationPlace));

    memcpy(sourcePlace.address, payload, sizeof(payload));
    memset(destinationPlace.address, 0, sizeof(payload));

    TEST_ASSERT_TRUE(ZrCore_Function_CopyInlineFrameParameters(
            state,
            &calleeFunction,
            calleeFrameBase,
            &callerFunction,
            callerFrameBase,
            4u,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, destinationPlace.address, sizeof(payload));

    resolver.typeLayoutId = 77u;
    TEST_ASSERT_FALSE(ZrCore_Function_CopyInlineFrameParameters(
            state,
            &calleeFunction,
            calleeFrameBase,
            &callerFunction,
            callerFrameBase,
            4u,
            test_resolve_function_frame_layout,
            &resolver));

    ZrTests_Runtime_State_Destroy(state);
}

/* 调用方的物理镜像尚未物化时，参数复制可从同一槽的 dense 值读取。 */
static void test_value_frame_parameter_copy_uses_dense_source_when_frame_value_slot_is_unmaterialized(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction callerFunction = {0};
    SZrFunction calleeFunction = {0};
    SZrFunctionFrameSlotLayout callerLayouts[1];
    SZrFunctionFrameSlotLayout calleeLayouts[2];
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer calleeFrameBase;
    SZrStackFramePlace callerBytePlace;
    SZrStackFramePlace calleeValuePlace;
    SZrTypeValue *denseSource;
    SZrTypeValue *denseDestination;
    SZrTypeValue *callerByteSource;
    SZrTypeValue *calleeByteDestination;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    memset(callerLayouts, 0, sizeof(callerLayouts));
    memset(calleeLayouts, 0, sizeof(calleeLayouts));

    callerLayouts[0].stackSlot = 6u;
    callerLayouts[0].byteOffset = 16u * (TZrUInt32)sizeof(SZrTypeValueOnStack) + 32u;
    callerLayouts[0].byteSize = sizeof(SZrTypeValue);
    callerLayouts[0].byteAlign = _Alignof(SZrTypeValue);
    callerLayouts[0].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    callerLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    callerLayouts[0].isParameter = ZR_FALSE;

    calleeLayouts[0].stackSlot = 0u;
    calleeLayouts[0].byteOffset = 32u;
    calleeLayouts[0].byteSize = 16u;
    calleeLayouts[0].byteAlign = 8u;
    calleeLayouts[0].typeLayoutId = 7u;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    calleeLayouts[0].isParameter = ZR_TRUE;

    calleeLayouts[1].stackSlot = 1u;
    calleeLayouts[1].byteOffset = 4u * (TZrUInt32)sizeof(SZrTypeValueOnStack) + 32u;
    calleeLayouts[1].byteSize = sizeof(SZrTypeValue);
    calleeLayouts[1].byteAlign = _Alignof(SZrTypeValue);
    calleeLayouts[1].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    calleeLayouts[1].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    calleeLayouts[1].isParameter = ZR_TRUE;

    callerFunction.stackSize = 16u;
    callerFunction.frameSlotLayouts = callerLayouts;
    callerFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(callerLayouts);
    callerFunction.frameByteSize = callerLayouts[0].byteOffset + callerLayouts[0].byteSize;
    callerFunction.frameByteAlign = _Alignof(SZrTypeValue);

    calleeFunction.stackSize = 4u;
    calleeFunction.parameterCount = 2u;
    calleeFunction.frameSlotLayouts = calleeLayouts;
    calleeFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(calleeLayouts);
    calleeFunction.frameByteSize = calleeLayouts[1].byteOffset + calleeLayouts[1].byteSize;
    calleeFunction.frameByteAlign = _Alignof(SZrTypeValue);

    callerFrameBase = state->stackBase.valuePointer + 1;
    calleeFrameBase = state->stackBase.valuePointer + 24;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            &callerFunction,
            callerFrameBase,
            callerLayouts[0].stackSlot,
            &callerBytePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            &calleeFunction,
            calleeFrameBase,
            calleeLayouts[1].stackSlot,
            &calleeValuePlace));

    denseSource = ZrCore_Stack_GetValue(callerFrameBase + callerLayouts[0].stackSlot);
    denseDestination = ZrCore_Stack_GetValue(calleeFrameBase + calleeLayouts[1].stackSlot);
    callerByteSource = (SZrTypeValue *)callerBytePlace.address;
    calleeByteDestination = (SZrTypeValue *)calleeValuePlace.address;
    ZrCore_Value_InitAsInt(state, denseSource, 42);
    ZrCore_Value_ResetAsNull(callerByteSource);
    ZrCore_Value_ResetAsNull(denseDestination);
    ZrCore_Value_ResetAsNull(calleeByteDestination);

    TEST_ASSERT_TRUE(ZrCore_Function_CopyValueFrameParametersFromFrame(
            state,
            &calleeFunction,
            calleeFrameBase,
            &callerFunction,
            callerFrameBase,
            5u,
            2u));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, calleeByteDestination->type);
    TEST_ASSERT_EQUAL_INT64(42, calleeByteDestination->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, denseDestination->type);
    TEST_ASSERT_EQUAL_INT64(42, denseDestination->value.nativeObject.nativeInt64);

    ZrTests_Runtime_State_Destroy(state);
}

/* 重用的 dense 与 byte 目标槽都可能留下上一轮所有权指针；
 * 参数复制必须先复位，再赋予新参数值。 */
static void test_value_frame_parameter_copy_normalizes_reused_destination_slots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction calleeFunction = {0};
    SZrFunctionFrameSlotLayout calleeLayouts[1];
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer argumentBase;
    SZrStackFramePlace calleeValuePlace;
    SZrTypeValue *argumentValue;
    SZrTypeValue *denseDestination;
    SZrTypeValue *byteDestination;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    memset(calleeLayouts, 0, sizeof(calleeLayouts));

    calleeLayouts[0].stackSlot = 2u;
    calleeLayouts[0].byteOffset = 8u * (TZrUInt32)sizeof(SZrTypeValueOnStack) + 32u;
    calleeLayouts[0].byteSize = sizeof(SZrTypeValue);
    calleeLayouts[0].byteAlign = ZR_ALIGN_SIZE;
    calleeLayouts[0].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    calleeLayouts[0].isParameter = ZR_TRUE;

    calleeFunction.stackSize = 8u;
    calleeFunction.parameterCount = 1u;
    calleeFunction.frameSlotLayouts = calleeLayouts;
    calleeFunction.frameSlotLayoutLength = ZR_ARRAY_COUNT(calleeLayouts);
    calleeFunction.frameByteSize = calleeLayouts[0].byteOffset + calleeLayouts[0].byteSize;
    calleeFunction.frameByteAlign = ZR_ALIGN_SIZE;

    argumentBase = state->stackBase.valuePointer + 1;
    calleeFrameBase = state->stackBase.valuePointer + 16;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            &calleeFunction,
            calleeFrameBase,
            calleeLayouts[0].stackSlot,
            &calleeValuePlace));

    argumentValue = ZrCore_Stack_GetValue(argumentBase);
    denseDestination = ZrCore_Stack_GetValue(calleeFrameBase + calleeLayouts[0].stackSlot);
    byteDestination = (SZrTypeValue *)calleeValuePlace.address;

    ZrCore_Value_InitAsInt(state, argumentValue, 77);
    ZrCore_Value_ResetAsNull(denseDestination);
    ZrCore_Value_ResetAsNull(byteDestination);
    denseDestination->ownershipControl = (struct SZrOwnershipControl *)state;
    denseDestination->ownershipWeakRef = (struct SZrOwnershipWeakRef *)state;
    byteDestination->ownershipControl = (struct SZrOwnershipControl *)state;
    byteDestination->ownershipWeakRef = (struct SZrOwnershipWeakRef *)state;

    TEST_ASSERT_TRUE(ZrCore_Function_CopyValueFrameParameters(
            state,
            &calleeFunction,
            calleeFrameBase,
            argumentBase,
            1u));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, byteDestination->type);
    TEST_ASSERT_EQUAL_INT64(77, byteDestination->value.nativeObject.nativeInt64);
    TEST_ASSERT_NULL(byteDestination->ownershipControl);
    TEST_ASSERT_NULL(byteDestination->ownershipWeakRef);
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, byteDestination->ownershipKind);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, denseDestination->type);
    TEST_ASSERT_EQUAL_INT64(77, denseDestination->value.nativeObject.nativeInt64);
    TEST_ASSERT_NULL(denseDestination->ownershipControl);
    TEST_ASSERT_NULL(denseDestination->ownershipWeakRef);
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, denseDestination->ownershipKind);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_value_copy_normalizes_reused_no_ownership_destination(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrTypeValue destination;
    SZrTypeValue source;

    TEST_ASSERT_NOT_NULL(state);

    ZrCore_Value_ResetAsNull(&destination);
    ZrCore_Value_InitAsInt(state, &source, 91);
    destination.ownershipControl = (struct SZrOwnershipControl *)state;
    destination.ownershipWeakRef = (struct SZrOwnershipWeakRef *)state;

    ZrCore_Value_CopyNoProfile(state, &destination, &source);

    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, destination.type);
    TEST_ASSERT_EQUAL_INT64(91, destination.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, destination.ownershipKind);
    TEST_ASSERT_NULL(destination.ownershipControl);
    TEST_ASSERT_NULL(destination.ownershipWeakRef);

    ZrTests_Runtime_State_Destroy(state);
}

/* 已解析 VM 调用的稳态入口不能处理此内联结构参数，常规 precall 必须完成跨帧搬运。 */
static void test_prepared_resolved_vm_precall_copies_inline_parameter_payload_from_caller_frame(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *callerFunction;
    SZrFunction *calleeFunction;
    SZrFunctionFrameSlotLayout *callerLayouts;
    SZrFunctionFrameSlotLayout *calleeLayouts;
    SZrCompiledPrototypeInfo prototype;
    TZrByte *prototypeData;
    TZrUInt32 prototypeDataLength = (TZrUInt32)(sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo));
    TZrStackValuePointer callerFunctionBase;
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer callStackPointer;
    SZrStackFramePlace sourcePlace;
    SZrStackFramePlace destinationPlace;
    SZrCallInfo *callerCallInfo;
    SZrCallInfo *calleeCallInfo;
    TZrByte payload[12] = {
            0x11u, 0x23u, 0x35u, 0x47u, 0x59u, 0x6bu,
            0x7du, 0x8fu, 0x91u, 0xa3u, 0xb5u, 0xc7u};

    TEST_ASSERT_NOT_NULL(state);

    callerFunction = ZrCore_Function_New(state);
    calleeFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(callerFunction);
    TEST_ASSERT_NOT_NULL(calleeFunction);

    callerLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    calleeLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    prototypeData = (TZrByte *)ZrCore_Memory_RawMallocWithType(
            state->global,
            prototypeDataLength,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(callerLayouts);
    TEST_ASSERT_NOT_NULL(calleeLayouts);
    TEST_ASSERT_NOT_NULL(prototypeData);
    memset(callerLayouts, 0, sizeof(SZrFunctionFrameSlotLayout));
    memset(calleeLayouts, 0, sizeof(SZrFunctionFrameSlotLayout));

    callerLayouts[0].stackSlot = 3u;
    callerLayouts[0].byteOffset = 512u;
    callerLayouts[0].byteSize = sizeof(payload);
    callerLayouts[0].byteAlign = 4u;
    callerLayouts[0].typeLayoutId = 0u;
    callerLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    callerLayouts[0].isParameter = ZR_FALSE;

    calleeLayouts[0].stackSlot = 0u;
    calleeLayouts[0].byteOffset = 16u;
    calleeLayouts[0].byteSize = sizeof(payload);
    calleeLayouts[0].byteAlign = 4u;
    calleeLayouts[0].typeLayoutId = 0u;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    calleeLayouts[0].isParameter = ZR_TRUE;

    callerFunction->stackSize = 20u;
    callerFunction->frameSlotLayouts = callerLayouts;
    callerFunction->frameSlotLayoutLength = 1u;
    callerFunction->frameByteSize = callerLayouts[0].byteOffset + callerLayouts[0].byteSize;
    callerFunction->frameByteAlign = 4u;

    test_init_compiled_struct_prototype(&prototype, sizeof(payload), 4u, 0u);
    calleeFunction->stackSize = 4u;
    calleeFunction->parameterCount = 1u;
    calleeFunction->vmEntryClearStackSizePlusOne = 2u;
    calleeFunction->frameSlotLayouts = calleeLayouts;
    calleeFunction->frameSlotLayoutLength = 1u;
    calleeFunction->frameByteSize = calleeLayouts[0].byteOffset + calleeLayouts[0].byteSize;
    calleeFunction->frameByteAlign = 4u;
    calleeFunction->prototypeData = prototypeData;
    calleeFunction->prototypeDataLength = test_write_compiled_prototype_data(
            prototypeData,
            prototypeDataLength,
            &prototype,
            ZR_NULL,
            0u);
    calleeFunction->prototypeCount = 1u;

    callerFunctionBase = state->stackTop.valuePointer;
    callerFunctionBase = ZrCore_Function_CheckStackAndGc(state, 40u, callerFunctionBase);
    callerFrameBase = callerFunctionBase + 1;
    callStackPointer = callerFrameBase + ZrCore_Function_GetFrameStorageSlotCount(callerFunction);

    ZrCore_Value_InitAsRawObject(state,
                                 ZrCore_Stack_GetValue(callerFunctionBase),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(callerFunction));
    ZrCore_Value_InitAsRawObject(state,
                                 ZrCore_Stack_GetValue(callStackPointer),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(calleeFunction));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            callerFunction,
            callerFrameBase,
            callerLayouts[0].stackSlot,
            &sourcePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            calleeFunction,
            callStackPointer + 1,
            calleeLayouts[0].stackSlot,
            &destinationPlace));
    memcpy(sourcePlace.address, payload, sizeof(payload));
    memset(destinationPlace.address, 0xa5, sizeof(payload));

    callerCallInfo = &state->baseCallInfo;
    callerCallInfo->functionBase.valuePointer = callerFunctionBase;
    callerCallInfo->functionTop.valuePointer =
            callerFrameBase + ZrCore_Function_GetFrameStorageSlotCount(callerFunction);
    callerCallInfo->previous = ZR_NULL;
    callerCallInfo->next = ZR_NULL;
    callerCallInfo->callStatus = ZR_CALL_STATUS_NONE;
    state->callInfoList = callerCallInfo;
    state->stackTop.valuePointer = callStackPointer + 2;
    state->debugHookSignal = 0u;

    TEST_ASSERT_NULL(ZrCore_Function_TryPreCallPreparedResolvedVmFunctionExactArgsSteadyState(
            state,
            callStackPointer,
            calleeFunction,
            1u,
            1u,
            ZR_NULL));

    calleeCallInfo = ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
            state,
            callStackPointer,
            calleeFunction,
            1u,
            1u,
            ZR_NULL,
            callerFrameBase,
            3u);
    TEST_ASSERT_NOT_NULL(calleeCallInfo);
    TEST_ASSERT_EQUAL_PTR(callStackPointer, calleeCallInfo->functionBase.valuePointer);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, destinationPlace.address, sizeof(payload));

    ZrTests_Runtime_State_Destroy(state);
}

/* 帧 GC 与析构共用 typeLayoutId 解析结果，均须访问 byte 区里的托管字段。 */
static void test_function_inline_frame_gc_and_drop_scan_inline_struct_payload(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *text;
    SZrFunction function = {0};
    SZrFunctionFrameSlotLayout layouts[2];
    SZrTypeLayoutField fields[1];
    SZrTypeLayout layout;
    TestFrameLayoutResolver resolver;
    TestGcValueVisit visit = {0};
    SZrStackFramePlace place;
    TZrStackValuePointer frameBase;
    SZrTypeValue *inlineValue;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->stackBase.valuePointer);

    text = ZrCore_String_CreateFromNative(state, "inline-frame-gc-drop");
    TEST_ASSERT_NOT_NULL(text);

    fields[0].byteOffset = 0u;
    fields[0].byteSize = sizeof(SZrTypeValue);
    fields[0].typeLayoutIndex = 0u;
    fields[0].flags = ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE |
                      ZR_TYPE_LAYOUT_FIELD_FLAG_OWNERSHIP_VALUE;

    ZrCore_TypeLayout_InitStruct(
            &layout,
            sizeof(SZrTypeValue),
            ZR_ALIGN_SIZE,
            ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY,
            ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP,
            fields,
            ZR_ARRAY_COUNT(fields));
    resolver.typeLayoutId = 31u;
    resolver.layout = &layout;

    layouts[0].stackSlot = 0u;
    layouts[0].byteOffset = 32u;
    layouts[0].byteSize = sizeof(SZrTypeValue);
    layouts[0].byteAlign = ZR_ALIGN_SIZE;
    layouts[0].typeLayoutId = resolver.typeLayoutId;
    layouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layouts[0].isParameter = ZR_FALSE;
    layouts[0].reserved0 = 0u;

    layouts[1].stackSlot = 1u;
    layouts[1].byteOffset = 32u + (TZrUInt32)sizeof(SZrTypeValue);
    layouts[1].byteSize = sizeof(SZrTypeValue);
    layouts[1].byteAlign = ZR_ALIGN_SIZE;
    layouts[1].typeLayoutId = ZR_FUNCTION_FRAME_TYPE_LAYOUT_ID_NONE;
    layouts[1].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
    layouts[1].isParameter = ZR_FALSE;
    layouts[1].reserved0 = 0u;

    function.frameSlotLayouts = layouts;
    function.frameSlotLayoutLength = ZR_ARRAY_COUNT(layouts);
    function.frameByteSize = layouts[1].byteOffset + layouts[1].byteSize;
    function.frameByteAlign = ZR_ALIGN_SIZE;

    frameBase = state->stackBase.valuePointer + 2;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, &function, frameBase, 0u, &place));

    inlineValue = (SZrTypeValue *)place.address;
    ZrCore_Value_InitAsRawObject(state, inlineValue, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    inlineValue->type = ZR_VALUE_TYPE_STRING;

    TEST_ASSERT_TRUE(ZrCore_Function_VisitInlineFrameGcValues(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver,
            test_visit_gc_value,
            &visit));
    TEST_ASSERT_EQUAL_UINT32(1u, visit.count);
    TEST_ASSERT_EQUAL_PTR(inlineValue, visit.value);

    TEST_ASSERT_TRUE(ZrCore_Function_DropInlineFrameValues(
            state,
            &function,
            frameBase,
            test_resolve_function_frame_layout,
            &resolver));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, inlineValue->type);

    ZrTests_Runtime_State_Destroy(state);
}

/* 正常返回时 PostCall 必须经函数原型解析布局，释放帧中非返回的托管字段。 */
static void test_function_post_call_drops_inline_frame_values_with_prototype_resolver(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrString *text;
    SZrCallInfo *callInfo;
    TZrStackValuePointer functionBase;
    TZrStackValuePointer frameBase;
    SZrStackFramePlace place;
    SZrTypeValue *callableValue;
    SZrTypeValue *inlineValue;

    TEST_ASSERT_NOT_NULL(state);

    function = ZrCore_Function_New(state);
    text = ZrCore_String_CreateFromNative(state, "post-call-inline-drop");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_NOT_NULL(text);

    test_install_managed_value_inline_frame_metadata(state, function, 0u, 0u);

    functionBase = state->stackTop.valuePointer;
    functionBase = ZrCore_Function_CheckStackAndGc(
            state,
            1u + ZrCore_Function_GetFrameStorageSlotCount(function),
            functionBase);
    frameBase = functionBase + 1;

    callableValue = ZrCore_Stack_GetValue(functionBase);
    TEST_ASSERT_NOT_NULL(callableValue);
    ZrCore_Value_InitAsRawObject(state, callableValue, ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_FUNCTION, callableValue->type);

    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, 0u, &place));
    inlineValue = (SZrTypeValue *)place.address;
    ZrCore_Value_InitAsRawObject(state, inlineValue, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    inlineValue->type = ZR_VALUE_TYPE_STRING;

    callInfo = &state->baseCallInfo;
    callInfo->functionBase.valuePointer = functionBase;
    callInfo->functionTop.valuePointer = frameBase + ZrCore_Function_GetFrameStorageSlotCount(function);
    callInfo->callStatus = ZR_CALL_STATUS_NONE;
    callInfo->previous = ZR_NULL;
    callInfo->next = ZR_NULL;
    callInfo->expectedReturnCount = 1u;
    callInfo->returnDestination = ZR_NULL;
    callInfo->returnDestinationReusableOffset = 0u;
    callInfo->hasReturnDestination = ZR_FALSE;
    state->callInfoList = callInfo;
    state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
    state->debugHookSignal = 0u;

    ZrCore_Function_PostCall(state, callInfo, 0u);

    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, inlineValue->type);
    TEST_ASSERT_EQUAL_PTR(functionBase + 1, state->stackTop.valuePointer);
    TEST_ASSERT_NULL(state->callInfoList);

    ZrTests_Runtime_State_Destroy(state);
}

/* 返回结构仍在被调用帧内时先复制到调用方，再执行被调用帧清理。 */
static void test_function_post_call_copies_inline_return_payload_before_frame_drop(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *callerFunction;
    SZrFunction *calleeFunction;
    SZrFunctionFrameSlotLayout *callerLayouts;
    SZrFunctionFrameSlotLayout *calleeLayouts;
    SZrCompiledPrototypeInfo callerPrototype;
    SZrCompiledPrototypeInfo calleePrototype;
    TZrByte *callerPrototypeData;
    TZrByte *calleePrototypeData;
    TZrUInt32 prototypeDataLength = (TZrUInt32)(sizeof(TZrUInt32) + sizeof(SZrCompiledPrototypeInfo));
    TZrStackValuePointer callerFunctionBase;
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer calleeFunctionBase;
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer returnSource;
    TZrStackValuePointer returnDestination;
    SZrStackFramePlace sourcePlace;
    SZrStackFramePlace destinationPlace;
    SZrCallInfo callerCallInfo;
    SZrCallInfo calleeCallInfo;
    TZrByte payload[12] = {
            0x21u, 0x32u, 0x43u, 0x54u, 0x65u, 0x76u,
            0x87u, 0x98u, 0xa9u, 0xbau, 0xcbu, 0xdcu};

    TEST_ASSERT_NOT_NULL(state);

    callerFunction = ZrCore_Function_New(state);
    calleeFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(callerFunction);
    TEST_ASSERT_NOT_NULL(calleeFunction);

    callerLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    calleeLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(SZrFunctionFrameSlotLayout),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    callerPrototypeData = (TZrByte *)ZrCore_Memory_RawMallocWithType(
            state->global,
            prototypeDataLength,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    calleePrototypeData = (TZrByte *)ZrCore_Memory_RawMallocWithType(
            state->global,
            prototypeDataLength,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(callerLayouts);
    TEST_ASSERT_NOT_NULL(calleeLayouts);
    TEST_ASSERT_NOT_NULL(callerPrototypeData);
    TEST_ASSERT_NOT_NULL(calleePrototypeData);
    memset(callerLayouts, 0, sizeof(SZrFunctionFrameSlotLayout));
    memset(calleeLayouts, 0, sizeof(SZrFunctionFrameSlotLayout));

    callerLayouts[0].stackSlot = 4u;
    callerLayouts[0].byteOffset = 160u;
    callerLayouts[0].byteSize = sizeof(payload);
    callerLayouts[0].byteAlign = 4u;
    callerLayouts[0].typeLayoutId = 0u;
    callerLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    callerLayouts[0].isParameter = ZR_FALSE;

    calleeLayouts[0].stackSlot = 1u;
    calleeLayouts[0].byteOffset = 48u;
    calleeLayouts[0].byteSize = sizeof(payload);
    calleeLayouts[0].byteAlign = 4u;
    calleeLayouts[0].typeLayoutId = 0u;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    calleeLayouts[0].isParameter = ZR_FALSE;

    test_init_compiled_struct_prototype(&callerPrototype, sizeof(payload), 4u, 0u);
    test_init_compiled_struct_prototype(&calleePrototype, sizeof(payload), 4u, 0u);

    callerFunction->stackSize = 16u;
    callerFunction->frameSlotLayouts = callerLayouts;
    callerFunction->frameSlotLayoutLength = 1u;
    callerFunction->frameByteSize = callerLayouts[0].byteOffset + callerLayouts[0].byteSize;
    callerFunction->frameByteAlign = 4u;
    callerFunction->prototypeData = callerPrototypeData;
    callerFunction->prototypeDataLength = test_write_compiled_prototype_data(
            callerPrototypeData,
            prototypeDataLength,
            &callerPrototype,
            ZR_NULL,
            0u);
    callerFunction->prototypeCount = 1u;

    calleeFunction->stackSize = 8u;
    calleeFunction->frameSlotLayouts = calleeLayouts;
    calleeFunction->frameSlotLayoutLength = 1u;
    calleeFunction->frameByteSize = calleeLayouts[0].byteOffset + calleeLayouts[0].byteSize;
    calleeFunction->frameByteAlign = 4u;
    calleeFunction->prototypeData = calleePrototypeData;
    calleeFunction->prototypeDataLength = test_write_compiled_prototype_data(
            calleePrototypeData,
            prototypeDataLength,
            &calleePrototype,
            ZR_NULL,
            0u);
    calleeFunction->prototypeCount = 1u;

    callerFunctionBase = state->stackTop.valuePointer;
    callerFunctionBase = ZrCore_Function_CheckStackAndGc(state, 64u, callerFunctionBase);
    callerFrameBase = callerFunctionBase + 1;
    calleeFunctionBase = callerFrameBase + 8;
    calleeFrameBase = calleeFunctionBase + 1;
    returnSource = calleeFrameBase + calleeLayouts[0].stackSlot;
    returnDestination = callerFrameBase + callerLayouts[0].stackSlot;

    ZrCore_Value_InitAsRawObject(state,
                                 ZrCore_Stack_GetValue(callerFunctionBase),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(callerFunction));
    ZrCore_Value_InitAsRawObject(state,
                                 ZrCore_Stack_GetValue(calleeFunctionBase),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(calleeFunction));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            calleeFunction,
            calleeFrameBase,
            calleeLayouts[0].stackSlot,
            &sourcePlace));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state,
            callerFunction,
            callerFrameBase,
            callerLayouts[0].stackSlot,
            &destinationPlace));
    memcpy(sourcePlace.address, payload, sizeof(payload));
    memset(destinationPlace.address, 0xa5, sizeof(payload));

    memset(&callerCallInfo, 0, sizeof(callerCallInfo));
    callerCallInfo.functionBase.valuePointer = callerFunctionBase;
    callerCallInfo.functionTop.valuePointer =
            callerFrameBase + ZrCore_Function_GetFrameStorageSlotCount(callerFunction);
    callerCallInfo.callStatus = ZR_CALL_STATUS_NONE;

    memset(&calleeCallInfo, 0, sizeof(calleeCallInfo));
    calleeCallInfo.functionBase.valuePointer = calleeFunctionBase;
    calleeCallInfo.functionTop.valuePointer =
            calleeFrameBase + ZrCore_Function_GetFrameStorageSlotCount(calleeFunction);
    calleeCallInfo.previous = &callerCallInfo;
    calleeCallInfo.callStatus = ZR_CALL_STATUS_NONE;
    calleeCallInfo.expectedReturnCount = 1u;
    calleeCallInfo.returnDestination = returnDestination;
    calleeCallInfo.hasReturnDestination = ZR_TRUE;

    callerCallInfo.next = &calleeCallInfo;
    state->callInfoList = &calleeCallInfo;
    state->stackTop.valuePointer = returnSource + 1;
    state->debugHookSignal = 0u;

    ZrCore_Function_PostCall(state, &calleeCallInfo, 1u);

    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, destinationPlace.address, sizeof(payload));
    TEST_ASSERT_EQUAL_PTR(returnDestination + 1, state->stackTop.valuePointer);
    TEST_ASSERT_EQUAL_PTR(&callerCallInfo, state->callInfoList);

    ZrTests_Runtime_State_Destroy(state);
}

/* 借用参数应保存可重定位的源帧绑定；栈扩容后不可沿用旧地址。 */
static void test_borrowed_frame_alias_survives_stack_relocation(void) {
    static const TZrByte payload[] = {0x11u, 0x22u, 0x33u, 0x44u,
                                      0x55u, 0x66u, 0x77u, 0x88u};
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *callerFunction;
    SZrFunction *calleeFunction;
    SZrFunctionFrameSlotLayout *callerLayouts;
    SZrFunctionFrameSlotLayout *calleeLayouts;
    SZrCallInfo callerCallInfo;
    SZrCallInfo calleeCallInfo;
    SZrStackFramePlace sourcePlace;
    SZrStackFramePlace borrowedPlace;
    SZrFunctionStackAnchor calleeFrameAnchor;
    TZrStackValuePointer callerFunctionBase;
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer calleeFunctionBase;
    TZrStackValuePointer calleeFrameBase;
    TZrSize previousStackSize;

    TEST_ASSERT_NOT_NULL(state);
    callerFunction = ZrCore_Function_New(state);
    calleeFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(callerFunction);
    TEST_ASSERT_NOT_NULL(calleeFunction);

    callerLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*callerLayouts),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    calleeLayouts = (SZrFunctionFrameSlotLayout *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*calleeLayouts),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(callerLayouts);
    TEST_ASSERT_NOT_NULL(calleeLayouts);
    memset(callerLayouts, 0, sizeof(*callerLayouts));
    memset(calleeLayouts, 0, sizeof(*calleeLayouts));

    callerLayouts[0].stackSlot = 0u;
    callerLayouts[0].byteOffset = 64u;
    callerLayouts[0].byteSize = (TZrUInt32)sizeof(payload);
    callerLayouts[0].byteAlign = (TZrUInt32)_Alignof(TZrUInt64);
    callerLayouts[0].typeLayoutId = 0u;
    callerLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;

    calleeLayouts[0].stackSlot = 0u;
    calleeLayouts[0].byteOffset = 64u;
    calleeLayouts[0].byteSize = (TZrUInt32)sizeof(payload);
    calleeLayouts[0].byteAlign = (TZrUInt32)_Alignof(TZrUInt64);
    calleeLayouts[0].typeLayoutId = 0u;
    calleeLayouts[0].slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    calleeLayouts[0].isParameter = 1u;
    calleeLayouts[0].reserved0 =
            ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS;

    callerFunction->stackSize = 4u;
    callerFunction->frameSlotLayouts = callerLayouts;
    callerFunction->frameSlotLayoutLength = 1u;
    callerFunction->frameByteSize =
            callerLayouts[0].byteOffset + callerLayouts[0].byteSize;
    callerFunction->frameByteAlign = callerLayouts[0].byteAlign;
    calleeFunction->stackSize = 4u;
    calleeFunction->parameterCount = 1u;
    calleeFunction->frameSlotLayouts = calleeLayouts;
    calleeFunction->frameSlotLayoutLength = 1u;
    calleeFunction->frameByteSize =
            calleeLayouts[0].byteOffset +
            (TZrUInt32)sizeof(SZrFunctionFrameBorrowedAliasBinding);
    calleeFunction->frameByteAlign =
            (TZrUInt32)_Alignof(SZrFunctionFrameBorrowedAliasBinding);

    callerFunctionBase = ZrCore_Function_CheckStackAndGc(
            state, 32u, state->stackTop.valuePointer);
    TEST_ASSERT_NOT_NULL(callerFunctionBase);
    callerFrameBase = callerFunctionBase + 1u;
    calleeFunctionBase = callerFrameBase +
                         ZrCore_Function_GetFrameStorageSlotCount(callerFunction);
    calleeFrameBase = calleeFunctionBase + 1u;
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state, callerFunction, callerFrameBase, 0u, &sourcePlace));
    memcpy(sourcePlace.address, payload, sizeof(payload));

    memset(&callerCallInfo, 0, sizeof(callerCallInfo));
    callerCallInfo.metadataFunction = callerFunction;
    callerCallInfo.functionBase.valuePointer = callerFunctionBase;
    callerCallInfo.functionTop.valuePointer = calleeFrameBase;
    memset(&calleeCallInfo, 0, sizeof(calleeCallInfo));
    calleeCallInfo.metadataFunction = calleeFunction;
    calleeCallInfo.functionBase.valuePointer = calleeFunctionBase;
    calleeCallInfo.functionTop.valuePointer =
            calleeFunctionBase + 1u +
            ZrCore_Function_GetFrameStorageSlotCount(calleeFunction);
    calleeCallInfo.previous = &callerCallInfo;
    ZrCore_Function_SetCallInfoArgumentSourceFrame(
            &calleeCallInfo, callerFrameBase, 0u);
    ZrCore_Function_InitializeFrameLayoutStorage(
            state, calleeFunctionBase, calleeFunction, 1u);
    TEST_ASSERT_TRUE(ZrCore_Function_BindAndCopyInlineFrameParametersFromCaller(
            state,
            calleeFunction,
            calleeFunctionBase,
            calleeFunctionBase,
            &calleeCallInfo));
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state, calleeFunction, calleeFrameBase, 0u, &borrowedPlace));
    TEST_ASSERT_EQUAL_PTR(sourcePlace.address, borrowedPlace.address);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, borrowedPlace.address, sizeof(payload));

    ZrCore_Function_StackAnchorInit(
            state, calleeFrameBase, &calleeFrameAnchor);
    previousStackSize =
            (TZrSize)(state->stackTail.valuePointer - state->stackBase.valuePointer);
    TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(
            state, previousStackSize + 128u, ZR_TRUE));
    calleeFrameBase = ZrCore_Function_StackAnchorRestore(
            state, &calleeFrameAnchor);
    TEST_ASSERT_NOT_NULL(calleeFrameBase);
    TEST_ASSERT_TRUE(ZrCore_Function_MakeFrameSlotPlace(
            state, calleeFunction, calleeFrameBase, 0u, &borrowedPlace));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, borrowedPlace.address, sizeof(payload));

    ZrCore_Function_Free(state, calleeFunction);
    ZrCore_Function_Free(state, callerFunction);
    ZrTests_Runtime_State_Destroy(state);
}

/* 借用别名标记只能与对应版本及完整别名标志组合从 IO 产物进入运行时。 */
static void test_borrowed_frame_alias_artifact_version_and_flags_are_validated(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrIoFunctionFrameSlotLayout layout;
    SZrIoFunction ioFunction;
    SZrIoModule module;
    SZrIoSource source;
    SZrFunction *runtimeFunction;
    const TZrUInt32 bindingAlign =
            (TZrUInt32)_Alignof(SZrFunctionFrameBorrowedAliasBinding);

    TEST_ASSERT_NOT_NULL(state);
    memset(&layout, 0, sizeof(layout));
    memset(&ioFunction, 0, sizeof(ioFunction));
    memset(&module, 0, sizeof(module));
    memset(&source, 0, sizeof(source));

    layout.stackSlot = 0u;
    layout.byteOffset = test_align_up(
            (TZrUInt32)sizeof(SZrTypeValueOnStack), bindingAlign);
    layout.byteSize = (TZrUInt32)sizeof(TZrUInt64);
    layout.byteAlign = (TZrUInt32)_Alignof(TZrUInt64);
    layout.typeLayoutId = 0u;
    layout.slotKind = ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT;
    layout.isParameter = 1u;
    layout.reserved0 =
            ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
            ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS;

    TZrInstruction returnInstruction = {0};
    returnInstruction.instruction.operationCode = ZR_INSTRUCTION_ENUM(FUNCTION_RETURN);
    ioFunction.instructions = &returnInstruction;
    ioFunction.instructionsLength = 1u;
    ioFunction.parametersLength = 1u;
    ioFunction.stackSize = 1u;
    ioFunction.sourceVersionPatch =
            ZR_IO_SOURCE_PATCH_HAS_BORROWED_FRAME_ALIAS;
    ioFunction.frameByteAlign = bindingAlign;
    ioFunction.frameByteSize =
            layout.byteOffset +
            (TZrUInt32)sizeof(SZrFunctionFrameBorrowedAliasBinding);
    ioFunction.frameSlotLayoutsLength = 1u;
    ioFunction.frameSlotLayouts = &layout;
    module.entryFunction = &ioFunction;
    source.modulesLength = 1u;
    source.modules = &module;

    runtimeFunction = ZrCore_Io_LoadEntryFunctionToRuntime(state, &source);
    TEST_ASSERT_NOT_NULL(runtimeFunction);
    ZrCore_Function_Free(state, runtimeFunction);

    ioFunction.sourceVersionPatch =
            ZR_IO_SOURCE_PATCH_HAS_BORROWED_FRAME_ALIAS - 1u;
    TEST_ASSERT_NULL(ZrCore_Io_LoadEntryFunctionToRuntime(state, &source));

    ioFunction.sourceVersionPatch =
            ZR_IO_SOURCE_PATCH_HAS_BORROWED_FRAME_ALIAS;
    layout.reserved0 = ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS;
    TEST_ASSERT_NULL(ZrCore_Io_LoadEntryFunctionToRuntime(state, &source));

    ZrTests_Runtime_State_Destroy(state);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_custom_drop_runs_before_reverse_field_teardown);
    RUN_TEST(test_registry_aware_nested_copy_rejects_move_only_field);
    RUN_TEST(test_partial_drop_uses_initialized_bitmap_in_reverse_field_order);
    RUN_TEST(test_constructor_field_store_marks_runtime_initialization_bitmap);
    RUN_TEST(test_constructor_unwind_drops_only_initialized_fields_without_custom_drop);
    RUN_TEST(test_pod_struct_inline_copy_uses_byte_span_and_handles_overlap);
    RUN_TEST(test_managed_struct_inline_copy_copies_and_drops_value_fields_by_layout);
    RUN_TEST(test_gc_only_value_field_drop_keeps_non_owned_reference_value);
    RUN_TEST(test_value_layout_inline_copy_uses_value_semantics_for_struct_objects);
    RUN_TEST(test_frame_layout_assigns_aligned_byte_offsets_for_inline_structs);
    RUN_TEST(test_stack_inline_copy_uses_byte_offsets_from_stack_base);
    RUN_TEST(test_stack_frame_place_resolves_byte_offset_from_frame_base);
    RUN_TEST(test_stack_inline_place_copy_uses_resolved_frame_places);
    RUN_TEST(test_function_frame_slot_place_uses_function_layout_metadata);
    RUN_TEST(test_function_frame_slot_inline_copy_uses_source_and_destination_layouts);
    RUN_TEST(test_function_prototype_type_layout_resolver_accepts_pod_struct_metadata);
    RUN_TEST(test_function_prototype_field_layouts_are_cached);
    RUN_TEST(test_cast_reuses_the_types_of_the_calling_function);
    RUN_TEST(test_function_prototype_type_layout_resolver_accepts_primitive_scalar_field_as_pod);
    RUN_TEST(test_function_prototype_type_layout_resolver_builds_managed_value_field_layout);
    RUN_TEST(test_function_prototype_type_layout_resolver_builds_gc_value_field_for_value_sized_reference_type);
    RUN_TEST(test_registry_aware_nested_gc_visit_reaches_nested_value_storage);
    RUN_TEST(test_gc_visit_reaches_nested_union_after_direct_field);
    RUN_TEST(test_function_frame_uses_metadata_registry_for_nested_gc_and_drop);
    RUN_TEST(test_function_frame_alias_is_not_scanned_or_dropped_twice);
    RUN_TEST(test_function_prototype_type_layout_resolver_flattens_nested_managed_struct_fields);
    RUN_TEST(test_function_prototype_type_layout_resolver_marks_nested_inline_struct_field);
    RUN_TEST(test_function_prototype_type_layout_resolver_fails_when_managed_field_is_not_value_sized);
    RUN_TEST(test_function_prototype_type_layout_resolver_fails_reference_pointer_field_without_value_layout);
    RUN_TEST(test_function_prototype_type_layout_resolver_fails_unknown_nonlocal_field_metadata);
    RUN_TEST(test_function_prototype_type_layout_resolver_fails_recursive_struct_metadata);
    RUN_TEST(test_function_inline_parameters_copy_by_frame_layout_copies_byte_payloads);
    RUN_TEST(test_value_frame_parameter_copy_uses_dense_source_when_frame_value_slot_is_unmaterialized);
    RUN_TEST(test_value_frame_parameter_copy_normalizes_reused_destination_slots);
    RUN_TEST(test_value_copy_normalizes_reused_no_ownership_destination);
    RUN_TEST(test_prepared_resolved_vm_precall_copies_inline_parameter_payload_from_caller_frame);
    RUN_TEST(test_function_inline_frame_gc_and_drop_scan_inline_struct_payload);
    RUN_TEST(test_function_post_call_drops_inline_frame_values_with_prototype_resolver);
    RUN_TEST(test_function_post_call_copies_inline_return_payload_before_frame_drop);
    RUN_TEST(test_borrowed_frame_alias_survives_stack_relocation);
    RUN_TEST(test_borrowed_frame_alias_artifact_version_and_flags_are_validated);
    RUN_TEST(test_distinct_frame_cleanup_releases_physical_and_registered_owners);
    RUN_TEST(test_distinct_resource_cleanup_clears_alias_before_reentrant_stack_growth);

    return UNITY_END();
}
