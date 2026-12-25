#include "module/lsp_host_catalog.h"
#include "module/lsp_module_metadata.h"
#include "module/lsp_compile_tool_projection.h"
#include "features/lsp_virtual_documents.h"

#include "zr_vm_library/file.h"
#include "zr_vm_library/native_registry.h"
#include "module_init_analysis.h"

#include <ctype.h>
#include <string.h>

/* 项目名与编译器原型名保存在 VM 字符串中；这里借用其文本用于注册表键和路径映射。 */
static const TZrChar *module_metadata_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }

    return ZrCore_String_GetNativeString(value);
}

/* 将逻辑模块键化为 binary 目录下的相对路径；导入来源只在此去掉源码/对象后缀。 */
static TZrBool module_metadata_normalize_module_key(const TZrChar *modulePath,
                                                    TZrChar *buffer,
                                                    TZrSize bufferSize) {
    TZrSize length;
    TZrSize writeIndex = 0;

    if (modulePath == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    length = strlen(modulePath);
    while (length > 0 && (modulePath[length - 1] == '/' || modulePath[length - 1] == '\\')) {
        length--;
    }

    if (length >= 4 && memcmp(modulePath + length - 4, ".zro", 4) == 0) {
        length -= 4;
    } else if (length >= 3 && memcmp(modulePath + length - 3, ".zr", 3) == 0) {
        length -= 3;
    }

    while (length > 0 && (*modulePath == '/' || *modulePath == '\\')) {
        modulePath++;
        length--;
    }

    if (length == 0) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < length && writeIndex + 1 < bufferSize; index++) {
        TZrChar current = modulePath[index];
        buffer[writeIndex++] = current == '\\' ? '/' : current;
    }

    buffer[writeIndex] = '\0';
    return writeIndex > 0;
}

/* 把规范化模块键映射到项目 binary 根下的指定格式文件，供存在性检查和导航共用。 */
static TZrBool module_metadata_resolve_module_file_path(const TZrChar *rootText,
                                                        const TZrChar *moduleName,
                                                        const TZrChar *extension,
                                                        TZrChar *buffer,
                                                        TZrSize bufferSize) {
    TZrChar normalizedModule[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar relativePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize writeIndex = 0;

    if (rootText == ZR_NULL || moduleName == ZR_NULL || extension == ZR_NULL || buffer == ZR_NULL || bufferSize == 0 ||
        !module_metadata_normalize_module_key(moduleName, normalizedModule, sizeof(normalizedModule))) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; normalizedModule[index] != '\0' && writeIndex + 1 < sizeof(relativePath); index++) {
        relativePath[writeIndex++] = normalizedModule[index] == '/' ? ZR_SEPARATOR : normalizedModule[index];
    }

    if (writeIndex + strlen(extension) + 1 >= sizeof(relativePath)) {
        return ZR_FALSE;
    }

    memcpy(relativePath + writeIndex, extension, strlen(extension) + 1);
    ZrLibrary_File_PathJoin(rootText, relativePath, buffer);
    return buffer[0] != '\0';
}

