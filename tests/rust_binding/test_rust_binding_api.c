/* 通过 C API 的项目会话与原生模块注册路径验证 Rust binding 的资源所有权和错误面。 */
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness/path_support.h"
#include "harness/windows_crash_diagnostics.h"
#include "zr_vm_library/file.h"
#include "zr_vm_rust_binding.h"

static ZrRustBindingRuntime *g_checkpointReplayRuntime;
static ZrRustBindingProjectWorkspace *g_checkpointReplayWorkspace;
static ZrRustBindingProjectSession *g_checkpointReplaySession;
static ZrRustBindingProjectSessionCheckpoint *g_checkpointReplayCheckpoint;
static ZrRustBindingValue *g_checkpointReplayValue;

void setUp(void) {}

void tearDown(void) {
    if (g_checkpointReplayValue != ZR_NULL) {
        (void)ZrRustBinding_Value_Free(g_checkpointReplayValue);
        g_checkpointReplayValue = ZR_NULL;
    }
    if (g_checkpointReplayCheckpoint != ZR_NULL) {
        (void)ZrRustBinding_ProjectSessionCheckpoint_Free(g_checkpointReplayCheckpoint);
        g_checkpointReplayCheckpoint = ZR_NULL;
    }
    if (g_checkpointReplaySession != ZR_NULL) {
        (void)ZrRustBinding_ProjectSession_Free(g_checkpointReplaySession);
        g_checkpointReplaySession = ZR_NULL;
    }
    if (g_checkpointReplayWorkspace != ZR_NULL) {
        (void)ZrRustBinding_ProjectWorkspace_Free(g_checkpointReplayWorkspace);
        g_checkpointReplayWorkspace = ZR_NULL;
    }
    if (g_checkpointReplayRuntime != ZR_NULL) {
        (void)ZrRustBinding_Runtime_Free(g_checkpointReplayRuntime);
        g_checkpointReplayRuntime = ZR_NULL;
    }
}

static int should_run_test(const char *testName) {
    const char *filter = getenv("ZR_RUST_BINDING_TEST_FILTER");

    return filter == ZR_NULL || filter[0] == '\0' || strstr(testName, filter) != ZR_NULL;
}

#define RUN_FILTERED_TEST(TEST_FN)                              \
    do {                                                        \
        if (should_run_test(#TEST_FN)) {                        \
            printf("[rust_binding_api] running %s\n", #TEST_FN); \
            RUN_TEST(TEST_FN);                                  \
        }                                                       \
    } while (0)
static TZrBool write_text_file(const TZrChar *path, const TZrChar *text) {
    FILE *file;

    if (path == ZR_NULL || text == ZR_NULL || !ZrTests_Path_EnsureParentDirectory(path)) {
        return ZR_FALSE;
    }

    file = fopen(path, "wb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    {
        TZrSize expectedLength = strlen(text);
        TZrSize writtenLength = fwrite(text, 1, expectedLength, file);
        int closeResult;

        if (writtenLength != expectedLength) {
            (void)fclose(file);
            return ZR_FALSE;
        }

        closeResult = fclose(file);
        return closeResult == 0 ? ZR_TRUE : ZR_FALSE;
    }
}

static void normalize_path_text(TZrChar *path) {
    if (path == ZR_NULL) {
        return;
    }

    for (; *path != '\0'; path++) {
        if (*path == '\\') {
            *path = '/';
        }
    }
}

static TZrBool text_ends_with(const TZrChar *text, const TZrChar *suffix) {
    TZrSize textLength;
    TZrSize suffixLength;

    if (text == ZR_NULL || suffix == ZR_NULL) {
        return ZR_FALSE;
    }

    textLength = strlen(text);
    suffixLength = strlen(suffix);
    return textLength >= suffixLength && strcmp(text + textLength - suffixLength, suffix) == 0;
}

static void build_workspace_root(const TZrChar *baseName, TZrChar *buffer, TZrSize bufferSize) {
    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_NOT_NULL(baseName);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("rust_binding",
                                                       "workspace",
                                                       baseName,
                                                       "",
                                                       buffer,
                                                       bufferSize));
}

static void clean_directory_tree(const TZrChar *path) {
    TZrChar command[ZR_TESTS_PATH_MAX * 2];
    TZrChar shellPath[ZR_TESTS_PATH_MAX];

    TEST_ASSERT_NOT_NULL(path);
    snprintf(shellPath, sizeof(shellPath), "%s", path);
#ifdef _MSC_VER
    for (TZrChar *cursor = shellPath; *cursor != '\0'; cursor++) {
        if (*cursor == '/') {
            *cursor = '\\';
        }
    }
    snprintf(command,
             sizeof(command),
             "cmd /c if exist \"%s\" rd /s /q \"%s\"",
             shellPath,
             shellPath);
#else
    snprintf(command, sizeof(command), "rm -rf \"%s\"", shellPath);
#endif
    system(command);
}

static void test_rust_binding_scaffold_compile_and_run_round_trip(void) {
    static const TZrChar *projectName = "roundtrip_project";
    static const TZrChar *mainSource = "return \"rust binding roundtrip\";\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar manifestPath[ZR_TESTS_PATH_MAX];
    TZrChar zroPath[ZR_TESTS_PATH_MAX];
    TZrChar zriPath[ZR_TESTS_PATH_MAX];
    TZrChar stringBuffer[256];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingCompileOptions compileOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingCompileResult *compileResult = ZR_NULL;
    ZrRustBindingManifestSnapshot *manifestSnapshot = ZR_NULL;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrSize compiledCount = 0;
    TZrSize skippedCount = 0;
    TZrSize removedCount = 0;
    TZrSize manifestEntryCount = 0;
    TZrSize manifestImportCount = 0;
    TZrSize mainEntryIndex = 0;
    TZrUInt32 manifestVersion = 0;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&compileOptions, 0, sizeof(compileOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(stringBuffer, 0, sizeof(stringBuffer));

    build_workspace_root("roundtrip", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(projectPath, sizeof(projectPath), "%s/%s.zrp", workspaceRoot, projectName);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    snprintf(manifestPath, sizeof(manifestPath), "%s/bin/.zr_cli_manifest", workspaceRoot);
    snprintf(zroPath, sizeof(zroPath), "%s/bin/main.zro", workspaceRoot);
    snprintf(zriPath, sizeof(zriPath), "%s/bin/main.zri", workspaceRoot);
    /* BUG: scaffold 返回 workspace 后若后续断言失败，Unity 跳过末尾 Free，导致句柄泄漏。 */
    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(projectPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainPath));
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_Free(workspace));
    workspace = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Open(projectPath, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_GetProjectPath(workspace,
                                                                        stringBuffer,
                                                                        sizeof(stringBuffer)));
    normalize_path_text(stringBuffer);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(stringBuffer));
    TEST_ASSERT_TRUE(text_ends_with(stringBuffer, "roundtrip_project.zrp"));
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_GetProjectRoot(workspace,
                                                                        stringBuffer,
                                                                        sizeof(stringBuffer)));
    normalize_path_text(stringBuffer);
    TEST_ASSERT_TRUE(text_ends_with(stringBuffer, "/roundtrip"));
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_GetEntryModule(workspace,
                                                                        stringBuffer,
                                                                        sizeof(stringBuffer)));
    TEST_ASSERT_EQUAL_STRING("main", stringBuffer);
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_GetManifestPath(workspace,
                                                                         stringBuffer,
                                                                         sizeof(stringBuffer)));
    normalize_path_text(stringBuffer);
    TEST_ASSERT_TRUE(text_ends_with(stringBuffer, "/bin/.zr_cli_manifest"));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    compileOptions.emitIntermediate = ZR_TRUE;
    compileOptions.incremental = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(zroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(zriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(manifestPath));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_CompileResult_GetCounts(compileResult,
                                                                &compiledCount,
                                                                &skippedCount,
                                                                &removedCount));
    TEST_ASSERT_TRUE((compiledCount + skippedCount) > 0U);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)removedCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_LoadManifest(workspace, &manifestSnapshot));
    TEST_ASSERT_NOT_NULL(manifestSnapshot);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetVersion(manifestSnapshot, &manifestVersion));
    TEST_ASSERT_EQUAL_UINT32(4u, (unsigned int)manifestVersion);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryCount(manifestSnapshot, &manifestEntryCount));
    TEST_ASSERT_GREATER_THAN_UINT32(0u, (unsigned int)manifestEntryCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_FindEntry(manifestSnapshot, "main", &mainEntryIndex));
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryModuleName(manifestSnapshot,
                                                                            mainEntryIndex,
                                                                            stringBuffer,
                                                                            sizeof(stringBuffer)));
    TEST_ASSERT_EQUAL_STRING("main", stringBuffer);
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryZroPath(manifestSnapshot,
                                                                         mainEntryIndex,
                                                                         stringBuffer,
                                                                         sizeof(stringBuffer)));
    normalize_path_text(stringBuffer);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(stringBuffer));
    TEST_ASSERT_TRUE(text_ends_with(stringBuffer, "/bin/main.zro"));
    memset(stringBuffer, 0, sizeof(stringBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryZriPath(manifestSnapshot,
                                                                         mainEntryIndex,
                                                                         stringBuffer,
                                                                         sizeof(stringBuffer)));
    normalize_path_text(stringBuffer);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(stringBuffer));
    TEST_ASSERT_TRUE(text_ends_with(stringBuffer, "/bin/main.zri"));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryImportCount(manifestSnapshot,
                                                                             mainEntryIndex,
                                                                             &manifestImportCount));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)manifestImportCount);

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_STRING, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(result, stringBuffer, sizeof(stringBuffer)));
    TEST_ASSERT_EQUAL_STRING("rust binding roundtrip", stringBuffer);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    memset(stringBuffer, 0, sizeof(stringBuffer));
    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_STRING, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(result, stringBuffer, sizeof(stringBuffer)));
    TEST_ASSERT_EQUAL_STRING("rust binding roundtrip", stringBuffer);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ManifestSnapshot_Free(manifestSnapshot));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_open_missing_project_reports_not_found_error_info(void) {
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar missingProjectPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingErrorInfo errorInfo;

    memset(&errorInfo, 0, sizeof(errorInfo));
    build_workspace_root("missing_project", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(missingProjectPath, sizeof(missingProjectPath), "%s/missing_project.zrp", workspaceRoot);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                          ZrRustBinding_Project_Open(missingProjectPath, &workspace));
    TEST_ASSERT_NULL(workspace);
    ZrRustBinding_GetLastErrorInfo(&errorInfo);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_NOT_FOUND, errorInfo.status);
    TEST_ASSERT_NOT_NULL(strstr(errorInfo.message, "failed to load project"));
}

