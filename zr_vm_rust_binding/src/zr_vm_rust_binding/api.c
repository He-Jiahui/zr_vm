#include "internal.h"
#if ZR_BINDING_HAS_JIT
#include "zr_vm_jit/tiered.h"
#endif
#include "zr_vm_core/exception.h"
#include "zr_vm_core/module.h"
#include "zr_vm_library/conf.h"
#include "zr_vm_library/project.h"
#include "zr_vm_library/native_registry.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _MSC_VER
#include <direct.h>
#define ZR_RUST_BINDING_MKDIR(path) _mkdir(path)
#else
#define ZR_RUST_BINDING_MKDIR(path) mkdir(path, ZR_VM_POSIX_DIRECTORY_CREATE_MODE)
#endif

/* BUG: Rust check_status 紧跟失败调用读取此快照，但它是进程共享状态；并发调用可覆盖彼此的错误文案。 */
static ZrRustBindingErrorInfo g_zr_rust_binding_last_error = {ZR_RUST_BINDING_STATUS_OK, {0}};

/* workspace 只保留 CLI 项目上下文快照；初始化用的 global 在此函数内释放，后续 Run 另建执行 global。 */
static ZrRustBindingStatus zr_rust_binding_workspace_init(const TZrChar *projectPath,
                                                          ZrRustBindingProjectWorkspace *workspace) {
    SZrGlobalState *global;

    if (projectPath == ZR_NULL || workspace == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "projectPath or workspace is null");
    }

    global = ZrCli_Project_CreateProjectGlobal(projectPath);
    if (global == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "failed to load project: %s",
                                         projectPath);
    }

    memset(workspace, 0, sizeof(*workspace));
    if (!ZrCli_ProjectContext_FromGlobal(&workspace->context, global, projectPath)) {
        ZrLibrary_CommonState_CommonGlobalState_Free(global);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                         "failed to resolve project context: %s",
                                         projectPath);
    }

    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

static const SZrCliManifestEntry *zr_rust_binding_manifest_entry_at(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex) {
    if (manifestSnapshot == ZR_NULL || entryIndex >= manifestSnapshot->manifest.count) {
        return ZR_NULL;
    }

    return &manifestSnapshot->manifest.entries[entryIndex];
}

static void zr_rust_binding_copy_current_exception_message(SZrState *state,
                                                           TZrChar *buffer,
                                                           TZrSize bufferSize) {
    SZrObject *errorObject;
    const SZrTypeValue *messageValue;
    const TZrChar *message;

    if (buffer == ZR_NULL || bufferSize == 0U) {
        return;
    }
    buffer[0] = '\0';
    if (state == ZR_NULL || !state->hasCurrentException ||
        state->currentException.type != ZR_VALUE_TYPE_OBJECT ||
        state->currentException.value.object == ZR_NULL) {
        return;
    }

    errorObject = (SZrObject *)state->currentException.value.object;
    messageValue = ZrLib_Object_GetFieldCString(state, errorObject, "message");
    if (messageValue == ZR_NULL || messageValue->type != ZR_VALUE_TYPE_STRING ||
        messageValue->value.object == ZR_NULL) {
        return;
    }

    message = ZrCore_String_GetNativeString((SZrString *)messageValue->value.object);
    if (message != ZR_NULL) {
        (void)zr_rust_binding_copy_string_to_buffer(message, buffer, bufferSize);
    }
}

/* 主入口执行后复用同一 global 调用导出，需要先清掉入口帧，保留已加载模块和堆。 */
static void zr_rust_binding_reset_host_export_thread(SZrState *state) {
    if (state == ZR_NULL) {
        return;
    }

    /*
     * Project entry execution leaves the main thread in the entry result frame.
     * Host-driven export calls need a clean native-call base frame while keeping
     * loaded module/global state alive.
     */
    (void)ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
}

static void zr_rust_binding_init_project_command(SZrCliCommand *command,
                                                 const ZrRustBindingProjectWorkspace *workspace,
                                                 const ZrRustBindingRunOptions *options) {
    memset(command, 0, sizeof(*command));
    command->mode = (options != ZR_NULL && options->moduleName != ZR_NULL)
                            ? ZR_CLI_MODE_RUN_PROJECT_MODULE
                            : ZR_CLI_MODE_RUN_PROJECT;
    command->executionMode = options != ZR_NULL && options->executionMode == ZR_RUST_BINDING_EXECUTION_MODE_BINARY
                                     ? ZR_CLI_EXECUTION_MODE_BINARY
                                     : ZR_CLI_EXECUTION_MODE_INTERP;
    command->projectPath = workspace->context.projectPath;
    command->moduleName = options != ZR_NULL ? options->moduleName : ZR_NULL;
    command->programArgs = options != ZR_NULL ? options->programArgs : ZR_NULL;
    command->programArgCount = options != ZR_NULL ? options->programArgCount : 0U;
}

/* Host selectors for workspace modules must agree with the compiler's import key.
 * Registered or lazily discovered dotted native providers retain their names. */
static const TZrChar *zr_rust_binding_project_export_key(SZrState *state,
                                                        const TZrChar *name,
                                                        TZrChar *key, TZrSize keySize) {
    const SZrLibrary_Project *project;
    TZrChar path[ZR_LIBRARY_MAX_PATH_LENGTH];
    if (strchr(name, '.') == ZR_NULL || name[0] == '.' || strpbrk(name, "/\\:@#$") != ZR_NULL ||
        ZrLibrary_NativeRegistry_FindModule(state->global, name) != ZR_NULL) {
        return name;
    }
    project = ZrLibrary_Project_GetFromGlobal(state->global);
    if (project == ZR_NULL || !ZrLibrary_Project_ResolveImportModuleKey(project, ZR_NULL, name,
                                                                         key, keySize, ZR_NULL, 0) ||
        strlen(name) != strlen(key) || strcmp(name, key) == 0) {
        return name;
    }
    /* A live session retains its modules even if source files change or disappear. */
    if (ZrLib_Module_GetLoaded(state, key) != ZR_NULL ||
        (ZrLibrary_Project_ResolveSourcePath(project, key, path, sizeof(path)) &&
         ZrLibrary_File_Exist(path) == ZR_LIBRARY_FILE_IS_FILE) ||
        (ZrLibrary_Project_ResolveBinaryPath(project, key, path, sizeof(path)) &&
         ZrLibrary_File_Exist(path) == ZR_LIBRARY_FILE_IS_FILE)) {
        return key;
    }
    return name;
}

