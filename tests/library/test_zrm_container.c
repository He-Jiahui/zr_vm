#include "unity.h"

#include "harness/path_support.h"
#include "zr_vm_core/artifact_schema.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/zrm_hotpatch.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}

void tearDown(void) {}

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

/* BUG: ReadEntry 返回 miniz 按 byteCount 精确分配的字节，未保证 NUL 终止；
 * 下方 strstr 在片段缺失时可读过缓冲区边界。应以 byteCount 做有界搜索。 */
static TZrBool read_entry_text_contains(const SZrLibrary_ZrmArchive *archive,
                                        const TZrChar *entryName,
                                        const TZrChar *fragment) {
    TZrByte *bytes = ZR_NULL;
    TZrSize byteCount = 0;
    TZrBool result;
    TZrChar error[256];

    memset(error, 0, sizeof(error));
    if (!ZrLibrary_Zrm_ReadEntry(archive, entryName, &bytes, &byteCount, error, sizeof(error))) {
        return ZR_FALSE;
    }

    result = byteCount >= strlen(fragment) &&
             strstr((const TZrChar *)bytes, fragment) != ZR_NULL;
    ZrLibrary_Zrm_FreeBytes(bytes);
    return result;
}

/* 产物载荷不应包含当前进程的函数地址；按字节模式审计序列化结果。 */
static TZrBool contains_bytes(const TZrByte *bytes,
                              TZrSize length,
                              const void *value,
                              TZrSize size) {
    TZrSize offset;
    if (bytes == ZR_NULL || value == ZR_NULL || size == 0u || size > length) {
        return ZR_FALSE;
    }
    for (offset = 0u; offset + size <= length; ++offset) {
        if (memcmp(bytes + offset, value, size) == 0) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool write_text_file(const TZrChar *path, const TZrChar *text) {
    return write_bytes_file(path, (const TZrByte *)text, text != ZR_NULL ? strlen(text) : 0U);
}

/* 绕过项目写入器构造恶意清单，以单独检验读取器的拒绝边界。 */
static TZrBool write_zip_with_entries(const TZrChar *path,
                                      const TZrChar *firstName,
                                      const TZrChar *firstText,
                                      const TZrChar *secondName,
                                      const TZrChar *secondText) {
    mz_zip_archive zip;
    TZrBool success = ZR_FALSE;

    if (path == ZR_NULL || firstName == ZR_NULL || firstText == ZR_NULL ||
        !ZrTests_Path_EnsureParentDirectory(path)) {
        return ZR_FALSE;
    }

    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_file(&zip, path, 0)) {
        return ZR_FALSE;
    }

    if (!mz_zip_writer_add_mem(&zip, firstName, firstText, strlen(firstText), MZ_NO_COMPRESSION)) {
        mz_zip_writer_end(&zip);
        return ZR_FALSE;
    }
    if (secondName != ZR_NULL && secondText != ZR_NULL &&
        !mz_zip_writer_add_mem(&zip, secondName, secondText, strlen(secondText), MZ_NO_COMPRESSION)) {
        mz_zip_writer_end(&zip);
        return ZR_FALSE;
    }

    success = mz_zip_writer_finalize_archive(&zip) ? ZR_TRUE : ZR_FALSE;
    mz_zip_writer_end(&zip);
    return success;
}

static TZrBool write_empty_zip_without_manifest(const TZrChar *path) {
    return write_zip_with_entries(path, "payload.txt", "payload", ZR_NULL, ZR_NULL);
}

static TZrBool write_zip_with_manifest_and_entry(const TZrChar *path,
                                                 const TZrChar *manifestText,
                                                 const TZrChar *entryName,
                                                 const TZrChar *entryText) {
    return write_zip_with_entries(path, ZR_LIBRARY_ZRM_MANIFEST_ENTRY, manifestText, entryName, entryText);
}

/* pack/open/read 全链路验证清单身份、模块原样存储与资源压缩。 */
static void test_zrm_pack_writes_manifest_modules_and_deflated_resources(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar resourcePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule modules[1];
    SZrLibrary_ZrmPackResource resources[1];
    SZrLibrary_ZrmPackRequest request;
    SZrLibrary_ZrmArchive archive;
    const SZrLibrary_ZrmEntryInfo *moduleEntry;
    const SZrLibrary_ZrmEntryInfo *resourceEntry;
    TZrByte *moduleBytes = ZR_NULL;
    TZrByte *resourceBytes = ZR_NULL;
    TZrSize moduleByteCount = 0;
    TZrSize resourceByteCount = 0;
    static const TZrByte fakeModule[] = "single-zro-module-bytes";
    static const TZrByte resourceText[] = "hello from compressed zrm resource\n";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "math", ".zrm", archivePath, sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "ops_sum", ".zro", modulePath, sizeof(modulePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "default_config", ".txt", resourcePath, sizeof(resourcePath)));
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, fakeModule, sizeof(fakeModule) - 1u));
    TEST_ASSERT_TRUE(write_bytes_file(resourcePath, resourceText, sizeof(resourceText) - 1u));

    memset(error, 0, sizeof(error));
    memset(&assembly, 0, sizeof(assembly));
    assembly.name = "zr.math";
    assembly.version = "2.1.0";
    assembly.kind = "library";
    assembly.entryModule = "ops/sum";
    assembly.providerPhase = ZR_LIBRARY_PROVIDER_PHASE_TEST;
    assembly.publicContractHash = "sha256-zr-math-test";

    memset(modules, 0, sizeof(modules));
    modules[0].moduleKey = "ops/sum";
    modules[0].sourcePath = modulePath;
    modules[0].hash = "module-hash";

    memset(resources, 0, sizeof(resources));
    resources[0].logicalName = "config/default.txt";
    resources[0].sourcePath = resourcePath;
    resources[0].compress = ZR_TRUE;
    resources[0].hash = "resource-hash";

    memset(&request, 0, sizeof(request));
    request.outputPath = archivePath;
    request.assembly = assembly;
    request.modules = modules;
    request.moduleCount = 1;
    request.resources = resources;
    request.resourceCount = 1;

    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)), error);

    memset(&archive, 0, sizeof(archive));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)), error);
    TEST_ASSERT_EQUAL_STRING("zr.math", archive.assemblyName);
    TEST_ASSERT_EQUAL_STRING("2.1.0", archive.assemblyVersion);
    TEST_ASSERT_EQUAL_STRING("ops/sum", archive.entryModule);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_TEST, archive.providerPhase);
    TEST_ASSERT_EQUAL_STRING("sha256-zr-math-test", archive.publicContractHash);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)archive.moduleCount);
    TEST_ASSERT_EQUAL_UINT32(1u, (TZrUInt32)archive.resourceCount);
    TEST_ASSERT_EQUAL_UINT32(
            0u, (TZrUInt32)archive.compileToolExecutableCount);

    moduleEntry = ZrLibrary_Zrm_FindModule(&archive, "ops/sum");
    resourceEntry = ZrLibrary_Zrm_FindResource(&archive, "config/default.txt");
    TEST_ASSERT_NOT_NULL(moduleEntry);
    TEST_ASSERT_NOT_NULL(resourceEntry);
    TEST_ASSERT_EQUAL_STRING("modules/ops/sum.zro", moduleEntry->entryName);
    TEST_ASSERT_EQUAL_STRING("resources/config/default.txt", resourceEntry->entryName);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_ZRM_COMPRESSION_STORE, moduleEntry->compression);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_ZRM_COMPRESSION_DEFLATE, resourceEntry->compression);

    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_ReadEntry(&archive,
                                                     moduleEntry->entryName,
                                                     &moduleBytes,
                                                     &moduleByteCount,
                                                     error,
                                                     sizeof(error)), error);
    TEST_ASSERT_EQUAL_UINT32(sizeof(fakeModule) - 1u, (TZrUInt32)moduleByteCount);
    TEST_ASSERT_EQUAL_MEMORY(fakeModule, moduleBytes, sizeof(fakeModule) - 1u);
    ZrLibrary_Zrm_FreeBytes(moduleBytes);

    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_ReadEntry(&archive,
                                                     resourceEntry->entryName,
                                                     &resourceBytes,
                                                     &resourceByteCount,
                                                     error,
                                                     sizeof(error)), error);
    TEST_ASSERT_EQUAL_UINT32(sizeof(resourceText) - 1u, (TZrUInt32)resourceByteCount);
    TEST_ASSERT_EQUAL_MEMORY(resourceText, resourceBytes, sizeof(resourceText) - 1u);
    ZrLibrary_Zrm_FreeBytes(resourceBytes);

    TEST_ASSERT_TRUE(read_entry_text_contains(&archive, ZR_LIBRARY_ZRM_MANIFEST_ENTRY, "\"format\":\"zr.zrm/v1\""));
    TEST_ASSERT_TRUE(read_entry_text_contains(&archive, ZR_LIBRARY_ZRM_MANIFEST_ENTRY, "\"assembly\""));
    TEST_ASSERT_TRUE(read_entry_text_contains(&archive, ZR_LIBRARY_ZRM_MANIFEST_ENTRY, "\"resources\""));

    ZrLibrary_Zrm_Close(&archive);
}

