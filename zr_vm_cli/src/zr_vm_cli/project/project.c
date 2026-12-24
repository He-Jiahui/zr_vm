#include "zr_vm_common/zr_atomic_file.h"
#include "project/project.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _MSC_VER
#include <direct.h>
#define ZR_CLI_MKDIR(path) _mkdir(path)
#else
#define ZR_CLI_MKDIR(path) mkdir(path, ZR_VM_POSIX_DIRECTORY_CREATE_MODE)
#endif

#include "zr_vm_core/string.h"
#include "zr_vm_common/zr_runtime_sentinel_conf.h"
#include "zr_vm_lib_ffi/module.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_lib_math/module.h"
#if defined(ZR_VM_HAS_NETWORK_MODULE)
#include "zr_vm_lib_network/module.h"
#endif
#include "zr_vm_lib_system/module.h"
#if defined(ZR_VM_HAS_THREAD_MODULE)
#include "zr_vm_lib_thread/module.h"
#endif
#include "zr_vm_core/task_runtime.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser/compiler.h"

#define ZR_CLI_MANIFEST_FORMAT_VERSION 3U

#if defined(ZR_CLI_HAS_HOST_MODULES)
/* Defined by ZR_CLI_HOST_SOURCES. */
TZrBool ZrCli_RegisterHostModules(SZrGlobalState *global);
#endif

/* 无项目隔离环境交给核心全局态的分配回调；低地址哨兵不属于堆所有权。 */
static TZrPtr zr_cli_allocator(TZrPtr userData, TZrPtr pointer, TZrSize originalSize, TZrSize newSize, TZrInt64 flag) {
    TZrBool canReleasePointer;

    ZR_UNUSED_PARAMETER(userData);
    ZR_UNUSED_PARAMETER(originalSize);
    ZR_UNUSED_PARAMETER(flag);
    canReleasePointer = pointer != ZR_NULL &&
                        (uintptr_t)pointer >= (uintptr_t)ZR_RUNTIME_INVALID_POINTER_GUARD_LOW_BOUND;

    if (newSize == 0) {
        if (canReleasePointer) {
            free(pointer);
        }
        return ZR_NULL;
    }

    if (pointer == ZR_NULL || !canReleasePointer) {
        return malloc(newSize);
    }

    return realloc(pointer, newSize);
}

static TZrChar *zr_cli_strdup(const TZrChar *text) {
    TZrSize length;
    TZrChar *copy;

    if (text == ZR_NULL) {
        return ZR_NULL;
    }

    length = strlen(text);
    copy = (TZrChar *) malloc(length + 1);
    if (copy == ZR_NULL) {
        return ZR_NULL;
    }

    memcpy(copy, text, length + 1);
    return copy;
}

static void zr_cli_normalize_separators(TZrChar *path) {
    if (path == ZR_NULL) {
        return;
    }

    for (; *path != '\0'; path++) {
        if (*path == '\\') {
            *path = '/';
        }
    }
}

static TZrBool zr_cli_make_directory(const TZrChar *path) {
    if (path == ZR_NULL || path[0] == '\0') {
        return ZR_FALSE;
    }

    if (ZR_CLI_MKDIR(path) == 0) {
        return ZR_TRUE;
    }

    return errno == EEXIST ? ZR_TRUE : ZR_FALSE;
}

static TZrBool zr_cli_append_manifest_entry(SZrCliIncrementalManifest *manifest, const SZrCliManifestEntry *entry) {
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

static TZrChar *zr_cli_next_line(TZrChar **cursor) {
    TZrChar *line;
    TZrChar *end;

    if (cursor == ZR_NULL || *cursor == ZR_NULL || **cursor == '\0') {
        return ZR_NULL;
    }

    line = *cursor;
    end = strchr(line, '\n');
    if (end != ZR_NULL) {
        *end = '\0';
        *cursor = end + 1;
    } else {
        *cursor = line + strlen(line);
    }

    while (*line != '\0' && (*line == ' ' || *line == '\t' || *line == '\r')) {
        line++;
    }

    end = line + strlen(line);
    while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
        *--end = '\0';
    }

    return line;
}

