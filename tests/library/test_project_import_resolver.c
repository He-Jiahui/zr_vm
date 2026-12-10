#include "unity.h"

#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/io.h"
#include "zr_vm_core/string.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/project.h"
#include "zr_vm_library/zrm.h"

#include <stdio.h>
#include <string.h>

/* 测试直接调用项目解析入口，观察 parser/loader 共同依赖的规范模块键。 */
extern TZrBool ZrLibrary_Project_ResolveImportModuleKey(const SZrLibrary_Project *project,
                                                        const TZrChar *currentModuleKey,
                                                        const TZrChar *rawSpecifier,
                                                        TZrChar *buffer,
                                                        TZrSize bufferSize,
                                                        TZrChar *errorBuffer,
                                                        TZrSize errorBufferSize);
extern TZrBool ZrLibrary_Project_DeriveCurrentModuleKey(const SZrLibrary_Project *project,
                                                        const TZrChar *sourceName,
                                                        const TZrChar *explicitModuleKey,
                                                        TZrChar *buffer,
                                                        TZrSize bufferSize,
                                                        TZrChar *errorBuffer,
                                                        TZrSize errorBufferSize);

void setUp(void) {}

void tearDown(void) {}

/* 返回借用的 VM 字符串文本，断言必须先于 project/state 销毁。 */
static const TZrChar *test_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }
    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }
    return ZrCore_String_GetNativeString(value);
}

/* 以固定 v1 别名清单隔离相对与 alias 解析；调用者同时拥有 project 和 state。TODO: Project_New 的可写 raw 声明与只读解析实现不符，需统一 const 契约。 */
static SZrLibrary_Project *create_test_project(SZrState **outState) {
    static const TZrChar manifestText[] =
            "{"
            "\"name\":\"resolver-fixture\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"feature/app/main\","
            "\"pathAliases\":{"
            "\"@app\":\"feature/app\","
            "\"@shared\":\"common/shared\""
            "}"
            "}";
    SZrState *state;
    SZrLibrary_Project *project;

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, manifestText, "E:/repo/resolver-fixture/resolver-fixture.zrp");
    TEST_ASSERT_NOT_NULL(project);
    *outState = state;
    return project;
}

