#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "aot_source_contract_match.h"
/* 覆盖全局、对象、类型与元值操作的 C lowering 分界；通过源码合同约束 GC 写屏障和动态回退。 */

#define ARRAY_COUNT(array_) (sizeof(array_) / sizeof((array_)[0]))

/* 读取完整文件并把堆缓冲区交给调用者；所有错误分支在返回前关闭文件。 */
static char *read_text_file_owned(const char *path) {
    FILE *file;
    long fileSize;
    char *buffer;

    if (path == NULL) {
        return NULL;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }

    fileSize = ftell(file);
    if (fileSize < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    buffer = (char *)malloc((size_t)fileSize + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }

    if (fileSize > 0 && fread(buffer, 1, (size_t)fileSize, file) != (size_t)fileSize) {
        free(buffer);
        fclose(file);
        return NULL;
    }

    buffer[fileSize] = '\0';
    fclose(file);
    return buffer;
}

/* 从 __FILE__ 推导仓库根目录；路径不含测试名时由当前工作目录解析。 */
static char *read_repo_text_file_owned(const char *relativePath) {
    const char *sourceFile = __FILE__;
    const char *marker;
    char path[1024];
    size_t rootLength;
    size_t relativeLength;

    if (relativePath == NULL) {
        return NULL;
    }

    marker = strstr(sourceFile, "tests/parser/test_aot_c_global_contracts.c");
    if (marker == NULL) {
        marker = strstr(sourceFile, "tests\\parser\\test_aot_c_global_contracts.c");
    }
    if (marker == NULL) {
        return read_text_file_owned(relativePath);
    }

    rootLength = (size_t)(marker - sourceFile);
    relativeLength = strlen(relativePath);
    if (rootLength + relativeLength + 1 >= sizeof(path)) {
        return NULL;
    }

    memcpy(path, sourceFile, rootLength);
    memcpy(path + rootLength, relativePath, relativeLength + 1);
    return read_text_file_owned(path);
}

/* BUG: 缺失片段时 Unity 跳出用例，调用者末尾的 free 不执行，已读取源码缓冲区泄漏至进程退出。 */
static void assert_text_contains_all(const char *text, const char *const *needles, size_t needleCount) {
    size_t index;
    int missing = 0;

    for (index = 0; index < needleCount; index++) {
        if (!zr_test_aot_source_contract_contains(text, needles[index])) {
            printf("Missing source contract text: %s\n", needles[index]);
            missing = 1;
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(missing, "missing required source contract text");
}

/* BUG: 禁止旧入口复活的断言失败同样跳过调用者对源码缓冲区的释放。 */
static void assert_text_contains_none(const char *text, const char *const *needles, size_t needleCount) {
    size_t index;

    for (index = 0; index < needleCount; index++) {
        if (strstr(text, needles[index]) != NULL) {
            printf("Unexpected source contract text: %s\n", needles[index]);
            TEST_FAIL_MESSAGE("found forbidden source contract text");
        }
    }
}

/* 验证全局读取调用公开运行时边界。 */
static void test_aot_c_source_lowers_get_global_to_runtime_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_get_global(FILE *file, TZrUInt32 destinationSlot);",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_library/aot_runtime.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_GetGlobal(struct SZrState *state,",
            "TZrUInt32 destinationSlot);",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_GetGlobal(SZrState *state,",
            "aot_runtime_frame_slot(frame, destinationSlot)",
            "ZrCore_Value_Copy(state, destinationValue, &state->global->zrObject);",
            "ZrCore_Value_ResetAsNull(destinationValue);",
    };
    static const char *const valueLoweringNeedles[] = {
            "backend_aot_write_c_direct_get_global(",
            "zr_aot_value_exec_get_global",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_GetGlobal(state, &frame, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(GET_GLOBAL):",
            "backend_aot_write_c_direct_get_global(file, destinationSlot);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "zr_aot_global_object",
            "state->global->zrObject.type == ZR_VALUE_TYPE_OBJECT",
            "ZrCore_Value_Copy(state, zr_aot_destination, &state->global->zrObject);",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_GetGlobal(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(valueLoweringText, valueLoweringNeedles, ARRAY_COUNT(valueLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证对象和数组创建仍由运行时管理分配与根。 */
static void test_aot_c_source_lowers_object_array_creation_to_runtime_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_create_object(FILE *file, TZrUInt32 destinationSlot);",
            "backend_aot_write_c_direct_create_array(FILE *file, TZrUInt32 destinationSlot, TZrUInt32 length);",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_library/aot_runtime.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_CreateObject(struct SZrState *state,",
            "ZrLibrary_AotRuntime_CreateArray(struct SZrState *state,",
            "TZrUInt32 destinationSlot);",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_CreateObject(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_CreateArray(SZrState *state,",
            "aot_runtime_frame_slot(frame, destinationSlot)",
            "ZrCore_Object_New(state, ZR_NULL);",
            "ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);",
            "ZrCore_Value_InitAsRawObject(state, destinationValue, ZR_CAST_RAW_OBJECT_AS_SUPER(objectValue));",
            "ZrCore_Value_InitAsRawObject(state, destinationValue, ZR_CAST_RAW_OBJECT_AS_SUPER(arrayValue));",
    };
    static const char *const valueLoweringNeedles[] = {
            "backend_aot_write_c_direct_create_object(",
            "backend_aot_write_c_direct_create_array(",
            "zr_aot_value_exec_create_object",
            "zr_aot_value_exec_create_array",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_CreateObject(state, &frame, %u));",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_CreateArrayWithLength(state, &frame, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):",
            "backend_aot_write_c_direct_create_object(file, destinationSlot);",
            "case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):",
            "backend_aot_write_c_direct_create_array(file, destinationSlot, (TZrUInt32)operandA2);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "SZrObject *zr_aot_object = ZrCore_Object_New(state, ZR_NULL);",
            "SZrObject *zr_aot_array = ZrCore_Object_NewCustomized(state,",
            "ZR_OBJECT_INTERNAL_TYPE_ARRAY);",
            "zr_aot_destination->type = ZR_VALUE_TYPE_ARRAY;",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_CreateObject(state, &frame",
            "ZrLibrary_AotRuntime_CreateArrayWithLength(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(valueLoweringText, valueLoweringNeedles, ARRAY_COUNT(valueLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证 typeof 查询通过运行时类型边界。 */
static void test_aot_c_source_lowers_typeof_to_runtime_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_typeof(FILE *file, TZrUInt32 destinationSlot, TZrUInt32 sourceSlot);",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_library/aot_runtime.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_TypeOf(struct SZrState *state,",
            "TZrUInt32 destinationSlot,",
            "TZrUInt32 sourceSlot);",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_TypeOf(SZrState *state,",
            "aot_runtime_frame_slot(frame, destinationSlot)",
            "aot_runtime_frame_slot(frame, sourceSlot)",
            "ZrCore_Reflection_TypeOfValue(state, sourceValue, destinationValue)",
    };
    static const char *const valueLoweringNeedles[] = {
            "backend_aot_write_c_direct_typeof(",
            "zr_aot_value_exec_typeof",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_TypeOf(state, &frame, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(TYPEOF):",
            "backend_aot_write_c_direct_typeof(file, destinationSlot, operandA1);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "ZrCore_Reflection_TypeOfValue(state, zr_aot_source, zr_aot_destination)",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_TypeOf(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(valueLoweringText, valueLoweringNeedles, ARRAY_COUNT(valueLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证对象与结构体转换由运行时承担布局和所有权。 */
static void test_aot_c_source_lowers_object_struct_conversions_to_runtime_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_to_object(FILE *file,",
            "backend_aot_write_c_direct_to_struct(FILE *file,",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_library/aot_runtime.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_ToObject(struct SZrState *state,",
            "TZrUInt32 destinationSlot,",
            "TZrUInt32 sourceSlot,",
            "TZrUInt32 typeNameConstantIndex);",
            "ZrLibrary_AotRuntime_ToStruct(struct SZrState *state,",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_ToObject(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_ToStruct(SZrState *state,",
            "aot_runtime_frame_slot(frame, destinationSlot)",
            "aot_runtime_frame_slot(frame, sourceSlot)",
            "typeNameConstantIndex >= function->constantValueLength",
            "&function->constantValueList[typeNameConstantIndex]",
            "ZrCore_Bridge_BoxTyped(state,",
            "ZrCore_Bridge_UnboxTyped(state,",
    };
    static const char *const bridgeHeaderNeedles[] = {
            "ZrCore_Bridge_BoxTyped(struct SZrState *state,",
            "ZrCore_Bridge_UnboxTyped(struct SZrState *state,",
    };
    static const char *const bridgeSourceNeedles[] = {
            "TZrBool ZrCore_Bridge_BoxTyped(struct SZrState *state,",
            "TZrBool ZrCore_Bridge_UnboxTyped(struct SZrState *state,",
            "ZrCore_Execution_ToObject(state,",
            "ZrCore_Execution_ToStruct(state,",
    };
    static const char *const valueLoweringNeedles[] = {
            "backend_aot_write_c_direct_to_object(",
            "backend_aot_write_c_direct_to_struct(",
            "zr_aot_value_exec_to_object",
            "zr_aot_value_exec_to_struct",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ToObject(state, &frame, %u, %u, %u));",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ToStruct(state, &frame, %u, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(TO_STRUCT):",
            "backend_aot_write_c_direct_to_struct(file, destinationSlot, operandA1, operandB1);",
            "case ZR_INSTRUCTION_ENUM(TO_OBJECT):",
            "backend_aot_write_c_direct_to_object(file, destinationSlot, operandA1, operandB1);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "const SZrTypeValue *zr_aot_type_name = %u < frame.function->constantValueLength",
            "ZrCore_Execution_ToObject(state,",
            "ZrCore_Execution_ToStruct(state,",
    };
    static const char *const forbiddenRuntimeSourceNeedles[] = {
            "ZrCore_Execution_ToObject(state,",
            "ZrCore_Execution_ToStruct(state,",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_ToObject(state, &frame",
            "ZrLibrary_AotRuntime_ToStruct(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *bridgeHeaderText = read_repo_text_file_owned("zr_vm_core/include/zr_vm_core/bridge.h");
    char *bridgeSourceText = read_repo_text_file_owned("zr_vm_core/src/zr_vm_core/aot/bridge.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(bridgeHeaderText);
    TEST_ASSERT_NOT_NULL(bridgeSourceText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(bridgeHeaderText, bridgeHeaderNeedles, ARRAY_COUNT(bridgeHeaderNeedles));
    assert_text_contains_all(bridgeSourceText, bridgeSourceNeedles, ARRAY_COUNT(bridgeSourceNeedles));
    assert_text_contains_all(valueLoweringText, valueLoweringNeedles, ARRAY_COUNT(valueLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(runtimeSourceText,
                              forbiddenRuntimeSourceNeedles,
                              ARRAY_COUNT(forbiddenRuntimeSourceNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(bridgeHeaderText);
    free(bridgeSourceText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证字符串化走运行时边界并保留错误路径。 */
static void test_aot_c_source_lowers_to_string_to_runtime_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_to_string(FILE *file, TZrUInt32 destinationSlot, TZrUInt32 sourceSlot);",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_library/aot_runtime.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_ToString(struct SZrState *state,",
            "TZrUInt32 destinationSlot,",
            "TZrUInt32 sourceSlot);",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_ToString(SZrState *state,",
            "aot_runtime_frame_slot(frame, destinationSlot)",
            "aot_runtime_frame_slot(frame, sourceSlot)",
            "ZrCore_Value_ConvertToString(state, sourceValue);",
            "aot_runtime_refresh_frame_from_callinfo(state, frame, callInfo)",
            "ZrCore_Value_InitAsRawObject(state, destinationValue, ZR_CAST_RAW_OBJECT_AS_SUPER(resultString));",
            "ZrCore_Value_ResetAsNull(destinationValue);",
    };
    static const char *const valueLoweringNeedles[] = {
            "backend_aot_write_c_direct_to_string(",
            "zr_aot_value_exec_to_string",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ToString(state, &frame, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(TO_STRING):",
            "backend_aot_write_c_direct_to_string(file, destinationSlot, operandA1);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "SZrString *zr_aot_result_string = ZR_NULL;",
            "zr_aot_result_string = ZrCore_Value_ConvertToString(state, zr_aot_source);",
            "frame.slotBase = zr_aot_call_info->functionBase.valuePointer + 1;",
            "ZrCore_Value_InitAsRawObject(state, zr_aot_destination, ZR_CAST_RAW_OBJECT_AS_SUPER(zr_aot_result_string));",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_ToString(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(valueLoweringText, valueLoweringNeedles, ARRAY_COUNT(valueLoweringNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证动态成员和索引访问不被误当静态直接访问。 */
static void test_aot_c_source_makes_dynamic_member_index_access_explicit_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_get_member(FILE *file,",
            "backend_aot_write_c_direct_set_member(FILE *file,",
            "backend_aot_write_c_direct_get_member_slot(FILE *file,",
            "backend_aot_write_c_direct_set_member_slot(FILE *file,",
            "backend_aot_write_c_direct_get_by_index(FILE *file,",
            "backend_aot_write_c_direct_set_by_index(FILE *file,",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_GetMember(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SetMember(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GetMemberSlot(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SetMemberSlot(struct SZrState *state,",
            "ZrLibrary_AotRuntime_GetByIndex(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SetByIndex(struct SZrState *state,",
            "ZrLibrary_AotRuntime_ValidateDynamicDeoptBridge(struct SZrState *state,",
    };
    static const char *const runtimeReturnNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_ValidateDynamicDeoptBridge(SZrState *state,",
            "generated AOT %s has invalid deopt bridge",
    };
    static const char *const valueAccessBoundaryNeedles[] = {
            "backend_aot_write_c_unsupported_dynamic_value_access(",
            "zr_aot_value_unsupported_dynamic_value_access",
            "ZrLibrary_AotRuntime_UnsupportedDynamicValueAccess(state,",
            "backend_aot_write_c_direct_get_member(FILE *file,",
            "backend_aot_write_c_direct_set_member(FILE *file,",
            "backend_aot_write_c_direct_get_member_slot(FILE *file,",
            "backend_aot_write_c_direct_set_member_slot(FILE *file,",
            "backend_aot_write_c_direct_get_by_index(FILE *file,",
            "backend_aot_write_c_direct_set_by_index(FILE *file,",
            "zr_aot_value_dynamic_get_member_boundary",
            "zr_aot_value_dynamic_set_member_boundary",
            "zr_aot_value_dynamic_get_member_slot_boundary",
            "zr_aot_value_dynamic_set_member_slot_boundary",
            "zr_aot_value_dynamic_get_by_index_boundary",
            "zr_aot_value_dynamic_set_by_index_boundary",
            "TZrUInt32 deoptId",
            "zr_aot_value_dynamic_deopt_bridge deopt=%u",
            "zr_aot_value_dynamic_deopt_bridge_compact",
            "ZrLibrary_AotRuntime_ValidateDynamicDeoptBridge(state, &frame, %u,",
            "ZrLibrary_AotRuntime_GetMember(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_SetMember(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_GetMemberSlot(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_SetMemberSlot(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_GetByIndex(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_SetByIndex(state, &frame, %u, %u, %u));",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(GET_MEMBER):",
            "backend_aot_write_c_direct_get_member(file, destinationSlot, operandA1, operandB1, deoptId);",
            "case ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT):",
            "backend_aot_write_c_direct_get_member_slot(file, destinationSlot, operandA1, operandB1, deoptId);",
            "case ZR_INSTRUCTION_ENUM(GET_BY_INDEX):",
            "backend_aot_write_c_direct_get_by_index(file, destinationSlot, operandA1, operandB1, deoptId);",
            "case ZR_INSTRUCTION_ENUM(SET_MEMBER):",
            "backend_aot_write_c_direct_set_member(file, destinationSlot, operandA1, operandB1, deoptId);",
            "case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):",
            "backend_aot_write_c_direct_set_member_slot(file, destinationSlot, operandA1, operandB1, deoptId);",
            "case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):",
            "backend_aot_write_c_direct_set_by_index(file, destinationSlot, operandA1, operandB1, deoptId);",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "backend_aot_write_c_unsupported_dynamic_value_access(",
            "zr_aot_value_unsupported_dynamic_value_access",
            "ZrLibrary_AotRuntime_UnsupportedDynamicValueAccess(state,",
            "backend_aot_write_c_direct_get_member(FILE *file,",
            "backend_aot_write_c_direct_set_member(FILE *file,",
            "backend_aot_write_c_direct_get_member_slot(FILE *file,",
            "backend_aot_write_c_direct_set_member_slot(FILE *file,",
            "backend_aot_write_c_direct_get_by_index(FILE *file,",
            "backend_aot_write_c_direct_set_by_index(FILE *file,",
            "zr_aot_value_dynamic_get_member_boundary",
            "zr_aot_value_dynamic_set_member_boundary",
            "zr_aot_value_dynamic_get_member_slot_boundary",
            "zr_aot_value_dynamic_set_member_slot_boundary",
            "zr_aot_value_dynamic_get_by_index_boundary",
            "zr_aot_value_dynamic_set_by_index_boundary",
            "const TZrUInt32 zr_aot_operand_index = %u;",
            "ZrCore_Debug_RunError(state, \\\"unsupported AOT dynamic value access: %%s\\\", zr_aot_opcode_name);",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "backend_aot_write_c_unsupported_dynamic_value_access(file,",
            "ZrLibrary_AotRuntime_UnsupportedDynamicValueAccess(state,",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeReturnText = read_repo_text_file_owned(
            "zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime_return.c");
    char *valueAccessBoundaryText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_access_boundaries.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeReturnText);
    TEST_ASSERT_NOT_NULL(valueAccessBoundaryText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeReturnText, runtimeReturnNeedles, ARRAY_COUNT(runtimeReturnNeedles));
    assert_text_contains_all(valueAccessBoundaryText,
                             valueAccessBoundaryNeedles,
                             ARRAY_COUNT(valueAccessBoundaryNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(runtimeHeaderText);
    free(runtimeReturnText);
    free(valueAccessBoundaryText);
    free(valueLoweringText);
    free(functionBodyText);
}

/* 验证写入既有堆对象时使用公开 GC 写屏障。 */
static void test_aot_c_member_index_heap_stores_use_public_gc_write_barrier(void) {
    static const char *const valueAccessBoundaryNeedles[] = {
            "ZrLibrary_AotRuntime_SetMember(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_SetMemberSlot(state, &frame, %u, %u, %u));",
            "ZrLibrary_AotRuntime_SetByIndex(state, &frame, %u, %u, %u));",
    };
    static const char *const superArrayLoweringNeedles[] = {
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_SuperArraySetInt(state, &frame, %u, %u, %u));",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_SetMember(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SetMemberSlot(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SetByIndex(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SuperArraySetInt(SZrState *state,",
            /* SetMember and SetMemberSlot share one store helper, which writes through the barriered object API. */
            "!aot_runtime_store_member(state, frame, memberId, sourceSlot, receiverSlot, memberSymbol)",
            "!aot_runtime_store_member(state, frame, function->callSiteCaches[cacheIndex].memberEntryIndex,"
            " sourceSlot, receiverSlot, memberSymbol)",
            "stored = isInitialization ? ZrCore_Object_InitializeMember(state, receiver, memberName, source.value)"
            " : ZrCore_Object_SetMember(state, receiver, memberName, source.value);",
            "ZrCore_Object_SetByIndex(state, &stableReceiver, &stableKey, &stableValue)",
            "ZrCore_Object_SuperArraySetInt(state, receiverValue, keyValue, sourceValue)",
    };
    static const char *const objectSourceNeedles[] = {
            "ZrCore_Gc_WriteBarrier(state, &object->super, &pair->key);",
            "ZrCore_Gc_WriteBarrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);",
            /* The public member stores pass skipWriteBarrier = false. */
            "return object_set_member_with_key_unchecked_core("
            "state, receiver, memberName, memberKey, value, ZR_FALSE, ZR_FALSE);",
            "return ZrCore_Object_TrySetValueWithStorageOptions("
            "state, object, &key, value, ZR_FALSE, ZR_FALSE, ZR_FALSE, ZR_FALSE);",
    };
    static const char *const objectInternalNeedles[] = {
            "ZrCore_Gc_WriteBarrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);",
    };
    static const char *const forbiddenObjectSourceNeedles[] = {
            "ZrCore_Value_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->key);",
            "ZrCore_Value_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);",
    };
    static const char *const forbiddenObjectInternalNeedles[] = {
            "ZrCore_Value_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);",
    };
    char *valueAccessBoundaryText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_access_boundaries.c");
    char *superArrayLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_super_array.c");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *objectSourceText = read_repo_text_file_owned("zr_vm_core/src/zr_vm_core/object/object.c");
    char *objectInternalText = read_repo_text_file_owned("zr_vm_core/src/zr_vm_core/object/object_internal.h");

    TEST_ASSERT_NOT_NULL(valueAccessBoundaryText);
    TEST_ASSERT_NOT_NULL(superArrayLoweringText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(objectSourceText);
    TEST_ASSERT_NOT_NULL(objectInternalText);

    assert_text_contains_all(valueAccessBoundaryText,
                             valueAccessBoundaryNeedles,
                             ARRAY_COUNT(valueAccessBoundaryNeedles));
    assert_text_contains_all(superArrayLoweringText,
                             superArrayLoweringNeedles,
                             ARRAY_COUNT(superArrayLoweringNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(objectSourceText, objectSourceNeedles, ARRAY_COUNT(objectSourceNeedles));
    assert_text_contains_all(objectInternalText, objectInternalNeedles, ARRAY_COUNT(objectInternalNeedles));
    assert_text_contains_none(objectSourceText,
                              forbiddenObjectSourceNeedles,
                              ARRAY_COUNT(forbiddenObjectSourceNeedles));
    assert_text_contains_none(objectInternalText,
                              forbiddenObjectInternalNeedles,
                              ARRAY_COUNT(forbiddenObjectInternalNeedles));

    free(valueAccessBoundaryText);
    free(superArrayLoweringText);
    free(runtimeSourceText);
    free(objectSourceText);
    free(objectInternalText);
}

/* 验证新所有者尚未发布的堆写入采用专用免屏障边界。 */
static void test_aot_c_new_owner_heap_stores_use_no_write_barrier_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_direct_set_member_new_owner_no_write_barrier(FILE *file,",
            "backend_aot_write_c_direct_set_member_slot_new_owner_no_write_barrier(FILE *file,",
            "backend_aot_write_c_direct_set_by_index_new_owner_no_write_barrier(FILE *file,",
            "backend_aot_write_c_direct_super_array_set_int_new_owner_no_write_barrier(FILE *file,",
    };
    static const char *const functionBodyNeedles[] = {
            "backend_aot_c_slot_has_unescaped_new_owner(",
            "backend_aot_write_c_direct_set_member_new_owner_no_write_barrier(",
            "backend_aot_write_c_direct_set_member_slot_new_owner_no_write_barrier(",
            "backend_aot_write_c_direct_set_by_index_new_owner_no_write_barrier(",
            "backend_aot_write_c_direct_super_array_set_int_new_owner_no_write_barrier(",
    };
    static const char *const valueAccessBoundaryNeedles[] = {
            "ZrLibrary_AotRuntime_SetMemberNewOwnerNoWriteBarrier(state, &frame, %u, %u, %u)",
            "ZrLibrary_AotRuntime_SetMemberSlotNewOwnerNoWriteBarrier(state, &frame, %u, %u, %u)",
            "ZrLibrary_AotRuntime_SetByIndexNewOwnerNoWriteBarrier(state, &frame, %u, %u, %u)",
    };
    static const char *const superArrayLoweringNeedles[] = {
            "ZrLibrary_AotRuntime_SuperArraySetIntNewOwnerNoWriteBarrier(state, &frame, %u, %u, %u)",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_SetMemberNewOwnerNoWriteBarrier(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SetMemberSlotNewOwnerNoWriteBarrier(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SetByIndexNewOwnerNoWriteBarrier(struct SZrState *state,",
            "ZrLibrary_AotRuntime_SuperArraySetIntNewOwnerNoWriteBarrier(struct SZrState *state,",
    };
    static const char *const runtimeSourceNeedles[] = {
            "TZrBool ZrLibrary_AotRuntime_SetMemberNewOwnerNoWriteBarrier(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SetMemberSlotNewOwnerNoWriteBarrier(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SetByIndexNewOwnerNoWriteBarrier(SZrState *state,",
            "TZrBool ZrLibrary_AotRuntime_SuperArraySetIntNewOwnerNoWriteBarrier(SZrState *state,",
            "ZrCore_Object_SetMemberAssumeNewOwnerNoWriteBarrier(state, receiverValue, memberSymbol, sourceValue)",
            "ZrCore_Object_SetByIndexAssumeNewOwnerNoWriteBarrier(state, &stableReceiver, &stableKey, &stableValue)",
            "ZrCore_Object_SuperArraySetIntAssumeNewOwnerNoWriteBarrier(state, receiverValue, keyValue, sourceValue)",
    };
    static const char *const objectHeaderNeedles[] = {
            "ZrCore_Object_SetMemberAssumeNewOwnerNoWriteBarrier(struct SZrState *state,",
            "ZrCore_Object_SetByIndexAssumeNewOwnerNoWriteBarrier(struct SZrState *state,",
            "ZrCore_Object_SuperArraySetIntAssumeNewOwnerNoWriteBarrier(struct SZrState *state,",
    };
    static const char *const objectSourceNeedles[] = {
            "static TZrBool object_can_skip_new_owner_write_barrier(const SZrTypeValue *receiver)",
            "receiver->value.object != ZR_NULL &&",
            "object->super.garbageCollectMark.storageKind ==",
            "ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE",
            "TZrBool ZrCore_Object_SetMemberAssumeNewOwnerNoWriteBarrier(",
            "TZrBool ZrCore_Object_SetByIndexAssumeNewOwnerNoWriteBarrier(",
            "object_can_skip_new_owner_write_barrier(receiver)",
            "skipWriteBarrier",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");
    char *valueAccessBoundaryText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_access_boundaries.c");
    char *superArrayLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_super_array.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *runtimeSourceText = read_repo_text_file_owned("zr_vm_library/src/zr_vm_library/aot_runtime/aot_runtime.c");
    char *objectHeaderText = read_repo_text_file_owned("zr_vm_core/include/zr_vm_core/object.h");
    char *objectSourceText = read_repo_text_file_owned("zr_vm_core/src/zr_vm_core/object/object.c");
    char *superArraySourceText = read_repo_text_file_owned("zr_vm_core/src/zr_vm_core/object/object_super_array.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(functionBodyText);
    TEST_ASSERT_NOT_NULL(valueAccessBoundaryText);
    TEST_ASSERT_NOT_NULL(superArrayLoweringText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(runtimeSourceText);
    TEST_ASSERT_NOT_NULL(objectHeaderText);
    TEST_ASSERT_NOT_NULL(objectSourceText);
    TEST_ASSERT_NOT_NULL(superArraySourceText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_all(valueAccessBoundaryText,
                             valueAccessBoundaryNeedles,
                             ARRAY_COUNT(valueAccessBoundaryNeedles));
    assert_text_contains_all(superArrayLoweringText,
                             superArrayLoweringNeedles,
                             ARRAY_COUNT(superArrayLoweringNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(runtimeSourceText, runtimeSourceNeedles, ARRAY_COUNT(runtimeSourceNeedles));
    assert_text_contains_all(objectHeaderText, objectHeaderNeedles, ARRAY_COUNT(objectHeaderNeedles));
    assert_text_contains_all(objectSourceText, objectSourceNeedles, ARRAY_COUNT(objectSourceNeedles));
    TEST_ASSERT_NOT_NULL(strstr(superArraySourceText,
                                "TZrBool ZrCore_Object_SuperArraySetIntAssumeNewOwnerNoWriteBarrier("));

    free(headerText);
    free(functionBodyText);
    free(valueAccessBoundaryText);
    free(superArrayLoweringText);
    free(runtimeHeaderText);
    free(runtimeSourceText);
    free(objectHeaderText);
    free(objectSourceText);
    free(superArraySourceText);
}

/* 验证元值读写经显式运行时边界。 */
static void test_aot_c_source_makes_meta_value_access_explicit_boundary(void) {
    static const char *const headerNeedles[] = {
            "backend_aot_write_c_unsupported_meta_value_access(FILE *file,",
    };
    static const char *const emitterNeedles[] = {
            "#include \\\"zr_vm_core/debug.h\\\"\\n",
    };
    static const char *const runtimeHeaderNeedles[] = {
            "ZrLibrary_AotRuntime_UnsupportedMetaValueAccess(struct SZrState *state,",
    };
    static const char *const valueAccessBoundaryNeedles[] = {
            "backend_aot_write_c_unsupported_meta_value_access(",
            "zr_aot_value_unsupported_meta_value_access",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_UnsupportedMetaValueAccess(state,",
    };
    static const char *const functionBodyNeedles[] = {
            "case ZR_INSTRUCTION_ENUM(META_GET):",
            "\"META_GET\"",
            "case ZR_INSTRUCTION_ENUM(META_SET):",
            "\"META_SET\"",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED):",
            "backend_aot_write_c_bound_meta_get_cached(",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED):",
            "backend_aot_write_c_bound_meta_set_cached(",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_GET_STATIC_CACHED):",
            "backend_aot_write_c_bound_meta_get_cached(",
            "case ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED):",
            "backend_aot_write_c_bound_meta_set_cached(",
            "backend_aot_write_c_unsupported_meta_value_access(file,",
    };
    static const char *const forbiddenValueLoweringNeedles[] = {
            "backend_aot_write_c_unsupported_meta_value_access(",
            "zr_aot_value_unsupported_meta_value_access",
            "ZrLibrary_AotRuntime_UnsupportedMetaValueAccess(state,",
            "ZrLibrary_AotRuntime_MetaGet",
            "ZrLibrary_AotRuntime_MetaSet",
            "ZrLibrary_AotRuntime_MetaGetCached",
            "ZrLibrary_AotRuntime_MetaSetCached",
            "ZrLibrary_AotRuntime_MetaGetStaticCached",
            "ZrLibrary_AotRuntime_MetaSetStaticCached",
            "const TZrUInt32 zr_aot_member_or_cache_index = %u;",
            "ZrCore_Debug_RunError(state, \\\"unsupported AOT meta value access: %%s\\\", zr_aot_opcode_name);",
    };
    static const char *const forbiddenFunctionBodyNeedles[] = {
            "ZrLibrary_AotRuntime_MetaGet(state, &frame",
            "ZrLibrary_AotRuntime_MetaSet(state, &frame",
            "ZrLibrary_AotRuntime_MetaGetCached(state, &frame",
            "ZrLibrary_AotRuntime_MetaSetCached(state, &frame",
            "ZrLibrary_AotRuntime_MetaGetStaticCached(state, &frame",
            "ZrLibrary_AotRuntime_MetaSetStaticCached(state, &frame",
    };
    char *headerText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.h");
    char *emitterText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_emitter.c");
    char *runtimeHeaderText = read_repo_text_file_owned("zr_vm_library/include/zr_vm_library/aot_runtime.h");
    char *valueAccessBoundaryText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_value_access_boundaries.c");
    char *valueLoweringText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_lowering_values.c");
    char *functionBodyText = read_repo_text_file_owned(
            "zr_vm_parser/src/zr_vm_parser/backend_aot/backend_aot_c_function_body.c");

    TEST_ASSERT_NOT_NULL(headerText);
    TEST_ASSERT_NOT_NULL(emitterText);
    TEST_ASSERT_NOT_NULL(runtimeHeaderText);
    TEST_ASSERT_NOT_NULL(valueAccessBoundaryText);
    TEST_ASSERT_NOT_NULL(valueLoweringText);
    TEST_ASSERT_NOT_NULL(functionBodyText);

    assert_text_contains_all(headerText, headerNeedles, ARRAY_COUNT(headerNeedles));
    assert_text_contains_all(emitterText, emitterNeedles, ARRAY_COUNT(emitterNeedles));
    assert_text_contains_all(runtimeHeaderText, runtimeHeaderNeedles, ARRAY_COUNT(runtimeHeaderNeedles));
    assert_text_contains_all(valueAccessBoundaryText,
                             valueAccessBoundaryNeedles,
                             ARRAY_COUNT(valueAccessBoundaryNeedles));
    assert_text_contains_all(functionBodyText, functionBodyNeedles, ARRAY_COUNT(functionBodyNeedles));
    assert_text_contains_none(valueLoweringText, forbiddenValueLoweringNeedles, ARRAY_COUNT(forbiddenValueLoweringNeedles));
    assert_text_contains_none(functionBodyText,
                              forbiddenFunctionBodyNeedles,
                              ARRAY_COUNT(forbiddenFunctionBodyNeedles));

    free(headerText);
    free(emitterText);
    free(runtimeHeaderText);
    free(valueAccessBoundaryText);
    free(valueLoweringText);
    free(functionBodyText);
}

void setUp(void) {}

void tearDown(void) {}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_aot_c_source_lowers_get_global_to_runtime_boundary);
    RUN_TEST(test_aot_c_source_lowers_object_array_creation_to_runtime_boundary);
    RUN_TEST(test_aot_c_source_lowers_typeof_to_runtime_boundary);
    RUN_TEST(test_aot_c_source_lowers_object_struct_conversions_to_runtime_boundary);
    RUN_TEST(test_aot_c_source_lowers_to_string_to_runtime_boundary);
    RUN_TEST(test_aot_c_source_makes_dynamic_member_index_access_explicit_boundary);
    RUN_TEST(test_aot_c_member_index_heap_stores_use_public_gc_write_barrier);
    RUN_TEST(test_aot_c_new_owner_heap_stores_use_no_write_barrier_boundary);
    RUN_TEST(test_aot_c_source_makes_meta_value_access_explicit_boundary);
    return UNITY_END();
}
