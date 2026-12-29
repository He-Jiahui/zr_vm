#include "zr_vm_parser/diagnostic_render.h"
#include "zr_vm_common/zr_atomic_file.h"
#include "compiler/compiler.h"
#include "compiler/compiler_aot.h"
#include "compiler/strict_scalar.h"
#include "compiler/strict_records.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "zr_vm_cli/conf.h"
#include "project/project.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/log.h"
#include "zr_vm_core/string.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/project.h"
#include "zr_vm_library/zrm.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/comptime_cache.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/strict_no_gc.h"
#include "zr_vm_parser/project_imports.h"
#include "zr_vm_parser/writer.h"

/* 单次依赖图扫描的模块状态：输入哈希用于脏标记，产物路径用于写入及清理。 */
typedef struct SZrCliModuleRecord {
    TZrChar moduleName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar sourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar zroPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar zriPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar aotCPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar sourceHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    TZrChar zroHash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    TZrBool hasSourceInput;
    TZrBool hasBinaryInput;
    SZrCliStringList imports;
    TZrChar *strictSource;
    TZrSize strictSourceLength;
    SZrAstNode *strictAst;
    TZrBool strictScalarCandidate;
    TZrBool aotBytecodeFallback;
    TZrBool dirty;
} SZrCliModuleRecord;

/* 拥有本轮发现的模块及各条目的 imports；仅在编译调用期有效。 */
typedef struct SZrCliModuleCollection {
    SZrCliModuleRecord *records;
    TZrSize count;
    TZrSize capacity;
} SZrCliModuleCollection;

/* 缓存不存在视为空命中；损坏/不可读由编译入口决定降级，不应阻断正常编译。 */
static TZrBool zr_cli_comptime_cache_read(
        const TZrChar *path,
        TZrByte **outBytes,
        TZrSize *outSize) {
    FILE *file;
    long length;
    TZrByte *bytes;

    if (path == ZR_NULL || outBytes == ZR_NULL || outSize == ZR_NULL) {
        return ZR_FALSE;
    }
    *outBytes = ZR_NULL;
    *outSize = 0U;
    if (ZrLibrary_File_Exist((TZrNativeString)path) != ZR_LIBRARY_FILE_IS_FILE) {
        return ZR_TRUE;
    }

    file = fopen(path, "rb");
    if (file == ZR_NULL || fseek(file, 0, SEEK_END) != 0) {
        if (file != ZR_NULL) {
            fclose(file);
        }
        return ZR_FALSE;
    }
    length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ZR_FALSE;
    }

    bytes = (TZrByte *)malloc((size_t)(length > 0 ? length : 1));
    if (bytes == ZR_NULL ||
        (length > 0 && fread(bytes, 1U, (size_t)length, file) != (size_t)length)) {
        free(bytes);
        fclose(file);
        return ZR_FALSE;
    }
    fclose(file);
    *outBytes = bytes;
    *outSize = (TZrSize)length;
    return ZR_TRUE;
}

/* 编译时快照先写临时文件再替换，避免下次读取到半写入的缓存。 */
static TZrBool zr_cli_comptime_cache_write_atomically(
        const TZrChar *path,
        const TZrByte *bytes,
        TZrSize size) {
    ZrAtomicFile output;
    if (path == ZR_NULL || bytes == ZR_NULL || !ZrCli_Project_EnsureParentDirectory(path)) return ZR_FALSE;
    FILE *file = ZrAtomicFile_Open(&output, path);
    if (file == NULL) return ZR_FALSE;
    return ZrAtomicFile_Finish(&output, fwrite(bytes, 1, size, file) == size);
}

static void zr_cli_module_collection_init(SZrCliModuleCollection *collection) {
    if (collection == ZR_NULL) {
        return;
    }

    collection->records = ZR_NULL;
    collection->count = 0;
    collection->capacity = 0;
}

static void zr_cli_module_collection_free(SZrCliModuleCollection *collection) {
    if (collection == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < collection->count; index++) {
        ZrCli_Project_StringList_Free(&collection->records[index].imports);
        free(collection->records[index].strictSource);
    }
    free(collection->records);
    collection->records = ZR_NULL;
    collection->count = 0;
    collection->capacity = 0;
}

static SZrCliModuleRecord *zr_cli_find_module(SZrCliModuleCollection *collection, const TZrChar *moduleName) {
    if (collection == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < collection->count; index++) {
        if (strcmp(collection->records[index].moduleName, moduleName) == 0) {
            return &collection->records[index];
        }
    }

    return ZR_NULL;
}

static const SZrCliModuleRecord *zr_cli_find_module_const(const SZrCliModuleCollection *collection,
                                                          const TZrChar *moduleName) {
    if (collection == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < collection->count; index++) {
        if (strcmp(collection->records[index].moduleName, moduleName) == 0) {
            return &collection->records[index];
        }
    }

    return ZR_NULL;
}

static SZrCliModuleRecord *zr_cli_append_module(SZrCliModuleCollection *collection, const SZrCliModuleRecord *record) {
    SZrCliModuleRecord *newRecords;
    TZrSize newCapacity;

    if (collection == ZR_NULL || record == ZR_NULL) {
        return ZR_NULL;
    }

    if (collection->count == collection->capacity) {
        newCapacity = collection->capacity == 0 ? ZR_CLI_COLLECTION_INITIAL_CAPACITY
                                                : collection->capacity * ZR_CLI_COLLECTION_GROWTH_FACTOR;
        newRecords = (SZrCliModuleRecord *) realloc(collection->records, newCapacity * sizeof(*newRecords));
        if (newRecords == ZR_NULL) {
            return ZR_NULL;
        }
        collection->records = newRecords;
        collection->capacity = newCapacity;
    }

    collection->records[collection->count] = *record;
    collection->count++;
    return &collection->records[collection->count - 1];
}

static TZrBool zr_cli_manifest_append_entry(SZrCliIncrementalManifest *manifest, const SZrCliManifestEntry *entry) {
    SZrCliManifestEntry *newEntries;
    TZrSize newCapacity;

    if (manifest == ZR_NULL || entry == ZR_NULL) {
        return ZR_FALSE;
    }

    if (manifest->count == manifest->capacity) {
        newCapacity = manifest->capacity == 0 ? ZR_CLI_COLLECTION_INITIAL_CAPACITY
                                              : manifest->capacity * ZR_CLI_COLLECTION_GROWTH_FACTOR;
        newEntries = (SZrCliManifestEntry *) realloc(manifest->entries, newCapacity * sizeof(*newEntries));
        if (newEntries == ZR_NULL) {
            return ZR_FALSE;
        }
        manifest->entries = newEntries;
        manifest->capacity = newCapacity;
    }

    manifest->entries[manifest->count] = *entry;
    manifest->count++;
    return ZR_TRUE;
}

static TZrBool zr_cli_hash_file(const TZrChar *path, TZrChar *buffer, TZrSize bufferSize) {
    FILE *file;
    TZrByte chunk[ZR_STABLE_HASH_FILE_CHUNK_BUFFER_LENGTH];
    TZrUInt64 hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;
    TZrSize readSize;

    if (path == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    while ((readSize = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        for (TZrSize index = 0; index < readSize; index++) {
            hash ^= chunk[index];
            hash *= ZR_STABLE_HASH_FNV1A64_PRIME;
        }
    }

    /* BUG: fread 若因 I/O 错误提前返回 0，这里仍将已读前缀当作完整文件
     * 的哈希，可能让增量清单与 .zrm 输入记录错误的内容身份。 */
    fclose(file);
    ZrCli_Project_HashToHex(hash, buffer, bufferSize);
    return ZR_TRUE;
}

static const TZrChar *zr_cli_compiler_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }

    return ZrCore_String_GetNativeString(value);
}

TZrBool ZrCli_Compiler_ApplyProjectAotWriterOptions(const SZrCliProjectContext *project,
                                                    SZrAotWriterOptions *options) {
    if (project == ZR_NULL || project->libraryProject == ZR_NULL || options == ZR_NULL) {
        return ZR_FALSE;
    }

    options->requireFullAot = (TZrBool)(project->libraryProject->aotMode ==
                                        ZR_LIBRARY_PROJECT_AOT_MODE_FULL_AOT);
    options->unsupportedPolicy = project->libraryProject->aotUnsupported;
    options->stripGeneratedSymbols = options->requireFullAot;
    return ZR_TRUE;
}