static void test_rust_binding_bare_runtime_run_reports_unsupported_error_info(void) {
    static const TZrChar *projectName = "bare_runtime_project";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    ZrRustBindingErrorInfo errorInfo;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(&errorInfo, 0, sizeof(errorInfo));

    build_workspace_root("bare_runtime", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, "return 99;\n"));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewBare(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_UNSUPPORTED,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NULL(result);
    ZrRustBinding_GetLastErrorInfo(&errorInfo);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_UNSUPPORTED, errorInfo.status);
    TEST_ASSERT_NOT_NULL(strstr(errorInfo.message, "bare runtime execution is not implemented yet"));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_incremental_toggle_prunes_stale_intermediate_and_keeps_binary_run_stable(void) {
    static const TZrChar *projectName = "incremental_toggle_project";
    static const TZrChar *mainSource =
            "let decorated = import(\"decorated_user\");\n"
            "\n"
            "return decorated.verifyDecorators() + decorated.decoratedBonus();\n";
    static const TZrChar *decoratedUserSource =
            "module decorated_user;\n"
            "\n"
            "let decorators = import(\"decorators\");\n"
            "var markClass = decorators.markClass;\n"
            "var markField = decorators.markField;\n"
            "var markMethod = decorators.markMethod;\n"
            "var markProperty = decorators.markProperty;\n"
            "var markFunction = decorators.markFunction;\n"
            "\n"
            "pub class User {\n"
            "    pub var id: int = 1;\n"
            "\n"
            "    pri var _value: int = 2;\n"
            "\n"
            "    pub fn load(v: int): int {\n"
            "        return v;\n"
            "    }\n"
            "\n"
            "    pub property value: int {\n"
            "        get { return this._value; }\n"
            "    }\n"
            "}\n"
            "\n"
            "pub fn decoratedBonus(): int {\n"
            "    return markFunction();\n"
            "}\n"
            "\n"
            "pub var verifyDecorators = fn() => {\n"
            "    return markClass() + markField() + markMethod() + markProperty();\n"
            "};\n";
    static const TZrChar *decoratorsSource =
            "module decorators;\n"
            "\n"
            "pub fn markClass(): int {\n"
            "    return 1;\n"
            "}\n"
            "\n"
            "pub fn markFunction(): int {\n"
            "    return 16;\n"
            "}\n"
            "\n"
            "pub fn markField(): int {\n"
            "    return 2;\n"
            "}\n"
            "\n"
            "pub fn markMethod(): int {\n"
            "    return 4;\n"
            "}\n"
            "\n"
            "pub fn markProperty(): int {\n"
            "    return 8;\n"
            "}\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZroPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZriPath[ZR_TESTS_PATH_MAX];
    TZrChar pathBuffer[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingCompileOptions compileOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingCompileResult *compileResult = ZR_NULL;
    ZrRustBindingManifestSnapshot *manifestSnapshot = ZR_NULL;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrSize compiledCount = 0;
    TZrSize skippedCount = 0;
    TZrSize removedCount = 0;
    TZrSize manifestEntryCount = 0;
    TZrSize mainEntryIndex = 0;
    TZrSize decoratedUserEntryIndex = 0;
    TZrSize decoratorsEntryIndex = 0;
    TZrSize importCount = 0;
    TZrInt64 intValue = 0;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&compileOptions, 0, sizeof(compileOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(pathBuffer, 0, sizeof(pathBuffer));

    build_workspace_root("incremental_toggle", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    snprintf(decoratedUserPath, sizeof(decoratedUserPath), "%s/src/decorated_user.zr", workspaceRoot);
    snprintf(decoratorsPath, sizeof(decoratorsPath), "%s/src/decorators.zr", workspaceRoot);
    snprintf(mainZroPath, sizeof(mainZroPath), "%s/bin/main.zro", workspaceRoot);
    snprintf(decoratedUserZroPath, sizeof(decoratedUserZroPath), "%s/bin/decorated_user.zro", workspaceRoot);
    snprintf(decoratorsZroPath, sizeof(decoratorsZroPath), "%s/bin/decorators.zro", workspaceRoot);
    snprintf(mainZriPath, sizeof(mainZriPath), "%s/bin/main.zri", workspaceRoot);
    snprintf(decoratedUserZriPath, sizeof(decoratedUserZriPath), "%s/bin/decorated_user.zri", workspaceRoot);
    snprintf(decoratorsZriPath, sizeof(decoratorsZriPath), "%s/bin/decorators.zri", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    TEST_ASSERT_TRUE(write_text_file(decoratedUserPath, decoratedUserSource));
    TEST_ASSERT_TRUE(write_text_file(decoratorsPath, decoratorsSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    compileOptions.emitIntermediate = ZR_TRUE;
    compileOptions.incremental = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_CompileResult_GetCounts(compileResult,
                                                                &compiledCount,
                                                                &skippedCount,
                                                                &removedCount));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)removedCount);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZriPath));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_LoadManifest(workspace, &manifestSnapshot));
    TEST_ASSERT_NOT_NULL(manifestSnapshot);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryCount(manifestSnapshot, &manifestEntryCount));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)manifestEntryCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_FindEntry(manifestSnapshot, "main", &mainEntryIndex));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_FindEntry(manifestSnapshot,
                                                                   "decorated_user",
                                                                   &decoratedUserEntryIndex));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_FindEntry(manifestSnapshot,
                                                                   "decorators",
                                                                   &decoratorsEntryIndex));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryImportCount(manifestSnapshot,
                                                                             mainEntryIndex,
                                                                             &importCount));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)importCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryImportCount(manifestSnapshot,
                                                                             decoratedUserEntryIndex,
                                                                             &importCount));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)importCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryImportCount(manifestSnapshot,
                                                                             decoratorsEntryIndex,
                                                                             &importCount));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)importCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ManifestSnapshot_Free(manifestSnapshot));
    manifestSnapshot = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    compileResult = ZR_NULL;

    compileOptions.emitIntermediate = ZR_FALSE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_CompileResult_GetCounts(compileResult,
                                                                &compiledCount,
                                                                &skippedCount,
                                                                &removedCount));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)removedCount);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZroPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZriPath));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_LoadManifest(workspace, &manifestSnapshot));
    TEST_ASSERT_NOT_NULL(manifestSnapshot);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryCount(manifestSnapshot, &manifestEntryCount));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)manifestEntryCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryZriPath(manifestSnapshot,
                                                                          mainEntryIndex,
                                                                          pathBuffer,
                                                                          sizeof(pathBuffer)));
    normalize_path_text(pathBuffer);
    if (pathBuffer[0] != '\0') {
        TEST_ASSERT_FALSE(ZrTests_File_Exists(pathBuffer));
    }
    memset(pathBuffer, 0, sizeof(pathBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryZriPath(manifestSnapshot,
                                                                          decoratedUserEntryIndex,
                                                                          pathBuffer,
                                                                          sizeof(pathBuffer)));
    normalize_path_text(pathBuffer);
    if (pathBuffer[0] != '\0') {
        TEST_ASSERT_FALSE(ZrTests_File_Exists(pathBuffer));
    }
    memset(pathBuffer, 0, sizeof(pathBuffer));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ManifestSnapshot_GetEntryZriPath(manifestSnapshot,
                                                                          decoratorsEntryIndex,
                                                                          pathBuffer,
                                                                          sizeof(pathBuffer)));
    normalize_path_text(pathBuffer);
    if (pathBuffer[0] != '\0') {
        TEST_ASSERT_FALSE(ZrTests_File_Exists(pathBuffer));
    }
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ManifestSnapshot_Free(manifestSnapshot));
    manifestSnapshot = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    compileResult = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(31, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_CompileResult_GetCounts(compileResult,
                                                                &compiledCount,
                                                                &skippedCount,
                                                                &removedCount));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)removedCount);
    TEST_ASSERT_FALSE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZriPath));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    compileResult = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(31, intValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_run_named_module_preserves_module_name_and_program_args(void) {
    static const TZrChar *projectName = "module_run_project";
    static const TZrChar *mainSource = "return 17;\n";
    static const TZrChar *moduleSource =
            "let system = import(\"zr.system\");\n"
            "\n"
            "fn fingerprint(): int {\n"
            "    var count = 0;\n"
            "    var score = 0;\n"
            "    for (var item in system.process.arguments) {\n"
            "        if (count == 0 && item == \"tools.seed\") {\n"
            "            score = score + 100;\n"
            "        } else if (count == 1 && item == \"foo\") {\n"
            "            score = score + 10;\n"
            "        } else if (count == 2 && item == \"bar\") {\n"
            "            score = score + 1;\n"
            "        }\n"
            "        count = count + 1;\n"
            "    }\n"
            "    return count * 1000 + score;\n"
            "}\n"
            "\n"
            "return fingerprint();\n";
    static const TZrChar *programArgs[] = {"foo", "bar"};
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar zroPath[ZR_TESTS_PATH_MAX];
    TZrChar zriPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrInt64 intValue = 0;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));

    build_workspace_root("module_run", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    snprintf(modulePath, sizeof(modulePath), "%s/src/tools/seed.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    TEST_ASSERT_TRUE(write_text_file(modulePath, moduleSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_ResolveArtifacts(workspace,
                                                                          "tools.seed",
                                                                          zroPath,
                                                                          sizeof(zroPath),
                                                                          zriPath,
                                                                          sizeof(zriPath)));
    normalize_path_text(zroPath);
    normalize_path_text(zriPath);
    TEST_ASSERT_TRUE(text_ends_with(zroPath, "/bin/tools/seed.zro"));
    TEST_ASSERT_TRUE(text_ends_with(zriPath, "/bin/tools/seed.zri"));

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    runOptions.moduleName = "tools.seed";
    runOptions.programArgs = programArgs;
    runOptions.programArgCount = 2;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(3111, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(3111, intValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_owned_value_array_and_object_accessors(void) {
    ZrRustBindingValue *arrayValue = ZR_NULL;
    ZrRustBindingValue *objectValue = ZR_NULL;
    ZrRustBindingValue *firstInt = ZR_NULL;
    ZrRustBindingValue *secondInt = ZR_NULL;
    ZrRustBindingValue *fieldString = ZR_NULL;
    ZrRustBindingValue *fetchedElement = ZR_NULL;
    ZrRustBindingValue *fetchedField = ZR_NULL;
    TZrSize arrayLength = 0;
    TZrInt64 intValue = 0;
    TZrChar buffer[128];

    memset(buffer, 0, sizeof(buffer));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewArray(&arrayValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewInt(7, &firstInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewInt(11, &secondInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_ARRAY, ZrRustBinding_Value_GetKind(arrayValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(arrayValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(firstInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(firstInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(secondInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(secondInt));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Array_Push(arrayValue, firstInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Array_Push(arrayValue, secondInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_Array_Length(arrayValue, &arrayLength));
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)arrayLength);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_Array_Get(arrayValue, 1, &fetchedElement));
    TEST_ASSERT_NOT_NULL(fetchedElement);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(fetchedElement));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(fetchedElement));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadInt(fetchedElement, &intValue));
    TEST_ASSERT_EQUAL_INT64(11, intValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewObject(&objectValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_NewString("binding-object", &fieldString));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_OBJECT, ZrRustBinding_Value_GetKind(objectValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(objectValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_STRING, ZrRustBinding_Value_GetKind(fieldString));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(fieldString));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_Object_Set(objectValue, "label", fieldString));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_Object_Get(objectValue, "label", &fetchedField));
    TEST_ASSERT_NOT_NULL(fetchedField);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_STRING, ZrRustBinding_Value_GetKind(fetchedField));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(fetchedField));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(fetchedField, buffer, sizeof(buffer)));
    TEST_ASSERT_EQUAL_STRING("binding-object", buffer);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(fetchedField));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(fieldString));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(objectValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(fetchedElement));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(secondInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(firstInt));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(arrayValue));
}

