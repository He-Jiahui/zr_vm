#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "command/command.h"
#include "compiler/compiler.h"
#include "harness/path_support.h"
#include "project/project.h"
#include "runtime/runtime.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/project.h"
#include "zr_vm_library/zrm.h"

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

static TZrBool join_path_suffix(const TZrChar *basePath,
                                const TZrChar *suffix,
                                TZrChar *buffer,
                                TZrSize bufferSize) {
    size_t baseLength;
    size_t suffixLength;

    if (basePath == ZR_NULL || suffix == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    baseLength = strlen(basePath);
    suffixLength = strlen(suffix);
    if (baseLength + suffixLength + 1u > bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer, basePath, baseLength);
    memcpy(buffer + baseLength, suffix, suffixLength + 1u);
    return ZR_TRUE;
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

static void assert_text_contains(const TZrChar *text, const TZrChar *needle) {
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_NOT_NULL(needle);
    TEST_ASSERT_NOT_NULL(strstr(text, needle));
}

static void assert_text_not_contains(const TZrChar *text, const TZrChar *needle) {
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_NOT_NULL(needle);
    TEST_ASSERT_NULL(strstr(text, needle));
}

/* 只替换 fixture 中的首个目标片段，使导入关系改动可控且可比较重编译影响。 */
static TZrBool rewrite_text_file_replacing_once(const TZrChar *path,
                                                const TZrChar *needle,
                                                const TZrChar *replacement) {
    TZrChar *source = ZR_NULL;
    TZrSize sourceLength = 0;
    const TZrChar *match;
    size_t prefixLength;
    size_t needleLength;
    size_t replacementLength;
    size_t resultLength;
    TZrChar *result;
    TZrBool success;

    if (path == ZR_NULL || needle == ZR_NULL || replacement == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_ReadTextFile(path, &source, &sourceLength)) {
        return ZR_FALSE;
    }

    match = strstr(source, needle);
    if (match == ZR_NULL) {
        free(source);
        return ZR_FALSE;
    }

    prefixLength = (size_t)(match - source);
    needleLength = strlen(needle);
    replacementLength = strlen(replacement);
    resultLength = sourceLength - needleLength + replacementLength;
    result = (TZrChar *)malloc(resultLength + 1u);
    if (result == ZR_NULL) {
        free(source);
        return ZR_FALSE;
    }

    memcpy(result, source, prefixLength);
    memcpy(result + prefixLength, replacement, replacementLength);
    memcpy(result + prefixLength + replacementLength,
           match + needleLength,
           sourceLength - prefixLength - needleLength + 1u);

    success = write_text_file(path, result);
    free(result);
    free(source);
    return success;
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

static void build_generated_project_root(const TZrChar *baseName, TZrChar *buffer, TZrSize bufferSize) {
    TEST_ASSERT_NOT_NULL(baseName);
    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("cli",
                                                       "project_incremental",
                                                       baseName,
                                                       "",
                                                       buffer,
                                                       bufferSize));
}

/* 从只读项目样例复制到独立生成目录，允许各增量场景修改导入关系而不污染原样例。 */
static TZrBool prepare_decorator_import_fixture_named(const TZrChar *baseName,
                                                      TZrChar *projectRoot,
                                                      TZrSize projectRootSize,
                                                      TZrChar *projectPath,
                                                      TZrSize projectPathSize) {
    TZrChar fixtureProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureMainPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureDecoratedUserPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureDecoratorsPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationMainPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationDecoratedUserPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationDecoratorsPath[ZR_TESTS_PATH_MAX];

    if (baseName == ZR_NULL || projectRoot == ZR_NULL || projectPath == ZR_NULL) {
        return ZR_FALSE;
    }

    build_generated_project_root(baseName, projectRoot, projectRootSize);
    clean_directory_tree(projectRoot);

    if (!ZrTests_Path_GetProjectFile("decorator_import",
                                     "decorator_import.zrp",
                                     fixtureProjectPath,
                                     sizeof(fixtureProjectPath)) ||
        !ZrTests_Path_GetProjectFile("decorator_import", "src/main.zr", fixtureMainPath, sizeof(fixtureMainPath)) ||
        !ZrTests_Path_GetProjectFile("decorator_import",
                                     "src/decorated_user.zr",
                                     fixtureDecoratedUserPath,
                                     sizeof(fixtureDecoratedUserPath)) ||
        !ZrTests_Path_GetProjectFile("decorator_import",
                                     "src/decorators.zr",
                                     fixtureDecoratorsPath,
                                     sizeof(fixtureDecoratorsPath))) {
        return ZR_FALSE;
    }

    snprintf(destinationProjectPath, sizeof(destinationProjectPath), "%s/decorator_import.zrp", projectRoot);
    snprintf(destinationMainPath, sizeof(destinationMainPath), "%s/src/main.zr", projectRoot);
    snprintf(destinationDecoratedUserPath,
             sizeof(destinationDecoratedUserPath),
             "%s/src/decorated_user.zr",
             projectRoot);
    snprintf(destinationDecoratorsPath, sizeof(destinationDecoratorsPath), "%s/src/decorators.zr", projectRoot);

    if (!copy_file_bytes(fixtureProjectPath, destinationProjectPath) ||
        !copy_file_bytes(fixtureMainPath, destinationMainPath) ||
        !copy_file_bytes(fixtureDecoratedUserPath, destinationDecoratedUserPath) ||
        !copy_file_bytes(fixtureDecoratorsPath, destinationDecoratorsPath)) {
        return ZR_FALSE;
    }

    snprintf(projectPath, projectPathSize, "%s", destinationProjectPath);
    return ZR_TRUE;
}

static TZrBool prepare_decorator_import_fixture(TZrChar *projectRoot,
                                                TZrSize projectRootSize,
                                                TZrChar *projectPath,
                                                TZrSize projectPathSize) {
    return prepare_decorator_import_fixture_named("decorator_import",
                                                  projectRoot,
                                                  projectRootSize,
                                                  projectPath,
                                                  projectPathSize);
}

static TZrBool prepare_cli_args_fixture(TZrChar *projectRoot,
                                        TZrSize projectRootSize,
                                        TZrChar *projectPath,
                                        TZrSize projectPathSize) {
    TZrChar fixtureProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureMainPath[ZR_TESTS_PATH_MAX];
    TZrChar fixtureModulePath[ZR_TESTS_PATH_MAX];
    TZrChar destinationProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationMainPath[ZR_TESTS_PATH_MAX];
    TZrChar destinationModulePath[ZR_TESTS_PATH_MAX];

    if (projectRoot == ZR_NULL || projectPath == ZR_NULL) {
        return ZR_FALSE;
    }

    build_generated_project_root("cli_args", projectRoot, projectRootSize);
    clean_directory_tree(projectRoot);

    if (!ZrTests_Path_GetProjectFile("cli_args", "cli_args.zrp", fixtureProjectPath, sizeof(fixtureProjectPath)) ||
        !ZrTests_Path_GetProjectFile("cli_args", "src/main.zr", fixtureMainPath, sizeof(fixtureMainPath)) ||
        !ZrTests_Path_GetProjectFile("cli_args",
                                     "src/tools/seed.zr",
                                     fixtureModulePath,
                                     sizeof(fixtureModulePath))) {
        return ZR_FALSE;
    }

    snprintf(destinationProjectPath, sizeof(destinationProjectPath), "%s/cli_args.zrp", projectRoot);
    snprintf(destinationMainPath, sizeof(destinationMainPath), "%s/src/main.zr", projectRoot);
    snprintf(destinationModulePath, sizeof(destinationModulePath), "%s/src/tools/seed.zr", projectRoot);

    if (!copy_file_bytes(fixtureProjectPath, destinationProjectPath) ||
        !copy_file_bytes(fixtureMainPath, destinationMainPath) ||
        !copy_file_bytes(fixtureModulePath, destinationModulePath)) {
        return ZR_FALSE;
    }

    snprintf(projectPath, projectPathSize, "%s", destinationProjectPath);
    return ZR_TRUE;
}

/* 建立带依赖包的项目副本，验证路径解析从主包根切换到依赖包根。 */
static TZrBool prepare_dependency_path_fixture(TZrChar *projectRoot,
                                               TZrSize projectRootSize,
                                               TZrChar *projectPath,
                                               TZrSize projectPathSize) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"cli_dependency_path\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"dependencies\": {\n"
            "    \"$math\": { \"path\": \"deps/math/math.zrp\", \"version\": \"1.0.0\" }\n"
            "  }\n"
            "}\n";
    static const TZrChar *mathProjectContent =
            "{\n"
            "  \"name\": \"math\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"index\",\n"
            "  \"version\": \"1.0.0\"\n"
            "}\n";
    TZrChar mathProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];

    if (projectRoot == ZR_NULL || projectPath == ZR_NULL) {
        return ZR_FALSE;
    }

    build_generated_project_root("dependency_path", projectRoot, projectRootSize);
    clean_directory_tree(projectRoot);

    snprintf(projectPath, projectPathSize, "%s/dependency_path.zrp", projectRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", projectRoot);
    snprintf(mathProjectPath, sizeof(mathProjectPath), "%s/deps/math/math.zrp", projectRoot);

    return write_text_file(projectPath, projectContent) &&
           write_text_file(mainPath, "pub fn run(): i32 { return 0; }\n") &&
           write_text_file(mathProjectPath, mathProjectContent);
}

/* 建立可实际编译的依赖项目，检查依赖模块产物归属。 */
static TZrBool prepare_dependency_compile_fixture(TZrChar *projectRoot,
                                                  TZrSize projectRootSize,
                                                  TZrChar *projectPath,
                                                  TZrSize projectPathSize) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"cli_dependency_compile\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"dependencies\": {\n"
            "    \"$math\": { \"path\": \"deps/math/math.zrp\", \"version\": \"1.0.0\" }\n"
            "  }\n"
            "}\n";
    static const TZrChar *mainContent =
            "let sum = import(\"&math.ops.sum\");\n"
            "pub fn run(): i32 { return 0; }\n";
    static const TZrChar *mathProjectContent =
            "{\n"
            "  \"name\": \"math\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"index\",\n"
            "  \"version\": \"1.0.0\"\n"
            "}\n";
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar mathProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar mathModulePath[ZR_TESTS_PATH_MAX];

    if (projectRoot == ZR_NULL || projectPath == ZR_NULL) {
        return ZR_FALSE;
    }

    build_generated_project_root("dependency_compile", projectRoot, projectRootSize);
    clean_directory_tree(projectRoot);

    snprintf(projectPath, projectPathSize, "%s/dependency_compile.zrp", projectRoot);
    snprintf(mainPath, sizeof(mainPath), "%s/src/main.zr", projectRoot);
    snprintf(mathProjectPath, sizeof(mathProjectPath), "%s/deps/math/math.zrp", projectRoot);
    snprintf(mathModulePath, sizeof(mathModulePath), "%s/deps/math/src/ops/sum.zr", projectRoot);

    return write_text_file(projectPath, projectContent) &&
           write_text_file(mainPath, mainContent) &&
           write_text_file(mathProjectPath, mathProjectContent) &&
           write_text_file(mathModulePath, "pub var value = 1;\n");
}

