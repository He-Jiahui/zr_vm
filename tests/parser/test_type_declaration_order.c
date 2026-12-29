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

static void test_methods_use_types_that_use_them(void) {
    TEST_ASSERT_EQUAL_INT64(5709, run_int64(
            "struct P { pub var x: int; pub var s: string; pub @constructor(x: int) { this.x = x; this.s = \"pp\"; } pub fn box(): Q { return init Q(this, 3); } pub fn up(q: Q): int { return q.p.x + q.k + this.x; } }\n"
            "struct Q { pub var p: P; pub var k: int; pub @constructor(p: P, k: int) { this.p = p; this.k = k; } pub fn back(): P { var r = this.p; r.x = r.x + this.k; return r; } }\n"
            "var p = init P(4); var q = p.box(); var r = q.back(); q.p.x = 50; return p.up(q) * 100 + r.x + r.s.length;\n"));
    TEST_ASSERT_EQUAL_INT64(67, run_int64(
            "class C { pub var s: S; pub var n: int; pub @constructor(n: int) { this.n = n; this.s = init S(n, \"k\"); } pub fn sum(): int { return this.s.a + this.s.of(this); } }\n"
            "struct S { pub var a: int; pub var t: string; pub @constructor(a: int, t: string) { this.a = a; this.t = t; } pub fn of(c: C): int { return c.n * 10 + c.s.t.length; } }\n"
            "return new C(6).sum();\n"));
    TEST_ASSERT_EQUAL_INT64(92, run_int64(
            "class List<T> { pub var head: Link<T>?; pub var n: int; pub @constructor() { this.head = null; this.n = 0; } pub fn add(v: T): int { var l = new Link<T>(v, this); l.next = this.head; this.head = l; this.n = this.n + 1; return this.n; } }\n"
            "class Link<T> { pub var v: T; pub var next: Link<T>?; pub var owner: List<T>; pub @constructor(v: T, owner: List<T>) { this.v = v; this.owner = owner; this.next = null; } pub fn size(): int { return this.owner.n; } }\n"
            "var l = new List<int>(); l.add(4); l.add(9); var h = l.head; if (h != null) { return h.v * 10 + h.size(); } return 0;\n"));
    TEST_ASSERT_EQUAL_INT64(819, run_int64(
            "struct Box<T> { pub var v: T; pub var n: int; pub @constructor(v: T, n: int) { this.v = v; this.n = n; } pub fn pair(): int { var p = init Two<T>(this.v, this.v); return p.sum() + this.n; } }\n"
            "struct Two<T> { pub var a: T; pub var b: T; pub @constructor(a: T, b: T) { this.a = a; this.b = b; } pub fn sum(): int { return 3; } pub fn box(): Box<T> { return init Box<T>(this.a, 9); } }\n"
            "var b = init Box<int>(4, 5); var t = init Two<string>(\"x\", \"yy\"); var c = t.box(); return b.pair() * 100 + c.v.length * 10 + c.n;\n"));
    TEST_ASSERT_EQUAL_INT64(45, run_int64(
            "class Y { pub var x: X; pub @constructor(x: X) { this.x = x; } pub fn val(): int { return this.x.n * 10; } pub fn other(): X { return new X(5); } }\n"
            "class X { pub var y: Y?; pub var n: int; pub @constructor(n: int) { this.n = n; this.y = null; } }\n"
            "fn g(x: X): int { if (x.y != null) { return x.y.val() + x.y.other().n; } return 1; }\n"
            "var x = new X(4); x.y = new Y(x); return g(x);\n"));
    TEST_ASSERT_EQUAL_INT64(11510, run_int64(
            "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } pub fn wrap(): S { return init S(U.C(new C(this.n + 1)), 2); } }\n"
            "fn f(s: S): int { switch (s.u) { (U.L(n)) { return n + s.k; } (U.S(t)) { return f(t) + s.k; } (U.C(c)) { return c.n * 2 + s.k; } } return 0; }\n"
            "struct S { pub var u: U; pub var k: int; pub @constructor(u: U, k: int) { this.u = u; this.k = k; } }\n"
            "union U { L(n: int); S(s: S); C(c: C); }\n"
            "return f(init S(U.S(init S(U.L(5), 10)), 100)) * 100 + f(new C(3).wrap());\n"));
}

