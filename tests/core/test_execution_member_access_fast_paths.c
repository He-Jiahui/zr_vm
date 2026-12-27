#include "unity.h"

#include <stdio.h>
#include <string.h>

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/execution.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_core/src/zr_vm_core/execution/execution_internal.h"
#include "zr_vm_core/src/zr_vm_core/object/object_internal.h"
#include "zr_vm_core/src/zr_vm_core/object/object_super_array_internal.h"
#include "zr_vm_core/src/zr_vm_core/object/object_write_internal.h"

/* 正常返回时各用例自行销毁 VM；Unity 钩子不持有用例的局部 state。 */
void setUp(void) {}

/* BUG: TEST_ASSERT_* 失败会从用例提前跳出，Unity 随后执行空 tearDown；
 * 用例末尾的 ZrTests_Runtime_State_Destroy/ZrCore_GlobalState_Free 因此被跳过，
 * 当前 VM 泄漏且后续用例可能观察到遗留状态。见 unity.c:2283-2305。 */
void tearDown(void) {}

/* 供直接执行入口模拟成员调用点；fixture.function 的 memberEntries/callSiteCaches 借用栈上 memberEntry/cacheEntry，GC 函数复用时须在 VM 销毁前 detach。 */
typedef struct SZrMemberAccessFixture {
    SZrFunction function;
    SZrFunctionCallSiteCacheEntry cacheEntry;
    SZrFunctionMemberEntry memberEntry;
    SZrTypeValue receiverValue;
    SZrString *memberName;
    SZrObject *instance;
    SZrObjectPrototype *prototype;
    SZrFunction *callableFunction;
} SZrMemberAccessFixture;

/* 供忽略表扩容与短字符串探针共用；failAllocateActive/failAllocateSize 筛选分配故障，failAllocateCount 记录命中，context 须活至 GlobalState_Free。 */
typedef struct SZrSelectiveAllocatorContext {
    TZrSize failAllocateSize;
    TZrBool failAllocateActive;
    TZrUInt32 failAllocateCount;
} SZrSelectiveAllocatorContext;

/* 分配失败只针对当前用例设定的大小；其余 VM 分配仍委托测试运行时。 */
static TZrPtr test_selective_allocator(TZrPtr userData,
                                       TZrPtr pointer,
                                       TZrSize originalSize,
                                       TZrSize newSize,
                                       TZrInt64 flag) {
    SZrSelectiveAllocatorContext *context = (SZrSelectiveAllocatorContext *)userData;

    /* 不拦截释放或其他尺寸分配；用例只检测指定热路径是否尝试额外分配。 */
    if (context != ZR_NULL &&
        context->failAllocateActive &&
        pointer == ZR_NULL &&
        newSize == context->failAllocateSize) {
        context->failAllocateCount++;
        return ZR_NULL;
    }

    return ZrTests_Runtime_Allocator_Default(userData, pointer, originalSize, newSize, flag);
}

/* 在全局状态初始化时注入选择性分配器；调用方用 ZrCore_GlobalState_Free 收尾。 */
static SZrState *create_runtime_state_with_selective_allocator(SZrSelectiveAllocatorContext *context) {
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *global = ZrCore_GlobalState_New(test_selective_allocator, context, 12345, &callbacks);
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

/* 将 GC 忽略表填满，让后续任何临时注册都必然触发可拦截的扩容。 */
static void fill_ignore_registry_to_capacity(SZrState *state) {
    SZrGarbageCollector *collector;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(state->global->garbageCollector);

    collector = state->global->garbageCollector;
    do {
        SZrObject *fillerObject = ZrCore_Object_New(state, ZR_NULL);

        TEST_ASSERT_NOT_NULL(fillerObject);
        ZrCore_Object_Init(state, fillerObject);
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(fillerObject)));
    } while (collector->ignoredObjectCount < collector->ignoredObjectCapacity);
}

/* 与当前 GC 的双倍扩容布局配对；只供选择性分配器设定失败阈值。 */
static TZrSize ignore_registry_growth_allocation_size(const SZrGarbageCollector *collector) {
    TZrSize currentCapacity;

    TEST_ASSERT_NOT_NULL(collector);

    currentCapacity = collector->ignoredObjectCapacity;
    TEST_ASSERT_TRUE(currentCapacity > 0u);
    return currentCapacity * 2u * sizeof(SZrRawObject *);
}

/* 将 fixture 的栈上成员/缓存数组借给 GC 管理的函数对象，覆盖真实函数对象参与的查找路径。 */
static SZrFunction *create_runtime_fixture_function(SZrState *state, SZrMemberAccessFixture *fixture) {
    SZrFunction *function;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    function->memberEntries = fixture->function.memberEntries;
    function->memberEntryLength = fixture->function.memberEntryLength;
    function->callSiteCaches = fixture->function.callSiteCaches;
    function->callSiteCacheLength = fixture->function.callSiteCacheLength;
    function->prototypeInstances = fixture->function.prototypeInstances;
    function->prototypeInstancesLength = fixture->function.prototypeInstancesLength;
    return function;
}

/* VM 销毁可能回收该函数；先断开指向调用方栈上 fixture 的借用，避免释放路径误处理。 */
static void detach_runtime_fixture_function(SZrFunction *function) {
    if (function == ZR_NULL) {
        return;
    }

    function->memberEntries = ZR_NULL;
    function->memberEntryLength = 0;
    function->callSiteCaches = ZR_NULL;
    function->callSiteCacheLength = 0;
    function->prototypeInstances = ZR_NULL;
    function->prototypeInstancesLength = 0;
}

/* 构造对象存储层接受的字符串值键，供 fixture 的写入与缓存命中用例共享。 */
static void init_string_key(SZrState *state, SZrString *stringValue, SZrTypeValue *outKey) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(stringValue);
    TEST_ASSERT_NOT_NULL(outKey);

    ZrCore_Value_InitAsRawObject(state, outKey, ZR_CAST_RAW_OBJECT_AS_SUPER(stringValue));
    outKey->type = ZR_VALUE_TYPE_STRING;
}

/* 把测试回调装入 VM 原生闭包，供属性 getter 的成员读取路径直接调用。 */
static SZrFunction *create_native_callable(SZrState *state, FZrNativeFunction nativeFunction) {
    SZrClosureNative *closure;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(nativeFunction);

    closure = ZrCore_ClosureNative_New(state, 0);
    TEST_ASSERT_NOT_NULL(closure);

    closure->nativeFunction = nativeFunction;
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    return ZR_CAST(SZrFunction *, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
}

/* 属性 getter 用固定返回值隔离调用帧恢复成本；只能在有效 native 调用帧内运行。 */
static TZrInt64 test_member_property_getter_native(SZrState *state) {
    TZrStackValuePointer base;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL) {
        return 0;
    }

    base = state->callInfoList->functionBase.valuePointer;
    ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValueNoProfile(base), 77);
    state->stackTop.valuePointer = base + 1;
    return 1;
}

/* 建立真实原型、实例与成员键，但让调用点元数据由 fixture 持有以便用例构造 PIC 状态。 */
static void init_member_access_fixture(SZrState *state, SZrMemberAccessFixture *fixture, TZrInt64 storedValue) {
    SZrString *typeName;
    SZrMemberDescriptor descriptor;
    SZrObject *instance;
    SZrTypeValue key;
    SZrTypeValue value;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);

    memset(fixture, 0, sizeof(*fixture));

    typeName = ZrCore_String_CreateFromNative(state, "HotPathMemberBox");
    fixture->memberName = ZrCore_String_CreateFromNative(state, "value");
    TEST_ASSERT_NOT_NULL(typeName);
    TEST_ASSERT_NOT_NULL(fixture->memberName);

    fixture->prototype = ZrCore_ObjectPrototype_New(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(fixture->prototype);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = fixture->memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
    descriptor.isWritable = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, fixture->prototype, &descriptor));

    instance = ZrCore_Object_New(state, fixture->prototype);
    TEST_ASSERT_NOT_NULL(instance);
    ZrCore_Object_Init(state, instance);
    fixture->instance = instance;

    init_string_key(state, fixture->memberName, &key);
    ZrCore_Value_InitAsInt(state, &value, storedValue);
    ZrCore_Object_SetValue(state, instance, &key, &value);

    ZrCore_Value_InitAsRawObject(state, &fixture->receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    fixture->receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    fixture->memberEntry.symbol = fixture->memberName;
    fixture->memberEntry.entryKind = ZR_FUNCTION_MEMBER_ENTRY_KIND_SYMBOL;
    fixture->function.memberEntries = &fixture->memberEntry;
    fixture->function.memberEntryLength = 1;
    fixture->function.callSiteCaches = &fixture->cacheEntry;
    fixture->function.callSiteCacheLength = 1;

    fixture->cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    fixture->cacheEntry.instructionIndex = 0;
    fixture->cacheEntry.memberEntryIndex = 0;
    fixture->cacheEntry.picSlotCount = 1;
    fixture->cacheEntry.picSlots[0].cachedReceiverPrototype = fixture->prototype;
    fixture->cacheEntry.picSlots[0].cachedOwnerPrototype = fixture->prototype;
    fixture->cacheEntry.picSlots[0].cachedReceiverVersion = fixture->prototype->super.memberVersion;
    fixture->cacheEntry.picSlots[0].cachedOwnerVersion = fixture->prototype->super.memberVersion;
    fixture->cacheEntry.picSlots[0].cachedDescriptorIndex = 0;
}

/* 与 struct 值形成对照：普通堆对象在读取成员结果时允许复用原对象身份。 */
static SZrObject *create_plain_member_value_object(SZrState *state) {
    SZrObject *object;

    TEST_ASSERT_NOT_NULL(state);

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);
    return object;
}

/* 构造按值语义的 struct 对象，用来验证读取热路径仍复制结果。 */
static SZrObject *create_struct_member_value_object(SZrState *state, TZrNativeString prototypeNameNative) {
    SZrString *prototypeName;
    SZrStructPrototype *prototype;
    SZrObject *object;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(prototypeNameNative);

    prototypeName = ZrCore_String_CreateFromNative(state, prototypeNameNative);
    TEST_ASSERT_NOT_NULL(prototypeName);
    prototype = ZrCore_StructPrototype_New(state, prototypeName);
    TEST_ASSERT_NOT_NULL(prototype);

    object = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    TEST_ASSERT_NOT_NULL(object);
    object->prototype = &prototype->super;
    ZrCore_Object_Init(state, object);
    return object;
}

/* 写入成员后取回实际存储 pair，让缓存与所有权测试锚定同一底层槽。 */
static SZrHashKeyValuePair *set_member_access_fixture_object_value(SZrState *state,
                                                                   SZrMemberAccessFixture *fixture,
                                                                   SZrObject *object) {
    SZrTypeValue key;
    SZrTypeValue value;
    SZrHashKeyValuePair *pair;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);
    TEST_ASSERT_NOT_NULL(fixture->instance);
    TEST_ASSERT_NOT_NULL(fixture->memberName);
    TEST_ASSERT_NOT_NULL(object);

    init_string_key(state, fixture->memberName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
    value.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Object_SetValue(state, fixture->instance, &key, &value);

    pair = object_get_own_string_pair_by_name_cached_unchecked(state, fixture->instance, fixture->memberName);
    TEST_ASSERT_NOT_NULL(pair);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    return pair;
}

/* 属性描述符迫使成员读取进入 getter 调用链，用于检查结果槽与栈锚恢复。 */
static void init_property_getter_member_access_fixture(SZrState *state, SZrMemberAccessFixture *fixture) {
    SZrString *typeName;
    SZrMemberDescriptor descriptor;
    SZrObject *instance;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);

    memset(fixture, 0, sizeof(*fixture));

    typeName = ZrCore_String_CreateFromNative(state, "HotPathPropertyGetterBox");
    fixture->memberName = ZrCore_String_CreateFromNative(state, "value");
    TEST_ASSERT_NOT_NULL(typeName);
    TEST_ASSERT_NOT_NULL(fixture->memberName);

    fixture->prototype = ZrCore_ObjectPrototype_New(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(fixture->prototype);

    fixture->callableFunction = create_native_callable(state, test_member_property_getter_native);
    TEST_ASSERT_NOT_NULL(fixture->callableFunction);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = fixture->memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY;
    descriptor.isWritable = ZR_FALSE;
    descriptor.getterFunction = fixture->callableFunction;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, fixture->prototype, &descriptor));

    instance = ZrCore_Object_New(state, fixture->prototype);
    TEST_ASSERT_NOT_NULL(instance);
    ZrCore_Object_Init(state, instance);
    fixture->instance = instance;

    ZrCore_Value_InitAsRawObject(state, &fixture->receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    fixture->receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    fixture->memberEntry.symbol = fixture->memberName;
    fixture->memberEntry.entryKind = ZR_FUNCTION_MEMBER_ENTRY_KIND_SYMBOL;
    fixture->function.memberEntries = &fixture->memberEntry;
    fixture->function.memberEntryLength = 1;
    fixture->function.callSiteCaches = &fixture->cacheEntry;
    fixture->function.callSiteCacheLength = 1;

    fixture->cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    fixture->cacheEntry.instructionIndex = 0;
    fixture->cacheEntry.memberEntryIndex = 0;
    fixture->cacheEntry.picSlotCount = 1;
    fixture->cacheEntry.picSlots[0].cachedReceiverPrototype = fixture->prototype;
    fixture->cacheEntry.picSlots[0].cachedOwnerPrototype = fixture->prototype;
    fixture->cacheEntry.picSlots[0].cachedReceiverVersion = fixture->prototype->super.memberVersion;
    fixture->cacheEntry.picSlots[0].cachedOwnerVersion = fixture->prototype->super.memberVersion;
    fixture->cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
}

/* 多态缓存用例共享同一成员名，分别变化接收者的原型和对象身份。 */
static void init_shared_name_member_access_variant(SZrState *state,
                                                   SZrString *memberName,
                                                   TZrNativeString typeNameNative,
                                                   TZrInt64 storedValue,
                                                   SZrObjectPrototype **outPrototype,
                                                   SZrObject **outInstance,
                                                   SZrTypeValue *outReceiverValue) {
    SZrString *typeName;
    SZrMemberDescriptor descriptor;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrObjectPrototype *prototype;
    SZrObject *instance;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(memberName);
    TEST_ASSERT_NOT_NULL(typeNameNative);
    TEST_ASSERT_NOT_NULL(outPrototype);
    TEST_ASSERT_NOT_NULL(outInstance);
    TEST_ASSERT_NOT_NULL(outReceiverValue);

    typeName = ZrCore_String_CreateFromNative(state, typeNameNative);
    TEST_ASSERT_NOT_NULL(typeName);

    prototype = ZrCore_ObjectPrototype_New(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(prototype);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
    descriptor.isWritable = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, prototype, &descriptor));

    instance = ZrCore_Object_New(state, prototype);
    TEST_ASSERT_NOT_NULL(instance);
    ZrCore_Object_Init(state, instance);

    init_string_key(state, memberName, &key);
    ZrCore_Value_InitAsInt(state, &value, storedValue);
    ZrCore_Object_SetValue(state, instance, &key, &value);

    ZrCore_Value_InitAsRawObject(state, outReceiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    outReceiverValue->type = ZR_VALUE_TYPE_OBJECT;

    *outPrototype = prototype;
    *outInstance = instance;
}

/* 方法描述符加原型上的可调用值，验证 PIC 可缓存目标与接收者身份。 */
static void init_callable_member_access_fixture(SZrState *state, SZrMemberAccessFixture *fixture) {
    SZrString *typeName;
    SZrMemberDescriptor descriptor;
    SZrObject *instance;
    SZrTypeValue value;
    SZrTypeValue key;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);

    memset(fixture, 0, sizeof(*fixture));

    typeName = ZrCore_String_CreateFromNative(state, "HotPathCallableBox");
    fixture->memberName = ZrCore_String_CreateFromNative(state, "invoke");
    TEST_ASSERT_NOT_NULL(typeName);
    TEST_ASSERT_NOT_NULL(fixture->memberName);

    fixture->prototype = ZrCore_ObjectPrototype_New(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(fixture->prototype);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = fixture->memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_METHOD;
    descriptor.isWritable = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, fixture->prototype, &descriptor));

    fixture->callableFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(fixture->callableFunction);

    init_string_key(state, fixture->memberName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture->callableFunction));
    ZrCore_Object_SetValue(state, &fixture->prototype->super, &key, &value);

    instance = ZrCore_Object_New(state, fixture->prototype);
    TEST_ASSERT_NOT_NULL(instance);
    ZrCore_Object_Init(state, instance);
    fixture->instance = instance;

    ZrCore_Value_InitAsRawObject(state, &fixture->receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    fixture->receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    fixture->memberEntry.symbol = fixture->memberName;
    fixture->memberEntry.entryKind = ZR_FUNCTION_MEMBER_ENTRY_KIND_SYMBOL;
    fixture->function.memberEntries = &fixture->memberEntry;
    fixture->function.memberEntryLength = 1;
    fixture->function.callSiteCaches = &fixture->cacheEntry;
    fixture->function.callSiteCacheLength = 1;

    fixture->cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    fixture->cacheEntry.instructionIndex = 0;
    fixture->cacheEntry.memberEntryIndex = 0;
}

/* 原型仅含可调用成员值而无描述符，覆盖符号查找后缓存目标的退化路径。 */
static void init_descriptorless_callable_member_access_fixture(SZrState *state, SZrMemberAccessFixture *fixture) {
    SZrString *typeName;
    SZrObject *instance;
    SZrTypeValue value;
    SZrTypeValue key;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(fixture);

    memset(fixture, 0, sizeof(*fixture));

    typeName = ZrCore_String_CreateFromNative(state, "HotPathDescriptorlessCallableBox");
    fixture->memberName = ZrCore_String_CreateFromNative(state, "step");
    TEST_ASSERT_NOT_NULL(typeName);
    TEST_ASSERT_NOT_NULL(fixture->memberName);

    fixture->prototype = ZrCore_ObjectPrototype_New(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(fixture->prototype);

    fixture->callableFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(fixture->callableFunction);

    init_string_key(state, fixture->memberName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture->callableFunction));
    ZrCore_Object_SetValue(state, &fixture->prototype->super, &key, &value);

    instance = ZrCore_Object_New(state, fixture->prototype);
    TEST_ASSERT_NOT_NULL(instance);
    ZrCore_Object_Init(state, instance);
    fixture->instance = instance;

    ZrCore_Value_InitAsRawObject(state, &fixture->receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(instance));
    fixture->receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    fixture->memberEntry.symbol = fixture->memberName;
    fixture->memberEntry.entryKind = ZR_FUNCTION_MEMBER_ENTRY_KIND_SYMBOL;
    fixture->function.memberEntries = &fixture->memberEntry;
    fixture->function.memberEntryLength = 1;
    fixture->function.callSiteCaches = &fixture->cacheEntry;
    fixture->function.callSiteCacheLength = 1;

    fixture->cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    fixture->cacheEntry.instructionIndex = 0;
    fixture->cacheEntry.memberEntryIndex = 0;
}

/* 计数器按用例归零并绑定当前 state/TLS，避免其他 VM 活动混入热路径断言。 */
static void reset_profile_counters(SZrState *state, SZrProfileRuntime *profileRuntime) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(profileRuntime);

    memset(profileRuntime, 0, sizeof(*profileRuntime));
    memset(profileRuntime->helperCounts, 0, sizeof(profileRuntime->helperCounts));
    profileRuntime->recordHelpers = ZR_TRUE;
    profileRuntime->recordSlowPaths = ZR_TRUE;
    state->global->profileRuntime = profileRuntime;
    ZrCore_Profile_SetCurrentState(state);
}

