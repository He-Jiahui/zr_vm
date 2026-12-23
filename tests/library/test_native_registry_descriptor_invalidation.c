#include "unity.h"

#include "path_support.h"
#include "runtime_support.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/native_registry.h"
#include "native_binding/native_binding_internal.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH
#define ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH ""
#endif

/* 模块名与 CMake 注入的插件产物配套，注册表按此名称查找 owner record。 */
static const TZrChar *kDescriptorPluginModuleName = "zr.pluginprobe";

void setUp(void) {}

void tearDown(void) {}

static TZrChar *find_last_path_separator(TZrChar *path) {
    TZrChar *forwardSlash;
    TZrChar *backSlash;

    if (path == ZR_NULL) {
        return ZR_NULL;
    }

    forwardSlash = strrchr(path, '/');
    backSlash = strrchr(path, '\\');
    if (forwardSlash == ZR_NULL) {
        return backSlash;
    }
    if (backSlash == ZR_NULL) {
        return forwardSlash;
    }
    return forwardSlash > backSlash ? forwardSlash : backSlash;
}

static const TZrChar *path_extension(const TZrChar *path) {
    const TZrChar *cursor;
    const TZrChar *lastDot = ZR_NULL;

    if (path == ZR_NULL) {
        return ZR_NULL;
    }

    for (cursor = path; *cursor != '\0'; ++cursor) {
        if (*cursor == '/' || *cursor == '\\') {
            lastDot = ZR_NULL;
            continue;
        }
        if (*cursor == '.') {
            lastDot = cursor;
        }
    }

    return lastDot;
}

static TZrBool copy_binary_file(const TZrChar *sourcePath, const TZrChar *targetPath) {
    TZrBytePtr buffer = ZR_NULL;
    TZrSize length = 0;
    FILE *file;
    size_t written;

    if (!ZrTests_ReadFileBytes(sourcePath, &buffer, &length) ||
        !ZrTests_Path_EnsureParentDirectory(targetPath)) {
        free(buffer);
        return ZR_FALSE;
    }

    file = fopen(targetPath, "wb");
    if (file == ZR_NULL) {
        free(buffer);
        return ZR_FALSE;
    }

    written = fwrite(buffer, 1u, length, file);
    fclose(file);
    free(buffer);
    return written == length ? ZR_TRUE : ZR_FALSE;
}

/* 将 CMake 构建的插件复制到项目 native 目录，触发真实 descriptor 装载路径。 */
static TZrBool prepare_descriptor_plugin_project(TZrChar *projectRoot,
                                                 TZrSize projectRootSize,
                                                 TZrChar *pluginPath,
                                                 TZrSize pluginPathSize) {
    TZrChar projectFile[ZR_TESTS_PATH_MAX];
    TZrChar nativeDirectory[ZR_TESTS_PATH_MAX];
    TZrChar pluginFileName[ZR_TESTS_PATH_MAX];
    const TZrChar *pluginExtension;
    TZrChar *lastSeparator;

    if (projectRoot == ZR_NULL || projectRootSize == 0 || pluginPath == ZR_NULL || pluginPathSize == 0 ||
        ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH[0] == '\0' ||
        !ZrTests_File_Exists(ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH) ||
        !ZrTests_Path_GetGeneratedArtifact("native_registry",
                                           "descriptor_invalidation",
                                           "project",
                                           ".zrp",
                                           projectFile,
                                           sizeof(projectFile))) {
        return ZR_FALSE;
    }

    snprintf(projectRoot, projectRootSize, "%s", projectFile);
    lastSeparator = find_last_path_separator(projectRoot);
    if (lastSeparator == ZR_NULL) {
        return ZR_FALSE;
    }
    *lastSeparator = '\0';

    pluginExtension = path_extension(ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH);
    if (pluginExtension == ZR_NULL) {
        return ZR_FALSE;
    }

    snprintf(pluginFileName, sizeof(pluginFileName), "zrvm_native_zr_pluginprobe%s", pluginExtension);
    ZrLibrary_File_PathJoin(projectRoot, "native", nativeDirectory);
    ZrLibrary_File_PathJoin(nativeDirectory, pluginFileName, pluginPath);
    return copy_binary_file(ZR_VM_DESCRIPTOR_PLUGIN_FIXTURE_INT_PATH, pluginPath);
}