typedef struct ZrRustBindingExportLookup {
    const TZrChar *moduleName;
    const TZrChar *exportName;
    TZrBool found;
    TZrChar moduleKey[ZR_LIBRARY_MAX_PATH_LENGTH];
} ZrRustBindingExportLookup;

/* Export discovery can initialize an as-yet unloaded module and throw. */
static void zr_rust_binding_find_export(SZrState *state, TZrPtr argument) {
    ZrRustBindingExportLookup *lookup = argument;
    lookup->moduleName = zr_rust_binding_project_export_key(state, lookup->moduleName,
                                                            lookup->moduleKey, sizeof(lookup->moduleKey));
    lookup->found = ZrLib_Module_GetExport(state, lookup->moduleName, lookup->exportName) != ZR_NULL;
}

/* Session, budgeted and one-shot calls share the native dispatcher's small-arity bound.
 * Only the successfully opened prefix owns VM stack slots. */
static ZrRustBindingStatus zr_rust_binding_invoke_export(SZrState *state,
                                                        const TZrChar *moduleName,
                                                        const TZrChar *exportName,
                                                        ZrRustBindingValue *const *arguments,
                                                        TZrSize count,
                                                        SZrTypeValue *result) {
    ZrLibTempValueRoot inlineRoots[ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY];
    SZrTypeValue inlineValues[ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY];
    ZrLibTempValueRoot *roots = inlineRoots;
    SZrTypeValue *values = inlineValues;
    TZrSize opened = 0;
    TZrBool completed = ZR_FALSE;

    if (count > ZR_LIBRARY_NATIVE_INLINE_ARGUMENT_CAPACITY) {
        roots = calloc(count, sizeof(*roots));
        values = calloc(count, sizeof(*values));
        if (!roots || !values) {
            free(roots);
            free(values);
            return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                             "failed to allocate module export arguments");
        }
    }
    for (TZrSize i = 0; i < count; ++i) {
        if (!arguments || !arguments[i] || !ZrLib_TempValueRoot_Begin(state, &roots[i])) {
            goto cleanup;
        }
        ++opened;
        if (!zr_rust_binding_materialize_value(state, arguments[i], &values[i]) ||
            !ZrLib_TempValueRoot_SetValue(&roots[i], &values[i])) {
            goto cleanup;
        }
        /* Materializing a container can relocate the stack. Resolve its slot afterwards. */
        const SZrTypeValue *rooted = ZrLib_TempValueRoot_Value(&roots[i]);
        if (!rooted) {
            goto cleanup;
        }
        values[i] = *rooted;
    }
    completed = ZrLib_CallModuleExport(state, moduleName, exportName, count ? values : ZR_NULL, count, result);

cleanup:
    /* Each End restores the previous stack top. Pop before the caller roots
     * the result, otherwise that live handle falls outside the GC scan. */
    while (opened) {
        ZrLib_TempValueRoot_End(&roots[--opened]);
    }
    if (roots != inlineRoots) {
        free(roots);
        free(values);
    }
    if (!completed) {
        TZrChar message[512] = {0};
        zr_rust_binding_copy_current_exception_message(state, message, sizeof(message));
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to call module export %s.%s%s%s", moduleName, exportName,
                                         message[0] ? ": " : "", message);
    }
    return ZR_RUST_BINDING_STATUS_OK;
}

/* session 导出调用把 host 参数临时 root 到目标 global，返回值再交给 owner 维持生命周期。 */
ZrRustBindingStatus zr_rust_binding_call_module_export_with_owner(
        ZrRustBindingExecutionOwner *owner,
        const TZrChar *moduleName,
        const TZrChar *exportName,
        ZrRustBindingValue *const *arguments,
        TZrSize argumentCount,
        ZrRustBindingValue **outResult,
        SZrExecutionBudget *budget) {
    SZrState *state;
    ZrRustBindingStatus status;
    SZrTypeValue resultValue;
    ZrRustBindingValue *resultHandle = ZR_NULL;
    TZrChar exceptionMessage[512];

    if (owner == ZR_NULL || owner->global == ZR_NULL || moduleName == ZR_NULL || exportName == ZR_NULL || outResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "session owner, moduleName, exportName, or outResult is null");
    }

    *outResult = ZR_NULL;
    exceptionMessage[0] = '\0';
    ZrCore_Value_ResetAsNull(&resultValue);
    state = owner->global->mainThreadState;

    if (state->executionBudget != ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "a project session export call is already active");
    }
    zr_rust_binding_reset_host_export_thread(state);
    state->executionBudget = budget;
    if (!ZrCore_ExecutionBudget_Poll(state, ZR_FALSE)) {
        return ZR_RUST_BINDING_STATUS_EXECUTION_TERMINATED;
    }

    ZrRustBindingExportLookup lookup = {moduleName, exportName, ZR_FALSE, {0}};
    if (ZrCore_Exception_TryRun(state, zr_rust_binding_find_export, &lookup) != ZR_THREAD_STATUS_FINE ||
        state->threadStatus != ZR_THREAD_STATUS_FINE) {
        zr_rust_binding_copy_current_exception_message(state, exceptionMessage, sizeof(exceptionMessage));
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to resolve module export %s.%s: %s",
                                         moduleName, exportName, exceptionMessage);
    }
    if (!lookup.found) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "module export %s.%s not found",
                                         moduleName,
                                         exportName);
    }
    moduleName = lookup.moduleName;
    if (!ZrCore_ExecutionBudget_Poll(state, ZR_FALSE)) {
        return ZR_RUST_BINDING_STATUS_EXECUTION_TERMINATED;
    }

    zr_rust_binding_reset_host_export_thread(state);
    status = zr_rust_binding_invoke_export(state, moduleName, exportName, arguments, argumentCount, &resultValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        return status;
    }

    resultHandle = zr_rust_binding_value_new_live(owner, &resultValue);
    if (resultHandle == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to create result value");
    }

    *outResult = resultHandle;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

static ZrRustBindingStatus zr_rust_binding_manifest_copy_entry_string(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        const TZrChar *source,
        TZrChar *buffer,
        TZrSize bufferSize,
        const TZrChar *fieldName) {
    if (zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex) == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "manifest entry index out of range");
    }
    if (!zr_rust_binding_copy_string_to_buffer(source != ZR_NULL ? source : "", buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL,
                                         "failed to copy manifest entry %s",
                                         fieldName != ZR_NULL ? fieldName : "field");
    }

    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

