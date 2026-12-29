#include "project/project_manifest_v2.h"

#include "zr_vm_common/zr_version_info.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"
#include "zr_vm_library/file.h"

static TZrBool library_project_manifest_v2_has_required_string(cJSON *manifestJson, const TZrChar *fieldName) {
    cJSON *field;

    if (manifestJson == ZR_NULL || fieldName == ZR_NULL) {
        return ZR_FALSE;
    }

    field = cJSON_GetObjectItemCaseSensitive(manifestJson, fieldName);
    return cJSON_IsString(field) && field->valuestring != ZR_NULL && field->valuestring[0] != '\0';
}

/* v3 inherits v2 declarations and introduces the runtime memory policy. */
TZrBool library_project_manifest_validate_version(cJSON *manifestJson, TZrUInt32 *outManifestVersion) {
    cJSON *manifestVersionJson;
    TZrUInt32 manifestVersion;

    if (manifestJson == ZR_NULL || outManifestVersion == ZR_NULL || !cJSON_IsObject(manifestJson)) {
        return ZR_FALSE;
    }

    manifestVersionJson = cJSON_GetObjectItemCaseSensitive(manifestJson, "manifestVersion");
    if (manifestVersionJson == ZR_NULL) {
        *outManifestVersion = 1u;
        return ZR_TRUE;
    }
    if (!cJSON_IsNumber(manifestVersionJson) ||
        (manifestVersionJson->valueint < 1 || manifestVersionJson->valueint > 3) ||
        manifestVersionJson->valuedouble != (double)manifestVersionJson->valueint) {
        return ZR_FALSE;
    }

    manifestVersion = (TZrUInt32)manifestVersionJson->valueint;
    *outManifestVersion = manifestVersion;
    return ZR_TRUE;
}

EZrLibrary_ProjectMemoryPolicy library_project_manifest_memory_policy(cJSON *manifestJson,
                                                                      TZrUInt32 *outManifestVersion) {
    cJSON *entry;
    cJSON *strict = ZR_NULL;
    TZrBool hasTyping = ZR_FALSE;
    TZrBool hasLanguage = ZR_FALSE;
    TZrBool hasVersion = ZR_FALSE;
    TZrUInt32 version = 0u;
    if (!library_project_manifest_validate_version(manifestJson, &version) ||
        (version >= 2u && !library_project_manifest_v2_validate_base(manifestJson))) {
        return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
    }
    cJSON_ArrayForEach(entry, manifestJson) {
        if (strcmp(entry->string, "manifestVersion") == 0) {
            if (hasVersion) {
                return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
            }
            hasVersion = ZR_TRUE;
        } else if (strcmp(entry->string, "ffiLibraries") == 0 || strcmp(entry->string, "nativePlugins") == 0) {
            if (cJSON_GetObjectItemCaseSensitive(manifestJson, entry->string) != entry ||
                !library_project_validate_native_map(entry)) {
                return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
            }
        } else if (strcmp(entry->string, "typing") == 0) {
            if (hasTyping || !cJSON_IsString(entry) || !entry->valuestring ||
                (strcmp(entry->valuestring, "strict") && strcmp(entry->valuestring, "gradual")))
                return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
            hasTyping = ZR_TRUE;
        } else if (strcmp(entry->string, "languageVersion") == 0) {
            if (hasLanguage || !cJSON_IsString(entry) || strcmp(entry->valuestring, ZR_LANGUAGE_VERSION) != 0)
                return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
            hasLanguage = ZR_TRUE;
        } else if (strcmp(entry->string, "StrictNoGC") == 0) {
            if (strict != ZR_NULL || !cJSON_IsBool(entry)) {
                return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
            }
            strict = entry;
        }
    }
    if (cJSON_IsTrue(strict) && version < 3u) {
        return ZR_LIBRARY_PROJECT_MEMORY_POLICY_INVALID;
    }
    if (outManifestVersion != ZR_NULL) {
        *outManifestVersion = version;
    }
    return cJSON_IsTrue(strict) ? ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC
                               : ZR_LIBRARY_PROJECT_MEMORY_POLICY_MANAGED;
}

EZrLibrary_ProjectMemoryPolicy ZrLibrary_Project_InspectMemoryPolicy(const TZrChar *manifest) {
    cJSON *json = manifest != ZR_NULL ? cJSON_ParseWithOpts(manifest, ZR_NULL, 1) : ZR_NULL;
    EZrLibrary_ProjectMemoryPolicy result = library_project_manifest_memory_policy(json, ZR_NULL);
    cJSON_Delete(json);
    return result;
}

TZrNativeString library_project_manifest_read_file(TZrNativeString path) {
    SZrLibrary_File_StreamOpenResult stream;
    TZrNativeString buffer = ZR_NULL;
    TZrInt64 length = 0;
    TZrSize offset = 0u;
    if (ZrLibrary_File_Exist(path) != ZR_LIBRARY_FILE_IS_FILE ||
        !ZrLibrary_File_OpenHandle(path, "rb", &stream)) {
        return ZR_NULL;
    }
    if (ZrLibrary_File_GetHandleLength(stream.handle, &length) && length > 0 &&
        (uintmax_t)length < SIZE_MAX) {
        buffer = malloc((TZrSize)length + 1u);
    }
    if (buffer != ZR_NULL) {
        TZrSize count;
        TZrChar extra;
        while (offset < (TZrSize)length) {
            if (!ZrLibrary_File_ReadHandle(stream.handle, buffer + offset, (TZrSize)length - offset, &count) ||
                count == 0u) {
                break;
            }
            offset += count;
        }
        if (offset != (TZrSize)length || memchr(buffer, '\0', offset) != ZR_NULL ||
            !ZrLibrary_File_ReadHandle(stream.handle, &extra, 1u, &count) || count != 0u) {
            free(buffer);
            buffer = ZR_NULL;
        } else {
            buffer[offset] = '\0';
        }
    }
    (void)ZrLibrary_File_CloseHandle(stream.handle);
    return buffer;
}

EZrLibrary_ProjectMemoryPolicy ZrLibrary_Project_InspectFileMemoryPolicy(TZrNativeString path) {
    TZrNativeString manifest = library_project_manifest_read_file(path);
    EZrLibrary_ProjectMemoryPolicy result = ZrLibrary_Project_InspectMemoryPolicy(manifest);
    free(manifest);
    return result;
}

TZrBool ZrLibrary_Project_ReadStrictRuntimePaths(TZrNativeString path, TZrChar *binaryRoot,
                                                 TZrSize binaryRootSize, TZrChar *entry, TZrSize entrySize) {
    TZrNativeString text;
    TZrChar directory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar joined[ZR_LIBRARY_MAX_PATH_LENGTH];
    cJSON *manifest;
    const TZrChar *entryName;
    const TZrChar *binaryName;
    TZrBool success = ZR_FALSE;
    if (!path || !binaryRoot || !binaryRootSize || !entry || !entrySize) return ZR_FALSE;
    binaryRoot[0] = entry[0] = '\0';
    text = library_project_manifest_read_file(path);
    if (!text) return ZR_FALSE;
    manifest = cJSON_ParseWithOpts(text, ZR_NULL, 1);
    free(text);
    if (library_project_manifest_memory_policy(manifest, ZR_NULL) != ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC ||
        !ZrLibrary_File_GetDirectory(path, directory)) goto done;
    entryName = cJSON_GetObjectItemCaseSensitive(manifest, "entry")->valuestring;
    binaryName = cJSON_GetObjectItemCaseSensitive(manifest, "binary")->valuestring;
    ZrLibrary_File_PathJoin(directory, binaryName, joined);
    if (!joined[0] || strlen(joined) >= binaryRootSize ||
        !ZrLibrary_Project_NormalizeModuleKey(entryName, entry, entrySize)) goto done;
    memcpy(binaryRoot, joined, strlen(joined) + 1);
    success = ZR_TRUE;
done:
    cJSON_Delete(manifest);
    return success;
}

/* v2 项目构造需先具备非空基础定位字段，再建立声明数组。 */
const char *library_project_manifest_missing_field(cJSON *manifestJson, TZrUInt32 version) {
    static const char *const fields[] = {"name", "version", "kind", "source", "binary", "entry"};
    for (size_t i = version < 2u ? 3u : 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (!library_project_manifest_v2_has_required_string(manifestJson, fields[i])) return fields[i];
    }
    return ZR_NULL;
}

TZrBool library_project_manifest_v2_validate_base(cJSON *manifestJson) {
    return library_project_manifest_missing_field(manifestJson, 2u) == ZR_NULL;
}

static const TZrChar *library_project_manifest_v2_string_text(const SZrString *value) {
    return value != ZR_NULL ? ZrCore_String_GetNativeString(value) : ZR_NULL;
}

