#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "unity.h"

#include "container_test_common.h"
#include "runtime_support.h"
#include "test_support.h"
#include "zr_vm_common/zr_instruction_conf.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_parser/parser.h"

#define TEST_START(summary)                                                                                            \
    do {                                                                                                               \
        printf("Unit Test - %s\n", summary);                                                                           \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_PASS_CUSTOM(timer, summary)                                                                               \
    do {                                                                                                               \
        double elapsed = ((double)(timer.endTime - timer.startTime) / CLOCKS_PER_SEC) * 1000.0;                      \
        printf("Pass - Cost Time:%.3fms - %s\n", elapsed, summary);                                                   \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_DIVIDER()                                                                                                 \
    do {                                                                                                               \
        printf("----------\n");                                                                                        \
        fflush(stdout);                                                                                                \
    } while (0)

/* 源码与原生绑定入口共同覆盖容器行为，部分场景检查稠密存储的性能契约。 */
static SZrFunction *compile_test_script(SZrState *state, const char *path, const char *source) {
    SZrString *sourceName;

    if (state == ZR_NULL || path == ZR_NULL || source == ZR_NULL) {
        return ZR_NULL;
    }

    sourceName = ZrCore_String_Create(state, (TZrNativeString)path, strlen(path));
    if (sourceName == ZR_NULL) {
        return ZR_NULL;
    }

    return ZrParser_Source_Compile(state, source, strlen(source), sourceName);
}

static char *read_reference_file(const char *relativePath, size_t *outSize) {
    return ZrTests_Reference_ReadFixture(relativePath, outSize);
}

static TZrUInt32 count_instruction_opcode(const SZrFunction *function, EZrInstructionCode opcode) {
    TZrUInt32 count = 0;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return 0;
    }

    for (TZrUInt32 index = 0; index < function->instructionsLength; index++) {
        if ((EZrInstructionCode)function->instructionsList[index].instruction.operationCode == opcode) {
            count++;
        }
    }

    return count;
}

static TZrUInt32 count_instruction_opcode_recursive(const SZrFunction *function, EZrInstructionCode opcode) {
    TZrUInt32 count;
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return 0;
    }

    count = count_instruction_opcode(function, opcode);
    if (function->childFunctionList == ZR_NULL) {
        return count;
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        count += count_instruction_opcode_recursive(&function->childFunctionList[index], opcode);
    }

    return count;
}

/* 静态 foreach 应降为迭代协议指令，递归计数包括内层函数。 */
static TZrUInt32 count_static_iterator_move_next_contract_opcodes(const SZrFunction *function) {
    return count_instruction_opcode(function, ZR_INSTRUCTION_ENUM(ITER_MOVE_NEXT)) +
           count_instruction_opcode(function, ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE));
}