/* 从项目全局状态读取持久化 manifest，使增量统计与磁盘清单能交叉验证。 */
static TZrBool load_manifest_for_project(const TZrChar *projectPath,
                                         SZrCliProjectContext *projectContext,
                                         SZrCliIncrementalManifest *manifest) {
    SZrGlobalState *global;
    TZrBool success = ZR_FALSE;

    if (projectPath == ZR_NULL || projectContext == ZR_NULL || manifest == ZR_NULL) {
        return ZR_FALSE;
    }

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    if (global == ZR_NULL) {
        return ZR_FALSE;
    }

    success = ZrCli_ProjectContext_FromGlobal(projectContext, global, projectPath) &&
              ZrCli_Project_LoadManifest(projectContext, manifest);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    return success;
}

static void init_incremental_compile_command(SZrCliCommand *command, const TZrChar *projectPath) {
    TEST_ASSERT_NOT_NULL(command);
    TEST_ASSERT_NOT_NULL(projectPath);

    memset(command, 0, sizeof(*command));
    command->mode = ZR_CLI_MODE_COMPILE_PROJECT;
    command->projectPath = projectPath;
    command->emitIntermediate = ZR_TRUE;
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

static void assert_capture_returns_expected_int(const SZrCliRunCapture *capture,
                                                TZrInt64 expectedValue,
                                                const TZrChar *expectedExecutedVia) {
    TEST_ASSERT_NOT_NULL(capture);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, capture->result.type);
    TEST_ASSERT_EQUAL_INT64(expectedValue, capture->result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_STRING(expectedExecutedVia, capture->executedVia);
}

static void assert_manifest_entry_has_single_import(const SZrCliManifestEntry *entry, const TZrChar *expectedImport) {
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_NOT_NULL(expectedImport);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)entry->imports.count);
    TEST_ASSERT_NOT_NULL(entry->imports.items);
    TEST_ASSERT_EQUAL_STRING(expectedImport, entry->imports.items[0]);
}

static void assert_manifest_entry_has_no_imports(const SZrCliManifestEntry *entry) {
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)entry->imports.count);
}

static void assert_manifest_entry_missing(const SZrCliIncrementalManifest *manifest, const TZrChar *moduleName) {
    TEST_ASSERT_NOT_NULL(manifest);
    TEST_ASSERT_NOT_NULL(moduleName);
    TEST_ASSERT_NULL(ZrCli_Project_FindManifestEntryConst(manifest, moduleName));
}

