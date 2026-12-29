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

static void test_overloads_of_types_declared_later(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { return init S(3).k * 10 + init S(4, 5).k; }\n"
            "struct S { pub var k: int; pub @constructor(x: int) { this.k = 1; } pub @constructor(x: int, y: int) { this.k = 2; } }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { var s = init S(1); return s.f(1) * 10 + s.f(\"a\"); }\n"
            "struct S { pub var k: int; pub @constructor(x: int) { this.k = 1; } pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { var s = new C(); return s.f(1) * 10 + s.f(\"a\"); }\n"
            "class C { pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1212, run_int64(
            "struct B { pub var k: int; pub @constructor(x: int) { this.k = x; } pub fn m(): int { var a = init A(3); var c = init A(4, 5); return a.k * 1000 + c.k * 100 + a.f(1) * 10 + a.f(\"a\"); } }\n"
            "struct A { pub var k: int; pub @constructor(x: int) { this.k = 1; } pub @constructor(x: int, y: int) { this.k = 2; } pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } pub fn g(): int { var b = init B(1); return b.k; } }\n"
            "fn t(): int { var b = init B(1); return b.m(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(123, run_int64(
            "class A { pub fn m(): int { var b = new B(); return b.f(1) * 100 + b.f(\"a\") * 10 + B.g(1); } }\n"
            "class B { pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } pub static fn g(a: int): int { return 3; } pub static fn g(a: string): int { return 4; } pub fn h(): A { return new A(); } }\n"
            "fn t(): int { return new A().m(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(123, run_int64(
            "class C { pub fn g(): int { return this.f(1) * 100 + this.f(\"a\") * 10 + C.s(1); } pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } pub static fn s(a: int): int { return 3; } pub static fn s(a: string): int { return 4; } }\n"
            "fn t(): int { return new C().g(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class A { pub fn m(b: B): int { return b.f(1) * 10 + b.f(\"a\"); } }\n"
            "class B { pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } pub fn h(): A { return new A(); } }\n"
            "class D: B { pub fn f2(): int { return 5; } }\n"
            "fn t(): int { return new A().m(new D()); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class A<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn m(): int { return this.f(1) * 10 + this.f(\"a\"); } pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } }\n"
            "fn t(): int { return new A<float>(1.5).m(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1242, run_int64(
            "struct S<T> { pub var v: T; pub var k: int; pub @constructor(v: T) { this.v = v; this.k = 1; } pub @constructor(v: T, w: int) { this.v = v; this.k = w; } pub fn m(): int { return this.f(1) * 10 + this.f(\"a\"); } pub fn f(a: int): int { return this.k; } pub fn f(a: string): int { return 2; } }\n"
            "fn t(): int { var s = init S<float>(1); var q = init S<float>(1, 4); return s.m() * 100 + q.m(); }\n"
            "return t();\n"));
}

static void test_overloads_of_complete_types(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct S { pub var k: int; pub @constructor(x: int) { this.k = 1; } pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } }\n"
            "fn t(): int { var s = init S(1); return s.f(1) * 10 + s.f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class C { pub fn f(a: int): int { return 1; } pub fn f(a: string): int { return 2; } pub fn g(): int { return this.f(1) * 10 + this.f(\"a\"); } }\n"
            "fn t(): int { return new C().g(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class C { pub static fn f(a: int): int { return 1; } pub static fn f(a: string): int { return 2; } }\n"
            "fn t(): int { return C.f(1) * 10 + C.f(\"a\"); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "class C { pub virtual fn f(a: int): int { return 1; } pub virtual fn f(a: string): int { return 2; } }\n"
            "class D: C { pub override fn f(a: int): int { return 3; } }\n"
            "fn t(): int { var c: C = new D(); return c.f(1) * 10 + c.f(\"a\"); }\n"
            "return t();\n"));
}

/* A derived class cannot replace the method under the name that the call uses. */
static void test_overloaded_virtual_method_above_its_declaration(void) {
    TEST_ASSERT_FALSE(compiles(
            "class C { pub fn g(): int { return this.f(1) * 10 + this.f(\"a\"); } pub virtual fn f(a: int): int { return 1; } pub virtual fn f(a: string): int { return 2; } }\n"
            "class D: C { pub override fn f(a: int): int { return 3; } }\n"
            "fn t(): int { var c: C = new D(); return c.g(); }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_numbers_and_arrays_are_converted);
    RUN_TEST(test_null_and_nullable_parameters);
    RUN_TEST(test_derived_classes_and_interfaces);
    RUN_TEST(test_constructors_are_selected_by_their_arguments);
    RUN_TEST(test_wrong_arguments);
    RUN_TEST(test_overloads_of_types_declared_later);
    RUN_TEST(test_overloads_of_complete_types);
    RUN_TEST(test_overloaded_virtual_method_above_its_declaration);
    return UNITY_END();
}