static TZrBool write_text_file(const TZrChar *path, const TZrChar *content) {
    FILE *file;
    size_t contentLength;
    size_t written;

    if (path == ZR_NULL || content == ZR_NULL || !ZrTests_Path_EnsureParentDirectory(path)) {
        return ZR_FALSE;
    }

    file = fopen(path, "wb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    contentLength = strlen(content);
    written = fwrite(content, 1, contentLength, file);
    fclose(file);
    return written == contentLength;
}

static TZrBool write_bytes_file(const TZrChar *path, const TZrByte *bytes, TZrSize byteCount) {
    FILE *file;
    size_t written;

    if (path == ZR_NULL || bytes == ZR_NULL || !ZrTests_Path_EnsureParentDirectory(path)) {
        return ZR_FALSE;
    }

    file = fopen(path, "wb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    written = fwrite(bytes, 1, byteCount, file);
    fclose(file);
    return written == byteCount;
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

/* 落盘依赖图含同内容副本、不同版本及环，用于区分去重和包作用域。 */
static SZrLibrary_Project *create_dependency_test_project(SZrState **outState, TZrChar *outProjectPath, TZrSize projectPathSize) {
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar mathPath[ZR_TESTS_PATH_MAX];
    TZrChar mathDuplicatePath[ZR_TESTS_PATH_MAX];
    TZrChar mathV2Path[ZR_TESTS_PATH_MAX];
    TZrChar trigPath[ZR_TESTS_PATH_MAX];
    TZrChar *lastSeparator;
    SZrState *state;
    SZrLibrary_Project *project;

    static const TZrChar *projectContent =
            "{\n"
            "  \"name\": \"root\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"dependencies\": {\n"
            "    \"$math\": { \"path\": \"deps/math/math.zrp\", \"version\": \"1.0.0\" },\n"
            "    \"$mathSame\": \"deps/math_copy/math.zrp\",\n"
            "    \"$mathV2\": \"deps/math_v2/math.zrp\"\n"
            "  }\n"
            "}\n";
    static const TZrChar *mathContent =
            "{\n"
            "  \"name\": \"math\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"index\",\n"
            "  \"version\": \"1.0.0\",\n"
            "  \"pathAliases\": { \"@core\": \"core\" },\n"
            "  \"dependencies\": { \"$trig\": \"../trig/trig.zrp\" }\n"
            "}\n";
    static const TZrChar *mathV2Content =
            "{\n"
            "  \"name\": \"math\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"index\",\n"
            "  \"version\": \"2.0.0\"\n"
            "}\n";
    static const TZrChar *trigContent =
            "{\n"
            "  \"name\": \"trig\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"version\": \"1.0.0\"\n"
            "}\n";

    if (outProjectPath != ZR_NULL && projectPathSize > 0) {
        outProjectPath[0] = '\0';
    }
    if (!ZrTests_Path_GetGeneratedArtifact("library",
                                           "project_dependencies",
                                           "root",
                                           ".zrp",
                                           projectPath,
                                           sizeof(projectPath))) {
        return ZR_NULL;
    }

    snprintf(rootPath, sizeof(rootPath), "%s", projectPath);
    lastSeparator = strrchr(rootPath, '/');
    if (lastSeparator == ZR_NULL) {
        lastSeparator = strrchr(rootPath, '\\');
    }
    if (lastSeparator == ZR_NULL) {
        return ZR_NULL;
    }
    *lastSeparator = '\0';

    ZrLibrary_File_PathJoin(rootPath, "deps/math/math.zrp", mathPath);
    ZrLibrary_File_PathJoin(rootPath, "deps/math_copy/math.zrp", mathDuplicatePath);
    ZrLibrary_File_PathJoin(rootPath, "deps/math_v2/math.zrp", mathV2Path);
    ZrLibrary_File_PathJoin(rootPath, "deps/trig/trig.zrp", trigPath);

    if (!write_text_file(projectPath, projectContent) ||
        !write_text_file(mathPath, mathContent) ||
        !write_text_file(mathDuplicatePath, mathContent) ||
        !write_text_file(mathV2Path, mathV2Content) ||
        !write_text_file(trigPath, trigContent)) {
        return ZR_NULL;
    }

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    if (outProjectPath != ZR_NULL && projectPathSize > 0) {
        snprintf(outProjectPath, projectPathSize, "%s", projectPath);
    }
    *outState = state;
    return project;
}

/* 每个无效清单用例分配独立磁盘路径，使拒绝原因不受旧依赖文件影响。 */
static TZrBool prepare_manifest_validation_fixture(const TZrChar *baseName,
                                                   const TZrChar *dependencyContent,
                                                   const TZrChar *declaredVersion,
                                                   TZrChar *projectPath,
                                                   TZrSize projectPathSize,
                                                   TZrChar *projectContent,
                                                   TZrSize projectContentSize) {
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar dependencyPath[ZR_TESTS_PATH_MAX];
    TZrChar *lastSeparator;

    if (baseName == ZR_NULL || dependencyContent == ZR_NULL || projectPath == ZR_NULL || projectContent == ZR_NULL ||
        projectPathSize == 0 || projectContentSize == 0) {
        return ZR_FALSE;
    }

    if (!ZrTests_Path_GetGeneratedArtifact("library",
                                           "project_dependency_validation",
                                           baseName,
                                           ".zrp",
                                           projectPath,
                                           projectPathSize)) {
        return ZR_FALSE;
    }

    snprintf(rootPath, sizeof(rootPath), "%s", projectPath);
    lastSeparator = strrchr(rootPath, '/');
    if (lastSeparator == ZR_NULL) {
        lastSeparator = strrchr(rootPath, '\\');
    }
    if (lastSeparator == ZR_NULL) {
        return ZR_FALSE;
    }
    *lastSeparator = '\0';

    ZrLibrary_File_PathJoin(rootPath, "deps/bad/bad.zrp", dependencyPath);
    if (declaredVersion != ZR_NULL) {
        snprintf(projectContent,
                 projectContentSize,
                 "{\n"
                 "  \"source\": \"src\",\n"
                 "  \"binary\": \"bin\",\n"
                 "  \"entry\": \"main\",\n"
                 "  \"dependencies\": { \"$bad\": { \"path\": \"deps/bad/bad.zrp\", \"version\": \"%s\" } }\n"
                 "}\n",
                 declaredVersion);
    } else {
        snprintf(projectContent,
                 projectContentSize,
                 "{\n"
                 "  \"source\": \"src\",\n"
                 "  \"binary\": \"bin\",\n"
                 "  \"entry\": \"main\",\n"
                 "  \"dependencies\": { \"$bad\": \"deps/bad/bad.zrp\" }\n"
                 "}\n");
    }

    return write_text_file(projectPath, projectContent) && write_text_file(dependencyPath, dependencyContent);
}

/* TODO: 当前只断言 Project_New 返回空，需核对诊断以防无关语法错误造成假通过。 */
static void assert_project_manifest_rejected(const TZrChar *baseName,
                                             const TZrChar *dependencyContent,
                                             const TZrChar *declaredVersion) {
    SZrState *state;
    SZrLibrary_Project *project;
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar projectContent[ZR_TESTS_PATH_MAX];

    memset(projectPath, 0, sizeof(projectPath));
    memset(projectContent, 0, sizeof(projectContent));
    TEST_ASSERT_TRUE(prepare_manifest_validation_fixture(baseName,
                                                         dependencyContent,
                                                         declaredVersion,
                                                         projectPath,
                                                         sizeof(projectPath),
                                                         projectContent,
                                                         sizeof(projectContent)));

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NULL(project);
    ZrTests_Runtime_State_Destroy(state);
}

/* 项目持有 VM 对象，必须先释放 project 再销毁所属 state。 */
static void destroy_test_project(SZrState *state, SZrLibrary_Project *project) {
    if (state != ZR_NULL && project != ZR_NULL) {
        ZrLibrary_Project_Free(state, project);
    }
    if (state != ZR_NULL) {
        ZrTests_Runtime_State_Destroy(state);
    }
}

/* 成功解析同时核对规范键，不能只看布尔返回。 */
static void assert_import_resolves(const SZrLibrary_Project *project,
                                   const TZrChar *currentModuleKey,
                                   const TZrChar *rawSpecifier,
                                   const TZrChar *expectedModuleKey) {
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveImportModuleKey(project,
                                                             currentModuleKey,
                                                             rawSpecifier,
                                                             resolved,
                                                             sizeof(resolved),
                                                             error,
                                                             sizeof(error)));
    TEST_ASSERT_EQUAL_STRING(expectedModuleKey, resolved);
}

/* 错误输入应带诊断，供上层导入错误定位而非静默失败。 */
static void assert_import_rejected(const SZrLibrary_Project *project,
                                   const TZrChar *currentModuleKey,
                                   const TZrChar *rawSpecifier) {
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_ResolveImportModuleKey(project,
                                                              currentModuleKey,
                                                              rawSpecifier,
                                                              resolved,
                                                              sizeof(resolved),
                                                              error,
                                                              sizeof(error)));
    TEST_ASSERT_NOT_EQUAL('\0', error[0]);
}

static void test_project_import_resolver_accepts_relative_and_alias_specifiers(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_test_project(&state);

    assert_import_resolves(project, "feature/app/main", "feature/app/absolute", "feature/app/absolute");
    assert_import_resolves(project, "feature/app/main", "feature.app.absolute", "feature/app/absolute");
    assert_import_resolves(project, "main", "zr.system", "zr.system");
    assert_import_resolves(project, "main", "native:engine.render", "native:engine.render");
    assert_import_resolves(project, "main", "artifacts/fixture.zrm", "artifacts/fixture.zrm");
    assert_import_resolves(project, "feature/app/main", ".helper.util", "feature/app/helper/util");
    assert_import_resolves(project, "feature/app/main", "..common.math", "feature/common/math");
    assert_import_resolves(project, "feature/app/main", "...root.entry", "root/entry");
    assert_import_resolves(project, "feature/app/main", "@app", "feature/app");
    assert_import_resolves(project, "feature/app/main", "@app.widgets.card", "feature/app/widgets/card");
    assert_import_resolves(project, "feature/app/main", "@shared.crypto.hash", "common/shared/crypto/hash");

    destroy_test_project(state, project);
}

static void test_project_import_resolver_rejects_invalid_relative_and_alias_forms(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_test_project(&state);

    assert_import_rejected(project, "feature/app/main", "./foo");
    assert_import_rejected(project, "feature/app/main", "../foo");
    assert_import_rejected(project, "feature/app/main", ".");
    assert_import_rejected(project, "feature/app/main", "..");
    assert_import_rejected(project, "feature/app/main", ".foo..bar");
    assert_import_rejected(project, "feature/app/main", "@missing");
    assert_import_rejected(project, "feature/app/main", "@app/foo");
    assert_import_rejected(project, "feature/app/main", "@app.");
    assert_import_rejected(project, "main", "..shared.tools");

    destroy_test_project(state, project);
}

static void test_project_import_resolver_derives_current_module_key_from_source_root_and_detects_mismatch(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_test_project(&state);
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE(ZrLibrary_Project_DeriveCurrentModuleKey(project,
                                                             "E:/repo/resolver-fixture/src/feature/app/main.zr",
                                                             ZR_NULL,
                                                             resolved,
                                                             sizeof(resolved),
                                                             error,
                                                             sizeof(error)));
    TEST_ASSERT_EQUAL_STRING("feature/app/main", resolved);

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE(ZrLibrary_Project_DeriveCurrentModuleKey(project,
                                                             "feature/app/helper",
                                                             ZR_NULL,
                                                             resolved,
                                                             sizeof(resolved),
                                                             error,
                                                             sizeof(error)));
    TEST_ASSERT_EQUAL_STRING("feature/app/helper", resolved);

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE(ZrLibrary_Project_DeriveCurrentModuleKey(project,
                                                             "E:/repo/resolver-fixture/src/feature/app/main.zr",
                                                             "feature/app/main",
                                                             resolved,
                                                             sizeof(resolved),
                                                             error,
                                                             sizeof(error)));
    TEST_ASSERT_EQUAL_STRING("feature/app/main", resolved);

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(project,
                                                              "E:/repo/resolver-fixture/src/feature/app/main.zr",
                                                              "feature/other/main",
                                                              resolved,
                                                              sizeof(resolved),
                                                              error,
                                                              sizeof(error)));
    TEST_ASSERT_NOT_EQUAL('\0', error[0]);

    destroy_test_project(state, project);
}