/* 首次编译、无修改重编译及两次运行互相对照，保护 manifest 跳过计数和产物哈希稳定性。 */
static void test_cli_incremental_decorator_import_compile_skips_clean_rebuild_and_keeps_binary_run_stable(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZroPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZriPath[ZR_TESTS_PATH_MAX];
    TZrChar firstMainZroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    TZrChar firstDecoratedUserZroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    TZrChar firstDecoratorsZroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary firstSummary;
    SZrCliCompileSummary secondSummary;
    SZrCliProjectContext projectContext;
    SZrCliIncrementalManifest manifest;
    const SZrCliManifestEntry *mainEntry;
    const SZrCliManifestEntry *decoratedUserEntry;
    const SZrCliManifestEntry *decoratorsEntry;
    SZrCliRunCapture capture;

    memset(&firstSummary, 0, sizeof(firstSummary));
    memset(&secondSummary, 0, sizeof(secondSummary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(&manifest, 0, sizeof(manifest));
    memset(&capture, 0, sizeof(capture));
    memset(firstMainZroHash, 0, sizeof(firstMainZroHash));
    memset(firstDecoratedUserZroHash, 0, sizeof(firstDecoratedUserZroHash));
    memset(firstDecoratorsZroHash, 0, sizeof(firstDecoratorsZroHash));

    TEST_ASSERT_TRUE(prepare_decorator_import_fixture(projectRoot,
                                                      sizeof(projectRoot),
                                                      projectPath,
                                                      sizeof(projectPath)));

    init_incremental_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &firstSummary));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)firstSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.removedCount);

    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_EQUAL_UINT32(4u, (unsigned int)manifest.version);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)manifest.count);

    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext, "main", mainZroPath, sizeof(mainZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorated_user",
                                                     decoratedUserZroPath,
                                                     sizeof(decoratedUserZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorators",
                                                     decoratorsZroPath,
                                                     sizeof(decoratorsZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext, "main", mainZriPath, sizeof(mainZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorated_user",
                                                           decoratedUserZriPath,
                                                           sizeof(decoratedUserZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorators",
                                                           decoratorsZriPath,
                                                           sizeof(decoratorsZriPath)));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZriPath));

    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    decoratedUserEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorated_user");
    decoratorsEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorators");
    TEST_ASSERT_NOT_NULL(mainEntry);
    TEST_ASSERT_NOT_NULL(decoratedUserEntry);
    TEST_ASSERT_NOT_NULL(decoratorsEntry);
    assert_manifest_entry_has_single_import(mainEntry, "decorated_user");
    assert_manifest_entry_has_single_import(decoratedUserEntry, "decorators");
    assert_manifest_entry_has_no_imports(decoratorsEntry);

    snprintf(firstMainZroHash, sizeof(firstMainZroHash), "%s", mainEntry->zroHash);
    snprintf(firstDecoratedUserZroHash, sizeof(firstDecoratedUserZroHash), "%s", decoratedUserEntry->zroHash);
    snprintf(firstDecoratorsZroHash, sizeof(firstDecoratorsZroHash), "%s", decoratorsEntry->zroHash);
    ZrCli_Project_Manifest_Free(&manifest);

    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
    memset(&capture, 0, sizeof(capture));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &secondSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)secondSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)secondSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)secondSummary.removedCount);

    memset(&projectContext, 0, sizeof(projectContext));
    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_EQUAL_UINT32(4u, (unsigned int)manifest.version);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)manifest.count);

    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    decoratedUserEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorated_user");
    decoratorsEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorators");
    TEST_ASSERT_NOT_NULL(mainEntry);
    TEST_ASSERT_NOT_NULL(decoratedUserEntry);
    TEST_ASSERT_NOT_NULL(decoratorsEntry);
    assert_manifest_entry_has_single_import(mainEntry, "decorated_user");
    assert_manifest_entry_has_single_import(decoratedUserEntry, "decorators");
    assert_manifest_entry_has_no_imports(decoratorsEntry);
    TEST_ASSERT_EQUAL_STRING(firstMainZroHash, mainEntry->zroHash);
    TEST_ASSERT_EQUAL_STRING(firstDecoratedUserZroHash, decoratedUserEntry->zroHash);
    TEST_ASSERT_EQUAL_STRING(firstDecoratorsZroHash, decoratorsEntry->zroHash);
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

/* 移除源码导入后重编译，验证不可达模块从 manifest 与磁盘产物同时退出而程序仍能运行。 */
static void test_cli_incremental_decorator_import_prunes_removed_modules_and_keeps_binary_run_consistent(void) {
    static const TZrChar *replacementMainSource = "return 7;\n";
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar mainZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZroPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZriPath[ZR_TESTS_PATH_MAX];
    TZrChar prunedMainZroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary firstSummary;
    SZrCliCompileSummary pruneSummary;
    SZrCliCompileSummary stableSummary;
    SZrCliProjectContext projectContext;
    SZrCliIncrementalManifest manifest;
    const SZrCliManifestEntry *mainEntry;
    SZrCliRunCapture capture;

    memset(&firstSummary, 0, sizeof(firstSummary));
    memset(&pruneSummary, 0, sizeof(pruneSummary));
    memset(&stableSummary, 0, sizeof(stableSummary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(&manifest, 0, sizeof(manifest));
    memset(&capture, 0, sizeof(capture));
    memset(prunedMainZroHash, 0, sizeof(prunedMainZroHash));

    TEST_ASSERT_TRUE(prepare_decorator_import_fixture_named("decorator_import_prune",
                                                            projectRoot,
                                                            sizeof(projectRoot),
                                                            projectPath,
                                                            sizeof(projectPath)));

    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", mainSourcePath, sizeof(mainSourcePath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot,
                                      "/src/decorated_user.zr",
                                      decoratedUserSourcePath,
                                      sizeof(decoratedUserSourcePath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot,
                                      "/src/decorators.zr",
                                      decoratorsSourcePath,
                                      sizeof(decoratorsSourcePath)));

    init_incremental_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &firstSummary));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)firstSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.removedCount);

    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext, "main", mainZroPath, sizeof(mainZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorated_user",
                                                     decoratedUserZroPath,
                                                     sizeof(decoratedUserZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorators",
                                                     decoratorsZroPath,
                                                     sizeof(decoratorsZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext, "main", mainZriPath, sizeof(mainZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorated_user",
                                                           decoratedUserZriPath,
                                                           sizeof(decoratedUserZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorators",
                                                           decoratorsZriPath,
                                                           sizeof(decoratorsZriPath)));
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_TRUE(write_text_file(mainSourcePath, replacementMainSource));
    TEST_ASSERT_EQUAL_INT(0, remove(decoratedUserSourcePath));
    TEST_ASSERT_EQUAL_INT(0, remove(decoratorsSourcePath));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &pruneSummary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)pruneSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)pruneSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)pruneSummary.removedCount);

    memset(&projectContext, 0, sizeof(projectContext));
    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_EQUAL_UINT32(4u, (unsigned int)manifest.version);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)manifest.count);

    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    TEST_ASSERT_NOT_NULL(mainEntry);
    assert_manifest_entry_has_no_imports(mainEntry);
    assert_manifest_entry_missing(&manifest, "decorated_user");
    assert_manifest_entry_missing(&manifest, "decorators");
    snprintf(prunedMainZroHash, sizeof(prunedMainZroHash), "%s", mainEntry->zroHash);
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZroPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZroPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZriPath));

    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 7, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
    memset(&capture, 0, sizeof(capture));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &stableSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)stableSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.removedCount);

    memset(&projectContext, 0, sizeof(projectContext));
    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)manifest.count);
    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    TEST_ASSERT_NOT_NULL(mainEntry);
    assert_manifest_entry_has_no_imports(mainEntry);
    TEST_ASSERT_EQUAL_STRING(prunedMainZroHash, mainEntry->zroHash);
    assert_manifest_entry_missing(&manifest, "decorated_user");
    assert_manifest_entry_missing(&manifest, "decorators");
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 7, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

