#ifndef ZR_VM_TESTS_AOT_C_TYPED_DIRECT_CALL_U64_SMOKE_SUPPORT_H
#define ZR_VM_TESTS_AOT_C_TYPED_DIRECT_CALL_U64_SMOKE_SUPPORT_H

#include "aot_c_typed_direct_call_arithmetic_smoke_support.h"
#include "aot_c_typed_fast_path_check.h"

/* u64 用例提供源码针脚、返回边界选项与运行值类型预期。 */
typedef struct SZrAotTypedDirectCallU64SmokeCase {
    const char *source;
    const char *projectName;
    const char *projectDirectory;
    const char *artifactName;
    const char *forwardDeclNeedle;
    const char *definitionNeedle;
    const char *returnNeedle;
    const char *directCallMarkerNeedle;
    const char *directCallNeedle;
    const char *syncMarkerNeedle;
    TZrInt64 expectedResult;
    const char *fullAotDirectCallMarkerNeedle;
    TZrBool requireFullAot;
    TZrBool forbidTypedDirectCallMetadataGuard;
} SZrAotTypedDirectCallU64SmokeCase;

#if defined(ZR_PLATFORM_UNIX)
/* 拼接项目子目录，并用断言拒绝路径缓冲区截断。 */
static void format_aot_c_typed_direct_call_u64_path(char *buffer,
                                                    size_t bufferSize,
                                                    const char *projectDirectory,
                                                    const char *suffix) {
    int written;

    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_GREATER_THAN_size_t(0u, bufferSize);
    TEST_ASSERT_NOT_NULL(projectDirectory);
    TEST_ASSERT_NOT_NULL(suffix);

    written = snprintf(buffer, bufferSize, "%s/%s", projectDirectory, suffix);
    TEST_ASSERT_TRUE(written > 0);
    TEST_ASSERT_TRUE((size_t)written < bufferSize);
}
#endif