static void test_project_import_resolver_rejects_reserved_official_source_modules(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_test_project(&state);
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(
            project,
            "E:/repo/resolver-fixture/src/zr/reflection.zr",
            "zr.reflection",
            resolved,
            sizeof(resolved),
            error,
            sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "reserved official module root"));

    memset(resolved, 0, sizeof(resolved));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(
            ZR_NULL,
            "zr/system/custom.zr",
            ZR_NULL,
            resolved,
            sizeof(resolved),
            error,
            sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "reserved official module root"));

    destroy_test_project(state, project);
}

static void test_project_import_resolver_resolves_dependency_imports_and_scopes(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_dependency_test_project(&state, ZR_NULL, 0);
    TZrChar sourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar binaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    TEST_ASSERT_EQUAL_UINT32(3u, (TZrUInt32)project->dependencyRefCount);
    TEST_ASSERT_EQUAL_UINT32(3u, (TZrUInt32)project->dependencyPackageCount);
    TEST_ASSERT_EQUAL_UINT32(project->dependencyRefs[0].packageIndex, project->dependencyRefs[1].packageIndex);
    TEST_ASSERT_NOT_EQUAL(project->dependencyRefs[0].packageIndex, project->dependencyRefs[2].packageIndex);

    assert_import_resolves(project, "main", "&math.aaa.bbb", "$math@1.0.0/aaa/bbb");
    assert_import_resolves(project, "main", "&math", "$math@1.0.0/index");
    assert_import_resolves(project, "main", "&mathSame", "$math@1.0.0/index");
    assert_import_resolves(project, "$math@1.0.0/feature/main", "@core.util", "$math@1.0.0/core/util");
    assert_import_resolves(project, "$math@1.0.0/feature/main", ".helper", "$math@1.0.0/feature/helper");
    assert_import_resolves(project, "$math@1.0.0/feature/main", "bare.local", "$math@1.0.0/bare/local");
    assert_import_resolves(project, "$math@1.0.0/feature/main", "&trig.wave", "$trig@1.0.0/wave");
    assert_import_resolves(project, "main", "&mathV2.aaa", "$math@2.0.0/aaa");
    assert_import_resolves(project, "$math@1.0.0/feature/main", "zr.system", "zr.system");
    assert_import_rejected(project, "main", "&missing.tool");

    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveSourcePath(project,
                                                         "$math@1.0.0/aaa/bbb",
                                                         sourcePath,
                                                         sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveBinaryPath(project,
                                                         "$math@1.0.0/aaa/bbb",
                                                         binaryPath,
                                                         sizeof(binaryPath)));
    normalize_path_text(sourcePath);
    normalize_path_text(binaryPath);
    TEST_ASSERT_TRUE(text_ends_with(sourcePath, "/deps/math/src/aaa/bbb.zr"));
    TEST_ASSERT_TRUE(text_ends_with(binaryPath, "/deps/math/bin/aaa/bbb.zro"));

    destroy_test_project(state, project);
}