/* 测试故意越过公开 API 找内部 record，以模拟 owner 引用数的失效门禁。 */
static ZrLibRegisteredModuleRecord *registered_descriptor_plugin_record(SZrGlobalState *global) {
    ZrLibrary_NativeRegistryState *registry = native_registry_get(global);
    TZrSize index;

    TEST_ASSERT_NOT_NULL(registry);
    TEST_ASSERT_TRUE(registry->moduleRecords.isValid);

    for (index = 0; index < registry->moduleRecords.length; index++) {
        ZrLibRegisteredModuleRecord *record =
                (ZrLibRegisteredModuleRecord *)(registry->moduleRecords.head +
                                                index * registry->moduleRecords.elementSize);
        if (record != ZR_NULL &&
            record->moduleName != ZR_NULL &&
            strcmp(record->moduleName, kDescriptorPluginModuleName) == 0) {
            return record;
        }
    }

    TEST_FAIL_MESSAGE("descriptor plugin module was not registered");
    return ZR_NULL;
}

/* Exercise the gate independently of the ownership observer used below. */
static void test_descriptor_plugin_invalidation_rejects_live_owner_refs(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    ZrLibRegisteredModuleRecord *record;
    ZrLibRegisteredModuleInfo info;
    const TZrChar *errorMessage;
    TZrChar projectRoot[ZR_TESTS_PATH_MAX];
    TZrChar pluginPath[ZR_TESTS_PATH_MAX];
    TZrChar sourcePath[ZR_TESTS_PATH_MAX];

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(prepare_descriptor_plugin_project(projectRoot, sizeof(projectRoot), pluginPath, sizeof(pluginPath)));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_EnsureProjectDescriptorPlugin(state, projectRoot, kDescriptorPluginModuleName));
    record = registered_descriptor_plugin_record(state->global);
    TEST_ASSERT_NOT_NULL(record->sourcePath);
    snprintf(sourcePath, sizeof(sourcePath), "%s", record->sourcePath);
    record->ownerRefCount = 1u;

    memset(&info, 0, sizeof(info));
    TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(state->global, sourcePath));
    TEST_ASSERT_EQUAL_INT(ZR_LIB_NATIVE_REGISTRY_ERROR_MODULE_IN_USE,
                          ZrLibrary_NativeRegistry_GetLastErrorCode(state->global));
    errorMessage = ZrLibrary_NativeRegistry_GetLastErrorMessage(state->global);
    TEST_ASSERT_NOT_NULL(errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(errorMessage, kDescriptorPluginModuleName));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_GetModuleInfoBySourcePath(state->global, sourcePath, &info));
    TEST_ASSERT_NOT_NULL(info.descriptor);
    TEST_ASSERT_EQUAL_STRING(kDescriptorPluginModuleName, info.moduleName);
    TEST_ASSERT_EQUAL_UINT32(1u, info.ownerRefCount);

    record->ownerRefCount = 0u;
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(state->global, sourcePath));
    TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_GetModuleInfoBySourcePath(state->global, sourcePath, &info));

    ZrTests_Runtime_State_Destroy(state);
}

typedef struct PluginSnapshot {
    const char *name;
    const char *binary;
    int answer;
    char path[ZR_TESTS_PATH_MAX];
    const ZrLibModuleDescriptor *descriptor;
    SZrObjectModule *module;
    SZrTypeValue callable;
    FZrLibBoundCallback callback;
    SZrCallBindingContract contract;
    SZrCallBindingTarget target;
    void *handle;
} PluginSnapshot;

static void *plugin_handle(SZrGlobalState *global, const char *name) {
    SZrArray *handles = &native_registry_get(global)->pluginHandles;
    for (TZrSize i = 0; i < handles->length; ++i) {
        ZrLibPluginHandleRecord *entry = ZrCore_Array_Get(handles, i);
        if (strcmp(entry->moduleName, name) == 0) return entry->handle;
    }
    return ZR_NULL;
}