static TZrBool zr_rust_binding_join_path(const TZrChar *left,
                                         const TZrChar *right,
                                         TZrChar *buffer,
                                         TZrSize bufferSize) {
    TZrSize leftLength;
    TZrBool needsSeparator;
    int written;

    if (left == ZR_NULL || right == ZR_NULL || buffer == ZR_NULL || bufferSize == 0) {
        return ZR_FALSE;
    }

    leftLength = strlen(left);
    needsSeparator = leftLength > 0 && left[leftLength - 1] != '/' && left[leftLength - 1] != '\\';
    written = snprintf(buffer,
                       bufferSize,
                       needsSeparator ? "%s/%s" : "%s%s",
                       left,
                       right);
    return written >= 0 && (TZrSize)written < bufferSize;
}

static TZrBool zr_rust_binding_ensure_directory(const TZrChar *path) {
    TZrChar buffer[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize index;
    TZrSize length;

    if (path == ZR_NULL) {
        return ZR_FALSE;
    }

    length = strlen(path);
    if (length == 0 || length + 1U > sizeof(buffer)) {
        return ZR_FALSE;
    }

    memcpy(buffer, path, length + 1U);
    for (index = 0; index < length; index++) {
        if (buffer[index] != '/' && buffer[index] != '\\') {
            continue;
        }
        if (index == 0 || (index == 2 && buffer[1] == ':')) {
            continue;
        }
        buffer[index] = '\0';
        if (buffer[0] != '\0' && ZR_RUST_BINDING_MKDIR(buffer) != 0 && errno != EEXIST) {
            buffer[index] = '/';
            return ZR_FALSE;
        }
        buffer[index] = '/';
    }

    return ZR_RUST_BINDING_MKDIR(buffer) == 0 || errno == EEXIST;
}

static TZrBool zr_rust_binding_write_text_file(const TZrChar *path, const TZrChar *text) {
    FILE *file;

    if (path == ZR_NULL || text == ZR_NULL || !ZrCli_Project_EnsureParentDirectory(path)) {
        return ZR_FALSE;
    }

    file = fopen(path, "wb");
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }

    fwrite(text, 1, strlen(text), file);
    fclose(file);
    return ZR_TRUE;
}

static void zr_rust_binding_apply_runtime_options(const ZrRustBindingRuntime *runtime, SZrGlobalState *global) {
    if (runtime == ZR_NULL || global == ZR_NULL) {
        return;
    }

#if ZR_BINDING_HAS_JIT
    if (runtime->jitMode) {
        SZrJitOptions jit = {ZR_JIT_ENTRY_ABI, runtime->jitMode, runtime->jitThreshold,
                            runtime->jitQueueCapacity, runtime->jitWorkers, runtime->jitCodeBudget};
        (void)ZrJit_Configure(global, &jit);
    }
#endif
    if (runtime->options.heapLimitBytes > 0U) {
        ZrCore_GarbageCollector_SetHeapLimitBytes(global, (TZrMemoryOffset)runtime->options.heapLimitBytes);
    }
    if (runtime->options.pauseBudgetUs > 0U || runtime->options.remarkBudgetUs > 0U) {
        ZrCore_GarbageCollector_SetPauseBudgetUs(global,
                                                 runtime->options.pauseBudgetUs,
                                                 runtime->options.remarkBudgetUs);
    }
    if (runtime->options.workerCount > 0U) {
        ZrCore_GarbageCollector_SetWorkerCount(global, runtime->options.workerCount);
    }
}

static TZrBool zr_rust_binding_runtime_bootstrap_callback(SZrGlobalState *global, TZrPtr userData) {
    return zr_rust_binding_runtime_register_native_modules((ZrRustBindingRuntime *)userData, global);
}

void zr_rust_binding_clear_error(void) {
    g_zr_rust_binding_last_error.status = ZR_RUST_BINDING_STATUS_OK;
    g_zr_rust_binding_last_error.message[0] = '\0';
}

ZrRustBindingStatus zr_rust_binding_set_error(ZrRustBindingStatus status, const TZrChar *format, ...) {
    va_list arguments;

    g_zr_rust_binding_last_error.status = status;
    if (format == ZR_NULL) {
        g_zr_rust_binding_last_error.message[0] = '\0';
        return status;
    }

    va_start(arguments, format);
    vsnprintf(g_zr_rust_binding_last_error.message,
              sizeof(g_zr_rust_binding_last_error.message),
              format,
              arguments);
    va_end(arguments);
    return status;
}

void ZrRustBinding_GetLastErrorInfo(ZrRustBindingErrorInfo *outErrorInfo) {
    if (outErrorInfo != ZR_NULL) {
        *outErrorInfo = g_zr_rust_binding_last_error;
    }
}

ZrRustBindingStatus ZrRustBinding_Runtime_NewBare(const ZrRustBindingRuntimeOptions *options,
                                                  ZrRustBindingRuntime **outRuntime) {
    ZrRustBindingRuntime *runtime;

    if (outRuntime == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "outRuntime is null");
    }

    runtime = (ZrRustBindingRuntime *)calloc(1, sizeof(*runtime));
    if (runtime == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to allocate runtime");
    }

    if (options != ZR_NULL) {
        runtime->options = *options;
    }
    runtime->standardProfile = ZR_FALSE;
    *outRuntime = runtime;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_Runtime_NewStandard(const ZrRustBindingRuntimeOptions *options,
                                                      ZrRustBindingRuntime **outRuntime) {
    ZrRustBindingStatus status = ZrRustBinding_Runtime_NewBare(options, outRuntime);
    if (status == ZR_RUST_BINDING_STATUS_OK) {
        (*outRuntime)->standardProfile = ZR_TRUE;
    }
    return status;
}

ZrRustBindingStatus ZrRustBinding_Runtime_NewBareEx(const ZrRustBindingRuntimeOptionsEx *options,
                                                    ZrRustBindingRuntime **outRuntime) {
    if (!outRuntime) return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "outRuntime is null");
    *outRuntime = ZR_NULL;
    if (!options || options->structSize < sizeof(*options)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "runtime options too small");
    }
    ZrRustBindingStatus status = ZrRustBinding_Runtime_NewBare(&options->runtime, outRuntime);
    if (status == ZR_RUST_BINDING_STATUS_OK) {
        (*outRuntime)->allocator = options->allocator;
        (*outRuntime)->allocatorContext = options->allocatorContext;
    }
    return status;
}

