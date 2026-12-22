#ifndef ZR_TESTS_COMPONENT_AOT_PARITY_CASES_H
#define ZR_TESTS_COMPONENT_AOT_PARITY_CASES_H

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
#include "zr_vm_core/closure.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/native_binding_call_binding.h"
#include "zr_vm_library/native_registry.h"

/* The native callbacks run synchronously. Snapshot each VM's effects before starting the next. */
typedef struct ComponentTrace {
    unsigned attempts;
    unsigned count;
    unsigned implementation[2];
    char calls[2][16];
    TZrInt64 inputs[2];
} ComponentTrace;

static ComponentTrace componentTrace;

static TZrBool component_math_impl(ZrLibCallContext *context, SZrTypeValue *result, unsigned implementation) {
    TZrInt64 input;
    ++componentTrace.attempts;
    if (context->functionDescriptor == ZR_NULL) return ZR_FALSE;
    const char *name = context->functionDescriptor->name;
    if (!ZrLib_CallContext_CheckArity(context, 1, 1) || !ZrLib_CallContext_ReadInt(context, 0, &input)) {
        return ZR_FALSE;
    }
    if (componentTrace.count >= 2 || input < 0 || input > (INT64_MAX - 1) / 2) return ZR_FALSE;
    componentTrace.implementation[componentTrace.count] = implementation;
    snprintf(componentTrace.calls[componentTrace.count], sizeof(componentTrace.calls[0]), "%s", name);
    componentTrace.inputs[componentTrace.count++] = input;
    TZrInt64 value = strcmp(name, "advance") == 0 ? input + 2 : input * 2;
    ZrLib_Value_SetInt(context->state, result, implementation == 2 ? value + 1 : value);
    return ZR_TRUE;
}

static TZrBool component_math_call(ZrLibCallContext *context, SZrTypeValue *result) {
    return component_math_impl(context, result, 1);
}

static TZrBool component_math_replacement(ZrLibCallContext *context, SZrTypeValue *result) {
    return component_math_impl(context, result, 2);
}

static struct {
    unsigned attempts;
    SZrClosureNative *partial[2];
    SZrGcRootLease partialRoots[2];
    const ZrLibModuleDescriptor *descriptor;
    TZrBool hidden;
    SZrCallBindingContract neighborContract;
    SZrCallBindingTarget neighbor;
    SZrObjectModule *neighborModule;
} materialization;

static TZrBool component_neighbor_probe(ZrLibCallContext *context, SZrTypeValue *result) {
    ZrLib_Value_SetInt(context->state, result, 37);
    return ZR_TRUE;
}

/* The neighbor is first loaded after the provisional entries, so truncating the registry is wrong. */
static TZrBool component_fail_once(SZrState *state, SZrObjectModule *module, const ZrLibModuleDescriptor *math) {
    if (++materialization.attempts != 1) return math == materialization.descriptor;
    materialization.descriptor = math;
    for (unsigned i = 0; i < 2; ++i) {
        SZrString *name = ZrCore_String_CreateFromNative(state, (TZrNativeString)math->functions[i].name);
        const SZrTypeValue *value = ZrCore_Module_GetPubExport(state, module, name);
        if (!value || !value->isNative || value->type != ZR_VALUE_TYPE_CLOSURE) return ZR_FALSE;
        /* The fixture inspects these revoked closures beyond the failed hook's lifetime. */
        if (!ZrCore_Gc_RootLeaseAcquire(state, value->value.object, &materialization.partialRoots[i]))
            return ZR_FALSE;
        materialization.partial[i] = (SZrClosureNative *)value->value.object;
        SZrCallBindingContract contract;
        SZrCallBindingTarget target;
        if (ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, materialization.partial[i], &contract))
            return ZR_FALSE;
        if (!ZrLibrary_NativeCallBinding_GetDescriptorContract(math, ZR_NULL, ZR_NATIVE_CALL_BINDING_FUNCTION,
                &math->functions[i], &contract)) return ZR_FALSE;
        if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &target, ZR_NULL) !=
                ZR_CALL_BINDING_TARGET_NOT_FOUND || target.callableObject || target.native.function) return ZR_FALSE;
    }
    materialization.hidden = ZR_TRUE;
    if (ZrLibrary_NativeRegistry_ResolveCallBinding(state, &materialization.neighborContract,
            &materialization.neighbor, ZR_NULL) == ZR_CALL_BINDING_OK) {
        materialization.neighborModule = ZrLib_Module_GetLoaded(state, "zircon.other");
    }
    return ZR_FALSE;
}

