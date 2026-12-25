#include "unity.h"
#include "zr_vm_common/zr_common_conf.h"
#include "harness/aot_c_link_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_common/zr_hash_conf.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"
#include "test_ownership_abrupt_parity_cases.h"
#endif

#ifndef ZR_VM_TESTS_C_COMPILER
#define ZR_VM_TESTS_C_COMPILER "cc"
#endif

#ifndef ZR_VM_TESTS_LLVM_COMPILER
#define ZR_VM_TESTS_LLVM_COMPILER "clang"
#endif

#ifndef ZR_VM_TESTS_REPO_ROOT
#define ZR_VM_TESTS_REPO_ROOT "."
#endif

#ifndef ZR_VM_TESTS_BUILD_LIB_DIR
#define ZR_VM_TESTS_BUILD_LIB_DIR "lib"
#endif

/* 同一源码分别跑 C/LLVM 共享库，断言运行结果及实际执行后端。 */
/* Unity 每例初始化钩子；本套件不保留跨例状态。 */
void setUp(void) {}

/* Unity 每例收尾钩子；当前不执行自动资源回收。 */
void tearDown(void) {}

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
/* 覆盖弱接收者存活、失效、可选调用与异常参数求值。 */
static const char *receiver_guard_source(void) {
    return "resource class Service {\n"
           "    pub const fn add(value: int): int { return value + 10; }\n"
           "    pub const @call(value: int): int {\n"
           "        if (value == 99) { throw \"receiver guard callable failure\"; }\n"
           "        return value + 20;\n"
           "    }\n"
           "    pub const fn explode(): int { throw \"receiver guard suffix failure\"; }\n"
           "}\n"
           "fn failIfEvaluated(): int { throw \"receiver guard evaluated arguments\"; }\n"
           "fn tailCall(target: Weak<Service>, value: int): int { return target(value); }\n"
           "fn run(): int {\n"
           "    var seed = own Service();\n"
           "    var shared = share(seed);\n"
           "    var weak = degrade(shared);\n"
           "    var live = weak?.add(1);\n"
           "    var liveCallable = weak?.(2);\n"
           "    var observed = 0;\n"
           "    if (live != null) { observed = 10; }\n"
           "    if (liveCallable == 22) { observed = observed + 100; }\n"
           "    var suffixCaught = false;\n"
           "    try { weak.explode(); }\n"
           "    catch (error) { suffixCaught = true; }\n"
           "    var callableSuffixCaught = false;\n"
           "    try { weak(99); }\n"
           "    catch (error) { callableSuffixCaught = true; }\n"
           "    var tailCallableCaught = false;\n"
           "    try { tailCall(weak, 99); }\n"
           "    catch (error) { tailCallableCaught = true; }\n"
           "    drop(shared);\n"
           "    var afterSuffixThrow = wake(weak);\n"
           "    var suffixWakeReleased = afterSuffixThrow == null;\n"
           "    var expired = weak?.add(failIfEvaluated());\n"
           "    var expiredCallable = weak?.(failIfEvaluated());\n"
           "    var caught = 0;\n"
           "    try { weak.add(failIfEvaluated()); }\n"
           "    catch (error: NullReferenceError) { caught = 1; }\n"
           "    var callableCaught = 0;\n"
           "    try { weak(failIfEvaluated()); }\n"
           "    catch (error: NullReferenceError) { callableCaught = 1; }\n"
           "    if (suffixCaught && callableSuffixCaught && tailCallableCaught && suffixWakeReleased &&\n"
           "        expired == null && expiredCallable == null) {\n"
           "        return observed + caught + callableCaught + 999;\n"
           "    }\n"
           "    return 0;\n"
           "}\n"
           "return run();\n";
}

/* 覆盖所有权内建操作及弱引用到期后的唤醒结果。 */
static const char *ownership_intrinsics_source(void) {
    return "resource class Box {}\n"
           "fn run(): int {\n"
           "    var owner = own Box();\n"
           "    var shared = share(owner);\n"
           "    var weak = degrade(shared);\n"
           "    var awakened = wake(weak);\n"
           "    var gcOwner = own Box();\n"
           "    var gcBox = intoGc(gcOwner);\n"
           "    var allLive = awakened != null && gcBox != null;\n"
           "    drop(awakened);\n"
           "    drop(shared);\n"
           "    var expired = wake(weak);\n"
           "    if (allLive && expired == null) { return 1; }\n"
           "    return 0;\n"
           "}\n"
           "return run();\n";
}

/* 以同名成员验证可选成员调用不会误走所有权 intrinsic。 */
static const char *intrinsic_named_members_source(void) {
    return "resource class Service {\n"
           "    pub const fn share(): int { return 1; }\n"
           "    pub const fn degrade(): int { return 2; }\n"
           "    pub const fn wake(): int { return 4; }\n"
           "    pub const fn intoGc(): int { return 8; }\n"
           "    pub const fn drop(): int { return 16; }\n"
           "}\n"
           "fn run(): int {\n"
           "    var seed = own Service();\n"
           "    var shared = share(seed);\n"
           "    var weak = degrade(shared);\n"
           "    var mask = 0;\n"
           "    if (weak?.share() == 1) { mask = mask + 1; }\n"
           "    if (weak?.degrade() == 2) { mask = mask + 2; }\n"
           "    if (weak?.wake() == 4) { mask = mask + 4; }\n"
           "    if (weak?.intoGc() == 8) { mask = mask + 8; }\n"
           "    if (weak?.drop() == 16) { mask = mask + 16; }\n"
           "    drop(shared);\n"
           "    if (weak?.share() == null) { mask = mask + 32; }\n"
           "    return mask;\n"
           "}\n"
           "return run();\n";
}