/* 跨 ZIP 往返只保留稳定绑定契约，不将当前进程 VM 函数指针封入模块字节。 */
static void test_zrm_roundtrip_preserves_pointer_free_call_binding_payload(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule module;
    SZrLibrary_ZrmPackRequest request;
    SZrLibrary_ZrmArchive archive;
    const SZrLibrary_ZrmEntryInfo *moduleEntry;
    SZrArtifactCallBindingRow row;
    SZrArtifactCallBindingRow decoded;
    SZrArtifactSectionView section;
    SZrArtifactDiagnostic diagnostic;
    SZrCallBinding runtimeBinding;
    TZrByte moduleBytes[ZR_ARTIFACT_CALL_BINDING_ROW_ENCODED_SIZE];
    TZrByte *roundtripBytes = ZR_NULL;
    TZrSize roundtripLength = 0u;
    SZrFunction *addressSentinel = (SZrFunction *)(uintptr_t)0x123456789abcdef0ULL;

    memset(&row, 0, sizeof(row));
    row.schemaVersion = ZR_CALL_BINDING_SCHEMA_VERSION;
    row.functionIndex = 1u;
    row.cacheIndex = 2u;
    row.instructionIndex = 3u;
    row.contract.bindingKind = ZR_CALL_BINDING_DIRECT;
    row.contract.targetMetadataToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_MEMBER_DEF, 7u);
    row.contract.signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE, 9u);
    row.contract.signatureHash = 0x1020304050607080ULL;
    row.contract.moduleSignatureHash = 0x9080706050403020ULL;
    row.contract.dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
    row.location.kind = ZR_CALL_BINDING_RELOCATION_CONSTANT;
    row.location.targetIndex = 4u;
    TEST_ASSERT_EQUAL_INT(ZR_ARTIFACT_STATUS_OK,
            ZrCore_Artifact_WriteCallBindingRow(&row,
                                                moduleBytes,
                                                sizeof(moduleBytes),
                                                &diagnostic));
    memset(&runtimeBinding, 0, sizeof(runtimeBinding));
    runtimeBinding.target.targetKind = ZR_CALL_BINDING_TARGET_VM;
    runtimeBinding.target.vm.function = addressSentinel;
    TEST_ASSERT_EQUAL_PTR(addressSentinel, runtimeBinding.target.vm.function);
    TEST_ASSERT_FALSE(contains_bytes(moduleBytes,
                                     sizeof(moduleBytes),
                                     &runtimeBinding.target.vm.function,
                                     sizeof(runtimeBinding.target.vm.function)));

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container",
                                                       "call_binding", ".zrm",
                                                       archivePath, sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container",
                                                       "call_binding", ".zro",
                                                       modulePath, sizeof(modulePath)));
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, moduleBytes, sizeof(moduleBytes)));

    memset(&assembly, 0, sizeof(assembly));
    assembly.name = "zr.call-binding";
    assembly.version = "1.0.0";
    assembly.kind = "library";
    assembly.entryModule = "main";
    assembly.providerPhase = ZR_LIBRARY_PROVIDER_PHASE_RUNTIME;
    assembly.publicContractHash = "call-binding-contract";
    memset(&module, 0, sizeof(module));
    module.moduleKey = "main";
    module.sourcePath = modulePath;
    module.hash = "call-binding-module";
    memset(&request, 0, sizeof(request));
    request.outputPath = archivePath;
    request.assembly = assembly;
    request.modules = &module;
    request.moduleCount = 1u;
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)), error);

    memset(&archive, 0, sizeof(archive));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)), error);
    moduleEntry = ZrLibrary_Zrm_FindModule(&archive, "main");
    TEST_ASSERT_NOT_NULL(moduleEntry);
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_ReadEntry(&archive,
                                                     moduleEntry->entryName,
                                                     &roundtripBytes,
                                                     &roundtripLength,
                                                     error,
                                                     sizeof(error)), error);
    TEST_ASSERT_EQUAL_UINT32(sizeof(moduleBytes), (TZrUInt32)roundtripLength);
    TEST_ASSERT_EQUAL_MEMORY(moduleBytes, roundtripBytes, sizeof(moduleBytes));

    memset(&section, 0, sizeof(section));
    section.kind = ZR_ARTIFACT_SECTION_CALL_BINDING_TABLE;
    section.elementSize = ZR_ARTIFACT_CALL_BINDING_ROW_ENCODED_SIZE;
    section.elementCount = 1u;
    section.byteLength = sizeof(moduleBytes);
    section.data = roundtripBytes;
    TEST_ASSERT_EQUAL_INT(ZR_ARTIFACT_STATUS_OK,
            ZrCore_Artifact_ReadCallBindingRow(&section, 0u, &decoded, &diagnostic));
    TEST_ASSERT_EQUAL_MEMORY(&row, &decoded, sizeof(row));

    ZrLibrary_Zrm_FreeBytes(roundtripBytes);
    ZrLibrary_Zrm_Close(&archive);
    remove(archivePath);
    remove(modulePath);
}