static void test_rust_binding_scalar_value_kind_and_ownership_metadata(void) {
    ZrRustBindingValue *nullValue = ZR_NULL;
    ZrRustBindingValue *boolValueHandle = ZR_NULL;
    ZrRustBindingValue *floatValueHandle = ZR_NULL;
    ZrRustBindingValue *stringValue = ZR_NULL;
    TZrBool boolValue = ZR_FALSE;
    TZrFloat64 floatValue = 0.0;
    TZrChar buffer[128];

    memset(buffer, 0, sizeof(buffer));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewNull(&nullValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_NewBool(ZR_TRUE, &boolValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_NewFloat(3.5, &floatValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_NewString("owned-metadata", &stringValue));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_NULL, ZrRustBinding_Value_GetKind(nullValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(nullValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_BOOL, ZrRustBinding_Value_GetKind(boolValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(boolValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadBool(boolValueHandle, &boolValue));
    TEST_ASSERT_TRUE(boolValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_FLOAT, ZrRustBinding_Value_GetKind(floatValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(floatValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadFloat(floatValueHandle, &floatValue));
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 3.5, floatValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_STRING, ZrRustBinding_Value_GetKind(stringValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(stringValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(stringValue, buffer, sizeof(buffer)));
    TEST_ASSERT_EQUAL_STRING("owned-metadata", buffer);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(stringValue));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(floatValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(boolValueHandle));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(nullValue));
}

static void test_rust_binding_call_module_export_with_owned_arguments(void) {
    static const TZrChar *projectName = "call_export_project";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingValue *argument = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrFloat64 floatValue = 0.0;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));

    build_workspace_root("call_export", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_NewFloat(9.0, &argument));
    TEST_ASSERT_NOT_NULL(argument);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_CallModuleExport(runtime,
                                                                 workspace,
                                                                 &runOptions,
                                                                 "zr.math",
                                                                 "sqrt",
                                                                 &argument,
                                                                 1,
                                                                 &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_FLOAT, ZrRustBinding_Value_GetKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_OWNERSHIP_KIND_NONE,
                          ZrRustBinding_Value_GetOwnershipKind(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadFloat(result, &floatValue));
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 3.0, floatValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(argument));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_project_session_calls_zero_arg_export_after_entry_run(void) {
    static const TZrChar *projectName = "session_zero_arg_export_project";
    static const TZrChar *mainSource =
            "let count = import(\"counter\");\n"
            "count.bump();\n"
            "pub fn ping(): int {\n"
            "    return count.read();\n"
            "}\n"
            "return 0;\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    static const TZrChar *counterSource =
            "module counter;\n"
            "var hits = 0;\n"
            "pub fn bump(): void { hits = hits + 1; }\n"
            "pub fn read(): int { return hits; }\n";
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar counterPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingProjectSession *session = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrInt64 intValue = 0;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));

    build_workspace_root("session_zero_arg_export", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    snprintf(counterPath, sizeof(counterPath), "%s/src/counter.zr", workspaceRoot);
    TEST_ASSERT_TRUE(write_text_file(counterPath, counterSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(runtime, workspace, &runOptions, &session));
    TEST_ASSERT_NOT_NULL(session);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(session,
                                                                        "main",
                                                                        "ping",
                                                                        ZR_NULL,
                                                                        0,
                                                                        &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(1, intValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectSession_Free(session));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_project_session_checkpoint_rolls_back_failed_export_state(void) {
    static const TZrChar *projectName = "session_checkpoint_failed_export_project";
    static const TZrChar *mainSource =
            "module main;\n"
            "var savedState = \"before\";\n"
            "pub fn saveState(): string {\n"
            "    return savedState;\n"
            "}\n"
            "pub fn mutateThenFail(): void {\n"
            "    savedState = \"candidate\";\n"
            "    let exc = import(\"zr.system.exception\"); throw new exc.RuntimeError(\"forced export failure\");\n"
            "}\n"
            "return 0;\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar beforeState[64];
    TZrChar afterState[64];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingStatus failedCallStatus;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(beforeState, 0, sizeof(beforeState));
    memset(afterState, 0, sizeof(afterState));

    build_workspace_root("session_checkpoint_failed_export", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions,
                                                        &g_checkpointReplayWorkspace));
    TEST_ASSERT_NOT_NULL(g_checkpointReplayWorkspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions,
                                                            &g_checkpointReplayRuntime));
    TEST_ASSERT_NOT_NULL(g_checkpointReplayRuntime);

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(g_checkpointReplayRuntime,
                                                             g_checkpointReplayWorkspace,
                                                             &runOptions,
                                                             &g_checkpointReplaySession));
    TEST_ASSERT_NOT_NULL(g_checkpointReplaySession);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(
                                  g_checkpointReplaySession, "main", "saveState",
                                  ZR_NULL, 0u, &g_checkpointReplayValue));
    TEST_ASSERT_NOT_NULL(g_checkpointReplayValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(g_checkpointReplayValue,
                                                         beforeState, sizeof(beforeState)));
    TEST_ASSERT_EQUAL_STRING("before", beforeState);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_Free(g_checkpointReplayValue));
    g_checkpointReplayValue = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Checkpoint(
                                  g_checkpointReplaySession, &g_checkpointReplayCheckpoint));
    TEST_ASSERT_NOT_NULL(g_checkpointReplayCheckpoint);

    failedCallStatus = ZrRustBinding_ProjectSession_CallModuleExport(
            g_checkpointReplaySession, "main", "mutateThenFail", ZR_NULL, 0u,
            &g_checkpointReplayValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR, failedCallStatus);
    TEST_ASSERT_NULL(g_checkpointReplayValue);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Rollback(
                                  g_checkpointReplaySession, g_checkpointReplayCheckpoint));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(
                                  g_checkpointReplaySession, "main", "saveState",
                                  ZR_NULL, 0u, &g_checkpointReplayValue));
    TEST_ASSERT_NOT_NULL(g_checkpointReplayValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadString(g_checkpointReplayValue,
                                                         afterState, sizeof(afterState)));
    TEST_ASSERT_EQUAL_STRING(beforeState, afterState);
}

