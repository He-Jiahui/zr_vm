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
            state, source, strlen(source), ZrCore_String_Create(state, "generic_method_arguments.zr", strlen("generic_method_arguments.zr")));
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

static void test_default_values(void) {
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "class C { pub fn n<T>(a: T, b: int = 2): int { return b * 10; } }\n"
            "fn t(): int { let c = new C(); return c.n(1); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(165, run_int64(
            "class C { pub fn n<T>(xs: T[], b: int = 2): int { return xs.length * b; } }\n"
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "class D { pub fn open<T>(b: Box<T>, k: int = 1): T { return b.v; } }\n"
            "fn t(): int { let c = new C(); let d = new D(); return c.n([1, 2, 3]) * 10 + d.open(new Box<int>(5)) + d.open(k: 2, b: new Box<int>(100)); }\n"
            "return t();\n"));
}

static void test_named_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(40, run_int64(
            "class C { pub fn n<T>(a: T, b: int): int { return b * 10; } }\n"
            "fn t(): int { let c = new C(); return c.n(b: 4, a: \"x\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "class C { pub static fn two<T>(a: T, b: T): T { return a; } }\n"
            "fn t(): int { let s = C.two(b: \"xy\", a: \"abc\"); return s.length * 10 + C.two(b: 1, a: 2); }\n"
            "return t();\n"));
}

static void test_both_in_classes_structs_and_generic_types(void) {
    TEST_ASSERT_EQUAL_INT64(2428, run_int64(
            "class C { pub fn n<T>(a: T, b: T, c: int = 5): T { if (c == 5) { return b; } return a; } }\n"
            "struct S { pub var k: int; pub fn m<T>(x: T, times: int = 3, plus: float = 0.5): float { return <float>(times * this.k) + plus; } }\n"
            "fn t(): int { let c = new C(); let s = init S(); s.k = 2; return c.n(1, 2) * 1000 + c.n(c: 1, b: 3, a: 4) * 100 + <int>(s.m(\"q\") * 2.0) + <int>(s.m(\"q\", plus: 1.5) * 2.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(73, run_int64(
            "class G<K> { pub fn n<T>(k: K, a: T, b: int = 7): int { return b; } }\n"
            "fn t(): int { let c = new G<string>(); return c.n(\"a\", 1) * 10 + c.n(a: 2, b: 3, k: \"z\"); }\n"
            "return t();\n"));
}

static void test_interface_methods(void) {
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "interface I { fn n<T>(a: T, b: int = 2): int; }\n"
            "class C: I { pub fn n<T>(a: T, b: int = 2): int { return b; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(\"a\") * 10 + c.n(b: 4, a: 1); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "interface I { fn n(a: int, b: int = 2): int; }\n"
            "class C: I { pub fn n(a: int, b: int = 2): int { return b; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(1) * 10 + c.n(b: 4, a: 1); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "interface I { fn n<T>(a: T, b: int): int; }\n"
            "class C: I { pub fn n<T>(a: T, b: int): int { return b; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(\"a\", 5); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(120132, run_int64(
            "interface I { fn n(a: int, b: int = 2, ...xs: int[]): int; }\n"
            "class C: I { pub fn n(a: int, b: int = 9, ...xs: int[]): int { return a * 100 + b * 10 + xs.length; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(1) * 1000 + c.n(1, 3, 5, 6); }\n"
            "return t();\n"));
}

static void test_wrong_arguments(void) {
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn n<T>(a: T, b: int): int { return b; } }\n"
            "fn t(): int { let c = new C(); return c.n(\"a\", c: 4); }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn n<T>(a: T, b: int): int { return b; } }\n"
            "fn t(): int { let c = new C(); return c.n(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn n<T>(a: T, b: int): int { return b; } }\n"
            "fn t(): int { let c = new C(); return c.n(\"a\", 1, 2); }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "interface I { fn n(a: int, b: int): int; }\n"
            "class C: I { pub fn n(a: int, b: int = 9): int { return b; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(1); }\n"
            "return t();\n"));
}

static void test_a_default_value_of_the_type_parameter(void) {
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn n<T>(a: T, b: T = null): int { return 4; } }\n"
            "fn t(): int { let c = new C(); return c.n(1); }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_default_values);
    RUN_TEST(test_named_arguments);
    RUN_TEST(test_both_in_classes_structs_and_generic_types);
    RUN_TEST(test_interface_methods);
    RUN_TEST(test_wrong_arguments);
    RUN_TEST(test_a_default_value_of_the_type_parameter);
    return UNITY_END();
}