ZrRustBindingStatus ZrRustBinding_Runtime_NewStandardEx(const ZrRustBindingRuntimeOptionsEx *options,
                                                        ZrRustBindingRuntime **outRuntime) {
    ZrRustBindingStatus status = ZrRustBinding_Runtime_NewBareEx(options, outRuntime);
    if (status == ZR_RUST_BINDING_STATUS_OK) (*outRuntime)->standardProfile = ZR_TRUE;
    return status;
}

ZrRustBindingStatus ZrRustBinding_Runtime_SetJit(ZrRustBindingRuntime *runtime, uint32_t mode,
        uint32_t threshold, uint32_t queueCapacity, uint32_t workers, uint64_t codeBudget) {
    if (!runtime || mode > 2 || (mode && (!threshold || !queueCapacity || queueCapacity > 4096 ||
        !workers || workers > 16 || !codeBudget)))
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "invalid JIT configuration");
#if !ZR_BINDING_HAS_JIT
    if (mode) return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_UNSUPPORTED, "JIT provider unavailable");
#endif
    runtime->jitMode = mode;
    runtime->jitThreshold = threshold;
    runtime->jitQueueCapacity = queueCapacity;
    runtime->jitWorkers = workers;
    runtime->jitCodeBudget = codeBudget;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

static ZrRustBindingStatus zr_rust_binding_jit_stats(ZrRustBindingExecutionOwner *owner, ZrRustBindingJitStatsV1 *out) {
    if (!out) return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "missing JIT statistics output");
    memset(out, 0, sizeof(*out));
#if ZR_BINDING_HAS_JIT
    SZrJitStats stats;
    if (owner && ZrJit_Stats(owner->global, &stats)) {
        memcpy(out->submitted, stats.submitted, sizeof(out->submitted));
        memcpy(out->published, stats.published, sizeof(out->published));
        memcpy(out->calls, stats.calls, sizeof(out->calls));
        memcpy(out->compileMicros, stats.compileMicros, sizeof(out->compileMicros));
        out->fallbacks = stats.fallbacks;
        out->failures = stats.failures;
        out->guardExits = stats.guardExits;
        out->polls = stats.polls;
        out->codeBytes = stats.codeBytes;
        out->branches = stats.branches;
        out->backedges = stats.backedges;
        out->nativeInstructions = stats.nativeInstructions;
        out->promotionMicros = stats.promotionMicros;
        out->rejected = stats.rejected;
        out->interpretedInstructions = stats.interpretedInstructions;
        out->osrEntries = stats.osrEntries;
        out->nativeResumes = stats.nativeResumes;
        out->fieldHits = stats.fieldHits;
        out->fieldMisses = stats.fieldMisses;
        out->callResumes = stats.callResumes;
        out->queueWaitMicros = stats.queueWaitMicros;
        out->cacheEvictions = stats.cacheEvictions;
        out->pending = stats.pending;
        out->unsupported = stats.unsupported;
        memcpy(out->tierInstructions, stats.tierInstructions, sizeof(out->tierInstructions));
        zr_rust_binding_clear_error();
        return ZR_RUST_BINDING_STATUS_OK;
    }
#else
    (void)owner;
#endif
    return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_UNSUPPORTED, "no active JIT for this handle");
}

ZrRustBindingStatus ZrRustBinding_Value_JitStatsV1(const ZrRustBindingValue *value, ZrRustBindingJitStatsV1 *out) {
    return zr_rust_binding_jit_stats(value && value->storageKind == ZR_RUST_BINDING_VALUE_STORAGE_VM
                                      ? value->storage.vmValue.owner : NULL, out);
}
ZrRustBindingStatus ZrRustBinding_ProjectSession_JitStatsV1(const ZrRustBindingProjectSession *session, ZrRustBindingJitStatsV1 *out) {
    return zr_rust_binding_jit_stats(session ? session->owner : NULL, out);
}