/* v1 references 应收敛为带身份、版本范围及独立路径的 provider 请求。 */
static void test_project_import_resolver_normalizes_assembly_references(void) {
    SZrState *state;
    SZrLibrary_Project *project;
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar mathPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar providerModuleKey[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar providerError[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrLibrary_ProjectImportProviderLocation providerLocation;
    SZrLibrary_ProjectImportProviderAotLoadRequest providerLoadRequest;
    SZrString *requestedVersion = ZR_NULL;
    SZrString *assemblyName = ZR_NULL;
    SZrString *minVersionInclusive = ZR_NULL;
    SZrString *maxVersionExclusive = ZR_NULL;
    TZrChar *lastSeparator;
    static const TZrChar *projectContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"app.render\", \"version\": \"3.4.5\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"references\": {\n"
            "    \"mathLocal\": {\n"
            "      \"assembly\": \"zr.math\",\n"
            "      \"version\": \"2.1.0\",\n"
            "      \"path\": \"deps/math/math.zrp\",\n"
            "      \"minVersionInclusive\": \"2.0.0\",\n"
            "      \"maxVersionExclusive\": \"3.0.0\"\n"
            "    }\n"
            "  }\n"
            "}\n";
    static const TZrChar *mathContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"zr.math\", \"version\": \"2.1.0\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"index\",\n"
            "  \"pathAliases\": { \"@core\": \"core\" }\n"
            "}\n";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "project_assembly_references",
                                                       "root",
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    snprintf(rootPath, sizeof(rootPath), "%s", projectPath);
    lastSeparator = strrchr(rootPath, '/');
    if (lastSeparator == ZR_NULL) {
        lastSeparator = strrchr(rootPath, '\\');
    }
    TEST_ASSERT_NOT_NULL(lastSeparator);
    *lastSeparator = '\0';
    ZrLibrary_File_PathJoin(rootPath, "deps/math/math.zrp", mathPath);

    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(mathPath, mathContent));

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    TEST_ASSERT_EQUAL_STRING("app.render", test_string_text(project->name));
    TEST_ASSERT_EQUAL_STRING("3.4.5", test_string_text(project->version));
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyRefCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyPackageCount);

    assert_import_resolves(project, "main", "&mathLocal.ops.sum", "$mathLocal@2.1.0/ops/sum");
    assert_import_resolves(project, "main", "&mathLocal", "$mathLocal@2.1.0/index");
    assert_import_resolves(project, "$mathLocal@2.1.0/feature/main", "@core.util", "$mathLocal@2.1.0/core/util");
    memset(&providerLocation, 0, sizeof(providerLocation));
    memset(providerModuleKey, 0, sizeof(providerModuleKey));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_ResolveImportProviderLocation(project,
                                                                             "main",
                                                                             "&mathLocal.ops.sum",
                                                                             providerModuleKey,
                                                                             sizeof(providerModuleKey),
                                                                             &providerLocation,
                                                                             providerError,
                                                                             sizeof(providerError)),
                             providerError);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROJECT_DEPENDENCY_PACKAGE_PROJECT, providerLocation.artifactKind);
    TEST_ASSERT_EQUAL_STRING("$mathLocal@2.1.0/ops/sum", providerModuleKey);
    TEST_ASSERT_EQUAL_STRING("zr.math", test_string_text(providerLocation.assemblyName));
    TEST_ASSERT_EQUAL_STRING("2.1.0", test_string_text(providerLocation.requestedVersion));
    TEST_ASSERT_EQUAL_STRING("2.0.0", test_string_text(providerLocation.minVersionInclusive));
    TEST_ASSERT_EQUAL_STRING("3.0.0", test_string_text(providerLocation.maxVersionExclusive));
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_RUNTIME, providerLocation.providerPhase);
    TEST_ASSERT_EQUAL_STRING("", providerLocation.artifactEntry);
    TEST_ASSERT_EQUAL_STRING("", providerLocation.publicContractHash);
    normalize_path_text(providerLocation.sourcePath);
    normalize_path_text(providerLocation.binaryPath);
    normalize_path_text(providerLocation.intermediatePath);
    TEST_ASSERT_TRUE(text_ends_with(providerLocation.sourcePath, "/deps/math/src/ops/sum.zr"));
    TEST_ASSERT_TRUE(text_ends_with(providerLocation.binaryPath, "/deps/math/bin/ops/sum.zro"));
    TEST_ASSERT_TRUE(text_ends_with(providerLocation.intermediatePath, "/deps/math/bin/ops/sum.zri"));

    memset(&providerLoadRequest, 0, sizeof(providerLoadRequest));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_ResolveImportProviderAotLoadRequest(project,
                                                                                   "main",
                                                                                   "&mathLocal.ops.sum",
                                                                                   ZR_AOT_BACKEND_KIND_C,
                                                                                   &providerLoadRequest,
                                                                                   providerError,
                                                                                   sizeof(providerError)),
                             providerError);
    TEST_ASSERT_EQUAL_INT(ZR_AOT_BACKEND_KIND_C, providerLoadRequest.backendKind);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROJECT_DEPENDENCY_PACKAGE_PROJECT, providerLoadRequest.artifactKind);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_RUNTIME, providerLoadRequest.providerPhase);
    TEST_ASSERT_EQUAL_STRING("$mathLocal@2.1.0/ops/sum", providerLoadRequest.resolvedModuleKey);
    TEST_ASSERT_EQUAL_STRING("ops/sum", providerLoadRequest.descriptorModuleName);
    TEST_ASSERT_EQUAL_STRING("", providerLoadRequest.artifactEntry);
    TEST_ASSERT_EQUAL_STRING("", providerLoadRequest.publicContractHash);
    normalize_path_text(providerLoadRequest.sourcePath);
    normalize_path_text(providerLoadRequest.binaryPath);
    normalize_path_text(providerLoadRequest.intermediatePath);
    normalize_path_text(providerLoadRequest.libraryPath);
    TEST_ASSERT_TRUE(text_ends_with(providerLoadRequest.sourcePath, "/deps/math/src/ops/sum.zr"));
    TEST_ASSERT_TRUE(text_ends_with(providerLoadRequest.binaryPath, "/deps/math/bin/ops/sum.zro"));
    TEST_ASSERT_TRUE(text_ends_with(providerLoadRequest.intermediatePath, "/deps/math/bin/ops/sum.zri"));
    TEST_ASSERT_TRUE(strstr(providerLoadRequest.libraryPath, "/deps/math/bin/aot_c/lib/zrvm_aot_ops_sum.") != ZR_NULL);
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveSourcePath(project,
                                                         "$mathLocal@2.1.0/ops/sum",
                                                         sourcePath,
                                                         sizeof(sourcePath)));
    normalize_path_text(sourcePath);
    TEST_ASSERT_TRUE(text_ends_with(sourcePath, "/deps/math/src/ops/sum.zr"));

    TEST_ASSERT_TRUE(ZrLibrary_Project_GetDependencyImportVersionRange(project,
                                                                       "main",
                                                                       "$mathLocal@2.1.0/ops/sum",
                                                                       &assemblyName,
                                                                       &requestedVersion,
                                                                       &minVersionInclusive,
                                                                       &maxVersionExclusive));
    TEST_ASSERT_EQUAL_STRING("zr.math", test_string_text(assemblyName));
    TEST_ASSERT_EQUAL_STRING("2.1.0", test_string_text(requestedVersion));
    TEST_ASSERT_EQUAL_STRING("2.0.0", test_string_text(minVersionInclusive));
    TEST_ASSERT_EQUAL_STRING("3.0.0", test_string_text(maxVersionExclusive));

    destroy_test_project(state, project);
}

