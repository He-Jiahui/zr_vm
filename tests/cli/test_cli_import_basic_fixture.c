#include "unity.h"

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

void setUp(void) {}

void tearDown(void) {}

static TZrBool copy_file_bytes(const TZrChar *sourcePath, const TZrChar *destinationPath) {
    FILE *sourceFile;
    FILE *destinationFile;
    TZrByte buffer[4096];
    size_t readCount;

    if (sourcePath == ZR_NULL || destinationPath == ZR_NULL ||
        !ZrTests_Path_EnsureParentDirectory(destinationPath)) {
        return ZR_FALSE;
    }

    sourceFile = fopen(sourcePath, "rb");
    if (sourceFile == ZR_NULL) {
        return ZR_FALSE;
    }

    destinationFile = fopen(destinationPath, "wb");
    if (destinationFile == ZR_NULL) {
        fclose(sourceFile);
        return ZR_FALSE;
    }

    while ((readCount = fread(buffer, 1, sizeof(buffer), sourceFile)) > 0) {
        if (fwrite(buffer, 1, readCount, destinationFile) != readCount) {
            fclose(destinationFile);
            fclose(sourceFile);
            return ZR_FALSE;
        }
    }

    fclose(destinationFile);
    fclose(sourceFile);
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
                                                       "import_basic_fixture",
                                                       "root",
                                                       "",
                                                       buffer,
                                                       bufferSize));
}

