#ifndef ZR_RUST_BINDING_EXPORT_ARGUMENT_CASES_H
#define ZR_RUST_BINDING_EXPORT_ARGUMENT_CASES_H

#include "native_call_context_internal.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/state.h"

/* Borrow the session's state, never the transient callback context. */
static ZrRustBindingStatus export_argument_sample(ZrRustBindingNativeCallContext *context,
                                                  TZrPtr userData, ZrRustBindingValue **result) {
    *(SZrState **)userData = context->context->state;
    return ZrRustBinding_Value_NewInt(7, result);
}

static void test_rust_binding_export_arguments_preserve_result_root(void) {
    static const char *source =
            "let zircon = import(\"zircon\");\n"
            "let math = import(\"zircon.math\");\n"
            "class MeterComponent:zircon.Component {\n"
            "    pub fn update(): int { return math.sample(); }\n"
            "}\n"
            "pub fn probe(): int { var meter = new MeterComponent(); return meter.update(); }\n"
            "pub fn join(a: string, b: string): string { return a + b; }\n"
            "pub fn eight(a:int,b:int,c:int,d:int,e:int,f:int,g:int,h:int): int { return a + h; }\n"
            "pub fn nine(a:int,b:int,c:int,d:int,e:int,f:int,g:int,h:int,i:int): int { return a + i; }\n"
            "return 0;\n";
    TZrChar root[ZR_TESTS_PATH_MAX], path[ZR_TESTS_PATH_MAX], text[32];
    ZrRustBindingScaffoldOptions scaffold = {0};
    ZrRustBindingRuntimeOptions options = {0};
    ZrRustBindingRunOptions run = {0};
    ZrRustBindingNativeFunctionDescriptor sample = {0};
    ZrRustBindingNativeModuleBuilder *builder = ZR_NULL;
    ZrRustBindingNativeModule *module = ZR_NULL;
    ZrRustBindingRuntimeNativeModuleRegistration *registration = ZR_NULL;
    ZrRustBindingRuntime *runtime = ZR_NULL;
    ZrRustBindingProjectWorkspace *workspace = ZR_NULL;
    ZrRustBindingProjectSession *session = ZR_NULL;
    ZrRustBindingValue *numbers[9] = {0}, *parts[2] = {0}, *result = ZR_NULL;
    ZrRustBindingCallBudget budget = {0};
    ZrRustBindingCallUsage usage;
    SZrState *state = ZR_NULL;
    TZrInt64 value;

    build_workspace_root("export_arguments", root, sizeof(root));
    clean_directory_tree(root);
    scaffold.rootPath = root;
    scaffold.projectName = "export_arguments";
    scaffold.overwriteExisting = ZR_TRUE;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Project_Scaffold(&scaffold, &workspace));
    snprintf(path, sizeof(path), "%s/src/zircon.zr", root);
    TEST_ASSERT_TRUE(write_text_file(path, "pub class Component {}\n"));
    snprintf(path, sizeof(path), "%s/src/main.zr", root);
    TEST_ASSERT_TRUE(write_text_file(path, source));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_NewStandard(&options, &runtime));
    sample.name = "sample";
    sample.returnTypeName = "int";
    sample.callback = export_argument_sample;
    sample.userData = &state;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModuleBuilder_New("zircon.math", &builder));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModuleBuilder_AddFunction(builder, &sample));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModuleBuilder_Build(builder, &module));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModuleBuilder_Free(builder));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_Runtime_RegisterNativeModule(runtime, module, &registration));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_Start(runtime, workspace, &run, &session));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                          ZrRustBinding_ProjectSession_CallModuleExport(session, "main", "probe", ZR_NULL, 0, &result));
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &value));
    TEST_ASSERT_EQUAL_INT64(7, value);
    const TZrSize depth = state->stackTop.valuePointer - state->stackBase.valuePointer;
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));

    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewString("left", &parts[0]));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                          ZrRustBinding_ProjectSession_CallModuleExport(session, "main", "join", parts, 2, &result));
    TEST_ASSERT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewString("right", &parts[1]));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectSession_CallModuleExportWithBudget(
            session, "main", "join", parts, 2, &budget, &usage, &result));
    TEST_ASSERT_EQUAL_UINT64(depth, state->stackTop.valuePointer - state->stackBase.valuePointer);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadString(result, text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("leftright", text);
    ZrCore_GarbageCollector_GcFull(state, ZR_FALSE);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadString(result, text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("leftright", text);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Project_CallModuleExport(
            runtime, workspace, &run, "main", "join", parts, 2, &result));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadString(result, text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("leftright", text);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    for (TZrSize i = 0; i < 2; ++i) {
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(parts[i]));
    }

    for (TZrSize i = 0; i < 8; ++i) {
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewInt(i + 1, &numbers[i]));
    }
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_RUNTIME_ERROR, ZrRustBinding_Project_CallModuleExport(
            runtime, workspace, &run, "main", "nine", numbers, 9, &result));
    TEST_ASSERT_NULL(result);
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_NewInt(9, &numbers[8]));
    for (TZrSize count = 8; count <= 9; ++count) {
        const char *name = count == 8 ? "eight" : "nine";
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK,
                              ZrRustBinding_ProjectSession_CallModuleExport(session, "main", name, numbers, count, &result));
        TEST_ASSERT_EQUAL_UINT64(depth, state->stackTop.valuePointer - state->stackBase.valuePointer);
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &value));
        TEST_ASSERT_EQUAL_INT64(count + 1, value);
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Project_CallModuleExport(
                runtime, workspace, &run, "main", name, numbers, count, &result));
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_ReadInt(result, &value));
        TEST_ASSERT_EQUAL_INT64(count + 1, value);
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(result));
    }
    for (TZrSize i = 0; i < 9; ++i) {
        TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Value_Free(numbers[i]));
    }
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectSession_Free(session));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_RuntimeNativeModuleRegistration_Free(registration));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_NativeModule_Free(module));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_Runtime_Free(runtime));
    TEST_ASSERT_EQUAL_INT(ZR_RUST_BINDING_STATUS_OK, ZrRustBinding_ProjectWorkspace_Free(workspace));
}

#endif