/* 刻意清空 TLS 当前 state，证明执行辅助计数从显式 state 而非线程局部上下文取得。 */
static void reset_profile_counters_from_state_only(SZrState *state, SZrProfileRuntime *profileRuntime) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(profileRuntime);

    memset(profileRuntime, 0, sizeof(*profileRuntime));
    profileRuntime->recordHelpers = ZR_TRUE;
    profileRuntime->recordSlowPaths = ZR_TRUE;
    state->global->profileRuntime = profileRuntime;
    ZrCore_Profile_SetCurrentState(ZR_NULL);
}

/* 离开用例前撤销栈上 profileRuntime 的全局借用和 TLS 绑定。 */
static void clear_profile_counters(SZrState *state) {
    if (state != ZR_NULL && state->global != ZR_NULL) {
        state->global->profileRuntime = ZR_NULL;
    }
    ZrCore_Profile_SetCurrentState(ZR_NULL);
}

/* 把结果置于当前 VM 帧内，并预留调用头部空间，以测试可复用的真实栈根结果槽。 */
static SZrTypeValue *reserve_stack_result_slot_with_headroom(SZrState *state, TZrSize headroomSlots) {
    TZrStackValuePointer functionBase;
    SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);

    TEST_ASSERT_TRUE(headroomSlots <= (TZrSize)(state->stackTail.valuePointer - state->stackBase.valuePointer));

    functionBase = state->stackTail.valuePointer - (2 + headroomSlots);
    TEST_ASSERT_TRUE(functionBase >= state->stackBase.valuePointer);

    ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(functionBase));
    result = ZrCore_Stack_GetValue(functionBase + 1);
    TEST_ASSERT_NOT_NULL(result);
    ZrCore_Value_ResetAsNull(result);

    state->baseCallInfo.functionBase.valuePointer = functionBase;
    state->baseCallInfo.functionTop.valuePointer = functionBase + 2;
    state->baseCallInfo.previous = ZR_NULL;
    state->baseCallInfo.next = ZR_NULL;
    state->callInfoList = &state->baseCallInfo;
    state->stackTop.valuePointer = functionBase + 2;

    return result;
}

/* 无额外 headroom 的所有权别名场景也复用同一帧布局。 */
static SZrTypeValue *reserve_stack_result_slot(SZrState *state) {
    return reserve_stack_result_slot_with_headroom(state, 0u);
}