static void assert_component_neighbor(SZrState *state) {
    SZrCallBindingTarget resolved;
    SZrTypeValue result = {0};
    TEST_ASSERT_NOT_NULL(materialization.neighborModule);
    TEST_ASSERT_EQUAL_PTR(materialization.neighborModule, ZrLib_Module_GetLoaded(state, "zircon.other"));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK, ZrLibrary_NativeRegistry_ResolveCallBinding(state,
            &materialization.neighborContract, &resolved, ZR_NULL));
    TEST_ASSERT_EQUAL_PTR(materialization.neighbor.callableObject, resolved.callableObject);
    TEST_ASSERT_EQUAL_UINT64(materialization.neighbor.targetGeneration, resolved.targetGeneration);
    TEST_ASSERT_TRUE(ZrLib_CallModuleExport(state, "zircon.other", "probe", ZR_NULL, 0, &result));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(result.type));
    TEST_ASSERT_EQUAL_INT64(37, result.value.nativeObject.nativeInt64);
}

static void assert_failed_materialization(SZrState *state, SZrFunctionCallSiteCacheEntry *site) {
    TEST_ASSERT_EQUAL_UINT(1, materialization.attempts);
    TEST_ASSERT_TRUE(materialization.hidden);
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_TARGET_NOT_FOUND, state->lastCallBindingError.status);
    TEST_ASSERT_EQUAL_UINT32(site->instructionIndex, state->lastCallBindingError.instructionIndex);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NONE, site->binding.target.targetKind);
    TEST_ASSERT_NULL(site->binding.target.callableObject);
    TEST_ASSERT_NULL(site->binding.target.native.function);
    TEST_ASSERT_NULL(ZrLib_Module_GetLoaded(state, "zircon.math"));
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.attempts);
    for (unsigned i = 0; i < 2; ++i) {
        SZrCallBindingContract identity;
        SZrClosureNative *partial = materialization.partial[i];
        TEST_ASSERT_NOT_NULL(partial);
        TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, partial, &identity));
        TEST_ASSERT_NULL(partial->nativeBindingDescriptor);
        TEST_ASSERT_NULL(partial->nativeBindingModuleDescriptor);
    }
    assert_component_neighbor(state);
}

static void assert_component_retry(SZrState *state, SZrFunctionCallSiteCacheEntry *site) {
    TEST_ASSERT_EQUAL_UINT(2, materialization.attempts);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NATIVE, site->binding.target.targetKind);
    TEST_ASSERT_EQUAL_UINT64(2, site->binding.target.targetGeneration);
    TEST_ASSERT_NOT_NULL(ZrLib_Module_GetLoaded(state, "zircon.math"));
    for (unsigned i = 0; i < 2; ++i) {
        const ZrLibFunctionDescriptor *fn = &materialization.descriptor->functions[i];
        SZrCallBindingContract contract;
        SZrCallBindingTarget resolved;
        TEST_ASSERT_TRUE(ZrLibrary_NativeCallBinding_GetDescriptorContract(materialization.descriptor, ZR_NULL,
                ZR_NATIVE_CALL_BINDING_FUNCTION, fn, &contract));
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
                ZrLibrary_NativeRegistry_ResolveCallBinding(state, &contract, &resolved, ZR_NULL));
        TEST_ASSERT_TRUE(resolved.callableObject != (SZrRawObject *)materialization.partial[i]);
        materialization.partial[i] = ZR_NULL;
        ZrCore_Gc_RootLeaseRelease(state->global, &materialization.partialRoots[i]);
        const SZrTypeValue *value = ZrLib_Module_GetExport(state, "zircon.math", fn->name);
        TEST_ASSERT_NOT_NULL(value);
        TEST_ASSERT_EQUAL_PTR(value->value.object, resolved.callableObject);
        if (contract.targetMetadataToken == site->binding.contract.targetMetadataToken)
            TEST_ASSERT_EQUAL_PTR(resolved.callableObject, site->binding.target.callableObject);
    }
    assert_component_neighbor(state);
}