/* 组合泛型引用和标量槽复制、分支合流及覆盖写入场景。 */
static const char *scalar_stack_copy_overwrite_source(void) {
    return "class Box {\n"
           "    pub var value: int;\n"
           "    pub @constructor(value: int) { this.value = value; }\n"
           "}\n"
           "fn identity<T>(value: T): T { return value; }\n"
           "fn overwriteScalar(): object {\n"
           "    var value: object = 0;\n"
           "    var copied: object = value;\n"
           "    value = new Box(7);\n"
           "    copied = value;\n"
           "    return copied;\n"
           "}\n"
           "fn copyScalarAcrossJoin(flag: bool): int {\n"
           "    var source: int = 1;\n"
           "    if (flag) { source = 7; } else { source = 7; }\n"
           "    var first: int = source;\n"
           "    var second: int = first;\n"
           "    if (second == 7) { return second; }\n"
           "    return 94;\n"
           "}\n"
           "fn copyScalarParameter(value: int): int {\n"
           "    var mixed: object = true;\n"
           "    mixed = value;\n"
           "    var copied: int = mixed;\n"
           "    if (copied == value) { return copied; }\n"
           "    return 95;\n"
           "}\n"
           "fn copyAcrossMixedJoin(flag: bool): object {\n"
           "    var source: object = <object> 1;\n"
           "    if (flag) { source = <object> 7; }\n"
           "    else { source = <object> new Box(8); }\n"
           "    var copied: object = source;\n"
           "    return copied;\n"
           "}\n"
           "fn copyScalarLoop(limit: int): int {\n"
           "    var source: int = 1;\n"
           "    var index = 0;\n"
           "    while (index < limit) {\n"
           "        source = index + 2;\n"
           "        index = index + 1;\n"
           "    }\n"
           "    var first: int = source;\n"
           "    var second: int = first;\n"
           "    return second;\n"
           "}\n"
           "var mixed = 0;\n"
           "if (identity<bool>(true)) { mixed = identity<int>(3); }\n"
           "if (!identity<bool>(false)) { mixed = mixed + 4; }\n"
           "if (mixed != 7) { return 90; }\n"
           "if (copyScalarAcrossJoin(true) != 7) { return 92; }\n"
           "if (copyScalarAcrossJoin(false) != 7) { return 93; }\n"
           "if (copyScalarParameter(8) != 8) { return 96; }\n"
           "if (copyAcrossMixedJoin(false) == null) { return 97; }\n"
           "if (copyScalarLoop(3) != 4) { return 98; }\n"
           "if (overwriteScalar().value == 7) { return 7; }\n"
           "return 91;\n";
}

/* 将各脚本夹具编译为生成器输入。 */
static SZrFunction *compile_source(SZrState *state, const char *source) {
    SZrString *sourceName;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(source);
    sourceName = ZrCore_String_Create(state,
                                      (TZrNativeString)"main.zr",
                                      strlen("main.zr"));
    TEST_ASSERT_NOT_NULL(sourceName);
    return ZrParser_Source_Compile(state, source, strlen(source), sourceName);
}

/* 写入 ZRP 和源文件，供共享库加载路径读取。 */
static void write_text_file_or_fail(const TZrChar *path, const char *text) {
    FILE *file;

    TEST_ASSERT_NOT_NULL(path);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(path));
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL_size_t(strlen(text), fwrite(text, 1, strlen(text), file));
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
}

/* 读取生成 C 文本，供局部函数源码合同断言。 */
static char *read_text_file_or_fail(const TZrChar *path) {
    FILE *file;
    long fileSize;
    char *text;

    TEST_ASSERT_NOT_NULL(path);
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL_INT(0, fseek(file, 0, SEEK_END));
    fileSize = ftell(file);
    TEST_ASSERT_GREATER_OR_EQUAL_INT64(0, fileSize);
    TEST_ASSERT_EQUAL_INT(0, fseek(file, 0, SEEK_SET));
    text = (char *)malloc((size_t)fileSize + 1u);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL_size_t((size_t)fileSize, fread(text, 1u, (size_t)fileSize, file));
    text[fileSize] = '\0';
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
    return text;
}

/* 对生成文件执行整体片段断言。 */
static void assert_text_file_contains(const TZrChar *path, const char *needle) {
    char *text;

    TEST_ASSERT_NOT_NULL(needle);
    text = read_text_file_or_fail(path);
    TEST_ASSERT_NOT_NULL(strstr(text, needle));
    free(text);
}

/* Slot numbers depend on the optimizer, so a missing copy is only explained by the copies that are there. */
static void print_generated_stack_copies(const char *text) {
    const char *line = text;

    while (*line != '\0') {
        const char *end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        char buffer[256];

        if (length < sizeof(buffer)) {
            memcpy(buffer, line, length);
            buffer[length] = '\0';
            if (strncmp(buffer, "static TZrInt64 zr_aot_fn_", strlen("static TZrInt64 zr_aot_fn_")) == 0 ||
                strstr(buffer, "ZrLibrary_AotRuntime_") != NULL || strstr(buffer, "/* zr_aot_") != NULL) {
                printf("%s\n", buffer);
            }
        }
        line += length + (end != NULL ? 1u : 0u);
    }
}