static TZrBool zr_cli_compiler_resolve_project_resource_path(const SZrCliProjectContext *project,
                                                             const TZrChar *resourcePath,
                                                             TZrChar *buffer,
                                                             TZrSize bufferSize) {
    TZrChar joinedPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (project == ZR_NULL || resourcePath == ZR_NULL || resourcePath[0] == '\0' ||
        buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    if (ZrLibrary_File_IsAbsolutePath((TZrNativeString)resourcePath)) {
        return ZrLibrary_File_NormalizePath((TZrNativeString)resourcePath, buffer, bufferSize);
    }

    ZrLibrary_File_PathJoin(project->projectRoot, resourcePath, joinedPath);
    return joinedPath[0] != '\0' && ZrLibrary_File_NormalizePath(joinedPath, buffer, bufferSize);
}

/* 消费本轮可达模块的 .zro 及项目资源，向打包器传递短期借用的路径与哈希。 */
static TZrBool zr_cli_pack_zrm_assembly(const SZrCliProjectContext *project,
                                        const SZrCliModuleCollection *modules,
                                        SZrCliCompileSummary *summary) {
    const SZrLibrary_Project *libraryProject;
    SZrLibrary_ZrmAssemblyInfo assembly;
    SZrLibrary_ZrmPackModule *packModules = ZR_NULL;
    SZrLibrary_ZrmPackResource *packResources = ZR_NULL;
    TZrChar (*resourcePaths)[ZR_LIBRARY_MAX_PATH_LENGTH] = ZR_NULL;
    TZrChar outputPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_LIBRARY_ZRM_ERROR_BUFFER_LENGTH];
    const TZrChar *assemblyName;
    const TZrChar *assemblyVersion;
    const TZrChar *assemblyCulture;
    const TZrChar *assemblyPublicKeyToken;
    const TZrChar *assemblyKind;
    TZrBool success = ZR_FALSE;

    if (project == ZR_NULL || modules == ZR_NULL || project->libraryProject == ZR_NULL ||
        !ZrLibrary_Project_ResolveAssemblyOutputPath(project->libraryProject, outputPath, sizeof(outputPath))) {
        return ZR_FALSE;
    }

    libraryProject = project->libraryProject;
    assemblyName = zr_cli_compiler_string_text(libraryProject->assemblyName);
    if (assemblyName == ZR_NULL || assemblyName[0] == '\0') {
        assemblyName = zr_cli_compiler_string_text(libraryProject->name);
    }
    assemblyVersion = zr_cli_compiler_string_text(libraryProject->version);
    assemblyCulture = zr_cli_compiler_string_text(libraryProject->assemblyCulture);
    assemblyPublicKeyToken = zr_cli_compiler_string_text(libraryProject->assemblyPublicKeyToken);
    assemblyKind = zr_cli_compiler_string_text(libraryProject->assemblyKind);
    if (assemblyName == ZR_NULL || assemblyName[0] == '\0' ||
        assemblyVersion == ZR_NULL || assemblyVersion[0] == '\0') {
        return ZR_FALSE;
    }

    packModules = modules->count > 0
                ? (SZrLibrary_ZrmPackModule *)calloc(modules->count, sizeof(*packModules))
                : ZR_NULL;
    packResources = libraryProject->resourceCount > 0
                  ? (SZrLibrary_ZrmPackResource *)calloc(libraryProject->resourceCount, sizeof(*packResources))
                  : ZR_NULL;
    resourcePaths = libraryProject->resourceCount > 0
                  ? (TZrChar (*)[ZR_LIBRARY_MAX_PATH_LENGTH])calloc(libraryProject->resourceCount, sizeof(*resourcePaths))
                  : ZR_NULL;
    if ((modules->count > 0 && packModules == ZR_NULL) ||
        (libraryProject->resourceCount > 0 && (packResources == ZR_NULL || resourcePaths == ZR_NULL))) {
        goto cleanup;
    }

    for (TZrSize index = 0; index < modules->count; index++) {
        const SZrCliModuleRecord *record = &modules->records[index];
        if (record->zroPath[0] == '\0' ||
            ZrLibrary_File_Exist((TZrNativeString)record->zroPath) != ZR_LIBRARY_FILE_IS_FILE) {
            goto cleanup;
        }
        packModules[index].moduleKey = record->moduleName;
        packModules[index].sourcePath = record->zroPath;
        packModules[index].hash = record->zroHash[0] != '\0' ? record->zroHash : ZR_NULL;
    }

    for (TZrSize index = 0; index < libraryProject->resourceCount; index++) {
        const SZrLibrary_ProjectResource *resource = &libraryProject->resources[index];
        const TZrChar *logicalName = zr_cli_compiler_string_text(resource->logicalName);
        const TZrChar *sourcePath = zr_cli_compiler_string_text(resource->sourcePath);

        if (logicalName == ZR_NULL ||
            sourcePath == ZR_NULL ||
            !zr_cli_compiler_resolve_project_resource_path(project,
                                                           sourcePath,
                                                           resourcePaths[index],
                                                           ZR_LIBRARY_MAX_PATH_LENGTH) ||
            ZrLibrary_File_Exist((TZrNativeString)resourcePaths[index]) != ZR_LIBRARY_FILE_IS_FILE) {
            goto cleanup;
        }

        packResources[index].logicalName = logicalName;
        packResources[index].sourcePath = resourcePaths[index];
        packResources[index].hash = ZR_NULL;
        packResources[index].compress = resource->compress;
    }

    memset(&assembly, 0, sizeof(assembly));
    assembly.name = assemblyName;
    assembly.version = assemblyVersion;
    assembly.culture = assemblyCulture;
    assembly.publicKeyToken = assemblyPublicKeyToken;
    assembly.kind = assemblyKind;
    assembly.allowHotUpdate = libraryProject->assemblyAllowHotUpdate;
    assembly.entryModule = project->entryModule;
    memset(error, 0, sizeof(error));
    {
        SZrLibrary_ZrmPackRequest request;
        memset(&request, 0, sizeof(request));
        request.outputPath = outputPath;
        request.assembly = assembly;
        request.modules = packModules;
        request.moduleCount = modules->count;
        request.resources = packResources;
        request.resourceCount = libraryProject->resourceCount;
        success = ZrLibrary_Zrm_WriteArchive(&request, error, sizeof(error));
    }

    if (success && summary != ZR_NULL) {
        summary->packedAssembly = ZR_TRUE;
        snprintf(summary->zrmPath, sizeof(summary->zrmPath), "%s", outputPath);
    }

cleanup:
    free(resourcePaths);
    free(packResources);
    free(packModules);
    return success;
}

static TZrBool zr_cli_load_binary_function(SZrState *state, const TZrChar *path, SZrFunction **outFunction) {
    SZrIo io;
    SZrIoSource *ioSource;

    if (outFunction != ZR_NULL) {
        *outFunction = ZR_NULL;
    }
    if (state == ZR_NULL || path == ZR_NULL || outFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_OpenFileIo(state, path, ZR_TRUE, &io)) {
        return ZR_FALSE;
    }

    ioSource = ZrCore_Io_ReadSourceNew(&io);
    if (io.close != ZR_NULL) {
        io.close(state, io.customData);
    }
    if (ioSource == ZR_NULL) {
        return ZR_FALSE;
    }

    *outFunction = ZrCore_Io_LoadEntryFunctionToRuntime(state, ioSource);
    ZrCore_Io_ReadSourceFree(state->global, ioSource);
    return *outFunction != ZR_NULL;
}

/* 字面量 import 收集使用堆上的显式工作栈：左结合的长 ||/&& 链与 else-if 链只增加栈项，
 * 不再按 AST 深度消耗原生栈（原递归每层约 4 KiB，Windows 2 MiB 线程约 500 层即溢出）。
 * 整次遍历共用一个模块名规范化缓冲区；StringList 会复制每个名字，复用缓冲区是安全的。 */
typedef struct SZrCliImportScan {
    SZrAstNode **stack;
    TZrSize count;
    TZrSize capacity;
    SZrCliStringList *imports;
    TZrChar normalizedModule[ZR_LIBRARY_MAX_PATH_LENGTH];
} SZrCliImportScan;

static TZrBool zr_cli_import_scan_push(SZrCliImportScan *scan, SZrAstNode *node) {
    SZrAstNode **newStack;
    TZrSize newCapacity;

    if (node == ZR_NULL) {
        return ZR_TRUE;
    }
    if (scan->count == scan->capacity) {
        if (scan->capacity > ZR_MAX_SIZE / 2 / sizeof(*newStack)) {
            return ZR_FALSE;
        }
        newCapacity = scan->capacity == 0 ? 64 : scan->capacity * 2;
        newStack = (SZrAstNode **) realloc(scan->stack, newCapacity * sizeof(*newStack));
        if (newStack == ZR_NULL) {
            return ZR_FALSE;
        }
        scan->stack = newStack;
        scan->capacity = newCapacity;
    }
    scan->stack[scan->count++] = node;
    return ZR_TRUE;
}