ZrRustBindingStatus ZrRustBinding_Runtime_Free(ZrRustBindingRuntime *runtime) {
    zr_rust_binding_runtime_native_registry_free(runtime);
    free(runtime);
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_Project_Scaffold(const ZrRustBindingScaffoldOptions *options,
                                                   ZrRustBindingProjectWorkspace **outWorkspace) {
    TZrChar projectFile[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar sourceDirectory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar binaryDirectory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar mainSourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar manifestContent[512];
    ZrRustBindingProjectWorkspace *workspace;
    int projectFileLength;

    if (options == ZR_NULL || outWorkspace == ZR_NULL || options->rootPath == ZR_NULL || options->projectName == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "scaffold options are incomplete");
    }

    /* 四条脚手架路径先全部拼好并确认没有截断，之后才创建目录；
     * 否则根目录会在拒绝之前落盘，截断后的项目文件路径也会被照常写入。 */
    projectFileLength = snprintf(projectFile,
                                 sizeof(projectFile),
                                 "%s/%s.zrp",
                                 options->rootPath,
                                 options->projectName);
    if (!zr_rust_binding_join_path(options->rootPath, "src", sourceDirectory, sizeof(sourceDirectory)) ||
        !zr_rust_binding_join_path(options->rootPath, "bin", binaryDirectory, sizeof(binaryDirectory)) ||
        !zr_rust_binding_join_path(options->rootPath, "src/main.zr", mainSourcePath, sizeof(mainSourcePath)) ||
        projectFileLength < 0 || (TZrSize)projectFileLength >= sizeof(projectFile)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_IO_ERROR, "scaffold path is too long");
    }

    if (!zr_rust_binding_ensure_directory(options->rootPath) ||
        !zr_rust_binding_ensure_directory(sourceDirectory) ||
        !zr_rust_binding_ensure_directory(binaryDirectory)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_IO_ERROR, "failed to prepare scaffold directories");
    }

    if (!options->overwriteExisting &&
        (ZrLibrary_File_Exist((TZrNativeString)projectFile) == ZR_LIBRARY_FILE_IS_FILE ||
         ZrLibrary_File_Exist((TZrNativeString)mainSourcePath) == ZR_LIBRARY_FILE_IS_FILE)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_ALREADY_EXISTS,
                                         "project scaffold already exists under %s",
                                         options->rootPath);
    }

    /* BUG: projectName 直接进入固定长度 JSON 缓冲区；引号/反斜杠会破坏清单，长名称可被截断。 */
    snprintf(manifestContent,
             sizeof(manifestContent),
             "{\n  \"name\": \"%s\",\n  \"source\": \"src\",\n  \"binary\": \"bin\",\n  \"entry\": \"main\"\n}\n",
             options->projectName);
    if (!zr_rust_binding_write_text_file(projectFile, manifestContent) ||
        !zr_rust_binding_write_text_file(mainSourcePath, "return \"hello zr\";\n")) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_IO_ERROR, "failed to write scaffold files");
    }

    workspace = (ZrRustBindingProjectWorkspace *)calloc(1, sizeof(*workspace));
    if (workspace == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to allocate workspace");
    }

    if (zr_rust_binding_workspace_init(projectFile, workspace) != ZR_RUST_BINDING_STATUS_OK) {
        free(workspace);
        return g_zr_rust_binding_last_error.status;
    }

    *outWorkspace = workspace;
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_Project_Open(const TZrChar *projectPath, ZrRustBindingProjectWorkspace **outWorkspace) {
    ZrRustBindingProjectWorkspace *workspace;

    if (projectPath == ZR_NULL || outWorkspace == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "projectPath or outWorkspace is null");
    }

    workspace = (ZrRustBindingProjectWorkspace *)calloc(1, sizeof(*workspace));
    if (workspace == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to allocate workspace");
    }

    if (zr_rust_binding_workspace_init(projectPath, workspace) != ZR_RUST_BINDING_STATUS_OK) {
        free(workspace);
        return g_zr_rust_binding_last_error.status;
    }

    *outWorkspace = workspace;
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_Free(ZrRustBindingProjectWorkspace *workspace) {
    free(workspace);
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_GetProjectPath(const ZrRustBindingProjectWorkspace *workspace,
                                                                 TZrChar *buffer,
                                                                 TZrSize bufferSize) {
    if (workspace == ZR_NULL || !zr_rust_binding_copy_string_to_buffer(workspace->context.projectPath, buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL, "failed to copy project path");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_GetProjectRoot(const ZrRustBindingProjectWorkspace *workspace,
                                                                 TZrChar *buffer,
                                                                 TZrSize bufferSize) {
    if (workspace == ZR_NULL || !zr_rust_binding_copy_string_to_buffer(workspace->context.projectRoot, buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL, "failed to copy project root");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_GetManifestPath(const ZrRustBindingProjectWorkspace *workspace,
                                                                  TZrChar *buffer,
                                                                  TZrSize bufferSize) {
    if (workspace == ZR_NULL || !zr_rust_binding_copy_string_to_buffer(workspace->context.manifestPath, buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL, "failed to copy manifest path");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_GetEntryModule(const ZrRustBindingProjectWorkspace *workspace,
                                                                 TZrChar *buffer,
                                                                 TZrSize bufferSize) {
    if (workspace == ZR_NULL || !zr_rust_binding_copy_string_to_buffer(workspace->context.entryModule, buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL, "failed to copy entry module");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_ResolveArtifacts(const ZrRustBindingProjectWorkspace *workspace,
                                                                   const TZrChar *moduleName,
                                                                   TZrChar *zroBuffer,
                                                                   TZrSize zroBufferSize,
                                                                   TZrChar *zriBuffer,
                                                                   TZrSize zriBufferSize) {
    const TZrChar *effectiveModuleName;

    if (workspace == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "workspace is null");
    }

    effectiveModuleName = moduleName != ZR_NULL ? moduleName : workspace->context.entryModule;
    if ((zroBuffer != ZR_NULL && !ZrCli_Project_ResolveBinaryPath(&workspace->context, effectiveModuleName, zroBuffer, zroBufferSize)) ||
        (zriBuffer != ZR_NULL && !ZrCli_Project_ResolveIntermediatePath(&workspace->context, effectiveModuleName, zriBuffer, zriBufferSize))) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL, "failed to resolve artifact paths");
    }

    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectWorkspace_LoadManifest(
        const ZrRustBindingProjectWorkspace *workspace,
        ZrRustBindingManifestSnapshot **outManifestSnapshot) {
    ZrRustBindingManifestSnapshot *manifestSnapshot;

    if (workspace == ZR_NULL || outManifestSnapshot == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "workspace or outManifestSnapshot is null");
    }

    manifestSnapshot = (ZrRustBindingManifestSnapshot *)calloc(1, sizeof(*manifestSnapshot));
    if (manifestSnapshot == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                         "failed to allocate manifest snapshot");
    }

    ZrCli_Project_Manifest_Init(&manifestSnapshot->manifest);
    if (!ZrCli_Project_LoadManifest(&workspace->context, &manifestSnapshot->manifest)) {
        ZrCli_Project_Manifest_Free(&manifestSnapshot->manifest);
        free(manifestSnapshot);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_IO_ERROR,
                                         "failed to load manifest: %s",
                                         workspace->context.manifestPath);
    }

    *outManifestSnapshot = manifestSnapshot;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetVersion(const ZrRustBindingManifestSnapshot *manifestSnapshot,
                                                              TZrUInt32 *outVersion) {
    if (manifestSnapshot == ZR_NULL || outVersion == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "manifestSnapshot or outVersion is null");
    }

    *outVersion = manifestSnapshot->manifest.version;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryCount(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize *outEntryCount) {
    if (manifestSnapshot == ZR_NULL || outEntryCount == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "manifestSnapshot or outEntryCount is null");
    }

    *outEntryCount = manifestSnapshot->manifest.count;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_FindEntry(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        const TZrChar *moduleName,
        TZrSize *outEntryIndex) {
    TZrSize index;

    if (manifestSnapshot == ZR_NULL || moduleName == ZR_NULL || outEntryIndex == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "manifestSnapshot, moduleName, or outEntryIndex is null");
    }

    for (index = 0; index < manifestSnapshot->manifest.count; index++) {
        if (strcmp(manifestSnapshot->manifest.entries[index].moduleName, moduleName) == 0) {
            *outEntryIndex = index;
            zr_rust_binding_clear_error();
            return ZR_RUST_BINDING_STATUS_OK;
        }
    }

    return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                     "manifest entry not found: %s",
                                     moduleName);
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryModuleName(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry != ZR_NULL ? entry->moduleName : ZR_NULL,
                                                      buffer,
                                                      bufferSize,
                                                      "moduleName");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntrySourceHash(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry != ZR_NULL ? entry->sourceHash : ZR_NULL,
                                                      buffer,
                                                      bufferSize,
                                                      "sourceHash");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryZroHash(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry != ZR_NULL ? entry->zroHash : ZR_NULL,
                                                      buffer,
                                                      bufferSize,
                                                      "zroHash");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryZroPath(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry != ZR_NULL ? entry->zroPath : ZR_NULL,
                                                      buffer,
                                                      bufferSize,
                                                      "zroPath");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryZriPath(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry != ZR_NULL ? entry->zriPath : ZR_NULL,
                                                      buffer,
                                                      bufferSize,
                                                      "zriPath");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryImportCount(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrSize *outImportCount) {
    const SZrCliManifestEntry *entry;

    if (outImportCount == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "outImportCount is null");
    }

    entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);
    if (entry == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "manifest entry index out of range");
    }

    *outImportCount = entry->imports.count;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_GetEntryImport(
        const ZrRustBindingManifestSnapshot *manifestSnapshot,
        TZrSize entryIndex,
        TZrSize importIndex,
        TZrChar *buffer,
        TZrSize bufferSize) {
    const SZrCliManifestEntry *entry = zr_rust_binding_manifest_entry_at(manifestSnapshot, entryIndex);

    if (entry == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "manifest entry index out of range");
    }
    if (importIndex >= entry->imports.count) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "manifest import index out of range");
    }

    return zr_rust_binding_manifest_copy_entry_string(manifestSnapshot,
                                                      entryIndex,
                                                      entry->imports.items[importIndex],
                                                      buffer,
                                                      bufferSize,
                                                      "import");
}