static void test_member_get_by_name_fast_path_skips_extra_stable_result_copy(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 41);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(41, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_RESET_NULL]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_fast_path_skips_extra_stable_result_copy(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_RESET_NULL]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_instance_field_pair_hit_plain_heap_object_reuses_original_object(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrObject *storedObject;
    SZrHashKeyValuePair *storedPair;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    storedObject = create_plain_member_value_object(state);
    storedPair = set_member_access_fixture_object_value(state, &fixture, storedObject);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = storedPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_EQUAL_PTR(storedPair->value.value.object, result.value.object);
    TEST_ASSERT_EQUAL_PTR(storedObject, ZR_CAST_OBJECT(state, result.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, result.ownershipKind);
    TEST_ASSERT_NULL(result.ownershipControl);
    TEST_ASSERT_NULL(result.ownershipWeakRef);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_instance_field_pair_hit_struct_object_still_clones_result(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrObject *sourceObject;
    SZrHashKeyValuePair *storedPair;
    SZrObject *storedObject;
    SZrObject *copiedObject;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    sourceObject = create_struct_member_value_object(state, "HotPathPairStructValue");
    storedPair = set_member_access_fixture_object_value(state, &fixture, sourceObject);
    storedObject = ZR_CAST_OBJECT(state, storedPair->value.value.object);
    TEST_ASSERT_NOT_NULL(storedObject);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = storedPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_NOT_EQUAL(storedPair->value.value.object, result.value.object);
    copiedObject = ZR_CAST_OBJECT(state, result.value.object);
    TEST_ASSERT_NOT_NULL(copiedObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_STRUCT, copiedObject->internalType);
    TEST_ASSERT_EQUAL_PTR(storedObject->prototype, copiedObject->prototype);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_hit_plain_heap_object_reuses_original_object(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;
    SZrObject *storedObject;
    SZrHashKeyValuePair *storedPair;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    storedObject = create_plain_member_value_object(state);
    storedPair = set_member_access_fixture_object_value(state, &fixture, storedObject);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_EQUAL_PTR(storedPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(storedPair->value.value.object, result.value.object);
    TEST_ASSERT_EQUAL_PTR(storedObject, ZR_CAST_OBJECT(state, result.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, result.ownershipKind);
    TEST_ASSERT_NULL(result.ownershipControl);
    TEST_ASSERT_NULL(result.ownershipWeakRef);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_hit_struct_object_still_clones_result(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;
    SZrObject *sourceObject;
    SZrHashKeyValuePair *storedPair;
    SZrObject *storedObject;
    SZrObject *copiedObject;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    sourceObject = create_struct_member_value_object(state, "HotPathObjectStructValue");
    storedPair = set_member_access_fixture_object_value(state, &fixture, sourceObject);
    storedObject = ZR_CAST_OBJECT(state, storedPair->value.value.object);
    TEST_ASSERT_NOT_NULL(storedObject);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_EQUAL_PTR(storedPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_NOT_EQUAL(storedPair->value.value.object, result.value.object);
    copiedObject = ZR_CAST_OBJECT(state, result.value.object);
    TEST_ASSERT_NOT_NULL(copiedObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_STRUCT, copiedObject->internalType);
    TEST_ASSERT_EQUAL_PTR(storedObject->prototype, copiedObject->prototype);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_stack_slot_fast_path_skips_anchor_copy(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 97);
    result = reserve_stack_result_slot_with_headroom(state, 2u);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result->type);
    TEST_ASSERT_EQUAL_INT64(97, result->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_RESET_NULL]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_STACK_GET_VALUE]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_property_getter_stack_slot_skips_anchor_restore_stack_lookup_when_stack_unchanged(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);
    init_property_getter_member_access_fixture(state, &fixture);
    result = reserve_stack_result_slot_with_headroom(state, 2u);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result->type);
    TEST_ASSERT_EQUAL_INT64(77, result->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_STACK_GET_VALUE]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_hit_does_not_record_callsite_lookup_slowpath(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.slowPathCounts[ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_LOOKUP]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_hit_does_not_record_callsite_lookup_slowpath(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.slowPathCounts[ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_LOOKUP]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_stores_callable_target_for_method_descriptor(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, fixture.cacheEntry.picSlots[0].cachedFunction);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_stores_receiver_object_for_callable_method_descriptor(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedReceiverVersion);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedOwnerVersion);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_stores_callable_target_for_descriptorless_prototype_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_descriptorless_callable_member_access_fixture(state, &fixture);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, fixture.cacheEntry.picSlots[0].cachedFunction);
    TEST_ASSERT_EQUAL_UINT32(ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE,
                             fixture.cacheEntry.picSlots[0].cachedDescriptorIndex);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_descriptorless_callable_receiver_slot_hits_on_second_access(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_descriptorless_callable_member_access_fixture(state, &fixture);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_descriptorless_callable_refresh_survives_receiver_result_alias(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue *sharedSlot;

    TEST_ASSERT_NOT_NULL(state);
    init_descriptorless_callable_member_access_fixture(state, &fixture);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    sharedSlot = reserve_stack_result_slot(state);
    ZrCore_Value_Copy(state, sharedSlot, &fixture.receiverValue);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, sharedSlot, sharedSlot));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, sharedSlot->value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, fixture.cacheEntry.picSlots[0].cachedFunction);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);

    ZrCore_Value_Copy(state, sharedSlot, &fixture.receiverValue);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, sharedSlot, sharedSlot));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, sharedSlot->value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_marks_instance_field_slot_kind(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT8(ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD,
                            fixture.cacheEntry.picSlots[0].cachedAccessKind);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_stores_receiver_pair_for_instance_field_descriptor(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedReceiverVersion);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_stores_receiver_object_for_instance_field_pair_descriptor(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_uses_bound_member_entry_without_descriptor_name(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;
    SZrObjectPrototype *prototypeInstances[1];

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.memberEntry.entryKind = ZR_FUNCTION_MEMBER_ENTRY_KIND_BOUND_DESCRIPTOR;
    fixture.memberEntry.prototypeIndex = 0u;
    fixture.memberEntry.descriptorIndex = 0u;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    prototypeInstances[0] = fixture.prototype;
    fixture.function.prototypeInstances = prototypeInstances;
    fixture.function.prototypeInstancesLength = 1u;
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[0].cachedOwnerPrototype);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picSlots[0].cachedDescriptorIndex);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_instance_field_hit_does_not_fallback_when_descriptor_index_is_missing(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_instance_field_pair_hit_does_not_require_descriptor_or_member_name(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* BUG: init_member_access_fixture 保留了 picSlots[0] 的 receiver/owner 原型缓存，
 * 本用例与前一 pair 命中用例构造相同；若热路径重新依赖形状缓存，仍可能通过测试。
 * 证据：夹具初始化设置这两个原型，而下面没有清空它们。 */
static void test_member_get_cached_instance_field_pair_receiver_object_hit_does_not_require_receiver_shape_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedReceiverVersion);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedOwnerVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_backfills_cached_member_name_for_symbolless_followup(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);

    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_object_backfills_pair_from_slot_cached_name_without_descriptor_or_symbol(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_object_version_mismatch_clears_slot_and_falls_back(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.prototype->super.memberVersion++;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[1].cachedMemberName);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_object_hit_ignores_earlier_stale_prototype_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_object_backfills_cached_member_name_to_sibling_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrObjectPrototype *otherPrototype;
    SZrObject *otherInstance;
    SZrTypeValue otherReceiverValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxSibling", 105, &otherPrototype, &otherInstance, &otherReceiverValue);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = otherPrototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = otherPrototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = otherInstance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = otherPrototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = otherPrototype->super.memberVersion;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &otherReceiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[1].cachedMemberName);

    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_instance_field_hit_does_not_fallback_when_descriptor_index_is_missing(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* The first write to a new object of the cached class adds the field and leaves the cached object as it is. */
static void test_member_set_cached_adds_missing_field_of_new_instance(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrFunctionCallSitePicSlot *slot;
    SZrTypeValue assignedValue;
    SZrTypeValue receiver;
    SZrTypeValue key;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    slot = &fixture.cacheEntry.picSlots[0];
    slot->cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    slot->cachedReceiverObject = fixture.instance;
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.memberName));
    key.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    for (int round = 0; round < 3; round++) {
        TZrBool isWritable = (TZrBool)(round < 2);
        SZrObject *object = ZrCore_Object_New(state, fixture.prototype);
        const SZrTypeValue *stored;

        TEST_ASSERT_NOT_NULL(object);
        ZrCore_Object_Init(state, object);
        ZrCore_Value_InitAsRawObject(state, &receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
        fixture.prototype->memberDescriptors[0].isWritable = isWritable;
        if (round == 1) {
            /* The same class can be found in a later slot as well. */
            fixture.cacheEntry.picSlots[1] = *slot;
            memset(slot, 0, sizeof(*slot));
            fixture.cacheEntry.picSlotCount = 2u;
        }
        TEST_ASSERT_EQUAL_INT(isWritable, execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiver,
                                                                      &assignedValue));
        stored = ZrCore_Object_GetValue(state, object, &key);
        TEST_ASSERT_EQUAL_UINT64(isWritable ? 1u : 0u, object->nodeMap.elementCount);
        if (isWritable) {
            TEST_ASSERT_NOT_NULL(stored);
            TEST_ASSERT_EQUAL_INT64(105, stored->value.nativeObject.nativeInt64);
            TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[round].cachedReceiverObject);
            TEST_ASSERT_EQUAL_UINT32((TZrUInt32)round + 1u, fixture.cacheEntry.runtimeHitCount);
            TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
        }
    }

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

/* The short write path adds a field that the object does not have yet, even when the name of another field shares its
 * hash bucket. It refuses everything that the general path has to check. */
static void test_execution_short_field_write_adds_missing_field(void) {
    enum { ADDS, SHARED_BUCKET, OTHER_CLASS, CHANGED_CLASS, READ_ONLY, CONSTANT, NO_NAME, OWNED_VALUE, CASE_COUNT };
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunctionCallSitePicSlot *slot;
    SZrTypeValue key;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 1u;
    fixture.cacheEntry.runtimeHitCount = 0u;
    slot = &fixture.cacheEntry.picSlots[0];
    slot->cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    slot->cachedReceiverObject = fixture.instance;
    slot->cachedMemberName = fixture.memberName;
    init_string_key(state, fixture.memberName, &key);

    for (int kind = ADDS; kind < CASE_COUNT; kind++) {
        TZrBool isAdded = (TZrBool)(kind == ADDS || kind == SHARED_BUCKET);
        SZrTypeValue *receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
        SZrTypeValue *value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
        SZrFunctionCallSitePicSlot savedSlot = *slot;
        SZrObject *object = ZrCore_Object_New(state, kind == OTHER_CLASS ? ZR_NULL : fixture.prototype);
        TZrUInt32 fieldCount = kind == SHARED_BUCKET ? 1u : 0u;
        const SZrTypeValue *stored;

        TEST_ASSERT_NOT_NULL(object);
        ZrCore_Object_Init(state, object);
        ZrCore_Value_InitAsRawObject(state, receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
        ZrCore_Value_InitAsInt(state, value, 100 + kind);
        if (kind == SHARED_BUCKET) {
            SZrTypeValue otherKey;
            TZrChar name[24];
            TZrUInt32 suffix = 0u;

            do {
                snprintf(name, sizeof(name), "other%u", (unsigned)suffix++);
                init_string_key(state, ZrCore_String_Create(state, name, strlen(name)), &otherKey);
            } while (ZR_HASH_MOD(otherKey.value.object->hash, object->nodeMap.capacity) !=
                     ZR_HASH_MOD(key.value.object->hash, object->nodeMap.capacity));
            ZrCore_Object_SetValue(state, object, &otherKey, value);
        }
        if (kind == CHANGED_CLASS) slot->cachedReceiverVersion++;
        if (kind == NO_NAME) slot->cachedMemberName = ZR_NULL;
        if (kind == OWNED_VALUE) value->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE;
        fixture.prototype->memberDescriptors[0].isWritable = (TZrBool)(kind != READ_ONLY);
        fixture.memberEntry.reserved0 = kind == CONSTANT ? ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE : 0u;

        TEST_ASSERT_EQUAL_INT_MESSAGE(
                isAdded, ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value), "result");
        value->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
        *slot = savedSlot;
        stored = ZrCore_Object_GetValue(state, object, &key);
        TEST_ASSERT_EQUAL_UINT64(fieldCount + (isAdded ? 1u : 0u), object->nodeMap.elementCount);
        TEST_ASSERT_EQUAL_INT(isAdded, stored != ZR_NULL);
        TEST_ASSERT_EQUAL_UINT32(kind == ADDS ? 1u : 2u, fixture.cacheEntry.runtimeHitCount);
        if (isAdded) TEST_ASSERT_EQUAL_INT64(100 + kind, stored->value.nativeObject.nativeInt64);
    }
    ZrTests_Runtime_State_Destroy(state);
}

/* Another file has registered a type of the same name, so the global object holds that one. */
static void test_execution_type_of_own_file_comes_before_shared_type(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *sharedName;
    SZrString *otherName;
    SZrObjectPrototype *own;
    SZrObjectPrototype *other;
    SZrObjectPrototype *instances[2];
    SZrFunction *owner;
    SZrFunction *child;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrTypeValue result;
    TZrByte marker = 0u;

    TEST_ASSERT_NOT_NULL(state);
    sharedName = ZrCore_String_CreateFromNative(state, "OwnFileType");
    otherName = ZrCore_String_CreateFromNative(state, "OtherFileType");
    own = ZrCore_ObjectPrototype_New(state, sharedName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    other = ZrCore_ObjectPrototype_New(state, sharedName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    owner = ZrCore_Function_New(state);
    child = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(own);
    TEST_ASSERT_NOT_NULL(other);
    TEST_ASSERT_NOT_NULL(owner);
    TEST_ASSERT_NOT_NULL(child);
    init_string_key(state, sharedName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(other));
    value.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Object_SetValue(state, ZR_CAST_OBJECT(state, state->global->zrObject.value.object), &key, &value);

    /* The first type could not be created. */
    instances[0] = ZR_NULL;
    instances[1] = own;
    owner->prototypeData = &marker;
    owner->prototypeDataLength = 1u;
    owner->prototypeCount = 2u;
    owner->prototypeInstances = instances;
    owner->prototypeInstancesLength = 2u;
    child->prototypeContextFunction = owner;

    TEST_ASSERT_EQUAL_PTR(own, ZrCore_Execution_FindDeclaredType(state, owner, sharedName));
    TEST_ASSERT_EQUAL_PTR(own, ZrCore_Execution_FindDeclaredType(state, child, sharedName));
    TEST_ASSERT_NULL(ZrCore_Execution_FindDeclaredType(state, child, otherName));
    TEST_ASSERT_NULL(ZrCore_Execution_FindDeclaredType(state, child, ZR_NULL));
    TEST_ASSERT_NULL(ZrCore_Execution_FindDeclaredType(state, ZR_NULL, sharedName));

    ZrCore_Value_InitAsInt(state, &result, 7);
    TEST_ASSERT_TRUE(ZrCore_Execution_TryGetDeclaredType(state, child, &state->global->zrObject, sharedName, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_EQUAL_PTR(own, result.value.object);

    /* Other names, and members of other objects, are read as before. */
    ZrCore_Value_InitAsInt(state, &result, 7);
    TEST_ASSERT_FALSE(ZrCore_Execution_TryGetDeclaredType(state, child, &state->global->zrObject, otherName, &result));
    TEST_ASSERT_FALSE(ZrCore_Execution_TryGetDeclaredType(state, child, &value, sharedName, &result));
    TEST_ASSERT_FALSE(ZrCore_Execution_TryGetDeclaredType(state, child, &key, sharedName, &result));
    TEST_ASSERT_EQUAL_INT64(7, result.value.nativeObject.nativeInt64);

    owner->prototypeData = ZR_NULL;
    owner->prototypeDataLength = 0u;
    owner->prototypeCount = 0u;
    owner->prototypeInstances = ZR_NULL;
    owner->prototypeInstancesLength = 0u;
    TEST_ASSERT_NULL(ZrCore_Execution_FindDeclaredType(state, child, sharedName));
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedReceiverVersion);
    TEST_ASSERT_EQUAL_UINT32(fixture.prototype->super.memberVersion,
                             fixture.cacheEntry.picSlots[0].cachedOwnerVersion);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_object_backfills_cached_member_name_for_symbolless_followup(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);

    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 106);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(106, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_object_backfills_pair_from_slot_cached_name_without_descriptor_or_symbol(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    ZrCore_Value_InitAsInt(state, &assignedValue, 106);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(106, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[1].cachedMemberName);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_object_backfills_cached_member_name_to_sibling_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrObjectPrototype *otherPrototype;
    SZrObject *otherInstance;
    SZrTypeValue otherReceiverValue;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxSiblingSet", 205, &otherPrototype, &otherInstance, &otherReceiverValue);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = otherPrototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = otherPrototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = otherInstance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = otherPrototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = otherPrototype->super.memberVersion;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 305);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &otherReceiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[0].cachedMemberName);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, fixture.cacheEntry.picSlots[1].cachedMemberName);

    runtimeFunction->memberEntries = ZR_NULL;
    runtimeFunction->memberEntryLength = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 106);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(106, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_object_hit_ignores_earlier_stale_prototype_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_descriptor_hit_ignores_earlier_stale_prototype_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_object_version_mismatch_clears_slot_and_falls_back(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.prototype->memberDescriptors[0].name = ZR_NULL;
    fixture.prototype->super.memberVersion++;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

/* BUG: 本用例没有清空夹具预置的 receiver/owner 原型缓存，与后一个 pair 命中
 * 用例的输入和断言相同；将来误把形状缓存作为前提时，名称承诺的退化场景不会失败。 */
static void test_member_set_cached_instance_field_pair_receiver_object_hit_does_not_require_receiver_shape_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_instance_field_pair_hit_does_not_require_descriptor_or_member_name(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_instance_field_pair_hit_does_not_bump_receiver_member_version(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_instance_field_pair_non_hidden_slow_lane_does_not_touch_hidden_items_literal_cache(
        void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrObject *hiddenItemsObject;
    SZrObject *assignedObject;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;
    TZrSize stringCountBefore;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedIsStatic =
            ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsPair = ZR_NULL;
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    ZrCore_Value_ResetAsNull(&assignedValue);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, &assignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));

    allocatorContext.failAllocateSize = sizeof(SZrString) + ZR_VM_SHORT_STRING_MAX;
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;
    stringCountBefore = state->global->stringTable->stringHashSet.elementCount;

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));

    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)stringCountBefore,
                             (TZrUInt32)state->global->stringTable->stringHashSet.elementCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, fixture.instance->cachedHiddenItemsObject);
    TEST_ASSERT_NULL(fixture.instance->cachedHiddenItemsPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrCore_GlobalState_Free(state->global);
}

static void test_member_set_cached_exact_receiver_object_non_hidden_slow_lane_does_not_touch_hidden_items_literal_cache(
        void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrObject *hiddenItemsObject;
    SZrObject *assignedObject;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;
    TZrSize stringCountBefore;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.picSlots[0].cachedMemberName = fixture.memberName;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedIsStatic =
            ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
    fixture.function.memberEntries = ZR_NULL;
    fixture.function.memberEntryLength = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsPair = ZR_NULL;
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    ZrCore_Value_ResetAsNull(&assignedValue);
    TEST_ASSERT_TRUE(ZrCore_Ownership_InitUniqueValue(
            state, &assignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));

    allocatorContext.failAllocateSize = sizeof(SZrString) + ZR_VM_SHORT_STRING_MAX;
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;
    stringCountBefore = state->global->stringTable->stringHashSet.elementCount;

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));

    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)stringCountBefore,
                             (TZrUInt32)state->global->stringTable->stringHashSet.elementCount);
    TEST_ASSERT_NOT_NULL(fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, fixture.instance->cachedHiddenItemsObject);
    TEST_ASSERT_NULL(fixture.instance->cachedHiddenItemsPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrCore_GlobalState_Free(state->global);
}

static void test_member_get_cached_exact_receiver_pair_hit_ignores_cached_version_mismatch(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_pair_hit_ignores_cached_version_mismatch(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_pair_hit_ignores_cached_version_mismatch(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_multi_slot_exact_receiver_pair_hit_ignores_cached_version_mismatch(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_exact_receiver_pair_hit_records_helpers_from_state_without_tls_current(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);
    profileRuntime.recordMemory = ZR_TRUE;

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(sizeof(SZrTypeValue),
                             profileRuntime.memoryMetricCounts[ZR_PROFILE_MEMORY_VALUE_COPY_BYTES]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_set_cached_exact_receiver_pair_hit_records_helpers_from_state_without_tls_current(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);
    profileRuntime.recordMemory = ZR_TRUE;

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);
    TEST_ASSERT_EQUAL_UINT64(sizeof(SZrTypeValue),
                             profileRuntime.memoryMetricCounts[ZR_PROFILE_MEMORY_VALUE_COPY_BYTES]);

    clear_profile_counters(state);
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_get_hot_fast_hits_and_records_helpers(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_get_hot_fast(
            state, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_get_hot_fast_ignores_cached_version_mismatch(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_get_hot_fast(
            state, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_get_checked_object_hot_fast_hits_and_records_helpers(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_get_hot_fast_checked_object(
            state, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_set_hot_fast_hits_and_records_helpers(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_set_hot_fast(
            state, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_set_hot_fast_non_hidden_slow_lane_updates_value_with_hidden_items_cached_state(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrObject *hiddenItemsObject;
    SZrObject *assignedObject;
    SZrTypeValue assignedValue;
    SZrTypeValue result;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.picSlots[0].cachedIsStatic =
            ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsPair = ZR_NULL;
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;
    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    ZrCore_Value_ResetAsNull(&assignedValue);
    TEST_ASSERT_TRUE(
            ZrCore_Ownership_InitUniqueValue(state, &assignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    ZrCore_Value_ResetAsNull(&result);
    initialMemberVersion = fixture.instance->memberVersion;

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_set_hot_fast(
            state, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, fixture.instance->cachedStringLookupPair->value.type);
    TEST_ASSERT_EQUAL_PTR(
            ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), fixture.instance->cachedStringLookupPair->value.value.object);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, fixture.instance->cachedHiddenItemsObject);
    TEST_ASSERT_NULL(fixture.instance->cachedHiddenItemsPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), result.value.object);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_dispatch_exact_receiver_pair_set_checked_object_hot_fast_hits_and_records_helpers(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = fixture.instance->cachedStringLookupPair;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_try_dispatch_exact_receiver_pair_set_hot_fast_checked_object(
            state, &fixture.function, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    ZrTests_Runtime_State_Destroy(state);
}

/* 用不同原型填满 PIC 再访问第五种接收者，确认轮换淘汰且既有其他槽仍可命中。 */
static void test_member_set_cached_refresh_replaces_oldest_pic_slot_when_capacity_is_full(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrObjectPrototype *prototypeB;
    SZrObjectPrototype *prototypeC;
    SZrObjectPrototype *prototypeD;
    SZrObjectPrototype *prototypeE;
    SZrObject *instanceB;
    SZrObject *instanceC;
    SZrObject *instanceD;
    SZrObject *instanceE;
    SZrTypeValue receiverValueB;
    SZrTypeValue receiverValueC;
    SZrTypeValue receiverValueD;
    SZrTypeValue receiverValueE;
    SZrTypeValue assignedValue;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 11);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberSetBoxB", 22, &prototypeB, &instanceB, &receiverValueB);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberSetBoxC", 33, &prototypeC, &instanceC, &receiverValueC);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberSetBoxD", 44, &prototypeD, &instanceD, &receiverValueD);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberSetBoxE", 55, &prototypeE, &instanceE, &receiverValueE);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    memset(fixture.cacheEntry.picSlots, 0, sizeof(fixture.cacheEntry.picSlots));
    ZrCore_Value_ResetAsNull(&result);

    ZrCore_Value_InitAsInt(state, &assignedValue, 101);
    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(101, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[0].cachedReceiverPair);

    ZrCore_Value_InitAsInt(state, &assignedValue, 202);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueB, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &receiverValueB, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(202, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceB->cachedStringLookupPair, fixture.cacheEntry.picSlots[1].cachedReceiverPair);

    ZrCore_Value_InitAsInt(state, &assignedValue, 303);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueC, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &receiverValueC, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(303, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(3u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(3u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeC, fixture.cacheEntry.picSlots[2].cachedReceiverPrototype);

    ZrCore_Value_InitAsInt(state, &assignedValue, 404);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueD, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &receiverValueD, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(404, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeD, fixture.cacheEntry.picSlots[3].cachedReceiverPrototype);

    ZrCore_Value_InitAsInt(state, &assignedValue, 505);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueE, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &receiverValueE, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(505, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceE, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceB, fixture.cacheEntry.picSlots[1].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(prototypeC, fixture.cacheEntry.picSlots[2].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeD, fixture.cacheEntry.picSlots[3].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_UINT32(5u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);

    ZrCore_Value_InitAsInt(state, &assignedValue, 204);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueB, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &receiverValueB, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(204, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(5u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);

    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &assignedValue));
    TEST_ASSERT_TRUE(execution_member_get_by_name(state, ZR_NULL, &fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(105, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(6u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceE, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[1].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(fixture.instance->cachedStringLookupPair, fixture.cacheEntry.picSlots[1].cachedReceiverPair);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_set_existing_pair_plain_value_fast_updates_value_and_lookup_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    fixture.instance->cachedStringLookupPair = ZR_NULL;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_TRUE(
            object_try_set_existing_pair_plain_value_fast_unchecked(state, fixture.instance, pair, &assignedValue));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(pair, fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_set_existing_pair_plain_value_fast_rejects_hidden_items_cached_state(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrObject *hiddenItemsObject;
    SZrTypeValue assignedValue;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_FALSE(
            object_try_set_existing_pair_plain_value_fast_unchecked(state, fixture.instance, pair, &assignedValue));
    TEST_ASSERT_EQUAL_INT64(73, pair->value.value.nativeObject.nativeInt64);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_set_value_existing_pair_updates_value_and_bumps_member_version(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    ZrCore_Object_SetValue(state, fixture.instance, &pair->key, &assignedValue);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(pair, fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

/* 令忽略表扩容分配失败，确认栈内接收者和值能借用已有 VM 根完成成员写入。 */
static void test_execution_member_set_by_name_stack_operands_reuse_vm_stack_roots_without_ignore_registry_growth(void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrObject *assignedObject;
    SZrTypeValue *stackReceiver;
    SZrTypeValue *stackAssignedValue;
    SZrHashKeyValuePair *pair;
    TZrUInt32 initialMemberVersion;
    SZrGarbageCollector *collector;
    TZrSize ignoredObjectCountBefore;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(state->global->garbageCollector);

    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    stackReceiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    TEST_ASSERT_NOT_NULL(stackReceiver);
    *stackReceiver = fixture.receiverValue;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    stackAssignedValue = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    TEST_ASSERT_NOT_NULL(stackAssignedValue);
    ZrCore_Value_InitAsRawObject(state, stackAssignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject));
    stackAssignedValue->type = ZR_VALUE_TYPE_OBJECT;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    fill_ignore_registry_to_capacity(state);
    collector = state->global->garbageCollector;
    ignoredObjectCountBefore = collector->ignoredObjectCount;
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)collector->ignoredObjectCapacity, (TZrUInt32)ignoredObjectCountBefore);
    allocatorContext.failAllocateSize = ignore_registry_growth_allocation_size(collector);
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;

    TEST_ASSERT_TRUE(execution_member_set_by_name(
            state, ZR_NULL, stackReceiver, fixture.memberName, stackAssignedValue));

    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)ignoredObjectCountBefore, (TZrUInt32)collector->ignoredObjectCount);

    ZrCore_GlobalState_Free(state->global);
}

static void test_object_direct_storage_key_fast_path_reuses_live_short_string_key(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *memberName;
    SZrTypeValue key;
    SZrTypeValue normalizedKey;
    const SZrTypeValue *storageKey;

    TEST_ASSERT_NOT_NULL(state);

    memberName = ZrCore_String_CreateFromNative(state, "value");
    TEST_ASSERT_NOT_NULL(memberName);
    TEST_ASSERT_TRUE(ZrCore_String_IsShort(memberName));
    TEST_ASSERT_FALSE(ZrCore_RawObject_IsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)));

    init_string_key(state, memberName, &key);
    memset(&normalizedKey, 0, sizeof(normalizedKey));

    storageKey = object_try_get_direct_storage_key_unchecked(&key);

    TEST_ASSERT_EQUAL_PTR(&key, storageKey);
    TEST_ASSERT_EQUAL_INT(0, normalizedKey.type);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_execution_member_get_cached_descriptor_stack_receiver_hits_from_vm_stack_roots(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue *stackReceiver;
    SZrTypeValue *stackResult;

    TEST_ASSERT_NOT_NULL(state);

    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    stackReceiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    stackResult = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    TEST_ASSERT_NOT_NULL(stackReceiver);
    TEST_ASSERT_NOT_NULL(stackResult);
    *stackReceiver = fixture.receiverValue;
    ZrCore_Value_ResetAsNull(stackResult);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, stackReceiver, stackResult));

    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, stackResult->type);
    TEST_ASSERT_EQUAL_INT64(73, stackResult->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* Generated code reads and writes members through these two entries, with every operand on the stack. */
static void test_execution_cached_member_entries_read_and_write_through_the_call_site(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    TZrInstruction instruction = {0};
    SZrTypeValue *receiver;
    SZrTypeValue *value;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.function.instructionsList = &instruction;
    fixture.function.instructionsLength = 1u;
    memset(fixture.cacheEntry.picSlots, 0, sizeof(fixture.cacheEntry.picSlots));
    fixture.cacheEntry.picSlotCount = 0u;
    receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    *receiver = fixture.receiverValue;
    ZrCore_Value_ResetAsNull(value);

    /* The first read fills an empty cache and the second one hits it. */
    for (TZrUInt32 round = 0u; round < 2u; round++) {
        ZrCore_Value_ResetAsNull(value);
        TEST_ASSERT_FALSE(round == 0u &&
                          ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, receiver, value));
        TEST_ASSERT_TRUE(ZrCore_Execution_GetCachedMember(state, &fixture.function, 0u, 0u, receiver, value));
        TEST_ASSERT_EQUAL_INT64(73, value->value.nativeObject.nativeInt64);
        TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeMissCount);
        TEST_ASSERT_EQUAL_INT(round > 0u, fixture.cacheEntry.runtimeHitCount > 0u);
    }

    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    memset(fixture.cacheEntry.picSlots, 0, sizeof(fixture.cacheEntry.picSlots));
    fixture.cacheEntry.picSlotCount = 0u;
    for (TZrInt64 stored = 90; stored < 93; stored++) {
        ZrCore_Value_InitAsInt(state, value, stored);
        TEST_ASSERT_TRUE(ZrCore_Execution_SetCachedMember(state, &fixture.function, 0u, 0u, receiver, value));
        ZrCore_Value_ResetAsNull(value);
        TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, receiver, fixture.memberName, value));
        TEST_ASSERT_EQUAL_INT64(stored, value->value.nativeObject.nativeInt64);
    }

    /* The result may replace its own receiver. */
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    memset(fixture.cacheEntry.picSlots, 0, sizeof(fixture.cacheEntry.picSlots));
    fixture.cacheEntry.picSlotCount = 0u;
    for (TZrUInt32 round = 0u; round < 2u; round++) {
        *receiver = fixture.receiverValue;
        TEST_ASSERT_TRUE(ZrCore_Execution_GetCachedMember(state, &fixture.function, 0u, 0u, receiver, receiver));
        TEST_ASSERT_EQUAL_INT64(92, receiver->value.nativeObject.nativeInt64);
    }
    ZrTests_Runtime_State_Destroy(state);
}

/* The short path for a repeated receiver reads and writes the same field, and refuses everything else. */
static void test_execution_repeated_field_paths_only_serve_the_cached_object(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue *receiver;
    SZrTypeValue *value;
    SZrTypeValue stored;
    SZrTypeValue key;
    SZrFunctionCallSitePicSlot *slot;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    slot = &fixture.cacheEntry.picSlots[0];
    fixture.cacheEntry.picSlotCount = 1u;
    slot->cachedReceiverObject = fixture.instance;
    init_string_key(state, fixture.memberName, &key);
    slot->cachedReceiverPair = ZrCore_HashSet_Find(state, &fixture.instance->nodeMap, &key);
    TEST_ASSERT_NOT_NULL(slot->cachedReceiverPair);
    receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    *receiver = fixture.receiverValue;
    ZrCore_Value_ResetAsNull(value);

    TEST_ASSERT_TRUE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_EQUAL_INT64(73, value->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_FALSE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 1u, receiver, value));

    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    ZrCore_Value_InitAsInt(state, value, 90);
    slot->cachedIsStatic = 0u;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    slot->cachedIsStatic = ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
    fixture.memberEntry.reserved0 = ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    fixture.memberEntry.reserved0 = 0u;
    TEST_ASSERT_TRUE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, receiver, fixture.memberName, &stored));
    TEST_ASSERT_EQUAL_INT64(90, stored.value.nativeObject.nativeInt64);

    /* Another receiver, a bound site and a full cache belong to the general path. */
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
    ZrCore_Value_InitAsInt(state, value, 5);
    TEST_ASSERT_FALSE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, value, value));
    fixture.cacheEntry.binding.contract.bindingKind = ZR_CALL_BINDING_VIRTUAL;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, receiver, value));
    fixture.cacheEntry.binding.contract.bindingKind = ZR_CALL_BINDING_NONE;
    fixture.cacheEntry.picSlotCount = 2u;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_EQUAL_INT64(5, value->value.nativeObject.nativeInt64);
    ZrTests_Runtime_State_Destroy(state);
}

/* The declaration writes a constant static field, and nothing else does. */
static void test_static_constant_takes_its_value_from_the_declaration(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrMemberDescriptor *descriptor;
    SZrTypeValue receiver;
    SZrTypeValue value;
    SZrTypeValue stored;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    descriptor = &fixture.prototype->memberDescriptors[0];
    ZrCore_Value_InitAsRawObject(state, &receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.prototype));
    receiver.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Value_InitAsInt(state, &value, 5);
    descriptor->isWritable = ZR_FALSE;

    /* A field of the objects is not a field of the type. */
    TEST_ASSERT_FALSE(ZrCore_Object_InitializeMember(state, &receiver, fixture.memberName, &value));
    descriptor->isStatic = ZR_TRUE;
    descriptor->kind = ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER;
    TEST_ASSERT_FALSE(ZrCore_Object_SetMember(state, &receiver, fixture.memberName, &value));
    TEST_ASSERT_FALSE(ZrCore_Object_InitializeMember(state, &fixture.receiverValue, fixture.memberName, &value));
    for (TZrInt64 number = 5; number < 7; number++) {
        ZrCore_Value_InitAsInt(state, &value, number);
        TEST_ASSERT_TRUE(ZrCore_Object_InitializeMember(state, &receiver, fixture.memberName, &value));
        TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, &receiver, fixture.memberName, &stored));
        TEST_ASSERT_EQUAL_INT64(number, stored.value.nativeObject.nativeInt64);
    }
    TEST_ASSERT_FALSE(ZrCore_Object_SetMember(state, &receiver, fixture.memberName, &value));
    descriptor->isWritable = ZR_TRUE;
    TEST_ASSERT_FALSE(ZrCore_Object_InitializeMember(state, &receiver, fixture.memberName, &value));
    ZrTests_Runtime_State_Destroy(state);
}

/* A site that reads or writes a static field through its own class needs nothing else. */
static void test_execution_cached_field_paths_serve_static_fields(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunctionCallSitePicSlot *slot;
    SZrMemberDescriptor *descriptor;
    SZrTypeValue *receiver;
    SZrTypeValue *value;
    SZrTypeValue key;
    SZrTypeValue stored;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    slot = &fixture.cacheEntry.picSlots[0];
    descriptor = &fixture.prototype->memberDescriptors[0];
    descriptor->isStatic = ZR_TRUE;
    init_string_key(state, fixture.memberName, &key);
    ZrCore_Value_InitAsInt(state, &stored, 5);
    ZrCore_Object_SetValue(state, &fixture.prototype->super, &key, &stored);
    slot->cachedReceiverVersion = slot->cachedOwnerVersion = fixture.prototype->super.memberVersion;
    receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    ZrCore_Value_InitAsRawObject(state, receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.prototype));
    receiver->type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Value_ResetAsNull(value);

    TEST_ASSERT_TRUE(ZrCore_Execution_TryReadCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_EQUAL_INT64(5, value->value.nativeObject.nativeInt64);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    ZrCore_Value_InitAsInt(state, value, 6);
    TEST_ASSERT_TRUE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, receiver, fixture.memberName, &stored));
    TEST_ASSERT_EQUAL_INT64(6, stored.value.nativeObject.nativeInt64);

    /* Constants, functions, several classes and an object of the class take the complete path. */
    descriptor->isWritable = ZR_FALSE;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    descriptor->isWritable = ZR_TRUE;
    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_Function_New(state)));
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    ZrCore_Value_InitAsInt(state, value, 7);
    fixture.cacheEntry.picSlotCount = 2u;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    fixture.cacheEntry.picSlotCount = 1u;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, &fixture.receiverValue, value));
    descriptor->isStatic = ZR_FALSE;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    descriptor->isStatic = ZR_TRUE;
    ZrCore_ObjectPrototype_MarkMutation(fixture.prototype);
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &fixture.function, 0u, receiver, value));
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, receiver, fixture.memberName, &stored));
    TEST_ASSERT_EQUAL_INT64(6, stored.value.nativeObject.nativeInt64);
    ZrTests_Runtime_State_Destroy(state);
}