/* 截取 anchor 所在的生成函数，限制必需/禁止片段的搜索范围。 */
static void assert_text_file_function_contract(const TZrChar *path,
                                               const char *anchorNeedle,
                                               const char *requiredNeedle,
                                               const char *forbiddenNeedle) {
    static const char functionNeedle[] = "static TZrInt64 zr_aot_fn_";
    char *text = read_text_file_or_fail(path);
    char *anchor;
    char *functionStart = NULL;
    char *functionEnd;
    char *candidate;

    TEST_ASSERT_NOT_NULL(anchorNeedle);
    anchor = strstr(text, anchorNeedle);
    if (anchor == NULL) {
        print_generated_stack_copies(text);
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(anchor, anchorNeedle);
    candidate = strstr(text, functionNeedle);
    while (candidate != NULL && candidate <= anchor) {
        functionStart = candidate;
        candidate = strstr(candidate + strlen(functionNeedle), functionNeedle);
    }
    TEST_ASSERT_NOT_NULL(functionStart);
    functionEnd = candidate;
    if (functionEnd == NULL) {
        functionEnd = strstr(anchor, "static const SZrAotCodeRegistration");
    }
    TEST_ASSERT_NOT_NULL(functionEnd);
    *functionEnd = '\0';
    if (requiredNeedle != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(functionStart, requiredNeedle));
    }
    if (forbiddenNeedle != NULL) {
        TEST_ASSERT_NULL(strstr(functionStart, forbiddenNeedle));
    }
    free(text);
}

/* 为嵌入 ZRO 计算稳定输入哈希。 */
static void hash_file_or_fail(const TZrChar *path,
                              TZrChar *buffer,
                              TZrSize bufferSize) {
    FILE *file;
    TZrByte chunk[ZR_STABLE_HASH_FILE_CHUNK_BUFFER_LENGTH];
    TZrUInt64 hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;
    TZrSize readSize;

    TEST_ASSERT_NOT_NULL(path);
    TEST_ASSERT_NOT_NULL(buffer);
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    while ((readSize = fread(chunk, 1, sizeof(chunk), file)) > 0u) {
        for (TZrSize index = 0u; index < readSize; index++) {
            hash ^= chunk[index];
            hash *= ZR_STABLE_HASH_FNV1A64_PRIME;
        }
    }
    TEST_ASSERT_TRUE(feof(file));
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
    snprintf(buffer,
             bufferSize,
             ZR_STABLE_HASH_HEX_PRINTF_FORMAT,
             (unsigned long long)hash);
}

/* 执行平台编译器命令并在失败时保留命令文本。 */
static int run_command_expect_success(const char *command) {
    int result;

    TEST_ASSERT_NOT_NULL(command);
    result = system(command);
    if (result != 0) {
        printf("Command failed with status %d:\n%s\n", result, command);
    }
    return result;
}