static void replace_component_math(SZrState *state, TZrBool failFirst) {
    static ZrLibFunctionDescriptor functions[2];
    static ZrLibModuleDescriptor replacement;
    const ZrLibModuleDescriptor *original = ZrLibrary_NativeRegistry_FindModule(state->global, "zircon.math");
    TEST_ASSERT_NOT_NULL(original);
    TEST_ASSERT_EQUAL_UINT(2, original->functionCount);
    replacement = *original;
    memcpy(functions, original->functions, sizeof(functions));
    replacement.functions = functions;
    for (unsigned i = 0; i < 2; ++i) functions[i].callback = component_math_replacement;
    if (failFirst) {
        static const ZrLibFunctionDescriptor probe = {
            .name = "probe", .callback = component_neighbor_probe, .returnTypeName = "int"
        };
        static const ZrLibModuleDescriptor neighbor = {
            .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "zircon.other",
            .functions = &probe, .functionCount = 1,
            .moduleVersion = "1.0.0", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION
        };
        memset(&materialization, 0, sizeof(materialization));
        TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &neighbor));
        TEST_ASSERT_TRUE(ZrLibrary_NativeCallBinding_GetDescriptorContract(&neighbor, ZR_NULL,
                ZR_NATIVE_CALL_BINDING_FUNCTION, &probe, &materialization.neighborContract));
        replacement.onMaterialize = component_fail_once;
    }
    TEST_ASSERT_EQUAL_UINT64(ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(original),
            ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(&replacement));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement));
}

static SZrState *new_component_vm(void) {
    static const ZrLibTypeDescriptor component = {
        .name = "Component", .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS
    };
    static const ZrLibModuleDescriptor zircon = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "zircon",
        .types = &component, .typeCount = 1,
        .moduleVersion = "1.0.0", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION
    };
    static const ZrLibParameterDescriptor param = {.name = "value", .typeName = "int"};
    static const ZrLibFunctionDescriptor functions[] = {
        {.name = "advance", .minArgumentCount = 1, .maxArgumentCount = 1,
         .callback = component_math_call, .returnTypeName = "int", .parameters = &param, .parameterCount = 1},
        {.name = "twice", .minArgumentCount = 1, .maxArgumentCount = 1,
         .callback = component_math_call, .returnTypeName = "int", .parameters = &param, .parameterCount = 1}
    };
    static const ZrLibModuleDescriptor math = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "zircon.math",
        .functions = functions, .functionCount = 2,
        .moduleVersion = "1.0.0", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION
    };
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    componentTrace = (ComponentTrace){0};
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &zircon));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &math));
    return state;
}

static SZrMetadataRuntime *component_metadata(SZrState *state, SZrLibrary_Project *project) {
    SZrObjectModule *module = ZrLibrary_AotRuntime_ModuleLoader(state,
            ZrCore_String_CreateFromNative(state, "main"), project->aotRuntime);
    TEST_ASSERT_NOT_NULL(module);
    SZrMetadataRuntime *runtime = ZrCore_Module_GetMetadataRuntime(module);
    TEST_ASSERT_NOT_NULL(runtime);
    return runtime;
}