/* One site can see many objects of the classes in its cache. It must read and write the object at hand
 * and leave the cache alone. */
static void test_execution_cached_field_paths_serve_other_objects_of_a_known_class(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture first;
    SZrMemberAccessFixture other;
    SZrFunctionCallSitePicSlot before;
    SZrObject *second;
    SZrTypeValue key;
    SZrTypeValue stored;
    SZrTypeValue *receiver;
    SZrTypeValue *value;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &first, 73);
    init_member_access_fixture(state, &other, 40);
    receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    second = ZrCore_Object_New(state, first.prototype);
    TEST_ASSERT_NOT_NULL(second);
    ZrCore_Object_Init(state, second);

    /* The cache holds the first object of each class. */
    first.cacheEntry.picSlots[0].cachedReceiverObject = first.instance;
    first.cacheEntry.picSlots[1] = other.cacheEntry.picSlots[0];
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        first.cacheEntry.picSlots[index].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
        first.cacheEntry.picSlots[index].cachedMemberName = first.memberName;
        first.cacheEntry.picSlots[index].cachedIsStatic =
                ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
    }
    before = first.cacheEntry.picSlots[0];

    /* An object without the field yet is left to the general path. */
    ZrCore_Value_InitAsRawObject(state, receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(second));
    receiver->type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Value_InitAsInt(state, value, 5);
    TEST_ASSERT_FALSE(ZrCore_Execution_TryReadCachedField(state, &first.function, 0u, receiver, value));
    init_string_key(state, first.memberName, &key);
    ZrCore_Value_InitAsInt(state, &stored, 21);
    ZrCore_Object_SetValue(state, second, &key, &stored);

    for (TZrInt64 slotCount = 1; slotCount <= 2; slotCount++) {
        first.cacheEntry.picSlotCount = (TZrUInt32)slotCount;
        first.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
        TEST_ASSERT_TRUE(ZrCore_Execution_TryReadCachedField(state, &first.function, 0u, receiver, value));
        TEST_ASSERT_EQUAL_INT64(20 + slotCount, value->value.nativeObject.nativeInt64);
        ZrCore_Value_InitAsInt(state, value, 5);
        TEST_ASSERT_EQUAL_INT(slotCount == 2, ZrCore_Execution_TryReadCachedField(
                                                     state, &first.function, 0u, &other.receiverValue, value));
        TEST_ASSERT_EQUAL_INT64(slotCount == 2 ? 40 : 5, value->value.nativeObject.nativeInt64);

        first.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
        ZrCore_Value_InitAsInt(state, value, 21 + slotCount);
        TEST_ASSERT_TRUE(ZrCore_Execution_TryWriteCachedField(state, &first.function, 0u, receiver, value));
        TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, receiver, first.memberName, &stored));
        TEST_ASSERT_EQUAL_INT64(21 + slotCount, stored.value.nativeObject.nativeInt64);
    }
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, &first.receiverValue, first.memberName, &stored));
    TEST_ASSERT_EQUAL_INT64(73, stored.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_MEMORY(&before, &first.cacheEntry.picSlots[0], sizeof(before));

    /* A site that writes a constant field, and a class that changed, belong to the general path. */
    first.memberEntry.reserved0 = ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &first.function, 0u, receiver, value));
    first.memberEntry.reserved0 = 0u;
    first.prototype->super.memberVersion++;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &first.function, 0u, receiver, value));
    first.prototype->super.memberVersion--;
    first.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_NONE;
    TEST_ASSERT_FALSE(ZrCore_Execution_TryWriteCachedField(state, &first.function, 0u, receiver, value));
    ZrTests_Runtime_State_Destroy(state);
}

static void test_execution_cached_member_entries_leave_other_sites_to_the_caller(void) {
    for (TZrUInt32 reason = 0u; reason < 6u; reason++) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        SZrMemberAccessFixture fixture;
        TZrInstruction instruction = {0};
        SZrTypeValue *receiver;
        SZrTypeValue *value;
        SZrTypeValue stored;
        TZrUInt32 instructionIndex = 0u;
        TZrUInt32 cacheIndex = 0u;

        TEST_ASSERT_NOT_NULL(state);
        init_member_access_fixture(state, &fixture, 73);
        fixture.function.instructionsList = &instruction;
        fixture.function.instructionsLength = 1u;
        fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
        receiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
        value = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
        *receiver = fixture.receiverValue;
        ZrCore_Value_InitAsInt(state, value, 5);
        switch (reason) {
            case 0u: fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_NONE; break;
            case 1u: fixture.cacheEntry.binding.contract.bindingKind = ZR_CALL_BINDING_VIRTUAL; break;
            case 2u: fixture.memberEntry.reserved0 = ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE; break;
            case 3u: ZrCore_Value_InitAsInt(state, receiver, 9); break;
            case 4u: cacheIndex = 1u; break;
            default: instructionIndex = 1u; break;
        }
        TEST_ASSERT_FALSE(ZrCore_Execution_SetCachedMember(
                state, &fixture.function, instructionIndex, cacheIndex, receiver, value));
        if (reason != 2u) {
            /* The constant-field rule is only about writes. */
            if (reason != 0u) fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET;
            TEST_ASSERT_FALSE(ZrCore_Execution_GetCachedMember(
                    state, &fixture.function, instructionIndex, cacheIndex, receiver, value));
        }
        TEST_ASSERT_EQUAL_INT64(5, value->value.nativeObject.nativeInt64);
        TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
        TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
        TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, &fixture.receiverValue, fixture.memberName, &stored));
        TEST_ASSERT_EQUAL_INT64(73, stored.value.nativeObject.nativeInt64);
        ZrTests_Runtime_State_Destroy(state);
    }
}

static void test_execution_member_set_cached_descriptor_stack_operands_reuse_vm_stack_roots_without_ignore_registry_growth(
        void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrTypeValue *stackReceiver;
    SZrObject *assignedObject;
    SZrTypeValue *stackValue;
    SZrHashKeyValuePair *pair;
    SZrGarbageCollector *collector;
    TZrSize ignoredObjectCountBefore;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(state->global->garbageCollector);

    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_NONE;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;

    stackReceiver = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 1);
    TEST_ASSERT_NOT_NULL(stackReceiver);
    *stackReceiver = fixture.receiverValue;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    stackValue = ZrCore_Stack_GetValue(state->stackBase.valuePointer + 2);
    TEST_ASSERT_NOT_NULL(stackValue);
    ZrCore_Value_InitAsRawObject(state, stackValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject));
    stackValue->type = ZR_VALUE_TYPE_OBJECT;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    fill_ignore_registry_to_capacity(state);
    collector = state->global->garbageCollector;
    ignoredObjectCountBefore = collector->ignoredObjectCount;
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)collector->ignoredObjectCapacity, (TZrUInt32)ignoredObjectCountBefore);
    allocatorContext.failAllocateSize = ignore_registry_growth_allocation_size(collector);
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, stackReceiver, stackValue));

    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_NOT_NULL(pair);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName, ZR_CAST_STRING(state, pair->key.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)ignoredObjectCountBefore, (TZrUInt32)collector->ignoredObjectCount);

    ZrCore_GlobalState_Free(state->global);
}

static void test_execution_member_set_cached_descriptor_missing_pair_slow_lane_inserts_storage(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrObject *freshInstance;
    SZrTypeValue assignedValue;
    SZrTypeValue memberKey;
    const SZrTypeValue *storedValue;

    TEST_ASSERT_NOT_NULL(state);

    init_member_access_fixture(state, &fixture, 73);
    freshInstance = ZrCore_Object_New(state, fixture.prototype);
    TEST_ASSERT_NOT_NULL(freshInstance);
    ZrCore_Object_Init(state, freshInstance);
    fixture.instance = freshInstance;
    ZrCore_Value_InitAsRawObject(state, &fixture.receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(freshInstance));
    fixture.receiverValue.type = ZR_VALUE_TYPE_OBJECT;
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    init_string_key(state, fixture.memberName, &memberKey);
    TEST_ASSERT_NULL(ZrCore_Object_GetValue(state, fixture.instance, &memberKey));

    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &assignedValue));

    storedValue = ZrCore_Object_GetValue(state, fixture.instance, &memberKey);
    TEST_ASSERT_NOT_NULL(storedValue);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, storedValue->type);
    TEST_ASSERT_EQUAL_INT64(105, storedValue->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_execution_member_set_by_name_existing_pair_slow_lane_reuses_existing_storage_without_ignore_registry_growth(
        void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrObject *assignedObject;
    SZrTypeValue stableReceiver;
    SZrTypeValue stableAssignedValue;
    SZrHashKeyValuePair *pair;
    TZrUInt32 initialMemberVersion;
    SZrGarbageCollector *collector;
    TZrSize ignoredObjectCountBefore;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(state->global->garbageCollector);

    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    stableReceiver = fixture.receiverValue;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    ZrCore_Value_InitAsRawObject(state, &stableAssignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject));
    stableAssignedValue.type = ZR_VALUE_TYPE_OBJECT;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));

    fill_ignore_registry_to_capacity(state);
    collector = state->global->garbageCollector;
    ignoredObjectCountBefore = collector->ignoredObjectCount;
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)collector->ignoredObjectCapacity, (TZrUInt32)ignoredObjectCountBefore);
    allocatorContext.failAllocateSize = ignore_registry_growth_allocation_size(collector);
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;

    TEST_ASSERT_TRUE(execution_member_set_by_name(
            state, ZR_NULL, &stableReceiver, fixture.memberName, &stableAssignedValue));

    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)ignoredObjectCountBefore, (TZrUInt32)collector->ignoredObjectCount);

    ZrCore_GlobalState_Free(state->global);
}

static void test_execution_member_set_cached_descriptor_existing_pair_slow_lane_reuses_existing_storage_without_ignore_registry_growth(
        void) {
    SZrSelectiveAllocatorContext allocatorContext = {0};
    SZrState *state = create_runtime_state_with_selective_allocator(&allocatorContext);
    SZrMemberAccessFixture fixture;
    SZrTypeValue stableReceiver;
    SZrObject *assignedObject;
    SZrTypeValue stableAssignedValue;
    SZrHashKeyValuePair *pair;
    SZrGarbageCollector *collector;
    TZrSize ignoredObjectCountBefore;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(state->global->garbageCollector);

    init_member_access_fixture(state, &fixture, 73);
    fixture.cacheEntry.kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedReceiverPair = ZR_NULL;
    fixture.cacheEntry.picSlots[0].cachedAccessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_NONE;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    stableReceiver = fixture.receiverValue;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance)));

    assignedObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(assignedObject);
    ZrCore_Object_Init(state, assignedObject);
    ZrCore_Value_InitAsRawObject(state, &stableAssignedValue, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject));
    stableAssignedValue.type = ZR_VALUE_TYPE_OBJECT;
    if (ZrCore_GarbageCollector_IsObjectIgnored(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject))) {
        TEST_ASSERT_TRUE(ZrCore_GarbageCollector_UnignoreObject(state->global,
                                                                ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));
    }
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_IsObjectIgnored(state->global,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject)));

    fill_ignore_registry_to_capacity(state);
    collector = state->global->garbageCollector;
    ignoredObjectCountBefore = collector->ignoredObjectCount;
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)collector->ignoredObjectCapacity, (TZrUInt32)ignoredObjectCountBefore);
    allocatorContext.failAllocateSize = ignore_registry_growth_allocation_size(collector);
    allocatorContext.failAllocateActive = ZR_TRUE;
    initialMemberVersion = fixture.instance->memberVersion;

    TEST_ASSERT_TRUE(execution_member_set_cached(
            state, ZR_NULL, &fixture.function, 0, &stableReceiver, &stableAssignedValue));

    TEST_ASSERT_EQUAL_UINT32(0u, allocatorContext.failAllocateCount);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pair->value.type);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(assignedObject), pair->value.value.object);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, fixture.instance->memberVersion);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)ignoredObjectCountBefore, (TZrUInt32)collector->ignoredObjectCount);

    ZrCore_GlobalState_Free(state->global);
}

/* 已释放的短字符串不能借作直接存储键；后续慢路径须重新建立有效引用。 */
static void test_object_direct_storage_key_fast_path_rejects_released_short_string_key(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *memberName;
    SZrTypeValue key;
    const SZrTypeValue *storageKey;

    TEST_ASSERT_NOT_NULL(state);

    memberName = ZrCore_String_CreateFromNative(state, "value");
    TEST_ASSERT_NOT_NULL(memberName);
    TEST_ASSERT_TRUE(ZrCore_String_IsShort(memberName));

    ZrCore_RawObject_MarkAsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)));

    init_string_key(state, memberName, &key);
    storageKey = object_try_get_direct_storage_key_unchecked(&key);

    TEST_ASSERT_NULL(storageKey);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_set_value_references_released_short_string_key_through_slow_canonicalization(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrString *memberName;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrHashKeyValuePair *pair;

    TEST_ASSERT_NOT_NULL(state);

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);

    memberName = ZrCore_String_CreateFromNative(state, "value");
    TEST_ASSERT_NOT_NULL(memberName);
    TEST_ASSERT_TRUE(ZrCore_String_IsShort(memberName));

    ZrCore_RawObject_MarkAsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)));

    init_string_key(state, memberName, &key);
    ZrCore_Value_InitAsInt(state, &value, 73);
    ZrCore_Object_SetValue(state, object, &key, &value);

    pair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    TEST_ASSERT_EQUAL_PTR(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName), pair->key.value.object);
    TEST_ASSERT_FALSE(ZrCore_RawObject_IsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)));
    TEST_ASSERT_TRUE(ZrCore_RawObject_IsReferenced(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)));

    ZrTests_Runtime_State_Destroy(state);
}

/* 两个不同地址但内容相等的长字符串应落在同一 pair，避免按指针身份增配存储。 */
static void test_object_set_value_equal_long_string_key_reuses_cached_pair_without_extra_managed_memory(void) {
    static char longFieldName[] =
            "cached_member_lookup_long_field_name_that_must_stay_beyond_short_string_limit_"
            "and_keep_going_past_the_runtime_short_string_threshold_for_a_second_segment";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrString *memberNameA;
    SZrString *memberNameB;
    SZrTypeValue keyA;
    SZrTypeValue keyB;
    SZrTypeValue initialValue;
    SZrTypeValue assignedValue;
    SZrHashKeyValuePair *pair;
    SZrString *storedKeyString;
    SZrGarbageCollectorStatsSnapshot beforeSnapshot;
    SZrGarbageCollectorStatsSnapshot afterSnapshot;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);

    memberNameA = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    memberNameB = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    TEST_ASSERT_NOT_NULL(memberNameA);
    TEST_ASSERT_NOT_NULL(memberNameB);
    TEST_ASSERT_TRUE(memberNameA != memberNameB);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(memberNameA, memberNameB));

    init_string_key(state, memberNameA, &keyA);
    init_string_key(state, memberNameB, &keyB);

    ZrCore_Value_InitAsInt(state, &initialValue, 73);
    ZrCore_Object_SetValue(state, object, &keyA, &initialValue);

    pair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    storedKeyString = ZR_CAST_STRING(state, pair->key.value.object);
    TEST_ASSERT_NOT_NULL(storedKeyString);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(storedKeyString, memberNameA));
    TEST_ASSERT_TRUE(storedKeyString != memberNameB);

    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    initialMemberVersion = object->memberVersion;
    memset(&beforeSnapshot, 0, sizeof(beforeSnapshot));
    memset(&afterSnapshot, 0, sizeof(afterSnapshot));
    ZrCore_GarbageCollector_GetStatsSnapshot(state->global, &beforeSnapshot);

    ZrCore_Object_SetValue(state, object, &keyB, &assignedValue);

    ZrCore_GarbageCollector_GetStatsSnapshot(state->global, &afterSnapshot);
    TEST_ASSERT_EQUAL_UINT64(beforeSnapshot.managedMemoryBytes, afterSnapshot.managedMemoryBytes);
    TEST_ASSERT_EQUAL_PTR(pair, object->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(storedKeyString, ZR_CAST_STRING(state, pair->key.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, object->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

/* 等长只是快速筛选条件，不得让内容不同的长字符串误用已有成员 pair。 */
static void test_object_set_value_distinct_long_string_same_length_does_not_reuse_cached_pair(void) {
    static char longFieldNameA[] =
            "cached_member_lookup_long_field_name_that_must_stay_beyond_short_string_limit_"
            "and_keep_going_past_the_runtime_short_string_threshold_for_a_second_segment";
    static char longFieldNameB[] =
            "cached_member_lookup_long_field_name_that_must_stay_beyond_short_string_limit_"
            "and_keep_going_past_the_runtime_short_string_threshold_for_a_second_segmenu";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrString *memberNameA;
    SZrString *memberNameB;
    SZrTypeValue keyA;
    SZrTypeValue keyB;
    SZrTypeValue initialValue;
    SZrTypeValue assignedValue;
    SZrHashKeyValuePair *pair;
    SZrHashKeyValuePair *newPair;
    SZrString *storedKeyString;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_EQUAL_INT(strlen(longFieldNameA), strlen(longFieldNameB));

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);

    memberNameA = ZrCore_String_Create(state, longFieldNameA, strlen(longFieldNameA));
    memberNameB = ZrCore_String_Create(state, longFieldNameB, strlen(longFieldNameB));
    TEST_ASSERT_NOT_NULL(memberNameA);
    TEST_ASSERT_NOT_NULL(memberNameB);
    TEST_ASSERT_TRUE(memberNameA != memberNameB);
    TEST_ASSERT_FALSE(ZrCore_String_Equal(memberNameA, memberNameB));

    init_string_key(state, memberNameA, &keyA);
    init_string_key(state, memberNameB, &keyB);

    ZrCore_Value_InitAsInt(state, &initialValue, 73);
    ZrCore_Object_SetValue(state, object, &keyA, &initialValue);

    pair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    storedKeyString = ZR_CAST_STRING(state, pair->key.value.object);
    TEST_ASSERT_NOT_NULL(storedKeyString);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(storedKeyString, memberNameA));
    TEST_ASSERT_FALSE(ZrCore_String_Equal(storedKeyString, memberNameB));

    ZrCore_Value_InitAsInt(state, &assignedValue, 105);
    initialMemberVersion = object->memberVersion;

    ZrCore_Object_SetValue(state, object, &keyB, &assignedValue);

    newPair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(newPair);
    TEST_ASSERT_TRUE(newPair != pair);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(73, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(ZR_CAST_STRING(state, newPair->key.value.object), memberNameB));
    TEST_ASSERT_FALSE(ZrCore_String_Equal(ZR_CAST_STRING(state, newPair->key.value.object), memberNameA));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, newPair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, newPair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion + 1u, object->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_set_existing_string_pair_plain_value_assume_non_hidden_updates_value_with_hidden_items_cached_state(
        void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrObject *hiddenItemsObject;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_TRUE(object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
            state, fixture.instance, pair, &assignedValue));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(pair, fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, fixture.instance->cachedHiddenItemsObject);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_set_existing_pair_value_after_fast_miss_updates_value_with_hidden_items_cached_state(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrHashKeyValuePair *pair;
    SZrObject *hiddenItemsObject;
    SZrTypeValue assignedValue;
    TZrUInt32 initialMemberVersion;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, hiddenItemsObject);
    fixture.instance->cachedHiddenItemsObject = hiddenItemsObject;
    initialMemberVersion = fixture.instance->memberVersion;
    ZrCore_Value_InitAsInt(state, &assignedValue, 105);

    TEST_ASSERT_FALSE(
            object_try_set_existing_pair_plain_value_fast_unchecked(state, fixture.instance, pair, &assignedValue));

    ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(state, fixture.instance, pair, &assignedValue);

    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, pair->value.type);
    TEST_ASSERT_EQUAL_INT64(105, pair->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(pair, fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, fixture.instance->cachedHiddenItemsObject);
    TEST_ASSERT_EQUAL_UINT32(initialMemberVersion, fixture.instance->memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

/* 同长度的普通键不能被错当作隐藏 items 键，已有数组缓存须继续指向原对象。 */
static void test_object_set_value_non_hidden_same_length_string_does_not_refresh_hidden_items_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrObject *hiddenItemsObject;
    SZrString *hiddenFieldName;
    SZrString *nonHiddenFieldName;
    SZrTypeValue hiddenKey;
    SZrTypeValue nonHiddenKey;
    SZrTypeValue hiddenValue;
    SZrTypeValue assignedValue;

    TEST_ASSERT_NOT_NULL(state);

    object = ZrCore_Object_New(state, ZR_NULL);
    hiddenItemsObject = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(object);
    TEST_ASSERT_NOT_NULL(hiddenItemsObject);
    ZrCore_Object_Init(state, object);
    ZrCore_Object_Init(state, hiddenItemsObject);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object)));
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(hiddenItemsObject)));

    hiddenFieldName = ZrCore_Object_CachedKnownFieldString(state, ZR_OBJECT_HIDDEN_ITEMS_FIELD);
    nonHiddenFieldName = ZrCore_String_CreateFromNative(state, "__zr_itemt");
    TEST_ASSERT_NOT_NULL(hiddenFieldName);
    TEST_ASSERT_NOT_NULL(nonHiddenFieldName);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(nonHiddenFieldName)));
    TEST_ASSERT_TRUE(hiddenFieldName->super.hash != nonHiddenFieldName->super.hash);

    ZrCore_Value_InitAsRawObject(state, &hiddenKey, ZR_CAST_RAW_OBJECT_AS_SUPER(hiddenFieldName));
    hiddenKey.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &nonHiddenKey, ZR_CAST_RAW_OBJECT_AS_SUPER(nonHiddenFieldName));
    nonHiddenKey.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &hiddenValue, ZR_CAST_RAW_OBJECT_AS_SUPER(hiddenItemsObject));
    ZrCore_Value_InitAsInt(state, &assignedValue, 77);

    ZrCore_Object_SetValue(state, object, &hiddenKey, &hiddenValue);
    TEST_ASSERT_NOT_NULL(object->cachedHiddenItemsPair);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, object->cachedHiddenItemsObject);

    ZrCore_Object_SetValue(state, object, &nonHiddenKey, &assignedValue);
    TEST_ASSERT_NOT_NULL(object->cachedHiddenItemsPair);
    TEST_ASSERT_EQUAL_PTR(hiddenItemsObject, object->cachedHiddenItemsObject);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_own_string_pair_by_name_cached_preserves_existing_cache_on_miss(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrString *otherMemberName;
    SZrHashKeyValuePair *pair;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);

    pair = fixture.instance->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    otherMemberName = ZrCore_String_CreateFromNative(state, "other");
    TEST_ASSERT_NOT_NULL(otherMemberName);

    TEST_ASSERT_NULL(object_get_own_string_pair_by_name_cached_unchecked(state, fixture.instance, otherMemberName));
    TEST_ASSERT_EQUAL_PTR(pair, fixture.instance->cachedStringLookupPair);

    ZrTests_Runtime_State_Destroy(state);
}

