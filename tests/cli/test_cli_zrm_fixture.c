#include "unity.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/project.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "command/command.h"
#include "compiler/compiler.h"
#include "harness/path_support.h"
#include "runtime/runtime.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/zrm.h"

void setUp(void) {}

void tearDown(void) {}

static TZrBool write_text_file(const TZrChar *destinationPath, const TZrChar *contents) {
    FILE *destinationFile;
    size_t contentLength;

    if (destinationPath == ZR_NULL || contents == ZR_NULL ||
        !ZrTests_Path_EnsureParentDirectory(destinationPath)) {
        return ZR_FALSE;
    }

    destinationFile = fopen(destinationPath, "wb");
    if (destinationFile == ZR_NULL) {
        return ZR_FALSE;
    }

    contentLength = strlen(contents);
    if (contentLength > 0 && fwrite(contents, 1, contentLength, destinationFile) != contentLength) {
        fclose(destinationFile);
        return ZR_FALSE;
    }

    fclose(destinationFile);
    return ZR_TRUE;
}

/* 清理上次生成的测试副本，避免残留 manifest 和产物干扰增量判断。
 * TODO: shell 删除命令的返回值被忽略；需注入删除失败并核对测试是否可能误用残留目录。 */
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

static void build_generated_fixture_root(TZrChar *buffer, TZrSize bufferSize) {
    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("cli",
                                                       "zrm_fixture",
                                                       "root",
                                                       "",
                                                       buffer,
                                                       bufferSize));
}

static void init_compile_command(SZrCliCommand *command, const TZrChar *projectPath, TZrBool emitZrm) {
    TEST_ASSERT_NOT_NULL(command);
    TEST_ASSERT_NOT_NULL(projectPath);

    memset(command, 0, sizeof(*command));
    command->mode = ZR_CLI_MODE_COMPILE_PROJECT;
    command->projectPath = projectPath;
    command->emitIntermediate = ZR_TRUE;
    command->emitZrm = emitZrm;
    command->incremental = ZR_TRUE;
    command->executionMode = ZR_CLI_EXECUTION_MODE_BINARY;
}

static void init_binary_run_command(SZrCliCommand *command, const TZrChar *projectPath) {
    TEST_ASSERT_NOT_NULL(command);
    TEST_ASSERT_NOT_NULL(projectPath);

    memset(command, 0, sizeof(*command));
    command->mode = ZR_CLI_MODE_RUN_PROJECT;
    command->projectPath = projectPath;
    command->executionMode = ZR_CLI_EXECUTION_MODE_BINARY;
}

static void init_binary_run_module_command(SZrCliCommand *command,
                                           const TZrChar *projectPath,
                                           const TZrChar *moduleName) {
    init_binary_run_command(command, projectPath);
    TEST_ASSERT_NOT_NULL(moduleName);
    command->mode = ZR_CLI_MODE_RUN_PROJECT_MODULE;
    command->moduleName = moduleName;
}

static void assert_capture_returns_expected_int(const SZrCliRunCapture *capture,
                                                TZrInt64 expectedValue,
                                                const TZrChar *expectedExecutedVia) {
    TEST_ASSERT_NOT_NULL(capture);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, capture->result.type);
    TEST_ASSERT_EQUAL_INT64(expectedValue, capture->result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_STRING(expectedExecutedVia, capture->executedVia);
}

static void assert_capture_returns_expected_string(const SZrCliRunCapture *capture,
                                                   const TZrChar *expectedValue,
                                                   const TZrChar *expectedExecutedVia) {
    SZrString *resultString;

    TEST_ASSERT_NOT_NULL(capture);
    TEST_ASSERT_NOT_NULL(capture->global);
    TEST_ASSERT_NOT_NULL(capture->global->mainThreadState);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, capture->result.type);
    resultString = ZR_CAST_STRING(capture->global->mainThreadState, capture->result.value.object);
    TEST_ASSERT_NOT_NULL(resultString);
    TEST_ASSERT_EQUAL_STRING(expectedValue, ZrCore_String_GetNativeString(resultString));
    TEST_ASSERT_EQUAL_STRING(expectedExecutedVia, capture->executedVia);
}