static void test_rust_binding_project_session_checkpoint_stats_exclude_checkpoint_owners(void) {
    static const TZrChar *projectName = "session_checkpoint_stats_project";
    static const TZrChar *mainSource =
            "module main;\n"
            "pub fn tick(): int { return 1; }\n"
            "return 0;\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingProjectSession *session = ZR_NULL;
    ZrRustBindingProjectSessionCheckpoint *first = ZR_NULL;
    ZrRustBindingProjectSessionCheckpoint *second = ZR_NULL;
    ZrRustBindingGcStepResult baselineStats;
    ZrRustBindingGcStepResult oneCheckpointStats;
    ZrRustBindingGcStepResult twoCheckpointStats;
    ZrRustBindingGcStepResult afterSecondFreeStats;
    ZrRustBindingGcStepResult afterAllFreeStats;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(&baselineStats, 0, sizeof(baselineStats));
    memset(&oneCheckpointStats, 0, sizeof(oneCheckpointStats));
    memset(&twoCheckpointStats, 0, sizeof(twoCheckpointStats));
    memset(&afterSecondFreeStats, 0, sizeof(afterSecondFreeStats));
    memset(&afterAllFreeStats, 0, sizeof(afterAllFreeStats));
    build_workspace_root("session_checkpoint_stats", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);
    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(runtime, workspace, &runOptions, &session));
    TEST_ASSERT_NOT_NULL(session);
    /* The session owner is an ordinary live binding root. Capture its normal
     * GC statistics first, then prove that retaining one or two checkpoint
     * owners and freeing them individually does not report those storage
     * owners as additional public roots. */
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_GcStep(session, 0u, &baselineStats));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Checkpoint(session, &first));
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_GcStep(session, 0u, &oneCheckpointStats));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Checkpoint(session, &second));
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_GcStep(session, 0u, &twoCheckpointStats));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSessionCheckpoint_Free(second));
    second = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_GcStep(session, 0u, &afterSecondFreeStats));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSessionCheckpoint_Free(first));
    first = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_GcStep(session, 0u, &afterAllFreeStats));
    TEST_ASSERT_EQUAL_UINT64(baselineStats.rootCount, oneCheckpointStats.rootCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.rootCount, twoCheckpointStats.rootCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.rootCount, afterSecondFreeStats.rootCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.rootCount, afterAllFreeStats.rootCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.crossBoundaryReferenceCount,
                             oneCheckpointStats.crossBoundaryReferenceCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.crossBoundaryReferenceCount,
                             twoCheckpointStats.crossBoundaryReferenceCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.crossBoundaryReferenceCount,
                             afterSecondFreeStats.crossBoundaryReferenceCount);
    TEST_ASSERT_EQUAL_UINT64(baselineStats.crossBoundaryReferenceCount,
                             afterAllFreeStats.crossBoundaryReferenceCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Free(session));
    session = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_Free(workspace));
    workspace = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_Free(runtime));
    runtime = ZR_NULL;
}

typedef struct NativeCallbackCapture {
    TZrSize callCount;
    TZrSize destroyCount;
    TZrSize argumentCount;
    TZrInt64 firstValue;
    TZrInt64 secondValue;
    ZrRustBindingStatus callbackStatus;
    TZrUInt32 failureStep;
    TZrChar moduleName[64];
    TZrChar typeName[64];
    TZrChar callableName[64];
    ZrRustBindingProjectSession *session;
    ZrRustBindingStatus nestedGcStatus;
    TZrBool nestedGcAttempted;
} NativeCallbackCapture;

static void native_callback_capture_reset(NativeCallbackCapture *capture) {
    TEST_ASSERT_NOT_NULL(capture);
    memset(capture, 0, sizeof(*capture));
    capture->callbackStatus = ZR_RUST_BINDING_STATUS_OK;
}

static void native_callback_capture_destroy(TZrPtr userData) {
    NativeCallbackCapture *capture = (NativeCallbackCapture *)userData;

    if (capture != ZR_NULL) {
        capture->destroyCount++;
    }
}

static ZrRustBindingStatus native_callback_capture_fail(NativeCallbackCapture *capture,
                                                        TZrUInt32 failureStep,
                                                        ZrRustBindingStatus status) {
    if (capture != ZR_NULL && capture->callbackStatus == ZR_RUST_BINDING_STATUS_OK) {
        capture->callbackStatus = status;
        capture->failureStep = failureStep;
    }
    return status;
}

static ZrRustBindingStatus native_read_int_argument(
        const ZrRustBindingNativeArgumentView *argument,
        TZrPtr userData) {
    return ZrRustBinding_NativeArgumentView_ReadInt(argument, (TZrInt64 *)userData);
}

