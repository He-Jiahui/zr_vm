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
            state, source, strlen(source), ZrCore_String_Create(state, "variadic_methods.zr", strlen("variadic_methods.zr")));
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

static void test_methods(void) {
    TEST_ASSERT_EQUAL_INT64(60, run_int64(
            "class C { pub fn sum(...xs: int[]): int { var s = 0; for (var i = 0; i < xs.length; i = i + 1) { s = s + xs[i]; } return s; } }\n"
            "fn t(): int { let c = new C(); return c.sum(1, 2, 3) * 10 + c.sum(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(208, run_int64(
            "struct S { pub var k: int; pub @constructor(k: int) { this.k = k; } pub fn sum(a: int, ...xs: int[]): int { return this.k + a + xs.length; } }\n"
            "fn t(): int { let c = init S(100); return c.sum(1, 2, 3) + c.sum(5); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "class C { pub static fn n(...xs: string[]): int { return xs.length; } }\n"
            "fn t(): int { return C.n(\"a\", \"b\") * 10 + C.n(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(34, run_int64(
            "class C { pub fn n(...xs: int[]): int { return xs.length; } }\n"
            "fn t(): int { let c = new C(); let a = [1, 2, 3]; return c.n(...a) * 10 + c.n(9, ...a); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "class C { pub fn n(...xs: float[]): float { return xs[0] / 2.0; } }\n"
            "fn t(): int { let c = new C(); return <int>(c.n(3.0) * 10.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(71, run_int64(
            "struct P { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } pub fn far(...ps: P[]): int { var s = this.x; for (var i = 0; i < ps.length; i = i + 1) { s = s + ps[i].y; } return s; } }\n"
            "fn t(): int { let p = init P(1, 2); return p.far(init P(3, 4), p) * 10 + p.far(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5250, run_int64(
            "class C { pub var n: int; pub @constructor() { this.n = 0; } pub fn add(...xs: int[]): C { for (var i = 0; i < xs.length; i = i + 1) { this.n = this.n + xs[i]; } return this; } }\n"
            "fn t(): int { let c = new C(); for (var i = 0; i < 100; i = i + 1) { c.add(i).add().add(1, 2); } return c.n; }\n"
            "return t();\n"));
}

static void test_overrides_and_interfaces(void) {
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "class B { pub virtual fn n(...xs: int[]): int { return xs.length; } }\n"
            "class D: B { pub override fn n(...xs: int[]): int { return xs.length * 10; } }\n"
            "fn t(): int { let b: B = new D(); return b.n(1, 2); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "interface I { fn n(...xs: int[]): int; }\n"
            "class C: I { pub fn n(...xs: int[]): int { return xs.length; } }\n"
            "fn t(): int { let c: I = new C(); return c.n(1, 2, 3); }\n"
            "return t();\n"));
}

static void test_class_constructors(void) {
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "class C { pub var k: int; pub @constructor(...xs: int[]) { this.k = xs.length; } }\n"
            "fn t(): int { let c = new C(1, 2, 3); return c.k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(342, run_int64(
            "class B { pub var k: int; pub @constructor(a: int, ...xs: int[]) { this.k = a * 10 + xs.length; } }\n"
            "class D: B { pub @constructor(a: int, ...xs: int[]) super(a, 1, 2) { this.k = this.k + xs.length * 100; } }\n"
            "fn t(): int { return new D(4, 5, 6, 7).k; }\n"
            "return t();\n"));
}

static void test_calls_between_methods(void) {
    TEST_ASSERT_EQUAL_INT64(51, run_int64(
            "class C { pub fn f(a: int, ...xs: int[]): int { return a + this.g(...xs) + this.g(a, a); } pub fn g(...xs: int[]): int { return xs.length * 10; } }\n"
            "fn t(): int { return new C().f(1, 2, 3, 4); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "class C { pub fn f(...xs: int[]): fn() -> int { return fn(): int => xs[0] + xs.length; } }\n"
            "fn t(): int { return new C().f(5, 6)(); }\n"
            "return t();\n"));
}

static void test_generic_methods_and_types(void) {
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "class C { pub fn n<T>(...xs: T[]): int { return xs.length; } }\n"
            "fn t(): int { let c = new C(); return c.n<int>(1, 2) * 10 + c.n(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "class G<T> { pub fn first(...xs: T[]): T { return xs[0]; } }\n"
            "fn t(): int { let c = new G<int>(); return c.first(7, 8) + (new G<string>()).first(\"abc\").length; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(435, run_int64(
            "class C { pub fn n<T>(...xs: T[]): int { return xs.length; } pub fn two<T>(a: T, b: T): T { return b; } }\n"
            "fn t(): int { let c = new C(); let a = [1, 2, 3]; return c.n(...a) * 10 + c.two(...[4, 5]) + c.n(7, ...a) * 100; }\n"
            "return t();\n"));
}

static void test_wrong_arguments_and_declarations(void) {
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn n(...xs: int[]): int { return 1; } }\n"
            "fn t(): int { let c = new C(); return c.n(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int; pub @constructor(a: int, ...xs: int[]) { this.k = a + xs.length; } }\n"
            "fn t(): int { let c = init S(1, 2, 3); return c.k; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class B { pub virtual fn n(...xs: int[]): int { return xs.length; } }\n"
            "class D: B { pub override fn n(...xs: float[]): int { return 1; } }\n"
            "fn t(): int { return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "interface I { fn n(...xs: int[]): int; }\n"
            "class C: I { pub fn n(): int { return 1; } }\n"
            "fn t(): int { return 1; }\n"
            "return t();\n"));
}

static void test_defaults_super_and_call_operator(void) {
    TEST_ASSERT_EQUAL_INT64(120340561, run_int64(
            "class C { pub fn n(a: int, b: int = 2, ...xs: int[]): int { return a * 100 + b * 10 + xs.length; } }\n"
            "fn t(): int { let c = new C(); return c.n(1) * 1000000 + c.n(b: 4, a: 3) * 1000 + c.n(5, 6, 7); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "class C { pub @call(...xs: int[]): int { return xs.length; } }\n"
            "fn t(): int { let c = new C(); return c(1, 2, 3); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "class B { pub virtual fn n(...xs: int[]): int { return xs.length; } }\n"
            "class D: B { pub override fn n(...xs: int[]): int { return super.n(...xs) * 10 + super.n(1); } }\n"
            "fn t(): int { let b: B = new D(); return b.n(1, 2, 3); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(130242, run_int64(
            "class C { pub var f: int; pub @constructor(a: int, b: int = 3, ...xs: int[]) { this.f = a * 100 + b * 10 + xs.length; } }\n"
            "fn t(): int { return new C(1).f * 1000 + new C(2, 4, 5, 6).f; }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_defaults_super_and_call_operator);
    RUN_TEST(test_methods);
    RUN_TEST(test_overrides_and_interfaces);
    RUN_TEST(test_class_constructors);
    RUN_TEST(test_calls_between_methods);
    RUN_TEST(test_generic_methods_and_types);
    RUN_TEST(test_wrong_arguments_and_declarations);
    return UNITY_END();
}