/* 执行返回数组的源码函数后立刻建临时根，避免随后的断言分配使结果失活。 */
static TZrBool execute_array_factory_and_root(SZrState *state,
                                              SZrFunction *factoryFunction,
                                              ZrLibTempValueRoot *root) {
    SZrTypeValue resultValue;

    if (state == ZR_NULL || factoryFunction == ZR_NULL || root == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrLib_TempValueRoot_Begin(state, root)) {
        return ZR_FALSE;
    }
    if (!ZrTests_Runtime_Function_Execute(state, factoryFunction, &resultValue) ||
        !ZrLib_TempValueRoot_SetValue(root, &resultValue)) {
        ZrLib_TempValueRoot_End(root);
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static void super_array_add_int_expect_ok(SZrState *state, SZrTypeValue *receiver, TZrInt64 value) {
    SZrTypeValue inputValue;
    SZrTypeValue resultValue;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(receiver);
    ZrCore_Value_InitAsInt(state, &inputValue, value);
    ZrCore_Value_ResetAsNull(&resultValue);
    TEST_ASSERT_TRUE(ZrCore_Object_SuperArrayAddInt(state, receiver, &inputValue, &resultValue));
}

static void assert_super_array_int_equals(SZrState *state,
                                          SZrTypeValue *receiver,
                                          TZrInt64 indexValue,
                                          TZrInt64 expectedValue) {
    SZrTypeValue keyValue;
    SZrTypeValue resultValue;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(receiver);
    ZrCore_Value_InitAsInt(state, &keyValue, indexValue);
    ZrCore_Value_ResetAsNull(&resultValue);
    TEST_ASSERT_TRUE(ZrCore_Object_SuperArrayGetInt(state, receiver, &keyValue, &resultValue));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(resultValue.type));
    TEST_ASSERT_EQUAL_INT64(expectedValue, resultValue.value.nativeObject.nativeInt64);
}

static void assert_super_array_length_equals(SZrState *state, SZrTypeValue *receiver, TZrInt64 expectedLength) {
    SZrObject *receiverObject;
    const SZrTypeValue *lengthValue;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(receiver);
    TEST_ASSERT_TRUE(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(receiver->value.object);

    receiverObject = ZR_CAST_OBJECT(state, receiver->value.object);
    TEST_ASSERT_NOT_NULL(receiverObject);
    lengthValue = ZrContainerTests_GetObjectFieldValue(state, receiverObject, "length");
    TEST_ASSERT_NOT_NULL(lengthValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(lengthValue->type));
    TEST_ASSERT_EQUAL_INT64(expectedLength, lengthValue->value.nativeObject.nativeInt64);
}

static void assert_super_array_dense_bucket_capacity_equals(SZrState *state,
                                                            SZrTypeValue *receiver,
                                                            TZrSize expectedCapacity) {
    SZrObject *receiverObject;
    SZrObject *itemsObject;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(receiver);
    TEST_ASSERT_TRUE(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(receiver->value.object);

    receiverObject = ZR_CAST_OBJECT(state, receiver->value.object);
    TEST_ASSERT_NOT_NULL(receiverObject);
    TEST_ASSERT_NOT_NULL_MESSAGE(receiverObject->cachedHiddenItemsObject,
                                 "super-array receiver must cache the hidden items object");
    TEST_ASSERT_NOT_NULL_MESSAGE(receiverObject->cachedCapacityPair,
                                 "super-array receiver must cache the capacity pair");

    itemsObject = receiverObject->cachedHiddenItemsObject;
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_ARRAY, itemsObject->internalType);
    if (itemsObject->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL) {
        TEST_ASSERT_EQUAL_UINT64(expectedCapacity,
                                 (TZrUInt64)itemsObject->superArrayRawIntCapacity);
    } else {
        TEST_ASSERT_EQUAL_UINT64(expectedCapacity, (TZrUInt64)itemsObject->nodeMap.capacity);
    }
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(receiverObject->cachedCapacityPair->value.type));
    TEST_ASSERT_EQUAL_INT64((TZrInt64)expectedCapacity,
                            receiverObject->cachedCapacityPair->value.value.nativeObject.nativeInt64);
}

static void assert_super_array_pair_pool_capacity_equals(SZrState *state,
                                                         SZrTypeValue *receiver,
                                                         TZrSize expectedCapacity) {
    SZrObject *receiverObject;
    SZrObject *itemsObject;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(receiver);
    TEST_ASSERT_TRUE(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(receiver->value.object);

    receiverObject = ZR_CAST_OBJECT(state, receiver->value.object);
    TEST_ASSERT_NOT_NULL(receiverObject);
    TEST_ASSERT_NOT_NULL_MESSAGE(receiverObject->cachedHiddenItemsObject,
                                 "super-array receiver must cache the hidden items object");

    itemsObject = receiverObject->cachedHiddenItemsObject;
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_ARRAY, itemsObject->internalType);
    if (itemsObject->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL) {
        TEST_ASSERT_EQUAL_UINT64(expectedCapacity,
                                 (TZrUInt64)itemsObject->superArrayRawIntCapacity);
    } else {
        TEST_ASSERT_EQUAL_UINT64(expectedCapacity, (TZrUInt64)itemsObject->nodeMap.pairPoolCapacity);
    }
}

/* 固定数组从源码构造后交叉验证写入与迭代，防止定长元素与迭代协议分离。 */
static void test_container_fixed_array_runtime_supports_mutation_and_iteration(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Fixed Array Supports Mutation And Iteration";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "var xs: int[4] = [1, 2, 3, 4];\n"
            "var sum = 0;\n"
            "xs[1] = 5;\n"
            "for (var item in xs) {\n"
            "    sum = sum + item;\n"
            "}\n"
            "return sum;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_fixed_array_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(13, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 对托管元素重复创建迭代器，防止第一次遍历后状态被复用污染。 */
static void test_container_fixed_array_runtime_reiterates_managed_elements_without_corrupting_iterator_state(void) {
    SZrTestTimer timer = {0};
    const char *summary =
            "Container Runtime - Fixed Array Reiterates Managed Elements Without Corrupting Iterator State";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "var xs: string[3] = [\"a\", \"bb\", \"ccc\"];\n"
            "var total = 0;\n"
            "for (var item in xs) {\n"
            "    if (item == \"a\") { total = total + 1; }\n"
            "    if (item == \"bb\") { total = total + 2; }\n"
            "    if (item == \"ccc\") { total = total + 3; }\n"
            "}\n"
            "for (var item in xs) {\n"
            "    if (item == \"a\") { total = total + 10; }\n"
            "    if (item == \"bb\") { total = total + 20; }\n"
            "    if (item == \"ccc\") { total = total + 30; }\n"
            "}\n"
            "return total;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_fixed_array_managed_foreach_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(66, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 嵌套遍历同一托管数组，防止内外迭代器共享游标。 */
static void test_container_fixed_array_runtime_supports_nested_independent_managed_iterators(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Fixed Array Supports Nested Independent Managed Iterators";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "var xs: string[3] = [\"a\", \"bb\", \"ccc\"];\n"
            "var total = 0;\n"
            "for (var left in xs) {\n"
            "    for (var right in xs) {\n"
            "        if (left == \"a\") { total = total + 1; }\n"
            "        if (left == \"bb\") { total = total + 2; }\n"
            "        if (left == \"ccc\") { total = total + 3; }\n"
            "        if (right == \"a\") { total = total + 10; }\n"
            "        if (right == \"bb\") { total = total + 20; }\n"
            "        if (right == \"ccc\") { total = total + 30; }\n"
            "    }\n"
            "}\n"
            "return total;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_fixed_array_nested_managed_foreach_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(198, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 数值数组跨辅助函数调用，防止临时值或栈位置改变元素。 */
static void test_container_fixed_array_runtime_preserves_numeric_items_across_helper_calls(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Fixed Array Foreach Preserves Numeric Items Across Helper Calls";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "fn labelFor(value: int) {\n"
            "    if (value % 2 == 0) {\n"
            "        return \"even\";\n"
            "    }\n"
            "    return \"odd\";\n"
            "}\n"
            "var xs: int[3] = [1, 2, 3];\n"
            "var total = 0;\n"
            "for (var item in xs) {\n"
            "    var label = labelFor(item);\n"
            "    if (label == \"even\") {\n"
            "        total = total + 10;\n"
            "    }\n"
            "    total = total + item;\n"
            "}\n"
            "return total;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_fixed_array_helper_call_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(16, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 容量增长与结构相等联测，防止扩容时丢失比较所需的元素。 */
static void test_container_array_runtime_supports_capacity_growth_and_structural_equality(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Supports Capacity Growth And Structural Equality";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "var xs = new container.Array<Pair<int, string>>(1);\n"
            "xs.add(new container.Pair<int, string>(2, \"b\"));\n"
            "xs.insert(0, new container.Pair<int, string>(1, \"a\"));\n"
            "xs.insert(2, new container.Pair<int, string>(3, \"c\"));\n"
            "xs.removeAt(1);\n"
            "var total = xs.length + xs.capacity + xs.indexOf(new container.Pair<int, string>(3, \"c\"));\n"
            "if (xs.contains(new container.Pair<int, string>(3, \"c\"))) {\n"
            "    total = total + 10;\n"
            "}\n"
            "return total;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_runtime_semantics_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(17, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 直接执行构造器后检查隐藏 items 缓存，覆盖绕过源码预热的入口。 */
static void test_container_array_runtime_constructor_populates_hidden_items_cache_for_direct_execution(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Constructor Populates Hidden Items Cache For Direct Execution";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "return new container.Array<int>(2);\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_hidden_items_cache_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    TEST_ASSERT_NOT_NULL_MESSAGE(arrayObject->cachedHiddenItemsPair,
                                 "direct constructor execution must cache the hidden items pair");
    TEST_ASSERT_NOT_NULL_MESSAGE(arrayObject->cachedHiddenItemsObject,
                                 "direct constructor execution must cache the hidden items array");
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_ARRAY, arrayObject->cachedHiddenItemsObject->internalType);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 类型化 add/set 应保留整数原始存储，避免提前装箱改变布局。 */
static void test_container_array_runtime_tracks_raw_int_storage_for_typed_add_and_set(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Tracks Raw Int Storage For Typed Add And Set";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    SZrTypeValue key;
    const SZrTypeValue *materializedValue;
    SZrHashKeyValuePair *secondPair;
    SZrHashKeyValuePair *thirdPair;
    SZrTypeValue nullValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.add(2);\n"
            "xs[1] = 7;\n"
            "xs.add(9);\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_raw_int_storage_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64(3, (UNITY_UINT64)itemsObject->superArrayRawIntLength);
    TEST_ASSERT_TRUE(itemsObject->superArrayRawIntCapacity >= 3);
    TEST_ASSERT_EQUAL_INT64(1, itemsObject->superArrayRawIntData[0]);
    TEST_ASSERT_EQUAL_INT64(7, itemsObject->superArrayRawIntData[1]);
    TEST_ASSERT_EQUAL_INT64(9, itemsObject->superArrayRawIntData[2]);

    ZrCore_Value_InitAsInt(state, &key, 1);
    materializedValue = ZrCore_Object_GetValue(state, itemsObject, &key);
    TEST_ASSERT_NOT_NULL(materializedValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(materializedValue->type));
    TEST_ASSERT_EQUAL_INT64(7, materializedValue->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(3, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    secondPair = itemsObject->nodeMap.buckets[1];
    TEST_ASSERT_NOT_NULL(secondPair);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(secondPair->value.type));
    TEST_ASSERT_EQUAL_INT64(7, secondPair->value.value.nativeObject.nativeInt64);
    thirdPair = itemsObject->nodeMap.buckets[2];
    TEST_ASSERT_NOT_NULL(thirdPair);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(thirdPair->value.type));
    TEST_ASSERT_EQUAL_INT64(9, thirdPair->value.value.nativeObject.nativeInt64);

    ZrCore_Value_InitAsInt(state, &key, 0);
    ZrCore_Value_ResetAsNull(&nullValue);
    ZrCore_Object_SetValue(state, itemsObject, &key, &nullValue);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NULL(itemsObject->superArrayRawIntData);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 遍历整数数组后检查原始存储仍在，防止迭代器读路径改变表示。 */
static void test_container_array_runtime_iterator_preserves_raw_int_storage(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Iterator Preserves Raw Int Storage";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.add(2);\n"
            "xs.add(3);\n"
            "xs[1] = 7;\n"
            "if (!xs.contains(7) || xs.contains(2) || xs.indexOf(7) != 1) {\n"
            "    return null;\n"
            "}\n"
            "var sum = 0;\n"
            "for (var x in xs) {\n"
            "    sum = sum + x;\n"
            "}\n"
            "xs.add(sum);\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_raw_int_iterator_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(4, (UNITY_UINT64)itemsObject->superArrayRawIntLength);
    TEST_ASSERT_EQUAL_INT64(1, itemsObject->superArrayRawIntData[0]);
    TEST_ASSERT_EQUAL_INT64(7, itemsObject->superArrayRawIntData[1]);
    TEST_ASSERT_EQUAL_INT64(3, itemsObject->superArrayRawIntData[2]);
    TEST_ASSERT_EQUAL_INT64(11, itemsObject->superArrayRawIntData[3]);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 删除原始整数后再走通用读取，覆盖索引移动与惰性物化顺序。 */
static void test_container_array_runtime_raw_int_remove_at_materializes_on_generic_read(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Raw Int RemoveAt Materializes On Generic Read";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    SZrTypeValue key;
    const SZrTypeValue *materializedValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.add(2);\n"
            "xs.add(3);\n"
            "xs.add(4);\n"
            "xs[1] = 20;\n"
            "xs.removeAt(2);\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_raw_int_remove_at_materialization_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64(3, (UNITY_UINT64)itemsObject->superArrayRawIntLength);
    TEST_ASSERT_EQUAL_INT64(1, itemsObject->superArrayRawIntData[0]);
    TEST_ASSERT_EQUAL_INT64(20, itemsObject->superArrayRawIntData[1]);
    TEST_ASSERT_EQUAL_INT64(4, itemsObject->superArrayRawIntData[2]);

    ZrCore_Value_InitAsInt(state, &key, 1);
    materializedValue = ZrCore_Object_GetValue(state, itemsObject, &key);
    TEST_ASSERT_NOT_NULL(materializedValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(materializedValue->type));
    TEST_ASSERT_EQUAL_INT64(20, materializedValue->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(3, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(itemsObject->nodeMap.buckets[1]->value.type));
    TEST_ASSERT_EQUAL_INT64(20, itemsObject->nodeMap.buckets[1]->value.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(itemsObject->nodeMap.buckets[2]->value.type));
    TEST_ASSERT_EQUAL_INT64(4, itemsObject->nodeMap.buckets[2]->value.value.nativeObject.nativeInt64);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 插入原始整数后再走通用读取，覆盖位移与惰性物化顺序。 */
static void test_container_array_runtime_raw_int_insert_materializes_on_generic_read(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Raw Int Insert Materializes On Generic Read";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    SZrTypeValue key;
    const SZrTypeValue *materializedValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.add(2);\n"
            "xs.add(3);\n"
            "xs.add(4);\n"
            "xs[2] = 30;\n"
            "xs.insert(1, 9);\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_raw_int_insert_materialization_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64(5, (UNITY_UINT64)itemsObject->superArrayRawIntLength);
    TEST_ASSERT_EQUAL_INT64(1, itemsObject->superArrayRawIntData[0]);
    TEST_ASSERT_EQUAL_INT64(9, itemsObject->superArrayRawIntData[1]);
    TEST_ASSERT_EQUAL_INT64(2, itemsObject->superArrayRawIntData[2]);
    TEST_ASSERT_EQUAL_INT64(30, itemsObject->superArrayRawIntData[3]);
    TEST_ASSERT_EQUAL_INT64(4, itemsObject->superArrayRawIntData[4]);

    ZrCore_Value_InitAsInt(state, &key, 3);
    materializedValue = ZrCore_Object_GetValue(state, itemsObject, &key);
    TEST_ASSERT_NOT_NULL(materializedValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(materializedValue->type));
    TEST_ASSERT_EQUAL_INT64(30, materializedValue->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(5, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(itemsObject->nodeMap.buckets[3]->value.type));
    TEST_ASSERT_EQUAL_INT64(30, itemsObject->nodeMap.buckets[3]->value.value.nativeObject.nativeInt64);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 清空后再次写入，防止重用原始整数存储时残留旧值。 */
static void test_container_array_runtime_raw_int_clear_reuses_storage(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Raw Int Clear Reuses Storage";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.add(2);\n"
            "xs[1] = 7;\n"
            "xs.clear();\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_raw_int_clear_reuse_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, itemsObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(itemsObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->superArrayRawIntLength);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)itemsObject->nodeMap.pairPoolUsed);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 批量写入前后核对已有前缀，防止 helper 扩容覆盖旧项。 */
static void test_container_array_runtime_bulk_super_array_helpers_preserve_existing_prefixes(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Bulk Super Array Helpers Preserve Existing Prefixes";
    SZrState *state;
    SZrFunction *factoryFunction;
    ZrLibTempValueRoot roots[4];
    SZrTypeValueOnStack receiverSlots[4];
    SZrTypeValue *receivers[4];
    const char *source =
            "let container = import(\"zr.container\");\n"
            "return new container.Array<int>();\n";

    TEST_START(summary);
    timer.startTime = clock();
    memset(roots, 0, sizeof(roots));
    memset(receiverSlots, 0, sizeof(receiverSlots));
    memset(receivers, 0, sizeof(receivers));

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    factoryFunction = compile_test_script(state, "container_array_super_array_helper_factory.zr", source);
    TEST_ASSERT_NOT_NULL(factoryFunction);

    for (TZrSize index = 0; index < 4; index++) {
        TEST_ASSERT_TRUE(execute_array_factory_and_root(state, factoryFunction, &roots[index]));
        receivers[index] = ZrLib_TempValueRoot_Value(&roots[index]);
        TEST_ASSERT_NOT_NULL(receivers[index]);
        TEST_ASSERT_TRUE(receivers[index]->type == ZR_VALUE_TYPE_OBJECT || receivers[index]->type == ZR_VALUE_TYPE_ARRAY);
        receiverSlots[index].value = *receivers[index];
        receiverSlots[index].toBeClosedValueOffset = 0;
    }

    super_array_add_int_expect_ok(state, receivers[0], 10);
    super_array_add_int_expect_ok(state, receivers[1], 20);
    super_array_add_int_expect_ok(state, receivers[1], 21);
    super_array_add_int_expect_ok(state, receivers[2], 30);
    super_array_add_int_expect_ok(state, receivers[2], 31);
    super_array_add_int_expect_ok(state, receivers[2], 32);
    super_array_add_int_expect_ok(state, receivers[3], 40);
    super_array_add_int_expect_ok(state, receivers[3], 41);
    super_array_add_int_expect_ok(state, receivers[3], 42);
    super_array_add_int_expect_ok(state, receivers[3], 43);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[0], 4);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[1], 4);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[2], 4);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[3], 4);

    TEST_ASSERT_TRUE(
            ZrCore_Object_SuperArrayFillInt4ConstAssumeFast(state, receiverSlots, 3, 7));

    assert_super_array_length_equals(state, receivers[0], 4);
    assert_super_array_length_equals(state, receivers[1], 5);
    assert_super_array_length_equals(state, receivers[2], 6);
    assert_super_array_length_equals(state, receivers[3], 7);
    assert_super_array_int_equals(state, receivers[0], 0, 10);
    assert_super_array_int_equals(state, receivers[0], 3, 7);
    assert_super_array_int_equals(state, receivers[1], 0, 20);
    assert_super_array_int_equals(state, receivers[1], 1, 21);
    assert_super_array_int_equals(state, receivers[1], 4, 7);
    assert_super_array_int_equals(state, receivers[2], 2, 32);
    assert_super_array_int_equals(state, receivers[2], 5, 7);
    assert_super_array_int_equals(state, receivers[3], 3, 43);
    assert_super_array_int_equals(state, receivers[3], 6, 7);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[0], 4);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[1], 8);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[2], 8);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[3], 8);

    super_array_add_int_expect_ok(state, receivers[0], 9);
    super_array_add_int_expect_ok(state, receivers[1], 9);
    super_array_add_int_expect_ok(state, receivers[2], 9);
    super_array_add_int_expect_ok(state, receivers[3], 9);

    assert_super_array_length_equals(state, receivers[0], 5);
    assert_super_array_length_equals(state, receivers[1], 6);
    assert_super_array_length_equals(state, receivers[2], 7);
    assert_super_array_length_equals(state, receivers[3], 8);
    assert_super_array_int_equals(state, receivers[0], 4, 9);
    assert_super_array_int_equals(state, receivers[1], 5, 9);
    assert_super_array_int_equals(state, receivers[2], 6, 9);
    assert_super_array_int_equals(state, receivers[3], 7, 9);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[0], 8);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[1], 8);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[2], 8);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[3], 8);

    for (TZrInt32 index = 3; index >= 0; index--) {
        ZrLib_TempValueRoot_End(&roots[index]);
    }
    ZrCore_Function_Free(state, factoryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 批量填充后核对桶容量与缓存容量，防止元数据超前于实际存储。 */
static void test_container_array_runtime_bulk_super_array_fill_keeps_dense_bucket_capacity_aligned_with_cached_capacity(
        void) {
    SZrTestTimer timer = {0};
    const char *summary =
            "Container Runtime - Bulk Super Array Fill Keeps Dense Bucket Capacity Aligned With Cached Capacity";
    SZrState *state;
    SZrFunction *factoryFunction;
    ZrLibTempValueRoot roots[4];
    SZrTypeValueOnStack receiverSlots[4];
    SZrTypeValue *receivers[4];
    const char *source =
            "let container = import(\"zr.container\");\n"
            "return new container.Array<int>();\n";

    TEST_START(summary);
    timer.startTime = clock();
    memset(roots, 0, sizeof(roots));
    memset(receiverSlots, 0, sizeof(receiverSlots));
    memset(receivers, 0, sizeof(receivers));

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    factoryFunction = compile_test_script(state, "container_array_super_array_fill_capacity_factory.zr", source);
    TEST_ASSERT_NOT_NULL(factoryFunction);

    for (TZrSize index = 0; index < 4; index++) {
        TEST_ASSERT_TRUE(execute_array_factory_and_root(state, factoryFunction, &roots[index]));
        receivers[index] = ZrLib_TempValueRoot_Value(&roots[index]);
        TEST_ASSERT_NOT_NULL(receivers[index]);
        TEST_ASSERT_TRUE(receivers[index]->type == ZR_VALUE_TYPE_OBJECT || receivers[index]->type == ZR_VALUE_TYPE_ARRAY);
        receiverSlots[index].value = *receivers[index];
        receiverSlots[index].toBeClosedValueOffset = 0;
    }

    TEST_ASSERT_TRUE(ZrCore_Object_SuperArrayFillInt4ConstAssumeFast(state, receiverSlots, 8, 5));

    for (TZrSize index = 0; index < 4; index++) {
        assert_super_array_length_equals(state, receivers[index], 8);
        assert_super_array_dense_bucket_capacity_equals(state, receivers[index], 8);
    }

    for (TZrInt32 index = 3; index >= 0; index--) {
        ZrLib_TempValueRoot_End(&roots[index]);
    }
    ZrCore_Function_Free(state, factoryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 先满足条目池长度再增长桶容量，覆盖两种容量不同步的边界。 */
static void test_container_array_runtime_bulk_super_array_fill_grows_pair_pool_to_length_before_bucket_capacity(void) {
    SZrTestTimer timer = {0};
    const char *summary =
            "Container Runtime - Bulk Super Array Fill Grows Pair Pool To Length Before Bucket Capacity";
    SZrState *state;
    SZrFunction *factoryFunction;
    ZrLibTempValueRoot roots[4];
    SZrTypeValueOnStack receiverSlots[4];
    SZrTypeValue *receivers[4];
    const char *source =
            "let container = import(\"zr.container\");\n"
            "return new container.Array<int>();\n";

    TEST_START(summary);
    timer.startTime = clock();
    memset(roots, 0, sizeof(roots));
    memset(receiverSlots, 0, sizeof(receiverSlots));
    memset(receivers, 0, sizeof(receivers));

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    factoryFunction = compile_test_script(state, "container_array_pair_pool_capacity_factory.zr", source);
    TEST_ASSERT_NOT_NULL(factoryFunction);

    for (TZrSize index = 0; index < 4; index++) {
        TEST_ASSERT_TRUE(execute_array_factory_and_root(state, factoryFunction, &roots[index]));
        receivers[index] = ZrLib_TempValueRoot_Value(&roots[index]);
        TEST_ASSERT_NOT_NULL(receivers[index]);
        receiverSlots[index].value = *receivers[index];
        receiverSlots[index].toBeClosedValueOffset = 0;
    }

    /* 长度尚未到桶容量时仍须先补足 Pair 池，后续 add 才能安全复用槽。 */
    TEST_ASSERT_TRUE(ZrCore_Object_SuperArrayFillInt4ConstAssumeFast(state, receiverSlots, 6, 5));
    assert_super_array_length_equals(state, receivers[0], 6);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[0], 8);
    assert_super_array_pair_pool_capacity_equals(state, receivers[0], 8);

    super_array_add_int_expect_ok(state, receivers[0], 9);
    assert_super_array_length_equals(state, receivers[0], 7);
    assert_super_array_dense_bucket_capacity_equals(state, receivers[0], 8);
    assert_super_array_pair_pool_capacity_equals(state, receivers[0], 8);
    assert_super_array_int_equals(state, receivers[0], 6, 9);

    for (TZrInt32 index = 3; index >= 0; index--) {
        ZrLib_TempValueRoot_End(&roots[index]);
    }
    ZrCore_Function_Free(state, factoryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 清空应保留容量，且越界读取必须报告异常。 */
static void test_container_array_runtime_clear_preserves_capacity_and_resets_length(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Clear Preserves Capacity And Resets Length";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>(2);\n"
            "var before = 0;\n"
            "xs.add(10);\n"
            "xs.add(20);\n"
            "xs.add(30);\n"
            "before = xs.capacity;\n"
            "xs.clear();\n"
            "if (xs.length != 0) { return -1; }\n"
            "return before * 10 + xs.capacity;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_clear_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(44, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 对象负载经索引写入再读回，防止类型化 setter 丢失 GC 对象。 */
static void test_container_array_runtime_set_item_preserves_object_payloads(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Set Item Preserves Object Payloads";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Array, Pair} = import(\"zr.container\");\n"
            "var xs = new container.Array<Pair<int, string>>();\n"
            "xs.add(new container.Pair<int, string>(1, \"a\"));\n"
            "xs.add(new container.Pair<int, string>(2, \"b\"));\n"
            "xs[0] = new container.Pair<int, string>(5, \"e\");\n"
            "var head: Pair<int, string> = xs[0];\n"
            "var tail: Pair<int, string> = xs[1];\n"
            "return xs.length * 100 + <int> head.first * 10 + <int> tail.first;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_set_item_object_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(252, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 负号表达式经源码构造器参数进入原生边界，防止解析与参数传递失配。 */
static void test_container_array_runtime_accepts_unary_negation_in_constructor_arguments(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Accepts Unary Negation In Constructor Arguments";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>(2 + -1);\n"
            "return xs.capacity;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_unary_ctor_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 负容量在构造入口被拒绝，防止转为巨大无符号分配。 */
static void test_container_array_runtime_rejects_negative_capacity(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Rejects Negative Capacity";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue result;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "new container.Array<int>(-1);\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_negative_capacity_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_FALSE(ZrTests_Runtime_Function_Execute(state, entryFunction, &result));

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Runtime normalization must also handle a negative writable capacity field. */
static void test_container_array_runtime_normalizes_negative_capacity_before_append(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Normalizes Negative Capacity Before Append";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.capacity = -1;\n"
            "xs.add(7);\n"
            "return xs.capacity * 100 + xs.length * 10 + xs[0];\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_negative_public_capacity_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(417, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 越界及非法索引须走显式失败路径，防止损坏数组存储。 */
static void test_container_array_runtime_rejects_invalid_indexes(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Rejects Invalid Indexes";
    SZrState *state;
    SZrFunction *insertFunction;
    SZrFunction *setFunction;
    SZrFunction *removeFunction;
    SZrFunction *clearedReadFunction;
    SZrTypeValue result;
    const char *insertSource =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs.insert(2, 5);\n";
    const char *setSource =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1);\n"
            "xs[1] = 5;\n";
    const char *removeSource =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.removeAt(0);\n";

    const char *clearedReadSource =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<int>();\n"
            "xs.add(1); xs.clear(); return xs[0];\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    insertFunction = compile_test_script(state, "container_array_insert_oob_runtime_test.zr", insertSource);
    setFunction = compile_test_script(state, "container_array_set_oob_runtime_test.zr", setSource);
    removeFunction = compile_test_script(state, "container_array_remove_oob_runtime_test.zr", removeSource);
    TEST_ASSERT_NOT_NULL(insertFunction);
    TEST_ASSERT_NOT_NULL(setFunction);
    TEST_ASSERT_NOT_NULL(removeFunction);
    clearedReadFunction = compile_test_script(state, "container_array_cleared_read_runtime_test.zr", clearedReadSource);
    TEST_ASSERT_NOT_NULL(clearedReadFunction);

    TEST_ASSERT_FALSE(ZrTests_Runtime_Function_Execute(state, insertFunction, &result));
    TEST_ASSERT_FALSE(ZrTests_Runtime_Function_Execute(state, setFunction, &result));
    TEST_ASSERT_FALSE(ZrTests_Runtime_Function_Execute(state, removeFunction, &result));
    TEST_ASSERT_FALSE(ZrTests_Runtime_Function_Execute(state, clearedReadFunction, &result));

    ZrCore_Function_Free(state, insertFunction);
    ZrCore_Function_Free(state, setFunction);
    ZrCore_Function_Free(state, removeFunction);
    ZrCore_Function_Free(state, clearedReadFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Pair 键的哈希与覆写一并检查，防止相等键重复插入。 */
static void test_container_map_runtime_supports_pair_keys_and_value_overwrite(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Supports Pair Keys And Value Overwrite";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue rawResult;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "var map = new container.Map<Pair<int, string>, int>();\n"
            "var first = new container.Pair<int, string>(3, \"red\");\n"
            "var same = new container.Pair<int, string>(3, \"red\");\n"
            "map[first] = 4;\n"
            "map[same] = 7;\n"
            "var resolved = map[first];\n"
            "if (resolved == null) { return -100; }\n"
            "if (map.count == null) { return -200; }\n"
            "return resolved + map.count;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_pair_key_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &rawResult));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(rawResult.type));
    result = rawResult.value.nativeObject.nativeInt64;
    TEST_ASSERT_EQUAL_INT64(8, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/*
 * 键的 hashCode/equals 执行 VM 代码时栈会扩容搬移。包装分配器让每次扩容都换新块，
 * 并把旧块清零保留到用例结束，使仍读写旧槽的代码稳定失败；ASan 构建直接走上游 realloc 以报告释放后访问。
 */
#if defined(__SANITIZE_ADDRESS__)
#define ZR_CONTAINER_TEST_KEEP_RETIRED_STACKS 0
#else
#define ZR_CONTAINER_TEST_KEEP_RETIRED_STACKS 1
#endif

typedef struct ContainerStackMoveProbe {
    FZrAllocator upstream;
    TZrSize moveCount;
    TZrPtr retired[256];
    TZrSize retiredCount;
} ContainerStackMoveProbe;

static ContainerStackMoveProbe g_stackMoveProbe;

static TZrPtr stack_move_probe_allocator(TZrPtr userData,
                                         TZrPtr pointer,
                                         TZrSize originalSize,
                                         TZrSize newSize,
                                         TZrInt64 flag) {
    if (flag == ZR_MEMORY_NATIVE_TYPE_STACK && pointer != ZR_NULL && newSize > originalSize) {
        g_stackMoveProbe.moveCount++;
#if ZR_CONTAINER_TEST_KEEP_RETIRED_STACKS
        if (g_stackMoveProbe.retiredCount < sizeof(g_stackMoveProbe.retired) / sizeof(g_stackMoveProbe.retired[0])) {
            TZrPtr moved = g_stackMoveProbe.upstream(userData, ZR_NULL, 0, newSize, flag);
            if (moved != ZR_NULL) {
                memcpy(moved, pointer, originalSize);
                memset(pointer, 0, originalSize);
                g_stackMoveProbe.retired[g_stackMoveProbe.retiredCount++] = pointer;
            }
            return moved;
        }
#endif
    }
    return g_stackMoveProbe.upstream(userData, pointer, originalSize, newSize, flag);
}

/* 每个新的 depth 都比之前更深，保证紧随其后的那次键回调必定扩容。 */
static const char *const kStackMovingKeySource =
        "let container = import(\"zr.container\");\n"
        "let builtin = import(\"zr.builtin\");\n"
        "fn sink(depth: int): int {\n"
        "    if (depth <= 0) { return 0; }\n"
        "    return 1 + sink(depth - 1);\n"
        "}\n"
        "class Key: builtin.IHashable, builtin.IEquatable<Key> {\n"
        "    pub var id: int = 0;\n"
        "    pub var depth: int = 0;\n"
        "    pub @constructor(id: int, depth: int) {\n"
        "        this.id = id;\n"
        "        this.depth = depth;\n"
        "    }\n"
        "    pub fn hashCode(): int { return this.id + sink(this.depth) - this.depth; }\n"
        "    pub fn equals(other: Key): bool { return this.id == other.id; }\n"
        "}\n"
        "var map = new container.Map<Key, int>();\n";

static void run_stack_moving_key_script(const char *path, const char *body, TZrInt64 expected) {
    char source[4096];
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    TZrBool executed;
    TZrSize moveCount;

    TEST_ASSERT_TRUE(snprintf(source, sizeof(source), "%s%s", kStackMovingKeySource, body) < (int)sizeof(source));
    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);
    entryFunction = compile_test_script(state, path, source);
    TEST_ASSERT_NOT_NULL(entryFunction);

    memset(&g_stackMoveProbe, 0, sizeof(g_stackMoveProbe));
    g_stackMoveProbe.upstream = state->global->upstreamAllocator;
    state->global->upstreamAllocator = stack_move_probe_allocator;
    executed = ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result);
    state->global->upstreamAllocator = g_stackMoveProbe.upstream;
    moveCount = g_stackMoveProbe.moveCount;

    /* 键的方法闭包仍引用入口函数的子函数，只释放宿主根，由全局状态统一回收。 */
    ZrCore_Function_ReleaseHostRoot(state, entryFunction);
    ZrContainerTests_DestroyState(state);
    while (g_stackMoveProbe.retiredCount > 0) {
        free(g_stackMoveProbe.retired[--g_stackMoveProbe.retiredCount]);
    }
    TEST_ASSERT_TRUE(executed);
    TEST_ASSERT_TRUE_MESSAGE(moveCount > 0, "the key callback must grow the VM stack");
    TEST_ASSERT_EQUAL_INT64(expected, result);
}

static void test_container_map_set_item_inserts_after_key_callback_moves_stack(void) {
    run_stack_moving_key_script("container_map_insert_stack_move_test.zr",
                                "map[new Key(1, 40)] = 41;\n"
                                "map[new Key(2, 80)] = 42;\n"
                                "var total = map.count * 1000;\n"
                                "for (var pair in map) { total = total + pair.first.id * 100 + pair.second; }\n"
                                "return total;\n",
                                2383);
}

static void test_container_map_set_item_overwrites_after_key_callback_moves_stack(void) {
    run_stack_moving_key_script("container_map_overwrite_stack_move_test.zr",
                                "map[new Key(1, 0)] = 1;\n"
                                "map[new Key(1, 60)] = 7;\n"
                                "var total = map.count * 1000;\n"
                                "for (var pair in map) { total = total + pair.first.id * 100 + pair.second; }\n"
                                "return total;\n",
                                1107);
}

static void test_container_map_get_item_returns_value_after_key_callback_moves_stack(void) {
    run_stack_moving_key_script("container_map_get_stack_move_test.zr",
                                "map[new Key(1, 0)] = 5;\n"
                                "map[new Key(2, 0)] = 6;\n"
                                "var found = map[new Key(2, 60)];\n"
                                "if (found == null) { return -1; }\n"
                                "var missing = map[new Key(3, 120)];\n"
                                "if (missing != null) { return -2; }\n"
                                "return found;\n",
                                6);
}

static void test_container_map_contains_and_remove_after_key_callback_moves_stack(void) {
    run_stack_moving_key_script("container_map_find_stack_move_test.zr",
                                "map[new Key(1, 0)] = 5;\n"
                                "map[new Key(2, 0)] = 6;\n"
                                "if (!map.containsKey(new Key(2, 60))) { return -1; }\n"
                                "if (map.containsKey(new Key(3, 120))) { return -2; }\n"
                                "if (!map.remove(new Key(1, 180))) { return -3; }\n"
                                "return map.count;\n",
                                1);
}

/* 字符串索引与同名原型方法冲突时，检查键访问优先级。 */
static void test_container_map_runtime_computed_access_beats_prototype_method_names(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Computed Access Beats Prototype Method Names";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "map[\"clear\"] = 7;\n"
            "return map[\"clear\"] + map.count;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_method_collision_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(8, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 迭代 Map 条目时只核对集合内容，避免把哈希桶顺序当作契约。 */
static void test_container_map_runtime_iterator_aggregates_pairs_without_order_assumptions(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Iterator Aggregates Pairs Without Order Assumptions";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "var sum = 0;\n"
            "var seen = 0;\n"
            "map[\"r\"] = 2;\n"
            "map[\"g\"] = 3;\n"
            "map[\"b\"] = 5;\n"
            "for (var entry in map) {\n"
            "    sum = sum + entry.second;\n"
            "    seen = seen + 1;\n"
            "}\n"
            "return sum * 10 + seen;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_iterator_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(103, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 重复索引访问预热条目及 Pair 字段缓存，覆盖热路径。 */
static void test_container_map_runtime_repeated_index_access_primes_entries_and_pair_field_caches(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Repeated Index Access Primes Entries And Pair Field Caches";
    SZrState *state;
    SZrFunction *entryFunction;
    ZrLibTempValueRoot mapRoot;
    SZrTypeValue mapValue;
    SZrObject *mapObject;
    SZrObject *entriesObject;
    SZrObject *entryObject;
    const SZrTypeValue *entrySecondValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "map[\"aa_slot\"] = 7;\n"
            "map[\"aa_slot\"] = map[\"aa_slot\"] + 5;\n"
            "map[\"bb_slot\"] = 3;\n"
            "if (map[\"aa_slot\"] == null) { return null; }\n"
            "return map;\n";

    TEST_START(summary);
    timer.startTime = clock();
    memset(&mapRoot, 0, sizeof(mapRoot));
    ZrCore_Value_ResetAsNull(&mapValue);

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_cache_priming_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_Begin(state, &mapRoot));
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &mapValue));
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_SetValue(&mapRoot, &mapValue));
    TEST_ASSERT_TRUE(mapValue.type == ZR_VALUE_TYPE_OBJECT || mapValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(mapValue.value.object);

    mapObject = ZR_CAST_OBJECT(state, mapValue.value.object);
    TEST_ASSERT_NOT_NULL(mapObject);
    TEST_ASSERT_NOT_NULL_MESSAGE(mapObject->cachedHiddenItemsPair,
                                 "map repeated index access must cache the entries pair");
    TEST_ASSERT_NOT_NULL_MESSAGE(mapObject->cachedHiddenItemsObject,
                                 "map repeated index access must cache the entries array");
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_STRING(mapObject->cachedHiddenItemsPair->key.type));
    TEST_ASSERT_TRUE(ZrContainerTests_StringEqualsCString(ZR_CAST_STRING(state, mapObject->cachedHiddenItemsPair->key.value.object),
                                                          "__zr_entries"));

    entriesObject = mapObject->cachedHiddenItemsObject;
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_ARRAY, entriesObject->internalType);
    TEST_ASSERT_TRUE(ZrContainerTests_GetArrayLength(entriesObject) >= 2u);

    entryObject = ZrContainerTests_FindNamedEntryInArray(state, entriesObject, "first", "aa_slot");
    TEST_ASSERT_NOT_NULL(entryObject);
    TEST_ASSERT_NOT_NULL_MESSAGE(entryObject->cachedLengthPair,
                                 "entry pair access must cache the first-field pair");
    TEST_ASSERT_NOT_NULL_MESSAGE(entryObject->cachedCapacityPair,
                                 "entry pair access must cache the second-field pair");
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_STRING(entryObject->cachedLengthPair->key.type));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_STRING(entryObject->cachedCapacityPair->key.type));
    TEST_ASSERT_TRUE(ZrContainerTests_StringEqualsCString(ZR_CAST_STRING(state, entryObject->cachedLengthPair->key.value.object),
                                                          "first"));
    TEST_ASSERT_TRUE(ZrContainerTests_StringEqualsCString(ZR_CAST_STRING(state, entryObject->cachedCapacityPair->key.value.object),
                                                          "second"));

    entrySecondValue = ZrContainerTests_GetObjectFieldValue(state, entryObject, "second");
    TEST_ASSERT_NOT_NULL(entrySecondValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(entrySecondValue->type));
    TEST_ASSERT_EQUAL_INT64(12, entrySecondValue->value.nativeObject.nativeInt64);

    ZrLib_TempValueRoot_End(&mapRoot);
    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 条目增长后重新查找，防止热缓存指向旧槽位。 */
static void test_container_map_runtime_repeated_index_access_invalidates_hot_lookup_after_entry_growth(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Repeated Index Access Invalidates Hot Lookup After Entry Growth";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "map[\"aa_slot\"] = 7;\n"
            "map[\"bb_slot\"] = 3;\n"
            "var warm1 = map[\"aa_slot\"];\n"
            "var warm2 = map[\"aa_slot\"];\n"
            "map[\"cc_slot\"] = 11;\n"
            "var afterGrowth = map[\"aa_slot\"];\n"
            "map[\"aa_slot\"] = afterGrowth + map[\"cc_slot\"];\n"
            "var finalValue = map[\"aa_slot\"];\n"
            "return warm1 * 1000 + warm2 * 100 + afterGrowth * 10 + finalValue;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_cache_growth_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(7788, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

static void test_container_map_runtime_invalidates_hot_lookup_after_tail_removal(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Tail Removal Invalidates Cached Entry";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "let key = \"tail\";\n"
            "map[\"first\"] = 3;\n"
            "map[key] = 7;\n"
            "if (map[key] != 7 || !map.remove(key)) { return 1; }\n"
            "if (map.containsKey(key)) { return 2; }\n"
            "if (map[key] != null) { return 3; }\n"
            "if (map.remove(key) || map.count != 1) { return 4; }\n"
            "if (map[\"first\"] != 3) { return 5; }\n"
            "map[key] = 11;\n"
            "if (map.count != 2 || map[key] != 11) { return 6; }\n"
            "if (!map.remove(key) || map[key] != null) { return 7; }\n"
            "if (!map.remove(\"first\") || map.containsKey(\"first\")) { return 8; }\n"
            "return map.count;\n";

    TEST_START(summary);
    timer.startTime = clock();
    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);
    entryFunction = compile_test_script(state, "container_map_cache_remove_tail.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(0, result);
    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);
    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 多键拼接循环反复查改，覆盖临时字符串键的哈希与生存期。 */
static void test_container_map_runtime_four_key_concat_cycle_preserves_values(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Four Key Concat Cycle Preserves Values";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "fn labelFor(slot: int): string {\n"
            "    var normalized = slot % 4;\n"
            "    if (normalized == 0) { return \"aa\"; }\n"
            "    if (normalized == 1) { return \"bb\"; }\n"
            "    if (normalized == 2) { return \"cc\"; }\n"
            "    return \"dd\";\n"
            "}\n"
            "var map = new container.Map<string, int>();\n"
            "var total = 0;\n"
            "var index = 0;\n"
            "while (index <= 7) {\n"
            "    var key = labelFor(index) + \"_slot\";\n"
            "    var current = map[key];\n"
            "    if (current == null) { current = 0; }\n"
            "    map[key] = current + index + 1;\n"
            "    total = total + map[key];\n"
            "    index = index + 1;\n"
            "}\n"
            "return total + map[\"aa_slot\"] + map[\"bb_slot\"] + map[\"cc_slot\"] + map[\"dd_slot\"];\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_four_key_concat_cycle_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(82, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 稳定拼接键反复命中，防止热路径额外验证条目槽。 */
static void test_container_map_runtime_stable_concat_keys_avoid_entry_slot_validation_on_hot_lookup(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Stable Concat Keys Avoid Entry Slot Validation On Hot Lookup";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    ZrVmLibContainerDebugHotMapLookupStats stats;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "fn labelFor(slot: int): string {\n"
            "    var normalized = slot % 4;\n"
            "    if (normalized == 0) { return \"aa\"; }\n"
            "    if (normalized == 1) { return \"bb\"; }\n"
            "    if (normalized == 2) { return \"cc\"; }\n"
            "    return \"dd\";\n"
            "}\n"
            "var map = new container.Map<string, int>();\n"
            "map[\"aa_slot\"] = 1;\n"
            "map[\"bb_slot\"] = 2;\n"
            "map[\"cc_slot\"] = 3;\n"
            "map[\"dd_slot\"] = 4;\n"
            "var total = 0;\n"
            "var index = 0;\n"
            "while (index <= 31) {\n"
            "    var key = labelFor(index) + \"_slot\";\n"
            "    var value = map[key];\n"
            "    if (value != null) { total = total + value; }\n"
            "    index = index + 1;\n"
            "}\n"
            "return total;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_hot_lookup_member_version_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);

    ZrVmLibContainer_Debug_ResetHotMapLookupStats();
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(80, result);

    stats = ZrVmLibContainer_Debug_GetHotMapLookupStats();
#if defined(ZR_DEBUG)
    TEST_ASSERT_GREATER_THAN_UINT32(0u, (TZrUInt32)stats.hotHitCount);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, (TZrUInt32)stats.memberVersionHitCount);
#else
    TEST_ASSERT_EQUAL_UINT64(0u, stats.hotHitCount);
    TEST_ASSERT_EQUAL_UINT64(0u, stats.memberVersionHitCount);
#endif
    TEST_ASSERT_EQUAL_UINT64(0u, stats.entryValidationReadCount);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 清空 Map 后复用条目存储，防止旧键或旧值再现。 */
static void test_container_map_runtime_clear_reuses_entries_storage(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Map Clear Reuses Entries Storage";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *mapObject;
    const SZrTypeValue *entriesValue;
    SZrObject *entriesObject;
    const SZrTypeValue *countValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var map = new container.Map<string, int>();\n"
            "map[\"k0\"] = 0;\n"
            "map[\"k1\"] = 1;\n"
            "map[\"k2\"] = 2;\n"
            "map[\"k3\"] = 3;\n"
            "map[\"k4\"] = 4;\n"
            "map[\"k5\"] = 5;\n"
            "map[\"k6\"] = 6;\n"
            "map[\"k7\"] = 7;\n"
            "map.clear();\n"
            "if (map.count != 0 || map[\"k3\"] != null || map.containsKey(\"k5\")) {\n"
            "    return null;\n"
            "}\n"
            "return map;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_map_clear_reuse_entries_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    mapObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(mapObject);
    entriesValue = ZrContainerTests_GetObjectFieldValue(state, mapObject, "__zr_entries");
    TEST_ASSERT_NOT_NULL(entriesValue);
    TEST_ASSERT_TRUE(entriesValue->type == ZR_VALUE_TYPE_OBJECT || entriesValue->type == ZR_VALUE_TYPE_ARRAY);
    entriesObject = ZR_CAST_OBJECT(state, entriesValue->value.object);
    TEST_ASSERT_NOT_NULL(entriesObject);
    TEST_ASSERT_EQUAL_PTR(entriesObject, mapObject->cachedHiddenItemsObject);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)ZrContainerTests_GetArrayLength(entriesObject));
    TEST_ASSERT_GREATER_THAN_UINT64(0, (UNITY_UINT64)entriesObject->nodeMap.capacity);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)entriesObject->nodeMap.pairPoolUsed);

    countValue = ZrContainerTests_GetObjectFieldValue(state, mapObject, "count");
    TEST_ASSERT_NOT_NULL(countValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(countValue->type));
    TEST_ASSERT_EQUAL_INT64(0, countValue->value.nativeObject.nativeInt64);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Pair 值集合检查结构相等下的去重，而非对象地址去重。 */
static void test_container_set_runtime_enforces_pair_uniqueness(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Set Enforces Pair Uniqueness";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "var values = new container.Set<Pair<int, string>>();\n"
            "var score = 0;\n"
            "if (values.add(new container.Pair<int, string>(1, \"a\"))) { score = score + 10; }\n"
            "if (!values.add(new container.Pair<int, string>(1, \"a\"))) { score = score + 20; }\n"
            "if (values.add(new container.Pair<int, string>(2, \"b\"))) { score = score + 30; }\n"
            "for (var item in values) {\n"
            "    score = score + item.first;\n"
            "}\n"
            "return values.count * 100 + score;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_set_pair_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(263, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 清空 Set 后重用条目存储，防止成员资格缓存残留。 */
static void test_container_set_runtime_clear_reuses_entries_storage(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Set Clear Reuses Entries Storage";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *setObject;
    const SZrTypeValue *entriesValue;
    SZrObject *entriesObject;
    const SZrTypeValue *countValue;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var values = new container.Set<int>();\n"
            "values.add(0);\n"
            "values.add(1);\n"
            "values.add(2);\n"
            "values.add(3);\n"
            "values.add(4);\n"
            "values.add(5);\n"
            "values.add(6);\n"
            "values.add(7);\n"
            "values.clear();\n"
            "if (values.count != 0 || values.contains(3)) {\n"
            "    return null;\n"
            "}\n"
            "return values;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_set_clear_reuse_entries_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    setObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(setObject);
    entriesValue = ZrContainerTests_GetObjectFieldValue(state, setObject, "__zr_entries");
    TEST_ASSERT_NOT_NULL(entriesValue);
    TEST_ASSERT_TRUE(entriesValue->type == ZR_VALUE_TYPE_OBJECT || entriesValue->type == ZR_VALUE_TYPE_ARRAY);
    entriesObject = ZR_CAST_OBJECT(state, entriesValue->value.object);
    TEST_ASSERT_NOT_NULL(entriesObject);
    TEST_ASSERT_EQUAL_PTR(entriesObject, setObject->cachedHiddenItemsObject);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)ZrContainerTests_GetArrayLength(entriesObject));
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)entriesObject->nodeMap.pairPoolCapacity);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)entriesObject->nodeMap.pairPoolUsed);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, entriesObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(entriesObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)entriesObject->superArrayRawIntLength);
    TEST_ASSERT_GREATER_THAN_UINT64(0, (UNITY_UINT64)entriesObject->superArrayRawIntCapacity);

    countValue = ZrContainerTests_GetObjectFieldValue(state, setObject, "count");
    TEST_ASSERT_NOT_NULL(countValue);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(countValue->type));
    TEST_ASSERT_EQUAL_INT64(0, countValue->value.nativeObject.nativeInt64);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 原始整数的 contains/remove 应读取当前存储，避免陈旧缓存。 */
static void test_container_set_runtime_raw_int_contains_and_remove_use_current_storage(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Set Raw Int Contains And Remove Use Current Storage";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *setObject;
    SZrObject *entriesObject;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var values = new container.Set<int>();\n"
            "values.add(1);\n"
            "values.add(2);\n"
            "values.add(3);\n"
            "var has2 = values.contains(2);\n"
            "var has9 = values.contains(9);\n"
            "var removed = values.remove(2);\n"
            "var has2After = values.contains(2);\n"
            "if (!has2 || has9 || !removed || has2After || values.count != 2) {\n"
            "    return null;\n"
            "}\n"
            "return values;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_set_raw_int_find_remove_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    setObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(setObject);
    entriesObject = setObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(entriesObject);
    TEST_ASSERT_EQUAL_INT(ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL, entriesObject->superArrayStorageMode);
    TEST_ASSERT_NOT_NULL(entriesObject->superArrayRawIntData);
    TEST_ASSERT_EQUAL_UINT64(0, (UNITY_UINT64)entriesObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64(2, (UNITY_UINT64)entriesObject->superArrayRawIntLength);
    TEST_ASSERT_EQUAL_INT64(1, entriesObject->superArrayRawIntData[0]);
    TEST_ASSERT_EQUAL_INT64(3, entriesObject->superArrayRawIntData[1]);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Pair 通过相等和比较入口体现值语义，防止退化为引用语义。 */
static void test_container_pair_runtime_exposes_value_semantics(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Pair Exposes Value Semantics";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var left = new container.Pair<int, string>(1, \"a\");\n"
            "var right = new container.Pair<int, string>(1, \"b\");\n"
            "var same = new container.Pair<int, string>(1, \"a\");\n"
            "var score = 0;\n"
            "if (left.equals(same)) { score = score + 1; }\n"
            "if (left.compareTo(right) < 0) { score = score + 10; }\n"
            "if (left.hashCode() == same.hashCode()) { score = score + 100; }\n"
            "return score;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_pair_runtime_semantics_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(111, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 删除与清空后检查节点脱链，避免返回节点仍指向链表。 */
static void test_container_linked_list_runtime_detaches_removed_and_cleared_nodes(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - LinkedList Detaches Removed And Cleared Nodes";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var list = new container.LinkedList<int>();\n"
            "var first = list.addLast(10);\n"
            "var middle = list.addLast(20);\n"
            "var last = list.addLast(30);\n"
            "var score = 0;\n"
            "if (list.remove(20)) { score = score + 1; }\n"
            "if (middle.next == null) { score = score + 10; }\n"
            "if (middle.previous == null) { score = score + 100; }\n"
            "if (list.first.value == 10) { score = score + 1000; }\n"
            "if (list.last.value == 30) { score = score + 10000; }\n"
            "list.clear();\n"
            "if (first.next == null && first.previous == null && last.next == null && last.previous == null) {\n"
            "    score = score + 100000;\n"
            "}\n"
            "return score + list.count;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_linked_list_detach_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(111111, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 空链表两端删除返回 null，覆盖无节点的原生边界。 */
static void test_container_linked_list_runtime_empty_removals_return_null(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - LinkedList Empty Removals Return Null";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var list = new container.LinkedList<int>();\n"
            "if (list.removeFirst() == null && list.removeLast() == null) {\n"
            "    return 1;\n"
            "}\n"
            "return 0;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_linked_list_empty_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Pair 经类型化函数返回和链表删除，防止内联负载在栈边界丢失。 */
static void test_container_linked_list_runtime_remove_first_preserves_pair_values_across_typed_function_boundary(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - LinkedList RemoveFirst Preserves Pair Values Across Typed Function Boundary";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "fn labelThrough<T>(value: T): T {\n"
            "    return value;\n"
            "}\n"
            "fn numberThrough<T>(value: T): T {\n"
            "    return value;\n"
            "}\n"
            "var queue = new container.LinkedList<Pair<string, int>>();\n"
            "queue.addLast(new container.Pair<string, int>(labelThrough(\"odd_hi\"), numberThrough(3)));\n"
            "if (queue.count != 1) { return -10; }\n"
            "if (queue.first == null) { return -20; }\n"
            "if (queue.first.value == null) { return -30; }\n"
            "var task = queue.removeFirst();\n"
            "if (task == null) { return -1; }\n"
            "if (task.first != \"odd_hi\") { return -2; }\n"
            "if (task.second != 3) { return -3; }\n"
            "return queue.count;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_linked_list_remove_first_pair_typed_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(0, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 全新 VM 中执行 Set 到 Map 转换，排除先前测试预热的影响。 */
static void test_container_set_to_map_runtime_preserves_bucket_values_in_fresh_state(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Set To Map Composite Preserves Bucket Values";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Array, Pair} = import(\"zr.container\");\n"
            "var seen = new container.Set<Pair<int, string>>();\n"
            "seen.add(new container.Pair<int, string>(3, \"odd_hi\"));\n"
            "seen.add(new container.Pair<int, string>(1, \"odd_lo\"));\n"
            "seen.add(new container.Pair<int, string>(2, \"even\"));\n"
            "seen.add(new container.Pair<int, string>(4, \"even\"));\n"
            "var buckets = new container.Map<string, Array<int>>();\n"
            "for (var pair in seen) {\n"
            "    var label = <string> pair.second;\n"
            "    var value = <int> pair.first;\n"
            "    var bucket = buckets[label];\n"
            "    if (bucket == null) {\n"
            "        bucket = new container.Array<int>();\n"
            "        buckets[label] = bucket;\n"
            "    }\n"
            "    bucket.add(value);\n"
            "}\n"
            "var oddLo: Array<int> = buckets[\"odd_lo\"];\n"
            "var oddHi: Array<int> = buckets[\"odd_hi\"];\n"
            "var even: Array<int> = buckets[\"even\"];\n"
            "var total = 0;\n"
            "if (oddLo != null) {\n"
            "    for (var item in oddLo) {\n"
            "        total = total + <int> item;\n"
            "    }\n"
            "}\n"
            "if (oddHi != null) {\n"
            "    for (var item in oddHi) {\n"
            "        total = total + <int> item;\n"
            "    }\n"
            "}\n"
            "if (even != null) {\n"
            "    for (var item in even) {\n"
            "        total = total + <int> item;\n"
            "    }\n"
            "}\n"
            "return total + (oddLo == null ? 0 : oddLo.length) * 100 + (oddHi == null ? 0 : oddHi.length) * 10 + (even == null ? 0 : even.length);\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_set_to_map_composite_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(122, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* Pair 内联构造参数经 Array 原生 add，防止参数物化丢失字段。 */
static void test_container_array_runtime_inline_pair_constructor_argument_preserves_payload(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Inline Pair Constructor Argument Preserves Payload";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "var xs = new container.Array<Pair<int, string>>();\n"
            "xs.add(new container.Pair<int, string>(2, \"even\"));\n"
            "xs.add(new container.Pair<int, string>(4, \"even\"));\n"
            "var first: Pair<int, string> = xs[0];\n"
            "var second: Pair<int, string> = xs[1];\n"
            "var score = 0;\n"
            "if (first.first == 2) {\n"
            "    score = score + 1000;\n"
            "}\n"
            "if (first.second == \"even\") {\n"
            "    score = score + 100;\n"
            "}\n"
            "if (second.first == 4) {\n"
            "    score = score + 10;\n"
            "}\n"
            "if (second.second == \"even\") {\n"
            "    score = score + 1;\n"
            "}\n"
            "return score;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_inline_pair_argument_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(1111, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 全新 VM 中串接多类容器原生调用，覆盖参数栈复用。 */
static void test_container_linked_set_map_runtime_preserves_native_call_arguments_in_fresh_state(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Linked Set Map Composite Preserves Native Call Arguments";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Array, Pair} = import(\"zr.container\");\n"
            "fn labelFor(value: int) {\n"
            "    if (value % 2 == 0) {\n"
            "        return \"even\";\n"
            "    }\n"
            "    if (value > 2) {\n"
            "        return \"odd_hi\";\n"
            "    }\n"
            "    return \"odd_lo\";\n"
            "}\n"
            "var fixedValues: int[6] = [3, 1, 3, 2, 4, 2];\n"
            "var queue = new container.LinkedList<Pair<string, int>>();\n"
            "var seen = new container.Set<Pair<int, string>>();\n"
            "var buckets = new container.Map<string, Array<int>>();\n"
            "for (var item in fixedValues) {\n"
            "    var numeric = <int> item;\n"
            "    queue.addLast(new container.Pair<string, int>(labelFor(numeric), numeric));\n"
            "}\n"
            "while (queue.count > 0) {\n"
            "    var head = queue.first;\n"
            "    var task = head.value;\n"
            "    var next = head.next;\n"
            "    if (next != null) {\n"
            "        next.previous = null;\n"
            "        queue.first = next;\n"
            "    } else {\n"
            "        queue.first = null;\n"
            "        queue.last = null;\n"
            "    }\n"
            "    head.next = null;\n"
            "    head.previous = null;\n"
            "    queue.count = queue.count - 1;\n"
            "    seen.add(new container.Pair<int, string>(<int> task.second, <string> task.first));\n"
            "}\n"
            "for (var pair in seen) {\n"
            "    var label = <string> pair.second;\n"
            "    var value = <int> pair.first;\n"
            "    var bucket = buckets[label];\n"
            "    if (bucket == null) {\n"
            "        bucket = new container.Array<int>();\n"
            "        buckets[label] = bucket;\n"
            "    }\n"
            "    bucket.add(value);\n"
            "}\n"
            "var oddLo: Array<int> = buckets[\"odd_lo\"];\n"
            "var oddHi: Array<int> = buckets[\"odd_hi\"];\n"
            "var even: Array<int> = buckets[\"even\"];\n"
            "var oddLoLen = oddLo == null ? 0 : oddLo.length;\n"
            "var oddHiLen = oddHi == null ? 0 : oddHi.length;\n"
            "var evenLen = even == null ? 0 : even.length;\n"
            "var oddLoSum = 0;\n"
            "var oddHiSum = 0;\n"
            "if (oddLo != null) {\n"
            "    for (var item in oddLo) {\n"
            "        oddLoSum = oddLoSum + <int> item;\n"
            "    }\n"
            "}\n"
            "if (oddHi != null) {\n"
            "    for (var item in oddHi) {\n"
            "        oddHiSum = oddHiSum + <int> item;\n"
            "    }\n"
            "}\n"
            "return seen.count * 100 + oddLoLen * 10 + oddHiLen + evenLen + oddLoSum + oddHiSum;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_linked_set_map_composite_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(417, result);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 同名成员和字符串索引来自参考样例，核对两种访问协议。 */
static void test_reference_object_member_vs_string_index_fixture_separates_member_and_index_contracts(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Object Fixture - Member And String Index Stay Separate";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/object_member_index_construct_target/member_vs_string_index_split.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_member_vs_string_index_split.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_MEMBER)) >= 1 ||
                     count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT)) >= 1);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_BY_INDEX)) >= 1);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SET_BY_INDEX)) >= 1);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(17, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 成员缺失与键缺失具有不同错误语义，避免统一成静默 null。 */
static void test_reference_object_missing_member_vs_missing_key_fixture_preserves_member_error_boundary(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Object Fixture - Missing Member Stays Distinct From Missing Key";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t manifestSize = 0;
    size_t sourceSize = 0;
    char *manifestText;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    manifestText =
            read_reference_file("core_semantics/object_member_index_construct_target/manifest.json", &manifestSize);
    TEST_ASSERT_NOT_NULL(manifestText);
    TEST_ASSERT_TRUE(manifestSize > 0);
    TEST_ASSERT_NOT_NULL(strstr(manifestText, "object-missing-member-vs-missing-key"));

    source = read_reference_file("core_semantics/object_member_index_construct_target/missing_member_vs_missing_key.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_missing_member_vs_missing_key.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode_recursive(entryFunction, ZR_INSTRUCTION_ENUM(GET_MEMBER)) >= 1);
    TEST_ASSERT_TRUE(count_instruction_opcode_recursive(entryFunction, ZR_INSTRUCTION_ENUM(GET_BY_INDEX)) >= 1);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(7, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    free(manifestText);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 普通对象、Array、Map 的索引缺失分别按各自协议检查。 */
static void test_reference_object_array_map_plain_index_fixture_keeps_contract_specific_miss_semantics(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Object Fixture - Array Map Plain Object Keep Index Semantics";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    TZrUInt32 genericGetByIndexCount = 0;
    TZrUInt32 genericSetByIndexCount = 0;
    TZrUInt32 superArrayGetIntCount = 0;
    TZrUInt32 superArraySetIntCount = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/object_member_index_construct_target/array_map_plain_index_split.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_array_map_plain_index_split.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    genericGetByIndexCount = count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_BY_INDEX));
    genericSetByIndexCount = count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SET_BY_INDEX));
    superArrayGetIntCount = count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT)) +
                            count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST));
    superArraySetIntCount = count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT));
    TEST_ASSERT_TRUE(genericGetByIndexCount >= 4);
    TEST_ASSERT_TRUE(genericSetByIndexCount >= 2);
    TEST_ASSERT_TRUE(superArrayGetIntCount >= 2);
    TEST_ASSERT_EQUAL_UINT32(0u, superArraySetIntCount);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(111111, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 属性 getter/setter 与直接字段路径并存时，检查属性协议优先级。 */
static void test_reference_object_property_fixture_prefers_getter_and_setter_contracts(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Object Fixture - Property Getter Setter Keep Contract Precedence";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/object_member_index_construct_target/property_getter_setter_precedence.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_property_getter_setter_precedence.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED)) >= 2);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED)) >= 1);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(4142, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 参考 foreach 样例同时检查执行值与静态迭代指令降级。 */
static void test_reference_protocols_foreach_fixture_lowers_to_iter_contract_opcodes(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Protocol Fixture - Foreach Lowers To Iterator Contracts";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/protocols_iteration_comparable/foreach_contract_lowering.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_foreach_contract_lowering.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_INIT)) >= 1);
    TEST_ASSERT_TRUE(count_static_iterator_move_next_contract_opcodes(entryFunction) >= 1);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_CURRENT)) >= 1);
    TEST_ASSERT_EQUAL_UINT32(0, count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_MEMBER)));
    TEST_ASSERT_EQUAL_UINT32(0, count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(GET_BY_INDEX)));
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(6, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 空迭代器反复遍历时循环体不得执行。 */
static void test_reference_protocols_empty_iterator_fixture_keeps_zero_body_execution_stable(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Protocol Fixture - Empty Iterator Stays Stable";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/protocols_iteration_comparable/empty_iterator_boundary.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_empty_iterator_boundary.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_INIT)) >= 1);
    TEST_ASSERT_TRUE(count_static_iterator_move_next_contract_opcodes(entryFunction) >= 1);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_CURRENT)) >= 1);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(0, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 单元素迭代器每次遍历仅产出一次，覆盖复位路径。 */
static void test_reference_protocols_singleton_iterator_fixture_yields_once_per_pass(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Protocol Fixture - Singleton Iterator Yields Once Per Pass";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/protocols_iteration_comparable/singleton_iterator_boundary.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_singleton_iterator_boundary.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_INIT)) >= 2);
    TEST_ASSERT_TRUE(count_static_iterator_move_next_contract_opcodes(entryFunction) >= 2);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_CURRENT)) >= 2);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(99, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 嵌套 foreach 需保留独立迭代状态，防止游标互相覆盖。 */
static void test_reference_protocols_nested_foreach_fixture_keeps_iterators_independent(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Protocol Fixture - Nested Foreach Keeps Iterators Independent";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/protocols_iteration_comparable/nested_foreach_regression.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_nested_foreach_regression.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_INIT)) >= 2);
    TEST_ASSERT_TRUE(count_static_iterator_move_next_contract_opcodes(entryFunction) >= 2);
    TEST_ASSERT_TRUE(count_instruction_opcode(entryFunction, ZR_INSTRUCTION_ENUM(ITER_CURRENT)) >= 2);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(198, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 比较与哈希协议同时驱动容器，防止相等关系不一致。 */
static void test_reference_protocols_comparable_hashable_fixture_preserves_container_consistency(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Reference Protocol Fixture - Comparable And Hashable Stay Consistent";
    SZrState *state;
    SZrFunction *entryFunction;
    TZrInt64 result = 0;
    size_t sourceSize = 0;
    char *source;

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    source = read_reference_file("core_semantics/protocols_iteration_comparable/comparable_hashable_consistency.zr",
                                 &sourceSize);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_TRUE(sourceSize > 0);

    entryFunction = compile_test_script(state, "reference_comparable_hashable_consistency.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, entryFunction, &result));
    TEST_ASSERT_EQUAL_INT64(2118, result);

    ZrCore_Function_Free(state, entryFunction);
    free(source);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 原生 setter 期间只用临时根保护 GC 对象，检查值在嵌套分配后仍可读。 */
static void test_container_native_binding_temp_roots_preserve_gc_object_values_without_extra_pin_scope(void) {
    SZrTestTimer timer = {0};
    const char *summary =
            "Container Runtime - Native Binding Temp Roots Preserve GC Object Values Without Extra Pin Scope";
    SZrState *state;
    ZrLibTempValueRoot targetObjectRoot;
    ZrLibTempValueRoot targetArrayRoot;
    SZrObject *targetObject;
    SZrObject *targetArray;
    SZrObject *fieldObject;
    SZrObject *entryObject;
    SZrTypeValue fieldValue;
    SZrTypeValue entryValue;
    const SZrTypeValue *capturedField;
    const SZrTypeValue *capturedEntry;

    TEST_START(summary);
    timer.startTime = clock();
    memset(&targetObjectRoot, 0, sizeof(targetObjectRoot));
    memset(&targetArrayRoot, 0, sizeof(targetArrayRoot));
    ZrCore_Value_ResetAsNull(&fieldValue);
    ZrCore_Value_ResetAsNull(&entryValue);

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    targetObject = ZrLib_Object_New(state);
    targetArray = ZrLib_Array_New(state);
    TEST_ASSERT_NOT_NULL(targetObject);
    TEST_ASSERT_NOT_NULL(targetArray);
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_Begin(state, &targetObjectRoot));
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_SetObject(&targetObjectRoot, targetObject, ZR_VALUE_TYPE_OBJECT));
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_Begin(state, &targetArrayRoot));
    TEST_ASSERT_TRUE(ZrLib_TempValueRoot_SetObject(&targetArrayRoot, targetArray, ZR_VALUE_TYPE_ARRAY));

    fieldObject = ZrLib_Object_New(state);
    entryObject = ZrLib_Object_New(state);
    TEST_ASSERT_NOT_NULL(fieldObject);
    TEST_ASSERT_NOT_NULL(entryObject);

    ZrLib_Value_SetObject(state, &fieldValue, fieldObject, ZR_VALUE_TYPE_OBJECT);
    ZrLib_Object_SetFieldCString(state, targetObject, "captured", &fieldValue);
    capturedField = ZrLib_Object_GetFieldCString(state, targetObject, "captured");
    TEST_ASSERT_NOT_NULL(capturedField);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, capturedField->type);
    TEST_ASSERT_EQUAL_PTR(fieldObject, ZR_CAST_OBJECT(state, capturedField->value.object));

    ZrLib_Value_SetObject(state, &entryValue, entryObject, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_TRUE(ZrLib_Array_PushValue(state, targetArray, &entryValue));
    capturedEntry = ZrLib_Array_Get(state, targetArray, 0);
    TEST_ASSERT_NOT_NULL(capturedEntry);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, capturedEntry->type);
    TEST_ASSERT_EQUAL_PTR(entryObject, ZR_CAST_OBJECT(state, capturedEntry->value.object));

    ZrLib_TempValueRoot_End(&targetArrayRoot);
    ZrLib_TempValueRoot_End(&targetObjectRoot);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 底层 PushValue 存入 GC 对象后检查稠密 Pair 池归属。 */
static void test_container_array_push_value_uses_dense_pair_pool_for_gc_object_values(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array PushValue Uses Dense Pair Pool For GC Object Values";
    SZrState *state;
    SZrObject *targetArray;
    SZrObject *entryObject;
    SZrTypeValue entryValue;
    const SZrTypeValue *capturedEntry;

    TEST_START(summary);
    timer.startTime = clock();
    ZrCore_Value_ResetAsNull(&entryValue);

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    targetArray = ZrLib_Array_New(state);
    entryObject = ZrLib_Object_New(state);
    TEST_ASSERT_NOT_NULL(targetArray);
    TEST_ASSERT_NOT_NULL(entryObject);
    TEST_ASSERT_EQUAL_UINT64((UNITY_UINT64)0u, (UNITY_UINT64)targetArray->nodeMap.pairPoolUsed);

    ZrLib_Value_SetObject(state, &entryValue, entryObject, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_TRUE(ZrLib_Array_PushValue(state, targetArray, &entryValue));

    TEST_ASSERT_EQUAL_UINT64((UNITY_UINT64)1u, (UNITY_UINT64)targetArray->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64((UNITY_UINT64)1u, (UNITY_UINT64)targetArray->nodeMap.pairPoolUsed);
    TEST_ASSERT_TRUE(targetArray->nodeMap.pairPoolCapacity >= targetArray->nodeMap.elementCount);

    capturedEntry = ZrLib_Array_Get(state, targetArray, 0);
    TEST_ASSERT_NOT_NULL(capturedEntry);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, capturedEntry->type);
    TEST_ASSERT_EQUAL_PTR(entryObject, ZR_CAST_OBJECT(state, capturedEntry->value.object));

    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

/* 源码 Array.add 存入 GC 对象后检查原生稠密 Pair 池路径。 */
static void test_container_array_add_uses_dense_pair_pool_for_gc_object_values(void) {
    SZrTestTimer timer = {0};
    const char *summary = "Container Runtime - Array Add Uses Dense Pair Pool For GC Object Values";
    SZrState *state;
    SZrFunction *entryFunction;
    SZrTypeValue resultValue;
    SZrObject *arrayObject;
    SZrObject *itemsObject;
    SZrHashKeyValuePair *firstPair;
    const char *source =
            "let container = import(\"zr.container\");\n"
            "var xs = new container.Array<object>();\n"
            "var value = {};\n"
            "xs.add(value);\n"
            "return xs;\n";

    TEST_START(summary);
    timer.startTime = clock();

    state = ZrContainerTests_CreateState();
    TEST_ASSERT_NOT_NULL(state);

    entryFunction = compile_test_script(state, "container_array_add_dense_pair_pool_runtime_test.zr", source);
    TEST_ASSERT_NOT_NULL(entryFunction);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, entryFunction, &resultValue));
    TEST_ASSERT_TRUE(resultValue.type == ZR_VALUE_TYPE_OBJECT || resultValue.type == ZR_VALUE_TYPE_ARRAY);
    TEST_ASSERT_NOT_NULL(resultValue.value.object);

    arrayObject = ZR_CAST_OBJECT(state, resultValue.value.object);
    TEST_ASSERT_NOT_NULL(arrayObject);
    itemsObject = arrayObject->cachedHiddenItemsObject;
    TEST_ASSERT_NOT_NULL(itemsObject);
    TEST_ASSERT_EQUAL_INT(ZR_OBJECT_INTERNAL_TYPE_ARRAY, itemsObject->internalType);
    TEST_ASSERT_EQUAL_UINT64((UNITY_UINT64)1u, (UNITY_UINT64)itemsObject->nodeMap.elementCount);
    TEST_ASSERT_EQUAL_UINT64((UNITY_UINT64)1u, (UNITY_UINT64)itemsObject->nodeMap.pairPoolUsed);

    firstPair = itemsObject->nodeMap.buckets[0];
    TEST_ASSERT_NOT_NULL(firstPair);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(firstPair->key.type));
    TEST_ASSERT_EQUAL_INT64(0, firstPair->key.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, firstPair->value.type);
    TEST_ASSERT_NOT_NULL(firstPair->value.value.object);

    ZrCore_Function_Free(state, entryFunction);
    ZrContainerTests_DestroyState(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, summary);
    TEST_DIVIDER();
}

void setUp(void) {}

void tearDown(void) {}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_container_fixed_array_runtime_supports_mutation_and_iteration);
    RUN_TEST(test_container_fixed_array_runtime_reiterates_managed_elements_without_corrupting_iterator_state);
    RUN_TEST(test_container_fixed_array_runtime_supports_nested_independent_managed_iterators);
    RUN_TEST(test_container_fixed_array_runtime_preserves_numeric_items_across_helper_calls);
    RUN_TEST(test_container_array_runtime_supports_capacity_growth_and_structural_equality);
    RUN_TEST(test_container_array_runtime_constructor_populates_hidden_items_cache_for_direct_execution);
    RUN_TEST(test_container_array_runtime_tracks_raw_int_storage_for_typed_add_and_set);
    RUN_TEST(test_container_array_runtime_iterator_preserves_raw_int_storage);
    RUN_TEST(test_container_array_runtime_raw_int_remove_at_materializes_on_generic_read);
    RUN_TEST(test_container_array_runtime_raw_int_insert_materializes_on_generic_read);
    RUN_TEST(test_container_array_runtime_raw_int_clear_reuses_storage);
    RUN_TEST(test_container_array_runtime_clear_preserves_capacity_and_resets_length);
    RUN_TEST(test_container_array_runtime_set_item_preserves_object_payloads);
    RUN_TEST(test_container_array_runtime_accepts_unary_negation_in_constructor_arguments);
    RUN_TEST(test_container_array_runtime_rejects_negative_capacity);
    RUN_TEST(test_container_array_runtime_normalizes_negative_capacity_before_append);
    RUN_TEST(test_container_array_runtime_rejects_invalid_indexes);
    RUN_TEST(test_container_map_runtime_supports_pair_keys_and_value_overwrite);
    RUN_TEST(test_container_map_set_item_inserts_after_key_callback_moves_stack);
    RUN_TEST(test_container_map_set_item_overwrites_after_key_callback_moves_stack);
    RUN_TEST(test_container_map_get_item_returns_value_after_key_callback_moves_stack);
    RUN_TEST(test_container_map_contains_and_remove_after_key_callback_moves_stack);
    RUN_TEST(test_container_map_runtime_computed_access_beats_prototype_method_names);
    RUN_TEST(test_container_map_runtime_iterator_aggregates_pairs_without_order_assumptions);
    RUN_TEST(test_container_map_runtime_repeated_index_access_primes_entries_and_pair_field_caches);
    RUN_TEST(test_container_map_runtime_repeated_index_access_invalidates_hot_lookup_after_entry_growth);
    RUN_TEST(test_container_map_runtime_invalidates_hot_lookup_after_tail_removal);
    RUN_TEST(test_container_map_runtime_four_key_concat_cycle_preserves_values);
    RUN_TEST(test_container_map_runtime_stable_concat_keys_avoid_entry_slot_validation_on_hot_lookup);
    RUN_TEST(test_container_map_runtime_clear_reuses_entries_storage);
    RUN_TEST(test_container_set_runtime_enforces_pair_uniqueness);
    RUN_TEST(test_container_set_runtime_clear_reuses_entries_storage);
    RUN_TEST(test_container_set_runtime_raw_int_contains_and_remove_use_current_storage);
    RUN_TEST(test_container_pair_runtime_exposes_value_semantics);
    RUN_TEST(test_container_linked_list_runtime_detaches_removed_and_cleared_nodes);
    RUN_TEST(test_container_linked_list_runtime_empty_removals_return_null);
    RUN_TEST(test_container_linked_list_runtime_remove_first_preserves_pair_values_across_typed_function_boundary);
    RUN_TEST(test_container_set_to_map_runtime_preserves_bucket_values_in_fresh_state);
    RUN_TEST(test_container_array_runtime_inline_pair_constructor_argument_preserves_payload);
    RUN_TEST(test_container_linked_set_map_runtime_preserves_native_call_arguments_in_fresh_state);
    RUN_TEST(test_reference_object_member_vs_string_index_fixture_separates_member_and_index_contracts);
    RUN_TEST(test_reference_object_missing_member_vs_missing_key_fixture_preserves_member_error_boundary);
    RUN_TEST(test_reference_object_array_map_plain_index_fixture_keeps_contract_specific_miss_semantics);
    RUN_TEST(test_reference_object_property_fixture_prefers_getter_and_setter_contracts);
    RUN_TEST(test_reference_protocols_foreach_fixture_lowers_to_iter_contract_opcodes);
    RUN_TEST(test_reference_protocols_empty_iterator_fixture_keeps_zero_body_execution_stable);
    RUN_TEST(test_reference_protocols_singleton_iterator_fixture_yields_once_per_pass);
    RUN_TEST(test_reference_protocols_nested_foreach_fixture_keeps_iterators_independent);
    RUN_TEST(test_reference_protocols_comparable_hashable_fixture_preserves_container_consistency);
    RUN_TEST(test_container_native_binding_temp_roots_preserve_gc_object_values_without_extra_pin_scope);
    RUN_TEST(test_container_array_push_value_uses_dense_pair_pool_for_gc_object_values);
    RUN_TEST(test_container_array_add_uses_dense_pair_pool_for_gc_object_values);
    RUN_TEST(test_container_array_runtime_bulk_super_array_helpers_preserve_existing_prefixes);
    RUN_TEST(test_container_array_runtime_bulk_super_array_fill_keeps_dense_bucket_capacity_aligned_with_cached_capacity);
    RUN_TEST(test_container_array_runtime_bulk_super_array_fill_grows_pair_pool_to_length_before_bucket_capacity);
    return UNITY_END();
}