static ZrRustBindingStatus native_host_sum_callback(ZrRustBindingNativeCallContext *context,
                                                    TZrPtr userData,
                                                    ZrRustBindingValue **outResult) {
    NativeCallbackCapture *capture = (NativeCallbackCapture *)userData;
    ZrRustBindingStatus status;

    if (capture == ZR_NULL || outResult == ZR_NULL) {
        return ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT;
    }
    capture->callCount++;
    status = ZrRustBinding_NativeCallContext_GetModuleName(context,
                                                           capture->moduleName,
                                                           sizeof(capture->moduleName));
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 1, status);
    }
    status = ZrRustBinding_NativeCallContext_GetCallableName(context,
                                                             capture->callableName,
                                                             sizeof(capture->callableName));
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 2, status);
    }
    status = ZrRustBinding_NativeCallContext_GetArgumentCount(context, &capture->argumentCount);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 3, status);
    }
    status = ZrRustBinding_NativeCallContext_CheckArity(context, 2, 2);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 4, status);
    }
    status = ZrRustBinding_NativeCallContext_GetTypeName(context,
                                                         capture->typeName,
                                                         sizeof(capture->typeName));
    if (status != ZR_RUST_BINDING_STATUS_NOT_FOUND) {
        return native_callback_capture_fail(capture, 5, status);
    }
    capture->typeName[0] = '\0';
    status = ZrRustBinding_NativeCallContext_WithArgument(
            context, 0, native_read_int_argument, &capture->firstValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 6, status);
    }
    status = ZrRustBinding_NativeCallContext_WithArgument(
            context, 1, native_read_int_argument, &capture->secondValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 7, status);
    }
    if (capture->session != ZR_NULL) {
        ZrRustBindingGcStepResult nestedStats;
        memset(&nestedStats, 0, sizeof(nestedStats));
        capture->nestedGcAttempted = ZR_TRUE;
        capture->nestedGcStatus = ZrRustBinding_ProjectSession_GcStep(
                capture->session, 0u, &nestedStats);
        if (capture->nestedGcStatus != ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT) {
            return native_callback_capture_fail(
                    capture, 8, capture->nestedGcStatus);
        }
    }
    status = ZrRustBinding_Value_NewInt(capture->firstValue + capture->secondValue, outResult);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 10, status);
    }
    return ZR_RUST_BINDING_STATUS_OK;
}

static ZrRustBindingStatus native_host_mul_callback(ZrRustBindingNativeCallContext *context,
                                                    TZrPtr userData,
                                                    ZrRustBindingValue **outResult) {
    NativeCallbackCapture *capture = (NativeCallbackCapture *)userData;
    ZrRustBindingStatus status;

    if (capture == ZR_NULL || outResult == ZR_NULL) {
        return ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT;
    }
    capture->callCount++;
    status = ZrRustBinding_NativeCallContext_GetModuleName(context,
                                                           capture->moduleName,
                                                           sizeof(capture->moduleName));
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 101, status);
    }
    status = ZrRustBinding_NativeCallContext_GetTypeName(context,
                                                         capture->typeName,
                                                         sizeof(capture->typeName));
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 102, status);
    }
    status = ZrRustBinding_NativeCallContext_GetCallableName(context,
                                                             capture->callableName,
                                                             sizeof(capture->callableName));
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 103, status);
    }
    status = ZrRustBinding_NativeCallContext_GetArgumentCount(context, &capture->argumentCount);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 104, status);
    }
    status = ZrRustBinding_NativeCallContext_CheckArity(context, 2, 2);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 105, status);
    }
    status = ZrRustBinding_NativeCallContext_WithArgument(
            context, 0, native_read_int_argument, &capture->firstValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 106, status);
    }
    status = ZrRustBinding_NativeCallContext_WithArgument(
            context, 1, native_read_int_argument, &capture->secondValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 107, status);
    }
    status = ZrRustBinding_Value_NewInt(capture->firstValue * capture->secondValue, outResult);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return native_callback_capture_fail(capture, 110, status);
    }
    return ZR_RUST_BINDING_STATUS_OK;
}