/* 重命名导入目标后只重建受影响模块，复用未变依赖并清除旧产物。 */
static void test_cli_incremental_decorator_import_rename_reuses_clean_dependencies_and_prunes_old_artifacts(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar oldModuleSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar newModuleSourcePath[ZR_TESTS_PATH_MAX];
    TZrChar oldModuleZroPath[ZR_TESTS_PATH_MAX];
    TZrChar oldModuleZriPath[ZR_TESTS_PATH_MAX];
    TZrChar newModuleZroPath[ZR_TESTS_PATH_MAX];
    TZrChar newModuleZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary firstSummary;
    SZrCliCompileSummary renameSummary;
    SZrCliCompileSummary stableSummary;
    SZrCliProjectContext projectContext;
    SZrCliIncrementalManifest manifest;
    const SZrCliManifestEntry *mainEntry;
    const SZrCliManifestEntry *renamedEntry;
    const SZrCliManifestEntry *decoratorsEntry;
    SZrCliRunCapture capture;

    memset(&firstSummary, 0, sizeof(firstSummary));
    memset(&renameSummary, 0, sizeof(renameSummary));
    memset(&stableSummary, 0, sizeof(stableSummary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(&manifest, 0, sizeof(manifest));
    memset(&capture, 0, sizeof(capture));
    memset(decoratorsZroHash, 0, sizeof(decoratorsZroHash));

    TEST_ASSERT_TRUE(prepare_decorator_import_fixture_named("decorator_import_rename",
                                                            projectRoot,
                                                            sizeof(projectRoot),
                                                            projectPath,
                                                            sizeof(projectPath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", mainSourcePath, sizeof(mainSourcePath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot,
                                      "/src/decorated_user.zr",
                                      oldModuleSourcePath,
                                      sizeof(oldModuleSourcePath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot,
                                      "/src/decorated_user_v2.zr",
                                      newModuleSourcePath,
                                      sizeof(newModuleSourcePath)));

    init_incremental_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &firstSummary));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)firstSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.removedCount);

    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorated_user",
                                                     oldModuleZroPath,
                                                     sizeof(oldModuleZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorated_user",
                                                           oldModuleZriPath,
                                                           sizeof(oldModuleZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorators",
                                                     newModuleZroPath,
                                                     sizeof(newModuleZroPath)));
    decoratorsEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorators");
    TEST_ASSERT_NOT_NULL(decoratorsEntry);
    snprintf(decoratorsZroHash, sizeof(decoratorsZroHash), "%s", decoratorsEntry->zroHash);
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_EQUAL_INT(0, rename(oldModuleSourcePath, newModuleSourcePath));
    TEST_ASSERT_TRUE(rewrite_text_file_replacing_once(newModuleSourcePath,
                "module decorated_user;",
                "module decorated_user_v2;"));
    TEST_ASSERT_TRUE(rewrite_text_file_replacing_once(mainSourcePath,
                                                       "let decorated = import(\"decorated_user\")",
                                                       "let decorated = import(\"decorated_user_v2\")"));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &renameSummary));
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)renameSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)renameSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)renameSummary.removedCount);

    memset(&projectContext, 0, sizeof(projectContext));
    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_EQUAL_UINT32(4u, (unsigned int)manifest.version);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)manifest.count);

    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorated_user_v2",
                                                     newModuleZroPath,
                                                     sizeof(newModuleZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorated_user_v2",
                                                           newModuleZriPath,
                                                           sizeof(newModuleZriPath)));
    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    renamedEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorated_user_v2");
    decoratorsEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "decorators");
    TEST_ASSERT_NOT_NULL(mainEntry);
    TEST_ASSERT_NOT_NULL(renamedEntry);
    TEST_ASSERT_NOT_NULL(decoratorsEntry);
    assert_manifest_entry_has_single_import(mainEntry, "decorated_user_v2");
    assert_manifest_entry_has_single_import(renamedEntry, "decorators");
    assert_manifest_entry_has_no_imports(decoratorsEntry);
    TEST_ASSERT_EQUAL_STRING(decoratorsZroHash, decoratorsEntry->zroHash);
    assert_manifest_entry_missing(&manifest, "decorated_user");
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_FALSE(ZrTests_File_Exists(oldModuleZroPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(oldModuleZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(newModuleZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(newModuleZriPath));

    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
    memset(&capture, 0, sizeof(capture));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &stableSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)stableSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.removedCount);

    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

static void test_cli_disabling_aot_c_removes_module_placements(void) {
    TZrChar root[ZR_TESTS_PATH_MAX];
    TZrChar project[ZR_TESTS_PATH_MAX];
    TZrChar source[ZR_TESTS_PATH_MAX];
    TZrChar generated[ZR_TESTS_PATH_MAX];
    TZrChar placements[ZR_TESTS_PATH_MAX];
    SZrCliCommand command;
    SZrCliCompileSummary summary = {0};

    build_generated_project_root("aot_placements_toggle", root, sizeof(root));
    clean_directory_tree(root);
    TEST_ASSERT_TRUE(join_path_suffix(root, "/app.zrp", project, sizeof(project)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/src/main.zr", source, sizeof(source)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/out/aot_c/src/main.c", generated, sizeof(generated)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/out/aot_c/placements.json", placements, sizeof(placements)));
    TEST_ASSERT_TRUE(write_text_file(project, "{\"name\":\"app\",\"source\":\"src\",\"binary\":\"out\",\"entry\":\"main\"}"));
    TEST_ASSERT_TRUE(write_text_file(source, "return 42;\n"));

    init_incremental_compile_command(&command, project);
    command.emitAotC = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(generated));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(placements));

    command.emitAotC = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.skippedCount);
    TEST_ASSERT_FALSE(ZrTests_File_Exists(generated));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(placements));

    command.emitAotC = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(generated));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(placements));

    command.incremental = ZR_FALSE;
    command.emitAotC = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(generated));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(placements));
}

static void test_cli_native_aot_outputs_follow_the_command(void) {
    TZrChar root[ZR_TESTS_PATH_MAX];
    TZrChar project[ZR_TESTS_PATH_MAX];
    TZrChar source[ZR_TESTS_PATH_MAX];
    TZrChar object[ZR_TESTS_PATH_MAX];
    TZrChar llvm[ZR_TESTS_PATH_MAX];
    TZrBytePtr bytes = ZR_NULL;
    TZrSize length = 0;
    SZrCliCommand command;
    SZrCliCompileSummary summary = {0};

    build_generated_project_root("aot_native_toggle", root, sizeof(root));
    clean_directory_tree(root);
    TEST_ASSERT_TRUE(join_path_suffix(root, "/app.zrp", project, sizeof(project)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/src/main.zr", source, sizeof(source)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/out/aot_native/src/main.o", object, sizeof(object)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/out/aot_llvm/src/main.ll", llvm, sizeof(llvm)));
    TEST_ASSERT_TRUE(write_text_file(project, "{\"name\":\"app\",\"source\":\"src\",\"binary\":\"out\",\"entry\":\"main\"}"));
    TEST_ASSERT_TRUE(write_text_file(source, "return 42;\n"));

    init_incremental_compile_command(&command, project);
    command.emitAotObject = ZR_TRUE;
    command.emitAotLlvm = ZR_TRUE;
    command.aotTargetTriple = "x86_64-unknown-linux-gnu";
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(object, &bytes, &length));
    TEST_ASSERT_TRUE(length > 4u && memcmp(bytes, "\177ELF", 4u) == 0);
    free(bytes);
    TEST_ASSERT_TRUE(ZrTests_File_Exists(llvm));

    /* A new target rebuilds the object although the source did not change. */
    command.aotTargetTriple = "x86_64-pc-windows-msvc";
    command.emitAotLlvm = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(object, &bytes, &length));
    TEST_ASSERT_TRUE(length > 2u && bytes[0] == 0x64u && bytes[1] == 0x86u);
    free(bytes);
    TEST_ASSERT_FALSE(ZrTests_File_Exists(llvm));

    /* An unsupported target fails and leaves no stale object. */
    command.aotTargetTriple = "riscv64-unknown-linux-gnu";
    TEST_ASSERT_FALSE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(object));

    command.aotTargetTriple = ZR_NULL;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(object));
    command.emitAotObject = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.skippedCount);
    TEST_ASSERT_FALSE(ZrTests_File_Exists(object));
}

