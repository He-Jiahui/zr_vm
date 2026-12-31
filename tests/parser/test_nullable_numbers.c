#include "unity.h"

#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser.h"

void setUp(void) {}

void tearDown(void) {}

static SZrFunction *compile_source(SZrState *state, const char *source) {
    TEST_ASSERT_NOT_NULL(state);
    return ZrParser_Source_Compile(
            state, source, strlen(source), ZrCore_String_Create(state, "nullable_numbers.zr", strlen("nullable_numbers.zr")));
}

static TZrInt64 run_int64(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source);
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    ZrTests_Runtime_State_Destroy(state);
    return result;
}

static void test_null_stays_null(void) {
    TEST_ASSERT_EQUAL_INT64(240, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(c: bool): float { let a: int? = c ? 3 : null; let b: float? = a; return h(b); }\n"
            "return <int>((f(true) * 10 + f(false)) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(240, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(c: bool): float { let a: int? = c ? 3 : null; return h(a); }\n"
            "return <int>((f(true) * 10 + f(false)) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(240, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(c: bool): float { let a: int? = c ? 3 : null; var b: float? = 1.5; b = a; return h(b); }\n"
            "return <int>((f(true) * 10 + f(false)) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(2405, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(a: int?, c: bool): float { let b: float? = c ? a : 1; return h(b); }\n"
            "return <int>((f(3, true) * 100 + f(null, true) * 10 + f(null, false)) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(338679, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(n: int): float { var s = 0.0; var i = 0; while (i < n) { let a: int? = i % 3 == 0 ? null : i; let b: float? = a; s = s + h(b); i = i + 1; } return s; }\n"
            "return <int>(f(1000) * 2.0);\n"));
    TEST_ASSERT_EQUAL_INT64(13, run_int64(
            "fn f(c: bool): int { let a: int? = c ? 3 : null; let b: uint? = a; return b == null ? 1 : 3; }\n"
            "return f(false) * 10 + f(true);\n"));
}

static void test_returned_and_stored(void) {
    TEST_ASSERT_EQUAL_INT64(2405, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn r(a: int?): float? { return a; }\n"
            "fn one(): float? { return 1; }\n"
            "return <int>((h(r(3)) * 100 + h(r(null)) * 10 + h(one())) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(355, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "class C { pub var v: float?; pub @constructor(a: int?) { this.v = a; } }\n"
            "class D { pub var v: float? = 3; }\n"
            "fn t(): float { let a = new C(5); let b = new C(null); let d = new D(); return (h(a.v) * 10 + h(b.v)) * 10 + h(d.v) * 10; }\n"
            "return <int>t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_null_stays_null);
    RUN_TEST(test_returned_and_stored);
    return UNITY_END();
}