/* 把 import_basic 项目复制到生成目录，允许反复编译并保留源 fixture 不变。 */
static void prepare_import_basic_fixture(TZrChar *rootPath,
                                         TZrSize rootPathSize,
                                         TZrChar *projectPath,
                                         TZrSize projectPathSize) {
    TZrChar fixtureProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureMainPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureGreetPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationMainPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationGreetPath[ZR_TESTS_PATH_MAX];

    TEST_ASSERT_NOT_NULL(rootPath);
    TEST_ASSERT_NOT_NULL(projectPath);

    build_generated_fixture_root(rootPath, rootPathSize);
    clean_directory_tree(rootPath);

    TEST_ASSERT_TRUE(ZrTests_Path_GetProjectFile("import_basic",
                                                 "import_basic.zrp",
                                                 fixtureProjectPath,
                                                 sizeof(fixtureProjectPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetProjectFile("import_basic",
                                                 "src/main.zr",
                                                 fixtureMainPath,
                                                 sizeof(fixtureMainPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetProjectFile("import_basic",
                                                 "src/greet.zr",
                                                 fixtureGreetPath,
                                                 sizeof(fixtureGreetPath)));

    snprintf(destinationProjectPath, sizeof(destinationProjectPath), "%s/import_basic.zrp", rootPath);
    snprintf(destinationMainPath, sizeof(destinationMainPath), "%s/src/main.zr", rootPath);
    snprintf(destinationGreetPath, sizeof(destinationGreetPath), "%s/src/greet.zr", rootPath);

    TEST_ASSERT_TRUE(copy_file_bytes(fixtureProjectPath, destinationProjectPath));
    TEST_ASSERT_TRUE(copy_file_bytes(fixtureMainPath, destinationMainPath));
    TEST_ASSERT_TRUE(copy_file_bytes(fixtureGreetPath, destinationGreetPath));

    snprintf(projectPath, projectPathSize, "%s", destinationProjectPath);
}

static void init_compile_command(SZrCliCommand *command, const TZrChar *projectPath) {
    TEST_ASSERT_NOT_NULL(command);
    TEST_ASSERT_NOT_NULL(projectPath);

    memset(command, 0, sizeof(*command));
    command->mode = ZR_CLI_MODE_COMPILE_PROJECT;
    command->projectPath = projectPath;
    command->emitIntermediate = ZR_TRUE;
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

static TZrBool file_contains_text(const TZrChar *path, const TZrChar *needle) {
    FILE *file;
    TZrChar buffer[4096];
    size_t readCount;

    TEST_ASSERT_NOT_NULL(path);
    TEST_ASSERT_NOT_NULL(needle);

    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    readCount = fread(buffer, 1, sizeof(buffer) - 1u, file);
    fclose(file);
    buffer[readCount] = '\0';
    return strstr(buffer, needle) != ZR_NULL ? ZR_TRUE : ZR_FALSE;
}

/* 用跨模块可调用导出在重编译后运行，覆盖编译产物与运行时链接接口。 */
static void test_cli_import_basic_callable_export_runs_after_recompile(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary summary;
    SZrCliRunCapture capture;

    memset(&summary, 0, sizeof(summary));
    memset(&capture, 0, sizeof(capture));

    prepare_import_basic_fixture(rootPath, sizeof(rootPath), projectPath, sizeof(projectPath));

    init_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)summary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)summary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)summary.removedCount);

    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE_MESSAGE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture),
                             "compiled import_basic callable export fixture should run");
    assert_capture_returns_expected_string(&capture, "hello from import", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

/* Compile both spellings in one graph, then execute the emitted bytecode. */
static void test_dotted_and_slash_imports_share_one_module(void) {
    TZrChar root[ZR_TESTS_PATH_MAX], project[ZR_TESTS_PATH_MAX], path[ZR_TESTS_PATH_MAX];
    SZrCliCommand command;
    SZrCliCompileSummary summary = {0};
    SZrCliRunCapture capture = {0};
    FILE *source;

    prepare_import_basic_fixture(root, sizeof(root), project, sizeof(project));
    snprintf(path, sizeof(path), "%s/src/actors/counter.zr", root);
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(path));
    source = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(source);
    fputs("class Counter {pub static var count:int=0;}\n"
          "pub fn bump():int {Counter.count=Counter.count+1;return Counter.count;}\n"
          "pub fn read():int {return Counter.count;}\n", source);
    fclose(source);
    snprintf(path, sizeof(path), "%s/src/main.zr", root);
    source = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(source);
    fputs("let dotted=import(\"actors.counter\"); let slash=import(\"actors/counter\");\n"
          "dotted.bump(); if(slash.read()!=1){return \"split state\";} return \"shared\";", source);
    fclose(source);

    init_compile_command(&command, project);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(2, summary.compiledCount);
    init_binary_run_command(&command, project);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&command, &capture));
    assert_capture_returns_expected_string(&capture, "shared", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

/* 编译并运行项目，确认请求的字节码报告实际落盘且含反汇编内容。 */
static void test_cli_dump_bytecode_writes_disassembly_report(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar bytecodePath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary summary;
    SZrCliRunCapture capture;

    memset(&summary, 0, sizeof(summary));
    memset(&capture, 0, sizeof(capture));

    prepare_import_basic_fixture(rootPath, sizeof(rootPath), projectPath, sizeof(projectPath));
    TEST_ASSERT_TRUE(strlen(rootPath) + strlen("/bytecode.txt") < sizeof(bytecodePath));
    strcpy(bytecodePath, rootPath);
    strcat(bytecodePath, "/bytecode.txt");

    init_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));

    init_binary_run_command(&runCommand, projectPath);
    runCommand.dumpBytecodeEnabled = ZR_TRUE;
    runCommand.dumpBytecodeOutputPath = bytecodePath;
    TEST_ASSERT_TRUE_MESSAGE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture),
                             "dump bytecode import_basic binary run should succeed");
    assert_capture_returns_expected_string(&capture, "hello from import", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);

    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(bytecodePath, "ZR_DISASSEMBLY function"),
                             "bytecode report should contain the disassembly header");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(bytecodePath, "offset opcode operands"),
                             "bytecode report should contain the disassembly columns");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(bytecodePath, "FUNCTION_RETURN"),
                             "bytecode report should contain opcode names");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(bytecodePath, "; line "),
                             "bytecode report should contain source line comments");
}

