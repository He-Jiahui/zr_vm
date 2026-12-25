#include "unity.h"

#include <stddef.h>
#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "gc/gc_temporary_roots.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/property_reference.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/type_layout.h"
#include "zr_vm_core/value.h"
#include "zr_vm_parser/compiler.h"

// 仅用于本文件的定长数组：回调记录容量和布局字段表；不能传退化后的指针。
#define ARRAY_COUNT(array_) (sizeof(array_) / sizeof((array_)[0]))

// 每个测试自建 VM；fixture 不共享资源。
void setUp(void) {}

// BUG: Unity 断言失败会跳过测试体末尾的 State_Destroy，空 fixture 无法回收本地 state。
void tearDown(void) {}

// 编译独立源程序，调用者负责执行并结束 state 生命周期。
static SZrFunction *compile_source(SZrState *state, const char *source, const char *sourceNameText) {
    SZrString *sourceName;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_NOT_NULL(sourceNameText);

    sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
    TEST_ASSERT_NOT_NULL(sourceName);
    return ZrParser_Source_Compile(state, source, strlen(source), sourceName);
}

// 先要求编译器确实分配 inline struct 槽位，再用执行结果验证布局语义。
static TZrUInt32 count_inline_struct_slots(const SZrFunction *function) {
    TZrUInt32 count = 0u;

    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) {
        return 0u;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        if (function->frameSlotLayouts[index].slotKind == ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            count++;
        }
    }

    return count;
}

// 原生探针从带元数据的字节偏移读取字段，避免只通过高级属性访问验证自身。
static TZrBool point_field_value_equals(const SZrStackFramePlace *place,
                                        const SZrFunctionFrameFieldLayout *fieldLayout,
                                        TZrInt64 expected) {
    TZrInt64 actual;

    if (place == ZR_NULL || place->address == ZR_NULL || fieldLayout == ZR_NULL ||
        !fieldLayout->isPrimitivePod || fieldLayout->valueType != ZR_VALUE_TYPE_INT64 ||
        fieldLayout->byteSize != sizeof(TZrInt64) || fieldLayout->byteOffset > place->byteSize ||
        fieldLayout->byteSize > place->byteSize - fieldLayout->byteOffset) {
        return ZR_FALSE;
    }

    memcpy(&actual, ((const TZrByte *)place->address) + fieldLayout->byteOffset, sizeof(actual));
    return (TZrBool)(actual == expected);
}

// Point 两字段一起匹配，避免局部拷贝与原值的不同槽位被误配。
static TZrBool point_payload_equals(const SZrStackFramePlace *place,
                                    const SZrFunctionFrameFieldLayout *xLayout,
                                    const SZrFunctionFrameFieldLayout *yLayout,
                                    TZrInt64 x,
                                    TZrInt64 y) {
    return (TZrBool)(point_field_value_equals(place, xLayout, x) &&
                      point_field_value_equals(place, yLayout, y));
}

// GC 布局回调的观察记录；容量固定且仅在单个同步访问期间有效。
typedef struct SZrTypeLayoutGcVisitRecord {
    SZrTypeValue *values[4];
    TZrUInt32 count;
} SZrTypeLayoutGcVisitRecord;

// 非连续值槽验证元数据偏移，而不是由字段表位置猜测扫描位置。
typedef struct SZrTypeLayoutGcOffsetStorage {
    SZrTypeValue first;
    TZrByte padding[8];
    SZrTypeValue second;
} SZrTypeLayoutGcOffsetStorage;

// TypeLayout_VisitGcValues 同步回调，将访问顺序和实际槽地址交给断言检查。
static void record_gc_value_visit(SZrState *state, SZrTypeValue *value, TZrPtr userData) {
    SZrTypeLayoutGcVisitRecord *record = (SZrTypeLayoutGcVisitRecord *)userData;

    ZR_UNUSED_PARAMETER(state);
    TEST_ASSERT_NOT_NULL(record);
    TEST_ASSERT_NOT_NULL(value);
    TEST_ASSERT_LESS_THAN_UINT32(ARRAY_COUNT(record->values), record->count);

    record->values[record->count] = value;
    record->count++;
}