/* compile-tool provider 必须有带版本的可执行 section，runtime provider 则不得伪装。 */
static void test_zrm_compile_tool_uses_versioned_executable_section(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmPackModule module;
    SZrLibrary_ZrmPackRequest request;
    SZrLibrary_ZrmArchive archive;
    const SZrLibrary_ZrmEntryInfo *executable;
    TZrByte *sourceBytes = ZR_NULL;
    TZrSize sourceByteCount = 0U;
    static const TZrByte source[] =
            "pub comptime fn generatedName(): string { return \"generated\"; }\n";
    static const TZrByte compiledModule[] = "compiled-zro-v1";
    static const TZrChar missingSectionManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"derive\",\"version\":\"1.0.0\","
            "\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"compile-tool\","
            "\"providerPhase\":\"compileTool\",\"publicContractHash\":\"contract\"},"
            "\"entry\":\"main\","
            "\"modules\":[{\"name\":\"main\",\"entry\":\"modules/main.zro\","
            "\"hash\":\"source-hash\",\"size\":0,\"crc32\":0,\"compression\":\"store\"}],"
            "\"resources\":[]"
            "}";
    static const TZrChar forbiddenSectionManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"runtime\",\"version\":\"1.0.0\","
            "\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\","
            "\"providerPhase\":\"runtime\",\"publicContractHash\":\"contract\"},"
            "\"entry\":\"main\",\"modules\":[],\"resources\":[],"
            "\"compileToolExecutable\":{"
            "\"schema\":\"zr.compile-tool-executable/v1\","
            "\"format\":\"zr.source/utf8-v1\",\"modules\":[]}}";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "library",
            "zrm_container",
            "compile_tool",
            ".zrm",
            archivePath,
            sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "library",
            "zrm_container",
            "compile_tool",
            ".zro",
            modulePath,
            sizeof(modulePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "library",
            "zrm_container",
            "compile_tool",
            ".zrs",
            sourcePath,
            sizeof(sourcePath)));
    TEST_ASSERT_TRUE(write_bytes_file(
            modulePath, compiledModule, sizeof(compiledModule) - 1U));
    TEST_ASSERT_TRUE(write_bytes_file(
            sourcePath, source, sizeof(source) - 1U));

    memset(&module, 0, sizeof(module));
    module.moduleKey = "main";
    module.sourcePath = modulePath;
    module.hash = "module-hash";
    module.compileToolExecutableSourcePath = sourcePath;
    module.compileToolExecutableHash = "source-hash";
    memset(&request, 0, sizeof(request));
    request.outputPath = archivePath;
    request.assembly.name = "derive";
    request.assembly.version = "1.0.0";
    request.assembly.kind = "compile-tool";
    request.assembly.entryModule = "main";
    request.assembly.providerPhase =
            ZR_LIBRARY_PROVIDER_PHASE_COMPILE_TOOL;
    request.assembly.publicContractHash = "contract";
    request.modules = &module;
    request.moduleCount = 1U;

    memset(error, 0, sizeof(error));
    module.compileToolExecutableSourcePath = ZR_NULL;
    TEST_ASSERT_FALSE(
            ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "compile-tool executable"));
    module.compileToolExecutableSourcePath = sourcePath;
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)),
            error);
    memset(&archive, 0, sizeof(archive));
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)),
            error);
    TEST_ASSERT_EQUAL_UINT32(
            1U, (TZrUInt32)archive.compileToolExecutableCount);
    executable = ZrLibrary_Zrm_FindCompileToolExecutable(&archive, "main");
    TEST_ASSERT_NOT_NULL(executable);
    TEST_ASSERT_EQUAL_STRING(
            "compile-tools/main.zrs", executable->entryName);
    TEST_ASSERT_EQUAL_STRING("source-hash", executable->hash);
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_ReadEntry(
                    &archive,
                    executable->entryName,
                    &sourceBytes,
                    &sourceByteCount,
                    error,
                    sizeof(error)),
            error);
    TEST_ASSERT_EQUAL_UINT32(
            sizeof(source) - 1U, (TZrUInt32)sourceByteCount);
    TEST_ASSERT_EQUAL_MEMORY(source, sourceBytes, sizeof(source) - 1U);
    ZrLibrary_Zrm_FreeBytes(sourceBytes);
    ZrLibrary_Zrm_Close(&archive);

    TEST_ASSERT_TRUE(write_zip_with_manifest_and_entry(
            archivePath,
            missingSectionManifest,
            "modules/main.zro",
            (const TZrChar *)source));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(
            ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "compile-tool executable section"));

    TEST_ASSERT_TRUE(write_zip_with_entries(
            archivePath,
            ZR_LIBRARY_ZRM_MANIFEST_ENTRY,
            forbiddenSectionManifest,
            ZR_NULL,
            ZR_NULL));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(
            ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "forbidden for this provider phase"));
}

