/* Host plans own placement, not module objects. Both paths publish through the VM registry. */
static SZrPlannedModule *module_plan_find(SZrLibraryAotRuntimeState *runtime, const TZrChar *key) {
    if (!runtime || !key) return ZR_NULL;
    for (TZrSize i = 0; i < runtime->planCount; ++i)
        if (!strcmp(runtime->plan[i].key, key)) return &runtime->plan[i];
    return ZR_NULL;
}

static TZrBool module_plan_local_key(const char *key) {
    if (!key || !*key || strlen(key) >= ZR_LIBRARY_MAX_PATH_LENGTH) return ZR_FALSE;
    TZrBool first = ZR_TRUE;
    for (; *key; ++key) {
        char c = *key;
        if (c == '/' && !first) { first = ZR_TRUE; continue; }
        if (!(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (!first && c >= '0' && c <= '9'))) return ZR_FALSE;
        first = ZR_FALSE;
    }
    return !first;
}

/* Hash and deserialize the same immutable snapshot, including when the package on
 * disk is replaced between validation and the first call. The IO owns the snapshot. */
typedef struct SZrPlannedBinary { TZrSize remaining; } SZrPlannedBinary;

static TZrBytePtr module_plan_read(SZrState *state, TZrPtr ctx, TZrSize *size) {
    SZrPlannedBinary *reader = (SZrPlannedBinary *)ctx;
    (void)state;
    *size = reader->remaining;
    reader->remaining = 0;
    return *size ? (TZrBytePtr)(reader + 1) : ZR_NULL;
}

static void module_plan_close(SZrState *state, TZrPtr ctx) { (void)state; free(ctx); }

static TZrBool module_plan_binary_reader(SZrState *state, TZrNativeString key, TZrNativeString unused, SZrIo *io) {
    SZrLibraryAotRuntimeState *runtime = aot_runtime_get_state_from_global(state->global);
    SZrPlannedModule *row = module_plan_find(runtime, key);
    TZrChar path[ZR_LIBRARY_MAX_PATH_LENGTH], hash[17];
    SZrPlannedBinary *reader = ZR_NULL;
    SZrLibrary_File_Reader *file = ZR_NULL;
    (void)unused;
    if (!row || !ZrLibrary_Project_ResolveBinaryPath(aot_runtime_get_project(state->global), key, path, sizeof(path))) goto failed;
    file = ZrLibrary_File_OpenRead(state->global, path, ZR_TRUE);
    if (!file || !file->size || file->size > SIZE_MAX - sizeof(*reader)) goto failed;
    reader = (SZrPlannedBinary *)malloc(sizeof(*reader) + file->size);
    if (!reader || fread(reader + 1, 1, file->size, file->file) != file->size ||
        fgetc(file->file) != EOF || ferror(file->file)) goto failed;
    reader->remaining = file->size;
    snprintf(hash, sizeof(hash), ZR_STABLE_HASH_HEX_PRINTF_FORMAT,
             (unsigned long long)ZrCore_Artifact_HashBytes((const TZrByte *)(reader + 1), file->size));
    if (strcmp(hash, row->hash)) goto failed;
    ZrLibrary_File_CloseRead(state->global, file);
    ZrCore_Io_Init(state, io, module_plan_read, module_plan_close, reader);
    io->isBinary = ZR_TRUE;
    return ZR_TRUE;
failed:
    if (file) ZrLibrary_File_CloseRead(state->global, file);
    free(reader);
    aot_runtime_fail(state, runtime, "planned bytecode missing, unreadable or stale for '%s'", key);
    return ZR_FALSE;
}

static SZrObjectModule *module_plan_load(SZrState *state, SZrString *name, TZrPtr data) {
    SZrLibraryAotRuntimeState *runtime = (SZrLibraryAotRuntimeState *)data;
    const char *key = ZrCore_String_GetNativeString(name);
    SZrPlannedModule *row = module_plan_find(runtime, key);
    if (!row || strlen(key) != ZrCore_String_GetByteLength(name)) {
        aot_runtime_fail(state, runtime, "no execution plan for module '%s'", key);
        return ZR_NULL;
    }
    /* Cache hits never reach this hook. Do not invoke the initializer twice on
     * a recursive native load or after a failed first attempt. */
    if (row->started) {
        aot_runtime_fail(state, runtime, "initialization already attempted for '%s'", key);
        return ZR_NULL;
    }
    row->started = ZR_TRUE;
    TZrBool native = row->placement == ZR_MODULE_REQUIRE_AOT_C;
    SZrObjectModule *module = native ? ZrLibrary_AotRuntime_ModuleLoader(state, name, runtime)
            : ZrCore_Module_ImportBinaryByPath(state, name, module_plan_binary_reader);
    if (module) row->actual = native ? ZR_LIBRARY_EXECUTED_VIA_AOT_C : ZR_LIBRARY_EXECUTED_VIA_BINARY;
    else if (state->threadStatus == ZR_THREAD_STATUS_FINE) {
        /* A planned miss is terminal even where the ordinary AOT probe may decline. */
        aot_runtime_fail(state, runtime, "required %s module '%s' could not load", native ? "native C" : "bytecode", key);
    }
    return module;
}

