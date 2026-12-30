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
            state, source, strlen(source), ZrCore_String_Create(state, "function_overloads.zr", strlen("function_overloads.zr")));
}

static TZrBool compiles(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const TZrBool result = (TZrBool)(compile_source(state, source) != ZR_NULL);

    ZrTests_Runtime_State_Destroy(state);
    return result;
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

static void test_overloads_are_selected_by_their_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn t(): int { return f(1) * 10 + f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { return f(1) * 10 + f(\"a\"); }\n"
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: int, b: int): int { return 2; }\n"
            "return f(1) * 10 + f(1, 2);\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(a: float): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "return f(3) * 10 + f(\"a\");\n"));
    TEST_ASSERT_EQUAL_INT64(152, run_int64(
            "fn f(a: ref int): int { a = a + 1; return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn t(): int { var x = 4; var r = f(ref x); return r * 100 + x * 10 + f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(62, run_int64(
            "fn f(a: int, b: int = 5): int { return a + b; }\n"
            "fn f(a: string): int { return 2; }\n"
            "return f(1) * 10 + f(\"a\");\n"));
    TEST_ASSERT_EQUAL_INT64(213, run_int64(
            "fn f(a: int, b: int): int { return a * 10 + b; }\n"
            "fn f(a: string, b: int): int { return b; }\n"
            "fn t(): int { return f(b: 1, a: 2) * 10 + f(\"a\", b: 3); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(39, run_int64(
            "fn f(...a: int[]): int { return a.length; }\n"
            "fn f(a: string): int { return 9; }\n"
            "fn t(): int { return f(1, 2, 3) * 10 + f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(462, run_int64(
            "class A { pub fn m(): int { return 4; } }\n"
            "class B: A { }\n"
            "class C { pub fn n(): int { return 6; } }\n"
            "fn f(a: A): int { return a.m(); }\n"
            "fn f(a: C): int { return a.n(); }\n"
            "fn f(a: int[]): int { return a.length; }\n"
            "fn t(): int { return f(new B()) * 100 + f(new C()) * 10 + f([1, 2]); }\n"
            "return t();\n"));
}

static void test_overloads_that_call_each_other(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn f(n: int): int { if (n == 0) { return f(\"x\"); } return f(n - 1) + 1; }\n"
            "fn f(s: string): int { return 40; }\n"
            "return f(2);\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "fn f(a: int): int { if (a > 0) { return f(\"a\") + f(a - 1); } return 1; }\n"
            "fn f(a: string): int { return f(true) + 1; }\n"
            "fn f(a: bool): int { return 3; }\n"
            "return f(2);\n"));
}

static void test_local_overloads(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "return f(1) * 10 + f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(52, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn t(): int { fn f(a: string): int { return 5; }\n"
            "return f(\"a\"); }\n"
            "return t() * 10 + f(\"a\");\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn t(f: fn(string) -> int): int { return f(\"a\"); }\n"
            "return t(fn(s: string): int => 7);\n"));
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "fn t(k: int): int { if (k > 0) { fn g(a: int): int { return a + k; }\n"
            "fn g(a: string): int { return k; }\n"
            "return g(1) * 10 + g(\"a\"); } return 0; }\n"
            "return t(2);\n"));
    TEST_ASSERT_EQUAL_INT64(52, run_int64(
            "fn t(): int { fn f(a: int): int { return 1; }\n"
            "if (true) { fn f(a: string): int { return 2; }\n"
            "fn f(a: int): int { return 5; }\n"
            "return f(1) * 10 + f(\"a\"); } return 0; }\n"
            "return t();\n"));
}

static void test_overloads_in_lambdas(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn t(): int { var h = fn(): int => { return f(1) * 10 + f(\"a\"); }; return h(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(963, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "fn f(a: bool): int { return 3; }\n"
            "fn t(): int { var n = 0; for (var i = 0; i < 3; i = i + 1) { var h = fn(): int => { return f(true) * 100 + f(\"a\") * 10 + f(i); }; n = n + h(); } return n; }\n"
            "return t();\n"));
}

static void test_result_type_of_the_selected_overload(void) {
    TEST_ASSERT_EQUAL_INT64(27, run_int64(
            "fn f(a: int): string { return \"xy\"; }\n"
            "fn f(a: string): int { return 7; }\n"
            "fn t(): int { return f(1).length * 10 + f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "fn f(a: int): float { return 1.5; }\n"
            "fn f(a: string): string { return a; }\n"
            "fn t(): int { var x = f(1); var y = f(\"abc\"); return <int>(x * 4.0) + y.length; }\n"
            "return t();\n"));
}

static void test_the_name_is_the_first_overload(void) {
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "let g = f;\n"
            "return g(1);\n"));
}

static void test_wrong_overloads(void) {
    TEST_ASSERT_FALSE(compiles(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: int): int { return 2; }\n"
            "return f(1);\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: string): int { return 2; }\n"
            "return f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(a: int): int { return 1; }\n"
            "fn f(a: int): string { return \"a\"; }\n"
            "return f(1);\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_overloads_are_selected_by_their_arguments);
    RUN_TEST(test_overloads_that_call_each_other);
    RUN_TEST(test_local_overloads);
    RUN_TEST(test_overloads_in_lambdas);
    RUN_TEST(test_result_type_of_the_selected_overload);
    RUN_TEST(test_the_name_is_the_first_overload);
    RUN_TEST(test_wrong_overloads);
    return UNITY_END();
}
