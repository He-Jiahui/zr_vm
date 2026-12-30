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
            state, source, strlen(source), ZrCore_String_Create(state, "constrained_members.zr", strlen("constrained_members.zr")));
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

static void test_members_of_a_base_class(void) {
    TEST_ASSERT_EQUAL_INT64(4142, run_int64(
            "class Animal { pub var legs: int = 4; pub virtual fn sound(): int { return 1; } }\n"
            "class Dog: Animal { pub override fn sound(): int { return 2; } }\n"
            "fn f<T>(x: T): int where T: Animal { return x.legs * 10 + x.sound(); }\n"
            "return f(new Dog()) + f(new Animal()) * 100;\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<T>(x: T): T where T: Animal { x.legs = x.legs + 1; return x; }\n"
            "return f(new Animal()).legs;\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<T>(xs: T[]): int where T: Animal { var s = 0; for (var i = 0; i < xs.length; i = i + 1) { s = s + xs[i].legs; } return s; }\n"
            "return f([new Animal(), new Animal()]);\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "fn g(a: Animal): int { return a.legs; }\n"
            "fn f<T>(x: T): int where T: Animal { let a: Animal = x; return g(x) + a.legs; }\n"
            "return f(new Animal());\n"));
    TEST_ASSERT_EQUAL_INT64(73, run_int64(
            "class Animal { pub property p: int { get { return 7; } } pub @add(o: int): int { return o + 1; } }\n"
            "fn f<T>(x: T): int where T: Animal { return x.p * 10 + (x + 2); }\n"
            "return f(new Animal());\n"));
    TEST_ASSERT_EQUAL_INT64(28, run_int64(
            "class A { pub var xs: int[] = [1, 2, 3]; pub var name: string = \"ab\"; }\n"
            "fn f<T>(x: T): int where T: A { var s = 0; for (var v in x.xs) { s = s + v; } x.xs[1] = 20; return s + x.xs[1] + x.name.length; }\n"
            "return f(new A());\n"));
    TEST_ASSERT_EQUAL_INT64(11, run_int64(
            "class A { pub var f: fn(int) -> int = fn(a: int): int => a + 1; pub fn m<U>(u: U): U { return u; } }\n"
            "fn g<T>(x: T): int where T: A { return x.f(4) + x.m(6); }\n"
            "return g(new A());\n"));
}

static void test_members_of_interfaces(void) {
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "interface I { fn n(a: int): int; }\n"
            "class C: I { pub fn n(a: int): int { return a * 2; } }\n"
            "fn f<T>(x: T): int where T: I { return x.n(4); }\n"
            "return f(new C());\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "interface I { fn n(a: int): int; }\n"
            "class S: I { pub var k: int = 5; pub fn n(a: int): int { return a + this.k; } }\n"
            "fn t(): int { let s = new S(); return f(s); }\n"
            "fn f<T>(x: T): int where T: I { return x.n(4); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "interface I { fn n(): int; }\n"
            "interface J { fn m(): int; }\n"
            "class C: I, J { pub fn n(): int { return 1; } pub fn m(): int { return 2; } }\n"
            "fn f<T>(x: T): int where T: I, J { return x.n() * 10 + x.m(); }\n"
            "return f(new C());\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "interface I { fn a(): int; }\n"
            "interface J: I { fn b(): int; }\n"
            "class C: J { pub fn a(): int { return 1; } pub fn b(): int { return 2; } }\n"
            "fn f<T>(x: T): int where T: J { return x.a() * 10 + x.b(); }\n"
            "return f(new C());\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "interface I { pub property p: int { get; set; } }\n"
            "class C: I { pri var q: int = 0; pub property p: int { get { return this.q; } set { this.q = value; } } }\n"
            "fn f<T>(x: T): int where T: I { x.p = 5; x.p += 2; return x.p; }\n"
            "return f(new C());\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "let builtin = import(\"zr.builtin\");\n"
            "fn f<T>(a: T): int where T: builtin.IArrayLike<int> { return a.length + a[1]; }\n"
            "return f([5, 6, 7]);\n"));
}

