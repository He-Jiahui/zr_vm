#include "project/project_manifest_v2.h"
#include "zr_vm_library/native_library.h"
#include "zr_vm_library/file.h"
#include "zr_vm_core/string.h"

#include <stdio.h>
#include <string.h>
#if defined(ZR_PLATFORM_WIN)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define SYSTEM_PREFIX "system:"

void *ZrLibrary_NativeLibrary_FindSymbol(void *handle, const char *name) {
    if (!handle || !name) return ZR_NULL;
#if defined(ZR_PLATFORM_WIN)
    return (void *)GetProcAddress((HMODULE)handle, name);
#else
    return dlsym(handle, name);
#endif
}

void ZrLibrary_NativeLibrary_Close(void *handle) {
    if (!handle) return;
#if defined(ZR_PLATFORM_WIN)
    FreeLibrary((HMODULE)handle);
#else
    dlclose(handle);
#endif
}

static TZrBool valid_target(const char *target) {
    if (!target || !*target || strlen(target) >= ZR_LIBRARY_MAX_PATH_LENGTH) return ZR_FALSE;
    if (strncmp(target, SYSTEM_PREFIX, sizeof(SYSTEM_PREFIX) - 1) != 0) return ZR_TRUE;
    const char *name = target + sizeof(SYSTEM_PREFIX) - 1;
    return *name && !strpbrk(name, "/\\:") && strcmp(name, ".") && strcmp(name, "..");
}

/* Validate all platforms, including those not used by this build. */
TZrBool library_project_validate_native_map(const cJSON *map) {
    if (!cJSON_IsObject(map)) return ZR_FALSE;
    const cJSON *entry, *target;
    cJSON_ArrayForEach(entry, map) {
        if (!entry->string[0] || cJSON_GetObjectItemCaseSensitive(map, entry->string) != entry) return ZR_FALSE;
        if (cJSON_IsString(entry)) {
            if (!valid_target(entry->valuestring)) return ZR_FALSE;
            continue;
        }
        if (!cJSON_IsObject(entry) || !entry->child) return ZR_FALSE;
        cJSON_ArrayForEach(target, entry) {
            if ((strcmp(target->string, "windows") && strcmp(target->string, "linux") &&
                 strcmp(target->string, "macos")) ||
                cJSON_GetObjectItemCaseSensitive(entry, target->string) != target ||
                !cJSON_IsString(target) || !valid_target(target->valuestring)) return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

EZrLibrary_NativeSource ZrLibrary_Project_ResolveNativeLibrary(
        const SZrLibrary_Project *project, EZrLibrary_NativeKind kind, const char *name,
        char *path, TZrSize capacity) {
    if (!name || !path || !capacity) return ZR_LIBRARY_NATIVE_INVALID;
    path[0] = '\0';
    if (!project) return ZR_LIBRARY_NATIVE_UNMAPPED;
    const cJSON *map = kind == ZR_LIBRARY_NATIVE_FFI ? project->ffiLibraries : project->nativePlugins;
    const cJSON *entry = cJSON_GetObjectItemCaseSensitive(map, name);
    if (!entry) return ZR_LIBRARY_NATIVE_UNMAPPED;
    if (cJSON_IsObject(entry)) {
#if defined(ZR_PLATFORM_WIN)
        entry = cJSON_GetObjectItemCaseSensitive(entry, "windows");
#elif defined(ZR_PLATFORM_DARWIN)
        entry = cJSON_GetObjectItemCaseSensitive(entry, "macos");
#elif defined(__linux__)
        entry = cJSON_GetObjectItemCaseSensitive(entry, "linux");
#else
        return ZR_LIBRARY_NATIVE_INVALID;
#endif
    }
    if (!cJSON_IsString(entry)) return ZR_LIBRARY_NATIVE_INVALID;
    const char *target = entry->valuestring;
    if (strncmp(target, SYSTEM_PREFIX, sizeof(SYSTEM_PREFIX) - 1) == 0) {
        const char *filename = target + sizeof(SYSTEM_PREFIX) - 1;
        if (strlen(filename) >= capacity) return ZR_LIBRARY_NATIVE_INVALID;
        memcpy(path, filename, strlen(filename) + 1);
        return ZR_LIBRARY_NATIVE_SYSTEM;
    }
    char joined[ZR_LIBRARY_MAX_PATH_LENGTH];
    if (!project->directory) return ZR_LIBRARY_NATIVE_INVALID;
    ZrLibrary_File_PathJoin(ZrCore_String_GetNativeString(project->directory), target, joined);
    if (!joined[0] || !ZrLibrary_File_NormalizePath(joined, path, capacity)) {
        path[0] = '\0';
        return ZR_LIBRARY_NATIVE_INVALID;
    }
    return ZR_LIBRARY_NATIVE_FILE;
}

TZrBool ZrLibrary_Project_ResolveFfiLibrary(const SZrLibrary_Project *project,
        const char *name, char *out, TZrSize capacity) {
    EZrLibrary_NativeSource source = ZrLibrary_Project_ResolveNativeLibrary(
            project, ZR_LIBRARY_NATIVE_FFI, name, out, capacity);
    if (source == ZR_LIBRARY_NATIVE_UNMAPPED) {
        if (strlen(name) >= capacity) return ZR_FALSE;
        memcpy(out, name, strlen(name) + 1);
    }
    return source != ZR_LIBRARY_NATIVE_INVALID;
}

void *ZrLibrary_NativeLibrary_Open(const char *path, EZrLibrary_NativeSource source,
                                   char *error, TZrSize errorSize) {
    if (!path || source == ZR_LIBRARY_NATIVE_INVALID) return ZR_NULL;
#if defined(ZR_PLATFORM_WIN)
    /* Resolve a mapped DLL's sibling dependencies without changing the process search path. */
    DWORD flags = source == ZR_LIBRARY_NATIVE_FILE ? LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
                : source == ZR_LIBRARY_NATIVE_SYSTEM ? LOAD_LIBRARY_SEARCH_SYSTEM32 : 0;
    HMODULE handle = LoadLibraryExA(path, NULL, flags);
    if (!handle && error && errorSize) {
        snprintf(error, errorSize, "LoadLibraryEx failed with code %lu", (unsigned long)GetLastError());
    }
    return (void *)handle;
#else
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle && error && errorSize) {
        const char *message = dlerror();
        snprintf(error, errorSize, "%s", message ? message : "dlopen failed");
    }
    return handle;
#endif
}