static TZrBool library_project_manifest_v2_parse_specifier(const TZrChar *literal,
                                                            SZrLibrary_ModuleSpecifier *outSpecifier) {
    TZrChar errorBuffer[ZR_LIBRARY_MAX_PATH_LENGTH];

    memset(errorBuffer, 0, sizeof(errorBuffer));
    return ZrLibrary_ModuleSpecifier_Parse(literal, outSpecifier, errorBuffer, sizeof(errorBuffer));
}

/* 声明的包身份只能是 @ 包根，不能用子模块名代替根。 */
static TZrBool library_project_manifest_v2_parse_package_root(const TZrChar *literal,
                                                               SZrLibrary_ModuleIdentity *outIdentity) {
    SZrLibrary_ModuleSpecifier specifier;

    if (literal == ZR_NULL || outIdentity == ZR_NULL ||
        !library_project_manifest_v2_parse_specifier(literal, &specifier) ||
        specifier.kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE ||
        specifier.identity.segments[0] != '\0') {
        return ZR_FALSE;
    }

    *outIdentity = specifier.identity;
    return ZR_TRUE;
}

/* 别名表键只能声明 # 根，子段留给 import 请求拼接。 */
static TZrBool library_project_manifest_v2_parse_alias_root(const TZrChar *literal) {
    SZrLibrary_ModuleSpecifier specifier;

    return literal != ZR_NULL &&
           library_project_manifest_v2_parse_specifier(literal, &specifier) &&
           specifier.kind == ZR_LIBRARY_MODULE_SPECIFIER_KIND_ALIAS &&
           specifier.identity.segments[0] == '\0';
}

/* 限制别名目标类别，避免递归别名与相对目标引入不确定绑定；包目标必须是根。 */
static TZrBool library_project_manifest_v2_alias_target_is_supported(const SZrLibrary_ModuleSpecifier *target) {
    if (target == ZR_NULL ||
        target->kind == ZR_LIBRARY_MODULE_SPECIFIER_KIND_ALIAS ||
        target->kind == ZR_LIBRARY_MODULE_SPECIFIER_KIND_RELATIVE ||
        target->kind == ZR_LIBRARY_MODULE_SPECIFIER_KIND_INVALID) {
        return ZR_FALSE;
    }

    return target->kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE || target->identity.segments[0] == '\0';
}

/* 包公开键以根或根内子段表示，拒绝导出根外位置并归一供去重。 */
static TZrBool library_project_manifest_v2_export_key_to_canonical(const TZrChar *rawKey,
                                                                    TZrChar *outKey,
                                                                    TZrSize outKeySize) {
    SZrLibrary_ModuleSpecifier keySpecifier;
    int written;

    if (rawKey == ZR_NULL || outKey == ZR_NULL || outKeySize == 0u) {
        return ZR_FALSE;
    }
    if (strcmp(rawKey, ".") == 0) {
        if (outKeySize < 2u) {
            return ZR_FALSE;
        }
        outKey[0] = '.';
        outKey[1] = '\0';
        return ZR_TRUE;
    }
    if (strncmp(rawKey, "./", 2u) != 0 || rawKey[2] == '\0' ||
        !library_project_manifest_v2_parse_specifier(rawKey + 2u, &keySpecifier) ||
        keySpecifier.kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_WORKSPACE) {
        return ZR_FALSE;
    }

    written = snprintf(outKey, outKeySize, "./%s", keySpecifier.identity.segments);
    return written >= 0 && (TZrSize)written < outKeySize;
}

/* v2 别名保存已解析目标，数组归项目持有；重复根不能靠声明顺序覆盖。 */
static TZrBool library_project_manifest_v2_parse_aliases(SZrState *state,
                                                          SZrLibrary_Project *project,
                                                          cJSON *manifestJson) {
    cJSON *aliasesJson;
    cJSON *aliasJson;
    TZrSize count = 0u;
    TZrSize index = 0u;

    aliasesJson = cJSON_GetObjectItemCaseSensitive(manifestJson, "aliases");
    if (aliasesJson == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!cJSON_IsObject(aliasesJson)) {
        return ZR_FALSE;
    }
    cJSON_ArrayForEach(aliasJson, aliasesJson) {
        count++;
    }
    if (count == 0u) {
        return ZR_TRUE;
    }

    project->manifestAliases = (SZrLibrary_ProjectManifestAlias *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*project->manifestAliases) * count,
            ZR_MEMORY_NATIVE_TYPE_PROJECT);
    if (project->manifestAliases == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(project->manifestAliases, 0, sizeof(*project->manifestAliases) * count);
    project->manifestAliasCapacity = count;

    cJSON_ArrayForEach(aliasJson, aliasesJson) {
        SZrLibrary_ProjectManifestAlias *alias = &project->manifestAliases[index];
        SZrLibrary_ModuleSpecifier target;
        TZrSize priorIndex;

        if (aliasJson->string == ZR_NULL || !cJSON_IsString(aliasJson) || aliasJson->valuestring == ZR_NULL ||
            !library_project_manifest_v2_parse_alias_root(aliasJson->string) ||
            !library_project_manifest_v2_parse_specifier(aliasJson->valuestring, &target) ||
            !library_project_manifest_v2_alias_target_is_supported(&target)) {
            return ZR_FALSE;
        }
        for (priorIndex = 0u; priorIndex < index; priorIndex++) {
            const TZrChar *priorRoot = library_project_manifest_v2_string_text(project->manifestAliases[priorIndex].root);
            if (priorRoot != ZR_NULL && strcmp(priorRoot, aliasJson->string) == 0) {
                return ZR_FALSE;
            }
        }

        alias->root = ZrCore_String_CreateTryHitCache(state, aliasJson->string);
        if (alias->root == ZR_NULL) {
            return ZR_FALSE;
        }
        alias->target = target;
        index++;
    }
    project->manifestAliasCount = index;
    return ZR_TRUE;
}

/* 本包导出只能指工作区身份，公开键须唯一，保证显式包边界。 */
static TZrBool library_project_manifest_v2_parse_package(SZrState *state,
                                                          SZrLibrary_Project *project,
                                                          cJSON *manifestJson) {
    cJSON *packageJson;
    cJSON *nameJson;
    cJSON *exportsJson;
    cJSON *exportJson;
    TZrSize count = 0u;
    TZrSize index = 0u;

    packageJson = cJSON_GetObjectItemCaseSensitive(manifestJson, "package");
    if (packageJson == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!cJSON_IsObject(packageJson)) {
        return ZR_FALSE;
    }
    nameJson = cJSON_GetObjectItemCaseSensitive(packageJson, "name");
    exportsJson = cJSON_GetObjectItemCaseSensitive(packageJson, "exports");
    if (!cJSON_IsString(nameJson) || nameJson->valuestring == ZR_NULL ||
        !library_project_manifest_v2_parse_package_root(nameJson->valuestring, &project->packageIdentity) ||
        !cJSON_IsObject(exportsJson)) {
        return ZR_FALSE;
    }
    cJSON_ArrayForEach(exportJson, exportsJson) {
        count++;
    }
    if (count == 0u) {
        return ZR_FALSE;
    }

    project->packageExports = (SZrLibrary_ProjectPackageExport *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*project->packageExports) * count,
            ZR_MEMORY_NATIVE_TYPE_PROJECT);
    if (project->packageExports == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(project->packageExports, 0, sizeof(*project->packageExports) * count);
    project->packageExportCapacity = count;

    cJSON_ArrayForEach(exportJson, exportsJson) {
        SZrLibrary_ProjectPackageExport *projectExport = &project->packageExports[index];
        SZrLibrary_ModuleSpecifier target;
        TZrChar canonicalKey[ZR_LIBRARY_MAX_PATH_LENGTH];
        TZrSize priorIndex;

        if (exportJson->string == ZR_NULL || !cJSON_IsString(exportJson) || exportJson->valuestring == ZR_NULL ||
            !library_project_manifest_v2_export_key_to_canonical(exportJson->string,
                                                                  canonicalKey,
                                                                  sizeof(canonicalKey)) ||
            !library_project_manifest_v2_parse_specifier(exportJson->valuestring, &target) ||
            target.kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_WORKSPACE) {
            return ZR_FALSE;
        }
        for (priorIndex = 0u; priorIndex < index; priorIndex++) {
            const TZrChar *priorKey = library_project_manifest_v2_string_text(project->packageExports[priorIndex].key);
            if (priorKey != ZR_NULL && strcmp(priorKey, canonicalKey) == 0) {
                return ZR_FALSE;
            }
        }

        projectExport->key = ZrCore_String_CreateTryHitCache(state, canonicalKey);
        if (projectExport->key == ZR_NULL) {
            return ZR_FALSE;
        }
        projectExport->target = target;
        index++;
    }
    project->packageExportCount = index;
    return ZR_TRUE;
}