static void test_project_manifest_parses_assembly_output_and_resources(void) {
    SZrState *state;
    SZrLibrary_Project *project;
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar defaultProjectPath[ZR_TESTS_PATH_MAX];
    TZrChar resolvedOutput[ZR_LIBRARY_MAX_PATH_LENGTH];
    static const TZrChar *projectContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"zr.assets\", \"version\": \"1.0.0\", \"output\": \"dist/zr.assets.zrm\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"resources\": {\n"
            "    \"config/default.json\": \"resources/default.json\",\n"
            "    \"images/logo.bin\": { \"path\": \"assets/logo.bin\", \"compress\": false }\n"
            "  }\n"
            "}\n";
    static const TZrChar *defaultOutputContent =
            "{\n"
            "  \"manifestVersion\": 1,\n"
            "  \"assembly\": { \"name\": \"zr.default\", \"version\": \"1.0.0\" },\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\"\n"
            "}\n";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "project_zrm_manifest",
                                                       "resources",
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    TEST_ASSERT_EQUAL_UINT32(2u, (TZrUInt32)project->resourceCount);
    TEST_ASSERT_EQUAL_STRING("config/default.json", test_string_text(project->resources[0].logicalName));
    TEST_ASSERT_EQUAL_STRING("resources/default.json", test_string_text(project->resources[0].sourcePath));
    TEST_ASSERT_TRUE(project->resources[0].compress);
    TEST_ASSERT_EQUAL_STRING("images/logo.bin", test_string_text(project->resources[1].logicalName));
    TEST_ASSERT_EQUAL_STRING("assets/logo.bin", test_string_text(project->resources[1].sourcePath));
    TEST_ASSERT_FALSE(project->resources[1].compress);
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveAssemblyOutputPath(project, resolvedOutput, sizeof(resolvedOutput)));
    normalize_path_text(resolvedOutput);
    TEST_ASSERT_TRUE(text_ends_with(resolvedOutput, "/dist/zr.assets.zrm"));
    destroy_test_project(state, project);

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "project_zrm_manifest",
                                                       "default_output",
                                                       ".zrp",
                                                       defaultProjectPath,
                                                       sizeof(defaultProjectPath)));
    TEST_ASSERT_TRUE(write_text_file(defaultProjectPath, defaultOutputContent));
    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, defaultOutputContent, defaultProjectPath);
    TEST_ASSERT_NOT_NULL(project);
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveAssemblyOutputPath(project, resolvedOutput, sizeof(resolvedOutput)));
    normalize_path_text(resolvedOutput);
    TEST_ASSERT_TRUE(text_ends_with(resolvedOutput, "/bin/zr.default.zrm"));
    destroy_test_project(state, project);
}

