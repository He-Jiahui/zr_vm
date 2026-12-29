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
            state, source, strlen(source), ZrCore_String_Create(state, "struct_constructor.zr", strlen("struct_constructor.zr")));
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

static void test_numbers_and_arrays_are_converted(void) {
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct S { pub var x: float; pub @constructor(x: float) { this.x = x; } }\n"
            "fn t(): int { var c = init S(3); return <int>(c.x * 2.5); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct S { pub var a: float[]; pub @constructor(a: float[]) { this.a = a; } }\n"
            "fn t(): int { var c = init S([3, 4]); return <int>(c.a[0] * 0.5 * 2.0 + c.a[1]); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "struct S { pub var x: float; pub var y: int; pub @constructor(x: float, y: int) { this.x = x; this.y = y; } }\n"
            "fn t(): int { var s = init S(y: 4, x: 2); return <int>(s.x * 2.5) + s.y; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct Q<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "fn t(): int { var q = init Q<float>(3); return <int>(q.v * 2.5); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(201, run_int64(
            "struct S { pub var u: u8; pub @constructor(u: u8) { this.u = u; } }\n"
            "fn t(): int { var s = init S(200); return s.u + 1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(11, run_int64(
            "struct S { pub var x: float; pub var y: float; pub @constructor(x: float, y: float = 2.5) { this.x = x; this.y = y; } }\n"
            "fn t(): int { var s = init S(3); return <int>(s.x * 2.0 + s.y * 2.0); }\n"
            "return t();\n"));
}

static void test_null_and_nullable_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "struct S { pub var p: P?; pub @constructor(p: P?) { this.p = p; } }\n"
            "fn t(): int { var s = init S(null); var u = init S(init P(4)); var p = u.p; if (s.p == null && p != null) { return p.x + 3; } return 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "class K { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "struct D { pub var q: K?; pub @constructor(q: K?) { this.q = q; } }\n"
            "fn t(): int { var d = init D(new K(5)); var e = init D(null); var q = d.q; if (q != null && e.q == null) { return q.a; } return 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7450, run_int64(
            "struct P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "struct S { pub var p: P?; pub var k: int; pub @constructor(p: P?, k: int) { this.p = p; this.k = k; } }\n"
            "fn mk(i: int): P? { if (i % 2 == 0) { return null; } return init P(i); }\n"
            "fn t(): int { var s = 0; for (var i = 0; i < 100; i = i + 1) { var a = init S(init P(i), i); var b = init S(mk(i), 1); var p = a.p; var q = b.p; if (p != null) { s = s + p.x; } if (q != null) { s = s + q.x * b.k; } } return s; }\n"
            "return t();\n"));
}

static void test_derived_classes_and_interfaces(void) {
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "class A { pub var n: int; pub @constructor(n: int) { this.n = n; } pub virtual fn f(): int { return this.n; } }\n"
            "class B: A { pub @constructor(n: int) super(n) { } pub override fn f(): int { return this.n * 10; } }\n"
            "struct S { pub var a: A; pub @constructor(a: A) { this.a = a; } }\n"
            "fn t(): int { var s = init S(new B(2)); return s.a.f(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "interface I { fn f(): int; }\n"
            "class B: I { pub fn f(): int { return 7; } }\n"
            "struct S { pub var a: I; pub @constructor(a: I) { this.a = a; } }\n"
            "fn t(): int { var s = init S(new B()); return s.a.f(); }\n"
            "return t();\n"));
}

static void test_constructors_are_selected_by_their_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "struct S { pub var k: int; pub @constructor(x: int) { this.k = x; } pub @constructor(s: string) { this.k = s.length; } }\n"
            "fn t(): int { return init S(3).k * 10 + init S(\"ab\").k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(33, run_int64(
            "struct S { pub var k: int; pub @constructor(x: int) { this.k = x; } pub @constructor(x: int, s: string) { this.k = x + s.length; } }\n"
            "fn t(): int { return init S(3).k * 10 + init S(1, \"ab\").k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12345, run_int64(
            "struct S { pub var k: int; pub @constructor(x: float) { this.k = 1; } pub @constructor(x: float, s: string) { this.k = 2; } pub @constructor(s: string) { this.k = 3; } pub @constructor(a: int[]) { this.k = 4; } pub @constructor(a: float[]) { this.k = 5; } }\n"
            "fn t(): int { return init S(3).k * 10000 + init S(3, \"a\").k * 1000 + init S(\"a\").k * 100 + init S([1]).k * 10 + init S([1.5]).k; }\n"
            "return t();\n"));
}

static void test_wrong_arguments(void) {
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int; pub @constructor(x: string) { this.k = 1; } }\n"
            "fn t(): int { return init S(3).k; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "fn t(): int { var s = init S(3.5); return s.x; }\n"
            "return t();\n"));
    /* Both constructors need one conversion. */
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int; pub @constructor(x: float) { this.k = 1; } pub @constructor(x: u8) { this.k = 2; } }\n"
            "fn t(): int { return init S(3).k; }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_numbers_and_arrays_are_converted);
    RUN_TEST(test_null_and_nullable_parameters);
    RUN_TEST(test_derived_classes_and_interfaces);
    RUN_TEST(test_constructors_are_selected_by_their_arguments);
    RUN_TEST(test_wrong_arguments);
    return UNITY_END();
}