static void load_plugin(SZrState *state, const char *root, PluginSnapshot *plugin) {
    char filename[128], directory[ZR_TESTS_PATH_MAX];
    const char *extension = path_extension(plugin->binary);
    TEST_ASSERT_NOT_NULL(extension);
    snprintf(filename, sizeof(filename), "zrvm_native_zircon_%s%s", plugin->name + strlen("zircon."), extension);
    ZrLibrary_File_PathJoin((TZrNativeString)root, "native", directory);
    ZrLibrary_File_PathJoin(directory, filename, plugin->path);
    TEST_ASSERT_TRUE(copy_binary_file(plugin->binary, plugin->path));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_EnsureProjectDescriptorPlugin(state, root, plugin->name));
    plugin->handle = plugin_handle(state->global, plugin->name);
    TEST_ASSERT_NOT_NULL(plugin->handle);
    plugin->descriptor = ZrLibrary_NativeRegistry_FindModule(state->global, plugin->name);
    TEST_ASSERT_NOT_NULL(plugin->descriptor);
    plugin->callback = plugin->descriptor->functions[0].callback;
    TEST_ASSERT_TRUE(plugin->callback != ZR_NULL);
    const SZrTypeValue *value = ZrLib_Module_GetExport(state, plugin->name, "answer");
    TEST_ASSERT_NOT_NULL(value);
    plugin->callable = *value;
    plugin->module = ZrLib_Module_GetLoaded(state, plugin->name);
    TEST_ASSERT_NOT_NULL(plugin->module);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global,
            (SZrClosureNative *)value->value.object, &plugin->contract));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK, ZrLibrary_NativeRegistry_ResolveCallBinding(
            state, &plugin->contract, &plugin->target, ZR_NULL));
    TEST_ASSERT_EQUAL_PTR(value->value.object, plugin->target.callableObject);
}

static void assert_live_plugin(SZrState *state, const PluginSnapshot *plugin, unsigned owners) {
    ZrLibRegisteredModuleInfo info;
    SZrCallBindingTarget target;
    SZrTypeValue result = {0};
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_GetModuleInfoBySourcePath(state->global, plugin->path, &info));
    TEST_ASSERT_EQUAL_UINT32(owners, info.ownerRefCount);
    TEST_ASSERT_EQUAL_PTR(plugin->handle, plugin_handle(state->global, plugin->name));
    TEST_ASSERT_EQUAL_PTR(plugin->descriptor, info.descriptor);
    TEST_ASSERT_TRUE(plugin->callback == info.descriptor->functions[0].callback);
    TEST_ASSERT_EQUAL_PTR(plugin->module, ZrLib_Module_GetLoaded(state, plugin->name));
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IsObjectIgnored(state->global, (SZrRawObject *)plugin->module));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK, ZrLibrary_NativeRegistry_ResolveCallBinding(
            state, &plugin->contract, &target, ZR_NULL));
    TEST_ASSERT_EQUAL_PTR(plugin->target.callableObject, target.callableObject);
    TEST_ASSERT_EQUAL_UINT64(plugin->target.targetGeneration, target.targetGeneration);
    TEST_ASSERT_TRUE(ZrCore_GarbageCollector_IsObjectIgnored(state->global, target.callableObject));
    TEST_ASSERT_TRUE(ZrLib_CallModuleExport(state, plugin->name, "answer", ZR_NULL, 0, &result));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.type);
    TEST_ASSERT_EQUAL_INT64(plugin->answer, result.value.nativeObject.nativeInt64);
}