/* ZRM 引用是 provider 归档入口，不能退化为普通 source 文件路径。 */
static void test_project_references_accept_zrm_assembly_container(void) {
    SZrState *state;
    SZrLibrary_Project *project;
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar zrmPath[ZR_TESTS_PATH_MAX];
    TZrChar projectContent[ZR_TESTS_PATH_MAX * 2];
    TZrChar resolvedEntry[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar providerModuleKey[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar providerError[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar *lastSeparator;
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule modules[1];
    SZrLibrary_ZrmPackRequest request;
    TZrChar error[ZR_LIBRARY_ZRM_ERROR_BUFFER_LENGTH];
    SZrLibrary_ProjectImportProviderLocation providerLocation;
    SZrString *assemblyName = ZR_NULL;
    SZrString *requestedVersion = ZR_NULL;
    SZrString *minVersionInclusive = ZR_NULL;
    SZrString *maxVersionExclusive = ZR_NULL;
    const SZrLibrary_ZrmArchive *archive = ZR_NULL;
    const SZrLibrary_ZrmEntryInfo *entry = ZR_NULL;
    SZrIo io;
    static const TZrByte fakeModule[] = "zrm referenced module bytes";
    TZrByte readBuffer[sizeof(fakeModule)];
    TZrSize readBytes;
    SZrLibrary_ProjectImportProviderAotLoadRequest providerLoadRequest;

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "project_zrm_reference",
                                                       "root",
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    snprintf(rootPath, sizeof(rootPath), "%s", projectPath);
    lastSeparator = strrchr(rootPath, '/');
    if (lastSeparator == ZR_NULL) {
        lastSeparator = strrchr(rootPath, '\\');
    }
    TEST_ASSERT_NOT_NULL(lastSeparator);
    *lastSeparator = '\0';

    ZrLibrary_File_PathJoin(rootPath, "deps/math/ops_sum.zro", modulePath);
    ZrLibrary_File_PathJoin(rootPath, "deps/math/zr.math.zrm", zrmPath);
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, fakeModule, sizeof(fakeModule) - 1u));

    memset(&assembly, 0, sizeof(assembly));
    assembly.name = "zr.math";
    assembly.version = "2.1.0";
    assembly.kind = "library";
    assembly.entryModule = "ops/sum";
    assembly.providerPhase = ZR_LIBRARY_PROVIDER_PHASE_RUNTIME;
    assembly.publicContractHash = "sha256-zr-math-runtime";
    memset(modules, 0, sizeof(modules));
    modules[0].moduleKey = "ops/sum";
    modules[0].sourcePath = modulePath;
    modules[0].hash = "module-hash";
    memset(&request, 0, sizeof(request));
    request.outputPath = zrmPath;
    request.assembly = assembly;
    request.modules = modules;
    request.moduleCount = 1;
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)), error);

    snprintf(projectContent,
             sizeof(projectContent),
             "{\n"
             "  \"manifestVersion\": 1,\n"
             "  \"assembly\": { \"name\": \"app.render\", \"version\": \"3.4.5\" },\n"
             "  \"source\": \"src\",\n"
             "  \"binary\": \"bin\",\n"
             "  \"entry\": \"main\",\n"
             "  \"references\": {\n"
             "    \"mathLocal\": {\n"
             "      \"assembly\": \"zr.math\",\n"
             "      \"version\": \"2.1.0\",\n"
             "      \"path\": \"deps/math/zr.math.zrm\",\n"
             "      \"minVersionInclusive\": \"2.0.0\",\n"
             "      \"maxVersionExclusive\": \"3.0.0\"\n"
             "    }\n"
             "  }\n"
             "}\n");
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyPackageCount);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROJECT_DEPENDENCY_PACKAGE_ZRM, project->dependencyPackages[0].artifactKind);
    TEST_ASSERT_EQUAL_STRING("zr.math", test_string_text(project->dependencyPackages[0].assemblyName));

    assert_import_resolves(project, "main", "&mathLocal.ops.sum", "$mathLocal@2.1.0/ops/sum");
    memset(&providerLocation, 0, sizeof(providerLocation));
    memset(providerModuleKey, 0, sizeof(providerModuleKey));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_ResolveImportProviderLocation(project,
                                                                             "main",
                                                                             "&mathLocal.ops.sum",
                                                                             providerModuleKey,
                                                                             sizeof(providerModuleKey),
                                                                             &providerLocation,
                                                                             providerError,
                                                                             sizeof(providerError)),
                             providerError);
    TEST_ASSERT_EQUAL_STRING("$mathLocal@2.1.0/ops/sum", providerModuleKey);
    TEST_ASSERT_EQUAL_STRING("zr.math", test_string_text(providerLocation.assemblyName));
    TEST_ASSERT_EQUAL_STRING("2.1.0", test_string_text(providerLocation.requestedVersion));
    TEST_ASSERT_EQUAL_STRING("2.0.0", test_string_text(providerLocation.minVersionInclusive));
    TEST_ASSERT_EQUAL_STRING("3.0.0", test_string_text(providerLocation.maxVersionExclusive));
    TEST_ASSERT_NOT_NULL(providerLocation.archive);
    TEST_ASSERT_NOT_NULL(providerLocation.entry);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", providerLocation.entry->entryName);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_RUNTIME, providerLocation.providerPhase);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", providerLocation.artifactEntry);
    TEST_ASSERT_EQUAL_STRING("sha256-zr-math-runtime", providerLocation.publicContractHash);

    memset(&providerLocation, 0, sizeof(providerLocation));
    memset(providerModuleKey, 0, sizeof(providerModuleKey));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_ResolveImportProviderLocation(project,
                                                                             "main",
                                                                             "&mathLocal",
                                                                             providerModuleKey,
                                                                             sizeof(providerModuleKey),
                                                                             &providerLocation,
                                                                             providerError,
                                                                             sizeof(providerError)),
                             providerError);
    TEST_ASSERT_EQUAL_STRING("$mathLocal@2.1.0/ops/sum", providerModuleKey);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", providerLocation.artifactEntry);

    memset(&providerLoadRequest, 0, sizeof(providerLoadRequest));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_ResolveImportProviderAotLoadRequest(project,
                                                                                   "main",
                                                                                   "&mathLocal.ops.sum",
                                                                                   ZR_AOT_BACKEND_KIND_LLVM,
                                                                                   &providerLoadRequest,
                                                                                   providerError,
                                                                                   sizeof(providerError)),
                             providerError);
    TEST_ASSERT_EQUAL_INT(ZR_AOT_BACKEND_KIND_LLVM, providerLoadRequest.backendKind);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROJECT_DEPENDENCY_PACKAGE_ZRM, providerLoadRequest.artifactKind);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_RUNTIME, providerLoadRequest.providerPhase);
    TEST_ASSERT_EQUAL_STRING("$mathLocal@2.1.0/ops/sum", providerLoadRequest.resolvedModuleKey);
    TEST_ASSERT_EQUAL_STRING("ops/sum", providerLoadRequest.descriptorModuleName);
    TEST_ASSERT_NOT_NULL(providerLoadRequest.archive);
    TEST_ASSERT_NOT_NULL(providerLoadRequest.entry);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", providerLoadRequest.entry->entryName);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", providerLoadRequest.artifactEntry);
    TEST_ASSERT_EQUAL_STRING("sha256-zr-math-runtime", providerLoadRequest.publicContractHash);
    TEST_ASSERT_EQUAL_STRING("", providerLoadRequest.libraryPath);
    TEST_ASSERT_TRUE(ZrLibrary_Project_GetDependencyImportVersionRange(project,
                                                                       "main",
                                                                       "$mathLocal@2.1.0/ops/sum",
                                                                       &assemblyName,
                                                                       &requestedVersion,
                                                                       &minVersionInclusive,
                                                                       &maxVersionExclusive));
    TEST_ASSERT_EQUAL_STRING("zr.math", test_string_text(assemblyName));
    TEST_ASSERT_EQUAL_STRING("2.1.0", test_string_text(requestedVersion));
    TEST_ASSERT_EQUAL_STRING("2.0.0", test_string_text(minVersionInclusive));
    TEST_ASSERT_EQUAL_STRING("3.0.0", test_string_text(maxVersionExclusive));
    TEST_ASSERT_FALSE(ZrLibrary_Project_ResolveSourcePath(project,
                                                          "$mathLocal@2.1.0/ops/sum",
                                                          resolvedEntry,
                                                          sizeof(resolvedEntry)));
    TEST_ASSERT_TRUE(ZrLibrary_Project_ResolveZrmModuleEntry(project,
                                                            "$mathLocal@2.1.0/ops/sum",
                                                            &archive,
                                                            &entry));
    TEST_ASSERT_NOT_NULL(archive);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", entry->entryName);

    state->global->sourceLoaderUserData = project;
    ZrCore_Io_Init(state, &io, ZR_NULL, ZR_NULL, ZR_NULL);
    TEST_ASSERT_TRUE(ZrLibrary_Project_SourceLoadImplementation(state,
                                                                "$mathLocal@2.1.0/ops/sum",
                                                                ZR_NULL,
                                                                &io));
    TEST_ASSERT_TRUE(io.isBinary);
    memset(readBuffer, 0, sizeof(readBuffer));
    readBytes = ZrCore_Io_Read(&io, readBuffer, sizeof(fakeModule) - 1u);
    TEST_ASSERT_EQUAL_UINT32((TZrUInt32)(sizeof(fakeModule) - 1u), (TZrUInt32)readBytes);
    TEST_ASSERT_EQUAL_MEMORY(fakeModule, readBuffer, sizeof(fakeModule) - 1u);
    if (io.close != ZR_NULL) {
        io.close(state, io.customData);
    }

    project->dependencyPackages[0].zrmArchive.providerPhase = ZR_LIBRARY_PROVIDER_PHASE_COMPILE_TOOL;
    memset(&providerLoadRequest, 0, sizeof(providerLoadRequest));
    memset(providerError, 0, sizeof(providerError));
    TEST_ASSERT_FALSE(ZrLibrary_Project_ResolveImportProviderAotLoadRequest(project,
                                                                            "main",
                                                                            "&mathLocal.ops.sum",
                                                                            ZR_AOT_BACKEND_KIND_LLVM,
                                                                            &providerLoadRequest,
                                                                            providerError,
                                                                            sizeof(providerError)));
    TEST_ASSERT_NOT_NULL(strstr(providerError, "phase"));
    ZrCore_Io_Init(state, &io, ZR_NULL, ZR_NULL, ZR_NULL);
    TEST_ASSERT_FALSE(ZrLibrary_Project_SourceLoadImplementation(state,
                                                                 "$mathLocal@2.1.0/ops/sum",
                                                                 ZR_NULL,
                                                                 &io));

    destroy_test_project(state, project);
}

