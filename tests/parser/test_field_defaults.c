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
            state, source, strlen(source), ZrCore_String_Create(state, "field_defaults.zr", strlen("field_defaults.zr")));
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

static void test_struct_fields(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "fn t(): int { let s = init S(); return s.k + s.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(17, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; pub @constructor(k: int) { this.k = k; } }\n"
            "fn t(): int { let s = init S(1); return s.k * 10 + s.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1536, run_int64(
            "struct P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "struct S { pub var f: float = 3; pub var t: string = \"abc\"; pub var b: bool = true; pub var p: P = init P(6); }\n"
            "fn t(): int { let s = init S(); return s.b ? <int>(s.f / 2 * 1000.0) + s.t.length * 10 + s.p.x : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(54, run_int64(
            "struct S { pub let k: int = 5; }\n"
            "readonly struct R { pub var k: int = 4; }\n"
            "fn t(): int { let s = init S(); let r = init R(); return s.k * 10 + r.k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(37, run_int64(
            "struct G<T> { pub var n: int = 3; }\n"
            "struct Box<T> { pub var n: int = 3; pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "fn t(): int { let g = init G<string>(); let b = init Box<int>(4); return g.n * 10 + b.n + b.v; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn t(): int { let s = init S(); return s.k + s.m; }\n"
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(511500, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "fn t(n: int): int { var r = 0; for (var i = 0; i < n; i = i + 1) { var s = init S(); s.k = s.k + i; r = r + s.k + s.m; } return r; }\n"
            "return t(1000);\n"));
    TEST_ASSERT_EQUAL_INT64(65, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "fn t(): int { let a = init S(); var b = a; b.k = 6; return b.k * 10 + a.k; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(53, run_int64(
            "struct S { pub static var n: int = 3; pub var k: int = 5; }\n"
            "return init S().k * 10 + S.n;\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "struct S { pub var k: int = 5; pub fn add(n: int): int { return this.k + n; } }\n"
            "fn t(): int { let s = init S(); return s.add(4); }\n"
            "return t();\n"));
}

static void test_stored_structs(void) {
    TEST_ASSERT_EQUAL_INT64(1212, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "fn t(): int { let xs: S[] = [init S(), init S()]; xs[0].k = 105; return (xs[0].k + xs[0].m) * 10 + xs[1].k + xs[1].m + 80; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(125, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "class C { pub var s: S = init S(); }\n"
            "fn t(): int { let c = new C(); c.s.k = c.s.k + 1; let d = new C(); return (c.s.k + c.s.m) * 10 + d.s.k - 10; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "struct N { pub var s: S; pub var m: int = 7; }\n"
            "fn t(): int { let n = init N(); return n.s.k * 100 + n.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "union U { Some(s: S); None; }\n"
            "fn t(u: U): int { switch (u) { (U.Some(s)) { return s.k + s.m; } () { return 0; } } return -1; }\n"
            "return t(U.Some(init S()));\n"));
    TEST_ASSERT_EQUAL_INT64(43, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "struct N { pub var o: int? = 4; pub var p: S? = null; }\n"
            "fn t(): int { let n = init N(); if (n.p != null) { return 1; } if (n.o != null) { return 43; } return 2; }\n"
            "return t();\n"));
}

static void test_other_initializers(void) {
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = this.k + 1; }\n"
            "return init S().m;\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "fn t(): int { let s = new S(); return s.k + s.m; }\n"
            "return t();\n"));
}

static void test_errors(void) {
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int = \"x\"; }\n"
            "return init S().k;\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int = 5; pub var m: int = 7; }\n"
            "return init S(3).k;\n"));
}

static void test_base_class_fields(void) {
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "class A { pub var k: int = 9; }\n"
            "class B: A { pub var m: int; pub @constructor() { this.m = 1; } }\n"
            "fn t(): int { let b = new B(); return b.k + b.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(921, run_int64(
            "class A { pub var k: int = 9; }\n"
            "class B: A { pub var m: int; pub @constructor() { this.m = this.k - 7; } }\n"
            "class D: B { pub var n: int; pub @constructor(n: int) { this.n = this.m - n; } }\n"
            "fn t(): int { let d = new D(1); return d.k * 100 + d.m * 10 + d.n; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(46, run_int64(
            "class A { pub var k: int = 9; pub @constructor(n: int = 4) { this.k = n; } }\n"
            "class B: A { pub var m: int = 6; pub @constructor(m: int) { } }\n"
            "fn t(): int { let b = new B(1); return b.k * 10 + b.m; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class A { pub var k: int; pub @constructor(n: int) { this.k = n; } }\n"
            "class B: A { pub @constructor() { this.k = 8; } }\n"
            "return new B().k;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_struct_fields);
    RUN_TEST(test_stored_structs);
    RUN_TEST(test_other_initializers);
    RUN_TEST(test_errors);
    RUN_TEST(test_base_class_fields);
    return UNITY_END();
}