static void assert_array_length_read(SZrState *state, SZrTypeValue *array, SZrString *name, TZrInt64 expected) {
    SZrTypeValue result;
    SZrTypeValue complete;

    ZrCore_Value_ResetAsNull(&result);
    ZrCore_Value_ResetAsNull(&complete);
    TEST_ASSERT_TRUE(object_try_read_array_length(state, array, name, &result));
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, array, name, &complete));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT(complete.type, result.type);
    TEST_ASSERT_EQUAL_INT64(expected, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT64(expected, complete.value.nativeObject.nativeInt64);
}

/* Packed frames read the length of an array this way. It must agree with the complete
 * lookup and decline whenever that lookup finds something else first. */
static void test_object_try_read_array_length_matches_complete_lookup(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrObject *array;
    SZrObjectPrototype *prototype;
    SZrFunction *lengthFunction;
    SZrString *length;
    SZrTypeValue arrayValue;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    array = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(array);
    ZrCore_Object_Init(state, array);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(array)));
    prototype = state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_ARRAY];
    TEST_ASSERT_NOT_NULL(prototype);
    array->prototype = prototype;
    ZrCore_Value_InitAsRawObject(state, &arrayValue, ZR_CAST_RAW_OBJECT_AS_SUPER(array));
    length = ZrCore_String_CreateFromNative(state, "length");
    TEST_ASSERT_NOT_NULL(length);

    assert_array_length_read(state, &arrayValue, length, 0);
    for (TZrInt64 index = 0; index < 20; index++) {
        ZrCore_Value_InitAsInt(state, &key, index);
        ZrCore_Value_InitAsInt(state, &value, index * 3);
        ZrCore_Object_SetValue(state, array, &key, &value);
        assert_array_length_read(state, &arrayValue, length, index + 1);
    }

    /* The receiver's own slot can take the result. */
    result = arrayValue;
    TEST_ASSERT_TRUE(object_try_read_array_length(state, &result, length, &result));
    TEST_ASSERT_EQUAL_INT64(20, result.value.nativeObject.nativeInt64);

    /* Another name, a receiver that is not an array, and a prototype with its own length. */
    ZrCore_Value_InitAsInt(state, &result, 5);
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &arrayValue, fixture.memberName, &result));
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &fixture.receiverValue, length, &result));
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &result, length, &result));
    lengthFunction = prototype->indexContract.getLengthFunction;
    prototype->indexContract.getLengthFunction = (SZrFunction *)array;
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &arrayValue, length, &result));
    prototype->indexContract.getLengthFunction = lengthFunction;

    /* An owner in the destination needs the ownership rules. */
    result.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &arrayValue, length, &result));
    result.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;

    /* An own entry with the same name comes first. */
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(length));
    key.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsInt(state, &value, 1234);
    ZrCore_Object_SetValue(state, array, &key, &value);
    TEST_ASSERT_FALSE(object_try_read_array_length(state, &arrayValue, length, &result));
    TEST_ASSERT_EQUAL_INT64(5, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, &arrayValue, length, &result));
    TEST_ASSERT_EQUAL_INT64(1234, result.value.nativeObject.nativeInt64);

    ZrTests_Runtime_State_Destroy(state);
}

static SZrObject *create_rooted_object(SZrState *state, EZrObjectInternalType internalType) {
    SZrObject *object = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), internalType);

    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object)));
    return object;
}

/* Write the same value to one object directly and to its twin with the complete write. */
static void assert_entry_replaced_like_complete_write(SZrState *state, SZrObject *direct, SZrObject *complete,
                                                      const SZrTypeValue *key, const SZrTypeValue *value) {
    SZrTypeValue directValue;
    SZrTypeValue completeValue;
    SZrTypeValue first;
    SZrTypeValue second;
    TZrUInt32 directVersion = direct->memberVersion;
    TZrUInt32 completeVersion = complete->memberVersion;
    TZrSize count = direct->nodeMap.elementCount;

    ZrCore_Value_InitAsRawObject(state, &directValue, ZR_CAST_RAW_OBJECT_AS_SUPER(direct));
    ZrCore_Value_InitAsRawObject(state, &completeValue, ZR_CAST_RAW_OBJECT_AS_SUPER(complete));
    ZrCore_Value_ResetAsNull(&first);
    ZrCore_Value_ResetAsNull(&second);
    TEST_ASSERT_TRUE(ZrCore_Object_TryReplaceEntryByIndex(state, &directValue, key, value));
    TEST_ASSERT_TRUE(ZrCore_Object_SetByIndex(state, &completeValue, key, value));
    TEST_ASSERT_TRUE(ZrCore_Object_GetByIndex(state, &directValue, key, &first));
    TEST_ASSERT_TRUE(ZrCore_Object_GetByIndex(state, &completeValue, key, &second));
    TEST_ASSERT_EQUAL_INT(value->type, first.type);
    TEST_ASSERT_EQUAL_INT(second.type, first.type);
    TEST_ASSERT_EQUAL_UINT64(value->value.nativeObject.nativeUInt64, first.value.nativeObject.nativeUInt64);
    TEST_ASSERT_EQUAL_UINT64(second.value.nativeObject.nativeUInt64, first.value.nativeObject.nativeUInt64);
    TEST_ASSERT_EQUAL_UINT32(complete->memberVersion - completeVersion, direct->memberVersion - directVersion);
    TEST_ASSERT_EQUAL_UINT64(count, direct->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_INT(complete->superArrayStorageMode, direct->superArrayStorageMode);
    TEST_ASSERT_EQUAL_UINT64(complete->superArrayStorageGeneration, direct->superArrayStorageGeneration);
}

/* Packed frames write an indexed entry this way first. It must do what the complete
 * write does for an existing plain entry, and leave everything else to it. */
static void test_object_try_replace_entry_by_index_matches_complete_write(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *arrays[2];
    SZrObject *maps[2];
    SZrObject *child;
    SZrObjectPrototype *prototype;
    SZrFunction *indexFunction;
    SZrRawObject *parentRaw;
    SZrTypeValue arrayValue;
    SZrTypeValue mapValue;
    SZrTypeValue names[3];
    SZrTypeValue values[4];
    SZrTypeValue key;
    SZrTypeValue owner;
    SZrHashKeyValuePair *pair;
    static const char *const nameTexts[] = {"alpha", "beta", "gamma"};

    TEST_ASSERT_NOT_NULL(state);
    prototype = state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_ARRAY];
    TEST_ASSERT_NOT_NULL(prototype);
    child = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    ZrCore_Value_InitAsInt(state, &values[0], -7);
    ZrCore_Value_InitAsFloat(state, &values[1], 2.5);
    ZrCore_Value_InitAsRawObject(state, &values[2], ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    ZrCore_Value_ResetAsNull(&values[3]);

    for (TZrSize side = 0u; side < 2u; side++) {
        arrays[side] = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_ARRAY);
        arrays[side]->prototype = prototype;
        maps[side] = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
        for (TZrInt64 index = 0; index < 12; index++) {
            ZrCore_Value_InitAsInt(state, &key, index);
            ZrCore_Object_SetValue(state, arrays[side], &key, &key);
        }
        for (TZrSize index = 0u; index < 3u; index++) {
            SZrString *name = ZrCore_String_CreateFromNative(state, (TZrNativeString)nameTexts[index]);

            TEST_ASSERT_NOT_NULL(name);
            ZrCore_Value_InitAsRawObject(state, &names[index], ZR_CAST_RAW_OBJECT_AS_SUPER(name));
            names[index].type = ZR_VALUE_TYPE_STRING;
            ZrCore_Object_SetValue(state, maps[side], &names[index], &values[0]);
        }
    }
    ZrCore_Value_InitAsRawObject(state, &arrayValue, ZR_CAST_RAW_OBJECT_AS_SUPER(arrays[0]));
    ZrCore_Value_InitAsRawObject(state, &mapValue, ZR_CAST_RAW_OBJECT_AS_SUPER(maps[0]));

    for (TZrSize index = 0u; index < 4u; index++) {
        ZrCore_Value_InitAsInt(state, &key, (TZrInt64)index * 3);
        assert_entry_replaced_like_complete_write(state, arrays[0], arrays[1], &key, &values[index]);
        assert_entry_replaced_like_complete_write(state, maps[0], maps[1], &names[index % 3u], &values[index]);
        TEST_ASSERT_EQUAL_PTR(maps[0]->cachedStringLookupPair->key.value.object, names[index % 3u].value.object);
    }

    /* An old owner that gets a young value has to be remembered. */
    parentRaw = ZR_CAST_RAW_OBJECT_AS_SUPER(maps[0]);
    child = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(child);
    ZrCore_RawObject_MarkAsReferenced(parentRaw);
    ZrCore_RawObject_MarkAsInit(state, ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    ZrCore_RawObject_SetStorageKind(parentRaw, ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE);
    ZrCore_RawObject_SetRegionKind(parentRaw, ZR_GARBAGE_COLLECT_REGION_KIND_OLD);
    ZrCore_RawObject_SetStorageKind(ZR_CAST_RAW_OBJECT_AS_SUPER(child), ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE);
    ZrCore_RawObject_SetRegionKind(ZR_CAST_RAW_OBJECT_AS_SUPER(child), ZR_GARBAGE_COLLECT_REGION_KIND_EDEN);
    ZrCore_Value_InitAsRawObject(state, &values[2], ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_HasRememberedObject(state->global, parentRaw));
    TEST_ASSERT_TRUE(ZrCore_Object_TryReplaceEntryByIndex(state, &mapValue, &names[0], &values[1]));
    TEST_ASSERT_FALSE(ZrCore_GarbageCollector_HasRememberedObject(state->global, parentRaw));
    TEST_ASSERT_TRUE(ZrCore_Object_TryReplaceEntryByIndex(state, &mapValue, &names[0], &values[2]));
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_HasRememberedObject(state->global, parentRaw));

    /* A new entry, an index past the end, and a receiver without entries. */
    ZrCore_Value_InitAsInt(state, &key, 12);
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    ZrCore_Value_InitAsInt(state, &key, -1);
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_String_CreateFromNative(state, "delta")));
    key.type = ZR_VALUE_TYPE_STRING;
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &mapValue, &key, &values[0]));
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &values[0], &key, &values[0]));

    /* Raw integer storage, a custom setter, and a concurrent marker. */
    ZrCore_Value_InitAsInt(state, &key, 1);
    arrays[0]->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL;
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    arrays[0]->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
    indexFunction = prototype->indexContract.setByIndexFunction;
    prototype->indexContract.setByIndexFunction = (SZrFunction *)child;
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    prototype->indexContract.setByIndexFunction = indexFunction;
    state->global->garbageCollector->concurrentMajorActive = ZR_TRUE;
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    state->global->garbageCollector->concurrentMajorActive = ZR_FALSE;

    /* An owner in the entry or in the value needs the ownership rules. */
    ZrCore_Value_ResetAsNull(&owner);
    ZrCore_Value_InitAsRawObject(state, &values[2], ZR_CAST_RAW_OBJECT_AS_SUPER(maps[1]));
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &owner, &values[2]));
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &owner));
    pair = ZrCore_HashSet_Find(state, &arrays[0]->nodeMap, &key);
    TEST_ASSERT_NOT_NULL(pair);
    TEST_ASSERT_EQUAL_INT64(1, pair->value.value.nativeObject.nativeInt64);
    pair->value = owner;
    TEST_ASSERT_FALSE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    ZrCore_Value_InitAsInt(state, &pair->value, 1);
    TEST_ASSERT_TRUE(ZrCore_Object_TryReplaceEntryByIndex(state, &arrayValue, &key, &values[0]));
    ZrCore_Ownership_ReleaseValue(state, &owner);

    ZrTests_Runtime_State_Destroy(state);
}

static void init_interned_key(SZrState *state, SZrTypeValue *key, const char *text) {
    SZrString *name = ZrCore_String_CreateFromNative(state, (TZrNativeString)text);

    TEST_ASSERT_NOT_NULL(name);
    ZrCore_Value_InitAsRawObject(state, key, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    key->type = ZR_VALUE_TYPE_STRING;
}

/* A new plain member is added this way first. It must leave the same object as the
 * complete write, and leave everything else to it. */
static void test_object_try_add_plain_string_entry_matches_complete_write(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrProfileRuntime counting;
    SZrProfileRuntime *previousProfile;
    SZrGarbageCollector *collector;
    SZrObject *direct;
    SZrObject *complete;
    SZrObject *child;
    SZrObject *structure;
    SZrRawObject *parentRaw;
    SZrTypeValue values[4];
    SZrTypeValue key;
    SZrTypeValue owner;
    char name[16];

    TEST_ASSERT_NOT_NULL(state);
    collector = state->global->garbageCollector;
    previousProfile = state->global->profileRuntime;
    memset(&counting, 0, sizeof(counting));
    counting.recordHelpers = ZR_TRUE;
    child = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    structure = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    ZrCore_Value_InitAsInt(state, &values[0], -7);
    ZrCore_Value_InitAsFloat(state, &values[1], 2.5);
    init_interned_key(state, &values[2], "stored");
    ZrCore_Value_ResetAsNull(&values[3]);

    for (int internalType = 0; internalType < 3; internalType++) {
        const EZrObjectInternalType kinds[] = {
                ZR_OBJECT_INTERNAL_TYPE_OBJECT, ZR_OBJECT_INTERNAL_TYPE_ARRAY, ZR_OBJECT_INTERNAL_TYPE_STRUCT};
        EZrObjectInternalType kind = kinds[internalType];

        direct = create_rooted_object(state, kind);
        complete = create_rooted_object(state, kind);
        if (kind == ZR_OBJECT_INTERNAL_TYPE_ARRAY) {
            /* The first write to an array settles its storage mode. */
            init_interned_key(state, &key, "first");
            TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[0]));
            direct->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
            complete->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
        }
        /* Enough members to grow the table more than once. */
        for (int index = 0; index < 20; index++) {
            SZrHashKeyValuePair *first;
            SZrHashKeyValuePair *second;
            TZrInt64 debt;

            snprintf(name, sizeof(name), "member%d", index);
            init_interned_key(state, &key, name);
            debt = (TZrInt64)collector->gcDebtSize;
            TEST_ASSERT_TRUE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[index % 4]));
            debt = (TZrInt64)collector->gcDebtSize - debt;
            TEST_ASSERT_EQUAL_INT64((TZrInt64)sizeof(SZrHashKeyValuePair), debt);
            /* Counting helper calls selects the complete write. */
            state->global->profileRuntime = &counting;
            TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, complete, &key, &values[index % 4]));
            TEST_ASSERT_TRUE(ZrCore_Object_TrySetValue(state, complete, &key, &values[index % 4]));
            state->global->profileRuntime = previousProfile;

            first = ZrCore_HashSet_Find(state, &direct->nodeMap, &key);
            second = ZrCore_HashSet_Find(state, &complete->nodeMap, &key);
            TEST_ASSERT_NOT_NULL(first);
            TEST_ASSERT_NOT_NULL(second);
            TEST_ASSERT_EQUAL_INT(second->value.type, first->value.type);
            TEST_ASSERT_EQUAL_INT(second->value.isGarbageCollectable, first->value.isGarbageCollectable);
            TEST_ASSERT_EQUAL_UINT64(second->value.value.nativeObject.nativeUInt64,
                                     first->value.value.nativeObject.nativeUInt64);
            TEST_ASSERT_EQUAL_PTR(second->key.value.object, first->key.value.object);
            TEST_ASSERT_EQUAL_PTR(first, direct->cachedStringLookupPair);
            TEST_ASSERT_EQUAL_UINT64(complete->nodeMap.elementCount, direct->nodeMap.elementCount);
            TEST_ASSERT_EQUAL_UINT64(complete->nodeMap.capacity, direct->nodeMap.capacity);
            TEST_ASSERT_EQUAL_UINT32(complete->memberVersion, direct->memberVersion);
            TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[0]));
        }
        for (int index = 0; index < 20; index++) {
            const SZrTypeValue *stored;

            snprintf(name, sizeof(name), "member%d", index);
            init_interned_key(state, &key, name);
            stored = ZrCore_Object_GetValue(state, direct, &key);
            TEST_ASSERT_NOT_NULL(stored);
            TEST_ASSERT_EQUAL_INT(values[index % 4].type, stored->type);
        }
    }

    /* The hidden items name has its own cache, and a struct can need a clone. */
    direct = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    init_interned_key(state, &key, ZR_OBJECT_HIDDEN_ITEMS_FIELD);
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[0]));
    init_interned_key(state, &key, "other");
    ZrCore_Value_InitAsRawObject(state, &values[3], ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
    values[3].type = ZR_VALUE_TYPE_OBJECT;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[3]));

    /* An owner, a concurrent marker, and values the barrier has to see. */
    ZrCore_Value_ResetAsNull(&owner);
    ZrCore_Value_InitAsRawObject(state, &values[3], ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &owner, &values[3]));
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &owner));
    ZrCore_Ownership_ReleaseValue(state, &owner);
    collector->concurrentMajorActive = ZR_TRUE;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[0]));
    collector->concurrentMajorActive = ZR_FALSE;
    child = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    ZrCore_Value_InitAsRawObject(state, &values[3], ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[3]));

    child = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(child);
    parentRaw = ZR_CAST_RAW_OBJECT_AS_SUPER(direct);
    ZrCore_RawObject_MarkAsReferenced(parentRaw);
    ZrCore_RawObject_MarkAsInit(state, ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    ZrCore_RawObject_SetStorageKind(parentRaw, ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE);
    ZrCore_RawObject_SetRegionKind(parentRaw, ZR_GARBAGE_COLLECT_REGION_KIND_OLD);
    ZrCore_RawObject_SetStorageKind(ZR_CAST_RAW_OBJECT_AS_SUPER(child), ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE);
    ZrCore_RawObject_SetRegionKind(ZR_CAST_RAW_OBJECT_AS_SUPER(child), ZR_GARBAGE_COLLECT_REGION_KIND_EDEN);
    ZrCore_Value_InitAsRawObject(state, &values[3], ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainStringEntry(state, direct, &key, &values[3]));
    TEST_ASSERT_EQUAL_UINT64(0u, direct->nodeMap.elementCount);
    TEST_ASSERT_TRUE(ZrCore_Object_TrySetValue(state, direct, &key, &values[3]));
    TEST_ASSERT_EQUAL_UINT64(1u, direct->nodeMap.elementCount);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_HasRememberedObject(state->global, parentRaw));

    ZrTests_Runtime_State_Destroy(state);
}