/* TODO: 当前只测写入器拒绝重复资源名；读取器对手工清单重复 logicalName
 * 仍可能接受，需用 write_zip_with_entries 构造重复条目覆盖 Open。 */
static void test_zrm_rejects_unsafe_and_duplicate_logical_names(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar resourcePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule modules[1];
    SZrLibrary_ZrmPackResource resources[2];
    SZrLibrary_ZrmPackRequest request;
    static const TZrByte moduleText[] = "main module\n";
    static const TZrByte resourceText[] = "resource\n";

    TEST_ASSERT_TRUE(ZrLibrary_Zrm_ValidateLogicalName("assets/config.json"));
    TEST_ASSERT_TRUE(ZrLibrary_Zrm_ValidateLogicalName("assets/icons/logo.bin"));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_ValidateLogicalName("../secret.txt"));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_ValidateLogicalName("/absolute.txt"));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_ValidateLogicalName("assets\\bad.txt"));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_ValidateLogicalName("assets/../bad.txt"));

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "duplicate", ".zrm", archivePath, sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "duplicate_main", ".zro", modulePath, sizeof(modulePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "resource", ".txt", resourcePath, sizeof(resourcePath)));
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, moduleText, sizeof(moduleText) - 1u));
    TEST_ASSERT_TRUE(write_bytes_file(resourcePath, resourceText, sizeof(resourceText) - 1u));

    memset(&assembly, 0, sizeof(assembly));
    assembly.name = "zr.assets";
    assembly.version = "1.0.0";
    assembly.kind = "library";
    assembly.entryModule = "main";

    memset(modules, 0, sizeof(modules));
    modules[0].moduleKey = "main";
    modules[0].sourcePath = modulePath;
    memset(resources, 0, sizeof(resources));
    resources[0].logicalName = "config/default.txt";
    resources[0].sourcePath = resourcePath;
    resources[0].compress = ZR_TRUE;
    resources[1].logicalName = "config/default.txt";
    resources[1].sourcePath = resourcePath;
    resources[1].compress = ZR_TRUE;

    memset(&request, 0, sizeof(request));
    request.outputPath = archivePath;
    request.assembly = assembly;
    request.modules = modules;
    request.moduleCount = 1;
    request.resources = resources;
    request.resourceCount = 2;

    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "duplicate resource"));
}