static SZrFunctionCallSiteCacheEntry *component_bound_site(SZrState *state, SZrMetadataRuntime *runtime,
        const char *selected, unsigned hits) {
    const ZrLibModuleDescriptor *math = ZrLibrary_NativeRegistry_FindModule(state->global, "zircon.math");
    TEST_ASSERT_NOT_NULL(math);
    SZrCallBindingContract expected;
    const ZrLibFunctionDescriptor *descriptor = &math->functions[strcmp(selected, "advance") == 0 ? 0 : 1];
    TEST_ASSERT_TRUE(ZrLibrary_NativeCallBinding_GetDescriptorContract(math, ZR_NULL,
            ZR_NATIVE_CALL_BINDING_FUNCTION, descriptor, &expected));
    SZrFunctionCallSiteCacheEntry *site = ZR_NULL;
    for (TZrUInt32 i = 0; i < runtime->codeRegistration->callBindingRowCount; ++i) {
        SZrMetadataRuntimeCallBindingView view;
        TEST_ASSERT_TRUE(ZrCore_MetadataRuntime_ReadCallBindingView(runtime, i, &view));
        if (view.location.kind != ZR_CALL_BINDING_RELOCATION_MODULE ||
            view.contract.moduleSignatureHash != expected.moduleSignatureHash) continue;
        TEST_ASSERT_NULL(site);
        TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK,
                ZrCore_CallBinding_CompareContracts(&expected, &view.contract, ZR_NULL));
        SZrFunction *caller = ZrCore_Function_ResolveGraphFunctionByFlatIndex(state,
                runtime->metadataFunction, view.functionIndex);
        TEST_ASSERT_NOT_NULL(caller);
        TEST_ASSERT_LESS_THAN_UINT32(caller->callSiteCacheLength, view.cacheIndex);
        site = &caller->callSiteCaches[view.cacheIndex];
        TEST_ASSERT_EQUAL_UINT64(caller->callBindingGeneration, site->binding.generation);
    }
    TEST_ASSERT_NOT_NULL(site);
    TEST_ASSERT_EQUAL_UINT32(ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL, site->kind);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NATIVE, site->binding.target.targetKind);
    SZrClosureNative *closure = (SZrClosureNative *)site->binding.target.callableObject;
    TEST_ASSERT_NOT_NULL(closure);
    TEST_ASSERT_EQUAL_PTR(descriptor, closure->nativeBindingDescriptor);
    TEST_ASSERT_EQUAL_UINT64(closure->callBindingGeneration, site->binding.target.targetGeneration);
    TEST_ASSERT_TRUE(closure->nativeFunction != ZR_NULL && closure->nativeFunction == site->binding.target.native.function);
    TEST_ASSERT_EQUAL_UINT32(hits, site->runtimeHitCount);
    return site;
}

static void relink_component_math(SZrState *state, SZrMetadataRuntime *runtime,
        SZrFunctionCallSiteCacheEntry *site, const char *selected, TZrBool failFirst) {
    SZrCallBindingTarget previous = site->binding.target;
    SZrClosureNative *retired = (SZrClosureNative *)previous.callableObject;
    /* Hold the previous address through relink solely for the identity comparison. */
    SZrGcRootLease previousRoot = {0};
    TEST_ASSERT_TRUE(ZrCore_Gc_RootLeaseAcquire(state, previous.callableObject, &previousRoot));
    SZrCallBindingContract oldIdentity;
    replace_component_math(state, failFirst);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_FALSE(ZrLibrary_NativeRegistry_GetCallBindingIdentity(state->global, retired, &oldIdentity));
    TEST_ASSERT_NULL(retired->nativeBindingDescriptor);
    TEST_ASSERT_NULL(retired->nativeBindingModuleDescriptor);
    if (failFirst) {
        TEST_ASSERT_FALSE(ZrCore_MetadataRuntime_LinkCallBindings(state, runtime));
        assert_failed_materialization(state, site);
    }
    TEST_ASSERT_TRUE(ZrCore_MetadataRuntime_LinkCallBindings(state, runtime));
    TEST_ASSERT_EQUAL_PTR(site, component_bound_site(state, runtime, selected, 2));
    SZrCallBindingTarget current = site->binding.target;
    TEST_ASSERT_TRUE(current.callableObject != previous.callableObject);
    ZrCore_Gc_RootLeaseRelease(state->global, &previousRoot);
    TEST_ASSERT_GREATER_THAN_UINT64(previous.targetGeneration, current.targetGeneration);
    SZrClosureNative *closure = (SZrClosureNative *)current.callableObject;
    const ZrLibFunctionDescriptor *fn = closure->nativeBindingDescriptor;
    TEST_ASSERT_TRUE(fn->callback == component_math_replacement);

    /* Resolution rejects multiple matching candidates. Relinking again must reuse the same new closure. */
    SZrCallBindingTarget resolved;
    TEST_ASSERT_TRUE(ZrCore_MetadataRuntime_LinkCallBindings(state, runtime));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_OK, ZrLibrary_NativeRegistry_ResolveCallBinding(
            state, &site->binding.contract, &resolved, ZR_NULL));
    TEST_ASSERT_EQUAL_PTR(current.callableObject, resolved.callableObject);
    TEST_ASSERT_EQUAL_PTR(current.callableObject, site->binding.target.callableObject);
    TEST_ASSERT_EQUAL_UINT64(current.targetGeneration, site->binding.target.targetGeneration);
    TEST_ASSERT_EQUAL_UINT32(2, site->runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.attempts);
    if (failFirst) assert_component_retry(state, site);
}

