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
            state, source, strlen(source), ZrCore_String_Create(state, "module_values.zr", strlen("module_values.zr")));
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

static TZrBool compiles(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    const TZrBool result = (TZrBool)(compile_source(state, source) != ZR_NULL);

    ZrTests_Runtime_State_Destroy(state);
    return result;
}

static void test_constructors(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let limit = 42;\n"
            "class C { pub var k: int; pub @constructor() { this.k = limit; } }\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "const LIMIT = 42;\n"
            "class C { pub var k: int; pub @constructor() { this.k = LIMIT; } }\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub var k: int = twice(21); }\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn size(n: int): int { return n * 2; }\n"
            "fn size(s: string): int { return s.length; }\n"
            "class C { pub var k: int; pub @constructor(n: int) { this.k = size(n) + size(\"abcd\"); } }\n"
            "return new C(19).k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub var k: int; pub @constructor(n: int) { let f = fn(a: int): int => twice(a) + n; this.k = f(10) + 1; } }\n"
            "return new C(21).k;\n"));
    TEST_ASSERT_EQUAL_INT64(43, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class A { pub var k: int; pub @constructor(k: int) { this.k = k; } }\n"
            "class B: A { pub @constructor(n: int) super(twice(n)) { this.k = this.k + 1; } }\n"
            "return new B(21).k;\n"));
    TEST_ASSERT_EQUAL_INT64(1236, run_int64(
            "fn low(n: int): int { return n + 2; }\n"
            "class A { pub var k: int; pub @constructor(k: int) { this.k = low(k); } }\n"
            "class B: A { pub var m: int; pub @constructor(n: int) super(n) { this.m = low(n) * 3; } }\n"
            "fn t(): int { let b = new B(10); return b.k * 100 + b.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "class N { pub var sum: int; pub @constructor(n: int) { this.sum = n + rest(n - 1); } }\n"
            "fn rest(n: int): int { if (n <= 0) { return 0; } return new N(n).sum; }\n"
            "return new N(5).sum;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let double = fn(n: int): int => n * 2;\n"
            "class C { pub var k: int; pub @constructor(n: int) { this.k = double(n); } }\n"
            "return new C(21).k;\n"));
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "let xs = [1, 2, 3];\n"
            "class C { pub var a: int = xs[1]; pub var b: int = xs[2]; }\n"
            "fn t(): int { let c = new C(); return c.a * 10 + c.b; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "let name = \"abc\";\n"
            "class C { pub var t: string = name; pub @constructor() { this.t = this.t + name + \"d\"; } }\n"
            "return new C().t.length;\n"));
}

static void test_structs(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let limit = 40;\n"
            "struct S { pub var k: int; pub fn f(): int { return this.k + limit; } }\n"
            "fn t(): int { let s = init S(); s.k = 2; return s.f(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "struct S { pub var k: int; pub fn f(): int { return twice(this.k); } }\n"
            "fn t(): int { let s = init S(); s.k = 21; return s.f(); }\n"
            "fn twice(n: int): int { return n * 2; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1003000, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "struct S { pub var k: int; pub @constructor(n: int) { this.k = twice(n); } pub fn add(n: int): int { return this.k + twice(n); } }\n"
            "fn t(n: int): int { var r = 0; for (var i = 0; i < n; i = i + 1) { let s = init S(i); r = r + s.add(1) + twice(0) + 2; } return r; }\n"
            "return t(1000);\n"));
}

static void test_operators_and_properties(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub var k: int; pub @constructor(n: int) { this.k = n; } pub @add(o: C): C { return new C(twice(this.k + o.k)); } }\n"
            "return (new C(1) + new C(20)).k;\n"));
    TEST_ASSERT_EQUAL_INT64(4221, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "let step = 1;\n"
            "class C { pri var v: int = 0; pub property d: int { get { return twice(this.v) + step - 1; } set { this.v = twice(value) + step; } } }\n"
            "fn t(): int { let c = new C(); c.d = 10; return c.d * 100 + 21; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "struct V { pub var k: int; pub @constructor(k: int) { this.k = k; } pub @add(o: V): V { return init V(twice(this.k + o.k)); } }\n"
            "fn t(): int { let a = init V(1); let b = init V(20); let c = a + b; return c.k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class R { pub static var closed: int = 0; pub var k: int = 21; pub @close() { R.closed = twice(this.k); } }\n"
            "fn t(): int { { using r = new R(); } return R.closed; }\n"
            "return t();\n"));
}