ZrRustBindingStatus ZrRustBinding_ManifestSnapshot_Free(ZrRustBindingManifestSnapshot *manifestSnapshot) {
    if (manifestSnapshot != ZR_NULL) {
        ZrCli_Project_Manifest_Free(&manifestSnapshot->manifest);
        free(manifestSnapshot);
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

/* 编译委托 CLI 项目编译管线；提供 runtime 时 bootstrap 会先注册它的 native modules。 */
ZrRustBindingStatus ZrRustBinding_Project_Compile(ZrRustBindingRuntime *runtime,
                                                  const ZrRustBindingProjectWorkspace *workspace,
                                                  const ZrRustBindingCompileOptions *options,
                                                  ZrRustBindingCompileResult **outCompileResult) {
    SZrCliCommand command;
    SZrCliCompileSummary summary;
    ZrRustBindingCompileResult *compileResult;

    if (workspace == ZR_NULL || outCompileResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "workspace or outCompileResult is null");
    }

    memset(&command, 0, sizeof(command));
    memset(&summary, 0, sizeof(summary));
    command.mode = ZR_CLI_MODE_COMPILE_PROJECT;
    command.executionMode = ZR_CLI_EXECUTION_MODE_INTERP;
    command.allocator = runtime ? runtime->allocator : ZR_NULL;
    command.allocatorContext = runtime ? runtime->allocatorContext : ZR_NULL;
    command.projectPath = workspace->context.projectPath;
    command.emitIntermediate = options != ZR_NULL ? options->emitIntermediate : ZR_FALSE;
    command.incremental = options != ZR_NULL ? options->incremental : ZR_FALSE;

    if (!ZrCli_Compiler_CompileProjectWithSummaryAndBootstrap(&command,
                                                              &summary,
                                                              runtime != ZR_NULL
                                                                      ? zr_rust_binding_runtime_bootstrap_callback
                                                                      : ZR_NULL,
                                                              runtime)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_COMPILE_ERROR,
                                         "failed to compile project: %s",
                                         workspace->context.projectPath);
    }

    compileResult = (ZrRustBindingCompileResult *)calloc(1, sizeof(*compileResult));
    if (compileResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to allocate compile result");
    }

    compileResult->compiledCount = summary.compiledCount;
    compileResult->skippedCount = summary.skippedCount;
    compileResult->removedCount = summary.removedCount;
    *outCompileResult = compileResult;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_CompileResult_GetCounts(const ZrRustBindingCompileResult *compileResult,
                                                          TZrSize *outCompiledCount,
                                                          TZrSize *outSkippedCount,
                                                          TZrSize *outRemovedCount) {
    if (compileResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "compileResult is null");
    }

    if (outCompiledCount != ZR_NULL) {
        *outCompiledCount = compileResult->compiledCount;
    }
    if (outSkippedCount != ZR_NULL) {
        *outSkippedCount = compileResult->skippedCount;
    }
    if (outRemovedCount != ZR_NULL) {
        *outRemovedCount = compileResult->removedCount;
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_CompileResult_Free(ZrRustBindingCompileResult *compileResult) {
    free(compileResult);
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

/* 每次 Run 新建项目 global；执行结果的 Value root 持有它，直到最后一个相关句柄释放。 */
ZrRustBindingStatus ZrRustBinding_Project_Run(ZrRustBindingRuntime *runtime,
                                              const ZrRustBindingProjectWorkspace *workspace,
                                              const ZrRustBindingRunOptions *options,
                                              ZrRustBindingValue **outResult) {
    SZrCliCommand command;
    SZrCliPreparedProjectRuntime prepared;
    SZrCliRunCapture capture;
    ZrRustBindingExecutionOwner *owner;
    ZrRustBindingValue *value;

    if (runtime == ZR_NULL || workspace == ZR_NULL || outResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "runtime, workspace, or outResult is null");
    }
    if (!runtime->standardProfile) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_UNSUPPORTED,
                                         "bare runtime execution is not implemented yet");
    }

    memset(&command, 0, sizeof(command));
    command.mode = (options != ZR_NULL && options->moduleName != ZR_NULL)
                           ? ZR_CLI_MODE_RUN_PROJECT_MODULE
                           : ZR_CLI_MODE_RUN_PROJECT;
    command.executionMode = options != ZR_NULL && options->executionMode == ZR_RUST_BINDING_EXECUTION_MODE_BINARY
                                    ? ZR_CLI_EXECUTION_MODE_BINARY
                                    : ZR_CLI_EXECUTION_MODE_INTERP;
    command.allocator = runtime ? runtime->allocator : ZR_NULL;
    command.allocatorContext = runtime ? runtime->allocatorContext : ZR_NULL;
    command.projectPath = workspace->context.projectPath;
    command.moduleName = options != ZR_NULL ? options->moduleName : ZR_NULL;
    command.programArgs = options != ZR_NULL ? options->programArgs : ZR_NULL;
    command.programArgCount = options != ZR_NULL ? options->programArgCount : 0U;

    if (!ZrCli_Runtime_PrepareProjectExecutionWithBootstrap(&command,
                                                            &prepared,
                                                            zr_rust_binding_runtime_bootstrap_callback,
                                                            runtime)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to run project: %s",
                                         workspace->context.projectPath);
    }

    zr_rust_binding_apply_runtime_options(runtime, prepared.global);
    /* Project exports become visible only after the entry module has been loaded into this global. */
    if (!ZrCli_Runtime_RunPreparedProjectCapture(&prepared, &command, &capture)) {
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to run project: %s",
                                         workspace->context.projectPath);
    }

    owner = zr_rust_binding_execution_owner_new(capture.global, runtime);
    if (owner == ZR_NULL) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to retain execution owner");
    }

    value = zr_rust_binding_value_new_live(owner, &capture.result);
    zr_rust_binding_execution_owner_release(owner);
    capture.global = ZR_NULL;
    ZrCli_Runtime_RunCapture_Free(&capture);
    if (value == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to create result value");
    }

    *outResult = value;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