/* 逆序入栈，出栈时仍按源码顺序先序访问，保持 import 列表顺序与原递归实现一致。 */
static TZrBool zr_cli_import_scan_push_array(SZrCliImportScan *scan, SZrAstNodeArray *nodes) {
    if (nodes == ZR_NULL || nodes->nodes == ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrSize index = nodes->count; index > 0; index--) {
        if (!zr_cli_import_scan_push(scan, nodes->nodes[index - 1])) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 每个 case 按源码顺序的逆序压入子节点：先压最后访问的子节点。 */
static TZrBool zr_cli_import_scan_visit(SZrCliImportScan *scan, SZrAstNode *node) {
    switch (node->type) {
        case ZR_AST_SCRIPT:
            return zr_cli_import_scan_push_array(scan, node->data.script.statements);

        case ZR_AST_STRUCT_DECLARATION:
            return zr_cli_import_scan_push_array(scan, node->data.structDeclaration.members);

        case ZR_AST_CLASS_DECLARATION:
            return zr_cli_import_scan_push_array(scan, node->data.classDeclaration.members);

        case ZR_AST_ENUM_DECLARATION:
            return zr_cli_import_scan_push_array(scan, node->data.enumDeclaration.members);

        case ZR_AST_INTERFACE_DECLARATION:
            return zr_cli_import_scan_push_array(scan, node->data.interfaceDeclaration.members);

        case ZR_AST_FUNCTION_DECLARATION:
            return zr_cli_import_scan_push(scan, node->data.functionDeclaration.body);

        case ZR_AST_COMPILE_TIME_DECLARATION:
            return zr_cli_import_scan_push(scan, node->data.compileTimeDeclaration.declaration);

        case ZR_AST_EXTERN_BLOCK:
            return zr_cli_import_scan_push_array(scan, node->data.externBlock.declarations);

        case ZR_AST_STRUCT_FIELD:
            return zr_cli_import_scan_push(scan, node->data.structField.init);

        case ZR_AST_STRUCT_METHOD:
            return zr_cli_import_scan_push(scan, node->data.structMethod.body);

        case ZR_AST_STRUCT_META_FUNCTION:
            return zr_cli_import_scan_push(scan, node->data.structMetaFunction.body);

        case ZR_AST_ENUM_MEMBER:
            return zr_cli_import_scan_push(scan, node->data.enumMember.value);

        case ZR_AST_CLASS_FIELD:
            return zr_cli_import_scan_push(scan, node->data.classField.init);

        case ZR_AST_CLASS_METHOD:
            return zr_cli_import_scan_push(scan, node->data.classMethod.body);

        case ZR_AST_CLASS_PROPERTY:
            return zr_cli_import_scan_push(scan, node->data.classProperty.modifier);

        case ZR_AST_CLASS_META_FUNCTION:
            return zr_cli_import_scan_push(scan, node->data.classMetaFunction.body) &&
                   zr_cli_import_scan_push_array(scan, node->data.classMetaFunction.superArgs);

        case ZR_AST_PROPERTY_GET:
            return zr_cli_import_scan_push(scan, node->data.propertyGet.body);

        case ZR_AST_PROPERTY_SET:
            return zr_cli_import_scan_push(scan, node->data.propertySet.body);

        case ZR_AST_BLOCK:
            return zr_cli_import_scan_push_array(scan, node->data.block.body);

        case ZR_AST_EXPRESSION_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.expressionStatement.expr);

        case ZR_AST_VARIABLE_DECLARATION:
            return zr_cli_import_scan_push(scan, node->data.variableDeclaration.value);

        case ZR_AST_USING_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.usingStatement.body) &&
                   zr_cli_import_scan_push(scan, node->data.usingStatement.resource);

        case ZR_AST_RETURN_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.returnStatement.expr);

        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.breakContinueStatement.expr);

        case ZR_AST_THROW_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.throwStatement.expr);

        case ZR_AST_OUT_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.outStatement.expr);

        case ZR_AST_CATCH_CLAUSE:
            return zr_cli_import_scan_push(scan, node->data.catchClause.block);

        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            return zr_cli_import_scan_push(scan, node->data.tryCatchFinallyStatement.finallyBlock) &&
                   zr_cli_import_scan_push_array(scan, node->data.tryCatchFinallyStatement.catchClauses) &&
                   zr_cli_import_scan_push(scan, node->data.tryCatchFinallyStatement.block);

        case ZR_AST_ASSIGNMENT_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.assignmentExpression.right) &&
                   zr_cli_import_scan_push(scan, node->data.assignmentExpression.left);

        case ZR_AST_BINARY_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.binaryExpression.right) &&
                   zr_cli_import_scan_push(scan, node->data.binaryExpression.left);

        case ZR_AST_LOGICAL_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.logicalExpression.right) &&
                   zr_cli_import_scan_push(scan, node->data.logicalExpression.left);

        case ZR_AST_CONDITIONAL_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.conditionalExpression.alternate) &&
                   zr_cli_import_scan_push(scan, node->data.conditionalExpression.consequent) &&
                   zr_cli_import_scan_push(scan, node->data.conditionalExpression.test);

        case ZR_AST_UNARY_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.unaryExpression.argument);

        case ZR_AST_TYPE_CAST_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.typeCastExpression.expression);

        case ZR_AST_LAMBDA_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.lambdaExpression.block);

        case ZR_AST_IF_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.ifExpression.elseExpr) &&
                   zr_cli_import_scan_push(scan, node->data.ifExpression.thenExpr) &&
                   zr_cli_import_scan_push(scan, node->data.ifExpression.condition);

        case ZR_AST_SWITCH_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.switchExpression.defaultCase) &&
                   zr_cli_import_scan_push_array(scan, node->data.switchExpression.cases) &&
                   zr_cli_import_scan_push(scan, node->data.switchExpression.expr);

        case ZR_AST_SWITCH_CASE:
            return zr_cli_import_scan_push(scan, node->data.switchCase.block) &&
                   zr_cli_import_scan_push(scan, node->data.switchCase.value);

        case ZR_AST_SWITCH_DEFAULT:
            return zr_cli_import_scan_push(scan, node->data.switchDefault.block);

        /* TODO: 这里只下探参数，成员表达式也只下探计算属性。须用嵌套在
         * callee/object 的字面量 import 样例核对是否遗漏增量依赖边。 */
        case ZR_AST_FUNCTION_CALL:
            return zr_cli_import_scan_push_array(scan, node->data.functionCall.args);

        case ZR_AST_MEMBER_EXPRESSION:
            return !node->data.memberExpression.computed ||
                   zr_cli_import_scan_push(scan, node->data.memberExpression.property);

        case ZR_AST_PRIMARY_EXPRESSION:
            return zr_cli_import_scan_push_array(scan, node->data.primaryExpression.members) &&
                   zr_cli_import_scan_push(scan, node->data.primaryExpression.property);

        case ZR_AST_IMPORT_EXPRESSION:
            if (node->data.importExpression.modulePath != ZR_NULL &&
                node->data.importExpression.modulePath->type == ZR_AST_STRING_LITERAL &&
                node->data.importExpression.modulePath->data.stringLiteral.value != ZR_NULL &&
                ZrCli_Project_NormalizeModuleName(
                        ZrCore_String_GetNativeString(node->data.importExpression.modulePath->data.stringLiteral.value),
                        scan->normalizedModule,
                        sizeof(scan->normalizedModule))) {
                return ZrCli_Project_StringList_AppendUnique(scan->imports, scan->normalizedModule);
            }
            return ZR_TRUE;

        case ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.prototypeReferenceExpression.target);

        case ZR_AST_CONSTRUCT_EXPRESSION:
            return zr_cli_import_scan_push_array(scan, node->data.constructExpression.args) &&
                   zr_cli_import_scan_push(scan, node->data.constructExpression.target);

        case ZR_AST_ARRAY_LITERAL:
            return zr_cli_import_scan_push_array(scan, node->data.arrayLiteral.elements);

        case ZR_AST_OBJECT_LITERAL:
            return zr_cli_import_scan_push_array(scan, node->data.objectLiteral.properties);

        case ZR_AST_KEY_VALUE_PAIR:
            return zr_cli_import_scan_push(scan, node->data.keyValuePair.value) &&
                   zr_cli_import_scan_push(scan, node->data.keyValuePair.key);

        case ZR_AST_UNPACK_LITERAL:
            return zr_cli_import_scan_push(scan, node->data.unpackLiteral.element);

        case ZR_AST_GENERATOR_EXPRESSION:
            return zr_cli_import_scan_push(scan, node->data.generatorExpression.block);

        case ZR_AST_WHILE_LOOP:
            return zr_cli_import_scan_push(scan, node->data.whileLoop.block) &&
                   zr_cli_import_scan_push(scan, node->data.whileLoop.cond);

        case ZR_AST_FOR_LOOP:
            return zr_cli_import_scan_push(scan, node->data.forLoop.block) &&
                   zr_cli_import_scan_push(scan, node->data.forLoop.step) &&
                   zr_cli_import_scan_push(scan, node->data.forLoop.cond) &&
                   zr_cli_import_scan_push(scan, node->data.forLoop.init);

        case ZR_AST_FOREACH_LOOP:
            return zr_cli_import_scan_push(scan, node->data.foreachLoop.block) &&
                   zr_cli_import_scan_push(scan, node->data.foreachLoop.expr);

        default:
            return ZR_TRUE;
    }
}

/* 在 canonicalize 之后收集字面量 import，用于计算增量依赖闭包。动态 import
 * 没有静态模块键，不能据此判断其依赖已被扫描。工作栈分配失败时返回 false。 */
TZrBool ZrCli_Compiler_CollectImportsFromAst(SZrAstNode *root, SZrCliStringList *imports) {
    SZrCliImportScan scan;
    TZrBool ok;

    if (root == ZR_NULL || imports == ZR_NULL) {
        return ZR_TRUE;
    }

    scan.stack = ZR_NULL;
    scan.count = 0;
    scan.capacity = 0;
    scan.imports = imports;
    scan.normalizedModule[0] = '\0';

    ok = zr_cli_import_scan_push(&scan, root);
    while (ok && scan.count > 0) {
        ok = zr_cli_import_scan_visit(&scan, scan.stack[--scan.count]);
    }
    free(scan.stack);
    return ok;
}

static void report_strict_source_diagnostic(void *context, const SZrFileRange *location,
                                            const TZrChar *code, const TZrChar *message) {
    ZrParser_Diagnostic_Render(NULL,ZR_LOG_LEVEL_ERROR,(const char*)context,location->start.line,location->start.column,
            code,message,NULL,0,NULL);
}

static TZrBool collect_strict_import(const SZrAstNode *node, void *context) {
    const SZrAstNode *path;
    TZrChar normalized[ZR_LIBRARY_MAX_PATH_LENGTH];
    if (node->type != ZR_AST_IMPORT_EXPRESSION) {
        return ZR_TRUE;
    }
    path = node->data.importExpression.modulePath;
    return path != ZR_NULL && path->type == ZR_AST_STRING_LITERAL &&
           path->data.stringLiteral.value != ZR_NULL &&
           ZrCli_Project_NormalizeModuleName(ZrCore_String_GetNativeString(path->data.stringLiteral.value),
                                             normalized, sizeof(normalized)) &&
           ZrCli_Project_StringList_AppendUnique(context, normalized);
}