static void test_rust_binding_native_module_registration_roundtrip(void) {
    static const TZrChar *projectName = "native_module_project";
    static const TZrChar *mainSource =
            "let host = import(\"host_demo\");\n"
            "return host.answer + host.bump(2, 3) + host.Counter.mul(4, 5);\n";
    static const TZrChar *parameterTypeNames[] = {"int", "int"};
    static const TZrChar *parameterNames[] = {"left", "right"};
    static const TZrChar *parameterDocs[] = {"left operand", "right operand"};
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    NativeCallbackCapture functionCapture;
    NativeCallbackCapture methodCapture;
    ZrRustBindingNativeParameterDescriptor parameters[2];
    ZrRustBindingNativeFunctionDescriptor functionDescriptor;
    ZrRustBindingNativeMethodDescriptor methodDescriptor;
    ZrRustBindingNativeTypeDescriptor typeDescriptor;
    ZrRustBindingNativeConstantDescriptor constantDescriptor;
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingCompileOptions compileOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;
    ZrRustBindingNativeModule *module = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *registration = ZR_NULL;
    ZrRustBindingCompileResult *compileResult = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    ZrRustBindingStatus runStatus;
    TZrInt64 intValue = 0;

    memset(parameters, 0, sizeof(parameters));
    memset(&functionDescriptor, 0, sizeof(functionDescriptor));
    memset(&methodDescriptor, 0, sizeof(methodDescriptor));
    memset(&typeDescriptor, 0, sizeof(typeDescriptor));
    memset(&constantDescriptor, 0, sizeof(constantDescriptor));
    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&compileOptions, 0, sizeof(compileOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    native_callback_capture_reset(&functionCapture);
    native_callback_capture_reset(&methodCapture);

    parameters[0].name = parameterNames[0];
    parameters[0].typeName = parameterTypeNames[0];
    parameters[0].documentation = parameterDocs[0];
    parameters[1].name = parameterNames[1];
    parameters[1].typeName = parameterTypeNames[1];
    parameters[1].documentation = parameterDocs[1];

    functionDescriptor.name = "bump";
    functionDescriptor.minArgumentCount = 2;
    functionDescriptor.maxArgumentCount = 2;
    functionDescriptor.callback = native_host_sum_callback;
    functionDescriptor.userData = &functionCapture;
    functionDescriptor.destroyUserData = native_callback_capture_destroy;
    functionDescriptor.returnTypeName = "int";
    functionDescriptor.documentation = "Adds two values.";
    functionDescriptor.parameters = parameters;
    functionDescriptor.parameterCount = 2;

    methodDescriptor.name = "mul";
    methodDescriptor.minArgumentCount = 2;
    methodDescriptor.maxArgumentCount = 2;
    methodDescriptor.callback = native_host_mul_callback;
    methodDescriptor.userData = &methodCapture;
    methodDescriptor.destroyUserData = native_callback_capture_destroy;
    methodDescriptor.returnTypeName = "int";
    methodDescriptor.documentation = "Multiplies two values.";
    methodDescriptor.isStatic = ZR_TRUE;
    methodDescriptor.parameters = parameters;
    methodDescriptor.parameterCount = 2;

    typeDescriptor.name = "Counter";
    typeDescriptor.prototypeType = ZR_RUST_BINDING_PROTOTYPE_TYPE_CLASS;
    typeDescriptor.methods = &methodDescriptor;
    typeDescriptor.methodCount = 1;
    typeDescriptor.documentation = "Host-side native counter helpers.";

    constantDescriptor.name = "answer";
    constantDescriptor.kind = ZR_RUST_BINDING_NATIVE_CONSTANT_KIND_INT;
    constantDescriptor.intValue = 100;
    constantDescriptor.documentation = "Answer constant.";
    constantDescriptor.typeName = "int";

    build_workspace_root("native_module", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("host_demo", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetDocumentation(builder, "Host demo module."));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetModuleVersion(builder, "1.0.0"));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddConstant(builder, &constantDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddFunction(builder, &functionDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddType(builder, &typeDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    builder = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &registration));
    TEST_ASSERT_NOT_NULL(registration);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    runStatus = ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result);
    if (runStatus != ZR_RUST_BINDING_STATUS_OK) {
        TZrChar message[256];
        snprintf(message,
                 sizeof(message),
                 "native interp run failed status=%d function_status=%d function_step=%u method_status=%d method_step=%u",
                 (int)runStatus,
                 (int)functionCapture.callbackStatus,
                 (unsigned int)functionCapture.failureStep,
                 (int)methodCapture.callbackStatus,
                 (unsigned int)methodCapture.failureStep);
        TEST_FAIL_MESSAGE(message);
    }
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(125, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    runStatus = ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result);
    if (runStatus != ZR_RUST_BINDING_STATUS_OK) {
        TZrChar message[256];
        snprintf(message,
                 sizeof(message),
                 "native run failed status=%d function_status=%d function_step=%u method_status=%d method_step=%u",
                 (int)runStatus,
                 (int)functionCapture.callbackStatus,
                 (unsigned int)functionCapture.failureStep,
                 (int)methodCapture.callbackStatus,
                 (unsigned int)methodCapture.failureStep);
        TEST_FAIL_MESSAGE(message);
    }
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(125, intValue);

    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)functionCapture.callCount);
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)functionCapture.argumentCount);
    TEST_ASSERT_EQUAL_INT64(2, functionCapture.firstValue);
    TEST_ASSERT_EQUAL_INT64(3, functionCapture.secondValue);
    TEST_ASSERT_EQUAL_STRING("host_demo", functionCapture.moduleName);
    TEST_ASSERT_EQUAL_STRING("bump", functionCapture.callableName);
    TEST_ASSERT_EQUAL_STRING("", functionCapture.typeName);
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)methodCapture.callCount);
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)methodCapture.argumentCount);
    TEST_ASSERT_EQUAL_INT64(4, methodCapture.firstValue);
    TEST_ASSERT_EQUAL_INT64(5, methodCapture.secondValue);
    TEST_ASSERT_EQUAL_STRING("host_demo", methodCapture.moduleName);
    TEST_ASSERT_EQUAL_STRING("mul", methodCapture.callableName);
    TEST_ASSERT_EQUAL_STRING("Counter", methodCapture.typeName);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    compileResult = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    module = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    registration = ZR_NULL;

    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)functionCapture.destroyCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)methodCapture.destroyCount);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_project_session_gc_rejects_nested_native_call(void) {
    static const TZrChar *projectName = "session_nested_gc_guard_project";
    static const TZrChar *mainSource =
            "let host = import(\"host_guard\");\n"
            "pub fn invoke(): int {\n"
            "    return host.bump(2, 3);\n"
            "}\n"
            "return 0;\n";
    static const TZrChar *parameterTypeNames[] = {"int", "int"};
    static const TZrChar *parameterNames[] = {"left", "right"};
    static const TZrChar *parameterDocs[] = {"left operand", "right operand"};
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    NativeCallbackCapture capture;
    ZrRustBindingNativeParameterDescriptor parameters[2];
    ZrRustBindingNativeFunctionDescriptor functionDescriptor;
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;
    ZrRustBindingNativeModule *module = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *registration = ZR_NULL;
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingProjectSession *session = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrInt64 intValue = 0;

    memset(&capture, 0, sizeof(capture));
    capture.callbackStatus = ZR_RUST_BINDING_STATUS_OK;
    memset(parameters, 0, sizeof(parameters));
    memset(&functionDescriptor, 0, sizeof(functionDescriptor));
    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    parameters[0].name = parameterNames[0];
    parameters[0].typeName = parameterTypeNames[0];
    parameters[0].documentation = parameterDocs[0];
    parameters[1].name = parameterNames[1];
    parameters[1].typeName = parameterTypeNames[1];
    parameters[1].documentation = parameterDocs[1];
    functionDescriptor.name = "bump";
    functionDescriptor.minArgumentCount = 2;
    functionDescriptor.maxArgumentCount = 2;
    functionDescriptor.callback = native_host_sum_callback;
    functionDescriptor.userData = &capture;
    functionDescriptor.destroyUserData = native_callback_capture_destroy;
    functionDescriptor.returnTypeName = "int";
    functionDescriptor.documentation = "Adds two values for nested GC guard testing.";
    functionDescriptor.parameters = parameters;
    functionDescriptor.parameterCount = 2;

    build_workspace_root("session_nested_gc_guard", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("host_guard", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddFunction(builder, &functionDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    builder = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime,
                                                                       module,
                                                                       &registration));
    TEST_ASSERT_NOT_NULL(registration);

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(runtime,
                                                              workspace,
                                                              &runOptions,
                                                              &session));
    TEST_ASSERT_NOT_NULL(session);
    capture.session = session;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(session,
                                                                        "main",
                                                                        "invoke",
                                                                        ZR_NULL,
                                                                        0u,
                                                                        &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(5, intValue);
    TEST_ASSERT_TRUE(capture.nestedGcAttempted);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, capture.nestedGcStatus);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Free(session));
    session = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModule_Free(module));
    module = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    registration = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectWorkspace_Free(workspace));
    workspace = ZR_NULL;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_Free(runtime));
    runtime = ZR_NULL;
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)capture.destroyCount);
}

static void test_rust_binding_native_module_registration_release_allows_re_registration(void) {
    static const TZrChar *projectName = "native_module_reregister_project";
    static const TZrChar *mainSource =
            "let host = import(\"host_demo\");\n"
            "return host.answer;\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    ZrRustBindingNativeConstantDescriptor constantDescriptor;
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingCompileOptions compileOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingErrorInfo errorInfo;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;
    ZrRustBindingNativeModule *module = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *registration = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *duplicateRegistration = ZR_NULL;
    ZrRustBindingCompileResult *compileResult = ZR_NULL;
    ZrRustBindingValue *result = ZR_NULL;
    TZrInt64 intValue = 0;

    memset(&constantDescriptor, 0, sizeof(constantDescriptor));
    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&compileOptions, 0, sizeof(compileOptions));
    memset(&runOptions, 0, sizeof(runOptions));
    memset(&errorInfo, 0, sizeof(errorInfo));

    constantDescriptor.name = "answer";
    constantDescriptor.kind = ZR_RUST_BINDING_NATIVE_CONSTANT_KIND_INT;
    constantDescriptor.documentation = "Answer constant.";
    constantDescriptor.typeName = "int";

    build_workspace_root("native_module_reregister", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);

    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("host_demo", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetDocumentation(builder, "Host demo module."));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetModuleVersion(builder, "1.0.0"));
    constantDescriptor.intValue = 100;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddConstant(builder, &constantDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    builder = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &registration));
    TEST_ASSERT_NOT_NULL(registration);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    module = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("host_demo", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetDocumentation(builder, "Host demo module."));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetModuleVersion(builder, "1.0.0"));
    constantDescriptor.intValue = 200;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddConstant(builder, &constantDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    builder = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_ALREADY_EXISTS,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &duplicateRegistration));
    TEST_ASSERT_NULL(duplicateRegistration);
    ZrRustBinding_GetLastErrorInfo(&errorInfo);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_ALREADY_EXISTS, errorInfo.status);
    TEST_ASSERT_NOT_NULL(strstr(errorInfo.message, "native module already registered on runtime"));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    module = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Compile(runtime, workspace, &compileOptions, &compileResult));
    TEST_ASSERT_NOT_NULL(compileResult);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_CompileResult_Free(compileResult));
    compileResult = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(100, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(100, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    registration = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("host_demo", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetDocumentation(builder, "Host demo module."));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_SetModuleVersion(builder, "1.0.0"));
    constantDescriptor.intValue = 250;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddConstant(builder, &constantDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    builder = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &registration));
    TEST_ASSERT_NOT_NULL(registration);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    module = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_INTERP;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(250, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    runOptions.executionMode = ZR_RUST_BINDING_EXECUTION_MODE_BINARY;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Run(runtime, workspace, &runOptions, &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &intValue));
    TEST_ASSERT_EQUAL_INT64(250, intValue);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    result = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    registration = ZR_NULL;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
}

static void test_rust_binding_native_builder_rejects_invalid_function_descriptor(void) {
    NativeCallbackCapture capture;
    ZrRustBindingNativeFunctionDescriptor functionDescriptor;
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;

    memset(&functionDescriptor, 0, sizeof(functionDescriptor));
    native_callback_capture_reset(&capture);

    functionDescriptor.name = "bad";
    functionDescriptor.minArgumentCount = 2;
    functionDescriptor.maxArgumentCount = 1;
    functionDescriptor.callback = native_host_sum_callback;
    functionDescriptor.userData = &capture;
    functionDescriptor.destroyUserData = native_callback_capture_destroy;
    functionDescriptor.returnTypeName = "int";

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("invalid_demo", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                          ZrRustBinding_NativeModuleBuilder_AddFunction(builder, &functionDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Free(builder));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)capture.destroyCount);
}