/* TODO: 此处只损坏 ZIP 头或缺清单，未测单个条目提取失败时 ReadEntry
 * 将 NULL bytes/零长度误报为成功的路径。 */
static void test_zrm_open_rejects_missing_manifest_and_corrupt_zip(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmArchive archive;
    static const TZrChar corruptText[] = "this is not a zip archive";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "corrupt",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_text_file(archivePath, corruptText));

    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "failed to open"));

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "missing_manifest",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_empty_zip_without_manifest(archivePath));

    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "manifest is missing"));
}

/* OpenBytes 拥有 ZIP reader，但借用传入字节；Close 前 source 缓冲必须稳定。 */
static void test_zrm_open_bytes_owns_reader_but_borrows_stable_source_bytes(void) {
    static const TZrByte moduleText[] = "memory-backed-zrm";
    static const TZrByte corruptBytes[] = "not-a-zip";
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmPackModule module = {0};
    SZrLibrary_ZrmPackRequest request = {0};
    SZrLibrary_ZrmArchive archive;
    const SZrLibrary_ZrmEntryInfo *entry;
    TZrByte *archiveBytes = ZR_NULL;
    TZrByte *readBytes = ZR_NULL;
    TZrSize archiveByteCount = 0U;
    TZrSize readByteCount = 0U;

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "library", "zrm_open_bytes", "provider", ".zrm",
            archivePath, sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "library", "zrm_open_bytes", "main", ".zro",
            modulePath, sizeof(modulePath)));
    TEST_ASSERT_TRUE(write_bytes_file(
            modulePath, moduleText, sizeof(moduleText) - 1U));

    module.moduleKey = "main";
    module.sourcePath = modulePath;
    request.outputPath = archivePath;
    request.assembly.name = "memory-provider";
    request.assembly.version = "1.0.0";
    request.assembly.kind = "library";
    request.assembly.entryModule = "main";
    request.modules = &module;
    request.moduleCount = 1U;
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)),
            error);
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(
            archivePath, &archiveBytes, &archiveByteCount));

    memset(&archive, 0xA5, sizeof(archive));
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_OpenBytes(
                    archiveBytes,
                    archiveByteCount,
                    "memory-provider.zrm",
                    &archive,
                    error,
                    sizeof(error)),
            error);
    TEST_ASSERT_EQUAL_INT(0, remove(archivePath));
    entry = ZrLibrary_Zrm_FindModule(&archive, "main");
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_TRUE_MESSAGE(
            ZrLibrary_Zrm_ReadEntry(
                    &archive,
                    entry->entryName,
                    &readBytes,
                    &readByteCount,
                    error,
                    sizeof(error)),
            error);
    TEST_ASSERT_EQUAL_UINT32(
            (TZrUInt32)(sizeof(moduleText) - 1U),
            (TZrUInt32)readByteCount);
    TEST_ASSERT_EQUAL_MEMORY(moduleText, readBytes, readByteCount);
    ZrLibrary_Zrm_FreeBytes(readBytes);
    ZrLibrary_Zrm_Close(&archive);
    TEST_ASSERT_NULL(archive.zipHandle);
    TEST_ASSERT_NULL(archive.modules);
    free(archiveBytes);

    memset(&archive, 0xA5, sizeof(archive));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_OpenBytes(
            corruptBytes,
            sizeof(corruptBytes) - 1U,
            "corrupt-memory.zrm",
            &archive,
            error,
            sizeof(error)));
    TEST_ASSERT_NULL(archive.zipHandle);
    TEST_ASSERT_NULL(archive.modules);
    ZrLibrary_Zrm_Close(&archive);
}