/* 项目索引的 directory 与 binary 配置决定元数据查找根，避免按工作目录猜测。 */
static TZrBool module_metadata_project_binary_root(SZrLspProjectIndex *projectIndex,
                                                   TZrChar *buffer,
                                                   TZrSize bufferSize) {
    const TZrChar *projectDirectory;
    const TZrChar *projectBinary;

    if (buffer != ZR_NULL && bufferSize > 0) {
        buffer[0] = '\0';
    }

    if (projectIndex == ZR_NULL || projectIndex->project == ZR_NULL || projectIndex->project->directory == ZR_NULL ||
        projectIndex->project->binary == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    projectDirectory = module_metadata_string_text(projectIndex->project->directory);
    projectBinary = module_metadata_string_text(projectIndex->project->binary);
    if (projectDirectory == ZR_NULL || projectBinary == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrLibrary_File_PathJoin(projectDirectory, projectBinary, buffer);
    return buffer[0] != '\0';
}

/* 导入决议只将真实存在的 .zro 文件算作二进制来源；返回本机路径供后续读取。 */
static TZrBool module_metadata_resolve_existing_project_binary_path(SZrLspProjectIndex *projectIndex,
                                                                    const TZrChar *moduleName,
                                                                    const TZrChar *extension,
                                                                    TZrChar *buffer,
                                                                    TZrSize bufferSize) {
    TZrChar binaryRoot[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (buffer != ZR_NULL && bufferSize > 0) {
        buffer[0] = '\0';
    }

    if (moduleName == ZR_NULL || extension == ZR_NULL ||
        !module_metadata_project_binary_root(projectIndex, binaryRoot, sizeof(binaryRoot)) ||
        !module_metadata_resolve_module_file_path(binaryRoot, moduleName, extension, buffer, bufferSize)) {
        return ZR_FALSE;
    }

    return ZrLibrary_File_Exist(buffer) == ZR_LIBRARY_FILE_IS_FILE;
}

/* 把本机文件路径投影为 LSP 导航 URI；字符串由 VM GC 持有。 */
static SZrString *module_metadata_create_file_uri_from_native_path(SZrState *state, const TZrChar *path) {
    TZrChar buffer[ZR_LIBRARY_MAX_PATH_LENGTH * 2];
    TZrSize pathLength;
    TZrSize writeIndex = 0;

    if (state == ZR_NULL || path == ZR_NULL) {
        return ZR_NULL;
    }

    pathLength = strlen(path);
    if (pathLength + 16 >= sizeof(buffer)) {
        return ZR_NULL;
    }

#ifdef ZR_VM_PLATFORM_IS_WIN
    memcpy(buffer, "file:///", 8);
    writeIndex = 8;
#else
    memcpy(buffer, "file://", 7);
    writeIndex = 7;
#endif

    /* BUG: 这里只替换路径分隔符，未对 #、?、% 等路径字节百分号编码。
     * 合法项目路径含 # 时生成的 file URI 会被 LspUri_FileToNativePath 拒绝，
     * 使二进制定义与插件文件导航失效；应复用 LspUri_FromNativePath。 */
    for (TZrSize index = 0; index < pathLength && writeIndex + 1 < sizeof(buffer); index++) {
        TZrChar ch = path[index] == '\\' ? '/' : path[index];

#ifdef ZR_VM_PLATFORM_IS_WIN
        if (index == 0 && pathLength >= 2 && isalpha((unsigned char)ch) && path[1] == ':') {
            ch = (TZrChar)toupper((unsigned char)ch);
        }
#endif

        buffer[writeIndex++] = ch;
    }

    buffer[writeIndex] = '\0';
    return ZrCore_String_Create(state, buffer, writeIndex);
}

/* 原生描述符解析需要项目索引才能优先装载本项目插件；公开无项目入口只查全局来源。 */
static const ZrLibModuleDescriptor *module_metadata_resolve_native_module_descriptor_internal(
    SZrState *state,
    SZrLspProjectIndex *projectIndex,
    const TZrChar *moduleName,
    EZrLspImportedModuleSourceKind *outSourceKind);

/* 已注册插件的 sourcePath 是物理导航目标；先按项目刷新注册表再读其来源。 */
static TZrBool module_metadata_resolve_descriptor_plugin_file_uri(SZrState *state,
                                                                  SZrLspProjectIndex *projectIndex,
                                                                  const TZrChar *moduleName,
                                                                  SZrString **outUri) {
    EZrLspImportedModuleSourceKind sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;
    ZrLibRegisteredModuleInfo moduleInfo;

    if (outUri != ZR_NULL) {
        *outUri = ZR_NULL;
    }
    if (state == ZR_NULL || state->global == ZR_NULL || moduleName == ZR_NULL || outUri == ZR_NULL) {
        return ZR_FALSE;
    }

    if (module_metadata_resolve_native_module_descriptor_internal(state, projectIndex, moduleName, &sourceKind) == ZR_NULL ||
        sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN) {
        return ZR_FALSE;
    }

    memset(&moduleInfo, 0, sizeof(moduleInfo));
    if (!ZrLibrary_NativeRegistry_GetModuleInfo(state->global, moduleName, &moduleInfo) ||
        moduleInfo.sourcePath == ZR_NULL ||
        moduleInfo.sourcePath[0] == '\0' ||
        !(moduleInfo.registrationKind == ZR_LIB_NATIVE_MODULE_REGISTRATION_KIND_DESCRIPTOR_PLUGIN ||
          moduleInfo.isDescriptorPlugin)) {
        return ZR_FALSE;
    }

    *outUri = module_metadata_create_file_uri_from_native_path(state, moduleInfo.sourcePath);
    return *outUri != ZR_NULL;
}

/* 类型查询剥离限定模块名与泛型/数组后缀，再与描述符中的基本类型名对齐。 */
static const ZrLibTypeDescriptor *module_metadata_find_type_descriptor_in_module(const ZrLibModuleDescriptor *module,
                                                                                 const TZrChar *typeName) {
    const TZrChar *start;
    const TZrChar *end;
    const TZrChar *cursor;
    TZrChar baseName[ZR_LSP_TYPE_BUFFER_LENGTH];
    TZrSize length;

    if (module == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    start = typeName;
    end = typeName + strlen(typeName);
    for (cursor = typeName; *cursor != '\0'; cursor++) {
        if (*cursor == '<' || *cursor == '[') {
            end = cursor;
            break;
        }
    }

    for (cursor = end; cursor > start; cursor--) {
        if (cursor[-1] == '.') {
            start = cursor;
            break;
        }
    }

    length = (TZrSize)(end - start);
    if (length == 0 || length >= sizeof(baseName)) {
        return ZR_NULL;
    }

    memcpy(baseName, start, length);
    baseName[length] = '\0';
    for (TZrSize index = 0; index < module->typeCount; index++) {
        const ZrLibTypeDescriptor *typeDescriptor = &module->types[index];
        if (typeDescriptor->name != ZR_NULL && strcmp(typeDescriptor->name, baseName) == 0) {
            return typeDescriptor;
        }
    }

    return ZR_NULL;
}

/* 注册表承担已加载模块的缓存和生命周期；返回描述符不转移所有权。 */
static const ZrLibModuleDescriptor *module_metadata_find_registered_native_module(SZrState *state,
                                                                                  const TZrChar *moduleName,
                                                                                  EZrLspImportedModuleSourceKind *outSourceKind) {
    ZrLibRegisteredModuleInfo moduleInfo;
    const ZrLibModuleDescriptor *descriptor;

    if (outSourceKind != ZR_NULL) {
        *outSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;
    }
    if (state == ZR_NULL || state->global == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    memset(&moduleInfo, 0, sizeof(moduleInfo));
    if (ZrLibrary_NativeRegistry_GetModuleInfo(state->global, moduleName, &moduleInfo)) {
        if (outSourceKind != ZR_NULL) {
            *outSourceKind =
                moduleInfo.registrationKind == ZR_LIB_NATIVE_MODULE_REGISTRATION_KIND_DESCRIPTOR_PLUGIN ||
                        moduleInfo.isDescriptorPlugin
                    ? ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN
                    : ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_BUILTIN;
        }
        return moduleInfo.descriptor;
    }

    descriptor = ZrLibrary_NativeRegistry_FindModule(state->global, moduleName);
    if (descriptor != ZR_NULL && outSourceKind != ZR_NULL) {
        *outSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_BUILTIN;
    }
    return descriptor;
}

/* 导入发生在具体项目时，先尝试将 native 目录的同名插件装入注册表。 */
static TZrBool module_metadata_try_load_project_native_plugin(SZrState *state,
                                                              SZrLspProjectIndex *projectIndex,
                                                              const TZrChar *moduleName) {
    const TZrChar *projectDirectory;

    if (state == ZR_NULL || projectIndex == ZR_NULL || projectIndex->project == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    projectDirectory = module_metadata_string_text(projectIndex->project->directory);
    if (projectDirectory == ZR_NULL || projectDirectory[0] == '\0') {
        return ZR_FALSE;
    }

    return ZrLibrary_NativeRegistry_EnsureProjectDescriptorPlugin(state, projectDirectory, moduleName);
}

/* 链式导入按父模块的 link 表解析子名；上层可据此导航 plugin.console 等链接。 */
static const ZrLibModuleDescriptor *module_metadata_try_resolve_via_parent_module_links(
    SZrState *state,
    SZrLspProjectIndex *projectIndex,
    const TZrChar *moduleName,
    EZrLspImportedModuleSourceKind *outSourceKind) {
    const TZrChar *lastDot;
    TZrChar parentName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize parentLen;
    const TZrChar *childSegment;
    const ZrLibModuleDescriptor *parentDescriptor;
    TZrSize linkIndex;

    if (state == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    lastDot = strrchr(moduleName, '.');
    if (lastDot == ZR_NULL || lastDot == moduleName) {
        return ZR_NULL;
    }

    parentLen = (TZrSize)(lastDot - moduleName);
    if (parentLen == 0 || parentLen + 1 >= sizeof(parentName)) {
        return ZR_NULL;
    }

    memcpy(parentName, moduleName, parentLen);
    parentName[parentLen] = '\0';
    childSegment = lastDot + 1;
    if (childSegment[0] == '\0') {
        return ZR_NULL;
    }

    if (projectIndex != ZR_NULL) {
        module_metadata_try_load_project_native_plugin(state, projectIndex, parentName);
    }

    parentDescriptor = module_metadata_find_registered_native_module(state, parentName, outSourceKind);
    if (parentDescriptor == ZR_NULL) {
        parentDescriptor =
            module_metadata_try_resolve_via_parent_module_links(state, projectIndex, parentName, outSourceKind);
    }

    if (parentDescriptor == ZR_NULL || parentDescriptor->moduleLinks == ZR_NULL ||
        parentDescriptor->moduleLinkCount == 0) {
        return ZR_NULL;
    }

    for (linkIndex = 0; linkIndex < parentDescriptor->moduleLinkCount; linkIndex++) {
        const ZrLibModuleLinkDescriptor *link = &parentDescriptor->moduleLinks[linkIndex];

        if (link->moduleName != ZR_NULL && strcmp(link->moduleName, moduleName) == 0) {
            return module_metadata_find_registered_native_module(state, link->moduleName, outSourceKind);
        }

        if (link->name != ZR_NULL && strcmp(link->name, childSegment) == 0 && link->moduleName != ZR_NULL) {
            return module_metadata_find_registered_native_module(state, link->moduleName, outSourceKind);
        }
    }

    return ZR_NULL;
}

/* CompileTool 静态投影优先，其后才加载项目插件并检索注册表或父模块链接。 */
static const ZrLibModuleDescriptor *module_metadata_resolve_native_module_descriptor_internal(
    SZrState *state,
    SZrLspProjectIndex *projectIndex,
    const TZrChar *moduleName,
    EZrLspImportedModuleSourceKind *outSourceKind) {
    const ZrLibModuleDescriptor *descriptor;

    descriptor = ZrLanguageServer_LspCompileToolProjection_FindModule(moduleName);
    if (descriptor != ZR_NULL) {
        if (outSourceKind != ZR_NULL) {
            *outSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_COMPILE_TOOL;
        }
        return descriptor;
    }

    if (projectIndex != ZR_NULL) {
        descriptor = ZrLspHostCatalog_Find(projectIndex->hostCatalog, moduleName);
        if (descriptor) {
            if (outSourceKind) *outSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN;
            return descriptor;
        }
        module_metadata_try_load_project_native_plugin(state, projectIndex, moduleName);
    }

    descriptor = module_metadata_find_registered_native_module(state, moduleName, outSourceKind);
    if (descriptor != ZR_NULL) {
        return descriptor;
    }

    descriptor = module_metadata_try_resolve_via_parent_module_links(state, projectIndex, moduleName, outSourceKind);
    if (descriptor != ZR_NULL) {
        return descriptor;
    }

    return ZR_NULL;
}

/* 编译器类型原型来自当前 analyzer 快照；LSP 只借用，供模块与成员补全查询。 */
const SZrTypePrototypeInfo *ZrLanguageServer_LspModuleMetadata_FindTypePrototype(SZrSemanticAnalyzer *analyzer,
                                                                                 const TZrChar *typeName) {
    if (analyzer == ZR_NULL || analyzer->compilerState == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < analyzer->compilerState->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *prototype =
            (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&analyzer->compilerState->typePrototypes, index);
        const TZrChar *prototypeName;

        if (prototype == ZR_NULL || prototype->name == ZR_NULL) {
            continue;
        }

        prototypeName = module_metadata_string_text(prototype->name);
        if (prototypeName != ZR_NULL && strcmp(prototypeName, typeName) == 0) {
            return prototype;
        }
    }

    return ZR_NULL;
}

/* 模块名也作为编译器原型名使用；导入成员优先读取已有类型事实。 */
const SZrTypePrototypeInfo *ZrLanguageServer_LspModuleMetadata_FindModulePrototype(SZrSemanticAnalyzer *analyzer,
                                                                                   SZrString *moduleName) {
    return ZrLanguageServer_LspModuleMetadata_FindTypePrototype(analyzer,
                                                                module_metadata_string_text(moduleName));
}

/* 只以磁盘上现存的项目 .zro 判定二进制来源；调用方可选择取得本机路径。 */
TZrBool ZrLanguageServer_LspModuleMetadata_ProjectHasBinaryModule(SZrLspProjectIndex *projectIndex,
                                                                  const TZrChar *moduleName,
                                                                  TZrChar *buffer,
                                                                  TZrSize bufferSize) {
    TZrChar binaryModulePath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (buffer != ZR_NULL && bufferSize > 0) {
        buffer[0] = '\0';
    }

    if (projectIndex == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (module_metadata_resolve_existing_project_binary_path(projectIndex,
                                                             moduleName,
                                                             ZR_VM_BINARY_MODULE_FILE_EXTENSION,
                                                             binaryModulePath,
                                                             sizeof(binaryModulePath))) {
        if (buffer != ZR_NULL && bufferSize > 0) {
            snprintf(buffer, bufferSize, "%s", binaryModulePath);
        }
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 导入判定先记录项目源码/FFI 包装，再查二进制文件和原生描述符；
 * 多种事实可并存，sourceKind 表示供导航显示的优先来源。 */
TZrBool ZrLanguageServer_LspModuleMetadata_ResolveImportedModule(SZrState *state,
                                                                 SZrSemanticAnalyzer *analyzer,
                                                                 SZrLspProjectIndex *projectIndex,
                                                                 SZrString *moduleName,
                                                                 SZrLspResolvedImportedModule *outResolved) {
    const TZrChar *moduleText;

    if (outResolved == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(outResolved, 0, sizeof(*outResolved));
    outResolved->moduleName = moduleName;
    outResolved->projectIndex = projectIndex;
    outResolved->modulePrototype = ZrLanguageServer_LspModuleMetadata_FindModulePrototype(analyzer, moduleName);
    outResolved->sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;

    if (projectIndex != ZR_NULL) {
        outResolved->sourceRecord = ZrLanguageServer_LspProject_FindRecordByModuleName(projectIndex, moduleName);
        if (outResolved->sourceRecord != ZR_NULL) {
            outResolved->sourceKind = outResolved->sourceRecord->isFfiWrapperSource
                                          ? ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER
                                          : ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE;
        }
    }

    moduleText = module_metadata_string_text(moduleName);
    if (outResolved->sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED &&
        ZrLanguageServer_LspModuleMetadata_ProjectHasBinaryModule(projectIndex, moduleText, ZR_NULL, 0)) {
        outResolved->sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA;
    }

    /* TODO: 即使 sourceKind 已选项目源码或二进制，仍会从全局注册表填充
     * nativeDescriptor；MetadataProvider 随后无条件查原生成员。需用同名源码与
     * 已注册插件的缺失成员反例，确认是否可能混入原生签名。 */
    if (moduleText != ZR_NULL) {
        EZrLspImportedModuleSourceKind nativeSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;
        outResolved->nativeDescriptor =
            module_metadata_resolve_native_module_descriptor_internal(state,
                                                                      outResolved->sourceKind ==
                                                                              ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED
                                                                          ? projectIndex
                                                                          : ZR_NULL,
                                                                      moduleText,
                                                                      &nativeSourceKind);
        if (outResolved->nativeDescriptor != ZR_NULL &&
            outResolved->sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED) {
            outResolved->sourceKind = nativeSourceKind;
        }
    }

    return outResolved->sourceRecord != ZR_NULL ||
           outResolved->modulePrototype != ZR_NULL ||
           outResolved->nativeDescriptor != ZR_NULL ||
           outResolved->sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA;
}

/* 无项目上下文的查询用于内建模块和已注册描述符；结果由静态表、注册表或项目 catalog 持有。 */
const ZrLibModuleDescriptor *ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(SZrState *state,
                                                                                               SZrLspProjectIndex *projectIndex,
                                                                                               const TZrChar *moduleName,
                                                                                               EZrLspImportedModuleSourceKind *outSourceKind) {
    const ZrLibModuleDescriptor *host =
            projectIndex != ZR_NULL ? ZrLspHostCatalog_Find(projectIndex->hostCatalog, moduleName) : ZR_NULL;

    if (host != ZR_NULL) {
        if (outSourceKind != ZR_NULL) {
            *outSourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN;
        }
        return host;
    }
    return module_metadata_resolve_native_module_descriptor_internal(state, ZR_NULL, moduleName, outSourceKind);
}

/* 限定类型优先找指定模块；无命中时扫描注册表供缺少导入上下文的查询回退。 */
const ZrLibTypeDescriptor *ZrLanguageServer_LspModuleMetadata_FindNativeTypeDescriptor(SZrState *state,
                                                                                       SZrLspProjectIndex *projectIndex,
                                                                                       const TZrChar *typeName,
                                                                                       const ZrLibModuleDescriptor **outModule) {
    const ZrLibModuleDescriptor *module;
    const ZrLibTypeDescriptor *typeDescriptor;
    const TZrChar *lastDot;
    TZrChar moduleName[ZR_LSP_TYPE_BUFFER_LENGTH];

    if (outModule != ZR_NULL) {
        *outModule = ZR_NULL;
    }
    if (state == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    /* TODO: 若上层传入 pkg.Box<other.Arg> 这类类型文本，最后一个点落在泛型实参内，
     * 限定模块名会解析错误并退回全局同名类型。核实调用方输入格式，并用两个模块
     * 含同名 Box 的用例检查是否会返回错误模块。 */
    lastDot = strrchr(typeName, '.');
    if (lastDot != ZR_NULL && lastDot != typeName) {
        TZrSize moduleLength = (TZrSize)(lastDot - typeName);
        if (moduleLength > 0 && moduleLength < sizeof(moduleName)) {
            memcpy(moduleName, typeName, moduleLength);
            moduleName[moduleLength] = '\0';
            module = ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleDescriptor(
                    state, projectIndex, moduleName, ZR_NULL);
            typeDescriptor = module_metadata_find_type_descriptor_in_module(module, typeName);
            if (typeDescriptor != ZR_NULL) {
                if (outModule != ZR_NULL) {
                    *outModule = module;
                }
                return typeDescriptor;
            }
        }
    }

    for (TZrSize index = 0; projectIndex != ZR_NULL &&
                            (module = ZrLspHostCatalog_At(projectIndex->hostCatalog, index)) != ZR_NULL; index++) {
        typeDescriptor = module_metadata_find_type_descriptor_in_module(module, typeName);
        if (typeDescriptor != ZR_NULL) {
            if (outModule != ZR_NULL) {
                *outModule = module;
            }
            return typeDescriptor;
        }
    }

    for (TZrSize index = 0; index < ZrLibrary_NativeRegistry_GetModuleCount(state->global); index++) {
        ZrLibRegisteredModuleInfo moduleInfo;

        memset(&moduleInfo, 0, sizeof(moduleInfo));
        if (!ZrLibrary_NativeRegistry_GetModuleInfoAt(state->global, index, &moduleInfo)) {
            continue;
        }

        module = moduleInfo.descriptor;
        typeDescriptor = module_metadata_find_type_descriptor_in_module(module, typeName);
        if (typeDescriptor != ZR_NULL) {
            if (outModule != ZR_NULL) {
                *outModule = module;
            }
            return typeDescriptor;
        }
    }

    return ZR_NULL;
}

/* 每次读取独立打开项目 .zro，解析成功后的 SZrIoSource 由调用方释放；
 * 文件 reader 在返回前关闭，与元数据树的生命周期分离。 */
TZrBool ZrLanguageServer_LspModuleMetadata_LoadBinaryModuleSource(SZrState *state,
                                                                  SZrLspProjectIndex *projectIndex,
                                                                  SZrString *moduleName,
                                                                  SZrIoSource **outSource) {
    TZrChar binaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrLibrary_File_Reader *reader = ZR_NULL;
    SZrIo io;
    TZrBool loaded = ZR_FALSE;

    if (outSource != ZR_NULL) {
        *outSource = ZR_NULL;
    }

    /* TODO: ProjectHasBinaryModule 当前总按 .zro 扩展名构造路径，下面的 .zri
     * 拒绝分支在正常路径不可达。核查是否仍有外部生成路径或旧调用需防护。 */
    if (state == ZR_NULL || projectIndex == ZR_NULL || moduleName == ZR_NULL || outSource == ZR_NULL ||
        !ZrLanguageServer_LspModuleMetadata_ProjectHasBinaryModule(projectIndex,
                                                                  module_metadata_string_text(moduleName),
                                                                  binaryPath,
                                                                  sizeof(binaryPath)) ||
        (strlen(binaryPath) >= 4 &&
         strcmp(binaryPath + strlen(binaryPath) - 4, ZR_VM_INTERMEDIATE_MODULE_FILE_EXTENSION) == 0)) {
        return ZR_FALSE;
    }

    reader = ZrLibrary_File_OpenRead(state->global, (TZrNativeString)binaryPath, ZR_TRUE);
    if (reader == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Io_Init(state, &io, ZrLibrary_File_SourceReadImplementation, ZrLibrary_File_SourceCloseImplementation, reader);
    io.isBinary = ZR_TRUE;
    loaded = ZrParser_ModuleInitAnalysis_TryLoadBinaryMetadataSourceFromIo(state, &io, outSource);
    if (io.close != ZR_NULL) {
        io.close(state, io.customData);
    }

    return loaded;
}

/* 与 parser 的二进制读取入口配对，避免把元数据树误交给 VM GC 处理。 */
void ZrLanguageServer_LspModuleMetadata_FreeBinaryModuleSource(SZrGlobalState *global, SZrIoSource *source) {
    ZrParser_ModuleInitAnalysis_FreeBinaryMetadataSource(global, source);
}

/* 从 .zro 的 typed export 表按成员名定位定义事实；结果借用临时源树。 */
static const SZrIoFunctionTypedExportSymbol *module_metadata_find_binary_export_symbol(
    const SZrIoFunction *entryFunction,
    SZrString *memberName) {
    if (entryFunction == ZR_NULL || memberName == ZR_NULL || entryFunction->typedExportedSymbols == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < entryFunction->typedExportedSymbolsLength; index++) {
        const SZrIoFunctionTypedExportSymbol *symbol = &entryFunction->typedExportedSymbols[index];
        if (symbol->name != ZR_NULL && ZrLanguageServer_Lsp_StringsEqual(symbol->name, memberName)) {
            return symbol;
        }
    }

    return ZR_NULL;
}

/* typed export 若只有列号而没有行号，定义范围至少映射到首行。 */
static TZrInt32 module_metadata_binary_export_normalize_line(TZrUInt32 line, TZrUInt32 column) {
    if (line > 0) {
        return (TZrInt32)line;
    }

    return column > 0 ? 1 : 0;
}

/* 在导航前把 typed export 的一基源码坐标验证并绑定物理二进制 URI。 */
static TZrBool module_metadata_binary_export_symbol_try_range(SZrString *uri,
                                                              const SZrIoFunctionTypedExportSymbol *symbol,
                                                              SZrFileRange *outRange) {
    SZrFilePosition start;
    SZrFilePosition end;
    TZrInt32 startLine;
    TZrInt32 endLine;

    if (outRange != ZR_NULL) {
        *outRange = ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 1, 1),
                                              ZrParser_FilePosition_Create(0, 1, 1),
                                              uri);
    }
    if (symbol == ZR_NULL || symbol->columnInSourceStart == 0 || symbol->columnInSourceEnd == 0 || outRange == ZR_NULL) {
        return ZR_FALSE;
    }

    startLine = module_metadata_binary_export_normalize_line(symbol->lineInSourceStart, symbol->columnInSourceStart);
    endLine = module_metadata_binary_export_normalize_line(symbol->lineInSourceEnd, symbol->columnInSourceEnd);
    if (startLine <= 0 || endLine <= 0) {
        return ZR_FALSE;
    }

    start = ZrParser_FilePosition_Create(0, startLine, (TZrInt32)symbol->columnInSourceStart);
    end = ZrParser_FilePosition_Create(0, endLine, (TZrInt32)symbol->columnInSourceEnd);
    if (end.line < start.line || (end.line == start.line && end.column < start.column)) {
        return ZR_FALSE;
    }

    *outRange = ZrParser_FileRange_Create(start, end, uri);
    return ZR_TRUE;
}

/* 模块入口导航保留物理 .zro URI；声明身份若需虚拟 URI 由上层另行生成。 */
TZrBool ZrLanguageServer_LspModuleMetadata_ResolveBinaryModuleUri(SZrState *state,
                                                                  SZrLspProjectIndex *projectIndex,
                                                                  SZrString *moduleName,
                                                                  SZrString **outUri) {
    TZrChar binaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (outUri != ZR_NULL) {
        *outUri = ZR_NULL;
    }

    if (state == ZR_NULL || projectIndex == ZR_NULL || moduleName == ZR_NULL || outUri == ZR_NULL ||
        !module_metadata_resolve_existing_project_binary_path(projectIndex,
                                                              module_metadata_string_text(moduleName),
                                                              ZR_VM_BINARY_MODULE_FILE_EXTENSION,
                                                              binaryPath,
                                                              sizeof(binaryPath))) {
        return ZR_FALSE;
    }

    *outUri = module_metadata_create_file_uri_from_native_path(state, binaryPath);
    return *outUri != ZR_NULL;
}

/* 成员定义先取物理模块 URI，再从临时 .zro 树提取 typed export 范围；
 * 无论命中与否都须在返回前释放临时源树。 */
TZrBool ZrLanguageServer_LspModuleMetadata_ResolveBinaryExportDeclaration(SZrState *state,
                                                                          SZrLspProjectIndex *projectIndex,
                                                                          SZrString *moduleName,
                                                                          SZrString *memberName,
                                                                          SZrString **outUri,
                                                                          SZrFileRange *outRange) {
    SZrIoSource *source = ZR_NULL;
    const SZrIoFunctionTypedExportSymbol *symbol = ZR_NULL;
    TZrBool resolved = ZR_FALSE;

    if (outUri != ZR_NULL) {
        *outUri = ZR_NULL;
    }
    if (outRange != ZR_NULL) {
        *outRange = ZrParser_FileRange_Create(ZrParser_FilePosition_Create(0, 1, 1),
                                              ZrParser_FilePosition_Create(0, 1, 1),
                                              ZR_NULL);
    }
    if (state == ZR_NULL || projectIndex == ZR_NULL || moduleName == ZR_NULL || memberName == ZR_NULL ||
        outUri == ZR_NULL || outRange == ZR_NULL ||
        !ZrLanguageServer_LspModuleMetadata_ResolveBinaryModuleUri(state, projectIndex, moduleName, outUri) ||
        *outUri == ZR_NULL ||
        !ZrLanguageServer_LspModuleMetadata_LoadBinaryModuleSource(state, projectIndex, moduleName, &source) ||
        source == ZR_NULL || source->modulesLength == 0 || source->modules == ZR_NULL ||
        source->modules[0].entryFunction == ZR_NULL) {
        if (source != ZR_NULL) {
            ZrLanguageServer_LspModuleMetadata_FreeBinaryModuleSource(state->global, source);
        }
        return ZR_FALSE;
    }

    symbol = module_metadata_find_binary_export_symbol(source->modules[0].entryFunction, memberName);
    if (module_metadata_binary_export_symbol_try_range(*outUri, symbol, outRange)) {
        resolved = ZR_TRUE;
    }

    ZrLanguageServer_LspModuleMetadata_FreeBinaryModuleSource(state->global, source);
    return resolved;
}

/* 插件优先返回注册表来源文件，来源不可用时退回虚拟声明；
 * 内建模块使用虚拟声明，CompileTool 另由虚拟文档入口处理。 */
TZrBool ZrLanguageServer_LspModuleMetadata_ResolveNativeModuleUri(SZrState *state,
                                                                  SZrLspProjectIndex *projectIndex,
                                                                  SZrString *moduleName,
                                                                  SZrString **outUri) {
    const TZrChar *moduleText;
    EZrLspImportedModuleSourceKind sourceKind = ZR_LSP_IMPORTED_MODULE_SOURCE_UNRESOLVED;

    if (outUri != ZR_NULL) {
        *outUri = ZR_NULL;
    }

    if (state == ZR_NULL || state->global == ZR_NULL || moduleName == ZR_NULL || outUri == ZR_NULL) {
        return ZR_FALSE;
    }

    moduleText = module_metadata_string_text(moduleName);
    if (moduleText == ZR_NULL ||
        module_metadata_resolve_native_module_descriptor_internal(state,
                                                                  projectIndex,
                                                                  moduleText,
                                                                  &sourceKind) == ZR_NULL ||
        (sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN &&
         sourceKind != ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_BUILTIN)) {
        return ZR_FALSE;
    }

    if (sourceKind == ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN &&
        module_metadata_resolve_descriptor_plugin_file_uri(state, projectIndex, moduleText, outUri)) {
        return ZR_TRUE;
    }

    *outUri = ZrLanguageServer_LspVirtualDocuments_CreateDeclarationUri(state, moduleText);
    return *outUri != ZR_NULL;
}
/* 悬停和项目摘要统一使用这些来源标签，避免各调用者重新解释枚举。 */
const TZrChar *ZrLanguageServer_LspModuleMetadata_SourceKindLabel(EZrLspImportedModuleSourceKind sourceKind) {
    switch (sourceKind) {
        case ZR_LSP_IMPORTED_MODULE_SOURCE_PROJECT_SOURCE:
            return "project source";
        case ZR_LSP_IMPORTED_MODULE_SOURCE_FFI_SOURCE_WRAPPER:
            return "ffi source wrapper";
        case ZR_LSP_IMPORTED_MODULE_SOURCE_BINARY_METADATA:
            return "binary metadata";
        case ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_BUILTIN:
            return "native builtin";
        case ZR_LSP_IMPORTED_MODULE_SOURCE_NATIVE_DESCRIPTOR_PLUGIN:
            return "native descriptor plugin";
        /* BUG: CompileTool 解析会产生 COMPILE_TOOL 来源，但这里没有对应标签；
         * 模块悬停因此把该来源显示为 external/unresolved。 */
        default:
            return "external/unresolved";
    }
}