static void test_project_dependency_manifest_validation_rejects_invalid_declarations(void) {
    assert_project_manifest_rejected("version_mismatch",
                                     "{\n"
                                     "  \"name\": \"bad\",\n"
                                     "  \"source\": \"src\",\n"
                                     "  \"binary\": \"bin\",\n"
                                     "  \"entry\": \"main\",\n"
                                     "  \"version\": \"2.0.0\"\n"
                                     "}\n",
                                     "1.0.0");
    assert_project_manifest_rejected("invalid_name",
                                     "{\n"
                                     "  \"name\": \"bad.name\",\n"
                                     "  \"source\": \"src\",\n"
                                     "  \"binary\": \"bin\",\n"
                                     "  \"entry\": \"main\",\n"
                                     "  \"version\": \"1.0.0\"\n"
                                     "}\n",
                                     ZR_NULL);
    assert_project_manifest_rejected("invalid_version",
                                     "{\n"
                                     "  \"name\": \"bad\",\n"
                                     "  \"source\": \"src\",\n"
                                     "  \"binary\": \"bin\",\n"
                                     "  \"entry\": \"main\",\n"
                                     "  \"version\": \"1.0/0\"\n"
                                     "}\n",
                                     ZR_NULL);
    assert_project_manifest_rejected("invalid_entry",
                                     "{\n"
                                     "  \"name\": \"bad\",\n"
                                     "  \"source\": \"src\",\n"
                                     "  \"binary\": \"bin\",\n"
                                     "  \"entry\": \"\",\n"
                                     "  \"version\": \"1.0.0\"\n"
                                     "}\n",
                                     ZR_NULL);
}

static void test_project_dependency_parser_handles_manifest_cycles(void) {
    SZrState *state;
    SZrLibrary_Project *project;
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    TZrChar rootPath[ZR_TESTS_PATH_MAX];
    TZrChar aPath[ZR_TESTS_PATH_MAX];
    TZrChar bPath[ZR_TESTS_PATH_MAX];
    TZrChar *lastSeparator;
    static const TZrChar *projectContent =
            "{\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"dependencies\": { \"$a\": \"deps/a/a.zrp\" }\n"
            "}\n";
    static const TZrChar *aContent =
            "{\n"
            "  \"name\": \"a\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"version\": \"1.0.0\",\n"
            "  \"dependencies\": { \"$b\": \"../b/b.zrp\" }\n"
            "}\n";
    static const TZrChar *bContent =
            "{\n"
            "  \"name\": \"b\",\n"
            "  \"source\": \"src\",\n"
            "  \"binary\": \"bin\",\n"
            "  \"entry\": \"main\",\n"
            "  \"version\": \"1.0.0\",\n"
            "  \"dependencies\": { \"$a\": \"../a/a.zrp\" }\n"
            "}\n";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "project_dependency_cycles",
                                                       "root",
                                                       ".zrp",
                                                       projectPath,
                                                       sizeof(projectPath)));
    snprintf(rootPath, sizeof(rootPath), "%s", projectPath);
    lastSeparator = strrchr(rootPath, '/');
    if (lastSeparator == ZR_NULL) {
        lastSeparator = strrchr(rootPath, '\\');
    }
    TEST_ASSERT_NOT_NULL(lastSeparator);
    *lastSeparator = '\0';
    ZrLibrary_File_PathJoin(rootPath, "deps/a/a.zrp", aPath);
    ZrLibrary_File_PathJoin(rootPath, "deps/b/b.zrp", bPath);
    TEST_ASSERT_TRUE(write_text_file(projectPath, projectContent));
    TEST_ASSERT_TRUE(write_text_file(aPath, aContent));
    TEST_ASSERT_TRUE(write_text_file(bPath, bContent));

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, projectContent, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    TEST_ASSERT_EQUAL_UINT32(2u, (TZrUInt32)project->dependencyPackageCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyRefCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyPackages[0].dependencyRefCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)project->dependencyPackages[1].dependencyRefCount);
    assert_import_resolves(project, "main", "&a", "$a@1.0.0/main");
    assert_import_resolves(project, "$a@1.0.0/main", "&b", "$b@1.0.0/main");
    assert_import_resolves(project, "$b@1.0.0/main", "&a", "$a@1.0.0/main");

    destroy_test_project(state, project);
}

