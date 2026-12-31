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
            state, source, strlen(source),
            ZrCore_String_Create(state, "destructured_types.zr", strlen("destructured_types.zr")));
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

static void test_loops(void) {
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "fn t(): int { let xs = [[1, 2], [3, 4], [5, 6]]; var s = 0; for (let [a, b] in xs) { s = s + a + b; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(54, run_int64(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn t(): int { let ps = [new P(1, 2), new P(3, 4)]; var s = 0; for (let {n, m: k} in ps) { s = s + n * 6 + k * 5; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(73, run_int64(
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "struct R { pub var q: Q; pub var n: int; pub @constructor(q: Q, n: int) { this.q = q; this.n = n; } }\n"
            "fn t(): int { let rs = [init R(init Q(2), 1), init R(init Q(4), 12)]; var s = 0; for (let {q, n} in rs) { s = s + q.a * 10 + n; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn t(): int { let ps = [new P(1, 2), new P(3, 4)]; var s = 0; for (let {n} in ps) { let f = fn(): int => n * 2; s = s + f(); } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(122, run_int64(
            "fn t(): int { let xs = [[1, 2], [3, 4], [5, 6]]; var s = 0; for (let [a, b] in xs) { if (a == 3) { continue; } for (let [c, d] in xs) { if (c > a) { break; } s = s + a * c + b * d; } } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "fn rows(): int[][] { return [[1, 2], [3, 6]]; }\n"
            "fn t(): int { var s = 0; for (var [a, b] in rows()) { a = a + b; s = s + a; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "fn t(): int { let xs = [{a: 1, b: 2}, {a: 3, b: 4}]; var s = 0; for (let {a, b} in xs) { s = s + <int> a + <int> b; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(26, run_int64(
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "struct R { pub var q: Q; pub var n: int; pub @constructor(q: Q, n: int) { this.q = q; this.n = n; } }\n"
            "fn t(): int { let rs = [init R(init Q(2), 1), init R(init Q(4), 3)]; var s = 0; for (var {q, n} in rs) { let add = fn(k: int): void { q.a = q.a + k; }; add(n); s = s + q.a * 2; } for (let {q} in rs) { s = s + q.a; } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "class H { pub var o: Opt<int>; pub var k: int; pub @constructor(o: Opt<int>, k: int) { this.o = o; this.k = k; } }\n"
            "fn t(): int { let hs = [new H(Opt.Some(3), 4), new H(Opt.None, 8)]; var r = 0; for (let {o, k} in hs) { switch (o) { (Some(v)) { r = r + v + k; } () { r = r + k; } } } return r; }\n"
            "return t();\n"));
}

static void test_declarations(void) {
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn f(p: P) { let {n} = p; return n; }\n"
            "fn t(): int { let r: int = f(new P(7, 1)); return r + 1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(28, run_int64(
            "class I { pub var name: string; pub var w: float; pub @constructor(name: string, w: float) { this.name = name; this.w = w; } }\n"
            "fn t(): int { let {name, w} = new I(\"abc\", 2.5); return name.length + <int>(w * 10.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(102, run_int64(
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "struct R { pub var q: Q; pub var n: int; pub @constructor(q: Q, n: int) { this.q = q; this.n = n; } }\n"
            "fn t(): int { let r = init R(init Q(3), 1); var {q} = r; q.a = 99; return r.q.a + q.a; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(34, run_int64(
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { let [p, q] = [init Q(3), init Q(4)]; return p.a * 10 + q.a; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(78, run_int64(
            "fn t(): int { let x = [7, 8]; var r = 0; if (r == 0) { let [x, y] = x; r = x * 10 + y; } return r; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(17, run_int64(
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "struct R { pub var q: Q; pub var n: int; pub @constructor(q: Q, n: int) { this.q = q; this.n = n; } }\n"
            "fn t(): int { var {q, n} = init R(init Q(5), 2); let f = fn(): int => q.a * n; q.a = 8; return f() + 1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(112, run_int64(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "var calls = 0;\n"
            "fn mk(): P { calls = calls + 1; return new P(1, 2); }\n"
            "fn t(): int { let {n, m} = mk(); return n * 10 + m; }\n"
            "let r = t();\n"
            "return calls * 100 + r;\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "class B { pub var v: int?; pub @constructor(v: int?) { this.v = v; } }\n"
            "fn t(): int { let {v} = new B(null); return v == null ? 4 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "class D { pub @constructor() { } pub property d: int { get { return 6; } } }\n"
            "fn t(): int { let {d} = new D(); return d * 7; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn t(): int { let {Red, Blue} = Color; return <int>Blue + <int>Red; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "fn t(): int { let [a, b]: float[] = [1, 2]; return <int>((a / b) * 10.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(34, run_int64(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "let {n, m: k} = new P(3, 4);\n"
            "fn g(): int { return n * 10 + k; }\n"
            "return g();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn get(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn f<T>(b: Box<T>): T { let {v} = b; return v; }\n"
            "fn t(): int { return f<int>(new Box<int>(9)); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "fn f(o: object): int { let {a} = o; return <int> a; }\n"
            "return f({a: 6});\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn t(): int { let {x, y} = {x: 5, y: 2}; return x + y; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "struct V { pub var xs: int[]; pub var s: string; pub @constructor(xs: int[], s: string) { this.xs = xs; this.s = s; } }\n"
            "fn t(): int { let {xs, s} = init V([1, 27], \"abc\"); let [a, b] = xs; return a + b + s.length; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "fn t() { let [a, b] = [1, 2]; return a + b; }\n"
            "let r: int = t();\n"
            "return r;\n"));
}

static void test_errors(void) {
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn t(): int { let {zz} = new P(1, 2); return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn t(): int { var {n} = new P(1, 2); n = \"x\"; return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class P { pub var n: int; pub var m: int; pub @constructor(n: int, m: int) { this.n = n; this.m = m; } }\n"
            "fn t(): int { let {n} = new P(1, 2); n = 3; return n; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn t(): int { var s = 0; for (let [a] in [[1]]) { a = 2; s = s + a; } return s; }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_loops);
    RUN_TEST(test_declarations);
    RUN_TEST(test_errors);
    return UNITY_END();
}