/* Replace the provider in the already linked VM. A fresh load alone would not test a warm cache. */
static void assert_component_rejects_stale_provider(SZrState *state, SZrFunctionCallSiteCacheEntry *site) {
    static const ZrLibFunctionDescriptor functions[] = {
        {.name = "advance", .callback = component_math_call, .returnTypeName = "bool"},
        {.name = "twice", .callback = component_math_call, .returnTypeName = "bool"}
    };
    static const ZrLibModuleDescriptor replacement = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "zircon.math",
        .functions = functions, .functionCount = 2,
        .moduleVersion = "2.0.0", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION
    };
    SZrTypeValue result = {0};
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(&replacement) !=
            site->binding.contract.moduleSignatureHash);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &replacement));
    componentTrace = (ComponentTrace){0};
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    TEST_ASSERT_FALSE(ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &result));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, state->lastCallBindingError.status);
    TEST_ASSERT_EQUAL_UINT32(site->instructionIndex, state->lastCallBindingError.instructionIndex);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.attempts);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.count);
    TEST_ASSERT_EQUAL_UINT32(4, site->runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NONE, site->binding.target.targetKind);
    TEST_ASSERT_NULL(site->binding.target.callableObject);
    TEST_ASSERT_NULL(site->binding.target.native.function);
}

static void assert_component_result(const SZrTypeValue *result, const ComponentTrace *trace,
        const char *selected, unsigned implementation, TZrInt64 first, TZrInt64 expected) {
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(result->type));
    TEST_ASSERT_EQUAL_INT64(expected, result->value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT(2, trace->attempts);
    TEST_ASSERT_EQUAL_UINT(2, trace->count);
    TEST_ASSERT_EQUAL_INT64(3, trace->inputs[0]);
    TEST_ASSERT_EQUAL_INT64(first, trace->inputs[1]);
    for (unsigned i = 0; i < trace->count; ++i) {
        TEST_ASSERT_EQUAL_STRING(selected, trace->calls[i]);
        TEST_ASSERT_EQUAL_UINT(implementation, trace->implementation[i]);
    }
}

static void assert_linked_component(SZrState *state, const SZrTypeValue *interpreted, const ComponentTrace *reference) {
    SZrTypeValue linked = {0};
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &linked),
            ZrLibrary_AotRuntime_GetLastError(state->global));
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_EXECUTED_VIA_AOT_C, ZrLibrary_AotRuntime_GetExecutedVia(state->global));
    assert_same_primitive_result(interpreted, &linked);
    TEST_ASSERT_EQUAL_UINT(reference->attempts, componentTrace.attempts);
    TEST_ASSERT_EQUAL_UINT(reference->count, componentTrace.count);
    for (unsigned i = 0; i < reference->count; ++i) {
        TEST_ASSERT_EQUAL_STRING(reference->calls[i], componentTrace.calls[i]);
        TEST_ASSERT_EQUAL_INT64(reference->inputs[i], componentTrace.inputs[i]);
        TEST_ASSERT_EQUAL_UINT(reference->implementation[i], componentTrace.implementation[i]);
    }
}

static TZrBool find_component_site(SZrFunction *function, void *context) {
    SZrFunctionCallSiteCacheEntry **site = context;
    for (TZrUInt32 i = 0; i < function->callSiteCacheLength; ++i) {
        SZrFunctionCallSiteCacheEntry *entry = &function->callSiteCaches[i];
        if (entry->bindingLocation.kind == ZR_CALL_BINDING_RELOCATION_MODULE &&
            entry->kind == ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL) {
            if (*site != ZR_NULL) return ZR_FALSE;
            *site = entry;
        }
    }
    return ZR_TRUE;
}