/* 生成二进制和 C/LLVM 代码，链接共享库后验证结果及后端标记。 */
/* BUG: Unity 失败跳转绕过末尾的 project、embeddedBlob 和 state 清理。 */
static void execute_source_backend(const char *source,
                                   TZrInt64 expectedResult,
                                   EZrAotBackendKind backendKind,
                                   EZrLibraryProjectExecutionMode executionMode,
                                   EZrLibraryExecutedVia expectedExecutedVia,
                                   const char *artifactName,
                                   const char *backendDirectory) {
    const char *projectJson =
            "{"
            "\"name\":\"aot-receiver-guard-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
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
    TZrChar generatedPath[ZR_TESTS_PATH_MAX];
    TZrChar sharedLibraryPath[ZR_TESTS_PATH_MAX];
    TZrChar generatedDirectory[ZR_TESTS_PATH_MAX];
    TZrChar libraryDirectory[ZR_TESTS_PATH_MAX];
    char command[4096];

#if defined(ZR_VM_TESTS_AOT_NATIVE)
    /* This executable runs the LLVM cases through the in-tree object writer. */
    char nativeArtifactName[128];
    if (backendKind != ZR_AOT_BACKEND_KIND_LLVM) {
        ZrTests_Runtime_State_Destroy(state);
        TEST_IGNORE_MESSAGE("C cases run in the C/LLVM executable");
    }
    backendKind = ZR_AOT_BACKEND_KIND_NATIVE;
    executionMode = ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_NATIVE;
    expectedExecutedVia = ZR_LIBRARY_EXECUTED_VIA_AOT_NATIVE;
    backendDirectory = "aot_native";
    snprintf(nativeArtifactName, sizeof(nativeArtifactName), "native_%s", artifactName);
    artifactName = nativeArtifactName;
#endif
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source);
    TEST_ASSERT_NOT_NULL(function);

    snprintf(generatedDirectory,
             sizeof(generatedDirectory),
             "runtime_project/bin/%s/src",
             backendDirectory);
    snprintf(libraryDirectory,
             sizeof(libraryDirectory),
             "runtime_project/bin/%s/lib",
             backendDirectory);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(artifactName,
                                                       "runtime_project",
                                                       "receiver_guard",
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(artifactName,
                                                       "runtime_project/src",
                                                       "main",
                                                       ".zr",
                                                       sourcePath,
                                                       sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(artifactName,
                                                       "runtime_project/bin",
                                                       "main",
                                                       ".zro",
                                                       zroPath,
                                                       sizeof(zroPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(artifactName,
                                                       generatedDirectory,
                                                       "main",
                                                       backendKind == ZR_AOT_BACKEND_KIND_C        ? ".c"
                                                       : backendKind == ZR_AOT_BACKEND_KIND_NATIVE ? ".o"
                                                                                                   : ".ll",
                                                       generatedPath,
                                                       sizeof(generatedPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(artifactName,
                                                       libraryDirectory,
                                                       "zrvm_aot_main",
                                                       ZR_TESTS_AOT_LIBRARY_EXTENSION,
                                                       sharedLibraryPath,
                                                       sizeof(sharedLibraryPath)));

    write_text_file_or_fail(projectPath, projectJson);
    write_text_file_or_fail(sourcePath, source);

    memset(&binaryOptions, 0, sizeof(binaryOptions));
    binaryOptions.moduleName = "main";
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteBinaryFileWithOptions(state,
                                                               function,
                                                               zroPath,
                                                               &binaryOptions));
    hash_file_or_fail(zroPath, zroHash, sizeof(zroHash));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(zroPath,
                                          &embeddedBlob,
                                          &embeddedBlobLength));
    TEST_ASSERT_NOT_NULL(embeddedBlob);
    TEST_ASSERT_GREATER_THAN_UINT64(0u, embeddedBlobLength);

    memset(&aotOptions, 0, sizeof(aotOptions));
    aotOptions.moduleName = "main";
    aotOptions.inputKind = ZR_AOT_INPUT_KIND_BINARY;
    aotOptions.inputHash = zroHash;
    aotOptions.embeddedModuleBlob = embeddedBlob;
    aotOptions.embeddedModuleBlobLength = embeddedBlobLength;
    aotOptions.requireExecutableLowering = ZR_TRUE;
    if (backendKind == ZR_AOT_BACKEND_KIND_C) {
        TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotCFileWithOptions(state,
                                                                 function,
                                                                 generatedPath,
                                                                 &aotOptions));
        snprintf(command,
                 sizeof(command),
                 "\"%s\" -std=c11 -fPIC -shared " ZR_TESTS_AOT_PLATFORM_FLAG " -DZR_DEBUG "
                 "-I\"%s/zr_vm_common/include\" "
                 "-I\"%s/zr_vm_core/include\" "
                 "-I\"%s/zr_vm_library/include\" "
                 "\"%s\" -L\"%s\" -Wl,-rpath,\"%s\" " ZR_TESTS_AOT_LINK_FLAGS "-o \"%s\"",
                 ZR_VM_TESTS_C_COMPILER,
                 ZR_VM_TESTS_REPO_ROOT,
                 ZR_VM_TESTS_REPO_ROOT,
                 ZR_VM_TESTS_REPO_ROOT,
                 generatedPath,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 sharedLibraryPath);
    } else if (backendKind == ZR_AOT_BACKEND_KIND_NATIVE) {
        TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotObjectFileWithOptions(state,
                                                                      function,
                                                                      generatedPath,
                                                                      &aotOptions));
        snprintf(command,
                 sizeof(command),
                 "\"%s\" -shared \"%s\" -L\"%s\" -Wl,-rpath,\"%s\" " ZR_TESTS_AOT_LINK_FLAGS "-o \"%s\"",
                 ZR_VM_TESTS_C_COMPILER,
                 generatedPath,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 sharedLibraryPath);
    } else {
        TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotLlvmFileWithOptions(state,
                                                                    function,
                                                                    generatedPath,
                                                                    &aotOptions));
        snprintf(command,
                 sizeof(command),
                 "\"%s\" " ZR_VM_TESTS_LLVM_POINTER_FLAGS " -fPIC -shared \"%s\" "
                 "-L\"%s\" -Wl,-rpath,\"%s\" " ZR_TESTS_AOT_LINK_FLAGS "-o \"%s\"",
                 ZR_VM_TESTS_LLVM_COMPILER,
                 generatedPath,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 ZR_VM_TESTS_BUILD_LIB_DIR,
                 sharedLibraryPath);
    }
    TEST_ASSERT_EQUAL_INT(0, run_command_expect_success(command));

    ZrCore_Function_Free(state, function);
    project = ZrLibrary_Project_New(state,
                                    (TZrNativeString)projectJson,
                                    (TZrNativeString)projectPath);
    TEST_ASSERT_NOT_NULL(project);
    state->global->userData = project;
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_ConfigureGlobal(state->global,
                                                          executionMode,
                                                          ZR_TRUE));

    ZrCore_Value_ResetAsNull(&result);
    TZrBool executed = ZrLibrary_AotRuntime_ExecuteEntry(state, backendKind, &result);
    if (!executed) {
        char diagnostic[1024];
        const char *error = ZrLibrary_AotRuntime_GetLastError(state->global);
        if (state->hasCurrentException) ZrCore_Exception_PrintUnhandled(state, &state->currentException, stderr);
        snprintf(diagnostic, sizeof(diagnostic), "%s (thread status %d; pending exception %d): %s", artifactName,
                 (int)state->threadStatus, (int)state->hasCurrentException,
                 error && *error ? error : "AOT entry failed without a diagnostic");
        TEST_FAIL_MESSAGE(diagnostic);
    }
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(result.type));
    TEST_ASSERT_EQUAL_INT64(expectedResult, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(expectedExecutedVia,
                          ZrLibrary_AotRuntime_GetExecutedVia(state->global));

    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    free(embeddedBlob);
    ZrTests_Runtime_State_Destroy(state);
}
#endif

/* C AOT 验证弱接收者 optional 与直接调用的求值边界。 */
static void test_aot_c_receiver_guards_execute_optional_and_direct_contracts(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT receiver-guard shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(receiver_guard_source(),
                           1111,
                           ZR_AOT_BACKEND_KIND_C,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           "aot_c_receiver_guard_shared_library",
                           "aot_c");
#endif
}

/* LLVM AOT 复核同一弱接收者脚本。 */
static void test_aot_llvm_receiver_guards_execute_optional_and_direct_contracts(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT receiver-guard shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(receiver_guard_source(),
                           1111,
                           ZR_AOT_BACKEND_KIND_LLVM,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                           "aot_llvm_receiver_guard_shared_library",
                           "aot_llvm");
#endif
}