/* 以 base 为前缀构造一条恰好 targetLength 字节的目录路径；每个分量不超过 64 字节，且不以分隔符结尾
 * （结尾是分隔符时 scaffold 拼接不再补 '/'，下面用例里的长度算式就不成立了）。 */
static void build_path_with_length(const TZrChar *base,
                                   TZrSize targetLength,
                                   TZrChar *buffer,
                                   TZrSize bufferSize) {
    TZrSize baseLength;
    TZrSize index;

    TEST_ASSERT_NOT_NULL(base);
    TEST_ASSERT_NOT_NULL(buffer);
    baseLength = strlen(base);
    TEST_ASSERT_TRUE(targetLength < bufferSize);
    TEST_ASSERT_TRUE(baseLength + 2U <= targetLength);

    memcpy(buffer, base, baseLength);
    for (index = baseLength; index < targetLength; index++) {
        if ((index - baseLength) % 64U == 0U && index + 1U < targetLength) {
            buffer[index] = '/';
        } else {
            buffer[index] = 'a';
        }
    }
    buffer[targetLength] = '\0';
}

static void assert_scaffold_rejects_truncated_path(const TZrChar *rootPath,
                                                   const TZrChar *projectName,
                                                   const TZrChar *workspaceRoot) {
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingErrorInfo errorInfo;
    ZrRustBindingStatus status;
    EZrLibrary_File_Exist rootExistence;
    TZrBool returnedWorkspace;

    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&errorInfo, 0, sizeof(errorInfo));
    clean_directory_tree(workspaceRoot);

    scaffoldOptions.rootPath = rootPath;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    status = ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace);
    /* Free 会清空最近错误，所以错误快照和落盘状态都要在收尾之前取。 */
    ZrRustBinding_GetLastErrorInfo(&errorInfo);
    rootExistence = ZrLibrary_File_Exist((TZrNativeString)workspaceRoot);

    /* 先收尾再断言：Unity 的失败断言会 longjmp 跳过后面的清理，句柄和超长目录树都不能留下。 */
    returnedWorkspace = workspace != ZR_NULL ? ZR_TRUE : ZR_FALSE;
    if (workspace != ZR_NULL) {
        (void)ZrRustBinding_ProjectWorkspace_Free(workspace);
    }
    clean_directory_tree(workspaceRoot);

    TEST_ASSERT_FALSE_MESSAGE(returnedWorkspace,
                              "scaffold returned a workspace for a path that does not fit the path buffer");
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_IO_ERROR, status);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_IO_ERROR, errorInfo.status);
    /* 拒绝必须发生在任何 mkdir 之前：连脚手架根目录本身也不应被创建。 */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_LIBRARY_FILE_NOT_EXIST,
                                  rootExistence,
                                  "scaffold created directories before rejecting the truncated path");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(errorInfo.message, "scaffold path is too long"), errorInfo.message);
}

/* {root}/src/main.zr 恰好比路径缓冲区多一个字节；src、bin 和 {root}/p.zrp 都装得下，
 * 所以只有入口源文件路径会被截断。 */
static void test_rust_binding_scaffold_rejects_truncated_entry_source_path(void) {
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar longRoot[ZR_LIBRARY_MAX_PATH_LENGTH];

    build_workspace_root("truncated_entry_source", workspaceRoot, sizeof(workspaceRoot));
    build_path_with_length(workspaceRoot,
                           ZR_LIBRARY_MAX_PATH_LENGTH - strlen("/src/main.zr"),
                           longRoot,
                           sizeof(longRoot));
    assert_scaffold_rejects_truncated_path(longRoot, "p", workspaceRoot);
}

/* {root}/truncated_project.zrp 恰好多一个字节，而 src/main.zr 装得下：只有项目文件路径会被截断，
 * 截断结果缺少 .zrp 后缀的最后一个字符。 */
static void test_rust_binding_scaffold_rejects_truncated_project_file_path(void) {
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar longRoot[ZR_LIBRARY_MAX_PATH_LENGTH];

    build_workspace_root("truncated_project_file", workspaceRoot, sizeof(workspaceRoot));
    build_path_with_length(workspaceRoot,
                           ZR_LIBRARY_MAX_PATH_LENGTH - strlen("/truncated_project.zrp"),
                           longRoot,
                           sizeof(longRoot));
    assert_scaffold_rejects_truncated_path(longRoot, "truncated_project", workspaceRoot);
}

/* 根目录很短，但项目名本身就超过路径缓冲区。 */
static void test_rust_binding_scaffold_rejects_oversized_project_name(void) {
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar longProjectName[ZR_LIBRARY_MAX_PATH_LENGTH + 1U];

    build_workspace_root("oversized_project_name", workspaceRoot, sizeof(workspaceRoot));
    memset(longProjectName, 'p', sizeof(longProjectName) - 1U);
    longProjectName[sizeof(longProjectName) - 1U] = '\0';
    assert_scaffold_rejects_truncated_path(workspaceRoot, longProjectName, workspaceRoot);
}

static void test_rust_binding_selected_native_link_contract(void) {
#if ZR_VM_RUST_BINDING_TEST_LINK_STATIC
    TEST_ASSERT_FALSE(ZR_VM_RUST_BINDING_TEST_LINK_SHARED);
#elif ZR_VM_RUST_BINDING_TEST_LINK_SHARED
    TEST_ASSERT_FALSE(ZR_VM_RUST_BINDING_TEST_LINK_STATIC);
#else
    TEST_FAIL_MESSAGE("CMake must declare the selected Rust binding link kind");
#endif
}

/* 脚本侧 uint 以 UINT64 标签越过 C ABI，host 只能读到 int64；读取前把输出置为此值，用来证明被拒绝时没有写出回绕结果。 */
#define UNSIGNED_INT_READ_SENTINEL ((TZrInt64)4242)

typedef struct UnsignedIntReadCapture {
    TZrSize callCount;
    ZrRustBindingValueKind kind;
    ZrRustBindingStatus readStatus;
    TZrInt64 value;
    ZrRustBindingErrorInfo errorInfo;
} UnsignedIntReadCapture;

static ZrRustBindingStatus native_unsigned_int_read_visitor(const ZrRustBindingNativeArgumentView *argument,
                                                            TZrPtr userData) {
    UnsignedIntReadCapture *capture = (UnsignedIntReadCapture *)userData;
    ZrRustBindingStatus status = ZrRustBinding_NativeArgumentView_GetKind(argument, &capture->kind);

    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return status;
    }
    capture->value = UNSIGNED_INT_READ_SENTINEL;
    capture->readStatus = ZrRustBinding_NativeArgumentView_ReadInt(argument, &capture->value);
    ZrRustBinding_GetLastErrorInfo(&capture->errorInfo);
    return ZR_RUST_BINDING_STATUS_OK;
}

/* 只记录 ReadInt 的观测结果并正常返回，使断言聚焦在读取契约上，不依赖 VM 对失败回调的传播方式。 */
static ZrRustBindingStatus native_unsigned_int_observe_callback(ZrRustBindingNativeCallContext *context,
                                                                TZrPtr userData,
                                                                ZrRustBindingValue **outResult) {
    UnsignedIntReadCapture *capture = (UnsignedIntReadCapture *)userData;
    ZrRustBindingStatus status;

    capture->callCount++;
    status = ZrRustBinding_NativeCallContext_WithArgument(context, 0, native_unsigned_int_read_visitor, capture);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return status;
    }
    return ZrRustBinding_Value_NewInt(0, outResult);
}

static ZrRustBindingStatus unsigned_int_read_export(ZrRustBindingProjectSession *session,
                                                    const TZrChar *exportName,
                                                    TZrInt64 *outValue,
                                                    ZrRustBindingErrorInfo *outErrorInfo) {
    ZrRustBindingValue *result = ZR_NULL;
    ZrRustBindingStatus status;

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(session, "main", exportName, ZR_NULL, 0,
                                                                        &result));
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, ZrRustBinding_Value_GetKind(result));
    *outValue = UNSIGNED_INT_READ_SENTINEL;
    status = ZrRustBinding_Value_ReadInt(result, outValue);
    ZrRustBinding_GetLastErrorInfo(outErrorInfo);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    return status;
}