/* An object can reserve its first entries in one block. Later entries are allocated one by one. */
static void test_reserved_object_entries_come_from_one_block(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrGarbageCollector *collector;
    SZrObject *object = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    SZrHashSet *map = &object->nodeMap;
    SZrTypeValue value;
    SZrTypeValue key;
    char name[16];

    TEST_ASSERT_NOT_NULL(state);
    collector = state->global->garbageCollector;
    ZrCore_HashSet_Deconstruct(state, map);
    ZrCore_HashSet_Construct(map);
    ZrCore_Object_InitWithCapacity(state, object, 1u);
    TEST_ASSERT_EQUAL_UINT64(0u, map->pairPoolCapacity);
    ZrCore_HashSet_Deconstruct(state, map);
    ZrCore_HashSet_Construct(map);
    ZrCore_Object_InitWithCapacity(state, object, ZR_OBJECT_MAX_RESERVED_ENTRIES + 1u);
    TEST_ASSERT_EQUAL_UINT64(0u, map->pairPoolCapacity);
    ZrCore_HashSet_Deconstruct(state, map);
    ZrCore_HashSet_Construct(map);
    ZrCore_Object_InitWithCapacity(state, object, 3u);
    TEST_ASSERT_EQUAL_UINT64(3u, map->pairPoolCapacity);

    for (int index = 0; index < 5; index++) {
        const SZrHashKeyValuePair *pair;
        TZrInt64 debt;

        snprintf(name, sizeof(name), "entry%d", index);
        init_interned_key(state, &key, name);
        ZrCore_Value_InitAsInt(state, &value, index * 3);
        debt = (TZrInt64)collector->gcDebtSize;
        TEST_ASSERT_TRUE(ZrCore_Object_TryAddPlainStringEntry(state, object, &key, &value));
        TEST_ASSERT_EQUAL_INT64(index < 3 ? 0 : (TZrInt64)sizeof(SZrHashKeyValuePair),
                                (TZrInt64)collector->gcDebtSize - debt);
        pair = ZrCore_HashSet_Find(state, map, &key);
        TEST_ASSERT_NOT_NULL(pair);
        TEST_ASSERT_EQUAL_INT(index < 3, zr_hash_pair_pool_contains(map, pair));
        TEST_ASSERT_EQUAL_INT64(index * 3, pair->value.value.nativeObject.nativeInt64);
    }
    TEST_ASSERT_EQUAL_UINT64(5u, map->elementCount);
    TEST_ASSERT_EQUAL_UINT64(3u, map->pairPoolUsed);
    ZrTests_Runtime_State_Destroy(state);
}

/* A plain object gets new members directly, unless the shared base prototype declares something. */
/* The value of a static field is not cached, a function in one is. */
static void test_static_field_writes_only_invalidate_caches_for_functions(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue receiver;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrTypeValue result;
    TZrUInt32 version;
    TZrUInt64 generation;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.prototype->memberDescriptors[0].isStatic = ZR_TRUE;
    init_string_key(state, fixture.memberName, &key);
    ZrCore_Value_InitAsInt(state, &value, 1);
    ZrCore_Object_SetValue(state, &fixture.prototype->super, &key, &value);
    ZrCore_Value_InitAsRawObject(state, &receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.prototype));
    receiver.type = ZR_VALUE_TYPE_OBJECT;

    version = fixture.prototype->super.memberVersion;
    generation = fixture.prototype->shapeGeneration;
    for (TZrInt64 number = 2; number < 5; number++) {
        ZrCore_Value_InitAsInt(state, &value, number);
        TEST_ASSERT_TRUE(ZrCore_Object_SetMember(state, &receiver, fixture.memberName, &value));
        TEST_ASSERT_TRUE(ZrCore_Object_SetMemberCachedDescriptorUnchecked(state, &receiver, fixture.prototype, 0, &value));
        ZrCore_Value_ResetAsNull(&result);
        TEST_ASSERT_TRUE(ZrCore_Object_GetMember(state, &receiver, fixture.memberName, &result));
        TEST_ASSERT_EQUAL_INT64(number, result.value.nativeObject.nativeInt64);
    }
    TEST_ASSERT_EQUAL_UINT32(version, fixture.prototype->super.memberVersion);
    TEST_ASSERT_EQUAL_UINT64(generation, fixture.prototype->shapeGeneration);

    /* Storing a function, and replacing one, both count. */
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_Function_New(state)));
    TEST_ASSERT_TRUE(ZrCore_Object_SetMember(state, &receiver, fixture.memberName, &value));
    TEST_ASSERT_NOT_EQUAL(version, fixture.prototype->super.memberVersion);
    version = fixture.prototype->super.memberVersion;
    ZrCore_Value_InitAsInt(state, &value, 9);
    TEST_ASSERT_TRUE(ZrCore_Object_SetMember(state, &receiver, fixture.memberName, &value));
    TEST_ASSERT_NOT_EQUAL(version, fixture.prototype->super.memberVersion);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_plain_object_member_write_respects_base_prototype(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObjectPrototype *base;
    SZrObject *object;
    SZrMemberDescriptor descriptor;
    SZrTypeValue receiver;
    SZrTypeValue value;
    SZrTypeValue key;
    TZrBool handled = ZR_FALSE;

    TEST_ASSERT_NOT_NULL(state);
    base = state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_OBJECT];
    TEST_ASSERT_NOT_NULL(base);
    object = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    TEST_ASSERT_NULL(object->prototype);
    ZrCore_Value_InitAsRawObject(state, &receiver, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
    ZrCore_Value_InitAsInt(state, &value, 11);

    init_interned_key(state, &key, "free");
    TEST_ASSERT_TRUE(ZrCore_Object_TrySetMemberWithKeyFastUnchecked(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &key, &value, &handled));
    TEST_ASSERT_TRUE(handled);
    TEST_ASSERT_EQUAL_UINT64(1u, object->nodeMap.elementCount);

    /* Native code asks directly. It must not replace a member, and an object of a class can have its own rules. */
    init_interned_key(state, &key, "literal");
    TEST_ASSERT_TRUE(ZrCore_Object_TryAddLiteralMember(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &value));
    TEST_ASSERT_EQUAL_UINT64(2u, object->nodeMap.elementCount);
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &value));
    init_interned_key(state, &key, "refused");
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(state, &receiver, ZR_NULL, &value));
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(
            state, &value, ZR_CAST_STRING(state, key.value.object), &value));
    object->prototype = ZrCore_ObjectPrototype_New(
            state, ZR_CAST_STRING(state, key.value.object), ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(object->prototype);
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &value));
    object->prototype = ZR_NULL;
    object->internalType = ZR_OBJECT_INTERNAL_TYPE_ARRAY;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &value));
    object->internalType = ZR_OBJECT_INTERNAL_TYPE_OBJECT;
    TEST_ASSERT_EQUAL_UINT64(2u, object->nodeMap.elementCount);

    init_interned_key(state, &key, "fixed");
    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = ZR_CAST_STRING(state, key.value.object);
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
    descriptor.isWritable = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, base, &descriptor));
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddLiteralMember(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &value));
    handled = ZR_FALSE;
    TEST_ASSERT_FALSE(ZrCore_Object_TrySetMemberWithKeyFastUnchecked(
            state, &receiver, ZR_CAST_STRING(state, key.value.object), &key, &value, &handled));
    TEST_ASSERT_TRUE(handled);
    TEST_ASSERT_EQUAL_UINT64(2u, object->nodeMap.elementCount);
    ZrTests_Runtime_State_Destroy(state);
}

/* New array elements are added this way first, for example when a call packs its rest arguments. */
static void test_object_try_add_plain_index_entry_matches_complete_write(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrProfileRuntime counting;
    SZrProfileRuntime *previousProfile;
    SZrGarbageCollector *collector;
    SZrObject *direct;
    SZrObject *complete;
    SZrObject *plain;
    SZrObject *structure;
    SZrTypeValue values[4];
    SZrTypeValue key;

    TEST_ASSERT_NOT_NULL(state);
    collector = state->global->garbageCollector;
    previousProfile = state->global->profileRuntime;
    memset(&counting, 0, sizeof(counting));
    counting.recordHelpers = ZR_TRUE;
    direct = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    complete = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    plain = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_OBJECT);
    structure = create_rooted_object(state, ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    ZrCore_Value_InitAsInt(state, &values[0], -7);
    ZrCore_Value_InitAsFloat(state, &values[1], 2.5);
    init_interned_key(state, &values[2], "stored");
    ZrCore_Value_ResetAsNull(&values[3]);

    /* The table grows more than once, and negative indexes are ordinary keys. */
    for (int index = -2; index < 40; index++) {
        const SZrTypeValue *value = &values[(index + 2) % 4];
        SZrHashKeyValuePair *first;
        SZrHashKeyValuePair *second;

        ZrCore_Value_InitAsInt(state, &key, index);
        TEST_ASSERT_TRUE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, value));
        /* Counting helper calls selects the complete write. */
        state->global->profileRuntime = &counting;
        TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, complete, &key, value));
        TEST_ASSERT_TRUE(ZrCore_Object_TrySetValue(state, complete, &key, value));
        state->global->profileRuntime = previousProfile;

        first = ZrCore_HashSet_Find(state, &direct->nodeMap, &key);
        second = ZrCore_HashSet_Find(state, &complete->nodeMap, &key);
        TEST_ASSERT_NOT_NULL(first);
        TEST_ASSERT_NOT_NULL(second);
        TEST_ASSERT_EQUAL_INT(second->value.type, first->value.type);
        TEST_ASSERT_EQUAL_UINT64(second->value.value.nativeObject.nativeUInt64,
                                 first->value.value.nativeObject.nativeUInt64);
        TEST_ASSERT_EQUAL_UINT64(complete->nodeMap.elementCount, direct->nodeMap.elementCount);
        TEST_ASSERT_EQUAL_UINT64(complete->nodeMap.capacity, direct->nodeMap.capacity);
        TEST_ASSERT_EQUAL_UINT32(complete->memberVersion, direct->memberVersion);
        TEST_ASSERT_EQUAL_INT(complete->superArrayStorageMode, direct->superArrayStorageMode);
        TEST_ASSERT_EQUAL_UINT64(complete->superArrayStorageGeneration, direct->superArrayStorageGeneration);
        TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, value));
    }

    /* Other owners, other key types, structs and a concurrent marker take the complete write. */
    ZrCore_Value_InitAsInt(state, &key, 100);
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, plain, &key, &values[0]));
    ZrCore_Value_InitAsRawObject(state, &values[3], ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
    values[3].type = ZR_VALUE_TYPE_OBJECT;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, &values[3]));
    collector->concurrentMajorActive = ZR_TRUE;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, &values[0]));
    collector->concurrentMajorActive = ZR_FALSE;
    direct->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL;
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, &values[0]));
    direct->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
    ZrCore_Value_InitAsUInt(state, &key, 100u);
    TEST_ASSERT_FALSE(ZrCore_Object_TryAddPlainIndexEntry(state, direct, &key, &values[0]));
    TEST_ASSERT_EQUAL_UINT64(42u, direct->nodeMap.elementCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* The interpreter reads a member this way first in packed frames. It must decline
 * whenever the complete lookup does more than copy bits. */
static void test_object_try_copy_own_member_by_interned_name_only_takes_plain_own_values(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;
    SZrTypeValue plainOwner;
    SZrHashKeyValuePair *pair;
    SZrHashKeyValuePair *cachedPair;
    SZrObject *plainObject;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    ZrCore_Value_ResetAsNull(&result);

    /* A plain value, without touching the lookup cache. */
    cachedPair = fixture.instance->cachedStringLookupPair;
    pair = object_get_own_string_pair_by_name_cached_unchecked(state, fixture.instance, fixture.memberName);
    TEST_ASSERT_NOT_NULL(pair);
    fixture.instance->cachedStringLookupPair = ZR_NULL;
    TEST_ASSERT_TRUE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(result.type));
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_NULL(fixture.instance->cachedStringLookupPair);
    fixture.instance->cachedStringLookupPair = cachedPair;

    /* The receiver's own slot can take the result. */
    result = fixture.receiverValue;
    TEST_ASSERT_TRUE(object_try_copy_own_member_by_interned_name(&result, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);

    /* A plain object is shared, not copied. */
    plainObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(plainObject);
    ZrCore_Object_Init(state, plainObject);
    pair = set_member_access_fixture_object_value(state, &fixture, plainObject);
    TEST_ASSERT_TRUE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_PTR(plainObject, result.value.object);

    /* Missing member, pending module exports, and a receiver without members. */
    ZrCore_Value_InitAsInt(state, &result, 5);
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(
            &fixture.receiverValue, ZrCore_String_CreateFromNative(state, "other"), &result));
    fixture.instance->internalType = ZR_OBJECT_INTERNAL_TYPE_MODULE;
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    fixture.instance->internalType = ZR_OBJECT_INTERNAL_TYPE_OBJECT;
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(&result, fixture.memberName, &result));

    /* Struct objects are cloned by a copy. */
    pair = set_member_access_fixture_object_value(state, &fixture, create_struct_member_value_object(state, "OwnMember"));
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT64(5, result.value.nativeObject.nativeInt64);

    /* An owner on either side needs the ownership rules. */
    ZrCore_Value_InitAsRawObject(state, &plainOwner, ZR_CAST_RAW_OBJECT_AS_SUPER(plainObject));
    ZrCore_Value_ResetAsNull(&pair->value);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &pair->value, &plainOwner));
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    ZrCore_Ownership_ReleaseValue(state, &pair->value);
    ZrCore_Value_InitAsInt(state, &pair->value, 9);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &result, &plainOwner));
    TEST_ASSERT_FALSE(object_try_copy_own_member_by_interned_name(&fixture.receiverValue, fixture.memberName, &result));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_SHARED, result.ownershipKind);
    ZrCore_Ownership_ReleaseValue(state, &result);

    ZrTests_Runtime_State_Destroy(state);
}

/* GET_BY_INDEX reads entries this way first in packed frames. It must agree with the complete lookup
 * and decline whenever that lookup does more than copy bits. */