/* 关闭中间产物时，可达模块的旧 .zri 也应删除，避免下次构建误读。 */
static void test_cli_incremental_disabling_intermediate_prunes_stale_zri_for_reachable_modules(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZroPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZroPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratedUserZriPath[ZR_TESTS_PATH_MAX];
    TZrChar decoratorsZriPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCommand runCommand;
    SZrCliCompileSummary firstSummary;
    SZrCliCompileSummary pruneIntermediateSummary;
    SZrCliCompileSummary stableSummary;
    SZrCliProjectContext projectContext;
    SZrCliIncrementalManifest manifest;
    SZrCliRunCapture capture;

    memset(&firstSummary, 0, sizeof(firstSummary));
    memset(&pruneIntermediateSummary, 0, sizeof(pruneIntermediateSummary));
    memset(&stableSummary, 0, sizeof(stableSummary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(&manifest, 0, sizeof(manifest));
    memset(&capture, 0, sizeof(capture));

    TEST_ASSERT_TRUE(prepare_decorator_import_fixture_named("decorator_import_intermediate_toggle",
                                                            projectRoot,
                                                            sizeof(projectRoot),
                                                            projectPath,
                                                            sizeof(projectPath)));

    init_incremental_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &firstSummary));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)firstSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.removedCount);

    TEST_ASSERT_TRUE(load_manifest_for_project(projectPath, &projectContext, &manifest));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext, "main", mainZroPath, sizeof(mainZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorated_user",
                                                     decoratedUserZroPath,
                                                     sizeof(decoratedUserZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "decorators",
                                                     decoratorsZroPath,
                                                     sizeof(decoratorsZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext, "main", mainZriPath, sizeof(mainZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorated_user",
                                                           decoratedUserZriPath,
                                                           sizeof(decoratedUserZriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "decorators",
                                                           decoratorsZriPath,
                                                           sizeof(decoratorsZriPath)));
    ZrCli_Project_Manifest_Free(&manifest);

    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZriPath));

    compileCommand.emitIntermediate = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &pruneIntermediateSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)pruneIntermediateSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)pruneIntermediateSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)pruneIntermediateSummary.removedCount);

    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratedUserZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(decoratorsZroPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZriPath));

    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
    memset(&capture, 0, sizeof(capture));

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &stableSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)stableSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)stableSummary.removedCount);
    TEST_ASSERT_FALSE(ZrTests_File_Exists(mainZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratedUserZriPath));
    TEST_ASSERT_FALSE(ZrTests_File_Exists(decoratorsZriPath));

    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 31, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

/* 点分模块名须映射到嵌套源文件与产物路径。 */
static void test_cli_project_path_resolution_maps_dotted_module_name_to_nested_artifacts(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];
    TZrChar zroPath[ZR_TESTS_PATH_MAX];
    TZrChar zriPath[ZR_TESTS_PATH_MAX];
    TZrChar aotCPath[ZR_TESTS_PATH_MAX];
    SZrGlobalState *global = ZR_NULL;
    SZrCliProjectContext projectContext;

    memset(&projectContext, 0, sizeof(projectContext));
    memset(sourcePath, 0, sizeof(sourcePath));
    memset(zroPath, 0, sizeof(zroPath));
    memset(zriPath, 0, sizeof(zriPath));
    memset(aotCPath, 0, sizeof(aotCPath));

    TEST_ASSERT_TRUE(prepare_cli_args_fixture(projectRoot,
                                              sizeof(projectRoot),
                                              projectPath,
                                              sizeof(projectPath)));

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveSourcePath(&projectContext, "tools.seed", sourcePath, sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext, "tools.seed", zroPath, sizeof(zroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext, "tools.seed", zriPath, sizeof(zriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveAotCPath(&projectContext, "tools.seed", aotCPath, sizeof(aotCPath)));
    normalize_path_text(sourcePath);
    normalize_path_text(zroPath);
    normalize_path_text(zriPath);
    normalize_path_text(aotCPath);
    TEST_ASSERT_TRUE(text_ends_with(sourcePath, "/src/tools/seed.zr"));
    TEST_ASSERT_TRUE(text_ends_with(zroPath, "/bin/tools/seed.zro"));
    TEST_ASSERT_TRUE(text_ends_with(zriPath, "/bin/tools/seed.zri"));
    TEST_ASSERT_TRUE(text_ends_with(aotCPath, "/bin/aot_c/src/tools/seed.c"));
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
}

/* 依赖模块路径应落在其包目录，避免写入主项目 bin。 */
static void test_cli_project_path_resolution_maps_dependency_module_to_package_roots(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];
    TZrChar zroPath[ZR_TESTS_PATH_MAX];
    TZrChar zriPath[ZR_TESTS_PATH_MAX];
    TZrChar aotCPath[ZR_TESTS_PATH_MAX];
    SZrGlobalState *global = ZR_NULL;
    SZrCliProjectContext projectContext;

    memset(&projectContext, 0, sizeof(projectContext));
    memset(sourcePath, 0, sizeof(sourcePath));
    memset(zroPath, 0, sizeof(zroPath));
    memset(zriPath, 0, sizeof(zriPath));
    memset(aotCPath, 0, sizeof(aotCPath));

    TEST_ASSERT_TRUE(prepare_dependency_path_fixture(projectRoot,
                                                     sizeof(projectRoot),
                                                     projectPath,
                                                     sizeof(projectPath)));

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveSourcePath(&projectContext,
                                                     "$math@1.0.0/ops/sum",
                                                     sourcePath,
                                                     sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "$math@1.0.0/ops/sum",
                                                     zroPath,
                                                     sizeof(zroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "$math@1.0.0/ops/sum",
                                                           zriPath,
                                                           sizeof(zriPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveAotCPath(&projectContext,
                                                   "$math@1.0.0/ops/sum",
                                                   aotCPath,
                                                   sizeof(aotCPath)));
    normalize_path_text(sourcePath);
    normalize_path_text(zroPath);
    normalize_path_text(zriPath);
    normalize_path_text(aotCPath);
    TEST_ASSERT_TRUE(text_ends_with(sourcePath, "/deps/math/src/ops/sum.zr"));
    TEST_ASSERT_TRUE(text_ends_with(zroPath, "/deps/math/bin/ops/sum.zro"));
    TEST_ASSERT_TRUE(text_ends_with(zriPath, "/deps/math/bin/ops/sum.zri"));
    TEST_ASSERT_TRUE(text_ends_with(aotCPath, "/deps/math/bin/aot_c/src/ops/sum.c"));
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
}

/* 项目 full AOT 配置应进入 writer 选项而非停留在 manifest 字段。 */
static void test_cli_project_aot_mode_applies_full_aot_writer_option(void) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"cli_project_aot_mode\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"aotMode\": \"full-aot\"\n"
            "}\n";
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    SZrGlobalState *global = ZR_NULL;
    SZrCliProjectContext projectContext;
    SZrAotWriterOptions options;

    memset(&projectContext, 0, sizeof(projectContext));
    memset(&options, 0, sizeof(options));

    build_generated_project_root("aot_mode_full", projectRoot, sizeof(projectRoot));
    clean_directory_tree(projectRoot);
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/aot_mode_full.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", mainPath, sizeof(mainPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(mainPath, "pub fn run(): i32 { return 0; }\n"));

    options.requireExecutableLowering = ZR_TRUE;
    options.enableCodeStripping = ZR_TRUE;
    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Compiler_ApplyProjectAotWriterOptions(&projectContext, &options));
    TEST_ASSERT_TRUE(options.requireFullAot);
    TEST_ASSERT_TRUE(options.stripGeneratedSymbols);
    TEST_ASSERT_TRUE(options.requireExecutableLowering);
    TEST_ASSERT_TRUE(options.enableCodeStripping);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
}