/* 一次性导出调用执行入口并清理入口帧，再在同一 global 调用目标导出；需复用状态时应使用 ProjectSession。 */
ZrRustBindingStatus ZrRustBinding_Project_CallModuleExport(ZrRustBindingRuntime *runtime,
                                                           const ZrRustBindingProjectWorkspace *workspace,
                                                           const ZrRustBindingRunOptions *options,
                                                           const TZrChar *moduleName,
                                                           const TZrChar *exportName,
                                                           ZrRustBindingValue *const *arguments,
                                                           TZrSize argumentCount,
                                                           ZrRustBindingValue **outResult) {
    TZrChar moduleKey[ZR_LIBRARY_MAX_PATH_LENGTH];
    SZrCliCommand command;
    SZrCliPreparedProjectRuntime prepared;
    SZrCliRunCapture capture;
    SZrState *state = ZR_NULL;
    ZrRustBindingStatus status;
    SZrTypeValue resultValue;
    ZrRustBindingExecutionOwner *owner = ZR_NULL;
    ZrRustBindingValue *resultHandle = ZR_NULL;

    if (runtime == ZR_NULL || workspace == ZR_NULL || moduleName == ZR_NULL || exportName == ZR_NULL || outResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "runtime, workspace, moduleName, exportName, or outResult is null");
    }
    if (!runtime->standardProfile) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_UNSUPPORTED,
                                         "bare runtime execution is not implemented yet");
    }

    *outResult = ZR_NULL;
    ZrCore_Value_ResetAsNull(&resultValue);
    zr_rust_binding_init_project_command(&command, workspace, options);
    command.allocator = runtime ? runtime->allocator : ZR_NULL;
    command.allocatorContext = runtime ? runtime->allocatorContext : ZR_NULL;
    if ((options == ZR_NULL || options->moduleName == ZR_NULL) &&
        workspace->context.entryModule[0] != '\0' &&
        strcmp(moduleName, workspace->context.entryModule) == 0) {
        command.mode = ZR_CLI_MODE_RUN_PROJECT_MODULE;
        command.moduleName = moduleName;
    }

    if (!ZrCli_Runtime_PrepareProjectExecutionWithBootstrap(&command,
                                                            &prepared,
                                                            zr_rust_binding_runtime_bootstrap_callback,
                                                            runtime)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to prepare project runtime for export call: %s",
                                         workspace->context.projectPath);
    }

    zr_rust_binding_apply_runtime_options(runtime, prepared.global);
    if (!ZrCli_Runtime_RunPreparedProjectCapture(&prepared, &command, &capture)) {
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to load project entry for export call: %s",
                                         workspace->context.projectPath);
    }

    state = capture.global->mainThreadState;
    moduleName = zr_rust_binding_project_export_key(state, moduleName, moduleKey, sizeof(moduleKey));
    if (ZrLib_Module_GetExport(state, moduleName, exportName) == ZR_NULL) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_NOT_FOUND,
                                         "module export %s.%s not found",
                                         moduleName,
                                         exportName);
    }
    zr_rust_binding_reset_host_export_thread(state);

    status = zr_rust_binding_invoke_export(state, moduleName, exportName, arguments, argumentCount, &resultValue);
    if (status != ZR_RUST_BINDING_STATUS_OK) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return status;
    }

    owner = zr_rust_binding_execution_owner_new(capture.global, runtime);
    if (owner == ZR_NULL) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to retain execution owner");
    }

    capture.global = ZR_NULL;
    resultHandle = zr_rust_binding_value_new_live(owner, &resultValue);
    zr_rust_binding_execution_owner_release(owner);
    ZrCli_Runtime_RunCapture_Free(&capture);
    ZrCli_Runtime_PreparedProject_Free(&prepared);
    if (resultHandle == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR, "failed to create result value");
    }

    *outResult = resultHandle;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

/* session 保留已运行入口的 global；Export、GcStep、Checkpoint 共用该 owner，调用方须串行使用。 */
typedef struct ZrRustBindingSessionEntry {
    const TZrChar *name;
    SZrGcRootLease nameRoot;
    TZrBool loaded;
} ZrRustBindingSessionEntry;

static void zr_rust_binding_import_entry(SZrState *state, TZrPtr argument) {
    ZrRustBindingSessionEntry *entry = argument;
    SZrString *name = ZrCore_String_CreateTryHitCache(state, (TZrNativeString)entry->name);
    if (name != ZR_NULL && ZrCore_Gc_RootLeaseAcquire(state, ZR_CAST_RAW_OBJECT_AS_SUPER(name), &entry->nameRoot)) {
        entry->loaded = ZrCore_Module_ImportByPath(state, name) != ZR_NULL;
    }
}

/* An interpreted session retains the entry module, not the CLI's top-level
 * return value. Initialize through the same loader its subsequent exports use. */
static TZrBool zr_rust_binding_start_interpreted_session(SZrCliPreparedProjectRuntime *prepared,
                                                         SZrCliRunCapture *capture) {
    SZrState *state = prepared->global->mainThreadState;
    const SZrLibrary_Project *project = ZrLibrary_Project_GetFromGlobal(prepared->global);
    ZrRustBindingSessionEntry entry = {prepared->effectiveEntryModule, {0}, ZR_FALSE};
    if (project == ZR_NULL || project->memoryPolicy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
        return ZR_FALSE;
    }
    EZrThreadStatus status = ZrCore_Exception_TryRun(state, zr_rust_binding_import_entry, &entry);
    ZrCore_Gc_RootLeaseRelease(prepared->global, &entry.nameRoot);
    if (status != ZR_THREAD_STATUS_FINE || state->threadStatus != ZR_THREAD_STATUS_FINE || !entry.loaded) {
        return ZR_FALSE;
    }
    memset(capture, 0, sizeof(*capture));
    ZrCore_Value_ResetAsNull(&capture->result);
    prepared->global->scriptEntryKey = ZR_NULL;
    capture->global = prepared->global;
    prepared->global = ZR_NULL;
    return ZR_TRUE;
}