/* 从入口建立一次性模块闭包；先登记节点以终止循环导入，再解析静态依赖。 */
static TZrBool zr_cli_collect_module_recursive(const SZrCliProjectContext *project,
                                               SZrState *state,
                                               SZrCliModuleCollection *collection,
                                               const TZrChar *moduleName,
                                               TZrBool includeBinaryModules,
                                               TZrChar *errorBuffer,
                                               TZrSize errorBufferSize) {
    TZrChar normalizedModule[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar importError[ZR_PARSER_ERROR_BUFFER_LENGTH];
    TZrChar *source = ZR_NULL;
    TZrSize sourceLength = 0;
    SZrString *sourceName;
    SZrAstNode *ast;
    SZrCliModuleRecord record;
    TZrUInt64 sourceHash;
    SZrCliModuleRecord *recordSlot;
    TZrSize recordIndex;
    TZrBool sourceExists;
    TZrBool binaryExists;
    TZrBool strict;

    if (project == ZR_NULL || state == ZR_NULL || collection == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_NormalizeModuleName(moduleName, normalizedModule, sizeof(normalizedModule))) {
        snprintf(errorBuffer, errorBufferSize, "invalid module name: %s", moduleName);
        return ZR_FALSE;
    }

    if (zr_cli_find_module(collection, normalizedModule) != ZR_NULL) {
        return ZR_TRUE;
    }
    strict = project->libraryProject != ZR_NULL &&
             project->libraryProject->memoryPolicy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC;

    memset(&record, 0, sizeof(record));
    ZrCli_Project_StringList_Init(&record.imports);
    snprintf(record.moduleName, sizeof(record.moduleName), "%s", normalizedModule);
    if (!ZrCli_Project_ResolveSourcePath(project, record.moduleName, record.sourcePath, sizeof(record.sourcePath))) {
        snprintf(errorBuffer, errorBufferSize, "invalid source path for module: %s", record.moduleName);
        ZrCli_Project_StringList_Free(&record.imports);
        return ZR_FALSE;
    }
    ZrCli_Project_ResolveBinaryPath(project, record.moduleName, record.zroPath, sizeof(record.zroPath));
    ZrCli_Project_ResolveIntermediatePath(project, record.moduleName, record.zriPath, sizeof(record.zriPath));
    ZrCli_Project_ResolveAotCPath(project, record.moduleName, record.aotCPath, sizeof(record.aotCPath));
    sourceExists = ZrLibrary_File_Exist(record.sourcePath) == ZR_LIBRARY_FILE_IS_FILE;
    binaryExists = !strict && ZrLibrary_File_Exist(record.zroPath) == ZR_LIBRARY_FILE_IS_FILE;
    if (!sourceExists && (!includeBinaryModules || !binaryExists)) {
        snprintf(errorBuffer, errorBufferSize, "missing source module: %s", record.moduleName);
        ZrCli_Project_StringList_Free(&record.imports);
        return ZR_FALSE;
    }
    record.hasSourceInput = sourceExists;
    record.hasBinaryInput = binaryExists;

    recordIndex = collection->count;
    recordSlot = zr_cli_append_module(collection, &record);
    if (recordSlot == ZR_NULL) {
        snprintf(errorBuffer, errorBufferSize, "out of memory while collecting modules");
        ZrCli_Project_StringList_Free(&record.imports);
        return ZR_FALSE;
    }

    if (recordSlot->hasSourceInput) {
        if (!ZrCli_Project_ReadTextFile(recordSlot->sourcePath, &source, &sourceLength)) {
            snprintf(errorBuffer, errorBufferSize, "failed to read source: %s", recordSlot->sourcePath);
            return ZR_FALSE;
        }

        sourceHash = ZrCli_Project_StableHashBytes((const TZrByte *) source, sourceLength);
        ZrCli_Project_HashToHex(sourceHash, recordSlot->sourceHash, sizeof(recordSlot->sourceHash));
        if (recordSlot->hasBinaryInput &&
            !zr_cli_hash_file(recordSlot->zroPath, (TZrChar *)recordSlot->zroHash, sizeof(recordSlot->zroHash))) {
            free(source);
            snprintf(errorBuffer, errorBufferSize, "failed to hash binary module: %s", recordSlot->zroPath);
            return ZR_FALSE;
        }

        sourceName = ZrCore_String_CreateFromNative(state, recordSlot->sourcePath);
        if (strict) {
            SZrParserState parser;
            ZrParser_State_Init(&parser, state, source, sourceLength, sourceName);
            ast = ZrParser_ParseWithState(&parser);
            if (parser.hasError) {
                ZrParser_Ast_Free(state, ast);
                ast = ZR_NULL;
            }
            ZrParser_State_Free(&parser);
        } else {
            ast = ZrParser_Parse(state, source, sourceLength, sourceName);
        }
        if (strict && ast != ZR_NULL) {
            recordSlot->strictSource = source;
            recordSlot->strictSourceLength = sourceLength;
            recordSlot->strictScalarCandidate = ZrCli_StrictScalar_SupportsSource(ast);
        } else {
            free(source);
        }
        if (ast == ZR_NULL) {
            snprintf(errorBuffer, errorBufferSize, "failed to parse source: %s", recordSlot->sourcePath);
            return ZR_FALSE;
        }
        if (strict && ZrParser_StrictNoGc_CheckSource(ast, report_strict_source_diagnostic, recordSlot->sourcePath) !=
                      ZR_STRICT_NO_GC_SOURCE_OK) {
            ZrParser_Ast_Free(state, ast);
            snprintf(errorBuffer, errorBufferSize, "StrictNoGC rejected source: %s", recordSlot->sourcePath);
            return ZR_FALSE;
        }
        if (!ZrParser_ProjectImports_CanonicalizeAst(state,
                                                     ast,
                                                     sourceName,
                                                     ZR_NULL,
                                                     importError,
                                                     sizeof(importError),
                                                     ZR_NULL)) {
            ZrParser_Ast_Free(state, ast);
            snprintf(errorBuffer,
                     errorBufferSize,
                     "%s",
                     importError[0] != '\0' ? importError : "failed to canonicalize project imports");
            return ZR_FALSE;
        }

        if (!(strict ? ZrParser_Ast_Visit(ast, collect_strict_import, &recordSlot->imports)
                      : ZrCli_Compiler_CollectImportsFromAst(ast, &recordSlot->imports))) {
            ZrParser_Ast_Free(state, ast);
            snprintf(errorBuffer, errorBufferSize, "failed to collect imports for: %s", recordSlot->moduleName);
            return ZR_FALSE;
        }

        if (strict) recordSlot->strictAst = ast;
        else ZrParser_Ast_Free(state, ast);

        /* Recursive collection can move records; retain the index and fetch
         * the current record again before reading the next import. */
        for (TZrSize index = 0; index < collection->records[recordIndex].imports.count; index++) {
            TZrChar resolvedSourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
            TZrChar resolvedBinaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];
            const TZrChar *importName = collection->records[recordIndex].imports.items[index];
            TZrBool importHasSource = ZR_FALSE;
            TZrBool importHasBinary = ZR_FALSE;

            if (ZrCli_Project_ResolveSourcePath(project, importName, resolvedSourcePath, sizeof(resolvedSourcePath))) {
                importHasSource = ZrLibrary_File_Exist(resolvedSourcePath) == ZR_LIBRARY_FILE_IS_FILE;
            }
            if (includeBinaryModules &&
                ZrCli_Project_ResolveBinaryPath(project, importName, resolvedBinaryPath, sizeof(resolvedBinaryPath))) {
                importHasBinary = ZrLibrary_File_Exist(resolvedBinaryPath) == ZR_LIBRARY_FILE_IS_FILE;
            }
            if (!importHasSource && !importHasBinary) {
                if (strict) {
                    snprintf(errorBuffer, errorBufferSize,
                             "StrictNoGC requires verifiable source for import %s from %s",
                             importName, collection->records[recordIndex].moduleName);
                    return ZR_FALSE;
                }
                continue;
            }

            if (!zr_cli_collect_module_recursive(project,
                                                 state,
                                                 collection,
                                                 importName,
                                                 includeBinaryModules,
                                                 errorBuffer,
                                                 errorBufferSize)) {
                if (strict) {
                    fprintf(stderr, "  imported %s from %s\n", importName, collection->records[recordIndex].moduleName);
                }
                return ZR_FALSE;
            }
        }
    } else {
        if (!zr_cli_hash_file(recordSlot->zroPath, (TZrChar *)recordSlot->zroHash, sizeof(recordSlot->zroHash))) {
            snprintf(errorBuffer, errorBufferSize, "failed to hash binary module: %s", recordSlot->zroPath);
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrBool prepare_strict_program(const TZrChar *projectPath, ZrStrictProgram *program,
                                      SZrCliProjectContext *paths) {
    SZrGlobalState *compiler;
    SZrLibrary_Project *metadata;
    SZrCliProjectContext project;
    SZrCliModuleCollection modules;
    TZrChar error[ZR_CLI_ERROR_BUFFER_LENGTH] = {0};
    TZrChar *manifest = ZR_NULL;
    TZrSize manifestLength = 0;
    TZrBool ok = ZR_FALSE;
    if (projectPath == ZR_NULL) return ZR_FALSE;
    if (!ZrCli_Project_ReadTextFile(projectPath, &manifest, &manifestLength)) {
        fprintf(stderr, "%s: could not read the StrictNoGC project manifest\n", projectPath);
        return ZR_FALSE;
    }
    if (memchr(manifest, '\0', manifestLength) != ZR_NULL ||
        ZrLibrary_Project_InspectMemoryPolicy(manifest) != ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
        fprintf(stderr, "%s: requires StrictNoGC: true in a version 3 project\n", projectPath);
        free(manifest);
        return ZR_FALSE;
    }
    compiler = ZrCli_Project_CreateBareGlobal();
    if (compiler == ZR_NULL) {
        fprintf(stderr, "Could not initialize the StrictNoGC compiler.\n");
        free(manifest);
        return ZR_FALSE;
    }
    metadata = ZrLibrary_Project_NewForAnalysis(compiler->mainThreadState, manifest,
                                                (TZrNativeString)projectPath);
    free(manifest);
    compiler->userData = metadata;
    zr_cli_module_collection_init(&modules);
    if (ZrCli_ProjectContext_FromGlobal(&project, compiler, projectPath)) {
        ok = zr_cli_collect_module_recursive(&project, compiler->mainThreadState, &modules, project.entryModule,
                                              ZR_FALSE, error, sizeof(error));
        if (ok && paths != ZR_NULL) {
            memcpy(paths->binaryRoot, project.binaryRoot, sizeof(paths->binaryRoot));
            memcpy(paths->entryModule, project.entryModule, sizeof(paths->entryModule));
        }
    }
    if (ok) {
        const SZrCliModuleRecord *record = &modules.records[0];
        if (modules.count != 1u || !record->strictScalarCandidate) {
            SZrCliStrictModuleInput *inputs = calloc(modules.count, sizeof(*inputs));
            if (!inputs) {
                snprintf(error, sizeof(error), "could not link StrictNoGC source dependencies");
                ok = ZR_FALSE;
            } else {
                for (TZrSize index = 0; index < modules.count; ++index) {
                    const SZrCliModuleRecord *module = &modules.records[index];
                    inputs[index] = (SZrCliStrictModuleInput){module->moduleName, module->sourcePath, module->strictAst};
                }
                ok = ZrCli_StrictRecords_Compile(compiler->mainThreadState, inputs, modules.count, program, error, sizeof(error));
                free(inputs);
            }
        } else {
            /* The canonical scalar producer is project-independent. Selection
             * and every import check have already used the strict manifest. */
            compiler->userData = ZR_NULL;
            ZrStrictProgramStatus status = ZrCli_StrictScalar_Compile(compiler->mainThreadState, record->strictSource,
                    record->strictSourceLength, record->sourcePath, program);
            ok = (TZrBool)(status == ZR_STRICT_PROGRAM_OK);
            if (!ok) {
                snprintf(error, sizeof(error), "%s: StrictNoGC: %s", record->sourcePath,
                         ZrStrictProgram_StatusName(status));
            }
        }
    }
    if (!ok) {
        fprintf(stderr, "%s\n", error[0] != '\0' ? error : "Could not resolve the StrictNoGC project sources.");
    }
    for (TZrSize index = 0; index < modules.count; ++index)
        ZrParser_Ast_Free(compiler->mainThreadState, modules.records[index].strictAst);
    zr_cli_module_collection_free(&modules);
    compiler->userData = ZR_NULL;
    ZrLibrary_Project_Free(compiler->mainThreadState, metadata);
    ZrCore_GlobalState_Free(compiler);
    return ok;
}

int ZrCli_Compiler_LintStrictProject(const TZrChar *projectPath) {
    ZrStrictProgram program = {0};
    TZrBool ok = prepare_strict_program(projectPath, &program, ZR_NULL);
    ZrStrictProgram_Free(&program);
    return ok ? 0 : 1;
}

typedef enum EZrStrictFileMode { ZR_STRICT_FILE_READ, ZR_STRICT_FILE_WRITE, ZR_STRICT_FILE_EMIT_C } EZrStrictFileMode;

static ZrStrictProgramStatus strict_program_file(const TZrChar *path, ZrStrictProgram *program, EZrStrictFileMode mode) {
    FILE *file;
    ZrStrictProgramStatus status;
    if (mode != ZR_STRICT_FILE_READ) {
        TZrChar directory[ZR_LIBRARY_MAX_PATH_LENGTH];
        if (!ZrLibrary_File_GetDirectory((TZrNativeString)path, directory) ||
            (ZrLibrary_File_Exist(directory) != ZR_LIBRARY_FILE_IS_DIRECTORY &&
             !ZrLibrary_File_CreateDirectories(directory))) {
            return ZR_STRICT_PROGRAM_IO_ERROR;
        }
    }
    file = fopen(path, mode == ZR_STRICT_FILE_READ ? "rb" : "wb");
    if (!file) return ZR_STRICT_PROGRAM_IO_ERROR;
    if (mode == ZR_STRICT_FILE_READ) status = ZrStrictProgram_Read(file, program);
    else if (mode == ZR_STRICT_FILE_WRITE) status = ZrStrictProgram_Write(file, program);
    else status = ZrStrictProgram_EmitC(file, program);
    if (fclose(file) && status == ZR_STRICT_PROGRAM_OK) status = ZR_STRICT_PROGRAM_IO_ERROR;
    if (mode != ZR_STRICT_FILE_READ && status != ZR_STRICT_PROGRAM_OK) (void)remove(path);
    return status;
}

static int run_strict_program(const SZrCliCommand *command, const ZrStrictProgram *program,
                              const TZrChar *executionMode) {
    ZrStrictResult result;
    uint32_t pc;
    const char *trace = getenv("ZR_VM_TRACE_STRICT_EXECUTION");
    TZrBool traceExecution = trace != NULL && strcmp(trace, "1") == 0;
    if (traceExecution) fputs("[zr-strict-execution] begin\n", stderr);
    ZrStrictProgramStatus status = ZrStrictProgram_Run(program, &result, &pc);
    if (traceExecution) fputs("[zr-strict-execution] end\n", stderr);
    if (status != ZR_STRICT_PROGRAM_OK) {
        fprintf(stderr, "StrictNoGC: %s at instruction %" PRIu32 "\n", ZrStrictProgram_StatusName(status), pc);
        return 1;
    }
    if (result.kind == ZR_STRICT_VALUE_I64) printf("%" PRId64 "\n", result.scalar);
    if (result.kind == ZR_STRICT_VALUE_BOOL) puts(result.scalar ? "true" : "false");
    if (command->emitExecutedVia) printf("executed_via=%s\n", executionMode);
    return 0;
}

int ZrCli_Compiler_DispatchStrict(const SZrCliCommand *command) {
    SZrCliProjectContext paths = {0};
    TZrChar artifact[ZR_LIBRARY_MAX_PATH_LENGTH];
    ZrStrictProgram program = {0};
    ZrStrictProgramStatus status;
    TZrBool compile = command->mode == ZR_CLI_MODE_COMPILE_PROJECT;
    TZrBool binaryOnly = !compile && command->executionMode == ZR_CLI_EXECUTION_MODE_BINARY;
    int result = 1;
    if (command->emitIntermediate || command->emitZrm || command->incremental ||
        command->emitAotObject || command->emitAotLlvm ||
        command->interactiveAfterRun || command->programArgCount || command->moduleName || command->debugEnabled ||
        command->profileEnabled || command->coverageEnabled || command->dumpBytecodeEnabled || command->heapSummaryEnabled) {
        fprintf(stderr, "This option is not supported by the StrictNoGC execution path.\n");
        return 1;
    }
    if (binaryOnly) {
        if (!ZrLibrary_Project_ReadStrictRuntimePaths((TZrNativeString)command->projectPath,
                paths.binaryRoot, sizeof(paths.binaryRoot), paths.entryModule, sizeof(paths.entryModule))) {
            fprintf(stderr, "Could not read the StrictNoGC executable configuration: %s\n", command->projectPath);
            return 1;
        }
    } else if (!prepare_strict_program(command->projectPath, &program, &paths)) {
        return 1;
    }
    if (compile || binaryOnly) {
        if (!ZrCli_Project_ResolveBinaryPath(&paths, paths.entryModule, artifact, sizeof(artifact))) {
            fprintf(stderr, "Could not resolve the strict executable path: %s\n", command->projectPath);
            goto done;
        }
        status = strict_program_file(artifact, &program, compile ? ZR_STRICT_FILE_WRITE : ZR_STRICT_FILE_READ);
        if (status != ZR_STRICT_PROGRAM_OK) {
            fprintf(stderr, "%s: %s\n", artifact, ZrStrictProgram_StatusName(status));
            goto done;
        }
    }
    if (compile && command->emitAotC) {
        TZrChar generated[ZR_LIBRARY_MAX_PATH_LENGTH];
        if (!ZrCli_Project_ResolveAotCPath(&paths, paths.entryModule, generated, sizeof(generated))) {
            fprintf(stderr, "Could not resolve the StrictNoGC C output path.\n");
            goto done;
        }
        status = strict_program_file(generated, &program, ZR_STRICT_FILE_EMIT_C);
        if (status != ZR_STRICT_PROGRAM_OK) {
            fprintf(stderr, "%s: %s\n", generated, ZrStrictProgram_StatusName(status));
            goto done;
        }
    }
    if (compile && command->runAfterCompile && command->executionMode == ZR_CLI_EXECUTION_MODE_BINARY) {
        ZrStrictProgram_Free(&program);
        status = strict_program_file(artifact, &program, ZR_STRICT_FILE_READ);
        if (status != ZR_STRICT_PROGRAM_OK) {
            fprintf(stderr, "%s: %s\n", artifact, ZrStrictProgram_StatusName(status));
            goto done;
        }
        binaryOnly = ZR_TRUE;
    }
    result = !compile || command->runAfterCompile
            ? run_strict_program(command, &program, binaryOnly ? "strict-binary" : "strict-interp")
            : 0;
done:
    ZrStrictProgram_Free(&program);
    return result;
}

static TZrBool zr_cli_write_native_outputs(const SZrCliCommand *command, const SZrCliProjectContext *project,
                                           SZrState *state, SZrFunction *function, const SZrCliModuleRecord *record) {
    TZrChar objectPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar llvmPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (!command->emitAotObject && !command->emitAotLlvm) {
        return ZR_TRUE;
    }
    if (!ZrCli_Project_ResolveAotObjectPath(project, record->moduleName, objectPath, sizeof(objectPath)) ||
        !ZrCli_Project_ResolveAotLlvmPath(project, record->moduleName, llvmPath, sizeof(llvmPath))) {
        return ZR_FALSE;
    }
    return ZrCli_Compiler_WriteAotNativeFilesForModule(project, state, function, record->moduleName,
            record->sourceHash, record->zroHash, record->zroPath,
            command->emitAotObject ? objectPath : ZR_NULL,
            command->emitAotLlvm ? llvmPath : ZR_NULL,
            command->aotTargetTriple);
}

/* Files that this build did not ask for must not survive it. */
static TZrBool zr_cli_remove_native_outputs(const SZrCliProjectContext *project, const TZrChar *moduleName,
                                            TZrBool removeObject, TZrBool removeLlvm) {
    TZrChar path[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (removeObject && (!ZrCli_Project_ResolveAotObjectPath(project, moduleName, path, sizeof(path)) ||
                         !ZrCli_Project_RemoveFileIfExists(path))) {
        return ZR_FALSE;
    }
    return !removeLlvm || (ZrCli_Project_ResolveAotLlvmPath(project, moduleName, path, sizeof(path)) &&
                           ZrCli_Project_RemoveFileIfExists(path));
}

/* The VM state that compiles the modules of a project. Modules share it, so that each import is compiled once. */
typedef struct SZrCliCompileHost {
    const SZrCliCommand *command;
    const SZrCliProjectContext *project;
    FZrCliProjectGlobalBootstrap bootstrap;
    TZrPtr bootstrapUserData;
    SZrGlobalState *global;
    TZrSize loadedModuleCount;
} SZrCliCompileHost;

static TZrSize zr_cli_loaded_module_count(const SZrGlobalState *global) {
    const SZrTypeValue *registry = &global->loadedModulesRegistry;

    if (registry->type != ZR_VALUE_TYPE_OBJECT || registry->value.object == ZR_NULL) {
        return 0;
    }
    return ZR_CAST_OBJECT(global->mainThreadState, registry->value.object)->nodeMap.elementCount;
}

static void zr_cli_compile_host_close(SZrCliCompileHost *host) {
    if (host->global != ZR_NULL) {
        ZrLibrary_CommonState_CommonGlobalState_Free(host->global);
        host->global = ZR_NULL;
    }
}

static TZrBool zr_cli_compile_host_open(SZrCliCompileHost *host) {
    if (host->global != ZR_NULL) {
        return ZR_TRUE;
    }
    host->global = ZrCli_Project_CreateProjectGlobalWithAllocator(
            host->project->projectPath, host->command->allocator, host->command->allocatorContext);
    if (host->global == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "failed to load project: %s\n", host->project->projectPath);
        return ZR_FALSE;
    }
    if (!ZrCli_Project_RegisterStandardModulesWithBootstrap(host->global, host->bootstrap, host->bootstrapUserData)) {
        ZrCore_Log_Error(host->global->mainThreadState, "failed to register standard modules\n");
        zr_cli_compile_host_close(host);
        return ZR_FALSE;
    }
    host->loadedModuleCount = zr_cli_loaded_module_count(host->global);
    return ZR_TRUE;
}

/* The next module must not see what this one left in the VM. Compile-time code can change variables, and calls in a
 * module that is already loaded compile to other instructions. Imports alone load nothing. */
static void zr_cli_compile_host_finish_module(SZrCliCompileHost *host, TZrBool success) {
    if (!success || ZrParser_HasRunCompileTimeCode(host->global) ||
        zr_cli_loaded_module_count(host->global) != host->loadedModuleCount) {
        zr_cli_compile_host_close(host);
    }
}

/* .zro、可选 .zri/AOT C 和 cache 快照必须作为同一模块结果核对。 */
static TZrBool zr_cli_compile_one_module(SZrCliCompileHost *host,
                                         SZrCliModuleRecord *record,
                                         TZrBool emitIntermediate,
                                         TZrBool emitAotC,
                                         TZrByte **comptimeCacheBytes,
                                         TZrSize *comptimeCacheSize,
                                         SZrCliCompileSummary *summary) {
    const SZrCliCommand *command = host->command;
    const SZrCliProjectContext *project = host->project;
    SZrGlobalState *global;
    SZrState *state;
    TZrChar *source = ZR_NULL;
    TZrSize sourceLength = 0;
    SZrString *sourceName;
    SZrFunction *function = ZR_NULL;
    TZrBool success = ZR_FALSE;
    SZrBinaryWriterOptions binaryOptions;
    SZrParserSourceComptimeCache comptimeCache;
    TZrBool useComptimeCache;
    TZrBool hadComptimeCacheInput = ZR_FALSE;
    TZrByte *nextComptimeCacheBytes = ZR_NULL;

    if (!zr_cli_compile_host_open(host)) {
        return ZR_FALSE;
    }
    global = host->global;
    state = global->mainThreadState;
    memset(&binaryOptions, 0, sizeof(binaryOptions));
    memset(&comptimeCache, 0, sizeof(comptimeCache));
    useComptimeCache = (TZrBool)(comptimeCacheBytes != ZR_NULL &&
                                 comptimeCacheSize != ZR_NULL &&
                                 summary != ZR_NULL);

    if (record->hasSourceInput) {
        TZrBool oldEmitCompileTimeRuntimeSupport = ZR_FALSE;

        if (!ZrCli_Project_ReadTextFile(record->sourcePath, &source, &sourceLength)) {
            ZrCore_Log_Error(state, "failed to read source: %s\n", record->sourcePath);
            zr_cli_compile_host_close(host);
            return ZR_FALSE;
        }

        sourceName = ZrCore_String_CreateFromNative(state, (TZrNativeString)record->sourcePath);
        oldEmitCompileTimeRuntimeSupport = global->emitCompileTimeRuntimeSupport;
        global->emitCompileTimeRuntimeSupport = ZR_TRUE;
        if (useComptimeCache) {
            comptimeCache.inputSnapshot = *comptimeCacheBytes;
            comptimeCache.inputSnapshotSize = *comptimeCacheSize;
            hadComptimeCacheInput = (TZrBool)(*comptimeCacheBytes != ZR_NULL ||
                                               *comptimeCacheSize != 0U);
            function = ZrParser_Source_CompileWithComptimeCache(
                    state, source, sourceLength, sourceName, &comptimeCache);
        } else {
            function = ZrParser_Source_Compile(state, source, sourceLength, sourceName);
        }
        global->emitCompileTimeRuntimeSupport = oldEmitCompileTimeRuntimeSupport;
        free(source);
        source = ZR_NULL;

        if (function == ZR_NULL) {
            ZrCore_Log_Error(state, "failed to compile module: %s\n", record->moduleName);
            zr_cli_compile_host_close(host);
            return ZR_FALSE;
        }

        binaryOptions.moduleName = record->moduleName;
        binaryOptions.moduleHash = record->sourceHash;
        success = ZrCli_Project_EnsureParentDirectory(record->zroPath) &&
                  ZrParser_Writer_WriteBinaryFileWithOptions(state, function, record->zroPath, &binaryOptions);
        if (success && emitIntermediate) {
            success = ZrCli_Project_EnsureParentDirectory(record->zriPath) &&
                      ZrParser_Writer_WriteIntermediateFile(state, function, record->zriPath);
        }
        if (success && !zr_cli_hash_file(record->zroPath, (TZrChar *)record->zroHash, sizeof(record->zroHash))) {
            success = ZR_FALSE;
        }
        if (success && emitAotC) {
            success = ZrCli_Compiler_WriteAotCFileForModuleWithPlacement(project,
                                                            state,
                                                            function,
                                                            record->moduleName,
                                                            record->sourceHash,
                                                            record->zroHash,
                                                            record->zroPath,
                                                            record->aotCPath,
                                                            &record->aotBytecodeFallback);
        }
        if (success) {
            success = zr_cli_write_native_outputs(command, project, state, function, record);
        }
        if (success && useComptimeCache) {
            if (comptimeCache.outputSnapshot == ZR_NULL) {
                success = ZR_FALSE;
            } else {
                nextComptimeCacheBytes = (TZrByte *)malloc(
                        (size_t)(comptimeCache.outputSnapshotSize > 0U
                                         ? comptimeCache.outputSnapshotSize
                                         : 1U));
                if (nextComptimeCacheBytes == ZR_NULL) {
                    success = ZR_FALSE;
                } else if (comptimeCache.outputSnapshotSize > 0U) {
                    memcpy(nextComptimeCacheBytes,
                           comptimeCache.outputSnapshot,
                           comptimeCache.outputSnapshotSize);
                }
            }
        }
    } else {
        if (!zr_cli_load_binary_function(state, record->zroPath, &function)) {
            ZrCore_Log_Error(state, "failed to load binary module: %s\n", record->zroPath);
            zr_cli_compile_host_close(host);
            return ZR_FALSE;
        }
        success = zr_cli_hash_file(record->zroPath, (TZrChar *)record->zroHash, sizeof(record->zroHash));
        if (success && emitAotC) {
            success = ZrCli_Compiler_WriteAotCFileForModuleWithPlacement(project,
                                                            state,
                                                            function,
                                                            record->moduleName,
                                                            record->sourceHash,
                                                            record->zroHash,
                                                            record->zroPath,
                                                            record->aotCPath,
                                                            &record->aotBytecodeFallback);
        }
        if (success) {
            success = zr_cli_write_native_outputs(command, project, state, function, record);
        }
    }
    if (function != ZR_NULL) {
        /* Class prototypes can still refer to inline methods during VM teardown. */
        ZrCore_Function_ReleaseHostRoot(state, function);
    }
    if (comptimeCache.outputSnapshot != ZR_NULL) {
        ZrParser_ComptimeCache_FreeSnapshot(
                state, comptimeCache.outputSnapshot, comptimeCache.outputSnapshotSize);
    }
    if (success && useComptimeCache && record->hasSourceInput) {
        free(*comptimeCacheBytes);
        *comptimeCacheBytes = nextComptimeCacheBytes;
        *comptimeCacheSize = comptimeCache.outputSnapshotSize;
        nextComptimeCacheBytes = ZR_NULL;
        summary->comptimeCacheHitCount += comptimeCache.hitCount;
        summary->comptimeCacheMissCount += comptimeCache.missCount;
        if (hadComptimeCacheInput && !comptimeCache.inputSnapshotAccepted) {
            summary->comptimeCacheRejectedCount++;
        }
    }
    free(nextComptimeCacheBytes);
    if (!success) {
        ZrCore_Log_Error(state, "failed to write outputs for module: %s\n", record->moduleName);
    }
    zr_cli_compile_host_finish_module(host, success);
    return success;
}

/* 增量阶段向引用者传播脏标记；调用方迭代到不再变化以处理任意图顺序。 */
static TZrBool zr_cli_module_depends_on_dirty(const SZrCliModuleCollection *collection, const SZrCliModuleRecord *record) {
    if (collection == ZR_NULL || record == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < record->imports.count; index++) {
        const SZrCliModuleRecord *dependency = zr_cli_find_module_const(collection, record->imports.items[index]);
        if (dependency != ZR_NULL && dependency->dirty) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool zr_cli_module_has_required_outputs(const SZrCliProjectContext *project, const SZrCliModuleRecord *record,
                                                  TZrBool emitIntermediate,
                                                  TZrBool emitAotC) {
    if (record == ZR_NULL || ZrLibrary_File_Exist((TZrNativeString)record->zroPath) != ZR_LIBRARY_FILE_IS_FILE) {
        return ZR_FALSE;
    }

    if (record->hasSourceInput &&
        emitIntermediate &&
        ZrLibrary_File_Exist((TZrNativeString)record->zriPath) != ZR_LIBRARY_FILE_IS_FILE) {
        return ZR_FALSE;
    }

    if (emitAotC &&
        (record->aotCPath[0] == '\0' ||
         ZrLibrary_File_Exist((TZrNativeString)record->aotCPath) != ZR_LIBRARY_FILE_IS_FILE)) {
        return ZR_FALSE;
    }

    if (emitAotC) {
        /* Hybrid/error and full AOT share a policy, but differ in deopt paths and symbol stripping. */
        FILE *file = fopen(record->aotCPath, "rb");
        char signature[64], policy[64], expected[64];
        TZrBool full = project->libraryProject->aotMode == ZR_LIBRARY_PROJECT_AOT_MODE_FULL_AOT;
        int wanted = full ? ZR_AOT_UNSUPPORTED_ERROR : project->libraryProject->aotUnsupported;
        snprintf(expected, sizeof(expected), "/* zr.aot.unsupported=%d full=%u */", wanted, full ? 1u : 0u);
        TZrBool matched = file && fgets(signature, sizeof(signature), file) && fgets(policy, sizeof(policy), file);
        if (file) fclose(file);
        if (!matched) return ZR_FALSE;
        policy[strcspn(policy, "\r\n")] = '\0';
        if (strcmp(expected, policy)) return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool zr_cli_reconcile_optional_intermediate_output(const SZrCliModuleRecord *record,
                                                             TZrBool emitIntermediate) {
    if (record == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!record->hasSourceInput || emitIntermediate) {
        return ZR_TRUE;
    }

    return ZrCli_Project_RemoveFileIfExists(record->zriPath);
}

static TZrBool zr_cli_remove_aot_metadata_sidecar_for_c_path(const TZrChar *aotCPath) {
    TZrChar metadataPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (aotCPath == ZR_NULL || aotCPath[0] == '\0') {
        return ZR_TRUE;
    }

    if (!ZrCli_Project_ResolveAotCompactedMetadataPathFromAotCPath(aotCPath,
                                                                   metadataPath,
                                                                   sizeof(metadataPath))) {
        return ZR_FALSE;
    }

    return ZrCli_Project_RemoveFileIfExists(metadataPath);
}

static TZrBool zr_cli_reconcile_optional_aot_c_output(const SZrCliModuleRecord *record,
                                                      TZrBool emitAotC) {
    if (record == ZR_NULL) {
        return ZR_FALSE;
    }

    if (emitAotC || record->aotCPath[0] == '\0') {
        return ZR_TRUE;
    }

    return ZrCli_Project_RemoveFileIfExists(record->aotCPath) &&
           zr_cli_remove_aot_metadata_sidecar_for_c_path(record->aotCPath);
}

/* 即使本轮跳过编译，也删除当前参数未请求的旧可选产物，防止被后续流程误用。 */
static TZrBool zr_cli_reconcile_optional_outputs(SZrState *state,
                                                 const SZrCliModuleRecord *record,
                                                 TZrBool emitIntermediate,
                                                 TZrBool emitAotC) {
    if (!zr_cli_reconcile_optional_intermediate_output(record, emitIntermediate)) {
        ZrCore_Log_Error(state, "failed to reconcile intermediate artifact: %s\n", record->zriPath);
        return ZR_FALSE;
    }

    if (!zr_cli_reconcile_optional_aot_c_output(record, emitAotC)) {
        ZrCore_Log_Error(state, "failed to reconcile AOT C artifact: %s\n", record->aotCPath);
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool zr_cli_manifest_entry_matches_record(const SZrCliManifestEntry *entry,
                                                    const SZrCliModuleRecord *record) {
    if (entry == ZR_NULL || record == ZR_NULL) {
        return ZR_FALSE;
    }

    if (record->hasSourceInput) {
        if (strcmp(entry->sourceHash, record->sourceHash) != 0) {
            return ZR_FALSE;
        }
    } else if (record->hasBinaryInput) {
        if (strcmp(entry->zroHash, record->zroHash) != 0) {
            return ZR_FALSE;
        }
    } else {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_StringList_Equals(&entry->imports, &record->imports)) {
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool zr_cli_build_next_manifest(const SZrCliModuleCollection *collection,
                                          SZrCliIncrementalManifest *manifest) {
    if (collection == ZR_NULL || manifest == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCli_Project_Manifest_Init(manifest);
    for (TZrSize index = 0; index < collection->count; index++) {
        const SZrCliModuleRecord *record = &collection->records[index];
        SZrCliManifestEntry entry;

        memset(&entry, 0, sizeof(entry));
        ZrCli_Project_StringList_Init(&entry.imports);
        snprintf(entry.moduleName, sizeof(entry.moduleName), "%s", record->moduleName);
        snprintf(entry.sourceHash, sizeof(entry.sourceHash), "%s", record->sourceHash);
        snprintf(entry.zroHash, sizeof(entry.zroHash), "%s", record->zroHash);
        snprintf(entry.zroPath, sizeof(entry.zroPath), "%s", record->zroPath);
        snprintf(entry.zriPath, sizeof(entry.zriPath), "%s", record->zriPath);
        snprintf(entry.aotCPath, sizeof(entry.aotCPath), "%s", record->aotCPath);
        if (!ZrCli_Project_StringList_Copy(&entry.imports, &record->imports) ||
            !zr_cli_manifest_append_entry(manifest, &entry)) {
            ZrCli_Project_StringList_Free(&entry.imports);
            ZrCli_Project_Manifest_Free(manifest);
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

/* Machine-readable input for packagers. A missing dylib never implies FALLBACK.
 * Clean incremental rows have already passed the generated-C output check. */
static TZrBool zr_cli_reconcile_module_placements(const SZrCliProjectContext *project,
                                                 const SZrCliModuleCollection *modules,
                                                 TZrBool emitAotC) {
    char path[ZR_LIBRARY_MAX_PATH_LENGTH];
    int n = snprintf(path, sizeof(path), "%s/aot_c/placements.json", project->binaryRoot);
    if (n < 0 || n >= (int)sizeof(path)) return ZR_FALSE;
    if (!emitAotC) {
        /* remove() can also delete an empty directory on POSIX. */
        return ZrLibrary_File_Exist(path) != ZR_LIBRARY_FILE_IS_DIRECTORY &&
               ZrCli_Project_RemoveFileIfExists(path);
    }
    if (!ZrCli_Project_EnsureParentDirectory(path)) return ZR_FALSE;
    ZrAtomicFile output;
    FILE *file = ZrAtomicFile_Open(&output, path);
    if (!file) return ZR_FALSE;
    fputs("{\"version\":1,\"modules\":[", file);
    for (TZrSize i = 0; i < modules->count; ++i) {
        const SZrCliModuleRecord *row = &modules->records[i];
        fprintf(file, "%s\n{\"key\":\"", i ? "," : "");
        for (const unsigned char *p = (const unsigned char *)row->moduleName; *p; ++p) {
            if (*p < 32) fprintf(file, "\\u%04x", (unsigned)*p);
            else {
                if (*p == '\\' || *p == '"') fputc('\\', file);
                fputc(*p, file);
            }
        }
        fprintf(file, "\",\"placement\":\"%s\",\"zroHash\":\"%s\"}",
                row->aotBytecodeFallback ? "bytecode-fallback" : "native-c", row->zroHash);
    }
    fputs("\n]}\n", file);
    return ZrAtomicFile_Finish(&output, !ferror(file));
}

TZrBool ZrCli_Compiler_CompileProjectWithSummaryAndBootstrap(const SZrCliCommand *command,
                                                             SZrCliCompileSummary *summary,
                                                             FZrCliProjectGlobalBootstrap bootstrap,
                                                             TZrPtr userData) {
    SZrGlobalState *scanGlobal;
    SZrCliProjectContext project;
    SZrCliModuleCollection modules;
    SZrCliIncrementalManifest previousManifest;
    SZrCliIncrementalManifest nextManifest;
    SZrCliCompileSummary localSummary = {0};
    SZrCliCompileHost compileHost = {command, &project, bootstrap, userData, ZR_NULL, 0};
    TZrChar error[ZR_CLI_ERROR_BUFFER_LENGTH];
    TZrBool success = ZR_TRUE;
    TZrByte *comptimeCacheBytes = ZR_NULL;
    TZrSize comptimeCacheSize = 0U;
    TZrBool comptimeCacheUpdated = ZR_FALSE;

    if (command == ZR_NULL || command->projectPath == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "compile mode requires a project path\n");
        return ZR_FALSE;
    }

    scanGlobal = ZrCli_Project_CreateProjectGlobalWithAllocator(command->projectPath, command->allocator, command->allocatorContext);
    if (scanGlobal == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "failed to load project: %s\n", command->projectPath);
        return ZR_FALSE;
    }

    if (!ZrCli_ProjectContext_FromGlobal(&project, scanGlobal, command->projectPath)) {
        ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to resolve project context: %s\n", command->projectPath);
        ZrLibrary_CommonState_CommonGlobalState_Free(scanGlobal);
        return ZR_FALSE;
    }

    zr_cli_module_collection_init(&modules);
    ZrCli_Project_Manifest_Init(&previousManifest);
    ZrCli_Project_Manifest_Init(&nextManifest);
    error[0] = '\0';

    if (!zr_cli_collect_module_recursive(&project,
                                         scanGlobal->mainThreadState,
                                         &modules,
                                         project.entryModule,
                                         ZR_FALSE,
                                         error,
                                         sizeof(error))) {
        ZrCore_Log_Error(scanGlobal->mainThreadState,
                         "%s\n",
                         error[0] != '\0' ? error : "failed to collect compile graph");
        success = ZR_FALSE;
        goto cleanup;
    }

    /* Public package subpaths can be the first import made by an external host.
     * Seed their workspace targets as well as the entry; the ordinary graph walk
     * deduplicates shared dependencies and still excludes unrelated sources. */
    if (command->emitZrm) {
        const SZrLibrary_Project *manifest = project.libraryProject;
        for (TZrSize i = 0; i < manifest->packageExportCount; ++i) {
            const SZrLibrary_ProjectPackageExport *exportItem = &manifest->packageExports[i];
            /* The validated target is a workspace identity, not a filename.
             * For example tools.zr denotes tools/zr, not the module tools. */
            TZrChar moduleKey[sizeof(exportItem->target.identity.segments)];
            memcpy(moduleKey, exportItem->target.identity.segments, sizeof(moduleKey));
            for (TZrChar *part = moduleKey; *part != '\0'; ++part) {
                if (*part == '.') *part = '/';
            }
            if (!zr_cli_collect_module_recursive(&project, scanGlobal->mainThreadState, &modules,
                                                 moduleKey, ZR_FALSE, error, sizeof(error))) {
                ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to collect package export '%s': %s\n",
                                 ZrCore_String_GetNativeString(exportItem->key), error);
                success = ZR_FALSE;
                goto cleanup;
            }
        }
    }

    if (command->incremental && !ZrCli_Project_LoadManifest(&project, &previousManifest)) {
        ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to load manifest: %s\n", project.manifestPath);
        success = ZR_FALSE;
        goto cleanup;
    }
    TZrBool sameTyping = previousManifest.strictTyping == project.libraryProject->strictTyping;
    if (command->incremental && sameTyping &&
        !zr_cli_comptime_cache_read(
                project.comptimeCachePath, &comptimeCacheBytes, &comptimeCacheSize)) {
        ZrCore_Log_Metaf(scanGlobal->mainThreadState,
                         "ignoring unreadable compile-time cache: %s\n",
                         project.comptimeCachePath);
        free(comptimeCacheBytes);
        comptimeCacheBytes = ZR_NULL;
        comptimeCacheSize = 0U;
    }

    for (TZrSize index = 0; index < modules.count; index++) {
        SZrCliModuleRecord *record = &modules.records[index];

        if (!command->incremental) {
            record->dirty = ZR_TRUE;
            continue;
        }

        {
            const SZrCliManifestEntry *manifestEntry =
                    ZrCli_Project_FindManifestEntryConst(&previousManifest, record->moduleName);

            record->dirty = !sameTyping || manifestEntry == ZR_NULL ||
                            !zr_cli_manifest_entry_matches_record(manifestEntry, record) ||
                            /* The manifest records neither the target nor the policy of these files. */
                            command->emitAotObject || command->emitAotLlvm ||
                            !zr_cli_module_has_required_outputs(&project, record, command->emitIntermediate, command->emitAotC);
        }
    }

    /* 先传播依赖脏标记，再进行写入；源文件不变但其依赖变化也必须重编。 */
    if (command->incremental) {
        TZrBool changed;
        do {
            changed = ZR_FALSE;
            for (TZrSize index = 0; index < modules.count; index++) {
                SZrCliModuleRecord *record = &modules.records[index];
                if (!record->dirty && zr_cli_module_depends_on_dirty(&modules, record)) {
                    record->dirty = ZR_TRUE;
                    changed = ZR_TRUE;
                }
            }
        } while (changed);
    }

    for (TZrSize index = 0; index < modules.count; index++) {
        SZrCliModuleRecord *record = &modules.records[index];

        if (!zr_cli_remove_native_outputs(&project, record->moduleName, !command->emitAotObject, !command->emitAotLlvm)) {
            ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to reconcile native AOT artifacts: %s\n",
                             record->moduleName);
            success = ZR_FALSE;
            goto cleanup;
        }
        if (!record->dirty) {
            if (!zr_cli_reconcile_optional_outputs(scanGlobal->mainThreadState,
                                                   record,
                                                   command->emitIntermediate,
                                                   command->emitAotC)) {
                success = ZR_FALSE;
                goto cleanup;
            }
            localSummary.skippedCount++;
            continue;
        }

        if (!zr_cli_compile_one_module(&compileHost,
                                       record,
                                       command->emitIntermediate,
                                       command->emitAotC,
                                       command->incremental ? &comptimeCacheBytes : ZR_NULL,
                                       command->incremental ? &comptimeCacheSize : ZR_NULL,
                                       command->incremental ? &localSummary : ZR_NULL)) {
            success = ZR_FALSE;
            goto cleanup;
        }
        if (command->incremental && record->hasSourceInput) {
            comptimeCacheUpdated = ZR_TRUE;
        }

        if (!zr_cli_reconcile_optional_outputs(scanGlobal->mainThreadState,
                                               record,
                                               command->emitIntermediate,
                                               command->emitAotC)) {
            success = ZR_FALSE;
            goto cleanup;
        }

        localSummary.compiledCount++;
    }

    if (command->incremental) {
        for (TZrSize index = 0; index < previousManifest.count; index++) {
            const SZrCliManifestEntry *entry = &previousManifest.entries[index];
            if (zr_cli_find_module_const(&modules, entry->moduleName) != ZR_NULL) {
                continue;
            }

            /* BUG: 删除结果被丢弃却仍计入 removedCount；旧 .zro/.zri/AOT C
             * 被权限或占用阻止删除时，本次编译可成功并留下误导性的过期产物。 */
            ZrCli_Project_RemoveFileIfExists(entry->zroPath);
            ZrCli_Project_RemoveFileIfExists(entry->zriPath);
            ZrCli_Project_RemoveFileIfExists(entry->aotCPath);
            zr_cli_remove_aot_metadata_sidecar_for_c_path(entry->aotCPath);
            (void)zr_cli_remove_native_outputs(&project, entry->moduleName, ZR_TRUE, ZR_TRUE);
            localSummary.removedCount++;
        }

        if (comptimeCacheUpdated &&
            !zr_cli_comptime_cache_write_atomically(
                    project.comptimeCachePath, comptimeCacheBytes, comptimeCacheSize)) {
            ZrCore_Log_Error(scanGlobal->mainThreadState,
                             "failed to update compile-time cache: %s\n",
                             project.comptimeCachePath);
            success = ZR_FALSE;
            goto cleanup;
        }

        if (!zr_cli_build_next_manifest(&modules, &nextManifest) || !ZrCli_Project_SaveManifest(&project, &nextManifest)) {
            ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to update manifest: %s\n", project.manifestPath);
            success = ZR_FALSE;
            goto cleanup;
        }
    }

    if (command->emitZrm && !zr_cli_pack_zrm_assembly(&project, &modules, &localSummary)) {
        ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to pack .zrm assembly for project: %s\n", project.projectPath);
        success = ZR_FALSE;
        goto cleanup;
    }

    if (!zr_cli_reconcile_module_placements(&project, &modules, command->emitAotC)) {
        ZrCore_Log_Error(scanGlobal->mainThreadState, "failed to reconcile AOT module placements under %s\n",
                         project.binaryRoot);
        success = ZR_FALSE;
        goto cleanup;
    }


cleanup:
    zr_cli_compile_host_close(&compileHost);
    if (success) {
        ZrCore_Log_Metaf(scanGlobal != ZR_NULL ? scanGlobal->mainThreadState : ZR_NULL,
                         "compile summary: compiled=%llu skipped=%llu removed=%llu comptime-cache-hits=%llu comptime-cache-misses=%llu comptime-cache-rejected=%llu\n",
                         (unsigned long long)localSummary.compiledCount,
                         (unsigned long long)localSummary.skippedCount,
                         (unsigned long long)localSummary.removedCount,
                         (unsigned long long)localSummary.comptimeCacheHitCount,
                         (unsigned long long)localSummary.comptimeCacheMissCount,
                         (unsigned long long)localSummary.comptimeCacheRejectedCount);
    }

    if (summary != ZR_NULL) {
        *summary = localSummary;
    }

    zr_cli_module_collection_free(&modules);
    ZrCli_Project_Manifest_Free(&previousManifest);
    ZrCli_Project_Manifest_Free(&nextManifest);
    free(comptimeCacheBytes);
    ZrLibrary_CommonState_CommonGlobalState_Free(scanGlobal);
    return success;
}

TZrBool ZrCli_Compiler_CompileProjectWithSummary(const SZrCliCommand *command, SZrCliCompileSummary *summary) {
    return ZrCli_Compiler_CompileProjectWithSummaryAndBootstrap(command, summary, ZR_NULL, ZR_NULL);
}

int ZrCli_Compiler_CompileProject(const SZrCliCommand *command) {
    return ZrCli_Compiler_CompileProjectWithSummary(command, ZR_NULL) ? 0 : 1;
}

int ZrCli_Compiler_CheckProject(const char *path) {
    SZrCliProjectContext project;
    SZrCliModuleCollection modules;
    char error[ZR_CLI_ERROR_BUFFER_LENGTH] = {0};
    SZrGlobalState *global = ZrCli_Project_CreateProjectGlobal(path);
    if (!global) { fprintf(stderr, "cannot load project %s\n", path); return 1; }
    zr_cli_module_collection_init(&modules);
    int ok = ZrCli_Project_RegisterStandardModules(global) && ZrCli_ProjectContext_FromGlobal(&project, global, path) &&
        zr_cli_collect_module_recursive(&project, global->mainThreadState, &modules, project.entryModule, ZR_FALSE, error, sizeof(error));
    for (TZrSize i = 0; ok && i < modules.count; ++i) {
        const char *file = modules.records[i].sourcePath;
        char *source = NULL; TZrSize length = 0;
        SZrState *state = global->mainThreadState;
        ok = ZrCli_Project_ReadTextFile(file, &source, &length);
        SZrFunction *function = ok ? ZrParser_Source_Compile(state, source, length, ZrCore_String_CreateFromNative(state, (TZrNativeString)file)) : ZR_NULL;
        free(source);
        ok = function != ZR_NULL;
        if (function) ZrCore_Function_ReleaseHostRoot(state, function);
        else fprintf(stderr, "check failed: %s\n", file);
    }
    if (!ok && error[0]) fprintf(stderr, "%s\n", error);
    zr_cli_module_collection_free(&modules);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    return ok ? 0 : 1;
}