/* `.` 与 `..` 整段拼到 source 根后会折叠到根外，模块键、import 和文件定位都必须拒绝；点分名不受影响。 */
static void test_project_import_resolver_rejects_dot_and_parent_segments_in_module_keys(void) {
    SZrState *state = ZR_NULL;
    SZrLibrary_Project *project = create_test_project(&state);
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("foo/../../secret", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("foo/./bar", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("foo/..", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("foo\\..\\bar", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("..", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_NormalizeModuleKey("./foo.zr", resolved, sizeof(resolved)));

    TEST_ASSERT_TRUE(ZrLibrary_Project_NormalizeModuleKey("foo.bar", resolved, sizeof(resolved)));
    TEST_ASSERT_EQUAL_STRING("foo.bar", resolved);
    TEST_ASSERT_TRUE(ZrLibrary_Project_NormalizeModuleKey("foo/.hidden/bar..baz.zr", resolved, sizeof(resolved)));
    TEST_ASSERT_EQUAL_STRING("foo/.hidden/bar..baz", resolved);

    assert_import_rejected(project, "feature/app/main", "foo/../../secret");
    assert_import_rejected(project, "feature/app/main", "foo/./bar");
    assert_import_rejected(project, "feature/app/main", "foo\\..\\..\\secret");
    TEST_ASSERT_FALSE(ZrLibrary_Project_ResolveSourcePath(project, "foo/../../secret", resolved, sizeof(resolved)));
    TEST_ASSERT_FALSE(ZrLibrary_Project_ResolveBinaryPath(project, "foo/../../secret", resolved, sizeof(resolved)));

    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(project,
                                                              ZR_NULL,
                                                              "feature/../secret",
                                                              resolved,
                                                              sizeof(resolved),
                                                              error,
                                                              sizeof(error)));
    TEST_ASSERT_NOT_EQUAL('\0', error[0]);

    destroy_test_project(state, project);
}

/* 无项目时源文件名只是磁盘路径写法，`./mod.zr` 这类脚本目标折叠后仍能得到不含点段的键。 */
static void test_project_import_resolver_folds_path_segments_for_projectless_source_names(void) {
    static const TZrChar *const sourceNames[] = {"./mod.zr", ".\\mod.zr", "sub/../mod.zr", "../work/mod.zr",
                                                 "../../work/./mod.zr"};
    static const TZrChar *const expectedKeys[] = {"mod", "mod", "mod", "work/mod", "work/mod"};
    TZrChar resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_MAX_PATH_LENGTH];

    for (TZrSize index = 0; index < sizeof(sourceNames) / sizeof(sourceNames[0]); index++) {
        memset(resolved, 0, sizeof(resolved));
        memset(error, 0, sizeof(error));
        TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Project_DeriveCurrentModuleKey(ZR_NULL,
                                                                         sourceNames[index],
                                                                         ZR_NULL,
                                                                         resolved,
                                                                         sizeof(resolved),
                                                                         error,
                                                                         sizeof(error)),
                                 sourceNames[index]);
        TEST_ASSERT_EQUAL_STRING(expectedKeys[index], resolved);
    }

    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(ZR_NULL,
                                                              "sub/..",
                                                              ZR_NULL,
                                                              resolved,
                                                              sizeof(resolved),
                                                              error,
                                                              sizeof(error)));
    TEST_ASSERT_NOT_EQUAL('\0', error[0]);

    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Project_DeriveCurrentModuleKey(ZR_NULL,
                                                              "./zr/system/custom.zr",
                                                              ZR_NULL,
                                                              resolved,
                                                              sizeof(resolved),
                                                              error,
                                                              sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "reserved official module root"));
}

/* BUG: 顶层 CMake 只创建此可执行目标而未 add_test，普通 CTest 不运行这些断言。 */
int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_project_import_resolver_accepts_relative_and_alias_specifiers);
    RUN_TEST(test_project_import_resolver_rejects_invalid_relative_and_alias_forms);
    RUN_TEST(test_project_import_resolver_derives_current_module_key_from_source_root_and_detects_mismatch);
    RUN_TEST(test_project_import_resolver_rejects_reserved_official_source_modules);
    RUN_TEST(test_project_import_resolver_resolves_dependency_imports_and_scopes);
    RUN_TEST(test_project_import_resolver_normalizes_assembly_references);
    RUN_TEST(test_project_manifest_parses_assembly_output_and_resources);
    RUN_TEST(test_project_references_accept_zrm_assembly_container);
    RUN_TEST(test_project_dependency_manifest_validation_rejects_invalid_declarations);
    RUN_TEST(test_project_dependency_parser_handles_manifest_cycles);
    RUN_TEST(test_project_import_resolver_rejects_dot_and_parent_segments_in_module_keys);
    RUN_TEST(test_project_import_resolver_folds_path_segments_for_projectless_source_names);

    return UNITY_END();
}
