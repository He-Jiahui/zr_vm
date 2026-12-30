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
            state, source, strlen(source), ZrCore_String_Create(state, "class_constructors.zr", strlen("class_constructors.zr")));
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

static void test_selected_constructor(void) {
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "class P { pub var x: int = 0; pub @constructor() { this.x = 1; } pub @constructor(x: int) { this.x = x; } }\n"
            "return new P().x * 10 + new P(5).x;\n"));
    TEST_ASSERT_EQUAL_INT64(35, run_int64(
            "class P { pub var x: int = 0; pub @constructor(s: string) { this.x = s.length; } pub @constructor(x: int) { this.x = x; } }\n"
            "return new P(\"abc\").x * 10 + new P(5).x;\n"));
    TEST_ASSERT_EQUAL_INT64(412, run_int64(
            "class P { pub var x: float = 0.0; pub @constructor(x: float) { this.x = x; } pub @constructor(x: float, y: float) { this.x = x / y; } }\n"
            "return <int>((new P(5).x * 10.0 + new P(3, 2).x) * 8.0);\n"));
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "class P { pub var x: int = 0; pub @constructor(xs: float[]) { this.x = xs.length; } pub @constructor(s: string) { this.x = s.length * 10; } }\n"
            "return new P([1, 2]).x + new P(\"abc\").x;\n"));
    TEST_ASSERT_EQUAL_INT64(120, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class P { pub var x: int = 0; pub @constructor(a: A) { this.x = a.n(); } pub @constructor(b: B) { this.x = b.n() * 10; } }\n"
            "return new P(new A()).x * 100 + new P(new B()).x;\n"));
}

static void test_default_and_variadic_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(12410, run_int64(
            "class P { pub var x: int = 0; pub @constructor(x: int, y: int = 4) { this.x = x * y; } pub @constructor(s: string, y: int = 2) { this.x = s.length * y; } }\n"
            "return new P(3).x * 1000 + new P(\"ab\").x * 100 + new P(\"ab\", 5).x;\n"));
    TEST_ASSERT_EQUAL_INT64(17, run_int64(
            "class P { pub var x: int = 0; pub @constructor(x: int = 4) { this.x = x; } pub @constructor() { this.x = 1; } }\n"
            "return new P().x * 10 + new P(7).x;\n"));
    TEST_ASSERT_EQUAL_INT64(312, run_int64(
            "class P { pub var x: int = 0; pub @constructor(...r: int[]) { this.x = r.length * 100; } pub @constructor(a: int, b: int) { this.x = a * b; } }\n"
            "return new P(3, 4).x + new P(1, 2, 3).x + new P().x;\n"));
}

static void test_base_constructors(void) {
    TEST_ASSERT_EQUAL_INT64(127, run_int64(
            "class A { pub var k: int = 0; pub @constructor(k: int) { this.k = k; } pub @constructor(a: int, b: int) { this.k = a * b; } }\n"
            "class B: A { pub @constructor(n: int) super(n, 3) { } pub @constructor() super(7) { } }\n"
            "return new B(4).k * 10 + new B().k;\n"));
    TEST_ASSERT_EQUAL_INT64(92, run_int64(
            "class A { pub var k: int = 1; pub @constructor(k: int) { this.k = k; } pub @constructor() { this.k = 9; } }\n"
            "class B: A { pub var z: int = 2; }\n"
            "let b = new B();\n"
            "return b.k * 10 + b.z;\n"));
    TEST_ASSERT_EQUAL_INT64(1308, run_int64(
            "class A { pub var k: int = 0; pub @constructor(s: string) { this.k = s.length; } pub @constructor(k: int) { this.k = k * 2; } }\n"
            "class B: A { pub @constructor(k: int) super(k) { } pub @constructor(s: string, t: string) super(t) { this.k = this.k + s.length * 10; } }\n"
            "class C: B { pub @constructor() super(\"a\", \"bcd\") { } }\n"
            "return new C().k * 100 + new B(4).k;\n"));
}

static void test_inside_and_above_the_class(void) {
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "class P { pub var x: int = 0; pub @constructor(x: int) { this.x = x; } pub fn twin(): P { return new P(this.x, 2); } pub @constructor(x: int, y: int) { this.x = x + y; } }\n"
            "return new P(3).twin().x;\n"));
    TEST_ASSERT_EQUAL_INT64(102, run_int64(
            "fn t(): int { return new P(2, 5).x * 10 + new P(\"ab\").x; }\n"
            "class P { pub var x: int = 0; pub @constructor(x: int, y: int) { this.x = x * y; } pub @constructor(s: string) { this.x = s.length; } }\n"
            "return t();\n"));
}

static void test_reference_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(563, run_int64(
            "class P { pub var x: int = 0; pub @constructor(u: ref int) { this.x = u + 0; u = u + 1; } pub @constructor(s: string) { this.x = s.length; } }\n"
            "fn t(): int { var n = 5; let p = new P(ref n); return p.x * 100 + n * 10 + new P(\"abc\").x; }\n"
            "return t();\n"));
}

static void test_generic_classes(void) {
    TEST_ASSERT_EQUAL_INT64(36, run_int64(
            "class G<T> { pub var v: T; pub var n: int = 0; pub @constructor(v: T) { this.v = v; } pub @constructor(v: T, n: int) { this.v = v; this.n = n; } }\n"
            "return new G<int>(3).v * 10 + new G<int>(1, 6).n;\n"));
    TEST_ASSERT_EQUAL_INT64(346, run_int64(
            "class G<T> { pub var v: T; pub var n: int = 0; pub @constructor(v: T) { this.v = v; } pub @constructor(v: T, n: int) { this.v = v; this.n = n; } }\n"
            "fn t(): int { let a = new G(3); let b = new G(\"abcd\", 6); return a.v * 100 + b.v.length * 10 + b.n; }\n"
            "return t();\n"));
}

static void test_no_or_several_matches(void) {
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var x: int = 0; pub @constructor(x: int, y: int) { this.x = x - y; } pub @constructor(name: string) { this.x = name.length; } }\n"
            "return new P(y: 1, x: 9).x * 10 + new P(name: \"abcd\").x;\n"));
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var x: int = 0; pub @constructor(x: int) { this.x = x; } pub @constructor(x: int, y: int) { this.x = x + y; } }\n"
            "return new P(\"a\").x;\n"));
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var x: int = 0; pub @constructor(x: int, y: float) { this.x = 1; } pub @constructor(x: float, y: int) { this.x = 2; } }\n"
            "return new P(1, 2).x;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_selected_constructor);
    RUN_TEST(test_default_and_variadic_parameters);
    RUN_TEST(test_base_constructors);
    RUN_TEST(test_inside_and_above_the_class);
    RUN_TEST(test_reference_parameters);
    RUN_TEST(test_generic_classes);
    RUN_TEST(test_no_or_several_matches);
    return UNITY_END();
}