/* 按返回类型及回退选项检查生成 C，再执行 Unix AOT 共享库。 */
static void run_aot_c_typed_direct_call_u64_smoke_with_options(
        const SZrAotTypedDirectCallU64SmokeCase *testCase,
        const char *returnBoundaryNeedle,
        const char *forbiddenReturnBoundaryNeedle,
        EZrValueType expectedValueType,
        TZrBool allowRuntimeCallFallbacks) {
#if !defined(ZR_PLATFORM_UNIX)
    (void)testCase;
    (void)returnBoundaryNeedle;
    (void)forbiddenReturnBoundaryNeedle;
    (void)expectedValueType;
    (void)allowRuntimeCallFallbacks;
    TEST_IGNORE_MESSAGE("AOT C typed direct-call u64 smoke currently validates the Unix shared-library path");
#else
    SZrState *state;
    SZrFunction *function;
    SZrLibrary_Project *project;
    SZrBinaryWriterOptions binaryOptions;
    SZrAotWriterOptions aotOptions;
    SZrTypeValue result;
    TZrBytePtr embeddedBlob = ZR_NULL;
    TZrSize embeddedBlobLength = 0u;
    TZrChar zroHash[ZR_STABLE_HASH_HEX_BUFFER_LENGTH];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];
    TZrChar zroPath[ZR_TESTS_PATH_MAX];
    TZrChar generatedCPath[ZR_TESTS_PATH_MAX];
    TZrChar sharedLibraryPath[ZR_TESTS_PATH_MAX];
    char sourceDirectory[ZR_TESTS_PATH_MAX];
    char binaryDirectory[ZR_TESTS_PATH_MAX];
    char generatedCDirectory[ZR_TESTS_PATH_MAX];
    char sharedLibraryDirectory[ZR_TESTS_PATH_MAX];
    char projectJson[512];
    char *generatedCText;
    char command[4096];

    TEST_ASSERT_NOT_NULL(testCase);
    TEST_ASSERT_NOT_NULL(testCase->source);
    TEST_ASSERT_NOT_NULL(testCase->projectName);
    TEST_ASSERT_NOT_NULL(testCase->projectDirectory);
    TEST_ASSERT_NOT_NULL(testCase->artifactName);
    TEST_ASSERT_NOT_NULL(testCase->forwardDeclNeedle);
    TEST_ASSERT_NOT_NULL(testCase->definitionNeedle);
    TEST_ASSERT_NOT_NULL(testCase->returnNeedle);
    TEST_ASSERT_NOT_NULL(testCase->directCallMarkerNeedle);
    TEST_ASSERT_NOT_NULL(testCase->directCallNeedle);
    TEST_ASSERT_NOT_NULL(testCase->syncMarkerNeedle);

    format_aot_c_typed_direct_call_u64_path(sourceDirectory,
                                            sizeof(sourceDirectory),
                                            testCase->projectDirectory,
                                            "src");
    format_aot_c_typed_direct_call_u64_path(binaryDirectory,
                                            sizeof(binaryDirectory),
                                            testCase->projectDirectory,
                                            "bin");
    format_aot_c_typed_direct_call_u64_path(generatedCDirectory,
                                            sizeof(generatedCDirectory),
                                            testCase->projectDirectory,
                                            "bin/aot_c/src");
    format_aot_c_typed_direct_call_u64_path(sharedLibraryDirectory,
                                            sizeof(sharedLibraryDirectory),
                                            testCase->projectDirectory,
                                            "bin/aot_c/lib");

    TEST_ASSERT_TRUE(snprintf(projectJson,
                              sizeof(projectJson),
                              "{\"name\":\"%s\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}",
                              testCase->projectName) > 0);

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    /* BUG: 针脚断言失败漏 generatedCText/function；执行阶段失败跳过 project/blob/state 清理。 */
    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, testCase->source, "main.zr");
    TEST_ASSERT_NOT_NULL(function);

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_c_typed_direct_call_u64",
                                                       testCase->projectDirectory,
                                                       testCase->artifactName,
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_c_typed_direct_call_u64",
                                                       sourceDirectory,
                                                       "main",
                                                       ".zr",
                                                       sourcePath,
                                                       sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_c_typed_direct_call_u64",
                                                       binaryDirectory,
                                                       "main",
                                                       ".zro",
                                                       zroPath,
                                                       sizeof(zroPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_c_typed_direct_call_u64",
                                                       generatedCDirectory,
                                                       "main",
                                                       ".c",
                                                       generatedCPath,
                                                       sizeof(generatedCPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_c_typed_direct_call_u64",
                                                       sharedLibraryDirectory,
                                                       "zrvm_aot_main",
                                                       ".so",
                                                       sharedLibraryPath,
                                                       sizeof(sharedLibraryPath)));

    write_text_file_or_fail(projectPath, projectJson);
    write_text_file_or_fail(sourcePath, testCase->source);

    memset(&binaryOptions, 0, sizeof(binaryOptions));
    binaryOptions.moduleName = "main";
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteBinaryFileWithOptions(state, function, zroPath, &binaryOptions));
    hash_file_or_fail(zroPath, zroHash, sizeof(zroHash));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(zroPath, &embeddedBlob, &embeddedBlobLength));
    TEST_ASSERT_NOT_NULL(embeddedBlob);
    TEST_ASSERT_GREATER_THAN_UINT64(0u, embeddedBlobLength);

    memset(&aotOptions, 0, sizeof(aotOptions));
    aotOptions.moduleName = "main";
    aotOptions.inputKind = ZR_AOT_INPUT_KIND_BINARY;
    aotOptions.inputHash = zroHash;
    aotOptions.embeddedModuleBlob = embeddedBlob;
    aotOptions.embeddedModuleBlobLength = embeddedBlobLength;
    aotOptions.requireExecutableLowering = ZR_TRUE;
    aotOptions.requireFullAot = testCase->requireFullAot;
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotCFileWithOptions(state, function, generatedCPath, &aotOptions));

    generatedCText = read_text_file_owned_or_fail(generatedCPath);
    TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->forwardDeclNeedle));
    TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->definitionNeedle));
    TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->returnNeedle));
    TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->directCallMarkerNeedle));
    if (testCase->fullAotDirectCallMarkerNeedle != ZR_NULL) {
        TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->fullAotDirectCallMarkerNeedle));
    }
    TEST_ASSERT_NOT_NULL(strstr(generatedCText, testCase->directCallNeedle));
    if (returnBoundaryNeedle != ZR_NULL) {
        TEST_ASSERT_NOT_NULL(strstr(generatedCText, returnBoundaryNeedle));
    }
    if (forbiddenReturnBoundaryNeedle != ZR_NULL) {
        TEST_ASSERT_NULL(strstr(generatedCText, forbiddenReturnBoundaryNeedle));
    }
    TEST_ASSERT_NULL(strstr(generatedCText, testCase->syncMarkerNeedle));
    TEST_ASSERT_NULL(strstr(generatedCText, "SZrTypeValue *zr_aot_typed_destination"));
    TEST_ASSERT_NULL(strstr(generatedCText, "ZR_VALUE_FAST_SET(zr_aot_typed_destination,"));
    if (testCase->forbidTypedDirectCallMetadataGuard) {
        TEST_ASSERT_NULL(strstr(generatedCText, "ZrLibrary_AotRuntime_CanUseTypedDirectCall(state, &frame,"));
        TEST_ASSERT_NULL(strstr(generatedCText, "ZrLibrary_AotRuntime_DeoptTypedDirectCall(state,"));
        assert_no_sync_in_typed_fast_path(generatedCText, testCase->fullAotDirectCallMarkerNeedle,
                                       "ZrLibrary_AotRuntime_SyncUnsignedIntLocal(state, &frame,");
    }
    if (!allowRuntimeCallFallbacks) {
        TEST_ASSERT_NULL(strstr(generatedCText, "ZrLibrary_AotRuntime_CallStaticDirect(state,"));
        TEST_ASSERT_NULL(strstr(generatedCText, "ZrLibrary_AotRuntime_CallStackValue(state,"));
    }
    free(generatedCText);

    snprintf(command,
             sizeof(command),
             "\"%s\" -std=c11 -g -fPIC -shared -DZR_PLATFORM_UNIX -DZR_DEBUG "
             "-I\"%s/zr_vm_common/include\" "
             "-I\"%s/zr_vm_core/include\" "
             "-I\"%s/zr_vm_library/include\" "
             "\"%s\" "
             "-L\"%s\" -Wl,-rpath,\"%s\" -Wl,--no-undefined "
             ZR_TESTS_AOT_C_RUNTIME_LINK_FLAGS
             "-o \"%s\"",
             ZR_VM_TESTS_C_COMPILER,
             ZR_VM_TESTS_REPO_ROOT,
             ZR_VM_TESTS_REPO_ROOT,
             ZR_VM_TESTS_REPO_ROOT,
             generatedCPath,
             ZR_VM_TESTS_BUILD_LIB_DIR,
             ZR_VM_TESTS_BUILD_LIB_DIR,
             sharedLibraryPath);
    TEST_ASSERT_EQUAL_INT(0, run_command_expect_success(command));

    ZrCore_Function_Free(state, function);
    function = ZR_NULL;

    project = ZrLibrary_Project_New(state, (TZrNativeString)projectJson, (TZrNativeString)projectPath);
    TEST_ASSERT_NOT_NULL(project);
    state->global->userData = project;
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_ConfigureGlobal(state->global,
                                                          ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                                                          ZR_TRUE));

    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &result),
                             ZrLibrary_AotRuntime_GetLastError(state->global));
    if (expectedValueType == ZR_VALUE_TYPE_UINT64) {
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_UNSIGNED_INT(result.type));
        TEST_ASSERT_EQUAL_UINT64((TZrUInt64)testCase->expectedResult, result.value.nativeObject.nativeUInt64);
    } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(result.type)) {
        TEST_ASSERT_EQUAL_UINT64((TZrUInt64)testCase->expectedResult, result.value.nativeObject.nativeUInt64);
    } else {
        TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(result.type));
        TEST_ASSERT_EQUAL_INT64(testCase->expectedResult, result.value.nativeObject.nativeInt64);
    }
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                          ZrLibrary_AotRuntime_GetExecutedVia(state->global));

    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    free(embeddedBlob);
    ZrTests_Runtime_State_Destroy(state);
#endif
}

/* 常规 u64 用例不额外要求返回边界，并禁止运行时调用回退。 */
static void run_aot_c_typed_direct_call_u64_smoke(const SZrAotTypedDirectCallU64SmokeCase *testCase) {
    run_aot_c_typed_direct_call_u64_smoke_with_options(testCase,
                                                       ZR_NULL,
                                                       ZR_NULL,
                                                       ZR_VALUE_TYPE_NULL,
                                                       ZR_FALSE);
}

#endif