SZrGlobalState *ZrLibrary_AotRuntime_NewPlannedGlobal(const TZrChar *manifestPath,
        const SZrModulePlanEntry *entries, TZrSize count, TZrChar *error, TZrSize errorSize) {
    const char *reason = "expected a nonempty project execution plan";
    SZrGlobalState *global = ZR_NULL;
    SZrLibraryAotRuntimeState *runtime = ZR_NULL;
    TZrSize nativeCount = 0;
    if (!manifestPath || !entries || !count || count > SIZE_MAX / sizeof(SZrPlannedModule)) goto failed;
    global = ZrLibrary_CommonState_CommonGlobalState_New((TZrNativeString)manifestPath);
    reason = "cannot open project or configure AOT runtime";
    if (!global || !ZrLibrary_AotRuntime_ConfigureGlobal(global, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_TRUE)) goto failed;
    reason = "strict-no-gc programs do not use managed project module loading";
    if (aot_runtime_get_project(global)->memoryPolicy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) goto failed;
    runtime = aot_runtime_get_state_from_global(global);
    reason = "cannot allocate execution plan";
    runtime->plan = (SZrPlannedModule *)calloc(count, sizeof(*runtime->plan));
    if (!runtime->plan) goto failed;
    for (TZrSize i = 0; i < count; ++i) {
        const SZrModulePlanEntry *in = &entries[i];
        reason = "invalid or duplicate execution plan entry";
        if (!module_plan_local_key(in->moduleKey) || module_plan_find(runtime, in->moduleKey) ||
            !in->zroHash || strlen(in->zroHash) != 16 || strspn(in->zroHash, "0123456789abcdef") != 16 ||
            (in->placement != ZR_MODULE_REQUIRE_AOT_C && in->placement != ZR_MODULE_REQUIRE_BYTECODE &&
             in->placement != ZR_MODULE_INTENTIONAL_BYTECODE_FALLBACK)) goto failed;
        SZrPlannedModule *row = &runtime->plan[i];
        reason = "cannot allocate module key";
        row->key = (TZrChar *)malloc(strlen(in->moduleKey) + 1);
        if (!row->key) goto failed;
        strcpy(row->key, in->moduleKey);
        memcpy(row->hash, in->zroHash, sizeof(row->hash));
        row->placement = in->placement;
        runtime->planCount++;
        if (in->placement == ZR_MODULE_REQUIRE_AOT_C) ++nativeCount;
    }
    /* Generated frames borrow records across nested imports. The closed plan bounds
     * the maximum number of native records before any such frame exists. */
    if (nativeCount) {
        reason = "cannot reserve native module records";
        if (nativeCount > SIZE_MAX / sizeof(*runtime->records)) goto failed;
        runtime->records = (SZrLibraryAotLoadedModule *)aot_runtime_reallocate(global, ZR_NULL, 0,
                nativeCount * sizeof(*runtime->records));
        if (!runtime->records) goto failed;
        runtime->recordCapacity = nativeCount;
    }
    ZrCore_GlobalState_SetAotModuleLoader(global, module_plan_load, runtime);
    if (error && errorSize) error[0] = '\0';
    return global;
failed:
    if (error && errorSize) snprintf(error, errorSize, "%s", reason);
    if (global) ZrLibrary_CommonState_CommonGlobalState_Free(global);
    return ZR_NULL;
}

TZrBool ZrLibrary_AotRuntime_HasModulePlan(SZrGlobalState *global) {
    SZrLibraryAotRuntimeState *runtime = aot_runtime_get_state_from_global(global);
    return runtime != ZR_NULL && runtime->plan != ZR_NULL;
}

TZrBool ZrLibrary_AotRuntime_ModulePlacement(SZrGlobalState *global, const TZrChar *key,
        EZrModulePlacement *placement, EZrLibraryExecutedVia *actual) {
    SZrPlannedModule *row = module_plan_find(aot_runtime_get_state_from_global(global), key);
    if (!row || !placement || !actual) return ZR_FALSE;
    *placement = row->placement;
    *actual = row->actual;
    return ZR_TRUE;
}