/* C AOT 验证所有权 intrinsic 的运行结果。 */
static void test_aot_c_ownership_intrinsics_execute_all_operations(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT ownership-intrinsic shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(ownership_intrinsics_source(),
                           1,
                           ZR_AOT_BACKEND_KIND_C,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           "aot_c_ownership_intrinsic_shared_library",
                           "aot_c");
#endif
}

/* LLVM AOT 复核所有权 intrinsic 的运行结果。 */
static void test_aot_llvm_ownership_intrinsics_execute_all_operations(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT ownership-intrinsic shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(ownership_intrinsics_source(),
                           1,
                           ZR_AOT_BACKEND_KIND_LLVM,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                           "aot_llvm_ownership_intrinsic_shared_library",
                           "aot_llvm");
#endif
}

/* C AOT 验证同名普通成员经可选分派执行。 */
static void test_aot_c_optional_intrinsic_named_members_use_normal_dispatch(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT intrinsic-named member smoke validates the Unix toolchain path");
#else
    execute_source_backend(intrinsic_named_members_source(),
                           63,
                           ZR_AOT_BACKEND_KIND_C,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           "aot_c_intrinsic_named_member_shared_library",
                           "aot_c");
#endif
}

/* LLVM AOT 复核同名普通成员的可选分派。 */
static void test_aot_llvm_optional_intrinsic_named_members_use_normal_dispatch(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT intrinsic-named member smoke validates the Unix toolchain path");
#else
    execute_source_backend(intrinsic_named_members_source(),
                           63,
                           ZR_AOT_BACKEND_KIND_LLVM,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                           "aot_llvm_intrinsic_named_member_shared_library",
                           "aot_llvm");
#endif
}

/* C AOT 对照共享的 VM 清理预期值验证突发退出。 */
static void test_aot_c_ownership_abrupt_cleanup_matches_vm(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT abrupt-cleanup shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(ownership_abrupt_parity_source(),
                           ZR_TEST_OWNERSHIP_ABRUPT_PARITY_EXPECTED,
                           ZR_AOT_BACKEND_KIND_C,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           "aot_c_ownership_abrupt_cleanup",
                           "aot_c");
#endif
}

/* LLVM AOT 对照相同的 VM 清理预期值验证突发退出。 */
static void test_aot_llvm_ownership_abrupt_cleanup_matches_vm(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT abrupt-cleanup shared-library smoke validates the Unix toolchain path");
#else
    execute_source_backend(ownership_abrupt_parity_source(),
                           ZR_TEST_OWNERSHIP_ABRUPT_PARITY_EXPECTED,
                           ZR_AOT_BACKEND_KIND_LLVM,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                           "aot_llvm_ownership_abrupt_cleanup",
                           "aot_llvm");
#endif
}

/* C AOT 验证混合槽覆盖，并检查生成函数的复制源码片段。 */
static void test_aot_c_scalar_stack_copy_honors_nonprimitive_overwrite(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT scalar stack-copy smoke validates the Unix toolchain path");
#else
    TZrChar generatedPath[ZR_TESTS_PATH_MAX];

    execute_source_backend(scalar_stack_copy_overwrite_source(),
                           7,
                           ZR_AOT_BACKEND_KIND_C,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           "aot_c_scalar_stack_copy_overwrite",
                           "aot_c");
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "aot_c_scalar_stack_copy_overwrite",
            "runtime_project/bin/aot_c/src",
            "main",
            ".c",
            generatedPath,
            sizeof(generatedPath)));
    assert_text_file_contains(
            generatedPath,
            "/* zr_aot_scalar_stack_copy_i64 dstSlot=2 srcSlot=3 */");
    /* copyAcrossMixedJoin: slot 1 holds an int or a Box, so the copy into slot 3 must go through the runtime. */
    assert_text_file_function_contract(
            generatedPath,
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_GetStack(state, &frame, 3, 1));",
            "ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_GetStack(state, &frame, 3, 1));",
            "/* zr_aot_scalar_stack_copy_i64 dstSlot=3 srcSlot=1 */");
    assert_text_file_function_contract(
            generatedPath,
            "/* zr_aot_scalar_stack_copy_i64 dstSlot=3 srcSlot=4 */",
            "/* zr_aot_scalar_stack_copy_i64 dstSlot=3 srcSlot=4 */",
            NULL);
#endif
}

/* LLVM AOT 复核混合槽覆盖的运行结果。 */
static void test_aot_llvm_scalar_stack_copy_honors_nonprimitive_overwrite(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("AOT scalar stack-copy smoke validates the Unix toolchain path");
#else
    execute_source_backend(scalar_stack_copy_overwrite_source(),
                           7,
                           ZR_AOT_BACKEND_KIND_LLVM,
                           ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                           "aot_llvm_scalar_stack_copy_overwrite",
                           "aot_llvm");
#endif
}


#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
/* The same non-tail, tail and spread sites alternate methods and plain fields.
 * Constants deliberately exercise AOT scalar-argument materialization. */