static void check_plugin_scope(TZrBool miss) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    char root[ZR_TESTS_PATH_MAX], unused[ZR_TESTS_PATH_MAX];
    TEST_ASSERT_TRUE(prepare_descriptor_plugin_project(root, sizeof(root), unused, sizeof(unused)));
    PluginSnapshot alpha = {.name = "zircon.alpha", .binary = SCOPE_ALPHA_PATH, .answer = 17};
    PluginSnapshot beta = {.name = "zircon.beta", .binary = SCOPE_BETA_PATH, .answer = 31};
    SZrGlobalState *global = state->global;
    TZrSize roots = global->garbageCollector->ignoredObjectCount;
    load_plugin(state, root, &alpha);
    load_plugin(state, root, &beta);
    TEST_ASSERT_TRUE(alpha.handle != beta.handle);
    TEST_ASSERT_TRUE(alpha.callback != beta.callback);
    assert_live_plugin(state, &alpha, 0);
    assert_live_plugin(state, &beta, 0);
    TEST_ASSERT_EQUAL_UINT64(roots + 4, global->garbageCollector->ignoredObjectCount);
    if (miss) {
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, ZR_NULL));
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, "native/unknown.so"));
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, ""));
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        assert_live_plugin(state, &alpha, 0);
        assert_live_plugin(state, &beta, 0);
        TEST_ASSERT_EQUAL_UINT64(roots + 4, global->garbageCollector->ignoredObjectCount);
    } else {
        SZrTypeValue plain = {0}, owner = {0}, result = {0};
        SZrGcRootLease held = {0};
        ZrLibRegisteredModuleInfo info;
        ZrCore_Value_InitAsRawObject(state, &plain, (SZrRawObject *)beta.module);
        TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, &owner, &plain));
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, beta.path));
        TEST_ASSERT_EQUAL_INT(ZR_LIB_NATIVE_REGISTRY_ERROR_MODULE_IN_USE,
                ZrLibrary_NativeRegistry_GetLastErrorCode(global));
        assert_live_plugin(state, &alpha, 0);
        assert_live_plugin(state, &beta, 1);
        /* Invalidate the first entry with a borrowed path; beta has to survive both compactions. */
        TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, alpha.target.callableObject, &held));
        TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_GetModuleInfo(global, alpha.name, &info));
        TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, info.sourcePath));
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_GetModuleInfoBySourcePath(global, alpha.path, &info));
        TEST_ASSERT_NULL(plugin_handle(global, alpha.name));
        TEST_ASSERT_NULL(ZrLib_Module_GetLoaded(state, alpha.name));
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        TEST_ASSERT_FALSE(ZrLib_CallValue(state, &alpha.callable, ZR_NULL, ZR_NULL, 0, &result));
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, state->lastCallBindingError.status);
        ZrCore_Gc_RootLeaseRelease(global, &held);
        assert_live_plugin(state, &beta, 1);
        ZrCore_Ownership_ReleaseValue(state, &owner);
        ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
        assert_live_plugin(state, &beta, 0);
        TEST_ASSERT_EQUAL_UINT64(roots + 2, global->garbageCollector->ignoredObjectCount);
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, alpha.path));
        assert_live_plugin(state, &beta, 0);
        for (char *p = beta.path; *p; ++p) if (*p == '/') *p = '\\';
        TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, beta.path));
        TEST_ASSERT_NULL(plugin_handle(global, beta.name));
        TEST_ASSERT_EQUAL_UINT64(roots, global->garbageCollector->ignoredObjectCount);
    }
    ZrTests_Runtime_State_Destroy(state);
}

static void test_unknown_source_preserves_both_plugins(void) { check_plugin_scope(ZR_TRUE); }
static void test_owned_neighbor_survives_target_retirement(void) { check_plugin_scope(ZR_FALSE); }

static void share_module(SZrState *state, SZrObjectModule *module, SZrTypeValue *owner) {
    SZrTypeValue plain = {0};
    ZrCore_Value_InitAsRawObject(state, &plain, (SZrRawObject *)module);
    TEST_ASSERT_TRUE(ZrCore_Ownership_SharePlainValue(state, owner, &plain));
    TEST_ASSERT_EQUAL_PTR(module, owner->value.object);
    TEST_ASSERT_EQUAL_UINT32(1, ZrCore_Ownership_GetStrongRefCount((SZrRawObject *)module));
}

/* A retain after reload must not block the new image. A release whose retain
 * preceded reload must not remove the new image's real unload protection. */