/* 未开启 full AOT 时维持 hybrid 写出选项的默认值。 */
static void test_cli_project_aot_mode_keeps_hybrid_writer_option_default(void) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"cli_project_aot_mode_hybrid\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\"\n"
            "}\n";
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    SZrGlobalState *global = ZR_NULL;
    SZrCliProjectContext projectContext;
    SZrAotWriterOptions options;

    memset(&projectContext, 0, sizeof(projectContext));
    memset(&options, 0, sizeof(options));

    build_generated_project_root("aot_mode_hybrid", projectRoot, sizeof(projectRoot));
    clean_directory_tree(projectRoot);
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/aot_mode_hybrid.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", mainPath, sizeof(mainPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(mainPath, "pub fn run(): i32 { return 0; }\n"));

    options.requireFullAot = ZR_TRUE;
    options.stripGeneratedSymbols = ZR_TRUE;
    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Compiler_ApplyProjectAotWriterOptions(&projectContext, &options));
    TEST_ASSERT_FALSE(options.requireFullAot);
    TEST_ASSERT_FALSE(options.stripGeneratedSymbols);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
}

/* 仅切换项目模式也要重新生成 C；两种模式的 unsupported 策略都默认为 error。 */
static void test_cli_incremental_aot_c_tracks_full_and_hybrid_modes(void) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"cli_emit_aot_c_full\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"aotMode\": \"full-aot\"\n"
            "}\n";
    static const TZrChar *sourceContent =
            "struct Stamp {\n"
            "    pub var value: int;\n"
            "    pub @constructor(value: int) { this.value = value; }\n"
            "}\n"
            "class RefA { }\n"
            "fn stamp<T>(value: T): Stamp where T: class {\n"
            "    var local: Stamp = init Stamp(42);\n"
            "    return local;\n"
            "}\n"
            "var input: RefA;\n"
            "var returned: Stamp = stamp<RefA>(input);\n"
            "return returned.value;";
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainPath[ZR_TESTS_PATH_MAX];
    TZrChar aotCPath[ZR_TESTS_PATH_MAX];
    TZrChar *aotCText = ZR_NULL;
    TZrSize aotCTextLength = 0;
    SZrCliCommand compileCommand;
    SZrCliCompileSummary summary;
    SZrGlobalState *global = ZR_NULL;
    SZrCliProjectContext projectContext;

    memset(&summary, 0, sizeof(summary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(aotCPath, 0, sizeof(aotCPath));

    build_generated_project_root("aot_c_emit_full", projectRoot, sizeof(projectRoot));
    clean_directory_tree(projectRoot);
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/aot_c_emit_full.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", mainPath, sizeof(mainPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(mainPath, sourceContent));

    init_incremental_compile_command(&compileCommand, projectPath);
    compileCommand.emitAotC = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)summary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)summary.removedCount);

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveAotCPath(&projectContext, "main", aotCPath, sizeof(aotCPath)));
    normalize_path_text(aotCPath);
    TEST_ASSERT_TRUE(text_ends_with(aotCPath, "/bin/aot_c/src/main.c"));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(aotCPath));
    TEST_ASSERT_TRUE(ZrCli_Project_ReadTextFile(aotCPath, &aotCText, &aotCTextLength));
    assert_text_contains(aotCText, "/* descriptor.moduleName = main */");
    assert_text_contains(aotCText, "/* descriptor.inputKind = 2 */");
    assert_text_contains(aotCText, "/* symbol_stripping.generatedSymbols = 1 */");
    assert_text_contains(aotCText, "/* zr_aot_generic_call_typed_full_aot_no_deopt */");
    assert_text_not_contains(aotCText, "/* zr_aot_generic_call_typed_missing_instance_deopt deopt=");
    assert_text_not_contains(aotCText, "\"generic call typed missing AOT instance\"");
    assert_text_contains(aotCText, "/* zr_aot_value_exec_call_typed_inline_struct_full_aot_direct */");
    assert_text_contains(aotCText, "ZrLibrary_AotRuntime_CallInlineStruct(state,");
    assert_text_not_contains(aotCText, "/* zr_aot_value_exec_call_typed_metadata_guard */");
    assert_text_not_contains(aotCText, "ZrLibrary_AotRuntime_CanUseTypedDirectCall(state, &frame,");
    assert_text_not_contains(aotCText, "\"typed inline struct direct call metadata drift\"");
    free(aotCText);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.skippedCount);

    TEST_ASSERT_TRUE(rewrite_text_file_replacing_once(projectPath, "full-aot", "hybrid"));
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.compiledCount);
    TEST_ASSERT_TRUE(ZrCli_Project_ReadTextFile(aotCPath, &aotCText, &aotCTextLength));
    assert_text_contains(aotCText, "/* symbol_stripping.generatedSymbols = 0 */");
    assert_text_contains(aotCText, "/* zr_aot_generic_call_typed_missing_instance_deopt deopt=");
    assert_text_not_contains(aotCText, "/* zr_aot_generic_call_typed_full_aot_no_deopt */");
    free(aotCText);

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.skippedCount);

    TEST_ASSERT_TRUE(rewrite_text_file_replacing_once(projectPath, "hybrid", "full-aot"));
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)summary.compiledCount);
    TEST_ASSERT_TRUE(ZrCli_Project_ReadTextFile(aotCPath, &aotCText, &aotCTextLength));
    assert_text_contains(aotCText, "/* symbol_stripping.generatedSymbols = 1 */");
    assert_text_contains(aotCText, "/* zr_aot_generic_call_typed_full_aot_no_deopt */");
    assert_text_not_contains(aotCText, "/* zr_aot_generic_call_typed_missing_instance_deopt deopt=");
    free(aotCText);
}