static TZrBool zr_cli_manifest_match_key(const TZrChar *line, const TZrChar *key, const TZrChar **value) {
    TZrSize keyLength;

    if (line == ZR_NULL || key == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    keyLength = strlen(key);
    if (strncmp(line, key, keyLength) != 0) {
        return ZR_FALSE;
    }

    if (line[keyLength] == '\0') {
        *value = line + keyLength;
        return ZR_TRUE;
    }

    if (line[keyLength] != ' ') {
        return ZR_FALSE;
    }

    *value = line + keyLength + 1;
    return ZR_TRUE;
}

static TZrBool zr_cli_module_name_to_relative_path(const TZrChar *moduleName,
                                                   TZrBool stripDependencySelector,
                                                   TZrChar *buffer,
                                                   TZrSize bufferSize);

/* 模块键先归一化再拼接固定后缀，确保编译扫描与磁盘产物采用相同位置。 */
static TZrBool zr_cli_resolve_output_path(const TZrChar *rootPath,
                                          const TZrChar *moduleName,
                                          const TZrChar *extension,
                                          TZrChar *buffer,
                                          TZrSize bufferSize) {
    TZrChar relativePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize rootLength;
    TZrSize relativeLength;
    TZrSize extensionLength;
    TZrSize totalLength;

    if (rootPath == ZR_NULL || moduleName == ZR_NULL || extension == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    if (!zr_cli_module_name_to_relative_path(moduleName, ZR_FALSE, relativePath, sizeof(relativePath))) {
        return ZR_FALSE;
    }

    rootLength = strlen(rootPath);
    relativeLength = strlen(relativePath);
    extensionLength = strlen(extension);
    totalLength = rootLength + 1 + relativeLength + extensionLength;
    if (totalLength + 1 > bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer, rootPath, rootLength);
    buffer[rootLength] = ZR_SEPARATOR;
    memcpy(buffer + rootLength + 1, relativePath, relativeLength);
    memcpy(buffer + rootLength + 1 + relativeLength, extension, extensionLength);
    buffer[totalLength] = '\0';
    return ZR_TRUE;
}

static TZrBool zr_cli_path_is_separator(TZrChar value) {
    return (TZrBool)(value == '/' || value == '\\');
}

/* 依赖选择器只在需要回推依赖包内 AOT 目录时剥离；其余产物保留完整键。 */
static TZrBool zr_cli_module_name_to_relative_path(const TZrChar *moduleName,
                                                   TZrBool stripDependencySelector,
                                                   TZrChar *buffer,
                                                   TZrSize bufferSize) {
    const TZrChar *selectorStart = moduleName;
    TZrChar moduleSelector[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar normalizedModule[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize index;
    TZrSize writeIndex = 0;

    if (moduleName == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    if (stripDependencySelector && moduleName[0] == '$') {
        const TZrChar *separator = strchr(moduleName, '/');
        if (separator == ZR_NULL || separator[1] == '\0') {
            return ZR_FALSE;
        }
        selectorStart = separator + 1;
    }

    for (index = 0; selectorStart[index] != '\0' && index + 1U < sizeof(moduleSelector); index++) {
        moduleSelector[index] = selectorStart[index] == '.' ? '/' : selectorStart[index];
    }
    if (selectorStart[index] != '\0') {
        return ZR_FALSE;
    }
    moduleSelector[index] = '\0';

    if (!ZrCli_Project_NormalizeModuleName(moduleSelector, normalizedModule, sizeof(normalizedModule))) {
        return ZR_FALSE;
    }

    for (index = 0; normalizedModule[index] != '\0' && writeIndex + 1 < bufferSize; index++) {
        buffer[writeIndex++] = normalizedModule[index] == '/' ? ZR_SEPARATOR : normalizedModule[index];
    }
    if (normalizedModule[index] != '\0') {
        return ZR_FALSE;
    }

    buffer[writeIndex] = '\0';
    return writeIndex > 0;
}

static TZrBool zr_cli_resolve_aot_path_from_binary_path(const TZrChar *binaryPath,
                                                          const TZrChar *moduleName,
                                                          const TZrChar *directory,
                                                          const TZrChar *extension,
                                                          TZrChar *buffer,
                                                          TZrSize bufferSize) {
    TZrChar relativePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar binaryRoot[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar aotRoot[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar aotSourceRoot[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize binaryLength;
    TZrSize relativeLength;
    TZrSize binaryExtensionLength;
    TZrSize cExtensionLength;
    TZrSize relativeStart;
    TZrSize binaryRootLength;
    TZrSize aotSourceRootLength;
    TZrSize totalLength;

    if (binaryPath == ZR_NULL || moduleName == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    if (!zr_cli_module_name_to_relative_path(moduleName,
                                             (TZrBool)(moduleName[0] == '$'),
                                             relativePath,
                                             sizeof(relativePath))) {
        return ZR_FALSE;
    }

    binaryLength = strlen(binaryPath);
    relativeLength = strlen(relativePath);
    binaryExtensionLength = strlen(ZR_VM_BINARY_MODULE_FILE_EXTENSION);
    if (binaryLength <= relativeLength + binaryExtensionLength) {
        return ZR_FALSE;
    }

    relativeStart = binaryLength - relativeLength - binaryExtensionLength;
    if (relativeStart == 0 ||
        !zr_cli_path_is_separator(binaryPath[relativeStart - 1]) ||
        strncmp(binaryPath + relativeStart, relativePath, relativeLength) != 0 ||
        strcmp(binaryPath + relativeStart + relativeLength, ZR_VM_BINARY_MODULE_FILE_EXTENSION) != 0) {
        return ZR_FALSE;
    }

    binaryRootLength = relativeStart - 1;
    if (binaryRootLength + 1 > sizeof(binaryRoot)) {
        return ZR_FALSE;
    }
    memcpy(binaryRoot, binaryPath, binaryRootLength);
    binaryRoot[binaryRootLength] = '\0';

    ZrLibrary_File_PathJoin(binaryRoot, (TZrNativeString)directory, aotRoot);
    if (aotRoot[0] == '\0') {
        return ZR_FALSE;
    }
    ZrLibrary_File_PathJoin(aotRoot, "src", aotSourceRoot);
    if (aotSourceRoot[0] == '\0') {
        return ZR_FALSE;
    }

    aotSourceRootLength = strlen(aotSourceRoot);
    cExtensionLength = strlen(extension);
    totalLength = aotSourceRootLength + 1 + relativeLength + cExtensionLength;
    if (totalLength + 1 > bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer, aotSourceRoot, aotSourceRootLength);
    buffer[aotSourceRootLength] = ZR_SEPARATOR;
    memcpy(buffer + aotSourceRootLength + 1, relativePath, relativeLength);
    memcpy(buffer + aotSourceRootLength + 1 + relativeLength, extension, cExtensionLength);
    buffer[totalLength] = '\0';
    return ZR_TRUE;
}

SZrGlobalState *ZrCli_Project_CreateBareGlobal(void) {
    SZrCallbackGlobal callbacks = {0};
    return ZrCore_GlobalState_New(zr_cli_allocator, ZR_NULL, 0x5A525F434C495F42ULL, &callbacks);
}

SZrGlobalState *ZrCli_Project_CreateProjectGlobal(const TZrChar *projectPath) {
    return ZrCli_Project_CreateProjectGlobalWithAllocator(projectPath, ZR_NULL, ZR_NULL);
}

SZrGlobalState *ZrCli_Project_CreateProjectGlobalWithAllocator(const TZrChar *projectPath, FZrAllocator allocator, TZrPtr context) {
    size_t n = projectPath ? strlen(projectPath) : 0;
    if (n >= 3 && strcmp(projectPath + n - 3, ".zr") == 0)
        return ZrLibrary_CommonState_NewForSourceWithAllocator((TZrNativeString)projectPath, allocator, context);
    return ZrLibrary_CommonState_CommonGlobalState_NewWithAllocator((TZrNativeString)projectPath, allocator, context);
}

TZrBool ZrCli_Project_RegisterStandardModulesWithBootstrap(SZrGlobalState *global,
                                                           FZrCliProjectGlobalBootstrap bootstrap,
                                                           TZrPtr userData) {
    if (global == ZR_NULL || global->mainThreadState == ZR_NULL) {
        return ZR_FALSE;
    }

    global->scriptPreludeEnabled = ZR_TRUE;
    ZrParser_ToGlobalState_Register(global->mainThreadState);
    return ZrVmLibMath_Register(global) &&
           ZrVmLibSystem_Register(global) &&
#if defined(ZR_VM_HAS_NETWORK_MODULE)
           ZrVmLibNetwork_Register(global) &&
#endif
           ZrVmLibContainer_Register(global) &&
           ZrVmLibFfi_Register(global) &&
#if defined(ZR_VM_HAS_THREAD_MODULE)
           ZrVmThread_Register(global) &&
#endif
           ZrCore_TaskRuntime_RegisterBuiltins(global) &&
#if defined(ZR_CLI_HAS_HOST_MODULES)
           ZrCli_RegisterHostModules(global) &&
#endif
           (bootstrap == ZR_NULL || bootstrap(global, userData));
}

TZrBool ZrCli_Project_RegisterStandardModules(SZrGlobalState *global) {
    return ZrCli_Project_RegisterStandardModulesWithBootstrap(global, ZR_NULL, ZR_NULL);
}

TZrBool ZrCli_ProjectContext_FromGlobal(SZrCliProjectContext *context,
                                        SZrGlobalState *global,
                                        const TZrChar *projectPath) {
    SZrLibrary_Project *project;
    static const TZrChar manifestFileName[] = ".zr_cli_manifest";
    static const TZrChar comptimeCacheFileName[] = ".zr_comptime_cache";
    TZrSize binaryRootLength;
    TZrSize manifestNameLength;
    TZrSize manifestLength;

    if (context == ZR_NULL || global == ZR_NULL || global->userData == ZR_NULL || projectPath == ZR_NULL) {
        return ZR_FALSE;
    }

    project = (SZrLibrary_Project *) global->userData;
    if (project->directory == ZR_NULL || project->source == ZR_NULL || project->binary == ZR_NULL || project->entry == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(context, 0, sizeof(*context));
    /* 路径写入 context，项目配置仍借用 global；AOT 规则读取前不能销毁 global。 */
    context->libraryProject = project;
    snprintf(context->projectPath, sizeof(context->projectPath), "%s", projectPath);
    snprintf(context->projectRoot, sizeof(context->projectRoot), "%s", ZrCore_String_GetNativeString(project->directory));
    ZrLibrary_File_PathJoin(context->projectRoot, ZrCore_String_GetNativeString(project->source), context->sourceRoot);
    ZrLibrary_File_PathJoin(context->projectRoot, ZrCore_String_GetNativeString(project->binary), context->binaryRoot);
    if (!ZrCli_Project_NormalizeModuleName(ZrCore_String_GetNativeString(project->entry),
                                           context->entryModule,
                                           sizeof(context->entryModule))) {
        return ZR_FALSE;
    }
    binaryRootLength = strlen(context->binaryRoot);
    manifestNameLength = sizeof(manifestFileName) - 1;
    manifestLength = binaryRootLength + 1 + manifestNameLength;
    if (manifestLength + 1 > sizeof(context->manifestPath)) {
        return ZR_FALSE;
    }

    memcpy(context->manifestPath, context->binaryRoot, binaryRootLength);
    context->manifestPath[binaryRootLength] = ZR_SEPARATOR;
    memcpy(context->manifestPath + binaryRootLength + 1, manifestFileName, manifestNameLength);
    context->manifestPath[manifestLength] = '\0';
    ZrLibrary_File_PathJoin(
            context->binaryRoot, comptimeCacheFileName, context->comptimeCachePath);
    if (context->comptimeCachePath[0] == '\0') {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

TZrBool ZrCli_Project_NormalizeModuleName(const TZrChar *modulePath, TZrChar *buffer, TZrSize bufferSize) {
    return ZrLibrary_Project_NormalizeModuleKey(modulePath, buffer, bufferSize);
}

TZrBool ZrCli_Project_ResolveSourcePath(const SZrCliProjectContext *context,
                                        const TZrChar *moduleName,
                                        TZrChar *buffer,
                                        TZrSize bufferSize) {
    if (context == ZR_NULL) {
        return ZR_FALSE;
    }

    if (context->libraryProject && context->libraryProject->implicitSource)
        return ZrLibrary_Project_ResolveSourcePath(context->libraryProject, moduleName, buffer, bufferSize);
    if (moduleName != ZR_NULL && moduleName[0] == '$' && context->libraryProject != ZR_NULL &&
        ZrLibrary_Project_ResolveSourcePath(context->libraryProject, moduleName, buffer, bufferSize)) {
        return ZR_TRUE;
    }

    return zr_cli_resolve_output_path(context->sourceRoot,
                                      moduleName,
                                      ZR_VM_SOURCE_MODULE_FILE_EXTENSION,
                                      buffer,
                                      bufferSize);
}

TZrBool ZrCli_Project_ResolveBinaryPath(const SZrCliProjectContext *context,
                                        const TZrChar *moduleName,
                                        TZrChar *buffer,
                                        TZrSize bufferSize) {
    if (context == ZR_NULL) {
        return ZR_FALSE;
    }

    if (moduleName != ZR_NULL && moduleName[0] == '$' && context->libraryProject != ZR_NULL &&
        ZrLibrary_Project_ResolveBinaryPath(context->libraryProject, moduleName, buffer, bufferSize)) {
        return ZR_TRUE;
    }

    return zr_cli_resolve_output_path(context->binaryRoot,
                                      moduleName,
                                      ZR_VM_BINARY_MODULE_FILE_EXTENSION,
                                      buffer,
                                      bufferSize);
}

TZrBool ZrCli_Project_ResolveIntermediatePath(const SZrCliProjectContext *context,
                                              const TZrChar *moduleName,
                                              TZrChar *buffer,
                                              TZrSize bufferSize) {
    if (context == ZR_NULL) {
        return ZR_FALSE;
    }

    if (moduleName != ZR_NULL && moduleName[0] == '$' && context->libraryProject != ZR_NULL &&
        ZrLibrary_Project_ResolveIntermediatePath(context->libraryProject, moduleName, buffer, bufferSize)) {
        return ZR_TRUE;
    }

    return zr_cli_resolve_output_path(context->binaryRoot,
                                      moduleName,
                                      ZR_VM_INTERMEDIATE_MODULE_FILE_EXTENSION,
                                      buffer,
                                      bufferSize);
}

static TZrBool zr_cli_resolve_aot_path(const SZrCliProjectContext *context,
                                       const TZrChar *moduleName,
                                       const TZrChar *directory,
                                       const TZrChar *extension,
                                       TZrChar *buffer,
                                       TZrSize bufferSize) {
    TZrChar binaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (context == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_ResolveBinaryPath(context, moduleName, binaryPath, sizeof(binaryPath))) {
        return ZR_FALSE;
    }

    return zr_cli_resolve_aot_path_from_binary_path(binaryPath, moduleName, directory, extension, buffer, bufferSize);
}

TZrBool ZrCli_Project_ResolveAotCPath(const SZrCliProjectContext *context,
                                      const TZrChar *moduleName,
                                      TZrChar *buffer,
                                      TZrSize bufferSize) {
    return zr_cli_resolve_aot_path(context, moduleName, "aot_c", ".c", buffer, bufferSize);
}

TZrBool ZrCli_Project_ResolveAotObjectPath(const SZrCliProjectContext *context,
                                           const TZrChar *moduleName,
                                           TZrChar *buffer,
                                           TZrSize bufferSize) {
    return zr_cli_resolve_aot_path(context, moduleName, "aot_native", ".o", buffer, bufferSize);
}

TZrBool ZrCli_Project_ResolveAotLlvmPath(const SZrCliProjectContext *context,
                                         const TZrChar *moduleName,
                                         TZrChar *buffer,
                                         TZrSize bufferSize) {
    return zr_cli_resolve_aot_path(context, moduleName, "aot_llvm", ".ll", buffer, bufferSize);
}

TZrBool ZrCli_Project_ResolveAotCompactedMetadataPathFromAotCPath(const TZrChar *aotCPath,
                                                                  TZrChar *buffer,
                                                                  TZrSize bufferSize) {
    const TZrChar *lastSeparator = ZR_NULL;
    const TZrChar *lastDot = ZR_NULL;
    TZrSize prefixLength;
    TZrSize extensionLength = strlen(".zrp");
    TZrSize index;

    if (aotCPath == ZR_NULL || aotCPath[0] == '\0' || buffer == ZR_NULL || bufferSize == 0u) {
        return ZR_FALSE;
    }

    for (index = 0u; aotCPath[index] != '\0'; index++) {
        if (zr_cli_path_is_separator(aotCPath[index])) {
            lastSeparator = aotCPath + index;
            lastDot = ZR_NULL;
        } else if (aotCPath[index] == '.') {
            lastDot = aotCPath + index;
        }
    }

    prefixLength = lastDot != ZR_NULL
                           ? (TZrSize)(lastDot - aotCPath)
                           : (TZrSize)strlen(aotCPath);
    if (prefixLength == 0u || prefixLength + extensionLength + 1u > bufferSize) {
        return ZR_FALSE;
    }
    if (lastSeparator != ZR_NULL && lastDot == lastSeparator + 1) {
        return ZR_FALSE;
    }

    memcpy(buffer, aotCPath, prefixLength);
    memcpy(buffer + prefixLength, ".zrp", extensionLength);
    buffer[prefixLength + extensionLength] = '\0';
    return ZR_TRUE;
}

TZrBool ZrCli_Project_ResolveAotCompactedMetadataPath(const SZrCliProjectContext *context,
                                                      const TZrChar *moduleName,
                                                      TZrChar *buffer,
                                                      TZrSize bufferSize) {
    TZrChar aotCPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    /* TODO: 当前全仓仅有本定义与头文件声明；核对是否仍需公开模块键到
     * sidecar 的便捷入口，或由现有 AotCPath 转换链完全覆盖。 */
    if (!ZrCli_Project_ResolveAotCPath(context, moduleName, aotCPath, sizeof(aotCPath))) {
        return ZR_FALSE;
    }

    return ZrCli_Project_ResolveAotCompactedMetadataPathFromAotCPath(aotCPath, buffer, bufferSize);
}

TZrBool ZrCli_Project_OpenFileIo(SZrState *state, const TZrChar *path, TZrBool isBinary, SZrIo *io) {
    SZrLibrary_File_Reader *reader;

    if (state == ZR_NULL || state->global == ZR_NULL || path == ZR_NULL || io == ZR_NULL) {
        return ZR_FALSE;
    }

    reader = ZrLibrary_File_OpenRead(state->global, (TZrNativeString)path, isBinary);
    if (reader == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Io_Init(state, io, ZrLibrary_File_SourceReadImplementation, ZrLibrary_File_SourceCloseImplementation, reader);
    io->isBinary = isBinary;
    return ZR_TRUE;
}

TZrBool ZrCli_Project_EnsureParentDirectory(const TZrChar *filePath) {
    TZrChar working[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize startIndex = 0;
    TZrSize index;
    TZrSize length;

    if (filePath == ZR_NULL) {
        return ZR_FALSE;
    }

    snprintf(working, sizeof(working), "%s", filePath);
    zr_cli_normalize_separators(working);

    length = strlen(working);
    while (length > 0 && working[length - 1] != '/') {
        working[--length] = '\0';
    }

    if (length == 0) {
        return ZR_TRUE;
    }

    /* BUG: Windows UNC 路径如 \\server\share\out.zro 会从 /server 开始逐级 mkdir，
     * 不能正确保留共享根；项目位于网络共享时编译产物目录创建失败。 */
    if (length >= 3 && working[1] == ':' && working[2] == '/') {
        startIndex = 3;
    } else if (working[0] == '/') {
        startIndex = 1;
    }

    for (index = startIndex; working[index] != '\0'; index++) {
        if (working[index] != '/') {
            continue;
        }

        working[index] = '\0';
        if (working[0] != '\0' && !zr_cli_make_directory(working)) {
            return ZR_FALSE;
        }
        working[index] = '/';
    }

    return zr_cli_make_directory(working);
}

TZrBool ZrCli_Project_RemoveFileIfExists(const TZrChar *filePath) {
    if (filePath == ZR_NULL || filePath[0] == '\0') {
        return ZR_FALSE;
    }

    if (remove(filePath) == 0) {
        return ZR_TRUE;
    }

    return errno == ENOENT ? ZR_TRUE : ZR_FALSE;
}

TZrBool ZrCli_Project_ReadTextFile(const TZrChar *path, TZrChar **outBuffer, TZrSize *outLength) {
    FILE *file;
    TZrChar *buffer;
    long fileSize;
    TZrSize readSize;

    if (path == ZR_NULL || outBuffer == ZR_NULL || outLength == ZR_NULL) {
        return ZR_FALSE;
    }

    *outBuffer = ZR_NULL;
    *outLength = 0;
    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ZR_FALSE;
    }

    fileSize = ftell(file);
    if (fileSize < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ZR_FALSE;
    }

    buffer = (TZrChar *) malloc((TZrSize) fileSize + 1);
    if (buffer == ZR_NULL) {
        fclose(file);
        return ZR_FALSE;
    }

    readSize = (TZrSize) fread(buffer, 1, (TZrSize) fileSize, file);
    fclose(file);
    if (readSize != (TZrSize) fileSize) {
        free(buffer);
        return ZR_FALSE;
    }

    buffer[readSize] = '\0';
    *outBuffer = buffer;
    *outLength = readSize;
    return ZR_TRUE;
}

TZrUInt64 ZrCli_Project_StableHashBytes(const TZrByte *bytes, TZrSize length) {
    TZrUInt64 hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;

    if (bytes == ZR_NULL) {
        return 0;
    }

    for (TZrSize index = 0; index < length; index++) {
        hash ^= bytes[index];
        hash *= ZR_STABLE_HASH_FNV1A64_PRIME;
    }

    return hash;
}

void ZrCli_Project_HashToHex(TZrUInt64 hash, TZrChar *buffer, TZrSize bufferSize) {
    if (buffer == ZR_NULL || bufferSize == 0) {
        return;
    }

    snprintf(buffer, bufferSize, ZR_STABLE_HASH_HEX_PRINTF_FORMAT, (unsigned long long) hash);
}

void ZrCli_Project_StringList_Init(SZrCliStringList *list) {
    if (list == ZR_NULL) {
        return;
    }

    list->items = ZR_NULL;
    list->count = 0;
    list->capacity = 0;
}

void ZrCli_Project_StringList_Free(SZrCliStringList *list) {
    if (list == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < list->count; index++) {
        free(list->items[index]);
    }
    free(list->items);
    list->items = ZR_NULL;
    list->count = 0;
    list->capacity = 0;
}

TZrBool ZrCli_Project_StringList_AppendUnique(SZrCliStringList *list, const TZrChar *value) {
    TZrChar *copy;
    TZrChar **newItems;
    TZrSize newCapacity;

    if (list == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < list->count; index++) {
        if (strcmp(list->items[index], value) == 0) {
            return ZR_TRUE;
        }
    }

    if (list->count == list->capacity) {
        newCapacity = list->capacity == 0 ? ZR_CLI_SMALL_COLLECTION_INITIAL_CAPACITY
                                          : list->capacity * ZR_CLI_COLLECTION_GROWTH_FACTOR;
        newItems = (TZrChar **) realloc(list->items, newCapacity * sizeof(*newItems));
        if (newItems == ZR_NULL) {
            return ZR_FALSE;
        }
        list->items = newItems;
        list->capacity = newCapacity;
    }

    copy = zr_cli_strdup(value);
    if (copy == ZR_NULL) {
        return ZR_FALSE;
    }

    list->items[list->count++] = copy;
    return ZR_TRUE;
}

TZrBool ZrCli_Project_StringList_Equals(const SZrCliStringList *left, const SZrCliStringList *right) {
    if (left == ZR_NULL || right == ZR_NULL) {
        return left == right;
    }

    if (left->count != right->count) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < left->count; index++) {
        if (strcmp(left->items[index], right->items[index]) != 0) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCli_Project_StringList_Copy(SZrCliStringList *destination, const SZrCliStringList *source) {
    if (destination == ZR_NULL || source == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCli_Project_StringList_Init(destination);
    for (TZrSize index = 0; index < source->count; index++) {
        if (!ZrCli_Project_StringList_AppendUnique(destination, source->items[index])) {
            ZrCli_Project_StringList_Free(destination);
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

void ZrCli_Project_Manifest_Init(SZrCliIncrementalManifest *manifest) {
    if (manifest == ZR_NULL) {
        return;
    }

    manifest->version = ZR_CLI_MANIFEST_FORMAT_VERSION;
    manifest->strictTyping = ZR_FALSE;
    manifest->entries = ZR_NULL;
    manifest->count = 0;
    manifest->capacity = 0;
}

void ZrCli_Project_Manifest_Free(SZrCliIncrementalManifest *manifest) {
    if (manifest == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < manifest->count; index++) {
        ZrCli_Project_StringList_Free(&manifest->entries[index].imports);
    }
    free(manifest->entries);
    manifest->entries = ZR_NULL;
    manifest->count = 0;
    manifest->capacity = 0;
    manifest->version = ZR_CLI_MANIFEST_FORMAT_VERSION;
}

TZrBool ZrCli_Project_LoadManifest(const SZrCliProjectContext *context, SZrCliIncrementalManifest *manifest) {
    TZrChar *content = ZR_NULL;
    TZrSize length = 0;
    TZrChar *cursor;
    TZrChar *line;
    SZrCliManifestEntry *current = ZR_NULL;
    const TZrChar *value = ZR_NULL;

    if (context == ZR_NULL || manifest == ZR_NULL) {
        return ZR_FALSE;
    }

    /* 首次增量构建无旧清单是正常情况；存在却损坏的清单则交由编译入口报错。 */
    ZrCli_Project_Manifest_Init(manifest);
    if (ZrLibrary_File_Exist((TZrNativeString)context->manifestPath) != ZR_LIBRARY_FILE_IS_FILE) {
        return ZR_TRUE;
    }

    if (!ZrCli_Project_ReadTextFile(context->manifestPath, &content, &length)) {
        return ZR_FALSE;
    }

    cursor = content;
    line = zr_cli_next_line(&cursor);
    if (line == ZR_NULL ||
        (strcmp(line, "zr_cli_manifest_v1") != 0 &&
         strcmp(line, "zr_cli_manifest_v2") != 0 &&
         strcmp(line, "zr_cli_manifest_v3") != 0 &&
         strcmp(line, "zr_cli_manifest_v4") != 0)) {
        free(content);
        ZrCli_Project_Manifest_Free(manifest);
        return ZR_FALSE;
    }
    manifest->strictTyping = !strcmp(line, "zr_cli_manifest_v4");
    manifest->version = manifest->strictTyping ? 4u : strcmp(line, "zr_cli_manifest_v3") == 0 ? 3U :
                        (strcmp(line, "zr_cli_manifest_v2") == 0 ? 2U : 1U);

    while ((line = zr_cli_next_line(&cursor)) != ZR_NULL) {
        if (line[0] == '\0') {
            continue;
        }

        if (strncmp(line, "module ", 7) == 0) {
            SZrCliManifestEntry entry;
            memset(&entry, 0, sizeof(entry));
            ZrCli_Project_StringList_Init(&entry.imports);
            snprintf(entry.moduleName, sizeof(entry.moduleName), "%s", line + 7);
            if (!zr_cli_append_manifest_entry(manifest, &entry)) {
                ZrCli_Project_StringList_Free(&entry.imports);
                free(content);
                ZrCli_Project_Manifest_Free(manifest);
                return ZR_FALSE;
            }
            current = &manifest->entries[manifest->count - 1];
            continue;
        }

        if (strcmp(line, "end") == 0) {
            current = ZR_NULL;
            continue;
        }

        if (current == ZR_NULL) {
            free(content);
            ZrCli_Project_Manifest_Free(manifest);
            return ZR_FALSE;
        }

        if (zr_cli_manifest_match_key(line, "hash", &value)) {
            snprintf(current->sourceHash, sizeof(current->sourceHash), "%s", value);
        } else if (zr_cli_manifest_match_key(line, "zro_hash", &value)) {
            snprintf(current->zroHash, sizeof(current->zroHash), "%s", value);
        } else if (zr_cli_manifest_match_key(line, "zro", &value)) {
            snprintf(current->zroPath, sizeof(current->zroPath), "%s", value);
        } else if (zr_cli_manifest_match_key(line, "zri", &value)) {
            snprintf(current->zriPath, sizeof(current->zriPath), "%s", value);
        } else if (zr_cli_manifest_match_key(line, "aot_c", &value)) {
            snprintf(current->aotCPath, sizeof(current->aotCPath), "%s", value);
        } else if (zr_cli_manifest_match_key(line, "import", &value)) {
            if (!ZrCli_Project_StringList_AppendUnique(&current->imports, value)) {
                free(content);
                ZrCli_Project_Manifest_Free(manifest);
                return ZR_FALSE;
            }
        } else if (zr_cli_manifest_match_key(line, "imports", &value)) {
            continue;
        } else {
            free(content);
            ZrCli_Project_Manifest_Free(manifest);
            return ZR_FALSE;
        }
    }

    free(content);
    return current == ZR_NULL;
}

TZrBool ZrCli_Project_SaveManifest(const SZrCliProjectContext *context, const SZrCliIncrementalManifest *manifest) {
    FILE *file;

    if (context == ZR_NULL || manifest == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_EnsureParentDirectory(context->manifestPath)) {
        return ZR_FALSE;
    }

    ZrAtomicFile output;
    file = ZrAtomicFile_Open(&output, context->manifestPath);
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    fprintf(file, "zr_cli_manifest_v%u\n", context->libraryProject && context->libraryProject->strictTyping ? 4u : (unsigned)ZR_CLI_MANIFEST_FORMAT_VERSION);
    for (TZrSize index = 0; index < manifest->count; index++) {
        const SZrCliManifestEntry *entry = &manifest->entries[index];

        fprintf(file, "module %s\n", entry->moduleName);
        fprintf(file, "hash %s\n", entry->sourceHash);
        fprintf(file, "zro_hash %s\n", entry->zroHash);
        fprintf(file, "zro %s\n", entry->zroPath);
        fprintf(file, "zri %s\n", entry->zriPath);
        fprintf(file, "aot_c %s\n", entry->aotCPath);
        fprintf(file, "imports %llu\n", (unsigned long long) entry->imports.count);
        for (TZrSize importIndex = 0; importIndex < entry->imports.count; importIndex++) {
            fprintf(file, "import %s\n", entry->imports.items[importIndex]);
        }
        fprintf(file, "end\n");
    }

    return ZrAtomicFile_Finish(&output, 1);
}

SZrCliManifestEntry *ZrCli_Project_FindManifestEntry(SZrCliIncrementalManifest *manifest, const TZrChar *moduleName) {
    /* TODO: 当前增量编译只调用只读版本；核对可写查找是否仍有实际调用方。 */
    if (manifest == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < manifest->count; index++) {
        if (strcmp(manifest->entries[index].moduleName, moduleName) == 0) {
            return &manifest->entries[index];
        }
    }

    return ZR_NULL;
}

const SZrCliManifestEntry *ZrCli_Project_FindManifestEntryConst(const SZrCliIncrementalManifest *manifest,
                                                                const TZrChar *moduleName) {
    if (manifest == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < manifest->count; index++) {
        if (strcmp(manifest->entries[index].moduleName, moduleName) == 0) {
            return &manifest->entries[index];
        }
    }

    return ZR_NULL;
}