static void check_retired_owner(TZrBool shareBeforeReload) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrGlobalState *global = state->global;
    const TZrSize roots = global->garbageCollector->ignoredObjectCount;
    char root[ZR_TESTS_PATH_MAX], unused[ZR_TESTS_PATH_MAX];
    TEST_ASSERT_TRUE(prepare_descriptor_plugin_project(root, sizeof(root), unused, sizeof(unused)));
    PluginSnapshot old = {.name = "zircon.alpha", .binary = SCOPE_ALPHA_PATH, .answer = 17};
    PluginSnapshot current = old;
    SZrGcRootLease held = {0};
    SZrTypeValue staleOwner = {0}, currentOwner = {0}, result = {0};
    load_plugin(state, root, &old);
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, (SZrRawObject *)old.module, &held));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, old.path));
    TEST_ASSERT_NULL(ZrLib_Module_GetLoaded(state, old.name));
    TEST_ASSERT_NULL(plugin_handle(global, old.name));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    if (shareBeforeReload) share_module(state, old.module, &staleOwner);
    load_plugin(state, root, &current);
    TEST_ASSERT_TRUE(current.module != old.module);
    assert_live_plugin(state, &current, 0);
    const SZrTypeValue *stale = ZrCore_Module_GetPubExport(state, old.module,
            ZrCore_String_CreateFromNative(state, "answer"));
    TEST_ASSERT_NOT_NULL(stale);
    TEST_ASSERT_FALSE(ZrLib_CallValue(state, stale, ZR_NULL, ZR_NULL, 0, &result));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, state->lastCallBindingError.status);

    if (!shareBeforeReload) {
        share_module(state, old.module, &staleOwner);
        TEST_ASSERT_EQUAL_UINT32(0, ZrLibrary_NativeRegistry_GetModuleRefCount(global, current.name));
        assert_live_plugin(state, &current, 0);
        ZrCore_Ownership_ReleaseValue(state, &staleOwner);
        assert_live_plugin(state, &current, 0);
        share_module(state, old.module, &staleOwner);
    }
    share_module(state, current.module, &currentOwner);
    assert_live_plugin(state, &current, 1);
    ZrCore_Ownership_ReleaseValue(state, &staleOwner);
    TEST_ASSERT_EQUAL_UINT32(0, ZrCore_Ownership_GetStrongRefCount(held.object));
    TEST_ASSERT_EQUAL_UINT32(1, ZrLibrary_NativeRegistry_GetModuleRefCount(global, current.name));
    TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, current.path));
    TEST_ASSERT_EQUAL_INT(ZR_LIB_NATIVE_REGISTRY_ERROR_MODULE_IN_USE,
            ZrLibrary_NativeRegistry_GetLastErrorCode(global));
    assert_live_plugin(state, &current, 1);
    ZrCore_Ownership_ReleaseValue(state, &currentOwner);
    share_module(state, old.module, &staleOwner);
    assert_live_plugin(state, &current, 0);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, current.path));
    TEST_ASSERT_NULL(plugin_handle(global, current.name));
    TEST_ASSERT_NULL(ZrLib_Module_GetLoaded(state, current.name));
    ZrCore_Ownership_ReleaseValue(state, &staleOwner);
    ZrCore_Gc_RootLeaseRelease(global, &held);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_UINT64(roots, global->garbageCollector->ignoredObjectCount);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_retired_share_does_not_block_reload(void) { check_retired_owner(ZR_FALSE); }
static void test_retired_release_cannot_cancel_current_owner(void) { check_retired_owner(ZR_TRUE); }

/* Check membership without dereferencing a possibly collected host pointer. */
static TZrBool collector_contains(SZrGarbageCollector *gc, uintptr_t address) {
    for (SZrRawObject *object = gc->gcObjectList; object; object = object->next) {
        if ((uintptr_t)object == address) return ZR_TRUE;
    }
    return ZR_FALSE;
}

