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
            state, source, strlen(source), ZrCore_String_Create(state, "conditional_types.zr", strlen("conditional_types.zr")));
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

static void test_null_branch(void) {
    TEST_ASSERT_EQUAL_INT64(30, run_int64(
            "class A { pub var k: int = 3; }\n"
            "fn f(c: bool): int { let x: A? = c ? new A() : null; if (x != null) { return x.k; } return 0; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(30, run_int64(
            "fn f(c: bool): int { let x: string? = c ? \"abc\" : null; if (x != null) { return x.length; } return 0; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(41, run_int64(
            "fn f(c: bool): int { let x: int? = c ? 4 : null; if (x != null) { return x; } return 1; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(60, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(): P { let p = init P(); p.k = 6; return p; }\n"
            "fn f(c: bool): int { let x: P? = c ? mk() : null; if (x != null) { return x.k; } return 0; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(13, run_int64(
            "class A { pub var k: int = 3; }\n"
            "fn f(c: bool): A? { return c ? null : new A(); }\n"
            "fn t(): int { let x = f(false); if (x != null) { return x.k + (f(true) == null ? 10 : 0); } return 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "class A { pub var k: int = 3; }\n"
            "fn g(x: A?): int { return x == null ? 1 : 2; }\n"
            "fn f(c: bool): int { return g(c ? new A() : null); }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "fn f(c: bool): int { let x = c ? 5 : null; return x == null ? 1 : 2; }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(619, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn g(x: P?): int { if (x != null) { return x.k; } return 1; }\n"
            "fn h(c: bool): P? { return c ? null : mk(9); }\n"
            "fn f(c: bool): int { return g(c ? mk(6) : null); }\n"
            "return f(true) * 100 + f(false) * 10 + g(h(false));\n"));
    TEST_ASSERT_EQUAL_INT64(52, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn pick(c: bool): T? { return c ? this.v : null; } }\n"
            "fn t(): int { let b = new Box<int>(5); let x = b.pick(true); let y = b.pick(false); return (x != null ? x : 0) * 10 + (y == null ? 2 : 3); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(6096, run_int64(
            "struct P { pub var k: int; }\n"
            "fn f(c: bool): int { var p = init P(); p.k = 6; var x: P? = c ? p : null; if (x == null) { return 0; } p.k = 9; return x.k * 10 + p.k; }\n"
            "return f(true) * 100 - f(false) - 804 + 0;\n"));
    TEST_ASSERT_EQUAL_INT64(671175, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn g(x: P?): int { if (x != null) { return x.k; } return 1; }\n"
            "fn add(a: P, b: P): int { return a.k + b.k; }\n"
            "fn f(c: bool, d: bool): int { return g(c ? mk(6) : null) * 100 + add(mk(3), mk(4)) * 10 + g(d ? null : mk(5)); }\n"
            "return f(true, true) * 1000 + f(false, false);\n"));
    TEST_ASSERT_EQUAL_INT64(179, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn g(x: P?): int { if (x != null) { return x.k; } return 1; }\n"
            "fn h(c: bool): P? { if (c) { return null; } return mk(9); }\n"
            "fn add(a: P, b: P): int { return a.k + b.k; }\n"
            "fn f(): int { return g(h(true)) * 100 + add(mk(3), mk(4)) * 10 + g(h(false)); }\n"
            "return f();\n"));
    TEST_ASSERT_EQUAL_INT64(4117, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn g(x: P?): int { if (x != null) { return x.k; } return 1; }\n"
            "fn f(n: int): int { return g(n == 0 ? null : (n == 1 ? mk(4) : (n == 2 ? null : mk(7)))); }\n"
            "return f(1) * 1000 + f(0) * 100 + f(2) * 10 + f(3);\n"));
    TEST_ASSERT_EQUAL_INT64(161665, run_int64(
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn g(x: P?): int { if (x != null) { return x.k; } return 1; }\n"
            "fn add(a: P, b: P, c: P): int { return a.k + b.k + c.k; }\n"
            "fn f(c: bool, d: bool): int { let x: P? = c ? mk(6) : null; let s = add(mk(1), mk(2), mk(3)); return g(x) * 100 + s * 10 + g(d ? null : mk(5)); }\n"
            "return f(false, true) * 1000 + f(true, false);\n"));
}

static void test_common_base_class(void) {
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class C: A { pub override fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let x: A = c ? new B() : new C(); return x.n(); }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(231, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class C: A { pub override fn n(): int { return 3; } }\n"
            "fn f(k: int): int { let x: A = k == 0 ? new B() : (k == 1 ? new C() : new A()); return x.n(); }\n"
            "return f(0) * 100 + f(1) * 10 + f(2);\n"));
    TEST_ASSERT_EQUAL_INT64(4223, run_int64(
            "class R { pub virtual fn n(): int { return 1; } }\n"
            "class M: R { pub fn m(): int { return 40; } }\n"
            "class B: M { pub override fn n(): int { return 2; } }\n"
            "class C: M { pub override fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let x = c ? new B() : new C(); return x.m() + x.n(); }\n"
            "fn g(c: bool): int { let x: R = c ? new B() : new C(); return x.n(); }\n"
            "return f(true) * 100 + g(true) * 10 + g(false);\n"));
    TEST_ASSERT_EQUAL_INT64(213, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class C: A { pub override fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let xs: A[] = [c ? new B() : new C(), new A()]; return xs[0].n() * 10 + xs[1].n(); }\n"
            "return f(true) * 10 + f(false) / 10;\n"));
    TEST_ASSERT_EQUAL_INT64(2300, run_int64(
            "class A { pub virtual fn n(): int { return 1; } }\n"
            "class B: A { pub override fn n(): int { return 2; } }\n"
            "class C: A { pub override fn n(): int { return 3; } }\n"
            "class H { pub var a: A; pub var s: string? = null; pub @constructor(a: A) { this.a = a; } }\n"
            "fn f(c: bool): int { let h = new H(c ? new B() : new C()); h.s = c ? null : \"abcd\"; let k = h.a.n(); h.a = c ? new C() : new B(); return k * 10 + h.a.n() + (h.s == null ? 0 : 1); }\n"
            "return f(true) * 100;\n"));
}