/* 生成 provider 与 consumer 项目，以及 provider 的资源，验证磁盘 ZRM 引用和当前程序集资源查询。 */
static void prepare_zrm_reference_runtime_fixture(TZrChar *rootPath,
                                                 TZrSize rootPathSize,
                                                 TZrChar *providerProjectPath,
                                                 TZrSize providerProjectPathSize,
                                                 TZrChar *consumerProjectPath,
                                                 TZrSize consumerProjectPathSize) {
    TZrChar providerSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar consumerSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar consumerResourceProbePath[ZR_TESTS_PATH_MAX];
    TZrChar consumerResourcePath[ZR_TESTS_PATH_MAX];

    static const TZrChar *providerProjectContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"zr.fixture.math\", \"version\": \"1.0.0\", \"output\": \"dist/provider.zrm\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"ops\"\n"
            "}\n";
    static const TZrChar *providerModuleContent =
            "pub var answer: int = 42;\n";
    static const TZrChar *consumerProjectContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"zr.fixture.consumer\", \"version\": \"1.0.0\", \"output\": \"dist/consumer.zrm\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"references\": {\n"
            "    \"math\": { \"assembly\": \"zr.fixture.math\", \"version\": \"1.0.0\", \"path\": \"../provider/dist/provider.zrm\" }\n"
            "  },\n"
            "  \"resources\": {\n"
            "    \"config/runtime.txt\": { \"path\": \"resources/runtime.txt\", \"compress\": true }\n"
            "  }\n"
            "}\n";
    static const TZrChar *consumerModuleContent =
            "let math = import(\"&math.ops\");\n"
            "\n"
            "return math.answer;\n";
    static const TZrChar *consumerResourceProbeContent =
            "let system = import(\"zr.system\");\n"
            "\n"
            "return system.assembly.readResourceText(\"config/runtime.txt\");\n";

    build_generated_fixture_root(rootPath, rootPathSize);
    clean_directory_tree(rootPath);

    snprintf(providerProjectPath, providerProjectPathSize, "%s/provider/provider.zrp", rootPath);
    snprintf(providerSourcePath, sizeof(providerSourcePath), "%s/provider/src/ops.zr", rootPath);
    snprintf(consumerProjectPath, consumerProjectPathSize, "%s/consumer/consumer.zrp", rootPath);
    snprintf(consumerSourcePath, sizeof(consumerSourcePath), "%s/consumer/src/main.zr", rootPath);
    snprintf(consumerResourceProbePath, sizeof(consumerResourceProbePath), "%s/consumer/src/resource_probe.zr", rootPath);
    snprintf(consumerResourcePath, sizeof(consumerResourcePath), "%s/consumer/resources/runtime.txt", rootPath);

    TEST_ASSERT_TRUE(write_text_file(providerProjectPath, providerProjectContent));
    TEST_ASSERT_TRUE(write_text_file(providerSourcePath, providerModuleContent));
    TEST_ASSERT_TRUE(write_text_file(consumerProjectPath, consumerProjectContent));
    TEST_ASSERT_TRUE(write_text_file(consumerSourcePath, consumerModuleContent));
    TEST_ASSERT_TRUE(write_text_file(consumerResourceProbePath, consumerResourceProbeContent));
    TEST_ASSERT_TRUE(write_text_file(consumerResourcePath, "consumer-runtime-resource"));
}

/* 直接查看打包 ZRM 的资源索引，避免运行时成功但包内缺少声明资源。 */
static void assert_zrm_has_resource(const TZrChar *zrmPath, const TZrChar *resourceName) {
    SZrLibrary_ZrmArchive archive;
    TZrChar error[ZR_LIBRARY_ZRM_ERROR_BUFFER_LENGTH];
    const SZrLibrary_ZrmEntryInfo *entry;

    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));

    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(zrmPath, &archive, error, sizeof(error)), error);
    entry = ZrLibrary_Zrm_FindResource(&archive, resourceName);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_EQUAL_STRING(resourceName, entry->logicalName);
    ZrLibrary_Zrm_Close(&archive);
}