/* typeof 需要运行时反射；增量切换到 full AOT 时不可跳过完整性校验。 */
static void test_cli_incremental_full_aot_rejects_cached_hybrid_reflection(void) {
    TZrChar root[ZR_TESTS_PATH_MAX], projectPath[ZR_TESTS_PATH_MAX], mainPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand command;
    SZrCliCompileSummary summary = {0};

    build_generated_project_root("aot_mode_reflection", root, sizeof(root));
    clean_directory_tree(root);
    TEST_ASSERT_TRUE(join_path_suffix(root, "/app.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(join_path_suffix(root, "/src/main.zr", mainPath, sizeof(mainPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath,
            "{\"name\":\"reflection\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\",\"aotMode\":\"hybrid\"}"));
    TEST_ASSERT_TRUE(write_text_file(mainPath, "var value: int = 42; return typeof(value);"));
    init_incremental_compile_command(&command, projectPath);
    command.emitAotC = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_TRUE(rewrite_text_file_replacing_once(projectPath, "hybrid", "full-aot"));
    TEST_ASSERT_FALSE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    command.incremental = ZR_FALSE;
    TEST_ASSERT_FALSE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
}

/* 编译跨包导入时，依赖模块的二进制产物应保存在依赖包根。 */
static void test_cli_incremental_compiles_dependency_modules_into_package_binary_root(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar mainZroPath[ZR_TESTS_PATH_MAX];
    TZrChar dependencyZroPath[ZR_TESTS_PATH_MAX];
    TZrChar dependencyZriPath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCompileSummary firstSummary;
    SZrCliCompileSummary secondSummary;
    SZrCliProjectContext projectContext;
    SZrCliIncrementalManifest manifest;
    const SZrCliManifestEntry *mainEntry;
    const SZrCliManifestEntry *dependencyEntry;
    SZrGlobalState *global = ZR_NULL;

    memset(&firstSummary, 0, sizeof(firstSummary));
    memset(&secondSummary, 0, sizeof(secondSummary));
    memset(&projectContext, 0, sizeof(projectContext));
    memset(&manifest, 0, sizeof(manifest));
    memset(mainZroPath, 0, sizeof(mainZroPath));
    memset(dependencyZroPath, 0, sizeof(dependencyZroPath));
    memset(dependencyZriPath, 0, sizeof(dependencyZriPath));

    TEST_ASSERT_TRUE(prepare_dependency_compile_fixture(projectRoot,
                                                        sizeof(projectRoot),
                                                        projectPath,
                                                        sizeof(projectPath)));

    init_incremental_compile_command(&compileCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &firstSummary));
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)firstSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)firstSummary.removedCount);

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(ZrCli_ProjectContext_FromGlobal(&projectContext, global, projectPath));
    TEST_ASSERT_TRUE(ZrCli_Project_LoadManifest(&projectContext, &manifest));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext, "main", mainZroPath, sizeof(mainZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveBinaryPath(&projectContext,
                                                     "$math@1.0.0/ops/sum",
                                                     dependencyZroPath,
                                                     sizeof(dependencyZroPath)));
    TEST_ASSERT_TRUE(ZrCli_Project_ResolveIntermediatePath(&projectContext,
                                                           "$math@1.0.0/ops/sum",
                                                           dependencyZriPath,
                                                           sizeof(dependencyZriPath)));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(mainZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(dependencyZroPath));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(dependencyZriPath));
    normalize_path_text(dependencyZroPath);
    normalize_path_text(dependencyZriPath);
    TEST_ASSERT_TRUE(text_ends_with(dependencyZroPath, "/deps/math/bin/ops/sum.zro"));
    TEST_ASSERT_TRUE(text_ends_with(dependencyZriPath, "/deps/math/bin/ops/sum.zri"));

    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)manifest.count);
    mainEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "main");
    dependencyEntry = ZrCli_Project_FindManifestEntryConst(&manifest, "$math@1.0.0/ops/sum");
    TEST_ASSERT_NOT_NULL(mainEntry);
    TEST_ASSERT_NOT_NULL(dependencyEntry);
    assert_manifest_entry_has_single_import(mainEntry, "$math@1.0.0/ops/sum");
    assert_manifest_entry_has_no_imports(dependencyEntry);
    ZrCli_Project_Manifest_Free(&manifest);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    global = ZR_NULL;

    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &secondSummary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)secondSummary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned int)secondSummary.skippedCount);
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned int)secondSummary.removedCount);
    if (global != ZR_NULL) {
        ZrLibrary_CommonState_CommonGlobalState_Free(global);
    }
}

/* ZRM 打包只纳入可达模块及声明资源，防止将无关文件一并发布。 */
static void test_cli_compile_emit_zrm_packs_reachable_modules_and_resources(void) {
    static const TZrChar *projectContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"decorator_import\", \"version\": \"1.2.3\", \"output\": \"dist/decorator_import.zrm\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"resources\": { \"config/default.txt\": { \"path\": \"resources/default.txt\", \"compress\": true } }\n"
            "}\n";
    static const TZrByte resourceText[] = "resource packed by cli emit-zrm\n";
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar resourcePath[ZR_TESTS_PATH_MAX];
    SZrCliCommand compileCommand;
    SZrCliCompileSummary summary;
    SZrLibrary_ZrmArchive archive;
    const SZrLibrary_ZrmEntryInfo *resourceEntry;
    TZrByte *resourceBytes = ZR_NULL;
    TZrSize resourceByteCount = 0;
    TZrChar error[ZR_LIBRARY_ZRM_ERROR_BUFFER_LENGTH];

    memset(&compileCommand, 0, sizeof(compileCommand));
    memset(&summary, 0, sizeof(summary));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));

    TEST_ASSERT_TRUE(prepare_decorator_import_fixture_named("decorator_import_zrm",
                                                            projectRoot,
                                                            sizeof(projectRoot),
                                                            projectPath,
                                                            sizeof(projectPath)));
    snprintf(resourcePath, sizeof(resourcePath), "%s/resources/default.txt", projectRoot);
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(resourcePath, (const TZrChar *)resourceText));

    init_incremental_compile_command(&compileCommand, projectPath);
    compileCommand.emitZrm = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&compileCommand, &summary));
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)summary.compiledCount);
    TEST_ASSERT_TRUE(summary.packedAssembly);
    normalize_path_text(summary.zrmPath);
    TEST_ASSERT_TRUE(text_ends_with(summary.zrmPath, "/dist/decorator_import.zrm"));
    TEST_ASSERT_TRUE(ZrTests_File_Exists(summary.zrmPath));

    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(summary.zrmPath, &archive, error, sizeof(error)), error);
    TEST_ASSERT_EQUAL_STRING("decorator_import", archive.assemblyName);
    TEST_ASSERT_EQUAL_STRING("1.2.3", archive.assemblyVersion);
    TEST_ASSERT_EQUAL_UINT32(3u, (unsigned int)archive.moduleCount);
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "main"));
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "decorated_user"));
    TEST_ASSERT_NOT_NULL(ZrLibrary_Zrm_FindModule(&archive, "decorators"));
    TEST_ASSERT_EQUAL_UINT32(1u, (unsigned int)archive.resourceCount);
    resourceEntry = ZrLibrary_Zrm_FindResource(&archive, "config/default.txt");
    TEST_ASSERT_NOT_NULL(resourceEntry);
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_ReadEntry(&archive,
                                                     resourceEntry->entryName,
                                                     &resourceBytes,
                                                     &resourceByteCount,
                                                     error,
                                                     sizeof(error)),
                             error);
    TEST_ASSERT_EQUAL_UINT32((unsigned int)(sizeof(resourceText) - 1u), (unsigned int)resourceByteCount);
    TEST_ASSERT_EQUAL_MEMORY(resourceText, resourceBytes, sizeof(resourceText) - 1u);
    ZrLibrary_Zrm_FreeBytes(resourceBytes);
    ZrLibrary_Zrm_Close(&archive);
}