static void test_zrm_open_rejects_manifest_path_traversal_entries(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmArchive archive;
    static const TZrChar manifestText[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"evil\",\"version\":\"1.0.0\",\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\"},"
            "\"entry\":\"main\","
            "\"modules\":[{\"name\":\"../escape\",\"entry\":\"modules/../escape.zro\",\"hash\":\"\",\"size\":1,\"crc32\":0,\"compression\":\"store\"}],"
            "\"resources\":[]"
            "}";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "traversal_manifest",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_zip_with_manifest_and_entry(archivePath,
                                                       manifestText,
                                                       "modules/../escape.zro",
                                                       "x"));

    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "unsafe"));
}

/* 旧清单缺 phase 时保持 runtime 兼容，显式未知或空 phase 必须拒绝。 */
/* A test verifier, not a production signature scheme. Its call count also
 * distinguishes an assembly refusal from a patch that failed Core checks. */
static TZrBool accept_test_signature(const TZrByte *bytes, TZrUInt32 size, const TZrByte *signature,
                                     TZrUInt32 signatureSize, TZrPtr context) {
    ++*(unsigned *)context;
    return size == 1u && bytes[0] == 7u && signatureSize == 1u && signature[0] == 23u;
}

static void assert_update_admission(const SZrLibrary_ZrmArchive *target, TZrBool allowed) {
    const TZrByte payload = 7u;
    TZrByte signature = 23u;
    SZrArtifactExecIrView artifact = {0};
    SZrHotPatchCapabilityManifest manifest = {0};
    SZrHotPatchValidationInput input = {0};
    SZrValidatedHotPatch validated = {0};
    SZrHotPatchDiagnostic diagnostic;
    unsigned calls = 0;
    artifact.buffer = &payload;
    artifact.bufferLength = 1u;
    manifest.baseModuleHash = input.loadedBaseModuleHash = artifact.moduleHash = 99u;
    manifest.targetAbiVersion = input.hostAbiVersion = artifact.abiVersion = 16u;
    manifest.targetProfile = input.hostProfile = 2u;
    manifest.publicContractHash = input.loadedPublicContractHash = 123u;
    manifest.contentHash = ZrCore_ArtifactExecIr_HashBytes(&payload, 1u);
    manifest.schemaVersion = ZR_HOT_PATCH_CAPABILITY_SCHEMA_VERSION;
    manifest.patchId = 1u;
    input.artifact = &artifact;
    input.manifest = &manifest;
    input.signature = &signature;
    input.signatureLength = 1u;
    validated.signatureVerified = ZR_TRUE; /* A refusal must invalidate stale output. */
    EZrHotPatchCapabilityStatus status = ZrLibrary_Zrm_ValidateHotPatch(
            target, &input, accept_test_signature, &calls, &validated, &diagnostic);
    TEST_ASSERT_EQUAL_INT(allowed ? ZR_HOT_PATCH_OK : ZR_HOT_PATCH_ASSEMBLY_UPDATE_DISABLED, status);
    TEST_ASSERT_EQUAL_INT(status, diagnostic.status);
    TEST_ASSERT_EQUAL_INT(allowed, validated.signatureVerified);
    TEST_ASSERT_EQUAL_UINT(allowed ? 1u : 0u, calls);
    if (!allowed) {
        TEST_ASSERT_EQUAL_STRING("assembly-hot-update-disabled", ZrCore_HotPatch_StatusName(status));
        TEST_ASSERT_NULL(validated.manifest);
    } else {
        signature = 0u;
        TEST_ASSERT_EQUAL_INT(ZR_HOT_PATCH_SIGNATURE_REJECTED, ZrLibrary_Zrm_ValidateHotPatch(
                target, &input, accept_test_signature, &calls, &validated, &diagnostic));
        TEST_ASSERT_FALSE(validated.signatureVerified);
    }
}