/* 先打包 provider，再编译并运行 consumer；分别验证引用模块调用和当前程序集资源读取。 */
static void test_cli_runtime_loads_referenced_zrm_module_and_current_assembly_resource(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar providerProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar consumerProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar providerZrmPath[ZR_TESTS_PATH_MAX];
    TZrChar consumerZrmPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand providerCompileCommand;
    SZrCliCommand consumerCompileCommand;
    SZrCliCommand runCommand;
    SZrCliCommand runResourceCommand;
    SZrCliCompileSummary providerSummary;
    SZrCliCompileSummary consumerSummary;
    SZrCliRunCapture capture;

    memset(&providerSummary, 0, sizeof(providerSummary));
    memset(&consumerSummary, 0, sizeof(consumerSummary));
    memset(&capture, 0, sizeof(capture));

    prepare_zrm_reference_runtime_fixture(rootPath,
                                          sizeof(rootPath),
                                          providerProjectPath,
                                          sizeof(providerProjectPath),
                                          consumerProjectPath,
                                          sizeof(consumerProjectPath));

    init_compile_command(&providerCompileCommand, providerProjectPath, ZR_TRUE);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&providerCompileCommand, &providerSummary));
    TEST_ASSERT_TRUE(providerSummary.packedAssembly);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(providerSummary.zrmPath));

    ZrLibrary_File_PathJoin(rootPath, "provider/dist/provider.zrm", providerZrmPath);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(providerZrmPath));

    init_compile_command(&consumerCompileCommand, consumerProjectPath, ZR_TRUE);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&consumerCompileCommand, &consumerSummary));
    TEST_ASSERT_TRUE(consumerSummary.packedAssembly);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(consumerSummary.zrmPath));

    ZrLibrary_File_PathJoin(rootPath, "consumer/dist/consumer.zrm", consumerZrmPath);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(consumerZrmPath));
    assert_zrm_has_resource(consumerZrmPath, "config/runtime.txt");

    init_binary_run_command(&runCommand, consumerProjectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 42, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
    memset(&capture, 0, sizeof(capture));

    init_binary_run_module_command(&runResourceCommand, consumerProjectPath, "resource_probe");
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runResourceCommand, &capture));
    assert_capture_returns_expected_string(&capture, "consumer-runtime-resource", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

static void write_project_file(const char *root, const char *relative, const char *text) {
    char path[ZR_TESTS_PATH_MAX];
    ZrLibrary_File_PathJoin(root, relative, path);
    TEST_ASSERT_TRUE(write_text_file(path, text));
}

static void test_package_export_roots_retain_host_only_modules_and_dependencies(void) {
    char root[ZR_TESTS_PATH_MAX], manifest[ZR_TESTS_PATH_MAX], consumer[ZR_TESTS_PATH_MAX];
    char error[ZR_LIBRARY_ZRM_ERROR_BUFFER_LENGTH], key[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrCliCommand command;
    SZrCliCompileSummary summary;
    SZrLibrary_ZrmArchive archive = {0};
    const char *project = "{\"manifestVersion\":3,\"name\":\"probe\",\"version\":\"1.0.0\",\"kind\":\"library\","
        "\"assembly\":{\"name\":\"probe\",\"version\":\"1.0.0\",\"output\":\"dist/api.zrm\"},"
        "\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\","
        "\"package\":{\"name\":\"@probe\",\"exports\":{\".\":\"main\",\"./tools\":\"hooks.console\","
        "\"./compat\":\"hooks.console\"}}}";
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("cli", "zrm_fixture", "host_roots", "", root, sizeof(root)));
    clean_directory_tree(root);
    ZrLibrary_File_PathJoin(root, "provider/probe.zrp", manifest);
    TEST_ASSERT_TRUE(write_text_file(manifest, project));
    write_project_file(root, "provider/src/main.zr", "return 0;\n");
    write_project_file(root, "provider/src/hooks/console.zr",
        "module hooks.console; pub fn byName(): int { return 99; } "
        "pub fn other(): int { let dep = import(\"tools.helper\"); return dep.value(); } return 0;\n");
    write_project_file(root, "provider/src/tools/helper.zr", "pub fn value(): int { let leaf = import(\"tools.leaf\"); return leaf.answer() + 1; } return 0;\n");
    write_project_file(root, "provider/src/tools/leaf.zr", "pub fn answer(): int { return 26; } return 0;\n");
    write_project_file(root, "provider/src/orphan.zr", "return 74;\n");
    init_compile_command(&command, manifest, ZR_FALSE);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT(1, summary.compiledCount);
    command.emitZrm = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrLibrary_Zrm_Open(summary.zrmPath, &archive, error, sizeof(error)));
    TEST_ASSERT_EQUAL_UINT(4, archive.moduleCount);
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "main"));
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "hooks/console"));
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "tools/helper"));
    TEST_ASSERT_NULL(ZrLibrary_Zrm_FindModule(&archive, "orphan"));
    ZrLibrary_Zrm_Close(&archive);

    /* The consumer knows only the archive and calls an export no script references. */
    ZrLibrary_File_PathJoin(root, "consumer/run.zrp", consumer);
    TEST_ASSERT_TRUE(write_text_file(consumer,
        "{\"manifestVersion\":1,\"name\":\"consumer\",\"version\":\"1.0.0\",\"source\":\"src\","
        "\"binary\":\"bin\",\"entry\":\"main\",\"references\":{\"lib\":{\"assembly\":\"probe\","
        "\"version\":\"1.0.0\",\"path\":\"../provider/dist/api.zrm\"}}}"));
    /* Cache a workspace module with the same local name as an archive member. */
    write_project_file(root, "consumer/src/tools/helper.zr", "pub fn value(): int { return 701; } return 0;\n");
    SZrGlobalState *global = ZrLibrary_CommonState_CommonGlobalState_New(consumer);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveImportModuleKey(ZrLibrary_Project_GetFromGlobal(global), "main",
        "&lib.hooks.console", key, sizeof(key), error, sizeof(error)));
    SZrTypeValue out = {0};
    ZrParser_ToGlobalState_Register(global->mainThreadState);
    TEST_ASSERT_TRUE(ZrLib_CallModuleExport(global->mainThreadState, "tools/helper", "value", ZR_NULL, 0, &out));
    TEST_ASSERT_EQUAL_INT64(701, out.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZrLib_CallModuleExport(global->mainThreadState, key, "byName", ZR_NULL, 0, &out));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(out.type));
    TEST_ASSERT_EQUAL_INT64(99, out.value.nativeObject.nativeInt64);
    TEST_ASSERT_TRUE(ZrLib_CallModuleExport(global->mainThreadState, key, "other", ZR_NULL, 0, &out));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(out.type));
    TEST_ASSERT_EQUAL_INT64(27, out.value.nativeObject.nativeInt64);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);

    /* An old .zro must not silently stand in for a missing declared source root. */
    char exportedSource[ZR_TESTS_PATH_MAX];
    ZrLibrary_File_PathJoin(root, "provider/src/hooks/console.zr", exportedSource);
    TEST_ASSERT_EQUAL_INT(0, remove(exportedSource));
    TEST_ASSERT_FALSE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
}

int main(int argc, char **argv) {
    UNITY_BEGIN();

    if (argc == 2 && strcmp(argv[1], "--package-export-roots") == 0) {
        RUN_TEST(test_package_export_roots_retain_host_only_modules_and_dependencies);
    } else {
        RUN_TEST(test_cli_runtime_loads_referenced_zrm_module_and_current_assembly_resource);
    }
    return UNITY_END();
}