static void test_object_try_copy_own_entry_by_index_only_takes_plain_own_entries(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObjectPrototype *prototype;
    SZrObjectPrototype *arrayPrototype;
    SZrObject *array;
    SZrObject *hiddenItems;
    SZrObject *entries;
    SZrObject *plainObject;
    SZrTypeValue arrayValue;
    SZrTypeValue entriesValue;
    SZrTypeValue key;
    SZrTypeValue name;
    SZrTypeValue value;
    SZrTypeValue result;
    SZrTypeValue expected;
    SZrHashKeyValuePair *pair;
    TZrInt64 rawStorage[1] = {0};

    TEST_ASSERT_NOT_NULL(state);
    prototype = ZrCore_ObjectPrototype_New(
            state, ZrCore_String_CreateFromNative(state, "IndexedItems"), ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    array = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    entries = ZrCore_Object_New(state, ZR_NULL);
    plainObject = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(prototype);
    TEST_ASSERT_NOT_NULL(array);
    TEST_ASSERT_NOT_NULL(entries);
    TEST_ASSERT_NOT_NULL(plainObject);
    ZrCore_Object_Init(state, array);
    ZrCore_Object_Init(state, entries);
    ZrCore_Object_Init(state, plainObject);
    /* Script arrays have this prototype, which follows the array protocol. */
    arrayPrototype = state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_ARRAY];
    TEST_ASSERT_NOT_NULL(arrayPrototype);
    TEST_ASSERT_EQUAL_PTR(arrayPrototype, array->prototype);
    TEST_ASSERT_NOT_EQUAL(0u, arrayPrototype->protocolMask & ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ARRAY_LIKE));
    ZrCore_Value_InitAsRawObject(state, &arrayValue, ZR_CAST_RAW_OBJECT_AS_SUPER(array));
    arrayValue.type = ZR_VALUE_TYPE_ARRAY;
    ZrCore_Value_InitAsRawObject(state, &entriesValue, ZR_CAST_RAW_OBJECT_AS_SUPER(entries));
    ZrCore_Value_ResetAsNull(&result);
    ZrCore_Value_ResetAsNull(&expected);

    /* Every element of an array that keeps them in its node map. */
    for (TZrInt64 index = 0; index < 40; index++) {
        ZrCore_Value_InitAsInt(state, &key, index);
        ZrCore_Value_InitAsInt(state, &value, 100 + index);
        ZrCore_Object_SetValue(state, array, &key, &value);
    }
    for (TZrInt64 index = 0; index < 40; index++) {
        ZrCore_Value_InitAsInt(state, &key, index);
        TEST_ASSERT_TRUE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
        TEST_ASSERT_TRUE(ZrCore_Object_GetByIndex(state, &arrayValue, &key, &expected));
        TEST_ASSERT_EQUAL_INT64(100 + index, result.value.nativeObject.nativeInt64);
        TEST_ASSERT_EQUAL_INT64(expected.value.nativeObject.nativeInt64, result.value.nativeObject.nativeInt64);
    }

    /* Out of range raises, so the complete lookup has to see it. */
    ZrCore_Value_InitAsInt(state, &result, 5);
    ZrCore_Value_InitAsInt(state, &key, 40);
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
    ZrCore_Value_InitAsInt(state, &key, -1);
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));

    /* Elements that live elsewhere, and index getters. */
    ZrCore_Value_InitAsInt(state, &key, 1);
    array->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL;
    array->superArrayRawIntData = rawStorage;
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
    array->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NONE;
    array->superArrayRawIntData = ZR_NULL;
    array->prototype = prototype;
    prototype->indexContract.getByIndexFunction = ZrCore_Function_New(state);
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
    prototype->indexContract.getByIndexFunction = ZR_NULL;
    array->prototype = arrayPrototype;
    TEST_ASSERT_TRUE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
    TEST_ASSERT_EQUAL_INT64(101, result.value.nativeObject.nativeInt64);
    ZrCore_Value_InitAsInt(state, &result, 5);
    hiddenItems = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(hiddenItems);
    ZrCore_Object_Init(state, hiddenItems);
    ZrCore_Value_InitAsInt(state, &value, 900);
    ZrCore_Object_SetValue(state, hiddenItems, &key, &value);
    ZrCore_Value_InitAsRawObject(
            state, &name, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_String_CreateFromNative(state, "__zr_items")));
    name.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(hiddenItems));
    value.type = ZR_VALUE_TYPE_ARRAY;
    ZrCore_Object_SetValue(state, array, &name, &value);
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &arrayValue, &key, &result));
    TEST_ASSERT_EQUAL_INT64(5, result.value.nativeObject.nativeInt64);

    /* String keys of an object without a prototype: present, absent, and shared objects. */
    ZrCore_Value_InitAsRawObject(
            state, &name, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_String_CreateFromNative(state, "target")));
    name.type = ZR_VALUE_TYPE_STRING;
    TEST_ASSERT_TRUE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, result.type);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(plainObject));
    ZrCore_Object_SetValue(state, entries, &name, &value);
    TEST_ASSERT_TRUE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    TEST_ASSERT_EQUAL_PTR(plainObject, result.value.object);

    /* The receiver's own slot can take the result. */
    result = entriesValue;
    TEST_ASSERT_TRUE(object_try_copy_own_entry_by_index(state, &result, &name, &result));
    TEST_ASSERT_EQUAL_PTR(plainObject, result.value.object);

    /* Two string objects can hold the same long text. */
    {
        static char longName[] =
                "an_index_key_that_must_stay_beyond_the_short_string_limit_so_that_it_is_never_interned_and_each_"
                "creation_returns_a_string_object_of_its_own_"
                "an_index_key_that_must_stay_beyond_the_short_string_limit_so_that_it_is_never_interned_and_each_"
                "creation_returns_a_string_object_of_its_own";
        SZrString *stored = ZrCore_String_CreateFromNative(state, longName);
        SZrString *asked = ZrCore_String_CreateFromNative(state, longName);

        TEST_ASSERT_NOT_EQUAL(stored, asked);
        ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(stored));
        key.type = ZR_VALUE_TYPE_STRING;
        ZrCore_Value_InitAsInt(state, &value, 77);
        ZrCore_Object_SetValue(state, entries, &key, &value);
        ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(asked));
        key.type = ZR_VALUE_TYPE_STRING;
        TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &key, &result));
        TEST_ASSERT_TRUE(ZrCore_Object_GetByIndex(state, &entriesValue, &key, &expected));
        TEST_ASSERT_EQUAL_INT64(77, expected.value.nativeObject.nativeInt64);
    }

    /* Modules can raise for pending exports, and prototypes add inherited members. */
    entries->internalType = ZR_OBJECT_INTERNAL_TYPE_MODULE;
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    entries->internalType = ZR_OBJECT_INTERNAL_TYPE_OBJECT;
    entries->prototype = prototype;
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    entries->prototype = ZR_NULL;

    /* Struct objects are cloned by a copy, and owners follow the ownership rules. */
    ZrCore_Value_InitAsRawObject(
            state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(create_struct_member_value_object(state, "IndexedStruct")));
    pair = ZrCore_HashSet_Find(state, &entries->nodeMap, &name);
    TEST_ASSERT_NOT_NULL(pair);
    pair->value = value;
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    ZrCore_Value_ResetAsNull(&pair->value);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(plainObject));
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &pair->value, &value));
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    ZrCore_Ownership_ReleaseValue(state, &pair->value);
    ZrCore_Value_InitAsInt(state, &pair->value, 9);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &result, &value));
    TEST_ASSERT_FALSE(object_try_copy_own_entry_by_index(state, &entriesValue, &name, &result));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_SHARED, result.ownershipKind);
    ZrCore_Ownership_ReleaseValue(state, &result);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_own_string_pair_by_name_cached_reuses_equal_long_string_cached_pair(void) {
    static char longFieldName[] =
            "cached_member_lookup_long_field_name_that_must_stay_beyond_short_string_limit_"
            "and_keep_going_past_the_runtime_short_string_threshold_for_a_second_segment";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrString *memberNameA;
    SZrString *memberNameB;
    SZrTypeValue keyA;
    SZrTypeValue initialValue;
    SZrHashKeyValuePair *pair;

    TEST_ASSERT_NOT_NULL(state);

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);

    memberNameA = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    memberNameB = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    TEST_ASSERT_NOT_NULL(memberNameA);
    TEST_ASSERT_NOT_NULL(memberNameB);
    TEST_ASSERT_TRUE(memberNameA != memberNameB);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(memberNameA, memberNameB));

    init_string_key(state, memberNameA, &keyA);
    ZrCore_Value_InitAsInt(state, &initialValue, 73);
    ZrCore_Object_SetValue(state, object, &keyA, &initialValue);

    pair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);
    TEST_ASSERT_EQUAL_PTR(pair, object_get_own_string_pair_by_name_cached_unchecked(state, object, memberNameB));
    TEST_ASSERT_EQUAL_PTR(pair, object->cachedStringLookupPair);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_cached_descriptor_records_helpers_from_state_without_tls_current(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberCachedDescriptorUnchecked(
            state, &fixture.receiverValue, fixture.prototype, 0u, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_cached_descriptor_plain_heap_object_reuses_original_object(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrObject *storedObject;
    SZrHashKeyValuePair *storedPair;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    storedObject = create_plain_member_value_object(state);
    storedPair = set_member_access_fixture_object_value(state, &fixture, storedObject);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberCachedDescriptorUnchecked(
            state, &fixture.receiverValue, fixture.prototype, 0u, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_EQUAL_PTR(storedPair->value.value.object, result.value.object);
    TEST_ASSERT_EQUAL_PTR(storedObject, ZR_CAST_OBJECT(state, result.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, result.ownershipKind);
    TEST_ASSERT_NULL(result.ownershipControl);
    TEST_ASSERT_NULL(result.ownershipWeakRef);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_cached_descriptor_struct_object_still_clones_result(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrObject *sourceObject;
    SZrHashKeyValuePair *storedPair;
    SZrObject *storedObject;
    SZrObject *copiedObject;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    sourceObject = create_struct_member_value_object(state, "HotPathDescriptorStructValue");
    storedPair = set_member_access_fixture_object_value(state, &fixture, sourceObject);
    storedObject = ZR_CAST_OBJECT(state, storedPair->value.value.object);
    TEST_ASSERT_NOT_NULL(storedObject);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberCachedDescriptorUnchecked(
            state, &fixture.receiverValue, fixture.prototype, 0u, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_NOT_EQUAL(storedPair->value.value.object, result.value.object);
    copiedObject = ZR_CAST_OBJECT(state, result.value.object);
    TEST_ASSERT_NOT_NULL(copiedObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_STRUCT, copiedObject->internalType);
    TEST_ASSERT_EQUAL_PTR(storedObject->prototype, copiedObject->prototype);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_cached_descriptor_prototype_plain_heap_object_reuses_original_object(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrString *receiverTypeName;
    SZrObjectPrototype *receiverPrototype;
    SZrMemberDescriptor descriptor;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrObject *storedObject;
    SZrHashKeyValuePair *storedPair;

    TEST_ASSERT_NOT_NULL(state);

    memset(&fixture, 0, sizeof(fixture));
    fixture.memberName = ZrCore_String_CreateFromNative(state, "value");
    fixture.prototype = ZrCore_ObjectPrototype_New(
            state, ZrCore_String_CreateFromNative(state, "HotPathDescriptorOwnerBox"), ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    receiverTypeName = ZrCore_String_CreateFromNative(state, "HotPathDescriptorReceiverBox");
    TEST_ASSERT_NOT_NULL(fixture.memberName);
    TEST_ASSERT_NOT_NULL(fixture.prototype);
    TEST_ASSERT_NOT_NULL(receiverTypeName);

    receiverPrototype = ZrCore_ObjectPrototype_New(state, receiverTypeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(receiverPrototype);
    ZrCore_ObjectPrototype_SetSuper(state, receiverPrototype, fixture.prototype);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = fixture.memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
    descriptor.isWritable = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, fixture.prototype, &descriptor));

    fixture.instance = ZrCore_Object_New(state, receiverPrototype);
    TEST_ASSERT_NOT_NULL(fixture.instance);
    ZrCore_Object_Init(state, fixture.instance);
    ZrCore_Value_InitAsRawObject(state, &fixture.receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance));
    fixture.receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    storedObject = create_plain_member_value_object(state);
    init_string_key(state, fixture.memberName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(storedObject));
    value.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Object_SetValue(state, &fixture.prototype->super, &key, &value);
    storedPair = object_get_own_string_pair_by_name_cached_unchecked(state, &fixture.prototype->super, fixture.memberName);
    TEST_ASSERT_NOT_NULL(storedPair);

    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberCachedDescriptorUnchecked(
            state, &fixture.receiverValue, fixture.prototype, 0u, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_EQUAL_PTR(storedPair->value.value.object, result.value.object);
    TEST_ASSERT_EQUAL_PTR(storedObject, ZR_CAST_OBJECT(state, result.value.object));
    TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_VALUE_KIND_NONE, result.ownershipKind);
    TEST_ASSERT_NULL(result.ownershipControl);
    TEST_ASSERT_NULL(result.ownershipWeakRef);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_cached_descriptor_prototype_struct_object_still_clones_result(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    SZrString *receiverTypeName;
    SZrObjectPrototype *receiverPrototype;
    SZrMemberDescriptor descriptor;
    SZrTypeValue key;
    SZrTypeValue value;
    SZrObject *sourceObject;
    SZrHashKeyValuePair *storedPair;
    SZrObject *storedObject;
    SZrObject *copiedObject;

    TEST_ASSERT_NOT_NULL(state);

    memset(&fixture, 0, sizeof(fixture));
    fixture.memberName = ZrCore_String_CreateFromNative(state, "value");
    fixture.prototype = ZrCore_ObjectPrototype_New(
            state, ZrCore_String_CreateFromNative(state, "HotPathDescriptorOwnerStructBox"), ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    receiverTypeName = ZrCore_String_CreateFromNative(state, "HotPathDescriptorReceiverStructBox");
    TEST_ASSERT_NOT_NULL(fixture.memberName);
    TEST_ASSERT_NOT_NULL(fixture.prototype);
    TEST_ASSERT_NOT_NULL(receiverTypeName);

    receiverPrototype = ZrCore_ObjectPrototype_New(state, receiverTypeName, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    TEST_ASSERT_NOT_NULL(receiverPrototype);
    ZrCore_ObjectPrototype_SetSuper(state, receiverPrototype, fixture.prototype);

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.name = fixture.memberName;
    descriptor.kind = ZR_MEMBER_DESCRIPTOR_KIND_FIELD;
    descriptor.isWritable = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCore_ObjectPrototype_AddMemberDescriptor(state, fixture.prototype, &descriptor));

    fixture.instance = ZrCore_Object_New(state, receiverPrototype);
    TEST_ASSERT_NOT_NULL(fixture.instance);
    ZrCore_Object_Init(state, fixture.instance);
    ZrCore_Value_InitAsRawObject(state, &fixture.receiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(fixture.instance));
    fixture.receiverValue.type = ZR_VALUE_TYPE_OBJECT;

    sourceObject = create_struct_member_value_object(state, "HotPathDescriptorPrototypeStructValue");
    init_string_key(state, fixture.memberName, &key);
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(sourceObject));
    value.type = ZR_VALUE_TYPE_OBJECT;
    ZrCore_Object_SetValue(state, &fixture.prototype->super, &key, &value);
    storedPair = object_get_own_string_pair_by_name_cached_unchecked(state, &fixture.prototype->super, fixture.memberName);
    TEST_ASSERT_NOT_NULL(storedPair);
    storedObject = ZR_CAST_OBJECT(state, storedPair->value.value.object);
    TEST_ASSERT_NOT_NULL(storedObject);

    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberCachedDescriptorUnchecked(
            state, &fixture.receiverValue, fixture.prototype, 0u, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.type);
    TEST_ASSERT_TRUE(result.isGarbageCollectable);
    TEST_ASSERT_NOT_EQUAL(storedPair->value.value.object, result.value.object);
    copiedObject = ZR_CAST_OBJECT(state, result.value.object);
    TEST_ASSERT_NOT_NULL(copiedObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_STRUCT, copiedObject->internalType);
    TEST_ASSERT_EQUAL_PTR(storedObject->prototype, copiedObject->prototype);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_value_populates_own_string_lookup_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue key;
    const SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    init_string_key(state, fixture.memberName, &key);
    fixture.instance->cachedStringLookupPair = ZR_NULL;

    result = ZrCore_Object_GetValue(state, fixture.instance, &key);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result->type);
    TEST_ASSERT_EQUAL_INT64(73, result->value.nativeObject.nativeInt64);
    TEST_ASSERT_NOT_NULL(fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName,
                          ZR_CAST_STRING(state, fixture.instance->cachedStringLookupPair->key.value.object));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_value_reuses_equal_long_string_cached_pair(void) {
    static char longFieldName[] =
            "cached_member_get_value_long_field_name_that_must_stay_beyond_short_string_limit_"
            "and_keep_going_past_the_runtime_short_string_threshold_for_a_second_segment";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrObject *object;
    SZrString *memberNameA;
    SZrString *memberNameB;
    SZrTypeValue keyA;
    SZrTypeValue keyB;
    SZrTypeValue initialValue;
    SZrHashKeyValuePair *pair;
    const SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);

    object = ZrCore_Object_New(state, ZR_NULL);
    TEST_ASSERT_NOT_NULL(object);
    ZrCore_Object_Init(state, object);

    memberNameA = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    memberNameB = ZrCore_String_Create(state, longFieldName, strlen(longFieldName));
    TEST_ASSERT_NOT_NULL(memberNameA);
    TEST_ASSERT_NOT_NULL(memberNameB);
    TEST_ASSERT_TRUE(memberNameA != memberNameB);
    TEST_ASSERT_TRUE(ZrCore_String_Equal(memberNameA, memberNameB));

    init_string_key(state, memberNameA, &keyA);
    init_string_key(state, memberNameB, &keyB);
    ZrCore_Value_InitAsInt(state, &initialValue, 73);
    ZrCore_Object_SetValue(state, object, &keyA, &initialValue);

    pair = object->cachedStringLookupPair;
    TEST_ASSERT_NOT_NULL(pair);

    result = ZrCore_Object_GetValue(state, object, &keyB);
    TEST_ASSERT_EQUAL_PTR(&pair->value, result);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result->type);
    TEST_ASSERT_EQUAL_INT64(73, result->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_PTR(pair, object->cachedStringLookupPair);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_value_populates_prototype_string_lookup_cache_on_fallback(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue key;
    const SZrTypeValue *result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    init_string_key(state, fixture.memberName, &key);
    fixture.instance->cachedStringLookupPair = ZR_NULL;
    fixture.prototype->super.cachedStringLookupPair = ZR_NULL;

    result = ZrCore_Object_GetValue(state, fixture.instance, &key);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result->value.object);
    TEST_ASSERT_NULL(fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_NOT_NULL(fixture.prototype->super.cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName,
                          ZR_CAST_STRING(state, fixture.prototype->super.cachedStringLookupPair->key.value.object));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_get_member_fast_allows_null_key_for_own_field_hit(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;
    TZrBool handled = ZR_FALSE;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.instance->cachedStringLookupPair = ZR_NULL;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(ZrCore_Object_TryGetMemberWithKeyFastUnchecked(
            state, &fixture.receiverValue, fixture.memberName, ZR_NULL, &result, &handled));
    TEST_ASSERT_TRUE(handled);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_NOT_NULL(fixture.instance->cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName,
                          ZR_CAST_STRING(state, fixture.instance->cachedStringLookupPair->key.value.object));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_get_member_fast_allows_null_key_for_prototype_method_hit(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;
    TZrBool handled = ZR_FALSE;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.prototype->super.cachedStringLookupPair = ZR_NULL;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(ZrCore_Object_TryGetMemberWithKeyFastUnchecked(
            state, &fixture.receiverValue, fixture.memberName, ZR_NULL, &result, &handled));
    TEST_ASSERT_TRUE(handled);
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_NOT_NULL(fixture.prototype->super.cachedStringLookupPair);
    TEST_ASSERT_EQUAL_PTR(fixture.memberName,
                          ZR_CAST_STRING(state, fixture.prototype->super.cachedStringLookupPair->key.value.object));

    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_get_member_with_key_records_helpers_from_state_without_tls_current(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue key;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    init_string_key(state, fixture.memberName, &key);
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_GetMemberWithKeyUnchecked(
            state, &fixture.receiverValue, fixture.memberName, &key, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_object_try_get_member_fast_records_value_copy_helper_from_state_without_tls_current(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrTypeValue result;
    TZrBool handled = ZR_FALSE;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    fixture.instance->cachedStringLookupPair = ZR_NULL;
    ZrCore_Value_ResetAsNull(&result);
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(ZrCore_Object_TryGetMemberWithKeyFastUnchecked(
            state, &fixture.receiverValue, fixture.memberName, ZR_NULL, &result, &handled));
    TEST_ASSERT_TRUE(handled);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(73, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT64(1u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_callable_receiver_hit_does_not_fallback_when_descriptor_index_is_missing(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* BUG: 本用例把 cachedReceiverPrototype/cachedOwnerPrototype 显式设为有效原型；
 * 因而无法验证可调用成员的精确对象命中在形状缓存缺失时仍工作。 */
static void test_member_get_cached_callable_receiver_object_hit_does_not_require_receiver_shape_cache(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_callable_receiver_object_hit_ignores_earlier_stale_prototype_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, result.value.object);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_multi_slot_exact_receiver_descriptor_hit_ignores_earlier_stale_prototype_slot(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_property_getter_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 2;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion + 1u;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.picSlots[1].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[1].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[1].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[1].cachedDescriptorIndex = 0u;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, &fixture.function, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(77, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

/* 已核对接收者的可调用 PIC 可直接给调用指令目标，避免先构造成员读取结果。 */
static void test_member_cached_known_vm_call_fast_path_resolves_cached_function_without_member_get_helper(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrProfileRuntime profileRuntime;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 argumentCount = 0;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.argumentCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    reset_profile_counters_from_state_only(state, &profileRuntime);

    TEST_ASSERT_TRUE(execution_member_try_resolve_cached_known_vm_function(state,
                                                                           &fixture.function,
                                                                           0,
                                                                           &fixture.receiverValue,
                                                                           &resolvedFunction,
                                                                           &argumentCount));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, resolvedFunction);
    TEST_ASSERT_EQUAL_UINT32(1u, argumentCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]);
    TEST_ASSERT_EQUAL_UINT64(0u, profileRuntime.helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]);

    clear_profile_counters(state);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_cached_known_vm_call_entry_fast_path_reuses_checked_cache_entry(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunctionCallSiteCacheEntry *entry;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 argumentCount = 0;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.argumentCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    entry = execution_member_get_cache_entry_fast(&fixture.function, 0, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);
    TEST_ASSERT_EQUAL_PTR(&fixture.cacheEntry, entry);
    TEST_ASSERT_TRUE(execution_member_try_resolve_cached_known_vm_function_entry(state,
                                                                                 &fixture.function,
                                                                                 0,
                                                                                 entry,
                                                                                 &fixture.receiverValue,
                                                                                 &resolvedFunction,
                                                                                 &argumentCount));
    TEST_ASSERT_EQUAL_PTR(fixture.callableFunction, resolvedFunction);
    TEST_ASSERT_EQUAL_UINT32(1u, argumentCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_cached_known_vm_call_entry_fast_path_returns_false_on_exact_receiver_miss(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrObject *otherInstance;
    SZrTypeValue otherReceiverValue;
    SZrFunctionCallSiteCacheEntry *entry;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 argumentCount = 0;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.argumentCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    otherInstance = ZrCore_Object_New(state, fixture.prototype);
    TEST_ASSERT_NOT_NULL(otherInstance);
    ZrCore_Object_Init(state, otherInstance);
    ZrCore_Value_InitAsRawObject(state, &otherReceiverValue, ZR_CAST_RAW_OBJECT_AS_SUPER(otherInstance));
    otherReceiverValue.type = ZR_VALUE_TYPE_OBJECT;

    entry = execution_member_get_cache_entry_fast(&fixture.function, 0, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);
    TEST_ASSERT_EQUAL_PTR(&fixture.cacheEntry, entry);
    TEST_ASSERT_FALSE(execution_member_try_resolve_cached_known_vm_function_entry(state,
                                                                                  &fixture.function,
                                                                                  0,
                                                                                  entry,
                                                                                  &otherReceiverValue,
                                                                                  &resolvedFunction,
                                                                                  &argumentCount));
    TEST_ASSERT_NULL(resolvedFunction);
    TEST_ASSERT_EQUAL_UINT32(1u, argumentCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_cached_known_vm_call_fast_path_rejects_closure_function_on_exact_receiver_hit(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 argumentCount = 0;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.callableFunction->closureValueLength = 1u;
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.argumentCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;

    TEST_ASSERT_FALSE(execution_member_try_resolve_cached_known_vm_function(state,
                                                                            &fixture.function,
                                                                            0,
                                                                            &fixture.receiverValue,
                                                                            &resolvedFunction,
                                                                            &argumentCount));
    TEST_ASSERT_NULL(resolvedFunction);
    TEST_ASSERT_EQUAL_UINT32(1u, argumentCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    fixture.callableFunction->closureValueLength = 0u;
    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_cached_known_vm_call_fast_path_version_mismatch_clears_cache_and_falls_back(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 argumentCount = 0;

    TEST_ASSERT_NOT_NULL(state);
    init_callable_member_access_fixture(state, &fixture);
    fixture.cacheEntry.picSlotCount = 1;
    fixture.cacheEntry.argumentCount = 1;
    fixture.cacheEntry.picSlots[0].cachedReceiverPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedOwnerPrototype = fixture.prototype;
    fixture.cacheEntry.picSlots[0].cachedFunction = fixture.callableFunction;
    fixture.cacheEntry.picSlots[0].cachedReceiverObject = fixture.instance;
    fixture.cacheEntry.picSlots[0].cachedReceiverVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedOwnerVersion = fixture.prototype->super.memberVersion;
    fixture.cacheEntry.picSlots[0].cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    fixture.prototype->super.memberVersion++;

    TEST_ASSERT_FALSE(execution_member_try_resolve_cached_known_vm_function(state,
                                                                            &fixture.function,
                                                                            0,
                                                                            &fixture.receiverValue,
                                                                            &resolvedFunction,
                                                                            &argumentCount));
    TEST_ASSERT_NULL(resolvedFunction);
    TEST_ASSERT_EQUAL_UINT32(1u, argumentCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeMissCount);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_member_get_cached_refresh_marks_non_hidden_plain_value_fast_set_flag_for_instance_field(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 73);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    memset(&fixture.cacheEntry.picSlots[0], 0, sizeof(fixture.cacheEntry.picSlots[0]));
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_TRUE((fixture.cacheEntry.picSlots[0].cachedIsStatic & ZR_TRUE) == 0u);
    TEST_ASSERT_TRUE((fixture.cacheEntry.picSlots[0].cachedIsStatic &
                      ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

/* 读取 PIC 的容量和轮换规则与写入路径对称，但目标仍需保留各原型自己的成员值。 */
static void test_member_get_cached_refresh_replaces_oldest_pic_slot_when_capacity_is_full(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrMemberAccessFixture fixture;
    SZrFunction *runtimeFunction;
    SZrObjectPrototype *prototypeB;
    SZrObjectPrototype *prototypeC;
    SZrObjectPrototype *prototypeD;
    SZrObjectPrototype *prototypeE;
    SZrObject *instanceB;
    SZrObject *instanceC;
    SZrObject *instanceD;
    SZrObject *instanceE;
    SZrTypeValue receiverValueB;
    SZrTypeValue receiverValueC;
    SZrTypeValue receiverValueD;
    SZrTypeValue receiverValueE;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    init_member_access_fixture(state, &fixture, 11);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxB", 22, &prototypeB, &instanceB, &receiverValueB);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxC", 33, &prototypeC, &instanceC, &receiverValueC);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxD", 44, &prototypeD, &instanceD, &receiverValueD);
    init_shared_name_member_access_variant(
            state, fixture.memberName, "HotPathMemberBoxE", 55, &prototypeE, &instanceE, &receiverValueE);
    runtimeFunction = create_runtime_fixture_function(state, &fixture);
    fixture.cacheEntry.picSlotCount = 0;
    fixture.cacheEntry.picNextInsertIndex = 0;
    fixture.cacheEntry.runtimeHitCount = 0;
    fixture.cacheEntry.runtimeMissCount = 0;
    memset(fixture.cacheEntry.picSlots, 0, sizeof(fixture.cacheEntry.picSlots));
    ZrCore_Value_ResetAsNull(&result);

    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT64(11, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[0].cachedReceiverObject);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueB, &result));
    TEST_ASSERT_EQUAL_INT64(22, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueC, &result));
    TEST_ASSERT_EQUAL_INT64(33, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(3u, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(3u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeC, fixture.cacheEntry.picSlots[2].cachedReceiverPrototype);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueD, &result));
    TEST_ASSERT_EQUAL_INT64(44, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeD, fixture.cacheEntry.picSlots[3].cachedReceiverPrototype);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueE, &result));
    TEST_ASSERT_EQUAL_INT64(55, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY, fixture.cacheEntry.picSlotCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceE, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceB, fixture.cacheEntry.picSlots[1].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(prototypeC, fixture.cacheEntry.picSlots[2].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeD, fixture.cacheEntry.picSlots[3].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_UINT32(5u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(0u, fixture.cacheEntry.runtimeHitCount);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &receiverValueB, &result));
    TEST_ASSERT_EQUAL_INT64(22, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(5u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(prototypeB, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE(execution_member_get_cached(state, ZR_NULL, runtimeFunction, 0, &fixture.receiverValue, &result));
    TEST_ASSERT_EQUAL_INT64(11, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT32(6u, fixture.cacheEntry.runtimeMissCount);
    TEST_ASSERT_EQUAL_UINT32(1u, fixture.cacheEntry.runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(2u, fixture.cacheEntry.picNextInsertIndex);
    TEST_ASSERT_EQUAL_PTR(prototypeE, fixture.cacheEntry.picSlots[0].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(instanceE, fixture.cacheEntry.picSlots[0].cachedReceiverObject);
    TEST_ASSERT_EQUAL_PTR(fixture.prototype, fixture.cacheEntry.picSlots[1].cachedReceiverPrototype);
    TEST_ASSERT_EQUAL_PTR(fixture.instance, fixture.cacheEntry.picSlots[1].cachedReceiverObject);

    detach_runtime_fixture_function(runtimeFunction);
    ZrTests_Runtime_State_Destroy(state);
}

#include "test_execution_member_access_ownership_cases.h"

/* core_runtime 套件的 Unity 入口；ownership 头中的参数化用例与缓存热路径共用夹具。 */
int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_member_get_cached_alias_shared_miss_transfers_temporary);
    RUN_TEST(test_member_get_cached_alias_shared_exact_pair_transfers_temporary);
    RUN_TEST(test_member_get_cached_alias_shared_multi_slot_transfers_temporary);
    RUN_TEST(test_member_get_cached_alias_weak_miss_transfers_temporary);
    RUN_TEST(test_member_get_cached_alias_weak_exact_pair_transfers_temporary);
    RUN_TEST(test_member_get_cached_alias_weak_multi_slot_transfers_temporary);
    RUN_TEST(test_member_get_by_name_fast_path_skips_extra_stable_result_copy);
    RUN_TEST(test_member_get_cached_fast_path_skips_extra_stable_result_copy);
    RUN_TEST(test_member_get_cached_instance_field_pair_hit_plain_heap_object_reuses_original_object);
    RUN_TEST(test_member_get_cached_instance_field_pair_hit_struct_object_still_clones_result);
    RUN_TEST(test_member_get_cached_exact_receiver_object_hit_plain_heap_object_reuses_original_object);
    RUN_TEST(test_member_get_cached_exact_receiver_object_hit_struct_object_still_clones_result);
    RUN_TEST(test_member_get_cached_stack_slot_fast_path_skips_anchor_copy);
    RUN_TEST(test_member_get_cached_property_getter_stack_slot_skips_anchor_restore_stack_lookup_when_stack_unchanged);
    RUN_TEST(test_member_get_cached_hit_does_not_record_callsite_lookup_slowpath);
    RUN_TEST(test_member_set_cached_hit_does_not_record_callsite_lookup_slowpath);
    RUN_TEST(test_member_get_cached_refresh_stores_callable_target_for_method_descriptor);
    RUN_TEST(test_member_get_cached_refresh_stores_receiver_object_for_callable_method_descriptor);
    RUN_TEST(test_member_get_cached_refresh_stores_callable_target_for_descriptorless_prototype_value);
    RUN_TEST(test_member_get_cached_descriptorless_callable_receiver_slot_hits_on_second_access);
    RUN_TEST(test_member_get_cached_descriptorless_callable_refresh_survives_receiver_result_alias);
    RUN_TEST(test_member_get_cached_refresh_marks_instance_field_slot_kind);
    RUN_TEST(test_member_get_cached_refresh_stores_receiver_pair_for_instance_field_descriptor);
    RUN_TEST(test_member_get_cached_refresh_stores_receiver_object_for_instance_field_pair_descriptor);
    RUN_TEST(test_member_get_cached_refresh_uses_bound_member_entry_without_descriptor_name);
    RUN_TEST(test_member_get_cached_instance_field_hit_does_not_fallback_when_descriptor_index_is_missing);
    RUN_TEST(test_member_get_cached_instance_field_pair_hit_does_not_require_descriptor_or_member_name);
    RUN_TEST(test_member_get_cached_instance_field_pair_receiver_object_hit_does_not_require_receiver_shape_cache);
    RUN_TEST(test_member_get_cached_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing);
    RUN_TEST(test_member_get_cached_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata);
    RUN_TEST(test_member_get_cached_exact_receiver_object_backfills_cached_member_name_for_symbolless_followup);
    RUN_TEST(test_member_get_cached_exact_receiver_object_backfills_pair_from_slot_cached_name_without_descriptor_or_symbol);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_object_version_mismatch_clears_slot_and_falls_back);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_object_hit_ignores_earlier_stale_prototype_slot);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_object_backfills_cached_member_name_to_sibling_slot);
    RUN_TEST(test_member_set_cached_instance_field_hit_does_not_fallback_when_descriptor_index_is_missing);
    RUN_TEST(test_member_set_cached_adds_missing_field_of_new_instance);
    RUN_TEST(test_execution_short_field_write_adds_missing_field);
    RUN_TEST(test_execution_type_of_own_file_comes_before_shared_type);
    RUN_TEST(test_member_set_cached_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing);
    RUN_TEST(test_member_set_cached_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata);
    RUN_TEST(test_member_set_cached_exact_receiver_object_backfills_cached_member_name_for_symbolless_followup);
    RUN_TEST(test_member_set_cached_exact_receiver_object_backfills_pair_from_slot_cached_name_without_descriptor_or_symbol);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_object_hit_uses_member_name_when_descriptor_name_is_missing);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_object_hit_uses_cached_member_name_without_owner_metadata);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_object_backfills_cached_member_name_to_sibling_slot);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_object_hit_ignores_earlier_stale_prototype_slot);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_descriptor_hit_ignores_earlier_stale_prototype_slot);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_object_version_mismatch_clears_slot_and_falls_back);
    RUN_TEST(test_member_set_cached_instance_field_pair_receiver_object_hit_does_not_require_receiver_shape_cache);
    RUN_TEST(test_member_set_cached_instance_field_pair_hit_does_not_require_descriptor_or_member_name);
    RUN_TEST(test_member_set_cached_instance_field_pair_hit_does_not_bump_receiver_member_version);
    RUN_TEST(test_member_set_cached_instance_field_pair_non_hidden_slow_lane_does_not_touch_hidden_items_literal_cache);
    RUN_TEST(test_member_set_cached_exact_receiver_object_non_hidden_slow_lane_does_not_touch_hidden_items_literal_cache);
    RUN_TEST(test_member_get_cached_exact_receiver_pair_hit_ignores_cached_version_mismatch);
    RUN_TEST(test_member_set_cached_exact_receiver_pair_hit_ignores_cached_version_mismatch);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_pair_hit_ignores_cached_version_mismatch);
    RUN_TEST(test_member_set_cached_multi_slot_exact_receiver_pair_hit_ignores_cached_version_mismatch);
    RUN_TEST(test_member_get_cached_exact_receiver_pair_hit_records_helpers_from_state_without_tls_current);
    RUN_TEST(test_member_set_cached_exact_receiver_pair_hit_records_helpers_from_state_without_tls_current);
    RUN_TEST(test_dispatch_exact_receiver_pair_get_hot_fast_hits_and_records_helpers);
    RUN_TEST(test_dispatch_exact_receiver_pair_get_hot_fast_ignores_cached_version_mismatch);
    RUN_TEST(test_dispatch_exact_receiver_pair_get_checked_object_hot_fast_hits_and_records_helpers);
    RUN_TEST(test_dispatch_exact_receiver_pair_set_hot_fast_hits_and_records_helpers);
    RUN_TEST(test_dispatch_exact_receiver_pair_set_hot_fast_non_hidden_slow_lane_updates_value_with_hidden_items_cached_state);
    RUN_TEST(test_dispatch_exact_receiver_pair_set_checked_object_hot_fast_hits_and_records_helpers);
    RUN_TEST(test_member_set_cached_refresh_replaces_oldest_pic_slot_when_capacity_is_full);
    RUN_TEST(test_object_try_set_existing_pair_plain_value_fast_updates_value_and_lookup_cache);
    RUN_TEST(test_object_try_set_existing_pair_plain_value_fast_rejects_hidden_items_cached_state);
    RUN_TEST(test_object_set_value_existing_pair_updates_value_and_bumps_member_version);
    RUN_TEST(test_execution_member_set_by_name_stack_operands_reuse_vm_stack_roots_without_ignore_registry_growth);
    RUN_TEST(test_object_direct_storage_key_fast_path_reuses_live_short_string_key);
    RUN_TEST(test_execution_member_get_cached_descriptor_stack_receiver_hits_from_vm_stack_roots);
    RUN_TEST(test_execution_member_set_cached_descriptor_stack_operands_reuse_vm_stack_roots_without_ignore_registry_growth);
    RUN_TEST(test_execution_member_set_cached_descriptor_missing_pair_slow_lane_inserts_storage);
    RUN_TEST(test_execution_member_set_by_name_existing_pair_slow_lane_reuses_existing_storage_without_ignore_registry_growth);
    RUN_TEST(test_execution_member_set_cached_descriptor_existing_pair_slow_lane_reuses_existing_storage_without_ignore_registry_growth);
    RUN_TEST(test_object_direct_storage_key_fast_path_rejects_released_short_string_key);
    RUN_TEST(test_object_set_value_references_released_short_string_key_through_slow_canonicalization);
    RUN_TEST(test_object_set_value_equal_long_string_key_reuses_cached_pair_without_extra_managed_memory);
    RUN_TEST(test_object_set_value_distinct_long_string_same_length_does_not_reuse_cached_pair);
    RUN_TEST(test_object_try_set_existing_string_pair_plain_value_assume_non_hidden_updates_value_with_hidden_items_cached_state);
    RUN_TEST(test_object_set_existing_pair_value_after_fast_miss_updates_value_with_hidden_items_cached_state);
    RUN_TEST(test_object_set_value_non_hidden_same_length_string_does_not_refresh_hidden_items_cache);
    RUN_TEST(test_object_get_own_string_pair_by_name_cached_preserves_existing_cache_on_miss);
    RUN_TEST(test_object_try_copy_own_member_by_interned_name_only_takes_plain_own_values);
    RUN_TEST(test_object_try_read_array_length_matches_complete_lookup);
    RUN_TEST(test_object_try_replace_entry_by_index_matches_complete_write);
    RUN_TEST(test_object_try_add_plain_string_entry_matches_complete_write);
    RUN_TEST(test_reserved_object_entries_come_from_one_block);
    RUN_TEST(test_plain_object_member_write_respects_base_prototype);
    RUN_TEST(test_static_field_writes_only_invalidate_caches_for_functions);
    RUN_TEST(test_execution_cached_field_paths_serve_static_fields);
    RUN_TEST(test_static_constant_takes_its_value_from_the_declaration);
    RUN_TEST(test_object_try_add_plain_index_entry_matches_complete_write);
    RUN_TEST(test_object_try_copy_own_entry_by_index_only_takes_plain_own_entries);
    RUN_TEST(test_object_get_own_string_pair_by_name_cached_reuses_equal_long_string_cached_pair);
    RUN_TEST(test_object_get_member_cached_descriptor_records_helpers_from_state_without_tls_current);
    RUN_TEST(test_object_get_member_cached_descriptor_plain_heap_object_reuses_original_object);
    RUN_TEST(test_object_get_member_cached_descriptor_struct_object_still_clones_result);
    RUN_TEST(test_object_get_member_cached_descriptor_prototype_plain_heap_object_reuses_original_object);
    RUN_TEST(test_object_get_member_cached_descriptor_prototype_struct_object_still_clones_result);
    RUN_TEST(test_object_get_value_populates_own_string_lookup_cache);
    RUN_TEST(test_object_get_value_reuses_equal_long_string_cached_pair);
    RUN_TEST(test_object_get_value_populates_prototype_string_lookup_cache_on_fallback);
    RUN_TEST(test_object_try_get_member_fast_allows_null_key_for_own_field_hit);
    RUN_TEST(test_object_try_get_member_fast_allows_null_key_for_prototype_method_hit);
    RUN_TEST(test_object_get_member_with_key_records_helpers_from_state_without_tls_current);
    RUN_TEST(test_object_try_get_member_fast_records_value_copy_helper_from_state_without_tls_current);
    RUN_TEST(test_member_get_cached_callable_receiver_hit_does_not_fallback_when_descriptor_index_is_missing);
    RUN_TEST(test_member_get_cached_callable_receiver_object_hit_does_not_require_receiver_shape_cache);
    RUN_TEST(test_member_get_cached_multi_slot_callable_receiver_object_hit_ignores_earlier_stale_prototype_slot);
    RUN_TEST(test_member_get_cached_multi_slot_exact_receiver_descriptor_hit_ignores_earlier_stale_prototype_slot);
    RUN_TEST(test_member_cached_known_vm_call_fast_path_resolves_cached_function_without_member_get_helper);
    RUN_TEST(test_member_cached_known_vm_call_entry_fast_path_reuses_checked_cache_entry);
    RUN_TEST(test_member_cached_known_vm_call_entry_fast_path_returns_false_on_exact_receiver_miss);
    RUN_TEST(test_member_cached_known_vm_call_fast_path_rejects_closure_function_on_exact_receiver_hit);
    RUN_TEST(test_member_cached_known_vm_call_fast_path_version_mismatch_clears_cache_and_falls_back);
    RUN_TEST(test_member_get_cached_refresh_marks_non_hidden_plain_value_fast_set_flag_for_instance_field);
    RUN_TEST(test_member_get_cached_refresh_replaces_oldest_pic_slot_when_capacity_is_full);
    RUN_TEST(test_execution_cached_member_entries_read_and_write_through_the_call_site);
    RUN_TEST(test_execution_repeated_field_paths_only_serve_the_cached_object);
    RUN_TEST(test_execution_cached_field_paths_serve_other_objects_of_a_known_class);
    RUN_TEST(test_execution_cached_member_entries_leave_other_sites_to_the_caller);

    return UNITY_END();
}