static void test_zrm_update_policy_roundtrip_and_admission(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX], modulePath[ZR_TESTS_PATH_MAX], error[512];
    const TZrByte moduleByte = 42u;
    SZrLibrary_ZrmPackModule module = {0};
    SZrLibrary_ZrmPackRequest request = {0};
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", "policy_module", ".zro", modulePath, sizeof(modulePath)));
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, &moduleByte, 1u));
    request.assembly.name = "game.scripts";
    request.assembly.version = "1.0.0";
    request.assembly.kind = "library";
    module.moduleKey = request.assembly.entryModule = "main";
    module.sourcePath = modulePath;
    module.hash = "fixture-hash";
    request.modules = &module;
    request.moduleCount = 1u;
    for (int allowed = 0; allowed <= 1; ++allowed) {
        SZrLibrary_ZrmArchive archive = {0};
        TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library", "zrm_container", allowed ? "policy_on" : "policy_off",
                ".zrm", archivePath, sizeof(archivePath)));
        request.outputPath = archivePath;
        request.assembly.allowHotUpdate = (TZrBool)allowed;
        TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)), error);
        TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)), error);
        TEST_ASSERT_EQUAL_INT(allowed, archive.allowHotUpdate);
        assert_update_admission(&archive, (TZrBool)allowed);
        ZrLibrary_Zrm_Close(&archive);
    }
}

static void test_zrm_provider_phase_defaults_and_rejects_unknown_values(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmArchive archive;
    static const TZrChar runtimeManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"legacy\",\"version\":\"1.0.0\",\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\"},"
            "\"entry\":\"main\","
            "\"modules\":[{\"name\":\"main\",\"entry\":\"modules/main.zro\",\"hash\":\"\",\"size\":0,\"crc32\":0,\"compression\":\"store\"}],"
            "\"resources\":[]"
            "}";
    static const TZrChar invalidManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"invalid\",\"version\":\"1.0.0\",\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\",\"providerPhase\":\"unknown\"},"
            "\"entry\":\"main\",\"modules\":[],\"resources\":[]"
            "}";
    static const TZrChar emptyPhaseManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"empty\",\"version\":\"1.0.0\",\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\",\"providerPhase\":\"\"},"
            "\"entry\":\"main\",\"modules\":[],\"resources\":[]"
            "}";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "legacy_phase",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_zip_with_entries(archivePath,
                                            ZR_LIBRARY_ZRM_MANIFEST_ENTRY,
                                            runtimeManifest,
                                            "modules/main.zro",
                                            "legacy"));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)), error);
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_PROVIDER_PHASE_RUNTIME, archive.providerPhase);
    TEST_ASSERT_EQUAL_STRING("", archive.publicContractHash);
    TEST_ASSERT_FALSE(archive.allowHotUpdate);
    assert_update_admission(&archive, ZR_FALSE);
    ZrLibrary_Zrm_Close(&archive);

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "invalid_phase",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_zip_with_entries(archivePath,
                                            ZR_LIBRARY_ZRM_MANIFEST_ENTRY,
                                            invalidManifest,
                                            ZR_NULL,
                                            ZR_NULL));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "invalid assembly identity"));

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "empty_phase",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(write_zip_with_entries(archivePath,
                                            ZR_LIBRARY_ZRM_MANIFEST_ENTRY,
                                            emptyPhaseManifest,
                                            ZR_NULL,
                                            ZR_NULL));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "invalid assembly identity"));
}