/* 每条依赖必须恰有一种来源与非空版本要求，以便锁文件核对。 */
static TZrBool library_project_manifest_v2_parse_dependency_source(
        SZrState *state,
        cJSON *dependencyJson,
        SZrLibrary_ProjectManifestDependency *outDependency) {
    cJSON *field;
    cJSON *sourceJson = ZR_NULL;
    EZrLibrary_ProjectManifestDependencySourceKind sourceKind =
            ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_PATH;
    TZrSize sourceCount = 0u;
    TZrSize versionCount = 0u;

    cJSON_ArrayForEach(field, dependencyJson) {
        if (field->string == ZR_NULL ||
            (strcmp(field->string, "version") != 0 &&
             strcmp(field->string, "path") != 0 &&
             strcmp(field->string, "registry") != 0 &&
             strcmp(field->string, "git") != 0)) {
            return ZR_FALSE;
        }
        if (!cJSON_IsString(field) || field->valuestring == ZR_NULL ||
            field->valuestring[0] == '\0') {
            return ZR_FALSE;
        }
        if (strcmp(field->string, "version") == 0) {
            versionCount++;
            continue;
        }
        sourceCount++;
        sourceJson = field;
        if (strcmp(field->string, "path") == 0) {
            sourceKind = ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_PATH;
        } else if (strcmp(field->string, "registry") == 0) {
            sourceKind = ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_REGISTRY;
        } else {
            sourceKind = ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_GIT;
        }
    }
    field = cJSON_GetObjectItemCaseSensitive(dependencyJson, "version");
    if (!cJSON_IsString(field) || field->valuestring == ZR_NULL || field->valuestring[0] == '\0' ||
        versionCount != 1u || sourceCount != 1u || sourceJson == ZR_NULL) {
        return ZR_FALSE;
    }

    outDependency->versionRequirement = ZrCore_String_CreateTryHitCache(state, field->valuestring);
    outDependency->source = ZrCore_String_CreateTryHitCache(state, sourceJson->valuestring);
    if (outDependency->versionRequirement == ZR_NULL || outDependency->source == ZR_NULL) {
        return ZR_FALSE;
    }
    outDependency->sourceKind = sourceKind;
    return ZR_TRUE;
}

