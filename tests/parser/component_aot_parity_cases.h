#ifndef ZR_TESTS_COMPONENT_AOT_PARITY_CASES_H
#define ZR_TESTS_COMPONENT_AOT_PARITY_CASES_H

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
#include "zr_vm_core/closure.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/native_binding_call_binding.h"
#include "zr_vm_library/native_registry.h"

/* The native callbacks run synchronously. Snapshot each VM's effects before starting the next. */
typedef struct ComponentTrace {
    unsigned count;
    char calls[2][16];
    TZrInt64 inputs[2];
} ComponentTrace;

static ComponentTrace componentTrace;

static TZrBool component_math_call(ZrLibCallContext *context, SZrTypeValue *result) {
    TZrInt64 input;
    if (context->functionDescriptor == ZR_NULL) return ZR_FALSE;
    const char *name = context->functionDescriptor->name;
    if (!ZrLib_CallContext_CheckArity(context, 1, 1) || !ZrLib_CallContext_ReadInt(context, 0, &input)) {
        return ZR_FALSE;
    }
    if (componentTrace.count >= 2 || input < 0 || input > INT64_MAX / 2) return ZR_FALSE;
    snprintf(componentTrace.calls[componentTrace.count], sizeof(componentTrace.calls[0]), "%s", name);
    componentTrace.inputs[componentTrace.count++] = input;
    ZrLib_Value_SetInt(context->state, result, strcmp(name, "advance") == 0 ? input + 2 : input * 2);
    return ZR_TRUE;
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

static SZrFunctionCallSiteCacheEntry *component_bound_site(SZrState *state, SZrLibrary_Project *project,
        const char *selected) {
    SZrObjectModule *module = ZrLibrary_AotRuntime_ModuleLoader(state,
            ZrCore_String_CreateFromNative(state, "main"), project->aotRuntime);
    TEST_ASSERT_NOT_NULL(module);
    SZrMetadataRuntime *runtime = ZrCore_Module_GetMetadataRuntime(module);
    TEST_ASSERT_NOT_NULL(runtime);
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
    TEST_ASSERT_EQUAL_UINT32(2, site->runtimeHitCount);
    return site;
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
    TEST_ASSERT_FALSE(ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &result));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, state->lastCallBindingError.status);
    TEST_ASSERT_EQUAL_UINT32(site->instructionIndex, state->lastCallBindingError.instructionIndex);
    TEST_ASSERT_EQUAL_UINT(0, componentTrace.count);
    TEST_ASSERT_EQUAL_UINT32(2, site->runtimeHitCount);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_NONE, site->binding.target.targetKind);
    TEST_ASSERT_NULL(site->binding.target.callableObject);
    TEST_ASSERT_NULL(site->binding.target.native.function);
}

static void assert_component_parity(const char *suite, const char *condition, const char *selected,
        TZrInt64 first, TZrInt64 expected) {
    const char *projectJson = "{\"name\":\"component\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}";
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    SZrTypeValue interpreted = {0}, linked = {0};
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
    ZrCore_Function_ReleaseHostRoot(state, function);
    ZrTests_Runtime_State_Destroy(state);
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_SIGNED_INT(interpreted.type));
    TEST_ASSERT_EQUAL_INT64(expected, interpreted.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_UINT(2, reference.count);
    TEST_ASSERT_EQUAL_INT64(3, reference.inputs[0]);
    TEST_ASSERT_EQUAL_INT64(first, reference.inputs[1]);
    TEST_ASSERT_EQUAL_STRING(selected, reference.calls[0]);
    TEST_ASSERT_EQUAL_STRING(selected, reference.calls[1]);

    state = new_component_vm();
    write_binding_aot_module(state, suite, "main", source, ZR_AOT_BACKEND_KIND_C);
    ZrTests_Runtime_State_Destroy(state);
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
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &linked),
            ZrLibrary_AotRuntime_GetLastError(state->global));
    TEST_ASSERT_EQUAL_INT(ZR_LIBRARY_EXECUTED_VIA_AOT_C, ZrLibrary_AotRuntime_GetExecutedVia(state->global));
    assert_same_primitive_result(&interpreted, &linked);
    TEST_ASSERT_EQUAL_UINT(reference.count, componentTrace.count);
    for (unsigned i = 0; i < reference.count; ++i) {
        TEST_ASSERT_EQUAL_STRING(reference.calls[i], componentTrace.calls[i]);
        TEST_ASSERT_EQUAL_INT64(reference.inputs[i], componentTrace.inputs[i]);
    }
    SZrFunctionCallSiteCacheEntry *site = component_bound_site(state, project, selected);
    TEST_ASSERT_EQUAL_UINT(reference.count, componentTrace.count);
    assert_component_rejects_stale_provider(state, site);
    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_aot_c_component_comptime_advance(void) {
    assert_component_parity("aot_c_component_advance", "true", "advance", 5, 507);
}

static void test_aot_c_component_comptime_double(void) {
    assert_component_parity("aot_c_component_double", "false", "twice", 6, 612);
}
#endif
#endif