static void test_zrm_rejects_default_entry_without_a_module(void) {
    TZrChar archivePath[ZR_TESTS_PATH_MAX];
    TZrChar modulePath[ZR_TESTS_PATH_MAX];
    TZrChar error[512];
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule module;
    SZrLibrary_ZrmPackRequest request;
    SZrLibrary_ZrmArchive archive;
    static const TZrByte moduleBytes[] = "module-bytes";
    static const TZrChar missingEntryManifest[] =
            "{"
            "\"format\":\"zr.zrm/v1\","
            "\"assembly\":{\"name\":\"broken\",\"version\":\"1.0.0\",\"culture\":\"\",\"publicKeyToken\":\"\",\"kind\":\"library\"},"
            "\"entry\":\"missing\","
            "\"modules\":[{\"name\":\"real\",\"entry\":\"modules/real.zro\",\"hash\":\"\",\"size\":0,\"crc32\":0,\"compression\":\"store\"}],"
            "\"resources\":[]"
            "}";

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "missing_default_entry",
                                                       ".zrm",
                                                       archivePath,
                                                       sizeof(archivePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("library",
                                                       "zrm_container",
                                                       "missing_default_entry",
                                                       ".zro",
                                                       modulePath,
                                                       sizeof(modulePath)));
    TEST_ASSERT_TRUE(write_bytes_file(modulePath, moduleBytes, sizeof(moduleBytes) - 1u));

    memset(&assembly, 0, sizeof(assembly));
    assembly.name = "broken";
    assembly.version = "1.0.0";
    assembly.kind = "library";
    assembly.entryModule = "missing";
    memset(&module, 0, sizeof(module));
    module.moduleKey = "real";
    module.sourcePath = modulePath;
    memset(&request, 0, sizeof(request));
    request.outputPath = archivePath;
    request.assembly = assembly;
    request.modules = &module;
    request.moduleCount = 1;
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "does not name a packed module"));

    TEST_ASSERT_TRUE(write_zip_with_manifest_and_entry(archivePath,
                                                       missingEntryManifest,
                                                       "modules/real.zro",
                                                       (const TZrChar *)moduleBytes));
    memset(&archive, 0, sizeof(archive));
    memset(error, 0, sizeof(error));
    TEST_ASSERT_FALSE(ZrLibrary_Zrm_Open(archivePath, &archive, error, sizeof(error)));
    TEST_ASSERT_NOT_NULL(strstr(error, "does not name a module entry"));
}

/* BUG: 顶层 CMake 只创建 zrm_container 目标，没有 add_test；普通 CTest 不执行此套件。 */
int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_zrm_pack_writes_manifest_modules_and_deflated_resources);
    RUN_TEST(test_zrm_roundtrip_preserves_pointer_free_call_binding_payload);
    RUN_TEST(test_zrm_compile_tool_uses_versioned_executable_section);
    RUN_TEST(test_zrm_rejects_unsafe_and_duplicate_logical_names);
    RUN_TEST(test_zrm_open_rejects_missing_manifest_and_corrupt_zip);
    RUN_TEST(test_zrm_open_bytes_owns_reader_but_borrows_stable_source_bytes);
    RUN_TEST(test_zrm_open_rejects_manifest_path_traversal_entries);
    RUN_TEST(test_zrm_update_policy_roundtrip_and_admission);
    RUN_TEST(test_zrm_provider_phase_defaults_and_rejects_unknown_values);
    RUN_TEST(test_zrm_rejects_default_entry_without_a_module);

    return UNITY_END();
}