static void test_constraints_of_a_native_module(void) {
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "let builtin = import(\"zr.builtin\");\n"
            "fn f<T>(a: T): int where T: builtin.IArrayLike<int> { return 1; }\n"
            "return f([5, 6, 7]);\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "let builtin = import(\"zr.builtin\");\n"
            "class K: builtin.IHashable { pub fn hashCode(): int { return 7; } }\n"
            "fn f<T>(a: T): int where T: builtin.IHashable { return a.hashCode(); }\n"
            "return f(new K());\n"));
}

static void test_constraints_with_type_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "interface I<K> { fn val(): K; }\n"
            "class C: I<int> { pub fn val(): int { return 6; } }\n"
            "fn f<T>(x: T): int where T: I<int> { return x.val() + 1; }\n"
            "return f(new C());\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "interface I<K> { fn val(): K; }\n"
            "class C: I<int> { pub fn val(): int { return 6; } }\n"
            "fn f<T, K>(x: T, k: K): K where T: I<K> { return x.val(); }\n"
            "return f(new C(), 3);\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "interface I<K> { fn cmp(o: K): int; }\n"
            "class N: I<N> { pub var k: int; pub @constructor(k: int) { this.k = k; } pub fn cmp(o: N): int { return this.k - o.k; } }\n"
            "fn big<T>(a: T, b: T): T where T: I<T> { return a.cmp(b) > 0 ? a : b; }\n"
            "fn t(): int { return big(new N(3), new N(8)).k; }\n"
            "return t();\n"));
}

static void test_generic_types_and_methods(void) {
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "class Box<T> where T: Animal { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn legs(): int { return this.v.legs; } }\n"
            "return new Box<Animal>(new Animal()).legs();\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "class Zoo<T> where T: Animal { pub var xs: T[]; pub @constructor(xs: T[]) { this.xs = xs; } pub fn total(): int { var s = 0; for (var x in this.xs) { s = s + x.legs; } return s; } }\n"
            "return new Zoo<Animal>([new Animal(), new Animal()]).total();\n"));
    TEST_ASSERT_EQUAL_INT64(45, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "class C { pub fn n<T>(x: T): int where T: Animal { return x.legs; } pub fn m<T>(x: T): fn() -> int where T: Animal { return fn(): int => x.legs + 1; } }\n"
            "fn t(): int { let c = new C(); let g = c.m(new Animal()); return c.n(new Animal()) * 10 + g(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "class A { pub var k: int = 1; }\n"
            "class B: A { }\n"
            "fn mk<T>(x: T): fn(T) -> int where T: A { return fn(y: T): int => y.k + x.k; }\n"
            "fn t(): int { let g = mk(new B()); return g(new B()); }\n"
            "return t();\n"));
}

static void test_parameters_constrained_by_other_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(94, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "class Cat: Animal { pub var lives: int = 9; }\n"
            "fn f<T>(x: T): T where T: Animal { return x; }\n"
            "fn g<U>(x: U): int where U: Cat { return f(x).lives * 10 + f(x).legs; }\n"
            "return g(new Cat());\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<U, T>(x: T, u: U): int where U: Animal where T: U { return x.legs + u.legs; }\n"
            "return f(new Animal(), new Animal());\n"));
}

static void test_nullable_and_reference_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<T>(x: T?): int where T: Animal { if (x != null) { return x.legs; } return 0; }\n"
            "return f<Animal>(null) * 10 + f<Animal>(new Animal());\n"));
    TEST_ASSERT_EQUAL_INT64(147, run_int64(
            "class Animal { pub var legs: int = 4; pub fn twice(): int { return this.legs * 2; } }\n"
            "fn g<T>(x: ref T): int where T: Animal { x.legs = 7; return x.twice(); }\n"
            "fn t(): int { var a = new Animal(); return g(ref a) * 10 + a.legs; }\n"
            "return t();\n"));
}