static void test_static_and_generic(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub static var one: C = new C(21); pub var k: int; pub @constructor(n: int) { this.k = twice(n); } }\n"
            "return C.one.k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class Box<T> { pub var v: T; pub var k: int; pub @constructor(v: T, k: int) { this.v = v; this.k = twice(k); } }\n"
            "fn t(): int { let b = new Box<string>(\"ab\", 20); return b.k + b.v.length; }\n"
            "return t();\n"));
}

static void test_errors(void) {
    TEST_ASSERT_FALSE(compiles(
            "var count = 42;\n"
            "class C { pub var k: int; pub @constructor() { this.k = count; } }\n"
            "return new C().k;\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct P { pub var k: int; }\n"
            "let p = init P();\n"
            "class C { pub var k: int; pub @constructor() { this.k = p.k; } }\n"
            "return new C().k;\n"));
}

static void test_methods(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let limit = 42;\n"
            "class C { pub fn f(): int { return limit; } }\n"
            "return new C().f();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub static fn f(n: int): int { return twice(n); } }\n"
            "return C.f(21);\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn twice(n: int): int { return n * 2; }\n"
            "class C { pub static var k: int = twice(21); }\n"
            "return C.k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "class C { pub fn f(n: int): int { return twice(n); } }\n"
            "fn twice(n: int): int { return n * 2; }\n"
            "return new C().f(21);\n"));
}

static void test_signatures_and_order(void) {
    TEST_ASSERT_FALSE(compiles(
            "class C { pub var k: int; pub @constructor() { this.k = late; } }\n"
            "let late = 42;\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn mk(): int { return new C(21).k; }\n"
            "let base = 0;\n"
            "fn twice(n: int): int { return n * 2 + base; }\n"
            "class C { pub var k: int; pub @constructor(n: int) { this.k = twice(n); } }\n"
            "return mk();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let xs = [1, 2, 3];\n"
            "struct S { pub var k: int; pub fn f(): int { var s = 0; for (let x in xs) { s = s + x; } return s * this.k; } }\n"
            "fn t(): int { let s = init S(); s.k = 7; return s.f(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn first<T>(a: T, b: T): T { return a; }\n"
            "class C { pub var k: int; pub @constructor() { this.k = first(42, 1); } }\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn sum(a: int, b: int = 20, ...rest: int[]): int { return a + b + rest.length; }\n"
            "struct S { pub var k: int; pub @constructor() { this.k = sum(20) + sum(0, 1, 2); } }\n"
            "fn t(): int { return init S().k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn bump(n: ref int): int { n = n + 1; return n; }\n"
            "class C { pub var k: int; pub @constructor() { var x = 20; bump(ref x); this.k = x * 2; } }\n"
            "return new C().k;\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn make(n: int): P { return init P(n); }\n"
            "struct P { pub var k: int; pub @constructor(k: int) { this.k = k; } }\n"
            "class C { pub var p: P; pub @constructor() { this.p = make(42); } }\n"
            "fn t(): int { let c = new C(); return c.p.k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "let base = 40;\n"
            "class C { pub static fn make(): int { return new C().k; } pub var k: int; pub @constructor() { this.k = base + 2; } }\n"
            "return C.make();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn mk(): int { return new C(21).f(); }\n"
            "let base = 0;\n"
            "fn twice(n: int): int { return n * 2 + base; }\n"
            "class C { pub var k: int; pub @constructor(n: int) { this.k = n; } pub fn f(): int { return twice(this.k); } }\n"
            "return mk();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "fn mk(): int { let s = init S(20); return s.g(); }\n"
            "fn half(n: int): int { return n / 2; }\n"
            "struct S { pub var k: int = half(8); pub @constructor(n: int) { this.k = this.k + n; } pub fn g(): int { return this.k + half(36); } }\n"
            "fn t(): int { return mk(); }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_constructors);
    RUN_TEST(test_structs);
    RUN_TEST(test_operators_and_properties);
    RUN_TEST(test_static_and_generic);
    RUN_TEST(test_errors);
    RUN_TEST(test_methods);
    RUN_TEST(test_signatures_and_order);
    return UNITY_END();
}
