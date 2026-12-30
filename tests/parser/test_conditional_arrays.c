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
            state, source, strlen(source), ZrCore_String_Create(state, "conditional_arrays.zr", strlen("conditional_arrays.zr")));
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

static void test_declared_element_type(void) {
    TEST_ASSERT_EQUAL_INT64(3114, run_int64(
            "fn f(c: bool): int { let xs: int[] = c ? [1, 2, 3] : [4]; return xs.length * 10 + xs[0]; }\n"
            "return f(true) * 100 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(16, run_int64(
            "fn f(c: bool): float { let xs: float[] = c ? [1, 2] : [3]; return xs[0] / 2.0; }\n"
            "return <int>((f(true) + f(false)) * 8.0);\n"));
    TEST_ASSERT_EQUAL_INT64(2132, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class C: A { pub override fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let xs: A[] = c ? [new B()] : [new C(), new A()]; return xs[0].n() * 10 + xs.length; }\n"
            "return f(true) * 100 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(810, run_int64(
            "fn f(c: bool): int { let ys: int[] = [7]; let xs: int[] = c ? ys : [8, 9]; return xs[0] + xs.length; }\n"
            "return f(true) * 100 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(112, run_int64(
            "fn f(c: bool): float { let xs: float[][] = [c ? [1] : [2, 3], [4]]; return xs[0][0] / 2.0 + xs[1][0]; }\n"
            "return <int>((f(true) * 2.0 + f(false)) * 8.0);\n"));
    TEST_ASSERT_EQUAL_INT64(30, run_int64(
            "fn f(c: bool): int { var xs: int[] = []; xs = c ? [1, 2, 3] : []; return xs.length; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "fn f(c: bool): int { let xs: int[2] = c ? [1, 2] : [3, 4]; return xs[1]; }\n"
            "return f(true) * 10 + f(false);\n"));
}

static void test_common_element_type(void) {
    TEST_ASSERT_EQUAL_INT64(2234, run_int64(
            "fn f(c: bool): int { let xs = c ? [1, 2] : [3, 4, 5]; return xs.length * 10 + xs[1]; }\n"
            "return f(true) * 100 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(35, run_int64(
            "fn f(c: bool): int { var s = 0; for (var x in c ? [1, 2] : [5]) { s = s + x; } return s; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(72, run_int64(
            "fn f(c: bool): float { let xs = c ? [1, 2] : [2.5]; return xs[0] / 2.0; }\n"
            "return <int>((f(true) * 8.0 + f(false) * 4.0) * 8.0);\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "fn f(c: bool): int { let xs = c ? [] : [1, 2]; return xs.length; }\n"
            "return f(true) * 10 + f(false);\n"));
}

static void test_returned_arrays(void) {
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "fn f(c: bool): int[] { return c ? [1, 2] : []; }\n"
            "return f(true).length * 10 + f(false).length;\n"));
    TEST_ASSERT_EQUAL_INT64(16, run_int64(
            "fn f(c: bool): float[] { return c ? [1, 2] : [3]; }\n"
            "return <int>((f(true)[1] / 4.0 + f(false)[0] / 2.0) * 8.0);\n"));
}

static void test_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(144, run_int64(
            "fn g(xs: float[]): float { return xs[0] / 2.0 + <float>xs.length; }\n"
            "fn f(c: bool): float { return g(c ? [1] : [2, 3]); }\n"
            "return <int>((f(true) * 10.0 + f(false)) * 8.0);\n"));
    TEST_ASSERT_EQUAL_INT64(50, run_int64(
            "class K { pub fn n(xs: int[]): int { return xs.length; } pub static fn s(xs: float[]): float { return xs[0] / 4.0; } }\n"
            "fn t(c: bool): float { return <float>new K().n(c ? [] : [1, 2]) + K.s(c ? [3] : [5]); }\n"
            "return <int>((t(true) * 4.0 + t(false)) * 8.0);\n"));
}

static void test_nested_and_nullable(void) {
    TEST_ASSERT_EQUAL_INT64(120, run_int64(
            "fn f(k: int): int { let xs: int[] = k == 0 ? [1] : k == 1 ? [2, 3] : []; return xs.length; }\n"
            "return f(0) * 100 + f(1) * 10 + f(2);\n"));
    TEST_ASSERT_EQUAL_INT64(50, run_int64(
            "fn f(c: bool): int { let xs: int[]? = c ? [1, 5] : null; if (xs != null) { return xs[1]; } return 0; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "class Q { pub var xs: float[]; pub @constructor(c: bool) { this.xs = c ? [1, 2] : []; } }\n"
            "return <int>((new Q(true).xs[1] / 4.0 + <float>new Q(false).xs.length) * 8.0);\n"));
}

static void test_wrong_branches(void) {
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): int { let xs: int[] = c ? [1] : [\"a\"]; return xs.length; }\n"
            "return f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): float { let ys: int[] = [1]; let xs: float[] = c ? ys : [2]; return xs[0]; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): int[] { return c ? [1] : [\"a\"]; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): int { let xs: int[2] = c ? [1, 2] : [3]; return xs[1]; }\n"
            "return 1;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_declared_element_type);
    RUN_TEST(test_common_element_type);
    RUN_TEST(test_returned_arrays);
    RUN_TEST(test_arguments);
    RUN_TEST(test_nested_and_nullable);
    RUN_TEST(test_wrong_branches);
    return UNITY_END();
}