static void assert_component_parity(const char *suite, TZrBool failFirst, const char *condition, const char *selected,
        TZrInt64 first, TZrInt64 expected, TZrInt64 nextFirst, TZrInt64 nextExpected) {
    const char *projectJson = "{\"name\":\"component\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}";
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    SZrTypeValue interpreted = {0}, relinked = {0};
    char source[768];
    int length = snprintf(source, sizeof(source),
            "let zircon = import(\"zircon\");\n"
            "let math = import(\"zircon.math\");\n"
            "class MeterComponent:zircon.Component {\n"
            "    pub var value: int = 3;\n"
            "    pub fn update(): int {\n"
            "        comptime if (%s) {\n"
            "            this.value = math.advance(this.value);\n"
            "        } else {\n"
            "            this.value = math.twice(this.value);\n"
            "        }\n"
            "        return this.value;\n"
            "    }\n"
            "}\n"
            "var meter = new MeterComponent();\n"
            /* Publication marks the entry executed before ModuleLoader reads the warm cache. */
            "pub var first = meter.update();\n"
            "var second = meter.update();\n"
            "return first * 100 + second;\n", condition);
    TEST_ASSERT_TRUE(length > 0 && (size_t)length < sizeof(source));

    SZrState *state = new_component_vm();
    SZrFunction *function = compile_source(state, source, "main.zr");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, function, &interpreted));
    ComponentTrace reference = componentTrace;
    assert_component_result(&interpreted, &reference, selected, 1, first, expected);
    componentTrace = (ComponentTrace){0};
    replace_component_math(state, failFirst);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    SZrFunctionCallSiteCacheEntry *interpreterSite = ZR_NULL;
    if (failFirst) {
        TEST_ASSERT_TRUE(ZrCore_CallBinding_VisitFunctions(function, find_component_site, &interpreterSite));
        TEST_ASSERT_NOT_NULL(interpreterSite);
        TEST_ASSERT_FALSE(ZrCore_CallBinding_LinkFunction(state, function, &state->lastCallBindingError));
        assert_failed_materialization(state, interpreterSite);
    }
    TEST_ASSERT_TRUE(ZrCore_CallBinding_LinkFunction(state, function, &state->lastCallBindingError));
    if (failFirst) assert_component_retry(state, interpreterSite);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.attempts);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_Execute(state, function, &relinked));
    ComponentTrace replacement = componentTrace;
    assert_component_result(&relinked, &replacement, selected, 2, nextFirst, nextExpected);
    ZrCore_Function_ReleaseHostRoot(state, function);
    ZrTests_Runtime_State_Destroy(state);

    state = new_component_vm();
    write_binding_aot_module(state, suite, "main", source, ZR_AOT_BACKEND_KIND_C);
    ZrTests_Runtime_State_Destroy(state);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.attempts);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.count);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite, "runtime_project", "project",
            ".zrp", projectPath, sizeof(projectPath)));
    write_text_file_or_fail(projectPath, projectJson);

    state = new_component_vm();
    SZrLibrary_Project *project = ZrLibrary_Project_New(state, (TZrNativeString)projectJson, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    state->global->userData = project;
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_ConfigureGlobal(state->global,
            ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_TRUE));
    assert_linked_component(state, &interpreted, &reference);
    SZrMetadataRuntime *runtime = component_metadata(state, project);
    SZrFunctionCallSiteCacheEntry *site = component_bound_site(state, runtime, selected, 2);
    TEST_ASSERT_EQUAL_UINT(reference.attempts, componentTrace.attempts);
    TEST_ASSERT_EQUAL_UINT(reference.count, componentTrace.count);
    componentTrace = (ComponentTrace){0};
    relink_component_math(state, runtime, site, selected, failFirst);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
    assert_linked_component(state, &relinked, &replacement);
    TEST_ASSERT_EQUAL_PTR(site, component_bound_site(state, runtime, selected, 4));
    assert_component_rejects_stale_provider(state, site);
    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_aot_c_component_comptime_advance(void) {
    assert_component_parity("aot_c_component_advance", ZR_FALSE, "true", "advance", 5, 507, 6, 609);
}

static void test_aot_c_component_comptime_double(void) {
    assert_component_parity("aot_c_component_double", ZR_FALSE, "false", "twice", 6, 612, 7, 715);
}

static void test_aot_c_component_retry_advance(void) {
    assert_component_parity("aot_c_component_retry_advance", ZR_TRUE, "true", "advance", 5, 507, 6, 609);
}

static void test_aot_c_component_retry_double(void) {
    assert_component_parity("aot_c_component_retry_double", ZR_TRUE, "false", "twice", 6, 612, 7, 715);
}
#endif
#endif
