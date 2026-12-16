#include "compiler/module_init_analysis.h"

/* Module effect collection can emit an error even when compilation returns a function. */
static char g_nested_call_error[512];

static void capture_nested_call_error(SZrState *state, EZrLogLevel level, EZrOutputChannel channel,
                                      EZrOutputKind kind, TZrNativeString message) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(channel);
    if (level == ZR_LOG_LEVEL_ERROR && kind == ZR_OUTPUT_KIND_DIAGNOSTIC && g_nested_call_error[0] == '\0') {
        snprintf(g_nested_call_error, sizeof(g_nested_call_error), "%s", message);
    }
}

static SZrFunction *compile_nested_call(SZrState *state, const char *source) {
    static const char provider[] =
            "pub fn keep(value: float): float { return value; }\n"
            "pub fn pick(value: string): string { return value; }\n"
            "pub fn pick(value: float): float { return value; }\n";
    SZrFunction *entry;

    install_import_test_fixture(state, "helper", (const TZrByte *)provider, sizeof(provider) - 1, ZR_FALSE);
    g_nested_call_error[0] = '\0';
    state->global->logFunction = capture_nested_call_error;
    entry = ZrParser_Source_Compile(state, source, strlen(source), create_test_string(state, "nested_call.zr"));
    state->global->logFunction = ZR_NULL;
    state->global->sourceLoader = ZR_NULL;
    return entry;
}

static void check_nested_call(const char *source, const char *expectedError) {
    SZrState *state = create_test_state();
    SZrFunction *entry;
    TZrBool compiled;

    TEST_ASSERT_NOT_NULL(state);
    entry = compile_nested_call(state, source);
    compiled = entry != ZR_NULL;
    if (compiled) {
        ZrCore_Function_Free(state, entry);
    }
    destroy_test_state(state);

    if (expectedError != ZR_NULL) {
        TEST_ASSERT_FALSE(compiled);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(g_nested_call_error, expectedError), g_nested_call_error);
    } else {
        TEST_ASSERT_TRUE_MESSAGE(compiled, g_nested_call_error);
        TEST_ASSERT_EQUAL_STRING("", g_nested_call_error);
    }
}

static void test_nested_native_call_uses_parameter_type(void) {
    check_nested_call("let m = import(\"zr.math\");\n"
                      "pub fn f(x: float): float { return m.abs(m.abs(x)); }\n", ZR_NULL);
}

static void test_nested_native_call_uses_inferred_local_type(void) {
    check_nested_call("let m = import(\"zr.math\");\n"
                      "let y = \"outer\";\n"
                      "pub fn f(x: float): float { let y = x; return m.abs(m.abs(m.abs(y))); }\n", ZR_NULL);
}

static void test_nested_source_call_uses_local_type(void) {
    check_nested_call("let a = import(\"helper\");\n"
                      "pub fn f(x: float): float { let y: float = x; return a.keep(a.keep(y)); }\n", ZR_NULL);
}

static void test_nested_source_call_uses_parameter_type(void) {
    check_nested_call("let a = import(\"helper\");\n"
                      "pub fn f(x: float): float { return a.keep(a.keep(a.keep(x))); }\n", ZR_NULL);
}

static void test_nested_call_effect_selects_float_overload(void) {
    const char *source = "let a = import(\"helper\");\n"
                         "let m = import(\"zr.math\");\n"
                         "pub fn f(x: float): float { let y = x; return a.pick(m.abs(y)); }\n";
    SZrState *state = create_test_state();
    SZrFunction *entry;
    const SZrParserModuleInitSummary *provider;
    const SZrModuleInitExportInfo *target;
    const SZrFunctionCallableSummary *caller;

    TEST_ASSERT_NOT_NULL(state);
    entry = compile_nested_call(state, source);
    TEST_ASSERT_NOT_NULL_MESSAGE(entry, g_nested_call_error);
    provider = ZrParser_ModuleInitAnalysis_FindSummary(state->global, create_test_string(state, "helper"));
    TEST_ASSERT_NOT_NULL(provider);
    TEST_ASSERT_EQUAL_UINT32(3u, provider->exports.length);
    target = ZrCore_Array_Get((SZrArray *)&provider->exports, 2u);
    TEST_ASSERT_NOT_NULL(target);
    TEST_ASSERT_EQUAL_STRING("pick", ZrCore_String_GetNativeString(target->name));
    TEST_ASSERT_EQUAL_UINT32(1u, target->parameterCount);
    TEST_ASSERT_NOT_NULL(target->parameterTypes);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_DOUBLE, target->parameterTypes[0].baseType);
    TEST_ASSERT_TRUE(target->signatureHash != 0u);
    TEST_ASSERT_EQUAL_UINT32(1u, entry->exportedCallableSummaryLength);
    TEST_ASSERT_NOT_NULL(entry->exportedCallableSummaries);
    caller = &entry->exportedCallableSummaries[0];
    TEST_ASSERT_EQUAL_UINT32(2u, caller->effectCount);
    TEST_ASSERT_NOT_NULL(caller->effects);
    TEST_ASSERT_EQUAL_STRING("abs", ZrCore_String_GetNativeString(caller->effects[0].symbolName));
    TEST_ASSERT_EQUAL_STRING("pick", ZrCore_String_GetNativeString(caller->effects[1].symbolName));
    TEST_ASSERT_EQUAL_UINT64(target->signatureHash, caller->effects[1].targetSignatureHash);
    TEST_ASSERT_EQUAL_STRING("", g_nested_call_error);
    ZrCore_Function_Free(state, entry);
    destroy_test_state(state);
}

static void test_direct_native_call_rejects_string_for_int(void) {
    check_nested_call("let it = import(\"zr.iteration\");\n"
                      "pub fn f(x: string) { it.take([1], x); }\n",
                      "error[type_mismatch]: Expected 'int' but found 'string'");
}

static void test_nested_native_call_rejects_string_for_int(void) {
    check_nested_call("let it = import(\"zr.iteration\");\n"
                      "pub fn f(x: string) { it.take(it.take([1], x), 1); }\n",
                      "error[type_mismatch]: Expected 'int' but found 'string'");
}