/* runtime 与 build 依赖分别建表；同 phase 不允许重复包，失败交项目清理原生数组。 */
static TZrBool library_project_manifest_v2_parse_dependency_collection(
        SZrState *state,
        cJSON *manifestJson,
        const TZrChar *fieldName,
        SZrLibrary_ProjectManifestDependency **outDependencies,
        TZrSize *outDependencyCount,
        TZrSize *outDependencyCapacity) {
    cJSON *dependenciesJson;
    cJSON *dependencyJson;
    cJSON *manifestField;
    SZrLibrary_ProjectManifestDependency *dependencies;
    TZrSize sectionCount = 0u;
    TZrSize count = 0u;
    TZrSize index = 0u;

    if (state == ZR_NULL || state->global == ZR_NULL || manifestJson == ZR_NULL ||
        fieldName == ZR_NULL || outDependencies == ZR_NULL ||
        outDependencyCount == ZR_NULL || outDependencyCapacity == ZR_NULL) {
        return ZR_FALSE;
    }
    cJSON_ArrayForEach(manifestField, manifestJson) {
        if (manifestField->string != ZR_NULL &&
            strcmp(manifestField->string, fieldName) == 0) {
            sectionCount++;
        }
    }
    if (sectionCount == 0u) {
        return ZR_TRUE;
    }
    if (sectionCount != 1u) {
        return ZR_FALSE;
    }
    dependenciesJson = cJSON_GetObjectItemCaseSensitive(manifestJson, fieldName);
    if (!cJSON_IsObject(dependenciesJson)) {
        return ZR_FALSE;
    }
    cJSON_ArrayForEach(dependencyJson, dependenciesJson) {
        count++;
    }
    if (count == 0u) {
        return ZR_TRUE;
    }
    if (count > SIZE_MAX / sizeof(*dependencies)) {
        return ZR_FALSE;
    }

    dependencies = (SZrLibrary_ProjectManifestDependency *)ZrCore_Memory_RawMallocWithType(
            state->global,
            sizeof(*dependencies) * count,
            ZR_MEMORY_NATIVE_TYPE_PROJECT);
    if (dependencies == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(dependencies, 0, sizeof(*dependencies) * count);
    *outDependencies = dependencies;
    *outDependencyCapacity = count;

    cJSON_ArrayForEach(dependencyJson, dependenciesJson) {
        SZrLibrary_ProjectManifestDependency *dependency = &dependencies[index];
        TZrSize priorIndex;

        if (dependencyJson->string == ZR_NULL || !cJSON_IsObject(dependencyJson) ||
            !library_project_manifest_v2_parse_package_root(dependencyJson->string, &dependency->packageIdentity) ||
            !library_project_manifest_v2_parse_dependency_source(state, dependencyJson, dependency)) {
            return ZR_FALSE;
        }
        for (priorIndex = 0u; priorIndex < index; priorIndex++) {
            if (strcmp(dependencies[priorIndex].packageIdentity.packageName,
                       dependency->packageIdentity.packageName) == 0) {
                return ZR_FALSE;
            }
        }
        index++;
    }
    *outDependencyCount = index;
    return ZR_TRUE;
}
/* 运行和构建依赖分属不同 provider phase，清单解析保留两个独立集合。 */
static TZrBool library_project_manifest_v2_parse_dependencies(SZrState *state,
                                                               SZrLibrary_Project *project,
                                                               cJSON *manifestJson) {
    return library_project_manifest_v2_parse_dependency_collection(
                   state,
                   manifestJson,
                   "dependencies",
                   &project->manifestDependencies,
                   &project->manifestDependencyCount,
                   &project->manifestDependencyCapacity) &&
           library_project_manifest_v2_parse_dependency_collection(
                   state,
                   manifestJson,
                   "buildDependencies",
                   &project->manifestBuildDependencies,
                   &project->manifestBuildDependencyCount,
                   &project->manifestBuildDependencyCapacity);
}

static TZrBool library_project_manifest_v2_declares_package(const SZrLibrary_Project *project,
                                                            const TZrChar *packageName) {
    TZrSize index;

    if (project == ZR_NULL || packageName == ZR_NULL || packageName[0] == '\0') {
        return ZR_FALSE;
    }
    if (project->packageIdentity.domain == ZR_LIBRARY_MODULE_DOMAIN_PACKAGE &&
        strcmp(project->packageIdentity.packageName, packageName) == 0) {
        return ZR_TRUE;
    }
    for (index = 0u; index < project->manifestDependencyCount; index++) {
        if (strcmp(project->manifestDependencies[index].packageIdentity.packageName, packageName) == 0) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* runtime 别名只能指本包或 runtime dependencies，buildDependencies 不扩大运行导入域。 */
static TZrBool library_project_manifest_v2_validate_alias_package_targets(const SZrLibrary_Project *project) {
    TZrSize index;

    if (project == ZR_NULL) {
        return ZR_FALSE;
    }
    for (index = 0u; index < project->manifestAliasCount; index++) {
        const SZrLibrary_ModuleSpecifier *target = &project->manifestAliases[index].target;

        if (target->kind == ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE &&
            !library_project_manifest_v2_declares_package(project, target->identity.packageName)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 只有目录和项目归档定位符能拼子项，单个 .zr/.zrm 文件不能作为模块目录。 */
static TZrBool library_project_manifest_v2_append_file_alias_suffix(const TZrChar *baseLocator,
                                                                     const TZrChar *suffix,
                                                                     TZrChar *outLocator,
                                                                     TZrSize outLocatorSize) {
    TZrChar pathSuffix[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *pathTail;
    const TZrChar *extension;
    TZrSize index;
    TZrSize baseLength;
    int written;

    if (baseLocator == ZR_NULL || suffix == ZR_NULL || outLocator == ZR_NULL || outLocatorSize == 0u ||
        baseLocator[0] == '\0' || suffix[0] == '\0') {
        return ZR_FALSE;
    }
    pathTail = strrchr(baseLocator, '/');
    pathTail = pathTail == ZR_NULL ? baseLocator : pathTail + 1u;
    extension = strrchr(pathTail, '.');
    if (extension != ZR_NULL && strcmp(extension, ".zrp") != 0) {
        return ZR_FALSE;
    }
    if (strlen(suffix) + 1u > sizeof(pathSuffix)) {
        return ZR_FALSE;
    }
    strcpy(pathSuffix, suffix);
    for (index = 0u; pathSuffix[index] != '\0'; index++) {
        if (pathSuffix[index] == '.') {
            pathSuffix[index] = '/';
        }
    }

    baseLength = strlen(baseLocator);
    written = snprintf(outLocator,
                       outLocatorSize,
                       "%s%s%s",
                       baseLocator,
                       baseLocator[baseLength - 1u] == '/' ? "" : "/",
                       pathSuffix);
    return written >= 0 && (TZrSize)written < outLocatorSize;
}

/* 项目失败回滚和析构共享清理，原生数组及锁字符串连续块释放，GC 字符串仍归 VM。 */
void library_project_manifest_v2_free_declarations(SZrGlobalState *global,
                                                    SZrLibrary_Project *project) {
    if (global == ZR_NULL || project == ZR_NULL) {
        return;
    }
    if (project->manifestAliases != ZR_NULL && project->manifestAliasCapacity > 0u) {
        ZrCore_Memory_RawFreeWithType(global,
                                      project->manifestAliases,
                                      sizeof(*project->manifestAliases) * project->manifestAliasCapacity,
                                      ZR_MEMORY_NATIVE_TYPE_PROJECT);
    }
    if (project->packageExports != ZR_NULL && project->packageExportCapacity > 0u) {
        ZrCore_Memory_RawFreeWithType(global,
                                      project->packageExports,
                                      sizeof(*project->packageExports) * project->packageExportCapacity,
                                      ZR_MEMORY_NATIVE_TYPE_PROJECT);
    }
    if (project->manifestDependencies != ZR_NULL && project->manifestDependencyCapacity > 0u) {
        ZrCore_Memory_RawFreeWithType(global,
                                      project->manifestDependencies,
                                      sizeof(*project->manifestDependencies) * project->manifestDependencyCapacity,
                                      ZR_MEMORY_NATIVE_TYPE_PROJECT);
    }
    if (project->manifestBuildDependencies != ZR_NULL &&
        project->manifestBuildDependencyCapacity > 0u) {
        ZrCore_Memory_RawFreeWithType(
                global,
                project->manifestBuildDependencies,
                sizeof(*project->manifestBuildDependencies) *
                        project->manifestBuildDependencyCapacity,
                ZR_MEMORY_NATIVE_TYPE_PROJECT);
    }
    if (project->manifestDependencyLockEntries != ZR_NULL &&
        project->manifestDependencyLockStorageSize > 0u) {
        ZrCore_Memory_RawFreeWithType(
                global,
                project->manifestDependencyLockEntries,
                project->manifestDependencyLockStorageSize,
                ZR_MEMORY_NATIVE_TYPE_PROJECT);
    }
    project->manifestAliases = ZR_NULL;
    project->manifestAliasCount = 0u;
    project->manifestAliasCapacity = 0u;
    memset(&project->packageIdentity, 0, sizeof(project->packageIdentity));
    project->packageExports = ZR_NULL;
    project->packageExportCount = 0u;
    project->packageExportCapacity = 0u;
    project->manifestDependencies = ZR_NULL;
    project->manifestDependencyCount = 0u;
    project->manifestDependencyCapacity = 0u;
    project->manifestBuildDependencies = ZR_NULL;
    project->manifestBuildDependencyCount = 0u;
    project->manifestBuildDependencyCapacity = 0u;
    project->manifestDependencyLockEntries = ZR_NULL;
    project->manifestDependencyLockEntryCount = 0u;
    project->manifestDependencyLockStorageSize = 0u;
}

/* v2 声明拒绝旧版字段并在失败时回滚，避免半成品状态混入项目。 */
TZrBool library_project_manifest_v2_parse_declarations(SZrState *state,
                                                        SZrLibrary_Project *project,
                                                        cJSON *manifestJson) {
    if (state == ZR_NULL || state->global == ZR_NULL || project == ZR_NULL || manifestJson == ZR_NULL ||
        project->manifestVersion < 2u || !cJSON_IsObject(manifestJson) ||
        cJSON_GetObjectItemCaseSensitive(manifestJson, "pathAliases") != ZR_NULL ||
        cJSON_GetObjectItemCaseSensitive(manifestJson, "references") != ZR_NULL ||
        cJSON_GetObjectItemCaseSensitive(manifestJson, "dependency") != ZR_NULL ||
        cJSON_GetObjectItemCaseSensitive(manifestJson, "local") != ZR_NULL) {
        return ZR_FALSE;
    }

    if (!library_project_manifest_v2_parse_aliases(state, project, manifestJson) ||
        !library_project_manifest_v2_parse_package(state, project, manifestJson) ||
        !library_project_manifest_v2_parse_dependencies(state, project, manifestJson) ||
        !library_project_manifest_v2_validate_alias_package_targets(project)) {
        library_project_manifest_v2_free_declarations(state->global, project);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* 按声明根替换请求并保留子段，输出容量不足时失败。
 * TODO: 当前 production 未直接调用此接口；需追踪 v2 import 的实际 canonicalization 链，确认别名声明已消费。 */
ZR_LIBRARY_API TZrBool ZrLibrary_Project_ResolveManifestAlias(
        const SZrLibrary_Project *project,
        const SZrLibrary_ModuleSpecifier *aliasSpecifier,
        SZrLibrary_ModuleSpecifier *outTargetSpecifier) {
    TZrSize index;

    if (outTargetSpecifier != ZR_NULL) {
        memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
    }
    if (project == ZR_NULL || aliasSpecifier == ZR_NULL || outTargetSpecifier == ZR_NULL ||
        aliasSpecifier->kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_ALIAS) {
        return ZR_FALSE;
    }

    for (index = 0u; index < project->manifestAliasCount; index++) {
        const SZrLibrary_ProjectManifestAlias *alias = &project->manifestAliases[index];
        const TZrChar *root = library_project_manifest_v2_string_text(alias->root);

        if (root != ZR_NULL && root[0] == '#' && strcmp(root + 1u, aliasSpecifier->aliasRoot) == 0) {
            *outTargetSpecifier = alias->target;
            if (aliasSpecifier->identity.segments[0] == '\0') {
                return ZR_TRUE;
            }
            switch (outTargetSpecifier->kind) {
            case ZR_LIBRARY_MODULE_SPECIFIER_KIND_OFFICIAL_NATIVE:
            case ZR_LIBRARY_MODULE_SPECIFIER_KIND_REGISTERED_NATIVE:
            case ZR_LIBRARY_MODULE_SPECIFIER_KIND_WORKSPACE: {
                int written = snprintf(outTargetSpecifier->identity.segments,
                                       sizeof(outTargetSpecifier->identity.segments),
                                       "%s.%s",
                                       alias->target.identity.segments,
                                       aliasSpecifier->identity.segments);

                if (written < 0 || (TZrSize)written >= sizeof(outTargetSpecifier->identity.segments)) {
                    memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
                    return ZR_FALSE;
                }
                return ZR_TRUE;
            }
            case ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE: {
                int written = snprintf(outTargetSpecifier->identity.segments,
                                       sizeof(outTargetSpecifier->identity.segments),
                                       "%s",
                                       aliasSpecifier->identity.segments);

                if (written < 0 || (TZrSize)written >= sizeof(outTargetSpecifier->identity.segments)) {
                    memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
                    return ZR_FALSE;
                }
                return ZR_TRUE;
            }
            case ZR_LIBRARY_MODULE_SPECIFIER_KIND_FILE:
                if (library_project_manifest_v2_append_file_alias_suffix(alias->target.locator,
                                                                          aliasSpecifier->identity.segments,
                                                                          outTargetSpecifier->locator,
                                                                          sizeof(outTargetSpecifier->locator))) {
                    return ZR_TRUE;
                }
                memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
                return ZR_FALSE;
            default:
                memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
                return ZR_FALSE;
            }
        }
    }
    return ZR_FALSE;
}

/* 本包 import 仅匹配显式公开键，未导出的内部模块不得由此解析。
 * TODO: 当前 production 未直接调用此接口；需追踪 v2 import 的实际 canonicalization 链，确认导出表边界已落实。 */
ZR_LIBRARY_API TZrBool ZrLibrary_Project_ResolvePackageExport(
        const SZrLibrary_Project *project,
        const SZrLibrary_ModuleSpecifier *packageSpecifier,
        SZrLibrary_ModuleSpecifier *outTargetSpecifier) {
    TZrChar exportKey[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize index;
    int written;

    if (outTargetSpecifier != ZR_NULL) {
        memset(outTargetSpecifier, 0, sizeof(*outTargetSpecifier));
    }
    if (project == ZR_NULL || packageSpecifier == ZR_NULL || outTargetSpecifier == ZR_NULL ||
        packageSpecifier->kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE ||
        project->packageIdentity.domain != ZR_LIBRARY_MODULE_DOMAIN_PACKAGE ||
        strcmp(project->packageIdentity.packageName, packageSpecifier->identity.packageName) != 0) {
        return ZR_FALSE;
    }

    if (packageSpecifier->identity.segments[0] == '\0') {
        exportKey[0] = '.';
        exportKey[1] = '\0';
    } else {
        written = snprintf(exportKey, sizeof(exportKey), "./%s", packageSpecifier->identity.segments);
        if (written < 0 || (TZrSize)written >= sizeof(exportKey)) {
            return ZR_FALSE;
        }
    }
    for (index = 0u; index < project->packageExportCount; index++) {
        const SZrLibrary_ProjectPackageExport *projectExport = &project->packageExports[index];
        const TZrChar *key = library_project_manifest_v2_string_text(projectExport->key);

        if (key != ZR_NULL && strcmp(key, exportKey) == 0) {
            *outTargetSpecifier = projectExport->target;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool library_project_manifest_v2_has_nonempty_string(const SZrString *value) {
    const TZrChar *text = library_project_manifest_v2_string_text(value);

    return text != ZR_NULL && text[0] != '\0';
}

/* 发布投影排除本机绝对路径及 file URI，保留相对 path 来源。
 * TODO: 相对来源仍可含反斜线；需核对发布格式是否允许平台相关分隔符，并用跨平台消费验证。 */
static TZrBool library_project_manifest_v2_path_source_is_portable(const TZrChar *source) {
    if (source == ZR_NULL || source[0] == '\0') {
        return ZR_FALSE;
    }
    if (source[0] == '/' || source[0] == '\\' || strncmp(source, "file:", 5u) == 0) {
        return ZR_FALSE;
    }
    return !(((source[0] >= 'a' && source[0] <= 'z') || (source[0] >= 'A' && source[0] <= 'Z')) &&
             source[1] == ':');
}

static TZrBool library_project_manifest_v2_text_equals_ignore_case(const TZrChar *text,
                                                                    TZrSize length,
                                                                    const TZrChar *literal) {
    TZrSize index;

    if (text == ZR_NULL || literal == ZR_NULL || strlen(literal) != length) {
        return ZR_FALSE;
    }
    for (index = 0u; index < length; index++) {
        TZrChar left = text[index];
        TZrChar right = literal[index];

        if (left >= 'A' && left <= 'Z') {
            left = (TZrChar)(left - 'A' + 'a');
        }
        if (right >= 'A' && right <= 'Z') {
            right = (TZrChar)(right - 'A' + 'a');
        }
        if (left != right) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static int library_project_manifest_v2_hex_value(TZrChar character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

/* 网络来源检查需识别 IPv6 尾部的 IPv4 字面量，不能仅按 hostname 看待。 */
static TZrBool library_project_manifest_v2_parse_ipv4_words(const TZrChar *text,
                                                             TZrSize length,
                                                             TZrUInt16 *outWords) {
    TZrUInt32 octets[4];
    TZrUInt32 value = 0u;
    TZrSize index;
    TZrSize octetIndex = 0u;
    TZrBool hasDigit = ZR_FALSE;

    if (text == ZR_NULL || outWords == ZR_NULL || length == 0u) {
        return ZR_FALSE;
    }
    for (index = 0u; index <= length; index++) {
        TZrChar character = index == length ? '.' : text[index];

        if (character == '.') {
            if (!hasDigit || value > 255u || octetIndex >= ZR_ARRAY_COUNT(octets)) {
                return ZR_FALSE;
            }
            octets[octetIndex++] = value;
            value = 0u;
            hasDigit = ZR_FALSE;
        } else if (character >= '0' && character <= '9') {
            if (value > 25u || (value == 25u && character > '5')) {
                return ZR_FALSE;
            }
            value = value * 10u + (TZrUInt32)(character - '0');
            hasDigit = ZR_TRUE;
        } else {
            return ZR_FALSE;
        }
    }
    if (octetIndex != ZR_ARRAY_COUNT(octets)) {
        return ZR_FALSE;
    }
    outWords[0] = (TZrUInt16)((octets[0] << 8u) | octets[1]);
    outWords[1] = (TZrUInt16)((octets[2] << 8u) | octets[3]);
    return ZR_TRUE;
}

/* 展开压缩和 IPv4 尾部后判定 IPv6 loopback，服务发布来源的本机地址门禁。 */
static TZrBool library_project_manifest_v2_parse_ipv6_address(const TZrChar *host,
                                                               TZrSize hostLength,
                                                               TZrBool *outIsLoopback) {
    TZrUInt16 groups[8] = {0u};
    const TZrChar *cursor;
    const TZrChar *end;
    TZrSize groupCount = 0u;
    int compressionIndex = -1;
    TZrSize index;

    if (outIsLoopback == ZR_NULL) {
        return ZR_FALSE;
    }
    *outIsLoopback = ZR_FALSE;
    if (host == ZR_NULL || hostLength < 4u || host[0] != '[' || host[hostLength - 1u] != ']') {
        return ZR_FALSE;
    }
    cursor = host + 1;
    end = host + hostLength - 1u;
    while (cursor < end) {
        const TZrChar *tokenStart;
        TZrUInt32 value = 0u;
        TZrSize tokenLength;

        if (cursor[0] == ':') {
            if (cursor + 1 >= end || cursor[1] != ':' || compressionIndex >= 0) {
                return ZR_FALSE;
            }
            compressionIndex = (int)groupCount;
            cursor += 2;
            continue;
        }
        tokenStart = cursor;
        while (cursor < end && cursor[0] != ':') {
            cursor++;
        }
        tokenLength = (TZrSize)(cursor - tokenStart);
        if (memchr(tokenStart, '.', tokenLength) != ZR_NULL) {
            if (cursor != end || groupCount > 6u ||
                !library_project_manifest_v2_parse_ipv4_words(tokenStart, tokenLength, &groups[groupCount])) {
                return ZR_FALSE;
            }
            groupCount += 2u;
            break;
        }
        if (tokenLength == 0u || tokenLength > 4u || groupCount >= ZR_ARRAY_COUNT(groups)) {
            return ZR_FALSE;
        }
        for (index = 0u; index < tokenLength; index++) {
            int digit = library_project_manifest_v2_hex_value(tokenStart[index]);

            if (digit < 0) {
                return ZR_FALSE;
            }
            value = (value << 4u) | (TZrUInt32)digit;
        }
        groups[groupCount++] = (TZrUInt16)value;
        if (cursor == end) {
            break;
        }
        if (cursor + 1 < end && cursor[1] == ':') {
            if (compressionIndex >= 0) {
                return ZR_FALSE;
            }
            compressionIndex = (int)groupCount;
            cursor += 2;
        } else {
            cursor++;
            if (cursor == end) {
                return ZR_FALSE;
            }
        }
    }
    if (compressionIndex >= 0) {
        TZrSize zeroCount;

        if (groupCount >= ZR_ARRAY_COUNT(groups)) {
            return ZR_FALSE;
        }
        zeroCount = ZR_ARRAY_COUNT(groups) - groupCount;
        memmove(&groups[(TZrSize)compressionIndex + zeroCount],
                &groups[(TZrSize)compressionIndex],
                (groupCount - (TZrSize)compressionIndex) * sizeof(groups[0]));
        memset(&groups[compressionIndex], 0, zeroCount * sizeof(groups[0]));
        groupCount = ZR_ARRAY_COUNT(groups);
    }
    if (groupCount != ZR_ARRAY_COUNT(groups)) {
        return ZR_FALSE;
    }
    for (index = 0u; index < 7u; index++) {
        if (groups[index] != 0u) {
            break;
        }
    }
    if (index == 7u && groups[7] == 1u) {
        *outIsLoopback = ZR_TRUE;
        return ZR_TRUE;
    }
    for (index = 0u; index < 6u; index++) {
        if (groups[index] != 0u) {
            break;
        }
    }
    if (index == 6u && (groups[6] >> 8u) == 127u) {
        *outIsLoopback = ZR_TRUE;
        return ZR_TRUE;
    }
    for (index = 0u; index < 5u; index++) {
        if (groups[index] != 0u) {
            break;
        }
    }
    *outIsLoopback = index == 5u && groups[5] == 0xffffu && (groups[6] >> 8u) == 127u;
    return ZR_TRUE;
}

/* 可发布来源不应绑定本机 loopback。
 * BUG: 仅检查 localhost 和 127. 前缀，2130706433 或 0x7f000001 能通过普通主机分支；WSL getent 均解析为 127.0.0.1，绕过发布来源检查。 */
static TZrBool library_project_manifest_v2_is_loopback_host(const TZrChar *host, TZrSize hostLength) {
    return library_project_manifest_v2_text_equals_ignore_case(host, hostLength, "localhost") ||
           library_project_manifest_v2_text_equals_ignore_case(host, hostLength, "localhost.") ||
           (hostLength >= 4u && host[0] == '1' && host[1] == '2' && host[2] == '7' && host[3] == '.');
}

/* registry 的非 URI 形式只作为包名读取，不能混入本地路径。 */
static TZrBool library_project_manifest_v2_is_registry_package_id(const TZrChar *source) {
    TZrSize index;

    if (source == ZR_NULL || source[0] == '\0') {
        return ZR_FALSE;
    }
    for (index = 0u; source[index] != '\0'; index++) {
        TZrChar character = source[index];

        if (!((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') || character == '.' || character == '_' ||
              character == '-')) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 按来源类型检查 scheme 与 authority，发布来源不应依赖 loopback 主机。 */
static TZrBool library_project_manifest_v2_has_network_uri(const TZrChar *source,
                                                            const TZrChar *scheme) {
    const TZrChar *authority;
    const TZrChar *cursor;
    const TZrChar *host;
    const TZrChar *hostEnd;
    TZrBool isLoopback = ZR_FALSE;

    if (source == ZR_NULL || scheme == ZR_NULL || strncmp(source, scheme, strlen(scheme)) != 0) {
        return ZR_FALSE;
    }
    authority = source + strlen(scheme);
    if (authority[0] == '\0' || authority[0] == '/' || authority[0] == '\\' ||
        authority[0] == '?' || authority[0] == '#') {
        return ZR_FALSE;
    }
    if (((authority[0] >= 'a' && authority[0] <= 'z') ||
         (authority[0] >= 'A' && authority[0] <= 'Z')) &&
        authority[1] == ':' && (authority[2] == '\0' || authority[2] == '/' || authority[2] == '\\')) {
        return ZR_FALSE;
    }
    for (cursor = authority; cursor[0] != '\0' && cursor[0] != '/' && cursor[0] != '?' && cursor[0] != '#'; cursor++) {
        if (cursor[0] == '\\' || cursor[0] == '%' || cursor[0] <= ' ') {
            return ZR_FALSE;
        }
    }
    host = authority;
    for (hostEnd = authority; hostEnd < cursor; hostEnd++) {
        if (hostEnd[0] == '@') {
            host = hostEnd + 1;
        }
    }
    if (host == cursor) {
        return ZR_FALSE;
    }
    if (host[0] == '[') {
        for (hostEnd = host + 1; hostEnd < cursor && hostEnd[0] != ']'; hostEnd++) {
        }
        if (hostEnd == cursor) {
            return ZR_FALSE;
        }
        hostEnd++;
        if (hostEnd < cursor && hostEnd[0] != ':') {
            return ZR_FALSE;
        }
        if (!library_project_manifest_v2_parse_ipv6_address(host,
                                                            (TZrSize)(hostEnd - host),
                                                            &isLoopback) ||
            isLoopback) {
            return ZR_FALSE;
        }
    } else {
        for (hostEnd = host; hostEnd < cursor && hostEnd[0] != ':'; hostEnd++) {
        }
    }
    if (hostEnd == host || (host[0] != '[' &&
                            library_project_manifest_v2_is_loopback_host(host, (TZrSize)(hostEnd - host)))) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* 已有 scheme 的来源需按网络 URI 校验，避免把 URI 当 registry 包名放行。 */
static TZrBool library_project_manifest_v2_has_network_scheme(const TZrChar *source,
                                                               TZrBool allowGitScheme) {
    if (!library_project_manifest_v2_path_source_is_portable(source)) {
        return ZR_FALSE;
    }
    return library_project_manifest_v2_has_network_uri(source, "https://") ||
           library_project_manifest_v2_has_network_uri(source, "http://") ||
           (allowGitScheme && (library_project_manifest_v2_has_network_uri(source, "ssh://") ||
                               library_project_manifest_v2_has_network_uri(source, "git://")));
}

/* path、registry、git 在发布时有不同定位约束，区别于仅加载本地 manifest 的宽松检查。 */
static TZrBool library_project_manifest_v2_dependency_source_is_publishable(
        EZrLibrary_ProjectManifestDependencySourceKind sourceKind,
        const TZrChar *source) {
    switch (sourceKind) {
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_PATH:
        return library_project_manifest_v2_path_source_is_portable(source);
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_REGISTRY:
        return library_project_manifest_v2_has_network_scheme(source, ZR_FALSE) ||
               library_project_manifest_v2_is_registry_package_id(source);
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_GIT:
        return library_project_manifest_v2_has_network_scheme(source, ZR_TRUE);
    default:
        return ZR_FALSE;
    }
}

/* 规范内部身份转回稳定公开字面量，为 JSON 输出排序与往返保持统一写法。 */
static TZrBool library_project_manifest_v2_copy_display_segments(const TZrChar *segments,
                                                                  TZrChar *outLiteral,
                                                                  TZrSize outLiteralSize) {
    TZrSize index;
    TZrSize length;

    if (segments == ZR_NULL || outLiteral == ZR_NULL || outLiteralSize == 0u || segments[0] == '\0') {
        return ZR_FALSE;
    }
    length = strlen(segments);
    if (length + 1u > outLiteralSize) {
        return ZR_FALSE;
    }
    for (index = 0u; index < length; index++) {
        outLiteral[index] = segments[index] == '.' ? '/' : segments[index];
    }
    outLiteral[length] = '\0';
    return ZR_TRUE;
}

/* 写出已解析目标时保留其域和定位语义，不以磁盘路径代替模块身份。 */
static TZrBool library_project_manifest_v2_specifier_to_literal(const SZrLibrary_ModuleSpecifier *specifier,
                                                                 TZrChar *outLiteral,
                                                                 TZrSize outLiteralSize) {
    TZrChar segments[ZR_LIBRARY_MAX_PATH_LENGTH];
    int written;

    if (specifier == ZR_NULL || outLiteral == ZR_NULL || outLiteralSize == 0u) {
        return ZR_FALSE;
    }
    outLiteral[0] = '\0';
    switch (specifier->kind) {
    case ZR_LIBRARY_MODULE_SPECIFIER_KIND_OFFICIAL_NATIVE:
    case ZR_LIBRARY_MODULE_SPECIFIER_KIND_WORKSPACE:
        return library_project_manifest_v2_copy_display_segments(specifier->identity.segments,
                                                                 outLiteral,
                                                                 outLiteralSize);
    case ZR_LIBRARY_MODULE_SPECIFIER_KIND_REGISTERED_NATIVE:
        if (!library_project_manifest_v2_copy_display_segments(specifier->identity.segments,
                                                               segments,
                                                               sizeof(segments))) {
            return ZR_FALSE;
        }
        written = snprintf(outLiteral, outLiteralSize, "native:%s", segments);
        return written >= 0 && (TZrSize)written < outLiteralSize;
    case ZR_LIBRARY_MODULE_SPECIFIER_KIND_PACKAGE:
        if (specifier->identity.packageName[0] == '\0') {
            return ZR_FALSE;
        }
        if (specifier->identity.segments[0] == '\0') {
            written = snprintf(outLiteral, outLiteralSize, "@%s", specifier->identity.packageName);
            return written >= 0 && (TZrSize)written < outLiteralSize;
        }
        if (!library_project_manifest_v2_copy_display_segments(specifier->identity.segments,
                                                               segments,
                                                               sizeof(segments))) {
            return ZR_FALSE;
        }
        written = snprintf(outLiteral, outLiteralSize, "@%s/%s", specifier->identity.packageName, segments);
        return written >= 0 && (TZrSize)written < outLiteralSize;
    case ZR_LIBRARY_MODULE_SPECIFIER_KIND_FILE:
        if (specifier->locator[0] == '\0' || strlen(specifier->locator) + 1u > outLiteralSize) {
            return ZR_FALSE;
        }
        strcpy(outLiteral, specifier->locator);
        return ZR_TRUE;
    default:
        return ZR_FALSE;
    }
}

/* 包锁与 manifest 写出共用 @ 包根字面量，避免两份协议身份分歧。 */
TZrBool library_project_manifest_v2_package_identity_to_literal(
        const SZrLibrary_ModuleIdentity *identity,
        TZrChar *outLiteral,
        TZrSize outLiteralSize) {
    int written;

    if (identity == ZR_NULL || outLiteral == ZR_NULL || outLiteralSize == 0u ||
        identity->domain != ZR_LIBRARY_MODULE_DOMAIN_PACKAGE || identity->packageName[0] == '\0' ||
        identity->segments[0] != '\0') {
        return ZR_FALSE;
    }
    written = snprintf(outLiteral, outLiteralSize, "@%s", identity->packageName);
    return written >= 0 && (TZrSize)written < outLiteralSize;
}

/* 按文本排序输出别名并拒重复，保证规范 manifest 与输入数组顺序无关。 */
static TZrBool library_project_manifest_v2_alias_index_at_ordinal(const SZrLibrary_Project *project,
                                                                   TZrSize ordinal,
                                                                   TZrSize *outIndex) {
    TZrSize index;

    if (project == ZR_NULL || outIndex == ZR_NULL || ordinal >= project->manifestAliasCount) {
        return ZR_FALSE;
    }
    for (index = 0u; index < project->manifestAliasCount; index++) {
        const TZrChar *key = library_project_manifest_v2_string_text(project->manifestAliases[index].root);
        TZrSize otherIndex;
        TZrSize rank = 0u;

        if (key == ZR_NULL || !library_project_manifest_v2_parse_alias_root(key)) {
            return ZR_FALSE;
        }
        for (otherIndex = 0u; otherIndex < project->manifestAliasCount; otherIndex++) {
            const TZrChar *otherKey = library_project_manifest_v2_string_text(project->manifestAliases[otherIndex].root);
            int comparison;

            if (otherKey == ZR_NULL || !library_project_manifest_v2_parse_alias_root(otherKey)) {
                return ZR_FALSE;
            }
            comparison = strcmp(otherKey, key);
            if ((otherIndex != index && comparison == 0) || comparison < 0) {
                rank++;
            }
        }
        if (rank == ordinal) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* 包导出按规范键稳定排序并拒重复，保持公开清单可比较。 */
static TZrBool library_project_manifest_v2_export_index_at_ordinal(const SZrLibrary_Project *project,
                                                                    TZrSize ordinal,
                                                                    TZrSize *outIndex) {
    TZrSize index;

    if (project == ZR_NULL || outIndex == ZR_NULL || ordinal >= project->packageExportCount) {
        return ZR_FALSE;
    }
    for (index = 0u; index < project->packageExportCount; index++) {
        const TZrChar *key = library_project_manifest_v2_string_text(project->packageExports[index].key);
        TZrChar canonicalKey[ZR_LIBRARY_MAX_PATH_LENGTH];
        TZrSize otherIndex;
        TZrSize rank = 0u;

        if (key == ZR_NULL || !library_project_manifest_v2_export_key_to_canonical(key,
                                                                                    canonicalKey,
                                                                                    sizeof(canonicalKey)) ||
            strcmp(key, canonicalKey) != 0) {
            return ZR_FALSE;
        }
        for (otherIndex = 0u; otherIndex < project->packageExportCount; otherIndex++) {
            const TZrChar *otherKey = library_project_manifest_v2_string_text(project->packageExports[otherIndex].key);
            int comparison;

            if (otherKey == ZR_NULL) {
                return ZR_FALSE;
            }
            comparison = strcmp(otherKey, key);
            if ((otherIndex != index && comparison == 0) || comparison < 0) {
                rank++;
            }
        }
        if (rank == ordinal) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* 依赖按规范身份排序，锁和 manifest 写出必须沿同一顺序。 */
TZrBool library_project_manifest_v2_dependency_index_at_ordinal(
        const SZrLibrary_ProjectManifestDependency *dependencies,
        TZrSize dependencyCount,
        TZrSize ordinal,
        TZrSize *outIndex) {
    TZrSize index;

    if (dependencies == ZR_NULL || outIndex == ZR_NULL || ordinal >= dependencyCount) {
        return ZR_FALSE;
    }
    for (index = 0u; index < dependencyCount; index++) {
        const TZrChar *packageName = dependencies[index].packageIdentity.packageName;
        TZrSize otherIndex;
        TZrSize rank = 0u;

        if (dependencies[index].packageIdentity.domain != ZR_LIBRARY_MODULE_DOMAIN_PACKAGE ||
            packageName[0] == '\0' || dependencies[index].packageIdentity.segments[0] != '\0') {
            return ZR_FALSE;
        }
        for (otherIndex = 0u; otherIndex < dependencyCount; otherIndex++) {
            const SZrLibrary_ModuleIdentity *otherIdentity = &dependencies[otherIndex].packageIdentity;
            int comparison;

            if (otherIdentity->domain != ZR_LIBRARY_MODULE_DOMAIN_PACKAGE || otherIdentity->packageName[0] == '\0' ||
                otherIdentity->segments[0] != '\0') {
                return ZR_FALSE;
            }
            comparison = strcmp(otherIdentity->packageName, packageName);
            if ((otherIndex != index && comparison == 0) || comparison < 0) {
                rank++;
            }
        }
        if (rank == ordinal) {
            *outIndex = index;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool library_project_manifest_v2_dependency_source_kind_is_valid(
        EZrLibrary_ProjectManifestDependencySourceKind sourceKind) {
    return sourceKind == ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_PATH ||
           sourceKind == ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_REGISTRY ||
           sourceKind == ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_GIT;
}

/* 序列化前确认版本和来源可发布；包根字面量由后续排序与写出链再验证。 */
static TZrBool library_project_manifest_v2_validate_dependency_collection(
        const SZrLibrary_ProjectManifestDependency *dependencies,
        TZrSize dependencyCount) {
    if (dependencyCount > 0u && dependencies == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < dependencyCount; index++) {
        const SZrLibrary_ProjectManifestDependency *dependency = &dependencies[index];

        if (!library_project_manifest_v2_has_nonempty_string(dependency->versionRequirement) ||
            !library_project_manifest_v2_has_nonempty_string(dependency->source) ||
            !library_project_manifest_v2_dependency_source_kind_is_valid(dependency->sourceKind) ||
            !library_project_manifest_v2_dependency_source_is_publishable(
                    dependency->sourceKind,
                    library_project_manifest_v2_string_text(dependency->source))) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 发布投影的前置门禁比本地加载严格，检查 v2 基础、来源与包导出关系。 */
TZrBool library_project_manifest_v2_validate_writer_input(const SZrLibrary_Project *project) {
    if (project == ZR_NULL || (project->manifestVersion != 2u && project->manifestVersion != 3u) ||
        !library_project_manifest_v2_has_nonempty_string(project->name) ||
        !library_project_manifest_v2_has_nonempty_string(project->version) ||
        !library_project_manifest_v2_has_nonempty_string(project->assemblyKind) ||
        !library_project_manifest_v2_has_nonempty_string(project->source) ||
        !library_project_manifest_v2_has_nonempty_string(project->binary) ||
        !library_project_manifest_v2_has_nonempty_string(project->entry) ||
        (project->manifestAliasCount > 0u && project->manifestAliases == ZR_NULL) ||
        !library_project_manifest_v2_validate_dependency_collection(
                project->manifestDependencies,
                project->manifestDependencyCount) ||
        !library_project_manifest_v2_validate_dependency_collection(
                project->manifestBuildDependencies,
                project->manifestBuildDependencyCount) ||
        (project->packageExportCount > 0u && project->packageExports == ZR_NULL)) {
        return ZR_FALSE;
    }
    if (project->packageIdentity.domain == ZR_LIBRARY_MODULE_DOMAIN_INVALID) {
        if (project->packageExportCount != 0u) {
            return ZR_FALSE;
        }
    } else if (project->packageIdentity.domain != ZR_LIBRARY_MODULE_DOMAIN_PACKAGE ||
               project->packageIdentity.packageName[0] == '\0' || project->packageIdentity.segments[0] != '\0' ||
               project->packageExportCount == 0u) {
        return ZR_FALSE;
    }
    if (!library_project_manifest_v2_validate_alias_package_targets(project)) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* 以规范顺序构建别名对象；失败时回收尚未交付给 manifest 的 JSON 节点。 */
static cJSON *library_project_manifest_v2_build_aliases(const SZrLibrary_Project *project) {
    cJSON *aliasesJson;
    TZrSize ordinal;

    aliasesJson = cJSON_CreateObject();
    if (aliasesJson == ZR_NULL) {
        return ZR_NULL;
    }
    for (ordinal = 0u; ordinal < project->manifestAliasCount; ordinal++) {
        TZrSize index;
        const SZrLibrary_ProjectManifestAlias *alias;
        const TZrChar *root;
        TZrChar targetLiteral[ZR_LIBRARY_MAX_PATH_LENGTH];

        if (!library_project_manifest_v2_alias_index_at_ordinal(project, ordinal, &index)) {
            cJSON_Delete(aliasesJson);
            return ZR_NULL;
        }
        alias = &project->manifestAliases[index];
        root = library_project_manifest_v2_string_text(alias->root);
        if (!library_project_manifest_v2_alias_target_is_supported(&alias->target) ||
            !library_project_manifest_v2_specifier_to_literal(&alias->target, targetLiteral, sizeof(targetLiteral)) ||
            cJSON_AddStringToObject(aliasesJson, root, targetLiteral) == ZR_NULL) {
            cJSON_Delete(aliasesJson);
            return ZR_NULL;
        }
    }
    return aliasesJson;
}

/* 按规范排序建立包公开表，工作区目标转回协议字面量。 */
static cJSON *library_project_manifest_v2_build_package(const SZrLibrary_Project *project) {
    cJSON *packageJson;
    cJSON *exportsJson;
    TZrChar packageName[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize ordinal;

    packageJson = cJSON_CreateObject();
    exportsJson = cJSON_CreateObject();
    if (packageJson == ZR_NULL || exportsJson == ZR_NULL ||
        !library_project_manifest_v2_package_identity_to_literal(&project->packageIdentity,
                                                                 packageName,
                                                                 sizeof(packageName)) ||
        cJSON_AddStringToObject(packageJson, "name", packageName) == ZR_NULL) {
        cJSON_Delete(packageJson);
        cJSON_Delete(exportsJson);
        return ZR_NULL;
    }
    for (ordinal = 0u; ordinal < project->packageExportCount; ordinal++) {
        TZrSize index;
        const SZrLibrary_ProjectPackageExport *projectExport;
        const TZrChar *key;
        TZrChar targetLiteral[ZR_LIBRARY_MAX_PATH_LENGTH];

        if (!library_project_manifest_v2_export_index_at_ordinal(project, ordinal, &index)) {
            cJSON_Delete(packageJson);
            cJSON_Delete(exportsJson);
            return ZR_NULL;
        }
        projectExport = &project->packageExports[index];
        key = library_project_manifest_v2_string_text(projectExport->key);
        if (projectExport->target.kind != ZR_LIBRARY_MODULE_SPECIFIER_KIND_WORKSPACE ||
            !library_project_manifest_v2_specifier_to_literal(&projectExport->target,
                                                              targetLiteral,
                                                              sizeof(targetLiteral)) ||
            cJSON_AddStringToObject(exportsJson, key, targetLiteral) == ZR_NULL) {
            cJSON_Delete(packageJson);
            cJSON_Delete(exportsJson);
            return ZR_NULL;
        }
    }
    if (!cJSON_AddItemToObject(packageJson, "exports", exportsJson)) {
        cJSON_Delete(packageJson);
        cJSON_Delete(exportsJson);
        return ZR_NULL;
    }
    return packageJson;
}

const TZrChar *library_project_manifest_v2_dependency_source_field(
        EZrLibrary_ProjectManifestDependencySourceKind sourceKind) {
    switch (sourceKind) {
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_PATH:
        return "path";
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_REGISTRY:
        return "registry";
    case ZR_LIBRARY_PROJECT_MANIFEST_DEPENDENCY_SOURCE_GIT:
        return "git";
    default:
        return ZR_NULL;
    }
}

/* 运行与构建依赖共用字段写出规则，来源 kind 决定 JSON 字段名。 */
static cJSON *library_project_manifest_v2_build_dependencies(
        const SZrLibrary_ProjectManifestDependency *dependencies,
        TZrSize dependencyCount) {
    cJSON *dependenciesJson;
    TZrSize ordinal;

    dependenciesJson = cJSON_CreateObject();
    if (dependenciesJson == ZR_NULL) {
        return ZR_NULL;
    }
    for (ordinal = 0u; ordinal < dependencyCount; ordinal++) {
        TZrSize index;
        const SZrLibrary_ProjectManifestDependency *dependency;
        const TZrChar *sourceField;
        TZrChar packageLiteral[ZR_LIBRARY_MAX_PATH_LENGTH];
        cJSON *dependencyJson;

        if (!library_project_manifest_v2_dependency_index_at_ordinal(
                    dependencies, dependencyCount, ordinal, &index)) {
            cJSON_Delete(dependenciesJson);
            return ZR_NULL;
        }
        dependency = &dependencies[index];
        sourceField = library_project_manifest_v2_dependency_source_field(dependency->sourceKind);
        dependencyJson = cJSON_CreateObject();
        if (sourceField == ZR_NULL || dependencyJson == ZR_NULL ||
            !library_project_manifest_v2_package_identity_to_literal(&dependency->packageIdentity,
                                                                     packageLiteral,
                                                                     sizeof(packageLiteral)) ||
            cJSON_AddStringToObject(dependencyJson,
                                    "version",
                                    library_project_manifest_v2_string_text(dependency->versionRequirement)) == ZR_NULL ||
            cJSON_AddStringToObject(dependencyJson,
                                    sourceField,
                                    library_project_manifest_v2_string_text(dependency->source)) == ZR_NULL ||
            !cJSON_AddItemToObject(dependenciesJson, packageLiteral, dependencyJson)) {
            cJSON_Delete(dependencyJson);
            cJSON_Delete(dependenciesJson);
            return ZR_NULL;
        }
    }
    return dependenciesJson;
}

/* 将 v2 可发布声明写成规范 JSON，失败清空输出，不修改项目内状态。
 * TODO: 未写出 aotMode/features/resources/preserve/顶层 exports/supportMultithread；需明确本 API 是发布投影还是应提供完整项目往返，入口为带这些选项的 roundtrip 测试。 */
ZR_LIBRARY_API TZrBool ZrLibrary_ProjectManifestV2_Write(const SZrLibrary_Project *project,
                                                          TZrChar *outManifest,
                                                          TZrSize outManifestSize) {
    cJSON *manifestJson = ZR_NULL;
    cJSON *aliasesJson = ZR_NULL;
    cJSON *packageJson = ZR_NULL;
    cJSON *dependenciesJson = ZR_NULL;
    cJSON *buildDependenciesJson = ZR_NULL;
    TZrBool ok = ZR_FALSE;

    if (outManifest != ZR_NULL && outManifestSize > 0u) {
        outManifest[0] = '\0';
    }
    if (outManifest == ZR_NULL || outManifestSize == 0u || outManifestSize > (TZrSize)INT_MAX ||
        !library_project_manifest_v2_validate_writer_input(project)) {
        return ZR_FALSE;
    }
    manifestJson = cJSON_CreateObject();
    if (manifestJson == ZR_NULL ||
        cJSON_AddNumberToObject(manifestJson, "manifestVersion", project->manifestVersion) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "name", library_project_manifest_v2_string_text(project->name)) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "version", library_project_manifest_v2_string_text(project->version)) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "kind", library_project_manifest_v2_string_text(project->assemblyKind)) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "source", library_project_manifest_v2_string_text(project->source)) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "binary", library_project_manifest_v2_string_text(project->binary)) == ZR_NULL ||
        cJSON_AddStringToObject(manifestJson, "entry", library_project_manifest_v2_string_text(project->entry)) == ZR_NULL) {
        goto cleanup;
    }
    if ((project->ffiLibraries &&
         !cJSON_AddItemReferenceToObject(manifestJson, "ffiLibraries", project->ffiLibraries)) ||
        (project->nativePlugins &&
         !cJSON_AddItemReferenceToObject(manifestJson, "nativePlugins", project->nativePlugins))) {
        goto cleanup;
    }
    /* Omitting a false policy preserves the legacy canonical spelling. When
     * emitting an opt-in, retain the identity and output it was attached to. */
    if (project->assemblyAllowHotUpdate) {
        cJSON *assembly = cJSON_AddObjectToObject(manifestJson, "assembly");
        if (!assembly || !cJSON_AddStringToObject(assembly, "name", library_project_manifest_v2_string_text(project->name)) ||
            !cJSON_AddStringToObject(assembly, "kind", library_project_manifest_v2_string_text(project->assemblyKind)) ||
            (project->assemblyCulture && !cJSON_AddStringToObject(assembly, "culture", library_project_manifest_v2_string_text(project->assemblyCulture))) ||
            (project->assemblyPublicKeyToken && !cJSON_AddStringToObject(assembly, "publicKeyToken", library_project_manifest_v2_string_text(project->assemblyPublicKeyToken))) ||
            (project->assemblyOutput && !cJSON_AddStringToObject(assembly, "output", library_project_manifest_v2_string_text(project->assemblyOutput))) ||
            !cJSON_AddBoolToObject(assembly, "allowHotUpdate", 1)) goto cleanup;
    }
    if (project->memoryPolicy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC &&
        (project->manifestVersion != 3u || cJSON_AddBoolToObject(manifestJson, "StrictNoGC", 1) == ZR_NULL)) {
        goto cleanup;
    }
    if (project->manifestAliasCount > 0u) {
        aliasesJson = library_project_manifest_v2_build_aliases(project);
        if (aliasesJson == ZR_NULL || !cJSON_AddItemToObject(manifestJson, "aliases", aliasesJson)) {
            goto cleanup;
        }
        aliasesJson = ZR_NULL;
    }
    if (project->packageIdentity.domain == ZR_LIBRARY_MODULE_DOMAIN_PACKAGE) {
        packageJson = library_project_manifest_v2_build_package(project);
        if (packageJson == ZR_NULL || !cJSON_AddItemToObject(manifestJson, "package", packageJson)) {
            goto cleanup;
        }
        packageJson = ZR_NULL;
    }
    if (project->manifestDependencyCount > 0u) {
        dependenciesJson = library_project_manifest_v2_build_dependencies(
                project->manifestDependencies,
                project->manifestDependencyCount);
        if (dependenciesJson == ZR_NULL || !cJSON_AddItemToObject(manifestJson, "dependencies", dependenciesJson)) {
            goto cleanup;
        }
        dependenciesJson = ZR_NULL;
    }
    if (project->manifestBuildDependencyCount > 0u) {
        buildDependenciesJson = library_project_manifest_v2_build_dependencies(
                project->manifestBuildDependencies,
                project->manifestBuildDependencyCount);
        if (buildDependenciesJson == ZR_NULL ||
            !cJSON_AddItemToObject(
                    manifestJson, "buildDependencies", buildDependenciesJson)) {
            goto cleanup;
        }
        buildDependenciesJson = ZR_NULL;
    }
    ok = cJSON_PrintPreallocated(manifestJson, outManifest, (int)outManifestSize, 0) ? ZR_TRUE : ZR_FALSE;

cleanup:
    if (!ok) {
        outManifest[0] = '\0';
    }
    cJSON_Delete(aliasesJson);
    cJSON_Delete(packageJson);
    cJSON_Delete(dependenciesJson);
    cJSON_Delete(buildDependenciesJson);
    cJSON_Delete(manifestJson);
    return ok;
}