static const char *optional_receiver_abi_source(void) {
    return "class Actor { pub var n: int = 10; "
           "pub fn id(v: int): int { return this.n + v; } "
           "pub fn sum(a: int, b: int): int { return this.n + a + b; } }\n"
           "class Callable { pub var n: int = 10; pub @call(v: int): int { return this.n + v; } }\n"
           "fn plain(v: int): int { return v; }\n"
           "fn sum(a: int, b: int): int { return a + b; }\n"
           "fn invoke(o) { var v = o.id(31); return v; }\n"
           "fn tail(o) { return o.id(32); }\n"
           "fn invokeSum(o) { var v = o.sum(2, 3); return v; }\n"
           "fn tailSum(o) { return o.sum(4, 5); }\n"
           "fn spread(o, xs) { return o.sum(2, ...xs); }\n"
           "var actor = new Actor(); var field = { id: plain, sum: sum };\n"
           "if (invoke(actor) != 41 || invoke(field) != 31) { throw 1; }\n"
           "if (tail(actor) != 42 || tail(field) != 32) { throw 2; }\n"
           "if (invokeSum(actor) != 15 || invokeSum(field) != 5) { throw 5; }\n"
           "if (tailSum(actor) != 19 || tailSum(field) != 9) { throw 6; }\n"
           "if (spread(actor, [3]) != 15 || spread(field, [3]) != 5) { throw 3; }\n"
           "var callableField = { id: new Callable() };\n"
           "if (invoke(callableField) != 41 || tail(callableField) != 42) { throw 4; }\n"
           "return 7;\n";
}
#endif

static void test_aot_c_optional_receiver_abi(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(optional_receiver_abi_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "r5ub_optional_receiver_c", "aot_c");
#endif
}

static void test_aot_llvm_optional_receiver_abi(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(optional_receiver_abi_source(), 7, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "r5ub_optional_receiver_llvm", "aot_llvm");
#endif
}

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
/* f02: the callable argument reuses a temp made scalar by unrelated arithmetic. */
static const char *cached_call_argument_liveness_source(void) {
    return "fn addFour(value: int): int { return value + 4; }\n"
           "fn apply(cb, x: int) { var y = x * 2 + 1; var r = cb(3); "
           "if (y != 5) { throw y; } return r; }\n"
           "return apply(addFour, 2);\n";
}

/* r01/r01b: index and staged receiver reuse a slot, with and without arguments. */
static const char *container_element_method_source(void) {
    return "class Counter { pub var n: int = 4; "
           "pub fn add(v: int) { this.n = this.n + v; } }\n"
           "fn poke(xs) { xs[0].add(3); }\n"
           "var counter = new Counter(); poke([counter]); return counter.n;\n";
}

static const char *container_element_zero_argument_method_source(void) {
    return "class Counter { pub var n: int = 4; "
           "pub fn bump() { this.n = 7; } }\n"
           "fn poke(xs) { xs[0].bump(); }\n"
           "var counter = new Counter(); poke([counter]); return counter.n;\n";
}

/* r03: a plain callable field must not acquire a receiver argument. */
static const char *container_element_callable_field_source(void) {
    return "fn plus4(v: int): int { return v + 4; }\n"
           "fn invoke(xs) { var r = xs[0].f(3); return r; }\n"
           "return invoke([{ f: plus4 }]);\n";
}

/* r01c: the staged argument is an object copy, so no constant follows the receiver. */
static const char *container_element_object_argument_method_source(void) {
    return "class Counter { pub var n: int = 4; "
           "pub fn take(o: Counter) { this.n = o.n + 3; } }\n"
           "fn poke(xs, o) { xs[0].take(o); }\n"
           "var counter = new Counter(); poke([counter], counter); return counter.n;\n";
}

/* Spread: FUNCTION_CALL_SPREAD's argument window reads the staged receiver,
 * independent of the cached dynamic-call liveness rule. */
static const char *container_element_spread_method_source(void) {
    return "class Counter { pub var n: int = 4; "
           "pub fn add2(a: int, b: int) { this.n = this.n + a + b; } }\n"
           "fn poke(xs, ys) { xs[0].add2(1, ...ys); }\n"
           "var counter = new Counter(); poke([counter], [2]); return counter.n;\n";
}
#endif

static void test_scalar_liveness_pins_match_interpreter(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Scalar-liveness pins share the Unix AOT harness");
#else
    const char *sources[] = {
        cached_call_argument_liveness_source(),
        container_element_method_source(),
        container_element_zero_argument_method_source(),
        container_element_callable_field_source(),
        container_element_object_argument_method_source(),
        container_element_spread_method_source()
    };

    for (size_t index = 0u; index < sizeof(sources) / sizeof(sources[0]); index++) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        SZrFunction *function;
        TZrInt64 result = 0;

        TEST_ASSERT_NOT_NULL(state);
        function = compile_source(state, sources[index]);
        TEST_ASSERT_NOT_NULL(function);
        TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
        TEST_ASSERT_EQUAL_INT64(7, result);
        ZrCore_Function_Free(state, function);
        ZrTests_Runtime_State_Destroy(state);
    }
#endif
}

static void check_boxed_receiver_after_scalar(TZrBool llvm) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("generated library checks require the Unix toolchain");
#else
    const char *source = read_text_file_or_fail(ZR_VM_TESTS_REPO_ROOT
            "/tests/fixtures/parser/gd_h2_e5/r5_13_receiver_once_nested_args.zr");
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrFunction *function = compile_source(state, source);
    TZrInt64 expected;
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &expected));
    TEST_ASSERT_EQUAL_INT64(0, expected);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    if (!llvm) execute_source_backend(source, expected, ZR_AOT_BACKEND_KIND_C, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
            ZR_LIBRARY_EXECUTED_VIA_AOT_C, "r5_13_c", "aot_c");
    else execute_source_backend(source, expected, ZR_AOT_BACKEND_KIND_LLVM, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
            ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM, "r5_13_llvm", "aot_llvm");
    free((void *)source);
#endif
}