// 通过函数帧布局描述定位两个 Point 局部槽，证明拷贝后的字段写入没有覆盖原值。
static TZrBool inline_point_frame_has_expected_payloads(SZrState *state,
                                                        const SZrFunction *function,
                                                        TZrStackValuePointer frameBase) {
    TZrBool foundOriginal = ZR_FALSE;
    TZrBool foundMutatedCopy = ZR_FALSE;
    SZrString *xName;
    SZrString *yName;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL) {
        return ZR_FALSE;
    }

    xName = ZrCore_String_Create(state, (TZrNativeString) "x", 1);
    yName = ZrCore_String_Create(state, (TZrNativeString) "y", 1);
    if (xName == ZR_NULL || yName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrFunctionFrameFieldLayout xLayout;
        SZrFunctionFrameFieldLayout yLayout;
        SZrStackFramePlace place;

        if (slotLayout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
            !ZrCore_Function_ResolvePrototypeFrameFieldLayout(state, function, slotLayout->typeLayoutId, xName, &xLayout) ||
            !ZrCore_Function_ResolvePrototypeFrameFieldLayout(state, function, slotLayout->typeLayoutId, yName, &yLayout) ||
            !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place)) {
            continue;
        }

        if (point_payload_equals(&place, &xLayout, &yLayout, 1, 2)) {
            foundOriginal = ZR_TRUE;
        }
        if (point_payload_equals(&place, &xLayout, &yLayout, 7, 2)) {
            foundMutatedCopy = ZR_TRUE;
        }
    }

    return (TZrBool)(foundOriginal && foundMutatedCopy);
}

// 直接检查帧内字符串值槽，供普通探针和强制 GC 探针共用。
static TZrBool inline_label_frame_has_expected_payloads(SZrState *state,
                                                        const SZrFunction *function,
                                                        TZrStackValuePointer frameBase) {
    TZrBool foundOriginal = ZR_FALSE;
    TZrBool foundCopied = ZR_FALSE;
    SZrString *textName;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL) {
        return ZR_FALSE;
    }

    textName = ZrCore_String_Create(state, (TZrNativeString) "text", 4);
    if (textName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrFunctionFrameFieldLayout textLayout;
        SZrStackFramePlace place;
        const SZrTypeValue *textValue;
        const TZrChar *text;

        if (slotLayout->slotKind != ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
            !ZrCore_Function_ResolvePrototypeFrameFieldLayout(state, function, slotLayout->typeLayoutId, textName, &textLayout) ||
            !textLayout.isValueSlot ||
            textLayout.byteSize != sizeof(SZrTypeValue) ||
            !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place) ||
            textLayout.byteOffset > place.byteSize ||
            textLayout.byteSize > place.byteSize - textLayout.byteOffset) {
            continue;
        }

        textValue = (const SZrTypeValue *)((const TZrByte *)place.address + textLayout.byteOffset);
        if (textValue->type != ZR_VALUE_TYPE_STRING || textValue->value.object == ZR_NULL) {
            continue;
        }

        text = ZrCore_String_GetNativeString(ZR_CAST_STRING(state, textValue->value.object));
        if (strcmp(text, "left") == 0) {
            foundOriginal = ZR_TRUE;
        } else if (strcmp(text, "right") == 0) {
            foundCopied = ZR_TRUE;
        }
    }

    return (TZrBool)(foundOriginal && foundCopied);
}

// 从原生调用的上一层 call info 找到 Zr 调用帧；按原生 ABI 写一项整数返回值。
static TZrInt64 probe_inline_point_frame_native(SZrState *state) {
    SZrCallInfo *nativeCallInfo;
    SZrCallInfo *callerCallInfo;
    TZrStackValuePointer resultSlot;
    TZrBool matched = ZR_FALSE;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL) {
        return 0;
    }

    nativeCallInfo = state->callInfoList;
    callerCallInfo = nativeCallInfo->previous;
    resultSlot = nativeCallInfo->functionBase.valuePointer;

    if (callerCallInfo != ZR_NULL && resultSlot != ZR_NULL) {
        SZrFunction *callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callerCallInfo);
        TZrStackValuePointer callerFrameBase = callerCallInfo->functionBase.valuePointer + 1;

        matched = inline_point_frame_has_expected_payloads(state, callerFunction, callerFrameBase);
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(resultSlot), matched ? 1 : 0);
        state->stackTop.valuePointer = resultSlot + 1;
        return 1;
    }

    return 0;
}

// 使用同一调用帧 ABI 验证含 GC 值槽的 Label 拷贝仍分别持有字符串。
static TZrInt64 probe_inline_label_frame_native(SZrState *state) {
    SZrCallInfo *nativeCallInfo;
    SZrCallInfo *callerCallInfo;
    TZrStackValuePointer resultSlot;
    TZrBool matched = ZR_FALSE;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL) {
        return 0;
    }

    nativeCallInfo = state->callInfoList;
    callerCallInfo = nativeCallInfo->previous;
    resultSlot = nativeCallInfo->functionBase.valuePointer;

    if (callerCallInfo != ZR_NULL && resultSlot != ZR_NULL) {
        SZrFunction *callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callerCallInfo);
        TZrStackValuePointer callerFrameBase = callerCallInfo->functionBase.valuePointer + 1;

        matched = inline_label_frame_has_expected_payloads(state, callerFunction, callerFrameBase);
        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(resultSlot), matched ? 1 : 0);
        state->stackTop.valuePointer = resultSlot + 1;
        return 1;
    }

    return 0;
}