/* 运行后检查堆摘要报告，覆盖 CLI 选项到运行时报告写出的传递。 */
static void test_cli_heap_summary_writes_report(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar heapPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary summary;
    SZrCliRunCapture capture;

    memset(&summary, 0, sizeof(summary));
    memset(&capture, 0, sizeof(capture));

    prepare_import_basic_fixture(rootPath, sizeof(rootPath), projectPath, sizeof(projectPath));
    TEST_ASSERT_TRUE(strlen(rootPath) + strlen("/heap.txt") < sizeof(heapPath));
    strcpy(heapPath, rootPath);
    strcat(heapPath, "/heap.txt");

    init_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));

    init_binary_run_command(&runCommand, projectPath);
    runCommand.heapSummaryEnabled = ZR_TRUE;
    runCommand.heapSummaryOutputPath = heapPath;
    TEST_ASSERT_TRUE_MESSAGE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture),
                             "heap summary import_basic binary run should succeed");
    assert_capture_returns_expected_string(&capture, "hello from import", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);

    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(heapPath, "ZR_HEAP_SUMMARY objects"),
                             "heap summary report should contain the object header");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(heapPath, "type string count"),
                             "heap summary report should contain string counts");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(heapPath, "gc collections"),
                             "heap summary report should contain GC collection stats");
}

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
/* 用同一 fixture 运行性能采样，约束报告格式和确定性字段。 */
static void test_cli_profile_writes_deterministic_report(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar profilePath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary summary;
    SZrCliRunCapture capture;

    memset(&summary, 0, sizeof(summary));
    memset(&capture, 0, sizeof(capture));

    prepare_import_basic_fixture(rootPath, sizeof(rootPath), projectPath, sizeof(projectPath));
    TEST_ASSERT_TRUE(strlen(rootPath) + strlen("/profile.txt") < sizeof(profilePath));
    strcpy(profilePath, rootPath);
    strcat(profilePath, "/profile.txt");

    init_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));

    init_binary_run_command(&runCommand, projectPath);
    runCommand.profileEnabled = ZR_TRUE;
    runCommand.profileOutputPath = profilePath;
    TEST_ASSERT_TRUE_MESSAGE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture),
                             "profiled import_basic binary run should succeed");
    assert_capture_returns_expected_string(&capture, "hello from import", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);

    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(profilePath, "ZR_PROFILE deterministic"),
                             "profile report should contain the deterministic header");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(profilePath, "calls"),
                             "profile report should contain the calls column");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(profilePath, "ZR_PROFILE samples"),
                             "profile report should contain the sampling header");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(profilePath, "samples line function source"),
                             "profile report should contain the sampling columns");
}

/* 运行覆盖率采样并检查源行报告，防止只接受选项而不写文件。 */
static void test_cli_coverage_writes_line_report(void) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar coveragePath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary summary;
    SZrCliRunCapture capture;

    memset(&summary, 0, sizeof(summary));
    memset(&capture, 0, sizeof(capture));

    prepare_import_basic_fixture(rootPath, sizeof(rootPath), projectPath, sizeof(projectPath));
    TEST_ASSERT_TRUE(strlen(rootPath) + strlen("/coverage.txt") < sizeof(coveragePath));
    strcpy(coveragePath, rootPath);
    strcat(coveragePath, "/coverage.txt");

    init_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));

    init_binary_run_command(&runCommand, projectPath);
    runCommand.coverageEnabled = ZR_TRUE;
    runCommand.coverageOutputPath = coveragePath;
    TEST_ASSERT_TRUE_MESSAGE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture),
                             "coverage import_basic binary run should succeed");
    assert_capture_returns_expected_string(&capture, "hello from import", "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);

    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(coveragePath, "ZR_COVERAGE lines"),
                             "coverage report should contain the line header");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(coveragePath, "source line executable executed function"),
                             "coverage report should contain the line columns");
    TEST_ASSERT_TRUE_MESSAGE(file_contains_text(coveragePath, " 1 "),
                             "coverage report should contain executed line markers");
}
#endif

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_cli_import_basic_callable_export_runs_after_recompile);
    RUN_TEST(test_dotted_and_slash_imports_share_one_module);
    RUN_TEST(test_cli_dump_bytecode_writes_disassembly_report);
    RUN_TEST(test_cli_heap_summary_writes_report);
#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
    RUN_TEST(test_cli_profile_writes_deterministic_report);
    RUN_TEST(test_cli_coverage_writes_line_report);
#endif

    return UNITY_END();
}