static void test_generated_signed_zero_modulo_runs_catch_and_finally(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library test requires the Unix toolchain");
#else
    const char *source = "fn probe(x: int, y: int): int { var n: int = 0; "
        "try { n = x % y; } catch (e) { n = 700; } finally { n += 77; } return n; } return probe(5, 0);";
    execute_source_backend(source, 777, ZR_AOT_BACKEND_KIND_C, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C, "aot_c_catch_modulo", "aot_c");
#endif
}

/* A fault leaves its destination unwritten, and catch reads the latest frame
 * values. The expected results are literals: interpreter add and subtract
 * catchability is tracked separately from this ABI. */
static void check_arithmetic_fault_resumes(TZrBool llvm) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library test requires the Unix toolchain");
#else
    static const struct {
        const char *name;
        const char *source;
        TZrInt64 expected;
    } cases[] = {
            {"add", "fn probe(x: int): int { var n: int = 1; try { n = 5; n = x + 1; } "
                    "catch (e) { n = n + 100; } return n; } return probe(9223372036854775807);", 105},
            {"sub", "fn probe(x: int): int { var n: int = 1; try { n = 6; n = x - 2; } "
                    "catch (e) { n = n + 100; } finally { n = n + 1000; } return n; } "
                    "return probe(-9223372036854775807);", 1106},
            {"mul_caller", "fn mul(x: int, y: int): int { return x * y; } "
                           "fn probe(): int { var n: int = 0; try { n = mul(4611686018427387904, 4); } "
                           "catch (e) { n = 7; } finally { n = n + 70; } return n; } return probe();", 77},
            {"grandcaller", "fn mul(x: int, y: int): int { return x * y; } "
                            "fn bridge(x: int, y: int): int { return mul(x, y); } "
                            "fn probe(): int { try { return bridge(4611686018427387904, 4); } "
                            "catch (e) { return 77; } } return probe();", 77},
            {"div_caller", "fn div(x: int, y: int): int { return x / y; } "
                           "fn probe(): int { var n: int = 3; try { n = 4; n = div(5, 0); } "
                           "catch (e) { n = n + 10; } return n; } return probe();", 14},
    };
    TZrUInt32 index;

    for (index = 0u; index < (TZrUInt32)(sizeof(cases) / sizeof(cases[0])); index++) {
        char artifact[64];

        snprintf(artifact, sizeof(artifact), "arith_fault_%s_%s", cases[index].name, llvm ? "llvm" : "c");
        execute_source_backend(cases[index].source, cases[index].expected,
                               llvm ? ZR_AOT_BACKEND_KIND_LLVM : ZR_AOT_BACKEND_KIND_C,
                               llvm ? ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM
                                    : ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                               llvm ? ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM : ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                               artifact, llvm ? "aot_llvm" : "aot_c");
    }
#endif
}

static void check_float_division_contract(TZrBool llvm) {
#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    const char *source = "fn dynamicDiv(x, y) { return x / y; } "
                         "fn typedDiv(x: float, y: float): float { return x / y; } "
                         "let positive = dynamicDiv(1.0, 0.0); let negative = dynamicDiv(-1.0, 0.0); "
                         "if (positive == null || !(positive > 1000.0) || !(negative < -1000.0)) { return 1; } "
                         "if (typedDiv(1.0, 0.0) <= 1000.0) { return 2; } return 42;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrFunction *fn = compile_source(state, source);
    TZrInt64 oracle = 0;
    TEST_ASSERT_NOT_NULL(fn);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, fn, &oracle));
    TEST_ASSERT_EQUAL_INT64(42, oracle);
    ZrCore_Function_Free(state, fn);
    ZrTests_Runtime_State_Destroy(state);
    execute_source_backend(source, oracle, llvm ? ZR_AOT_BACKEND_KIND_LLVM : ZR_AOT_BACKEND_KIND_C,
                           llvm ? ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM : ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           llvm ? ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM : ZR_LIBRARY_EXECUTED_VIA_AOT_C,
                           llvm ? "llvm_div_contract" : "c_div_contract", llvm ? "aot_llvm" : "aot_c");
#else
    TEST_IGNORE_MESSAGE("Generated library test requires Unix");
#endif
}
static void test_float_division_c(void) { check_float_division_contract(ZR_FALSE); }
static void test_float_division_llvm(void) { check_float_division_contract(ZR_TRUE); }

static void test_aot_c_arithmetic_faults_resume_handlers(void) { check_arithmetic_fault_resumes(ZR_FALSE); }
static void test_aot_llvm_arithmetic_faults_resume_handlers(void) { check_arithmetic_fault_resumes(ZR_TRUE); }

static void test_c_boxed_receiver_after_scalar_matches_interpreter(void) { check_boxed_receiver_after_scalar(ZR_FALSE); }
static void test_llvm_boxed_receiver_after_scalar_matches_interpreter(void) { check_boxed_receiver_after_scalar(ZR_TRUE); }

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
/* bump() changes seen through the caller's live slot. The caller must not keep
 * reading an earlier scalar copy of it. */
static const char *captured_scalar_source(void) {
    return "var seen: int = 0;\n"
           "fn bump(value: int): int { seen += 1; return value; }\n"
           "var first: int = bump(3);\n"
           "var second: int = bump(4);\n"
           "return seen + first + second;\n";
}
#endif

static void check_captured_scalar(TZrBool llvm) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("generated library checks require the Unix toolchain");
#else
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInt64 expected;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, captured_scalar_source());
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &expected));
    TEST_ASSERT_EQUAL_INT64(9, expected);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    if (!llvm) execute_source_backend(captured_scalar_source(), expected, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "captured_scalar_c", "aot_c");
    else execute_source_backend(captured_scalar_source(), expected, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "captured_scalar_llvm", "aot_llvm");
#endif
}