static void test_common_interface(void) {
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "interface I { fn n(): int; }\n"
            "class B: I { pub fn n(): int { return 2; } }\n"
            "class C: I { pub fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let x: I = c ? new B() : new C(); return x.n(); }\n"
            "return f(true) * 10 + f(false);\n"));
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "interface I { fn n(): int; }\n"
            "class B: I { pub fn n(): int { return 2; } }\n"
            "class C: I { pub fn n(): int { return 3; } }\n"
            "fn g(c: bool): I { return c ? new B() : new C(); }\n"
            "return g(true).n() * 10 + g(false).n();\n"));
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "interface I { fn n(): int; }\n"
            "class B: I { pub fn n(): int { return 2; } }\n"
            "class C: I { pub fn n(): int { return 3; } }\n"
            "fn g(x: I): int { return x.n(); }\n"
            "fn f(c: bool): int { return g(c ? new B() : new C()); }\n"
            "return f(true) * 10 + f(false);\n"));
}

static void test_numbers(void) {
    TEST_ASSERT_EQUAL_INT64(1750, run_int64(
            "fn f(c: bool): float { let x = c ? 1 : 2.5; return x / 2; }\n"
            "return <int>((f(true) + f(false)) * 1000.0);\n"));
    TEST_ASSERT_EQUAL_INT64(1475, run_int64(
            "fn f(n: int): float { var s = 0.0; var i = 0; while (i < n) { s = s + (i % 2 == 0 ? i : 0.5) / 2; i = i + 1; } return s; }\n"
            "return <int>(f(20) * 10.0 + 0.0) + 1000 - 0;\n"));
    TEST_ASSERT_EQUAL_INT64(333666, run_int64(
            "fn f(n: int): int { var s = 0; var i = 0; while (i < n) { let x: int? = i % 3 == 0 ? i : null; if (x != null) { s = s + x; } i = i + 1; } return s; }\n"
            "return f(1000) * 2 + 0 - 0;\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn g(c: bool): bool { let b = c ? true : false; return b; }\n"
            "fn f(c: bool): int { let b = c ? false : true; if (b) { return 1; } return 2; }\n"
            "return (g(true) && !g(false)) ? f(false) * 10 + f(true) : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(1165, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn f(c: bool): float { let x: float? = c ? 3 : null; return h(x) * 10 + h(c ? 5 : null); }\n"
            "return <int>((f(true) + f(false)) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(2508, run_int64(
            "fn h(x: float?): float { if (x != null) { return x / 2; } return 9.0; }\n"
            "fn r(c: bool): float? { return c ? 3 : null; }\n"
            "fn f(c: bool): float { var x: float? = null; x = c ? 7 : null; return h(x); }\n"
            "return <int>((h(r(true)) * 10 + h(r(false))) * 100.0) + <int>((f(true) * 10 + f(false) * 2 + 55) * 1.0);\n"));
    TEST_ASSERT_EQUAL_INT64(60, run_int64(
            "fn g(x: float): float { return x / 2; }\n"
            "fn f(c: bool): float { return g(c ? 1 : 2); }\n"
            "return <int>((f(true) * 10 + f(false)) * 10.0);\n"));
}

static void test_object_target(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(c: bool): int { let x: object = c ? 1 : \"a\"; return x == null ? 0 : (c ? 1 : 2); }\n"
            "return f(true) * 10 + f(false);\n"));
}

static void test_wrong_branches(void) {
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): int { let x = c ? 1 : \"a\"; return 3; }\n"
            "return f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): float { let x: float = c ? 1.5 : \"a\"; return x; }\n"
            "return <int>f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "interface I { fn n(): int; }\n"
            "class B: I { pub fn n(): int { return 2; } }\n"
            "class C: I { pub fn n(): int { return 3; } }\n"
            "fn f(c: bool): int { let x = c ? new B() : new C(); return 1; }\n"
            "return f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "class A { }\n"
            "fn f(c: bool): A? { return c ? \"a\" : 5; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(c: bool): int { let x: int = c ? 1 : null; return x; }\n"
            "return f(true);\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn g(x: int): int { return x; }\n"
            "fn f(c: bool): int { return g(c ? 1 : null); }\n"
            "return f(true);\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_null_branch);
    RUN_TEST(test_common_base_class);
    RUN_TEST(test_common_interface);
    RUN_TEST(test_numbers);
    RUN_TEST(test_object_target);
    RUN_TEST(test_wrong_branches);
    return UNITY_END();
}