ZrRustBindingStatus ZrRustBinding_ProjectSession_Start(ZrRustBindingRuntime *runtime,
                                                       const ZrRustBindingProjectWorkspace *workspace,
                                                       const ZrRustBindingRunOptions *options,
                                                       ZrRustBindingProjectSession **outSession) {
    SZrCliCommand command;
    SZrCliPreparedProjectRuntime prepared;
    SZrCliRunCapture capture;
    ZrRustBindingExecutionOwner *owner = ZR_NULL;
    ZrRustBindingProjectSession *session;

    if (runtime == ZR_NULL || workspace == ZR_NULL || outSession == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "runtime, workspace, or outSession is null");
    }
    if (!runtime->standardProfile) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_UNSUPPORTED,
                                         "bare runtime execution is not implemented yet");
    }

    *outSession = ZR_NULL;
    zr_rust_binding_init_project_command(&command, workspace, options);
    command.allocator = runtime ? runtime->allocator : ZR_NULL;
    command.allocatorContext = runtime ? runtime->allocatorContext : ZR_NULL;

    if (!ZrCli_Runtime_PrepareProjectExecutionWithBootstrap(&command,
                                                            &prepared,
                                                            zr_rust_binding_runtime_bootstrap_callback,
                                                            runtime)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to prepare project session: %s",
                                         workspace->context.projectPath);
    }

    zr_rust_binding_apply_runtime_options(runtime, prepared.global);
    if (!(command.executionMode == ZR_CLI_EXECUTION_MODE_INTERP
              ? zr_rust_binding_start_interpreted_session(&prepared, &capture)
              : ZrCli_Runtime_RunPreparedProjectCapture(&prepared, &command, &capture))) {
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                                         "failed to load project entry for session: %s",
                                         workspace->context.projectPath);
    }

    owner = zr_rust_binding_execution_owner_new(capture.global, runtime);
    if (owner == ZR_NULL) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                         "failed to retain project session owner");
    }

    zr_rust_binding_reset_host_export_thread(capture.global->mainThreadState);

    capture.global = ZR_NULL;
    session = (ZrRustBindingProjectSession *)calloc(1, sizeof(*session));
    if (session == ZR_NULL) {
        zr_rust_binding_execution_owner_release(owner);
        ZrCli_Runtime_RunCapture_Free(&capture);
        ZrCli_Runtime_PreparedProject_Free(&prepared);
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                         "failed to allocate project session");
    }

    session->owner = owner;
    ZrCli_Runtime_RunCapture_Free(&capture);
    ZrCli_Runtime_PreparedProject_Free(&prepared);

    *outSession = session;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectSession_CallModuleExport(ZrRustBindingProjectSession *session,
                                                                  const TZrChar *moduleName,
                                                                  const TZrChar *exportName,
                                                                  ZrRustBindingValue *const *arguments,
                                                                  TZrSize argumentCount,
                                                                  ZrRustBindingValue **outResult) {
    ZrRustBindingStatus status;
    if (session == ZR_NULL || session->owner == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "project session is null");
    }

    if (session->owner->activeCall) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "project session is unavailable or already executing an export");
    }
    session->owner->activeCall = ZR_TRUE;
    status = zr_rust_binding_call_module_export_with_owner(session->owner,
                                                         moduleName,
                                                         exportName,
                                                         arguments,
                                                         argumentCount,
                                                         outResult,
                                                         ZR_NULL);
    /* The error message has been copied to the binding error record. Close
     * abandoned VM frames now so rollback sees a quiescent session boundary. */
    if (status != ZR_RUST_BINDING_STATUS_OK)
        zr_rust_binding_reset_host_export_thread(session->owner->global->mainThreadState);
    session->owner->activeCall = ZR_FALSE;
    return status;
}

ZrRustBindingStatus ZrRustBinding_ProjectSession_GcStep(ZrRustBindingProjectSession *session,
                                                        TZrUInt64 maxPauseMicros,
                                                        ZrRustBindingGcStepResult *outResult) {
    SZrGlobalState *global;
    SZrGarbageCollectorStatsSnapshot snapshot;
    TZrUInt64 crossBoundaryReferenceCount;
    TZrSize liveOwnerReferenceCount;

    if (session == ZR_NULL || session->owner == ZR_NULL || session->owner->global == ZR_NULL ||
        session->owner->global->mainThreadState == ZR_NULL || outResult == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "project session or GC step result is null");
    }
    if (session->owner->activeCall) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "project session is unavailable or already executing an export");
    }

    global = session->owner->global;
    memset(outResult, 0, sizeof(*outResult));
    memset(&snapshot, 0, sizeof(snapshot));
    ZrCore_GarbageCollector_GetStatsSnapshot(global, &snapshot);
    ZrCore_GarbageCollector_SetPauseBudgetUs(global, maxPauseMicros, snapshot.remarkBudgetUs);
    ZrCore_GarbageCollector_GcStep(global->mainThreadState);
    memset(&snapshot, 0, sizeof(snapshot));
    ZrCore_GarbageCollector_GetStatsSnapshot(global, &snapshot);

    /* Owner references held by checkpoints are storage roots, not live Value
     * handles crossing the binding boundary.  Keep the session reference and
     * subtract the separately tracked checkpoint references before reporting
     * the public statistic. */
    liveOwnerReferenceCount = session->owner->refCount > session->owner->checkpointRefCount
            ? session->owner->refCount - session->owner->checkpointRefCount
            : 0u;
    crossBoundaryReferenceCount = liveOwnerReferenceCount > 0u
            ? (TZrUInt64)(liveOwnerReferenceCount - 1u)
            : 0u;
    outResult->pauseMicros = snapshot.lastStepDurationUs;
    outResult->crossBoundaryReferenceCount = crossBoundaryReferenceCount;
    outResult->rootCount = (TZrUInt64)snapshot.ignoredObjectCount + crossBoundaryReferenceCount;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_ProjectSession_Free(ZrRustBindingProjectSession *session) {
    if (session != ZR_NULL) {
        zr_rust_binding_execution_owner_release(session->owner);
        free(session);
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}