static void test_cli_compile_keeps_imports_valid_when_module_collection_grows(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];
    TZrChar mainSource[1024] = {0};
    TZrChar dependencySource[128];
    SZrCliCommand command;
    SZrCliCommand runCommand;
    SZrCliRunCapture capture = {0};
    SZrCliCompileSummary summary = {0};
    size_t used = 0u;

    build_generated_project_root("module_collection_growth", projectRoot, sizeof(projectRoot));
    clean_directory_tree(projectRoot);
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/project.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath,
            "{\"name\":\"module-growth\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}"));
    /* The initial collection has eight records; siblings after dep6 must
     * still be visited after recursively appending dep7 grows the buffer. */
    for (unsigned index = 0u; index < 9u; ++index) {
        int written = snprintf(mainSource + used, sizeof(mainSource) - used,
                "let dep%u = import(\"dep%u\");\n", index, index);
        TEST_ASSERT_TRUE(written > 0 && (size_t)written < sizeof(mainSource) - used);
        used += (size_t)written;
        snprintf(sourcePath, sizeof(sourcePath), "%s/src/dep%u.zr", projectRoot, index);
        snprintf(dependencySource, sizeof(dependencySource), "pub fn value(): int { return %u; }\n", index);
        TEST_ASSERT_TRUE(write_text_file(sourcePath, dependencySource));
    }
    TEST_ASSERT_TRUE(used + strlen("return dep8.value() + dep0.value();\n") < sizeof(mainSource));
    strcat(mainSource, "return dep8.value() + dep0.value();\n");
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", sourcePath, sizeof(sourcePath)));
    TEST_ASSERT_TRUE(write_text_file(sourcePath, mainSource));

    init_incremental_compile_command(&command, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(10u, (unsigned)summary.compiledCount);
    memset(&summary, 0, sizeof(summary));
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)summary.compiledCount);
    TEST_ASSERT_EQUAL_UINT32(10u, (unsigned)summary.skippedCount);
    /* All dependencies have the same exported ABI. Relocation must retain
     * which module each call names, including after binary serialization. */
    init_binary_run_command(&runCommand, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Runtime_RunProjectCapture(&runCommand, &capture));
    assert_capture_returns_expected_int(&capture, 8, "binary");
    ZrCli_Runtime_RunCapture_Free(&capture);
}

static TZrByte *compile_library_after(const TZrChar *projectRoot, const TZrChar *mainSource, TZrSize *outSize) {
    TZrChar path[ZR_TESTS_PATH_MAX];
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrByte *bytes;
    SZrCliCommand command;
    SZrCliCompileSummary summary = {0};
    FILE *output;
    long size;

    clean_directory_tree(projectRoot);
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/project.zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath,
            "{\"name\":\"order\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}"));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/lib.zr", path, sizeof(path)));
    TEST_ASSERT_TRUE(write_text_file(path,
            "module lib;\n"
            "pub class Record {\n"
            "    pub var x: i32;\n"
            "    pub var y: i32;\n"
            "    pub @constructor(x: i32, y: i32) { this.x = x; this.y = y; }\n"
            "    pub static fn newInstance(x: i32, y: i32): Record { return new Record(x, y); }\n"
            "}\n"));
    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/src/main.zr", path, sizeof(path)));
    TEST_ASSERT_TRUE(write_text_file(path, mainSource));
    init_incremental_compile_command(&command, projectPath);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CompileProjectWithSummary(&command, &summary));
    TEST_ASSERT_EQUAL_UINT32(2u, (unsigned)summary.compiledCount);

    TEST_ASSERT_TRUE(join_path_suffix(projectRoot, "/bin/lib.zro", path, sizeof(path)));
    output = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_EQUAL_INT(0, fseek(output, 0, SEEK_END));
    size = ftell(output);
    TEST_ASSERT_GREATER_THAN(0, size);
    rewind(output);
    bytes = malloc((size_t)size);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_EQUAL_UINT64((size_t)size, fread(bytes, 1u, (size_t)size, output));
    fclose(output);
    *outSize = (TZrSize)size;
    return bytes;
}

/* main compiles first, and creating a Record loads lib into the VM. lib must not come out different then. */
static void test_cli_compile_output_ignores_earlier_modules(void) {
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrSize plainSize = 0;
    TZrSize size = 0;
    TZrByte *plain;
    TZrByte *bytes;

    build_generated_project_root("module_order", projectRoot, sizeof(projectRoot));
    plain = compile_library_after(projectRoot, "let lib = import(\"lib\");\nreturn 0;\n", &plainSize);
    bytes = compile_library_after(projectRoot,
            "let lib = import(\"lib\");\nvar record = new lib.Record(3, 4);\nreturn 0;\n", &size);
    TEST_ASSERT_EQUAL_UINT64(plainSize, size);
    TEST_ASSERT_EQUAL_MEMORY(plain, bytes, size);
    free(plain);
    free(bytes);
}

#include "test_cli_comptime_cache_incremental_cases.h"

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_cli_disabling_aot_c_removes_module_placements);
    RUN_TEST(test_cli_native_aot_outputs_follow_the_command);
    RUN_TEST(test_cli_compile_keeps_imports_valid_when_module_collection_grows);
    RUN_TEST(test_cli_compile_output_ignores_earlier_modules);
    RUN_TEST(test_cli_incremental_decorator_import_compile_skips_clean_rebuild_and_keeps_binary_run_stable);
    RUN_TEST(test_cli_incremental_decorator_import_prunes_removed_modules_and_keeps_binary_run_consistent);
    RUN_TEST(test_cli_incremental_decorator_import_rename_reuses_clean_dependencies_and_prunes_old_artifacts);
    RUN_TEST(test_cli_incremental_disabling_intermediate_prunes_stale_zri_for_reachable_modules);
    RUN_TEST(test_cli_project_path_resolution_maps_dotted_module_name_to_nested_artifacts);
    RUN_TEST(test_cli_project_path_resolution_maps_dependency_module_to_package_roots);
    RUN_TEST(test_cli_project_aot_mode_applies_full_aot_writer_option);
    RUN_TEST(test_cli_project_aot_mode_keeps_hybrid_writer_option_default);
    RUN_TEST(test_cli_incremental_aot_c_tracks_full_and_hybrid_modes);
    RUN_TEST(test_cli_incremental_full_aot_rejects_cached_hybrid_reflection);
    RUN_TEST(test_cli_incremental_compiles_dependency_modules_into_package_binary_root);
    RUN_TEST(test_cli_compile_emit_zrm_packs_reachable_modules_and_resources);
    RUN_TEST(test_cli_incremental_persists_comptime_cache_and_recovers_corruption);

    return UNITY_END();
}