static void test_aot_c_captured_scalar_matches_interpreter(void) { check_captured_scalar(ZR_FALSE); }
static void test_aot_llvm_captured_scalar_matches_interpreter(void) { check_captured_scalar(ZR_TRUE); }

/* T1 and r03 use typed v + const, whose LLVM lowering is outside U1. */
static void test_aot_c_cached_call_preserves_receiver_independent_argument_liveness(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(cached_call_argument_liveness_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_f02_c", "aot_c");
#endif
}

static void test_aot_c_container_element_method_stops_at_receiver_redefinition(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_method_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_r01_c", "aot_c");
#endif
}

static void test_aot_llvm_container_element_method(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_method_source(), 7, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "u1_r01_llvm", "aot_llvm");
#endif
}

static void test_aot_c_container_element_zero_argument_method_stops_at_receiver_redefinition(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_zero_argument_method_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_r01b_c", "aot_c");
#endif
}

static void test_aot_llvm_container_element_zero_argument_method(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_zero_argument_method_source(), 7, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "u1_r01b_llvm", "aot_llvm");
#endif
}

static void test_aot_c_container_element_callable_field_stops_at_receiver_redefinition(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_callable_field_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_r03_c", "aot_c");
#endif
}

static void test_aot_c_container_element_object_argument_method_stops_at_receiver_redefinition(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_object_argument_method_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_r01c_c", "aot_c");
#endif
}

static void test_aot_llvm_container_element_object_argument_method(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_object_argument_method_source(), 7, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "u1_r01c_llvm", "aot_llvm");
#endif
}

static void test_aot_c_container_element_spread_method_stops_at_receiver_redefinition(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_spread_method_source(), 7, ZR_AOT_BACKEND_KIND_C,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_LIBRARY_EXECUTED_VIA_AOT_C,
            "u1_spread_c", "aot_c");
#endif
}

static void test_aot_llvm_container_element_spread_method(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    execute_source_backend(container_element_spread_method_source(), 7, ZR_AOT_BACKEND_KIND_LLVM,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM, ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
            "u1_spread_llvm", "aot_llvm");
#endif
}


/* 注册 C 与 LLVM 共享库的接收者守卫及所有权合同用例。 */
static void test_live_aot_ref_field_writeback(void) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    TEST_IGNORE_MESSAGE("Generated library execution uses the Unix dlopen toolchain");
#else
    char *source = read_text_file_or_fail(ZR_VM_TESTS_REPO_ROOT "/tests/fixtures/parser/gd_h2_e4/x7_ref_struct_in_method_param.zr");
    execute_source_backend(source, 0, ZR_AOT_BACKEND_KIND_C, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C,
                           ZR_LIBRARY_EXECUTED_VIA_AOT_C, "live_ref_field_writeback", "aot_c");
    free(source);
#endif
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_live_aot_ref_field_writeback);
    RUN_TEST(test_scalar_liveness_pins_match_interpreter);
    RUN_TEST(test_generated_signed_zero_modulo_runs_catch_and_finally);
    RUN_TEST(test_float_division_c);
    RUN_TEST(test_float_division_llvm);
    RUN_TEST(test_aot_c_arithmetic_faults_resume_handlers);
    RUN_TEST(test_aot_llvm_arithmetic_faults_resume_handlers);
    RUN_TEST(test_c_boxed_receiver_after_scalar_matches_interpreter);
    RUN_TEST(test_llvm_boxed_receiver_after_scalar_matches_interpreter);
    RUN_TEST(test_aot_c_captured_scalar_matches_interpreter);
    RUN_TEST(test_aot_llvm_captured_scalar_matches_interpreter);
    RUN_TEST(test_aot_c_cached_call_preserves_receiver_independent_argument_liveness);
    RUN_TEST(test_aot_c_container_element_method_stops_at_receiver_redefinition);
    RUN_TEST(test_aot_llvm_container_element_method);
    RUN_TEST(test_aot_c_container_element_zero_argument_method_stops_at_receiver_redefinition);
    RUN_TEST(test_aot_llvm_container_element_zero_argument_method);
    RUN_TEST(test_aot_c_container_element_callable_field_stops_at_receiver_redefinition);
    RUN_TEST(test_aot_c_container_element_object_argument_method_stops_at_receiver_redefinition);
    RUN_TEST(test_aot_llvm_container_element_object_argument_method);
    RUN_TEST(test_aot_c_container_element_spread_method_stops_at_receiver_redefinition);
    RUN_TEST(test_aot_llvm_container_element_spread_method);
    RUN_TEST(test_aot_c_optional_receiver_abi);
    RUN_TEST(test_aot_llvm_optional_receiver_abi);
    RUN_TEST(test_aot_c_receiver_guards_execute_optional_and_direct_contracts);
    RUN_TEST(test_aot_llvm_receiver_guards_execute_optional_and_direct_contracts);
    RUN_TEST(test_aot_c_ownership_intrinsics_execute_all_operations);
    RUN_TEST(test_aot_llvm_ownership_intrinsics_execute_all_operations);
    RUN_TEST(test_aot_c_optional_intrinsic_named_members_use_normal_dispatch);
    RUN_TEST(test_aot_llvm_optional_intrinsic_named_members_use_normal_dispatch);
    RUN_TEST(test_aot_c_ownership_abrupt_cleanup_matches_vm);
    RUN_TEST(test_aot_llvm_ownership_abrupt_cleanup_matches_vm);
    RUN_TEST(test_aot_c_scalar_stack_copy_honors_nonprimitive_overwrite);
    RUN_TEST(test_aot_llvm_scalar_stack_copy_honors_nonprimitive_overwrite);
    return UNITY_END();
}
