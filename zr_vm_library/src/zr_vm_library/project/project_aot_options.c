#include "project/project_aot_options.h"

#include <string.h>

/* 项目构造阶段固定 AOT 模式的默认值，再让 CLI 编译选项选择是否要求完整 AOT。 */
TZrBool library_project_parse_aot_options(SZrLibrary_Project *project, cJSON *projectJson) {
    cJSON *aotModeJson;

    if (project == ZR_NULL || projectJson == ZR_NULL) {
        return ZR_FALSE;
    }

    /* Tier 2 is not a product execution path yet. Invalid cache preferences
     * cannot make a normal run fail and cannot change execution policy. */
    const cJSON *cache = cJSON_GetObjectItemCaseSensitive(projectJson, "aotCache");
    project->nativeCacheRequest = ZR_PROJECT_NATIVE_CACHE_OFF;
    if (cJSON_IsString(cache) && cache->valuestring) {
        if (strcmp(cache->valuestring, "background") == 0)
            project->nativeCacheRequest = ZR_PROJECT_NATIVE_CACHE_BACKGROUND;
        else if (strcmp(cache->valuestring, "eager") == 0)
            project->nativeCacheRequest = ZR_PROJECT_NATIVE_CACHE_EAGER;
    }
    project->aotMode = ZR_LIBRARY_PROJECT_AOT_MODE_HYBRID;
    project->aotUnsupported = ZR_AOT_UNSUPPORTED_ERROR;
    const cJSON *aot = cJSON_GetObjectItemCaseSensitive(projectJson, "aot");
    if (aot && !cJSON_IsObject(aot)) return ZR_FALSE;
    const cJSON *policy = aot ? cJSON_GetObjectItemCaseSensitive(aot, "unsupported") : ZR_NULL;
    if (policy) {
        if (!cJSON_IsString(policy) || !policy->valuestring) return ZR_FALSE;
        if (!strcmp(policy->valuestring, "warn")) project->aotUnsupported = ZR_AOT_UNSUPPORTED_WARN;
        else if (!strcmp(policy->valuestring, "fallback")) project->aotUnsupported = ZR_AOT_UNSUPPORTED_FALLBACK;
        else if (strcmp(policy->valuestring, "error")) return ZR_FALSE;
    }
    aotModeJson = cJSON_GetObjectItemCaseSensitive(projectJson, "aotMode");
    if (aotModeJson == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!cJSON_IsString(aotModeJson) || aotModeJson->valuestring == ZR_NULL) {
        return ZR_FALSE;
    }
    if (strcmp(aotModeJson->valuestring, "hybrid") == 0) {
        project->aotMode = ZR_LIBRARY_PROJECT_AOT_MODE_HYBRID;
        return ZR_TRUE;
    }
    if (strcmp(aotModeJson->valuestring, "full-aot") == 0) {
        project->aotMode = ZR_LIBRARY_PROJECT_AOT_MODE_FULL_AOT;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}