static void test_retired_shared_owner_outlives_last_host_lease(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *gc = global->garbageCollector;
    const TZrSize roots = gc->ignoredObjectCount;
    char root[ZR_TESTS_PATH_MAX], unused[ZR_TESTS_PATH_MAX];
    TEST_ASSERT_TRUE(prepare_descriptor_plugin_project(root, sizeof(root), unused, sizeof(unused)));
    PluginSnapshot old = {.name = "zircon.alpha", .binary = SCOPE_ALPHA_PATH, .answer = 17};
    PluginSnapshot current = old;
    SZrGcRootLease host = {0};
    SZrTypeValue shared = {0}, activeOwner = {0}, result = {0};
    load_plugin(state, root, &old);
    const uintptr_t retired = (uintptr_t)old.module;
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, (SZrRawObject *)old.module, &host));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, old.path));
    load_plugin(state, root, &current);
    TEST_ASSERT_TRUE(current.module != old.module);
    share_module(state, old.module, &shared);
    ZrCore_Gc_RootLeaseRelease(global, &host);
    TEST_ASSERT_NULL(host.object);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_TRUE_MESSAGE(collector_contains(gc, retired), "shared retired module lost after host release");
    TEST_ASSERT_EQUAL_UINT64(roots + 3, gc->ignoredObjectCount);
    TEST_ASSERT_EQUAL_PTR(old.module, shared.value.object);
    TEST_ASSERT_EQUAL_UINT32(1, ZrCore_Ownership_GetStrongRefCount(shared.value.object));
    const SZrTypeValue *stale = ZrCore_Module_GetPubExport(state, (SZrObjectModule *)shared.value.object,
            ZrCore_String_CreateFromNative(state, "answer"));
    TEST_ASSERT_NOT_NULL(stale);
    TEST_ASSERT_FALSE(ZrLib_CallValue(state, stale, ZR_NULL, ZR_NULL, 0, &result));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, state->lastCallBindingError.status);
    assert_live_plugin(state, &current, 0);

    share_module(state, current.module, &activeOwner);
    ZrCore_Ownership_ReleaseValue(state, &shared);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_NULL(shared.type));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_FALSE(collector_contains(gc, retired));
    TEST_ASSERT_EQUAL_UINT64(roots + 2, gc->ignoredObjectCount);
    assert_live_plugin(state, &current, 1);
    TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, current.path));
    TEST_ASSERT_EQUAL_INT(ZR_LIB_NATIVE_REGISTRY_ERROR_MODULE_IN_USE,
            ZrLibrary_NativeRegistry_GetLastErrorCode(global));
    ZrCore_Ownership_ReleaseValue(state, &activeOwner);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_InvalidateDescriptorPluginSource(global, current.path));
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_EQUAL_UINT64(roots, gc->ignoredObjectCount);
    ZrTests_Runtime_State_Destroy(state);
}

static SZrTypeValue hookOwner;

static TZrBool share_in_hook(SZrState *state, SZrObjectModule *module, const ZrLibModuleDescriptor *descriptor) {
    SZrTypeValue plain = {0};
    ZR_UNUSED_PARAMETER(descriptor);
    ZrCore_Value_InitAsRawObject(state, &plain, (SZrRawObject *)module);
    return ZrCore_Ownership_SharePlainValue(state, &hookOwner, &plain);
}

static void test_owner_count_follows_committed_module(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrGlobalState *global = state->global;
    ZrLibModuleDescriptor original = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "zircon.hooked",
        .moduleVersion = "1.0.0", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
        .onMaterialize = share_in_hook
    };
    ZrLibModuleDescriptor replacement = original;
    replacement.onMaterialize = ZR_NULL;
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(global, &original));
    SZrString *name = ZrCore_String_CreateFromNative(state, "zircon.hooked");
    SZrObjectModule *module = ZrCore_Module_ImportByPath(state, name);
    TEST_ASSERT_NOT_NULL(module);
    TEST_ASSERT_EQUAL_PTR(module, hookOwner.value.object);
    TEST_ASSERT_EQUAL_UINT32(1, ZrLibrary_NativeRegistry_GetModuleRefCount(global, original.moduleName));
    SZrGcRootLease held = {0};
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, (SZrRawObject *)module, &held));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(global, &replacement));
    TEST_ASSERT_EQUAL_UINT32(0, ZrLibrary_NativeRegistry_GetModuleRefCount(global, original.moduleName));
    ZrCore_Ownership_ReleaseValue(state, &hookOwner);
    ZrCore_Gc_RootLeaseRelease(global, &held);
    ZrTests_Runtime_State_Destroy(state);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_descriptor_plugin_invalidation_rejects_live_owner_refs);
    RUN_TEST(test_unknown_source_preserves_both_plugins);
    RUN_TEST(test_owned_neighbor_survives_target_retirement);
    RUN_TEST(test_retired_share_does_not_block_reload);
    RUN_TEST(test_retired_release_cannot_cancel_current_owner);
    RUN_TEST(test_retired_shared_owner_outlives_last_host_lease);
    RUN_TEST(test_owner_count_follows_committed_module);
    return UNITY_END();
}