/* The derived classes get their places in the method table after the base class has all of its own. */
static void test_base_classes_make_derived_classes(void) {
    TEST_ASSERT_EQUAL_INT64(7502, run_int64(
            "class Base { pub virtual fn id(): int { return 1; } pub fn make(): Base { return new Derived(5); } pub virtual fn two(): int { return 2; } }\n"
            "class Derived : Base { pub var n: int; pub @constructor(n: int) { this.n = n; } pub override fn id(): int { return this.n * 10; } pub virtual fn own(): int { return 7; } }\n"
            "var b = new Base().make(); return b.id() * 10 + b.two() + new Derived(1).own() * 1000;\n"));
    TEST_ASSERT_EQUAL_INT64(-1188, run_int64(
            "abstract class Node { pub abstract fn eval(): int; pub fn plus(o: Node): Node { return new Add(this, o); } pub virtual fn neg(): Node { return new Neg(this); } }\n"
            "class Num : Node { pub var v: int; pub @constructor(v: int) { this.v = v; } pub override fn eval(): int { return this.v; } }\n"
            "class Add : Node { pub var l: Node; pub var r: Node; pub @constructor(l: Node, r: Node) { this.l = l; this.r = r; } pub override fn eval(): int { return this.l.eval() + this.r.eval(); } }\n"
            "class Neg : Node { pub var x: Node; pub @constructor(x: Node) { this.x = x; } pub override fn eval(): int { return 0 - this.x.eval(); } pub override fn neg(): Node { return this.x; } }\n"
            "var n = new Num(5).plus(new Num(7)).neg(); return n.eval() * 100 + n.neg().eval();\n"));
    TEST_ASSERT_EQUAL_INT64(1211, run_int64(
            "class A { pub virtual fn v(): int { return 1; } pub fn t(b: B): int { return b.v(); } }\n"
            "class B { pub virtual fn v(): int { return 2; } pub fn t(a: A): int { return a.v(); } }\n"
            "class A2 : A { pub override fn v(): int { return 11; } }\n"
            "class B2 : B { pub override fn v(): int { return 12; } }\n"
            "return new A().t(new B2()) * 100 + new B().t(new A2());\n"));
}

static void test_types_use_the_properties_of_each_other(void) {
    TEST_ASSERT_EQUAL_INT64(5571, run_int64(
            "class A {\n"
            "    var n: int;\n"
            "    pub @constructor(n: int) { this.n = n; }\n"
            "    pub fn take(b: B): int { b.w = this.v + 1; return b.w * 10 + b.at.k; }\n"
            "    pub property v: int { get { return this.n; } }\n"
            "}\n"
            "class B {\n"
            "    pub var held: int = 0;\n"
            "    pub fn make(): int { return new A(this.w + 2).v; }\n"
            "    pub property w: int { get { return this.held; } set { this.held = value; } }\n"
            "    pub property at: S { get { return init S(this.w); } }\n"
            "}\n"
            "struct S {\n"
            "    pub var k: int;\n"
            "    pub @constructor(k: int) { this.k = k; }\n"
            "    pub fn other(): int { return new B().at.half; }\n"
            "    pub property half: int { get { return this.k / 2 + 1; } }\n"
            "}\n"
            "var b = new B();\n"
            "var s = init S(6);\n"
            "return new A(4).take(b) * 100 + b.make() * 10 + s.other();\n"));
}

/* The generic struct that a method makes gets its place after the struct of the method. */
static void test_methods_make_generic_structs(void) {
    TEST_ASSERT_EQUAL_INT64(25377, run_int64(
            "struct G<T> { pub var v: T; pub var w: T; pub @constructor(v: T, w: T) { this.v = v; this.w = w; } }\n"
            "struct A { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; }\n"
            " pub fn a(): int { var o = init A(this.x + 1, \"abc\"); var p = o; p.x = 50; return o.x * 100 + p.x + o.s.length; }\n"
            " pub fn b(): int { var g = init G<int>(3, 4); return g.v + g.w; }\n"
            " pub fn c(): int { var o = init A(7, \"z\"); return o.x; } }\n"
            "var a = init A(1, \"q\"); return a.a() * 100 + a.b() * 10 + a.c();\n"));
    TEST_ASSERT_EQUAL_INT64(99, run_int64(
            "struct G<T> { pub var v: T; pub var w: string; pub var u: T; pub @constructor(v: T) { this.v = v; this.w = \"gg\"; this.u = v; } }\n"
            "struct A { pub var x: int; pub @constructor(x: int) { this.x = x; }\n"
            " pub fn a(o: A): A { var p = o; p.x = p.x + 1; return p; }\n"
            " pub fn b(): int { var g = init G<int>(3); var h = init G<A>(init A(6)); return g.v + h.v.x; } }\n"
            "var a = init A(1); var r = a.a(init A(8)); return r.x * 10 + a.b();\n"));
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
    RUN_TEST(test_methods_use_types_that_use_them);
    RUN_TEST(test_base_classes_make_derived_classes);
    RUN_TEST(test_types_use_the_properties_of_each_other);
    RUN_TEST(test_methods_make_generic_structs);
    RUN_TEST(test_static_fields_are_initialized_after_their_variables);
    RUN_TEST(test_structs_cannot_contain_themselves);
    return UNITY_END();
}
