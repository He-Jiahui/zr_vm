#include "native_binding/native_binding_internal.h"

#include "native_binding/native_binding_plugin_shadow_io.h"
#include "zr_vm_library/native_library.h"
#include "zr_vm_core/ownership.h"

/* descriptor/回调来自动态库；调用者负责保证无活跃 owner，并同步清理注册记录。 */
void native_registry_release_plugin_handle_record(SZrGlobalState *global, ZrLibPluginHandleRecord *handleRecord) {
    if (global == ZR_NULL || handleRecord == ZR_NULL) {
        return;
    }

    if (handleRecord->handle != ZR_NULL) {
        ZrLibrary_NativeLibrary_Close(handleRecord->handle);
        handleRecord->handle = ZR_NULL;
    }
    if (handleRecord->loadedPath != ZR_NULL &&
        (handleRecord->sourcePath == ZR_NULL || strcmp(handleRecord->loadedPath, handleRecord->sourcePath) != 0)) {
        remove(handleRecord->loadedPath);
    }
    if (handleRecord->loadedPath != ZR_NULL) {
        global->allocator(global->userAllocationArguments,
                          handleRecord->loadedPath,
                          strlen(handleRecord->loadedPath) + 1,
                          0,
                          ZR_MEMORY_NATIVE_TYPE_GLOBAL);
        handleRecord->loadedPath = ZR_NULL;
    }
    if (handleRecord->moduleName != ZR_NULL) {
        global->allocator(global->userAllocationArguments,
                          handleRecord->moduleName,
                          strlen(handleRecord->moduleName) + 1,
                          0,
                          ZR_MEMORY_NATIVE_TYPE_GLOBAL);
        handleRecord->moduleName = ZR_NULL;
    }
    if (handleRecord->sourcePath != ZR_NULL) {
        global->allocator(global->userAllocationArguments,
                          handleRecord->sourcePath,
                          strlen(handleRecord->sourcePath) + 1,
                          0,
                          ZR_MEMORY_NATIVE_TYPE_GLOBAL);
        handleRecord->sourcePath = ZR_NULL;
    }
}

/* 项目 native 目录及环境搜索路径均使用与当前平台匹配的插件后缀。 */
const TZrChar *native_registry_dynamic_library_extension(void) {
#if defined(ZR_PLATFORM_WIN)
    return ".dll";
#elif defined(ZR_PLATFORM_DARWIN)
    return ".dylib";
#else
    return ".so";
#endif
}

/* 导出入口按插件 ABI 视为函数指针，最终版本检查在加载事务中完成。 */
static FZrVmGetNativeModuleV1 native_registry_cast_module_symbol(TZrPtr symbolPointer) {
    FZrVmGetNativeModuleV1 symbol = ZR_NULL;
    if (symbolPointer != ZR_NULL) {
        memcpy(&symbol, &symbolPointer, sizeof(symbol));
    }
    return symbol;
}

/* Preserve the newly committed slot on reload, or none (ZR_MAX_SIZE) on invalidation. */
void native_registry_remove_plugin_handles_for_module(SZrState *state, ZrLibrary_NativeRegistryState *registry,
                                                      const TZrChar *moduleName, TZrSize preservedIndex) {
    if (state == ZR_NULL || state->global == ZR_NULL || registry == ZR_NULL || moduleName == ZR_NULL ||
        !registry->pluginHandles.isValid) {
        return;
    }

    for (TZrSize index = registry->pluginHandles.length; index > 0; index--) {
        ZrLibPluginHandleRecord *handleRecord =
            (ZrLibPluginHandleRecord *)ZrCore_Array_Get(&registry->pluginHandles, index - 1);

        if (index - 1 == preservedIndex ||
            handleRecord == ZR_NULL || handleRecord->moduleName == ZR_NULL ||
            strcmp(handleRecord->moduleName, moduleName) != 0) {
            continue;
        }

        native_registry_release_plugin_handle_record(state->global, handleRecord);

        if (index < registry->pluginHandles.length) {
            memmove(registry->pluginHandles.head + (index - 1) * registry->pluginHandles.elementSize,
                    registry->pluginHandles.head + index * registry->pluginHandles.elementSize,
                    (registry->pluginHandles.length - index) * registry->pluginHandles.elementSize);
        }
        registry->pluginHandles.length--;
        if (preservedIndex != ZR_MAX_SIZE && index - 1 < preservedIndex) {
            preservedIndex--;
        }
    }
}