static void unsigned_int_assert_rejected(ZrRustBindingStatus status,
                                         TZrInt64 value,
                                         const ZrRustBindingErrorInfo *errorInfo) {
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, status);
    TEST_ASSERT_EQUAL_INT64(UNSIGNED_INT_READ_SENTINEL, value);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, errorInfo->status);
    TEST_ASSERT_NOT_NULL(strstr(errorInfo->message, "does not fit in int64"));
}

static void unsigned_int_observe_export(ZrRustBindingProjectSession *session,
                                        const TZrChar *exportName,
                                        UnsignedIntReadCapture *capture) {
    ZrRustBindingErrorInfo errorInfo;
    TZrInt64 value = 0;

    memset(capture, 0, sizeof(*capture));
    memset(&errorInfo, 0, sizeof(errorInfo));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          unsigned_int_read_export(session, exportName, &value, &errorInfo));
    TEST_ASSERT_EQUAL_INT64(0, value);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)capture->callCount);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_VALUE_KIND_INT, capture->kind);
}

/* Value_ReadInt 与 NativeArgumentView_ReadInt 共用同一条范围规则：INT64_MAX 仍可读，2^63 起返回参数错误。 */
static void test_rust_binding_read_int_rejects_unsigned_values_beyond_int64(void) {
    static const TZrChar *projectName = "unsigned_int_read_project";
    static const TZrChar *mainSource =
            "let host = import(\"unsigned_host\");\n"
            "pub fn largestSigned(): uint { return <uint> 9223372036854775807; }\n"
            "pub fn firstUnrepresentable(): uint { return largestSigned() + <uint> 1; }\n"
            "pub fn largestUnsigned(): uint { return <uint> -1; }\n"
            "pub fn observeLargestSigned(): int { return host.observe(largestSigned()); }\n"
            "pub fn observeFirstUnrepresentable(): int { return host.observe(firstUnrepresentable()); }\n"
            "pub fn observeLargestUnsigned(): int { return host.observe(largestUnsigned()); }\n"
            "return 0;\n";
    TZrChar workspaceRoot[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    UnsignedIntReadCapture capture;
    ZrRustBindingErrorInfo errorInfo;
    ZrRustBindingNativeParameterDescriptor parameter;
    ZrRustBindingNativeFunctionDescriptor functionDescriptor;
    ZrRustBindingScaffoldOptions scaffoldOptions;
    ZrRustBindingRuntimeOptions runtimeOptions;
    ZrRustBindingRunOptions runOptions;
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;
    ZrRustBindingNativeModule *module = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *registration = ZR_NULL;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingProjectSession *session = ZR_NULL;
    ZrRustBindingStatus status;
    TZrInt64 value = 0;

    memset(&capture, 0, sizeof(capture));
    memset(&errorInfo, 0, sizeof(errorInfo));
    memset(&parameter, 0, sizeof(parameter));
    memset(&functionDescriptor, 0, sizeof(functionDescriptor));
    memset(&scaffoldOptions, 0, sizeof(scaffoldOptions));
    memset(&runtimeOptions, 0, sizeof(runtimeOptions));
    memset(&runOptions, 0, sizeof(runOptions));

    parameter.name = "value";
    parameter.typeName = "uint";
    parameter.documentation = "unsigned value observed through the argument view";
    functionDescriptor.name = "observe";
    functionDescriptor.minArgumentCount = 1;
    functionDescriptor.maxArgumentCount = 1;
    functionDescriptor.callback = native_unsigned_int_observe_callback;
    functionDescriptor.userData = &capture;
    functionDescriptor.returnTypeName = "int";
    functionDescriptor.documentation = "Records how the argument view reads an unsigned value.";
    functionDescriptor.parameters = &parameter;
    functionDescriptor.parameterCount = 1;

    build_workspace_root("unsigned_int_read", workspaceRoot, sizeof(workspaceRoot));
    clean_directory_tree(workspaceRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", workspaceRoot);
    scaffoldOptions.rootPath = workspaceRoot;
    scaffoldOptions.projectName = projectName;
    scaffoldOptions.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Project_Scaffold(&scaffoldOptions, &workspace));
    TEST_ASSERT_NOT_NULL(workspace);
    TEST_ASSERT_TRUE(write_text_file(mainPath, mainSource));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_NewStandard(&runtimeOptions, &runtime));
    TEST_ASSERT_NOT_NULL(runtime);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_New("unsigned_host", &builder));
    TEST_ASSERT_NOT_NULL(builder);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_AddFunction(builder, &functionDescriptor));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModuleBuilder_Free(builder));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &registration));
    TEST_ASSERT_NOT_NULL(registration);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(runtime, workspace, &runOptions, &session));
    TEST_ASSERT_NOT_NULL(session);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          unsigned_int_read_export(session, "largestSigned", &value, &errorInfo));
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, value);
    status = unsigned_int_read_export(session, "firstUnrepresentable", &value, &errorInfo);
    unsigned_int_assert_rejected(status, value, &errorInfo);
    status = unsigned_int_read_export(session, "largestUnsigned", &value, &errorInfo);
    unsigned_int_assert_rejected(status, value, &errorInfo);

    unsigned_int_observe_export(session, "observeLargestSigned", &capture);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, capture.readStatus);
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, capture.value);
    unsigned_int_observe_export(session, "observeFirstUnrepresentable", &capture);
    unsigned_int_assert_rejected(capture.readStatus, capture.value, &capture.errorInfo);
    unsigned_int_observe_export(session, "observeLargestUnsigned", &capture);
    unsigned_int_assert_rejected(capture.readStatus, capture.value, &capture.errorInfo);

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectSession_Free(session));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
}

#include "execution_budget_cases.h"
#include "export_argument_cases.h"

int main(void) {
    ZrTests_WindowsCrashDiagnostics_Install();
    UNITY_BEGIN();

    RUN_FILTERED_TEST(test_rust_binding_scaffold_compile_and_run_round_trip);
    RUN_FILTERED_TEST(test_rust_binding_open_missing_project_reports_not_found_error_info);
    RUN_FILTERED_TEST(test_rust_binding_scaffold_rejects_truncated_entry_source_path);
    RUN_FILTERED_TEST(test_rust_binding_scaffold_rejects_truncated_project_file_path);
    RUN_FILTERED_TEST(test_rust_binding_scaffold_rejects_oversized_project_name);
    RUN_FILTERED_TEST(test_rust_binding_bare_runtime_run_reports_unsupported_error_info);
    RUN_FILTERED_TEST(test_rust_binding_incremental_toggle_prunes_stale_intermediate_and_keeps_binary_run_stable);
    RUN_FILTERED_TEST(test_rust_binding_run_named_module_preserves_module_name_and_program_args);
    RUN_FILTERED_TEST(test_rust_binding_owned_value_array_and_object_accessors);
    RUN_FILTERED_TEST(test_rust_binding_scalar_value_kind_and_ownership_metadata);
    RUN_FILTERED_TEST(test_rust_binding_call_module_export_with_owned_arguments);
    RUN_FILTERED_TEST(test_rust_binding_export_arguments_preserve_result_root);
    RUN_FILTERED_TEST(test_rust_binding_project_session_calls_zero_arg_export_after_entry_run);
    RUN_FILTERED_TEST(test_rust_binding_project_session_checkpoint_rolls_back_failed_export_state);
    RUN_FILTERED_TEST(test_rust_binding_project_session_checkpoint_stats_exclude_checkpoint_owners);
    RUN_FILTERED_TEST(test_rust_binding_native_module_registration_roundtrip);
    RUN_FILTERED_TEST(test_rust_binding_project_session_gc_rejects_nested_native_call);
    RUN_FILTERED_TEST(test_rust_binding_native_module_registration_release_allows_re_registration);
    RUN_FILTERED_TEST(test_rust_binding_native_builder_rejects_invalid_function_descriptor);
    RUN_FILTERED_TEST(test_rust_binding_selected_native_link_contract);
    RUN_FILTERED_TEST(test_rust_binding_read_int_rejects_unsigned_values_beyond_int64);
    RUN_FILTERED_TEST(test_rust_binding_execution_budget_instruction_boundary_and_recovery);
    RUN_FILTERED_TEST(test_rust_binding_execution_budget_deadline_and_native_cancel);

    return UNITY_END();
}