// 在调用帧仍在栈上时强制完整 GC；前后两次观察验证值槽被准确枚举为根。
static TZrInt64 force_gc_and_probe_inline_label_frame_native(SZrState *state) {
    SZrCallInfo *nativeCallInfo;
    SZrCallInfo *callerCallInfo;
    TZrStackValuePointer resultSlot;
    TZrBool matchedBefore = ZR_FALSE;
    TZrBool matchedAfter = ZR_FALSE;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL) {
        return 0;
    }

    nativeCallInfo = state->callInfoList;
    callerCallInfo = nativeCallInfo->previous;
    resultSlot = nativeCallInfo->functionBase.valuePointer;

    if (callerCallInfo != ZR_NULL && resultSlot != ZR_NULL) {
        SZrFunction *callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callerCallInfo);
        TZrStackValuePointer callerFrameBase = callerCallInfo->functionBase.valuePointer + 1;

        matchedBefore = inline_label_frame_has_expected_payloads(state, callerFunction, callerFrameBase);
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        matchedAfter = inline_label_frame_has_expected_payloads(state, callerFunction, callerFrameBase);

        ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(resultSlot), (matchedBefore && matchedAfter) ? 1 : 0);
        state->stackTop.valuePointer = resultSlot + 1;
        return 1;
    }

    return 0;
}

// 将测试探针安装到 zr 全局对象，标记原生闭包为永久对象直到 VM 状态结束。
// 此入口只服务同步测试，回调依赖当前调用帧仍有效。
static void install_zr_native_probe(SZrState *state, const char *name, FZrNativeFunction nativeFunction) {
    SZrObject *globalObject;
    SZrClosureNative *closure;
    SZrString *nameString;
    SZrTypeValue key;
    SZrTypeValue value;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(name);
    TEST_ASSERT_NOT_NULL(nativeFunction);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, state->global->zrObject.type);
    TEST_ASSERT_NOT_NULL(state->global->zrObject.value.object);

    globalObject = ZR_CAST_OBJECT(state, state->global->zrObject.value.object);
    TEST_ASSERT_NOT_NULL(globalObject);

    closure = ZrCore_ClosureNative_New(state, 0);
    TEST_ASSERT_NOT_NULL(closure);
    closure->nativeFunction = nativeFunction;
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));

    nameString = ZrCore_String_Create(state, (TZrNativeString)name, strlen(name));
    TEST_ASSERT_NOT_NULL(nameString);

    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(nameString));
    key.type = ZR_VALUE_TYPE_STRING;
    ZrCore_Value_InitAsRawObject(state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    value.type = ZR_VALUE_TYPE_CLOSURE;
    value.isNative = ZR_TRUE;

    ZrCore_Object_SetValue(state, globalObject, &key, &value);
}

// 字段读写的外部结果验证两个局部 Point 使用独立的按值存储。
static void test_inline_struct_local_field_get_set_executes_from_frame_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "var p: Point = init Point(1, 2);\n"
            "var q: Point = p;\n"
            "q.x = 7;\n"
            "return (p.x * 100) + (q.x * 10) + q.y;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_local_fields.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(172, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 原生回调绕开属性读取，直接核对拷贝前后两个帧槽的实际字节。
