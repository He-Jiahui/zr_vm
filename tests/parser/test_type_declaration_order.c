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
            state, source, strlen(source), ZrCore_String_Create(state, "type_order.zr", strlen("type_order.zr")));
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

static void test_structs_are_stored_in_structs_above_them(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "struct A { pub var b: B; pub var k: int; pub @constructor(b: B, k: int) { this.b = b; this.k = k; } }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "var a = init A(init B(4), 2); return a.b.x * 10 + a.k;\n"));
    TEST_ASSERT_EQUAL_INT64(711, run_int64(
            "struct A { pub var b: B; pub @constructor(b: B) { this.b = b; } }\n"
            "struct B { pub var s: string; pub var c: C; pub @constructor(c: C) { this.s = \"ab\"; this.c = c; } }\n"
            "struct C { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "fn f(a: A): int { return a.b.c.x + a.b.s.length; } var a = init A(init B(init C(5))); var d = a; d.b.c.x = 9; return f(a) * 100 + f(d);\n"));
}

static void test_functions_use_later_types(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(): int { var b = init B(4); return b.x + b.dbl(); }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return f();\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "fn f(b: B): int { return b.x; }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return f(init B(4));\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "var g = fn(n: int): int { var b = init B(n); return b.x; };\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return g(4);\n"));
    TEST_ASSERT_EQUAL_INT64(38, run_int64(
            "fn f(u: U): int { switch (u) { (U.N(v)) { return v; } (U.P(p)) { return p.x; } } return 0; }\n"
            "union U { N(v: int); P(p: B); }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return f(U.N(3)) * 10 + f(U.P(init B(8)));\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn f(): int { var b = new C(4); return b.x + b.dbl(); }\n"
            "class C { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return f();\n"));
}

static void test_types_use_later_types(void) {
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class H { pub fn m(n: int): int { var b = init B(n); return b.dbl(); } }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return new H().m(4);\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "class H { pub static var b: B = init B(9); }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return H.b.x;\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "struct A { pub var g: G<int>; pub @constructor(n: int) { this.g = init G<int>(n); } }\n"
            "struct G<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "var a = init A(6); return a.g.v;\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "interface I { fn m(b: B): int; }\n"
            "class K : I { pub fn m(b: B): int { return b.x; } }\n"
            "struct B { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn dbl(): int { return this.x * 2; } }\n"
            "fn f(i: I): int { return i.m(init B(4)); } return f(new K());\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "class D : C { pub fn m(): int { return this.dbl() + 1; } }\n"
            "class C { pub var x: int; pub @constructor() { this.x = 4; } pub fn dbl(): int { return this.x * 2; } }\n"
            "return new D().m();\n"));
}

/* A union and the struct in its payload use each other. Both orders work. */
static void test_unions_and_structs_use_each_other(void) {
    TEST_ASSERT_EQUAL_INT64(115, run_int64(
            "union U { L(n: int); S(s: S); }\n"
            "struct S { pub var u: U; pub var k: int; pub @constructor(u: U, k: int) { this.u = u; this.k = k; } }\n"
            "fn f(s: S): int { switch (s.u) { (U.L(n)) { return n + s.k; } (U.S(t)) { return f(t) + s.k; } } return 0; }\n"
            "return f(init S(U.S(init S(U.L(5), 10)), 100));\n"));
    TEST_ASSERT_EQUAL_INT64(115, run_int64(
            "struct S { pub var u: U; pub var k: int; pub @constructor(u: U, k: int) { this.u = u; this.k = k; } }\n"
            "union U { L(n: int); S(s: S); }\n"
            "fn f(s: S): int { switch (s.u) { (U.L(n)) { return n + s.k; } (U.S(t)) { return f(t) + s.k; } } return 0; }\n"
            "return f(init S(U.S(init S(U.L(5), 10)), 100));\n"));
}

/* B is not moved above the variable that its static field needs. */
static void test_static_fields_are_initialized_after_their_variables(void) {
    TEST_ASSERT_EQUAL_INT64(13, run_int64(
            "class A { pub var b: B?; pub @constructor() { this.b = null; } }\n"
            "var total = 5;\n"
            "class B { pub static var n: int = total * 2; }\n"
            "var a = new A();\n"
            "return B.n + (a.b == null ? 3 : 0);\n"));
}

static void test_structs_cannot_contain_themselves(void) {
    TEST_ASSERT_FALSE(compiles(
            "struct A { pub var x: int; pub var a: A; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct A { pub var b: B; pub @constructor(b: B) { this.b = b; } }\n"
            "struct B { pub var a: A; pub @constructor(a: A) { this.a = a; } }\n"
            "return 1;\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct A { pub static var zero: A = init A(7); pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "return A.zero.x;\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "struct N { pub var v: int; pub var next: N?; pub @constructor(v: int) { this.v = v; this.next = null; } }\n"
            "var n = init N(3); return n.v;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_structs_are_stored_in_structs_above_them);
    RUN_TEST(test_functions_use_later_types);
    RUN_TEST(test_types_use_later_types);
    RUN_TEST(test_unions_and_structs_use_each_other);
    RUN_TEST(test_static_fields_are_initialized_after_their_variables);
    RUN_TEST(test_structs_cannot_contain_themselves);
    return UNITY_END();
}