static void test_defaults_overloads_and_other_values(void) {
    TEST_ASSERT_EQUAL_INT64(17, run_int64(
            "class A { pub virtual fn n(a: int, b: int = 5): int { return a + b; } }\n"
            "class B: A { pub override fn n(a: int, b: int = 5): int { return a * b; } }\n"
            "fn f<T>(x: T): int where T: A { return x.n(3) + x.n(b: 2, a: 1); }\n"
            "return f(new B());\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "class A { }\n"
            "class B: A { }\n"
            "fn k(x: A): int { return 1; }\n"
            "fn k(x: string): int { return 2; }\n"
            "fn f<T>(x: T): int where T: A { return k(x); }\n"
            "return f(new B());\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "class Animal { pub var legs: int = 4; pub var next: Animal? = null; }\n"
            "fn big<T>(a: T, b: T): T where T: Animal { return a.legs > b.legs ? a : b; }\n"
            "fn t(): int { let a = new Animal(); let b = new Animal(); b.legs = 6; return big(a, b).legs; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "class A { pub var k: int = 1; }\n"
            "fn f<T>(x: T): int where T: A { let xs: T[] = [x, x]; let a: A = xs[0]; xs[1].k = 6; return a.k; }\n"
            "return f(new A());\n"));
}

static void test_constraint_declared_further_down(void) {
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "fn f<T>(x: T): int where T: Late { return x.k; }\n"
            "class Late { pub var k: int = 9; }\n"
            "return f(new Late());\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "class T2 { pub var k: int = 3; }\n"
            "fn f<T>(x: T): int where T: T2 { return x.k; }\n"
            "fn g<T>(x: T): T { return x; }\n"
            "return f(new T2()) + g(4);\n"));
}

static void test_unknown_members(void) {
    TEST_ASSERT_FALSE(compiles(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<T>(x: T): int where T: Animal { return x.wings; }\n"
            "return f(new Animal());\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f<T>(x: T): int { return x.legs; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "interface I { fn n(): int; }\n"
            "class C: I { pub fn n(): int { return 1; } }\n"
            "fn f<T>(x: T): int where T: I { return x.zz(); }\n"
            "return f(new C());\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f<T>(x: T): int where T: class { return x.legs; }\n"
            "return 1;\n"));
    TEST_ASSERT_FALSE(compiles(
            "class C<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn n(): int { return this.v.legs; } }\n"
            "return 1;\n"));
}

static void test_private_members_and_wrong_arguments(void) {
    TEST_ASSERT_FALSE(compiles(
            "class Animal { pri var legs: int = 4; }\n"
            "fn f<T>(x: T): int where T: Animal { return x.legs; }\n"
            "return f(new Animal());\n"));
    TEST_ASSERT_FALSE(compiles(
            "class Animal { pub var legs: int = 4; }\n"
            "fn f<T>(x: T): int where T: Animal { return x.legs; }\n"
            "return f(5);\n"));
    TEST_ASSERT_FALSE(compiles(
            "class A { pub var k: int = 1; }\n"
            "fn f<T>(x: T): int where T: A { return x.k; }\n"
            "fn g<T>(x: T): int { return f(x); }\n"
            "return 1;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_members_of_a_base_class);
    RUN_TEST(test_members_of_interfaces);
    RUN_TEST(test_constraints_of_a_native_module);
    RUN_TEST(test_constraints_with_type_arguments);
    RUN_TEST(test_generic_types_and_methods);
    RUN_TEST(test_parameters_constrained_by_other_parameters);
    RUN_TEST(test_nullable_and_reference_parameters);
    RUN_TEST(test_defaults_overloads_and_other_values);
    RUN_TEST(test_constraint_declared_further_down);
    RUN_TEST(test_unknown_members);
    RUN_TEST(test_private_members_and_wrong_arguments);
    return UNITY_END();
}