/* 缺少项目本地插件时，从运行中宿主程序附近的 native 目录继续发现 provider。 */
TZrBool native_registry_get_executable_directory(TZrChar *buffer, TZrSize bufferSize) {
    if (buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

#if defined(ZR_PLATFORM_WIN)
    {
        DWORD length = GetModuleFileNameA(ZR_NULL, buffer, (DWORD)bufferSize);
        if (length == 0 || length >= bufferSize) {
            return ZR_FALSE;
        }
    }
#elif defined(ZR_PLATFORM_DARWIN)
    {
        uint32_t size = (uint32_t)bufferSize;
        if (_NSGetExecutablePath(buffer, &size) != 0) {
            return ZR_FALSE;
        }
    }
#else
    {
        ssize_t length = readlink("/proc/self/exe", buffer, bufferSize - 1);
        if (length <= 0 || (TZrSize)length >= bufferSize) {
            return ZR_FALSE;
        }
        buffer[length] = '\0';
    }
#endif

    {
        TZrSize length = ZrCore_NativeString_Length(buffer);
        while (length > 0) {
            TZrChar current = buffer[length - 1];
            if (current == '/' || current == '\\') {
                buffer[length - 1] = '\0';
                return ZR_TRUE;
            }
            length--;
        }
    }

    return ZR_FALSE;
}

/* 将脚本模块名映射到可移植文件名；装载后仍会用 descriptor 的原名防止串模块。 */
void native_registry_sanitize_module_name(const TZrChar *moduleName,
                                                 TZrChar *buffer,
                                                 TZrSize bufferSize) {
    TZrSize index;
    TZrSize cursor = 0;

    if (buffer == ZR_NULL || bufferSize == 0) {
        return;
    }

    buffer[0] = '\0';
    if (moduleName == ZR_NULL) {
        return;
    }

    for (index = 0; moduleName[index] != '\0' && cursor + 1 < bufferSize; index++) {
        TZrChar current = moduleName[index];
        buffer[cursor++] = (TZrChar)(isalnum((unsigned char)current) ? current : '_');
    }
    buffer[cursor] = '\0';
}

/* 装载后验证导出 ABI/模块名并登记 descriptor；返回指针只在相应动态库仍装载时有效。 */
static const ZrLibModuleDescriptor *load_plugin_descriptor(
        SZrState *state, ZrLibrary_NativeRegistryState *registry, const TZrChar *candidatePath,
        const TZrChar *requestedModuleName, EZrLibrary_NativeSource source) {
    void *handle;
    TZrChar shadowPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *loadPath = candidatePath;
    TZrBool loadedFromShadow = ZR_FALSE;
    FZrVmGetNativeModuleV1 symbol;
    const ZrLibModuleDescriptor *descriptor;

    if (state == ZR_NULL || registry == ZR_NULL || candidatePath == ZR_NULL || requestedModuleName == ZR_NULL) {
        return ZR_NULL;
    }

    /* Explicit mappings load in place so sibling DLLs and $ORIGIN dependencies resolve. */
    if (source == ZR_LIBRARY_NATIVE_UNMAPPED &&
        native_registry_prepare_shadow_plugin_path(requestedModuleName, candidatePath, shadowPath, sizeof(shadowPath))) {
        loadPath = shadowPath;
        loadedFromShadow = ZR_TRUE;
    }

    char error[256] = {0};
    handle = ZrLibrary_NativeLibrary_Open(loadPath, source, error, sizeof(error));
    if (handle == ZR_NULL) {
        native_registry_set_error(registry,
                                  ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                                  "failed to load native plugin '%s' from '%s': %s",
                                  requestedModuleName, candidatePath, error);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    symbol = native_registry_cast_module_symbol(ZrLibrary_NativeLibrary_FindSymbol(handle, "ZrVm_GetNativeModule_v1"));
    if (symbol == ZR_NULL) {
        native_registry_set_error(registry,
                                  ZR_LIB_NATIVE_REGISTRY_ERROR_SYMBOL,
                                  "native plugin '%s' does not export ZrVm_GetNativeModule_v1",
                                  candidatePath);
        ZrLibrary_NativeLibrary_Close(handle);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    descriptor = symbol();
    if (descriptor == ZR_NULL) {
        native_registry_set_error(registry,
                                  ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                                  "native plugin '%s' returned a null module descriptor",
                                  candidatePath);
        ZrLibrary_NativeLibrary_Close(handle);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    if (descriptor->abiVersion != ZR_VM_NATIVE_PLUGIN_ABI_VERSION) {
        native_registry_set_error(registry,
                                  ZR_LIB_NATIVE_REGISTRY_ERROR_ABI_MISMATCH,
                                  "native plugin '%s' uses ABI %u but runtime expects %u",
                                  candidatePath,
                                  descriptor->abiVersion,
                                  ZR_VM_NATIVE_PLUGIN_ABI_VERSION);
        ZrLibrary_NativeLibrary_Close(handle);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    if (descriptor->moduleName == ZR_NULL ||
        strcmp(descriptor->moduleName, requestedModuleName) != 0) {
        native_registry_set_error(registry,
                                  ZR_LIB_NATIVE_REGISTRY_ERROR_MODULE_NAME_MISMATCH,
                                  "native plugin '%s' exports module '%s' but '%s' was requested",
                                  candidatePath,
                                  descriptor->moduleName != ZR_NULL ? descriptor->moduleName : "<null>",
                                  requestedModuleName);
        ZrLibrary_NativeLibrary_Close(handle);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    {
        const ZrLibRegisteredModuleRecord *liveRecord =
                native_registry_find_live_descriptor_plugin_record_for_module(registry, requestedModuleName);
        if (liveRecord != ZR_NULL) {
            native_registry_set_descriptor_plugin_in_use_error(registry, liveRecord, "reload");
            ZrLibrary_NativeLibrary_Close(handle);
            if (loadedFromShadow) {
                remove(loadPath);
            }
            return ZR_NULL;
        }
    }

    if (!native_registry_validate_descriptor_compatibility(registry, descriptor)) {
        ZrLibrary_NativeLibrary_Close(handle);
        if (loadedFromShadow) {
            remove(loadPath);
        }
        return ZR_NULL;
    }

    {
        ZrLibPluginHandleRecord handleRecord;
        memset(&handleRecord, 0, sizeof(handleRecord));
        handleRecord.handle = handle;
        handleRecord.sourcePath = native_registry_duplicate_string(state->global, candidatePath);
        if (handleRecord.sourcePath != ZR_NULL) {
            handleRecord.moduleName = native_registry_duplicate_string(state->global, requestedModuleName);
        }
        if (handleRecord.moduleName != ZR_NULL) {
            handleRecord.loadedPath = native_registry_duplicate_string(state->global, loadPath);
        }
        if (handleRecord.moduleName == ZR_NULL ||
            handleRecord.sourcePath == ZR_NULL ||
            handleRecord.loadedPath == ZR_NULL) {
            native_registry_set_error(registry,
                                      ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                                      "unable to allocate native plugin handle metadata for '%s'",
                                      requestedModuleName);
            native_registry_release_plugin_handle_record(state->global, &handleRecord);
            /* loadedPath 本身可能分配失败，仍须删除已创建的影子副本。 */
            if (loadedFromShadow) {
                remove(loadPath);
            }
            return ZR_NULL;
        }
        /* 先保留新句柄，再提交模块记录；准备失败不改变旧 descriptor/句柄。 */
        if (!ZrCore_Array_TryPush(state, &registry->pluginHandles, &handleRecord)) {
            native_registry_set_error(registry,
                                      ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                                      "unable to retain native plugin '%s' after allocation failure",
                                      requestedModuleName);
            native_registry_release_plugin_handle_record(state->global, &handleRecord);
            return ZR_NULL;
        }
        if (!native_registry_register_module_record(state->global,
                                                   descriptor,
                                                   ZR_LIB_NATIVE_MODULE_REGISTRATION_KIND_DESCRIPTOR_PLUGIN,
                                                   candidatePath,
                                                   ZR_TRUE)) {
            ZrLibPluginHandleRecord *uncommitted =
                    (ZrLibPluginHandleRecord *)ZrCore_Array_Pop(&registry->pluginHandles);
            native_registry_release_plugin_handle_record(state->global, uncommitted);
            return ZR_NULL;
        }
        /* 从此新记录拥有句柄；卸载旧映像后仍可读取新 descriptor 的模块名。 */
        native_registry_remove_plugin_handles_for_module(
                state, registry, descriptor->moduleName, registry->pluginHandles.length - 1);
    }
    native_registry_clear_error(registry);
    return descriptor;
}

const ZrLibModuleDescriptor *native_registry_load_plugin_descriptor(
        SZrState *state, ZrLibrary_NativeRegistryState *registry, const TZrChar *candidatePath,
        const TZrChar *requestedModuleName) {
    return load_plugin_descriptor(state, registry, candidatePath, requestedModuleName, ZR_LIBRARY_NATIVE_UNMAPPED);
}

/* 将一个搜索目录里的标准插件文件名映射为 descriptor；真实模块名仍由导出表校验。 */
const ZrLibModuleDescriptor *native_registry_try_plugin_directory(SZrState *state,
                                                                         ZrLibrary_NativeRegistryState *registry,
                                                                         const TZrChar *directory,
                                                                         const TZrChar *moduleName) {
    TZrChar sanitizedModuleName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar pluginFileName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar candidatePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *extension;
    TZrSize prefixLength;
    TZrSize moduleNameLength;
    TZrSize extensionLength;
    TZrSize totalLength;

    if (directory == ZR_NULL || moduleName == ZR_NULL || directory[0] == '\0') {
        return ZR_NULL;
    }

    native_registry_sanitize_module_name(moduleName, sanitizedModuleName, sizeof(sanitizedModuleName));
    extension = native_registry_dynamic_library_extension();
    prefixLength = sizeof("zrvm_native_") - 1;
    moduleNameLength = ZrCore_NativeString_Length(sanitizedModuleName);
    extensionLength = ZrCore_NativeString_Length((TZrNativeString)extension);
    totalLength = prefixLength + moduleNameLength + extensionLength;
    if (totalLength + 1 > sizeof(pluginFileName)) {
        return ZR_NULL;
    }
    memcpy(pluginFileName, "zrvm_native_", prefixLength);
    memcpy(pluginFileName + prefixLength, sanitizedModuleName, moduleNameLength);
    memcpy(pluginFileName + prefixLength + moduleNameLength, extension, extensionLength);
    pluginFileName[totalLength] = '\0';
    ZrLibrary_File_PathJoin((TZrNativeString)directory, pluginFileName, candidatePath);

    if (ZrLibrary_File_Exist(candidatePath) != ZR_LIBRARY_FILE_IS_FILE) {
        return ZR_NULL;
    }

    return native_registry_load_plugin_descriptor(state, registry, candidatePath, moduleName);
}

/* 项目插件热更新用路径身份比较；Windows 路径大小写与两种分隔符按同一文件处理。 */
static TZrBool native_registry_paths_equal(const TZrChar *left, const TZrChar *right) {
    TZrSize index = 0;

    if (left == ZR_NULL || right == ZR_NULL) {
        return ZR_FALSE;
    }

    while (left[index] != '\0' && right[index] != '\0') {
        TZrChar leftValue = left[index];
        TZrChar rightValue = right[index];

        if (leftValue == '\\') {
            leftValue = '/';
        }
        if (rightValue == '\\') {
            rightValue = '/';
        }
#if defined(ZR_PLATFORM_WIN)
        leftValue = (TZrChar)tolower((unsigned char)leftValue);
        rightValue = (TZrChar)tolower((unsigned char)rightValue);
#endif
        if (leftValue != rightValue) {
            return ZR_FALSE;
        }
        index++;
    }

    return left[index] == '\0' && right[index] == '\0';
}

/* 项目明确指定的 provider 位于 project/native，不走全局环境目录。 */
static TZrBool native_registry_build_project_plugin_path(const TZrChar *projectDirectory,
                                                         const TZrChar *moduleName,
                                                         TZrChar *buffer,
                                                         TZrSize bufferSize) {
    TZrChar nativeDirectory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar sanitizedModuleName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar pluginFileName[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *extension;
    TZrSize prefixLength;
    TZrSize moduleNameLength;
    TZrSize extensionLength;
    TZrSize totalLength;

    if (projectDirectory == ZR_NULL || moduleName == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    ZrLibrary_File_PathJoin((TZrNativeString)projectDirectory, "native", nativeDirectory);
    native_registry_sanitize_module_name(moduleName, sanitizedModuleName, sizeof(sanitizedModuleName));
    extension = native_registry_dynamic_library_extension();
    prefixLength = sizeof("zrvm_native_") - 1;
    moduleNameLength = ZrCore_NativeString_Length(sanitizedModuleName);
    extensionLength = ZrCore_NativeString_Length((TZrNativeString)extension);
    totalLength = prefixLength + moduleNameLength + extensionLength;
    if (moduleNameLength == 0 || totalLength + 1 > sizeof(pluginFileName)) {
        return ZR_FALSE;
    }

    memcpy(pluginFileName, "zrvm_native_", prefixLength);
    memcpy(pluginFileName + prefixLength, sanitizedModuleName, moduleNameLength);
    memcpy(pluginFileName + prefixLength + moduleNameLength, extension, extensionLength);
    pluginFileName[totalLength] = '\0';
    ZrLibrary_File_PathJoin((TZrNativeString)nativeDirectory, pluginFileName, buffer);
    return buffer[0] != '\0';
}

/* LSP/项目刷新先确认同名 provider 来源，再装入新代际并移除旧模块缓存。 */
TZrBool ZrLibrary_NativeRegistry_EnsureProjectDescriptorPlugin(SZrState *state,
                                                               const TZrChar *projectDirectory,
                                                               const TZrChar *moduleName) {
    ZrLibrary_NativeRegistryState *registry;
    ZrLibRegisteredModuleInfo moduleInfo;
    SZrString *moduleNameString = ZR_NULL;
    TZrChar candidatePath[ZR_LIBRARY_MAX_PATH_LENGTH];

    if (state == ZR_NULL || state->global == ZR_NULL || projectDirectory == ZR_NULL || moduleName == ZR_NULL ||
        projectDirectory[0] == '\0' || moduleName[0] == '\0' ||
        !native_registry_build_project_plugin_path(projectDirectory, moduleName, candidatePath, sizeof(candidatePath)) ||
        ZrLibrary_File_Exist(candidatePath) != ZR_LIBRARY_FILE_IS_FILE ||
        !ZrLibrary_NativeRegistry_Attach(state->global)) {
        return ZR_FALSE;
    }

    registry = native_registry_get(state->global);
    if (registry == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(&moduleInfo, 0, sizeof(moduleInfo));
    if (ZrLibrary_NativeRegistry_GetModuleInfo(state->global, moduleName, &moduleInfo)) {
        if (!(moduleInfo.registrationKind == ZR_LIB_NATIVE_MODULE_REGISTRATION_KIND_DESCRIPTOR_PLUGIN ||
              moduleInfo.isDescriptorPlugin)) {
            return ZR_FALSE;
        }

        if (moduleInfo.sourcePath != ZR_NULL && native_registry_paths_equal(moduleInfo.sourcePath, candidatePath)) {
            return ZR_TRUE;
        }
    }

    if (native_registry_load_plugin_descriptor(state, registry, candidatePath, moduleName) == ZR_NULL) {
        return ZR_FALSE;
    }

    moduleNameString = native_binding_create_string(state, moduleName);
    if (moduleNameString != ZR_NULL) {
        ZrCore_Module_RemoveFromCache(state, moduleNameString);
    }

    return ZR_TRUE;
}

/* 常规 import 依次搜项目 native、宿主 executable/native、环境路径；首次命中优先。 */
const ZrLibModuleDescriptor *native_registry_try_plugin_paths(SZrState *state,
                                                                     ZrLibrary_NativeRegistryState *registry,
                                                                     const TZrChar *moduleName) {
    TZrChar nativeDirectory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar executableDirectory[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *envPaths;

    if (state == ZR_NULL || registry == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    const SZrLibrary_Project *project = ZrLibrary_Project_GetFromGlobal(state->global);
    if (project && project->directory) {
        char path[ZR_LIBRARY_MAX_PATH_LENGTH];
        EZrLibrary_NativeSource source = ZrLibrary_Project_ResolveNativeLibrary(
                project, ZR_LIBRARY_NATIVE_PLUGIN, moduleName, path, sizeof(path));
        if (source != ZR_LIBRARY_NATIVE_UNMAPPED) {
            if (source == ZR_LIBRARY_NATIVE_INVALID) {
                native_registry_set_error(registry, ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                                          "cannot resolve nativePlugins entry '%s' for this platform", moduleName);
            } else {
                const ZrLibModuleDescriptor *mapped = load_plugin_descriptor(state, registry, path, moduleName, source);
                if (mapped) return mapped;
            }
            /* Bytecode relinking can discover plugins before any import expression runs. */
            ZrCore_GlobalState_SetModuleLoadDiagnostic(state->global,
                    "loader=native-plugin result=descriptor-load-failed module='%s' error='%s'",
                    moduleName, registry->lastErrorMessage);
            return ZR_NULL;
        }
        ZrLibrary_File_PathJoin(ZrCore_String_GetNativeString(project->directory), "native", nativeDirectory);
        const ZrLibModuleDescriptor *descriptor =
                native_registry_try_plugin_directory(state, registry, nativeDirectory, moduleName);
        if (descriptor) return descriptor;
    }

    if (native_registry_get_executable_directory(executableDirectory, sizeof(executableDirectory))) {
        ZrLibrary_File_PathJoin(executableDirectory, "native", nativeDirectory);
        {
            const ZrLibModuleDescriptor *descriptor =
                    native_registry_try_plugin_directory(state, registry, nativeDirectory, moduleName);
            if (descriptor != ZR_NULL) {
                return descriptor;
            }
        }
    }

    envPaths = getenv("ZR_VM_NATIVE_PATH");
    if (envPaths != ZR_NULL && envPaths[0] != '\0') {
        TZrChar pathBuffer[ZR_LIBRARY_MAX_PATH_LENGTH];
        TZrSize cursor = 0;
        TZrSize index = 0;
#if defined(ZR_PLATFORM_WIN)
        const TZrChar separator = ';';
#else
        const TZrChar separator = ':';
#endif
        while (envPaths[index] != '\0') {
            if (envPaths[index] == separator) {
                pathBuffer[cursor] = '\0';
                {
                    const ZrLibModuleDescriptor *descriptor =
                            native_registry_try_plugin_directory(state, registry, pathBuffer, moduleName);
                    if (descriptor != ZR_NULL) {
                        return descriptor;
                    }
                }
                cursor = 0;
            } else if (cursor + 1 < sizeof(pathBuffer)) {
                pathBuffer[cursor++] = envPaths[index];
            }
            index++;
        }

        if (cursor > 0) {
            pathBuffer[cursor] = '\0';
            return native_registry_try_plugin_directory(state, registry, pathBuffer, moduleName);
        }
    }

    return ZR_NULL;
}

/* 已注册 provider 优先，避免同名文件覆盖宿主显式注册的模块。 */
const ZrLibModuleDescriptor *native_registry_find_descriptor_or_plugin(SZrState *state,
                                                                              ZrLibrary_NativeRegistryState *registry,
                                                                              const TZrChar *moduleName) {
    const ZrLibModuleDescriptor *descriptor;

    if (state == ZR_NULL || registry == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    descriptor = ZrLibrary_NativeRegistry_FindModule(state->global, moduleName);
    if (descriptor == ZR_NULL) {
        descriptor = native_registry_try_plugin_paths(state, registry, moduleName);
    }

    return descriptor;
}

/* 模块链接使用同一 descriptor 发现和 provider-phase 检查，并复用 VM 模块缓存。 */
SZrObjectModule *native_registry_resolve_loaded_module(SZrState *state,
                                                              ZrLibrary_NativeRegistryState *registry,
                                                              const TZrChar *moduleName) {
    SZrString *moduleNameString;
    SZrObjectModule *module;
    const ZrLibModuleDescriptor *descriptor;

    if (state == ZR_NULL || registry == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    descriptor = native_registry_find_descriptor_or_plugin(state, registry, moduleName);
    if (descriptor == ZR_NULL) {
        return ZR_NULL;
    }
    if (!ZrLibrary_ProviderPhase_CanConsume(
                ZrLibrary_State_GetProviderPhase(state), descriptor->providerPhase)) {
        native_registry_set_error(
                registry,
                ZR_LIB_NATIVE_REGISTRY_ERROR_PHASE_MISMATCH,
                "provider phase mismatch: module '%s' requires phase %u but host is phase %u",
                moduleName,
                (unsigned)descriptor->providerPhase,
                (unsigned)ZrLibrary_State_GetProviderPhase(state));
        return ZR_NULL;
    }

    moduleNameString = native_binding_create_string(state, moduleName);
    if (moduleNameString == ZR_NULL) {
        return ZR_NULL;
    }

    module = ZrCore_Module_GetFromCache(state, moduleNameString);
    if (module != ZR_NULL) {
        return module;
    }

    module = native_registry_materialize_module(state, registry, descriptor);
    if (module != ZR_NULL) {
        ZrCore_Module_AddToCache(state, moduleNameString, module);
    }

    return module;
}

/* A registry entry owns its closure independently of the module export table. */
TZrBool native_binding_make_callable_value(SZrState *state,
                                                  ZrLibrary_NativeRegistryState *registry,
                                                  EZrLibResolvedBindingKind bindingKind,
                                                  const ZrLibModuleDescriptor *moduleDescriptor,
                                                  const ZrLibTypeDescriptor *typeDescriptor,
                                                  SZrObjectPrototype *ownerPrototype,
                                                  const void *descriptor,
                                                  SZrTypeValue *value) {
    SZrClosureNative *closure;
    ZrLibBindingEntry entry = {0};
    TZrSize bindingIndex;

    if (state == ZR_NULL || registry == ZR_NULL || moduleDescriptor == ZR_NULL || descriptor == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    native_binding_trace_import(state,
                                "[zr_native_import] make_callable begin module=%s type=%s kind=%d descriptor=%p bindings=%llu\n",
                                moduleDescriptor->moduleName != ZR_NULL ? moduleDescriptor->moduleName : "<null>",
                                typeDescriptor != ZR_NULL && typeDescriptor->name != ZR_NULL ? typeDescriptor->name : "<null>",
                                (int)bindingKind,
                                descriptor,
                                (unsigned long long)registry->bindingEntries.length);

    closure = ZrCore_ClosureNative_New(state, 0);
    if (closure == ZR_NULL) {
        native_binding_trace_import(state,
                                    "[zr_native_import] make_callable failed module=%s reason=create_native_closure\n",
                                    moduleDescriptor->moduleName != ZR_NULL ? moduleDescriptor->moduleName : "<null>");
        return ZR_FALSE;
    }

    closure->nativeFunction = native_binding_dispatcher;
    const ZrLibRegisteredModuleRecord *provider = native_registry_find_record_by_descriptor(registry, moduleDescriptor);
    if (provider != ZR_NULL) closure->callBindingGeneration = provider->bindingGeneration;
    bindingIndex = registry->bindingEntries.length;

    entry.closure = closure;
    entry.provisional = provider != ZR_NULL && provider->materializing;
    entry.bindingKind = bindingKind;
    entry.moduleDescriptor = moduleDescriptor;
    entry.typeDescriptor = typeDescriptor;
    entry.ownerPrototype = ownerPrototype;
    switch (bindingKind) {
        case ZR_LIB_RESOLVED_BINDING_FUNCTION:
            entry.descriptor.functionDescriptor = (const ZrLibFunctionDescriptor *)descriptor;
            break;
        case ZR_LIB_RESOLVED_BINDING_METHOD:
            entry.descriptor.methodDescriptor = (const ZrLibMethodDescriptor *)descriptor;
            break;
        case ZR_LIB_RESOLVED_BINDING_META_METHOD:
            entry.descriptor.metaMethodDescriptor = (const ZrLibMetaMethodDescriptor *)descriptor;
            break;
        default:
            return ZR_FALSE;
    }

    /* Publish the same metadata/signature identity consumed by static call
     * sites. The registry remains the sole owner of the runtime closure; the
     * artifact only carries these scalar identities.
     * BUG: 此处忽略身份生成失败。签名哈希分配失败时 closure 仍被注册并可直接调用，
     * 但静态 call binding 查不到有效 token/hash；用分配失败注入核对两条调用路径。
     */
    (void)native_registry_assign_call_binding_identity(moduleDescriptor,
                                                       typeDescriptor,
                                                       bindingKind,
                                                       descriptor,
                                                       entry.provisional ? &registry->materializationHashes : ZR_NULL,
                                                       &entry);

    if (!ZrCore_Array_TryPush(state, &registry->bindingEntries, &entry)) {
        return ZR_FALSE;
    }
    /* TryPush has no GC safepoint. Acquire directly into the owning slot. */
    ZrLibBindingEntry *stored = ZrCore_Array_Get(&registry->bindingEntries, bindingIndex);
    if (!ZrCore_Gc_RootLeaseAcquire(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closure), &stored->closureRoot)) {
        ZrCore_Array_Pop(&registry->bindingEntries);
        return ZR_FALSE;
    }
    if (!entry.provisional) {
        native_binding_closure_store_cached_binding(closure, bindingIndex, bindingKind,
                moduleDescriptor, typeDescriptor, ownerPrototype, descriptor);
    }
    native_binding_trace_import(state,
                                "[zr_native_import] make_callable pushed module=%s type=%s kind=%d closure=%p bindings=%llu\n",
                                moduleDescriptor->moduleName != ZR_NULL ? moduleDescriptor->moduleName : "<null>",
                                typeDescriptor != ZR_NULL && typeDescriptor->name != ZR_NULL ? typeDescriptor->name : "<null>",
                                (int)bindingKind,
                                (void *)closure,
                                (unsigned long long)registry->bindingEntries.length);

    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    value->isNative = ZR_TRUE;
    return ZR_TRUE;
}

/* native dispatcher 的临时槽不能覆盖当前函数帧仍在使用的栈区。 */
TZrStackValuePointer native_binding_resolve_call_scratch_base(TZrStackValuePointer stackTop,
                                                                     const SZrCallInfo *callInfo) {
    TZrStackValuePointer base = stackTop;

    if (callInfo != ZR_NULL && callInfo->functionTop.valuePointer > base) {
        base = callInfo->functionTop.valuePointer;
    }

    return base;
}

/* FFI/容器等 provider 实例统一按注册原型创建，让方法分派与反射看到同一类型身份。 */
SZrObject *native_binding_new_instance_with_prototype(SZrState *state, SZrObjectPrototype *prototype) {
    SZrObject *object;
    EZrObjectInternalType internalType;

    if (state == ZR_NULL || prototype == ZR_NULL) {
        return ZR_NULL;
    }

    internalType = prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT
                           ? ZR_OBJECT_INTERNAL_TYPE_STRUCT
                           : ZR_OBJECT_INTERNAL_TYPE_OBJECT;
    object = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), internalType);
    if (object == ZR_NULL) {
        return ZR_NULL;
    }

    object->prototype = prototype;
    ZrCore_Object_Init(state, object);
    return object;
}

/* descriptor 依次成为 VM 类型、常量、函数、模块链接和反射元数据；最后才运行 provider hook。
 * 加载者只能在完整实体化成功后把模块写入缓存。 */
static SZrObjectModule *native_registry_build_module(SZrState *state,
        ZrLibrary_NativeRegistryState *registry, const ZrLibModuleDescriptor *descriptor,
        SZrGcRootLease *moduleRoot) {
    SZrObjectModule *module;
    SZrString *moduleName;
    SZrString *moduleInfoName;
    SZrObject *moduleInfo;
    SZrTypeValue moduleInfoValue;
    TZrUInt64 pathHash;
    TZrSize index;

    if (state == ZR_NULL || registry == ZR_NULL || descriptor == ZR_NULL ||
        descriptor->moduleName == ZR_NULL || descriptor->isContractOnly) {
        return ZR_NULL;
    }

    native_binding_trace_import(state,
                                "[zr_native_import] materialize start module=%s types=%llu consts=%llu funcs=%llu\n",
                                descriptor->moduleName,
                                (unsigned long long)descriptor->typeCount,
                                (unsigned long long)descriptor->constantCount,
                                (unsigned long long)descriptor->functionCount);

    module = ZrCore_Module_Create(state);
    if (module == ZR_NULL) {
        native_binding_trace_import(state,
                                    "[zr_native_import] materialize failed module=%s reason=create_module\n",
                                    descriptor->moduleName);
        return ZR_NULL;
    }
    if (!ZrCore_Gc_RootLeaseAcquire(state, ZR_CAST_RAW_OBJECT_AS_SUPER(module), moduleRoot)) return ZR_NULL;

    moduleName = native_binding_create_string(state, descriptor->moduleName);
    if (moduleName == ZR_NULL) {
        native_binding_trace_import(state,
                                    "[zr_native_import] materialize failed module=%s reason=create_module_name\n",
                                    descriptor->moduleName);
        return ZR_NULL;
    }

    pathHash = ZrCore_Module_CalculatePathHash(state, moduleName);
    ZrCore_Module_SetInfo(state, module, moduleName, pathHash, moduleName);
    if (!native_runtime_metadata_attach_module(state, module, descriptor)) {
        native_binding_trace_import(state,
                                    "[zr_native_import] materialize failed module=%s reason=attach_runtime_metadata\n",
                                    descriptor->moduleName);
        return ZR_NULL;
    }

    for (index = 0; index < descriptor->typeCount; index++) {
        if (!native_registry_add_type(state, registry, module, descriptor, &descriptor->types[index])) {
            native_binding_trace_import(state,
                                        "[zr_native_import] materialize failed module=%s reason=register_type index=%llu name=%s\n",
                                        descriptor->moduleName,
                                        (unsigned long long)index,
                                        descriptor->types[index].name != ZR_NULL ? descriptor->types[index].name : "<null>");
            return ZR_NULL;
        }
    }

    native_registry_resolve_type_relationships(state, module, descriptor);

    for (index = 0; index < descriptor->constantCount; index++) {
        if (!native_registry_add_constant(state, module, &descriptor->constants[index])) {
            native_binding_trace_import(state,
                                        "[zr_native_import] materialize failed module=%s reason=register_constant index=%llu name=%s\n",
                                        descriptor->moduleName,
                                        (unsigned long long)index,
                                        descriptor->constants[index].name != ZR_NULL ? descriptor->constants[index].name : "<null>");
            return ZR_NULL;
        }
    }

    for (index = 0; index < descriptor->functionCount; index++) {
        if (!native_registry_add_function(state, registry, module, descriptor, &descriptor->functions[index])) {
            native_binding_trace_import(state,
                                        "[zr_native_import] materialize failed module=%s reason=register_function index=%llu name=%s\n",
                                        descriptor->moduleName,
                                        (unsigned long long)index,
                                        descriptor->functions[index].name != ZR_NULL ? descriptor->functions[index].name : "<null>");
            return ZR_NULL;
        }
    }

    for (index = 0; index < descriptor->moduleLinkCount; index++) {
        if (!native_registry_add_module_link(state, registry, module, &descriptor->moduleLinks[index])) {
            native_binding_trace_import(state,
                                        "[zr_native_import] materialize failed module=%s reason=register_module_link index=%llu name=%s target=%s\n",
                                        descriptor->moduleName,
                                        (unsigned long long)index,
                                        descriptor->moduleLinks[index].name != ZR_NULL ? descriptor->moduleLinks[index].name : "<null>",
                                        descriptor->moduleLinks[index].moduleName != ZR_NULL ? descriptor->moduleLinks[index].moduleName : "<null>");
            return ZR_NULL;
        }
    }

    native_binding_trace_import(state,
                                "[zr_native_import] materialize module_info begin module=%s\n",
                                descriptor->moduleName);
    /* TODO: moduleInfo 返回时已解除 pin，随后创建导出名可能触发 GC；
     * 需确认 C 局部或构造结果受根保护，并以压力测试覆盖此窗口。 */
    moduleInfo = native_metadata_make_module_info(state,
                                                  descriptor,
                                                  native_registry_find_record_by_descriptor(registry, descriptor));
    moduleInfoName = native_binding_create_string(state, ZR_NATIVE_MODULE_INFO_EXPORT_NAME);
    if (moduleInfo == ZR_NULL || moduleInfoName == ZR_NULL) {
        native_binding_trace_import(state,
                                    "[zr_native_import] materialize failed module=%s reason=module_info_export\n",
                                    descriptor->moduleName);
        return ZR_NULL;
    }
    ZrLib_Value_SetObject(state, &moduleInfoValue, moduleInfo, ZR_VALUE_TYPE_OBJECT);
    native_binding_trace_import(state,
                                "[zr_native_import] materialize module_info export module=%s\n",
                                descriptor->moduleName);
    /* BUG: AddPubExport 是 void，Object_SetValue 可在扩容失败时静默返回；
     * 当前模块仍继续 hook/缓存，公开 moduleInfo 导出缺席，原生元数据反射失真。 */
    ZrCore_Module_AddPubExport(state, module, moduleInfoName, &moduleInfoValue);
    native_binding_trace_import(state,
                                "[zr_native_import] materialize module_info success module=%s\n",
                                descriptor->moduleName);

    if (descriptor->onMaterialize != ZR_NULL && !descriptor->onMaterialize(state, module, descriptor)) {
        native_binding_trace_import(state,
                                    "[zr_native_import] materialize failed module=%s reason=materialize_hook\n",
                                    descriptor->moduleName);
        return ZR_NULL;
    }

    native_binding_trace_import(state,
                                "[zr_native_import] materialize success module=%s module=%p\n",
                                descriptor->moduleName,
                                (void *)module);
    return module;
}

/* Both imports and explicit relinks must see either all bindings or none. Do not
 * hold array pointers across module links or the provider's materialization hook. */
SZrObjectModule *native_registry_materialize_module(SZrState *state,
        ZrLibrary_NativeRegistryState *registry, const ZrLibModuleDescriptor *descriptor) {
    ZrLibRegisteredModuleRecord *record = native_registry_find_record_by_descriptor(registry, descriptor);
    if (record == ZR_NULL || record->materializing) return ZR_NULL;
    /* Evicting a cache key alone does not install a new provider generation. */
    if (record->moduleRoot.object) return (SZrObjectModule *)record->moduleRoot.object;
    record->materializing = ZR_TRUE;
    SZrGcRootLease moduleRoot = {0};
    /* A module that this one links to resets the hashes again, which only costs their recomputation. */
    memset(&registry->materializationHashes, 0, sizeof(registry->materializationHashes));
    SZrObjectModule *module = native_registry_build_module(state, registry, descriptor, &moduleRoot);
    memset(&registry->materializationHashes, 0, sizeof(registry->materializationHashes));
    record = native_registry_find_record_by_descriptor(registry, descriptor);
    if (record != ZR_NULL) record->materializing = ZR_FALSE;
    if (module == ZR_NULL || record == ZR_NULL) {
        native_registry_discard_bindings(state->global, registry, descriptor, ZR_TRUE);
        ZrCore_Gc_RootLeaseRelease(state->global, &moduleRoot);
        return ZR_NULL;
    }
    /* Transfer the construction lease without an unrooted interval. */
    record->moduleRoot.object = moduleRoot.object;
    moduleRoot.object = ZR_NULL;
    /* Owners acquired by onMaterialize predate publication of this module's identity. */
    record->ownerRefCount = ZrCore_Ownership_GetStrongRefCount(record->moduleRoot.object);
    for (TZrSize i = 0; i < registry->bindingEntries.length; ++i) {
        ZrLibBindingEntry *entry = ZrCore_Array_Get(&registry->bindingEntries, i);
        if (!entry->provisional || entry->moduleDescriptor != descriptor) continue;
        native_binding_closure_store_cached_binding(entry->closure, i, entry->bindingKind,
                descriptor, entry->typeDescriptor, entry->ownerPrototype, native_binding_entry_descriptor(entry));
        entry->provisional = ZR_FALSE;
    }
    return module;
}

/* 全局 module loader 回调：native provider 未命中时委托原宿主 loader，保持已有模块来源可达。 */
struct SZrObjectModule *native_registry_loader(SZrState *state, SZrString *moduleName, TZrPtr userData) {
    ZrLibrary_NativeRegistryState *registry = (ZrLibrary_NativeRegistryState *)userData;
    const TZrChar *nativeModuleName;
    const TZrChar *lastError;
    const ZrLibModuleDescriptor *descriptor;

    if (state == ZR_NULL || moduleName == ZR_NULL || registry == ZR_NULL) {
        return ZR_NULL;
    }

    nativeModuleName = ZrCore_String_GetNativeString(moduleName);
    if (nativeModuleName == ZR_NULL) {
        return ZR_NULL;
    }

    native_binding_trace_import(state, "[zr_native_import] loader request module=%s\n", nativeModuleName);

    /* 普通未命中不写错误，只有本次查找的插件错误才能覆盖项目源诊断。 */
    native_registry_clear_error(registry);
    descriptor = native_registry_find_descriptor_or_plugin(state, registry, nativeModuleName);

    if (descriptor == ZR_NULL) {
        if (registry->hostNativeModuleLoader != ZR_NULL &&
            registry->hostNativeModuleLoader != native_registry_loader) {
            SZrObjectModule *hostModule = registry->hostNativeModuleLoader(
                    state,
                    moduleName,
                    registry->hostNativeModuleLoaderUserData);
            if (hostModule != ZR_NULL || state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return hostModule;
            }
        }
        native_binding_trace_import(state, "[zr_native_import] loader miss module=%s\n", nativeModuleName);
        lastError = registry->lastErrorMessage[0] != '\0' ? registry->lastErrorMessage : ZR_NULL;
        if (lastError != ZR_NULL) {
            ZrCore_GlobalState_SetModuleLoadDiagnostic(state->global,
                    "loader=native-plugin result=descriptor-load-failed module='%s' error='%s'", nativeModuleName, lastError);
        } else if (strncmp(nativeModuleName, "zr.", 3) != 0) {
            char stem[ZR_LIBRARY_MAX_PATH_LENGTH], exeDir[ZR_LIBRARY_MAX_PATH_LENGTH] = "<unavailable>";
            const SZrLibrary_Project *project = ZrLibrary_Project_GetFromGlobal(state->global);
            const char *projectDir = project && project->directory ? ZrCore_String_GetNativeString(project->directory) : "<no project>";
            const char *extra = getenv("ZR_VM_NATIVE_PATH");
            native_registry_sanitize_module_name(nativeModuleName, stem, sizeof(stem));
            native_registry_get_executable_directory(exeDir,sizeof(exeDir));
            native_registry_set_error(registry, ZR_LIB_NATIVE_REGISTRY_ERROR_LOAD,
                    "loader=native-plugin result=not-found module='%s' expected='zrvm_native_%s%s' search='%s/native; %s/native; %s'",
                    nativeModuleName, stem, native_registry_dynamic_library_extension(), projectDir, exeDir, extra ? extra : "");
        }
        return ZR_NULL;
    }

    if (descriptor->isContractOnly) {
        native_binding_trace_import(
                state,
                "[zr_native_import] contract-only module is not materialized module=%s\n",
                nativeModuleName);
        return ZR_NULL;
    }

    if (!ZrLibrary_ProviderPhase_CanConsume(
                ZrLibrary_State_GetProviderPhase(state), descriptor->providerPhase)) {
        native_registry_set_error(
                registry,
                ZR_LIB_NATIVE_REGISTRY_ERROR_PHASE_MISMATCH,
                "provider phase mismatch: module '%s' requires phase %u but host is phase %u",
                nativeModuleName,
                (unsigned)descriptor->providerPhase,
                (unsigned)ZrLibrary_State_GetProviderPhase(state));
        ZrCore_GlobalState_SetModuleLoadDiagnostic(
                state->global,
                "loader=native-plugin result=provider-phase-mismatch module='%s' required=%u actual=%u",
                nativeModuleName,
                (unsigned)descriptor->providerPhase,
                (unsigned)ZrLibrary_State_GetProviderPhase(state));
        return ZR_NULL;
    }

    native_binding_trace_import(state,
                                "[zr_native_import] loader hit module=%s descriptor=%p\n",
                                nativeModuleName,
                                (const void *)descriptor);
    {
        SZrObjectModule *loadedModule = native_registry_materialize_module(state, registry, descriptor);
        if (loadedModule == ZR_NULL && ZrCore_GlobalState_GetModuleLoadDiagnostic(state->global) == ZR_NULL) {
            lastError = registry->lastErrorMessage[0] != '\0' ? registry->lastErrorMessage : ZR_NULL;
            ZrCore_GlobalState_SetModuleLoadDiagnostic(
                    state->global,
                    "loader=native-plugin result=materialize-failed module='%s'%s%s%s",
                    nativeModuleName,
                    lastError != ZR_NULL ? " error='" : "",
                    lastError != ZR_NULL ? lastError : "",
                    lastError != ZR_NULL ? "'" : "");
        }
        return loadedModule;
    }
}