static void test_inline_struct_local_field_get_set_updates_frame_bytes(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "var p: Point = init Point(1, 2);\n"
            "var q: Point = p;\n"
            "q.x = 7;\n"
            "return zr.__probeInlinePointFrame();";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    install_zr_native_probe(state, "__probeInlinePointFrame", probe_inline_point_frame_native);
    function = compile_source(state, source, "value_type_runtime_frame_bytes.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 被调函数修改 Point 参数时，调用方原值必须保持不变。
static void test_inline_struct_parameter_mutation_is_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "pub fn mutate(point: Point): int {\n"
            "    point.x = 9;\n"
            "    return (point.x * 10) + point.y;\n"
            "}\n"
            "var p: Point = init Point(1, 2);\n"
            "var mutated = mutate(p);\n"
            "return (p.x * 1000) + mutated;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_parameter_by_value.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1092, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 从函数返回的 Point 与调用方先前局部值不得共享帧存储。
static void test_inline_struct_return_mutation_is_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "pub fn makePoint(seed: int): Point {\n"
            "    var local: Point = init Point(seed, seed + 1);\n"
            "    return local;\n"
            "}\n"
            "var original: Point = init Point(1, 2);\n"
            "var returned: Point = makePoint(3);\n"
            "returned.x = 8;\n"
            "return (original.x * 1000) + (original.y * 100) + (returned.x * 10) + returned.y;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_return_by_value.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1284, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 超过少量机器字的 POD 构造也应按声明布局写入 inline 帧，而非截断字段。
static void test_inline_large_pod_struct_constructor_initializes_frame_fields(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct WidePoint {\n"
            "    pub var a: int;\n"
            "    pub var b: int;\n"
            "    pub var c: int;\n"
            "    pub var d: int;\n"
            "    pub var e: int;\n"
            "    pub var f: int;\n"
            "    pub var g: int;\n"
            "    pub var h: int;\n"
            "    pub var i: int;\n"
            "    pub var j: int;\n"
            "    pub @constructor(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: int, j: int) {\n"
            "        this.a = a;\n"
            "        this.b = b;\n"
            "        this.c = c;\n"
            "        this.d = d;\n"
            "        this.e = e;\n"
            "        this.f = f;\n"
            "        this.g = g;\n"
            "        this.h = h;\n"
            "        this.i = i;\n"
            "        this.j = j;\n"
            "    }\n"
            "}\n"
            "var point: WidePoint = init WidePoint(1, 2, 3, 4, 5, 6, 7, 8, 9, 10);\n"
            "return (point.a * 1000000) + (point.e * 10000) + point.j;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_large_pod_constructor.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1050010, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 大 POD 返回路径必须复制完整布局，返回后局部字段修改仍独立。
static void test_inline_large_pod_struct_return_is_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct WidePoint {\n"
            "    pub var a: int;\n"
            "    pub var b: int;\n"
            "    pub var c: int;\n"
            "    pub var d: int;\n"
            "    pub var e: int;\n"
            "    pub var f: int;\n"
            "    pub var g: int;\n"
            "    pub var h: int;\n"
            "    pub var i: int;\n"
            "    pub var j: int;\n"
            "    pub @constructor(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: int, j: int) {\n"
            "        this.a = a;\n"
            "        this.b = b;\n"
            "        this.c = c;\n"
            "        this.d = d;\n"
            "        this.e = e;\n"
            "        this.f = f;\n"
            "        this.g = g;\n"
            "        this.h = h;\n"
            "        this.i = i;\n"
            "        this.j = j;\n"
            "    }\n"
            "}\n"
            "pub fn makeWide(seed: int): WidePoint {\n"
            "    var local: WidePoint = init WidePoint(seed, seed + 1, seed + 2, seed + 3, seed + 4, seed + 5, seed + 6, seed + 7, seed + 8, seed + 9);\n"
            "    return local;\n"
            "}\n"
            "var original: WidePoint = init WidePoint(1, 2, 3, 4, 5, 6, 7, 8, 9, 10);\n"
            "var returned: WidePoint = makeWide(20);\n"
            "returned.e = 70;\n"
            "return (original.a * 1000000) + (original.j * 10000) + (returned.a * 100) + returned.e;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_large_pod_return.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1102070, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 含 GC 字符串的值类型复制只复制值槽，字段赋新值不回写原结构体。
static void test_inline_struct_string_field_copy_and_mutation_are_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "var original: Label = init Label(\"left\");\n"
            "var copied: Label = original;\n"
            "copied.text = \"right\";\n"
            "return original.text + \":\" + copied.text;";
    SZrFunction *function;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_string_field_by_value.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, function, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.type);
    TEST_ASSERT_NOT_NULL(result.value.object);
    TEST_ASSERT_EQUAL_STRING("left:right",
                             ZrCore_String_GetNativeString(ZR_CAST_STRING(state, result.value.object)));

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 原生帧探针验证字符串值槽在两个 inline Label 帧位中分别可见。
static void test_inline_struct_string_field_updates_frame_bytes(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "var original: Label = init Label(\"left\");\n"
            "var copied: Label = original;\n"
            "copied.text = \"right\";\n"
            "return zr.__probeInlineLabelFrame();";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    install_zr_native_probe(state, "__probeInlineLabelFrame", probe_inline_label_frame_native);
    function = compile_source(state, source, "value_type_runtime_string_field_frame_bytes.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 强制 GC 后继续读取帧内 Label 字符串，检查 inline 值槽的根扫描。
static void test_inline_struct_string_field_survives_gc_frame_scan(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "var original: Label = init Label(\"left\");\n"
            "var copied: Label = original;\n"
            "copied.text = \"right\";\n"
            "return zr.__forceGcAndProbeInlineLabelFrame();";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    install_zr_native_probe(state, "__forceGcAndProbeInlineLabelFrame", force_gc_and_probe_inline_label_frame_native);
    function = compile_source(state, source, "value_type_runtime_string_field_gc.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// ref struct 位于被调帧时，同样要通过调用帧 GC 根保留字符串字段。
static void test_ref_struct_string_field_survives_gc_frame_scan(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "ref struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "fn probe(): int {\n"
            "    var original: Label = init Label(\"left\");\n"
            "    var copied: Label = original;\n"
            "    copied.text = \"right\";\n"
            "    return zr.__forceGcAndProbeInlineLabelFrame();\n"
            "}\n"
            "return probe();";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    install_zr_native_probe(
            state,
            "__forceGcAndProbeInlineLabelFrame",
            force_gc_and_probe_inline_label_frame_native);
    function = compile_source(
            state, source, "value_type_runtime_ref_struct_string_field_gc.zr");
    TEST_ASSERT_NOT_NULL(function);

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(
            state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 含字符串值槽的参数按值传递，callee 改写不影响 caller 持有的 Label。
static void test_inline_struct_string_field_parameter_is_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "pub fn mutate(label: Label): string {\n"
            "    label.text = \"right\";\n"
            "    return label.text;\n"
            "}\n"
            "var original: Label = init Label(\"left\");\n"
            "var mutated = mutate(original);\n"
            "return original.text + \":\" + mutated;";
    SZrFunction *function;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_string_field_parameter.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, function, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.type);
    TEST_ASSERT_NOT_NULL(result.value.object);
    TEST_ASSERT_EQUAL_STRING("left:right",
                             ZrCore_String_GetNativeString(ZR_CAST_STRING(state, result.value.object)));

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 含字符串值槽的返回值复制后仍允许调用方独立改写字段。
static void test_inline_struct_string_field_return_is_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Label {\n"
            "    pub var text: string;\n"
            "    pub @constructor(text: string) {\n"
            "        this.text = text;\n"
            "    }\n"
            "}\n"
            "pub fn makeLabel(text: string): Label {\n"
            "    var local: Label = init Label(text);\n"
            "    return local;\n"
            "}\n"
            "var original: Label = init Label(\"left\");\n"
            "var returned: Label = makeLabel(\"right\");\n"
            "returned.text = \"done\";\n"
            "return original.text + \":\" + returned.text;";
    SZrFunction *function;
    SZrTypeValue result;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_string_field_return.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, function, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.type);
    TEST_ASSERT_NOT_NULL(result.value.object);
    TEST_ASSERT_EQUAL_STRING("left:done",
                             ZrCore_String_GetNativeString(ZR_CAST_STRING(state, result.value.object)));

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 将 Point 作为 Box 构造参数时，嵌套 inline 字段需保留完整 x/y 布局。
static void test_inline_struct_constructor_copies_inline_struct_field_argument(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "struct Box {\n"
            "    pub var point: Point;\n"
            "    pub @constructor(point: Point) {\n"
            "        this.point = point;\n"
            "    }\n"
            "}\n"
            "var p: Point = init Point(1, 2);\n"
            "var box: Box = init Box(p);\n"
            "return (box.point.x * 10) + box.point.y;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_nested_struct_constructor.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(12, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 嵌套 Box 拷贝后修改内部 Point 字段，不应修改源 Box 的嵌套字节。
static void test_inline_nested_struct_field_copy_and_mutation_are_by_value(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "}\n"
            "struct Box {\n"
            "    pub var point: Point;\n"
            "    pub @constructor(point: Point) {\n"
            "        this.point = point;\n"
            "    }\n"
            "}\n"
            "var p: Point = init Point(1, 2);\n"
            "var left: Box = init Box(p);\n"
            "var right: Box = left;\n"
            "right.point.x = 7;\n"
            "return (left.point.x * 1000) + (left.point.y * 100) + (right.point.x * 10) + right.point.y;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_nested_struct_field.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3u, count_inline_struct_slots(function));

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(1272, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 运算符重载返回构造值时，本用例检查可见结果；其它用例另查普通构造路径的帧布局。
// TODO: 此路径当前只断言执行结果，需补槽位或原生帧探针以证明 inline 布局。
static void test_inline_struct_operator_constructor_result_uses_inline_frame_layout(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const char *source =
            "struct Vector2 {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) {\n"
            "        this.x = x;\n"
            "        this.y = y;\n"
            "    }\n"
            "    pub static @add(left: Vector2, right: Vector2): Vector2 {\n"
            "        return init Vector2(left.x + right.x, left.y + right.y);\n"
            "    }\n"
            "}\n"
            "var left = init Vector2(1, 2);\n"
            "var right = init Vector2(3, 4);\n"
            "var sum = left + right;\n"
            "return (sum.x * 10) + sum.y;";
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "value_type_runtime_operator_constructor.zr");
    TEST_ASSERT_NOT_NULL(function);

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(46, result);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

// 人为让字段表偏移重复，用不同的 metadata 偏移证明 GC 访问优先遵循元数据。
static void test_type_layout_visit_gc_values_uses_metadata_offsets_when_available(void) {
    static const TZrUInt32 gcOffsets[] = {
            (TZrUInt32)offsetof(SZrTypeLayoutGcOffsetStorage, first),
            (TZrUInt32)offsetof(SZrTypeLayoutGcOffsetStorage, second),
    };
    static const SZrTypeLayoutField fields[] = {
            {
                    (TZrUInt32)offsetof(SZrTypeLayoutGcOffsetStorage, first),
                    (TZrUInt32)sizeof(SZrTypeValue),
                    0u,
                    ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT | ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE,
                    0u,
            },
            {
                    (TZrUInt32)offsetof(SZrTypeLayoutGcOffsetStorage, first),
                    (TZrUInt32)sizeof(SZrTypeValue),
                    0u,
                    ZR_TYPE_LAYOUT_FIELD_FLAG_VALUE_SLOT | ZR_TYPE_LAYOUT_FIELD_FLAG_GC_VALUE,
                    0u,
            },
    };
    static const SZrTypeLayoutMetadata metadata = {
            77u,
            gcOffsets,
            ZR_NULL,
    };
    SZrTypeLayoutGcOffsetStorage storage;
    SZrTypeLayoutGcVisitRecord record;
    SZrTypeLayout layout;

    memset(&storage, 0, sizeof(storage));
    memset(&record, 0, sizeof(record));
    ZrCore_Value_InitAsInt(ZR_NULL, &storage.first, 11);
    ZrCore_Value_InitAsInt(ZR_NULL, &storage.second, 22);

    ZrCore_TypeLayout_InitStructWithMetadata(&layout,
                                             (TZrUInt32)sizeof(storage),
                                             (TZrUInt32)ZR_ALIGN_SIZE,
                                             ZR_TYPE_LAYOUT_COPY_KIND_FIELD_COPY,
                                             ZR_TYPE_LAYOUT_DROP_KIND_FIELD_DROP,
                                             fields,
                                             ARRAY_COUNT(fields),
                                             &metadata);

    TEST_ASSERT_EQUAL_UINT32(2u, layout.gcFieldCount);
    TEST_ASSERT_EQUAL_PTR(gcOffsets, layout.gcFieldOffsets);

    ZrCore_TypeLayout_VisitGcValues(ZR_NULL, &layout, &storage, record_gc_value_visit, &record);

    TEST_ASSERT_EQUAL_UINT32(2u, record.count);
    TEST_ASSERT_EQUAL_PTR(&storage.first, record.values[0]);
    TEST_ASSERT_EQUAL_PTR(&storage.second, record.values[1]);
}

static void test_uncached_class_struct_member_read_populates_inline_destination(void) {
    const char *source =
            "struct Point { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "class Box { pub var point: Point = init Point(1); }\n"
            "var box = new Box(); var copy = box.point; copy.x = 9;\n"
            "if (box.point.x != 1) { throw \"aliased field\"; } return copy.x;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source, "uncached_struct_member.zr");
    TZrUInt32 rewritten = 0u;
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL(function);
    for (TZrUInt32 i = 0u; i < function->instructionsLength; i++) {
        TZrInstruction *instruction = &function->instructionsList[i];
        if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT)) {
            TZrUInt32 cacheIndex = instruction->instruction.operand.operand1[1];
            TEST_ASSERT_LESS_THAN_UINT32(function->callSiteCacheLength, cacheIndex);
            instruction->instruction.operand.operand1[1] =
                    (TZrUInt16)function->callSiteCaches[cacheIndex].memberEntryIndex;
            instruction->instruction.operationCode = ZR_INSTRUCTION_ENUM(GET_MEMBER);
            rewritten++;
        }
    }
    TEST_ASSERT_GREATER_THAN_UINT32(0u, rewritten);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(9, result);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

static TZrInt64 probe_inline_frame_reference_native(SZrState *state) {
    SZrCallInfo *nativeCall = state->callInfoList;
    SZrCallInfo *caller = nativeCall->previous;
    SZrFunction *function = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, caller);
    TZrStackValuePointer frameBase = caller->functionBase.valuePointer + 1;
    SZrString *xName = ZrCore_String_CreateFromNative(state, "x");
    SZrTypeValue reference, loaded, invalid, other;
    TZrUInt32 targetSlot = (TZrUInt32)-1;
    TZrUInt32 otherSlot = (TZrUInt32)-1;
    TZrSize rootDepth = state->temporaryRootLength;
    for (TZrUInt32 i = 0u; i < function->localVariableLength; i++) {
        const SZrFunctionLocalVariable *local = &function->localVariableList[i];
        if (local->name == ZR_NULL) continue;
        if (strcmp(ZrCore_String_GetNativeString(local->name), "box") == 0) targetSlot = local->stackSlot;
        if (strcmp(ZrCore_String_GetNativeString(local->name), "other") == 0) otherSlot = local->stackSlot;
    }
    TEST_ASSERT_NOT_EQUAL((TZrUInt32)-1, targetSlot);
    TEST_ASSERT_NOT_EQUAL((TZrUInt32)-1, otherSlot);
    TEST_ASSERT_TRUE(ZrCore_PropertyReference_CreateFrameSlot(state, function, frameBase, targetSlot, &reference));
    TEST_ASSERT_TRUE(ZrCore_Gc_TemporaryRootPush(state, reference.value.object));
    TEST_ASSERT_TRUE(ZrCore_PropertyReference_Load(state, &reference, &loaded));
    TEST_ASSERT_TRUE(ZrCore_Gc_TemporaryRootPush(state, loaded.value.object));
    TEST_ASSERT_TRUE(ZrCore_Function_CopyFrameSlotInlineToObjectValue(state, function, frameBase, otherSlot, &other));
    TEST_ASSERT_TRUE(ZrCore_Gc_TemporaryRootPush(state, other.value.object));
    ZrCore_Value_ResetAsNull(&invalid);
    TEST_ASSERT_FALSE(ZrCore_PropertyReference_Store(state, &reference, &invalid));
    ZrCore_Value_InitAsInt(state, &invalid, 42);
    TEST_ASSERT_FALSE(ZrCore_PropertyReference_Store(state, &reference, &invalid));
    /* Equal field shapes do not make two struct types interchangeable. */
    TEST_ASSERT_FALSE(ZrCore_PropertyReference_Store(state, &reference, &other));
    TEST_ASSERT_TRUE(ZrCore_Object_SetMember(state, &loaded, xName, &invalid));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_TRUE(ZrCore_PropertyReference_Store(state, &reference, &loaded));
    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
    ZrCore_Value_InitAsInt(state, ZrCore_Stack_GetValue(nativeCall->functionBase.valuePointer), 1);
    state->stackTop.valuePointer = nativeCall->functionBase.valuePointer + 1;
    return 1;
}

static void test_inline_frame_reference_load_store_rejects_incompatible_values(void) {
    const char *source =
            "struct Box { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "struct Other { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "var box = init Box(1); var other = init Other(99);\n"
            "if (zr.__probeInlineReference() != 1 || other.x != 99) { throw \"reference probe\"; } return box.x;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    install_zr_native_probe(state, "__probeInlineReference", probe_inline_frame_reference_native);
    SZrFunction *function = compile_source(state, source, "inline_frame_reference.zr");
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(42, result);
    TEST_ASSERT_EQUAL_size_t(0u, state->temporaryRootLength);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

static TZrUInt32 inline_return_hook_count;

static void inline_return_hook(SZrState *state, SZrDebugInfo *debugInfo) {
    ZR_UNUSED_PARAMETER(state);
    if (debugInfo != ZR_NULL && debugInfo->event == ZR_DEBUG_HOOK_EVENT_RETURN) {
        inline_return_hook_count++;
    }
}

static void test_inline_struct_returns_reach_boxed_destinations_with_debug_hooks(void) {
    const char *source =
            "struct Label { pub var text: string; pub var n: int;\n"
            "pub @constructor(text: string, n: int) { this.text = text; this.n = n; } }\n"
            "class Box { pub var label: Label = init Label(\"initial\", 1);\n"
            "pub property value: Label { get { return this.label; } } }\n"
            "fn make(n: int): Label { var p = init Label(\"returned\", n); return p; }\n"
            "var box = new Box(); box.label = make(42); var copy = box.value;\n"
            "copy.n = 9; if (box.label.n != 42 || copy.text != \"returned\") { throw \"return value\"; }\n"
            "return box.label.n;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source, "debug_inline_return.zr");
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL(function);
    inline_return_hook_count = 0u;
    ZrCore_Debug_SetHook(state, inline_return_hook, ZR_DEBUG_HOOK_MASK_RETURN, 0u);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(42, result);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, inline_return_hook_count);
    TEST_ASSERT_EQUAL_size_t(0u, state->temporaryRootLength);
    ZrCore_Debug_SetHook(state, ZR_NULL, 0u, 0u);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

static void expect_script_int(const char *source, const char *name, TZrInt64 expected) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source, name);
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL_MESSAGE(function, source);
    TEST_ASSERT_TRUE_MESSAGE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result), source);
    TEST_ASSERT_EQUAL_INT64_MESSAGE(expected, result, source);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_one_struct_argument_reaches_a_class_method(void) {
    static const char *const calls[] = {"let r = reader.read(p); return r;", "return reader.read(p);",
                                        "let r = p.plus(q); return r;", "return p.plus(q);"};
    for (TZrSize index = 0u; index < sizeof(calls) / sizeof(calls[0]); index++) {
        char source[640];
        snprintf(source, sizeof(source),
                 "struct Point { pub var x: int; pub @constructor(x: int) { this.x = x; }\n"
                 "pub fn plus(other: Point): int { return this.x + other.x; } }\n"
                 "class Reader { pub fn read(p: Point): int { return p.x + 3; } }\n"
                 "fn run(): int { let p = init Point(39); let q = init Point(3); let reader = new Reader(); %s }\n"
                 "return run();",
                 calls[index]);
        expect_script_int(source, "one_struct_argument.zr", 42);
    }
}

static void test_a_returned_member_chain_runs_past_its_first_call(void) {
    static const char *const chains[] = {"made().read()", "made().n", "made().self().read()", "made().self().n",
                                         "one(made().self()).read()", "point().n"};
    for (TZrSize index = 0u; index < sizeof(chains) / sizeof(chains[0]); index++) {
        char source[768];
        snprintf(source, sizeof(source),
                 "class Box { pub var n: int = 42; pub fn self(): Box { return this; }\n"
                 "pub fn read(): int { return this.n; } }\n"
                 "struct Point { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
                 "fn made(): Box { return new Box(); }\n"
                 "fn one(box: Box): Box { return box; }\n"
                 "fn point(): Point { return init Point(42); }\n"
                 "fn run(): int { return %s; }\n"
                 "return run();",
                 chains[index]);
        expect_script_int(source, "returned_member_chain.zr", 42);
    }
}

/* The callee reads or writes the caller's local, so the caller's frame must outlive the call. */
static void test_a_returned_call_reaches_a_referenced_local(void) {
    static const char *const calls[] = {
            "var p = init Point(40, 2); return sum(ref p);",
            "var p = new Point(40, 2); return sum(ref p);",
            "var p = init Point(42, 0); return first(ref p);",
            "var p = init Point(41, 0); return next(ref p.x);",
            "var n = 41; return next(ref n);",
            "var n = 0; return put(out n, 42);",
            "var n = 41; return forward(ref n);",
            "var n = 41; let writer = new Writer(); return writer.next(ref n);",
            "var n = 41; let call = next; return call(ref n);"};
    for (TZrSize index = 0u; index < sizeof(calls) / sizeof(calls[0]); index++) {
        char source[1280];
        snprintf(source, sizeof(source),
                 "struct Point { pub var x: int; pub var y: int;\n"
                 "pub @constructor(x: int, y: int) { this.x = x; this.y = y; } }\n"
                 "class Writer { pub fn next(n: ref int): int { n = n + 1; return n; } }\n"
                 "fn sum(p: ref Point): int { return p.x + p.y; }\n"
                 "fn first(p: ref Point): int { return p.x; }\n"
                 "fn next(n: ref int): int { n = n + 1; return n; }\n"
                 "fn put(n: out int, value: int): int { n = value; return n; }\n"
                 "fn forward(n: ref int): int { return next(ref n); }\n"
                 "fn run(): int { %s }\n"
                 "return run();",
                 calls[index]);
        expect_script_int(source, "returned_reference_call.zr", 42);
    }
}

// 独立 Unity 入口覆盖局部、参数、返回、嵌套布局和 GC 根扫描路径。
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_inline_struct_local_field_get_set_executes_from_frame_layout);
    RUN_TEST(test_inline_struct_local_field_get_set_updates_frame_bytes);
    RUN_TEST(test_inline_struct_parameter_mutation_is_by_value);
    RUN_TEST(test_inline_struct_return_mutation_is_by_value);
    RUN_TEST(test_inline_large_pod_struct_constructor_initializes_frame_fields);
    RUN_TEST(test_inline_large_pod_struct_return_is_by_value);
    RUN_TEST(test_inline_struct_string_field_copy_and_mutation_are_by_value);
    RUN_TEST(test_inline_struct_string_field_updates_frame_bytes);
    RUN_TEST(test_inline_struct_string_field_survives_gc_frame_scan);
    RUN_TEST(test_ref_struct_string_field_survives_gc_frame_scan);
    RUN_TEST(test_inline_struct_string_field_parameter_is_by_value);
    RUN_TEST(test_inline_struct_string_field_return_is_by_value);
    RUN_TEST(test_inline_struct_constructor_copies_inline_struct_field_argument);
    RUN_TEST(test_inline_nested_struct_field_copy_and_mutation_are_by_value);
    RUN_TEST(test_inline_struct_operator_constructor_result_uses_inline_frame_layout);
    RUN_TEST(test_type_layout_visit_gc_values_uses_metadata_offsets_when_available);
    RUN_TEST(test_uncached_class_struct_member_read_populates_inline_destination);
    RUN_TEST(test_inline_struct_returns_reach_boxed_destinations_with_debug_hooks);
    RUN_TEST(test_one_struct_argument_reaches_a_class_method);
    RUN_TEST(test_a_returned_member_chain_runs_past_its_first_call);
    RUN_TEST(test_a_returned_call_reaches_a_referenced_local);
    RUN_TEST(test_inline_frame_reference_load_store_rejects_incompatible_values);
    return UNITY_END();
}
