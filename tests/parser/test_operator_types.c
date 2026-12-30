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
            state, source, strlen(source), ZrCore_String_Create(state, "operator_types.zr", strlen("operator_types.zr")));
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

static void test_nullable_results(void) {
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "struct M { pub var a: int; pub @constructor(a: int) { this.a = a; } pub @add(o: M): M? { if (this.a == o.a) { return null; } return init M(this.a + o.a); } pub fn plus(o: M): M? { if (this.a == o.a) { return null; } return init M(this.a + o.a); } }\n"
            "fn f(): int { let a = init M(1); let b = init M(2); let c = a + b; let d = a + a; return (c == null ? 9 : c.a) * 10 + (d == null ? 1 : 2); }\n"
            "return f();\n"));
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "struct M { pub var a: int; pub @constructor(a: int) { this.a = a; } pub @add(o: M): M? { if (this.a == o.a) { return null; } return init M(this.a + o.a); } pub fn plus(o: M): M? { if (this.a == o.a) { return null; } return init M(this.a + o.a); } }\n"
            "fn f(): int { let a = init M(1); let b = init M(2); let c: M? = a + b; let d: M? = a + a; return (c == null ? 9 : c.a) * 10 + (d == null ? 1 : 2); }\n"
            "return f();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(6.0); let w = v / 2; let z = v / 0; if (w != null && z == null) { return <int>w.x; } return 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(71, run_int64(
            "class K { pub var n: int; pub @constructor(n: int) { this.n = n; } pub @add(o: K): K? { if (o.n == 0) { return null; } return new K(this.n + o.n); } pub @mul(o: float): float { return <float>this.n * o; } pub @sub(o: K?): int { if (o == null) { return this.n; } return this.n - o.n; } pub @neg(): int { return 0 - this.n; } }\n"
            "fn t(): int { let a = new K(3); let b = new K(4); let c = a + b; let d = a + new K(0); return (c == null ? 1 : c.n) * 10 + (d == null ? 1 : 2); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(105, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(3.0); var n = 0; for (var i = 0; i < 4; i = i + 1) { let w = v / i; if (w == null) { n = n + 100; } else { n = n + <int>w.x; } } return n; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(41, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn f(v: V, k: int): V? { return v / k; }\n"
            "fn t(): int { let a = f(init V(8.0), 2); let b = f(init V(8.0), 0); return (a == null ? 1 : <int>a.x) * 10 + (b == null ? 1 : 2); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub @add(o: T): S<T>? { return null; } }\n"
            "fn t(): int { let a = init S<string>(\"x\"); let b = init S<int>(1); return (b + 2 == null) ? 1 : 0; }\n"
            "return t();\n"));
}

static void test_operands_are_converted(void) {
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(3.0); let w = v * 2; return <int>w.x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(3.0); let w = v * 1.5 + v; return <int>(w.x * 2.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "struct Bx<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub @add(o: T): Bx<T>? { return init Bx<T>(o); } }\n"
            "fn t(): int { let b = init Bx<float>(1.5); let c = b + 2; return c == null ? 0 : <int>(c.v * 2.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2121, run_int64(
            "struct S { pub var k: int; pub @constructor(k: int) { this.k = k; } pub @mul(o: i8): int { return this.k * <int>o; } pub @sub(o: float?): int { return o == null ? 1 : 2; } }\n"
            "fn t(): int { let s = init S(7); let x: float? = 1.5; return (s * <i8>3) + (s - null) * 100 + (s - x) * 1000; }\n"
            "return t();\n"));
}

static void test_results_have_the_declared_type(void) {
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(3.0); let w = init V(1.0); let r = v - w; return <int>(r * 2.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(-3, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(3.0); let w = -v; return <int>w.x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "class K { pub var n: int; pub @constructor(n: int) { this.n = n; } pub @add(o: K): K? { if (o.n == 0) { return null; } return new K(this.n + o.n); } pub @mul(o: float): float { return <float>this.n * o; } pub @sub(o: K?): int { if (o == null) { return this.n; } return this.n - o.n; } pub @neg(): int { return 0 - this.n; } }\n"
            "fn t(): int { let a = new K(3); let n = -a; return n + 5; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "struct S { pub var k: int; pub @constructor(k: int) { this.k = k; } pub @add(o: S): string { return \"abc\"; } }\n"
            "fn t(): int { let s = init S(1); return (s + s).length; }\n"
            "return t();\n"));
}

static void test_compound_assignment(void) {
    TEST_ASSERT_EQUAL_INT64(317, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v = init V(8.0); v *= 2; v += init V(1.0); v %= 3; return <int>v.x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(41, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v: V? = init V(8.0); v /= 2; let a = v == null ? 0 : <int>v.x; v /= 0; return a * 10 + (v == null ? 1 : 0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1108, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "class H { pub var v: V; var p: V; pub property q: V { get { return this.p; } set { this.p = value; } } pub @constructor() { this.v = init V(1.0); this.p = init V(2.0); } }\n"
            "fn t(): int { let h = new H(); h.v *= 3; h.q *= 4; h.v += h.q; return <int>h.v.x * 100 + <int>h.q.x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1110, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var xs: V[] = [init V(1.0), init V(2.0)]; xs[1] *= 5; xs[0] += xs[1]; return <int>xs[0].x * 100 + <int>xs[1].x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(71, run_int64(
            "class K { pub var n: int; pub @constructor(n: int) { this.n = n; } pub @add(o: K): K? { if (o.n == 0) { return null; } return new K(this.n + o.n); } pub @mul(o: float): float { return <float>this.n * o; } pub @sub(o: K?): int { if (o == null) { return this.n; } return this.n - o.n; } pub @neg(): int { return 0 - this.n; } }\n"
            "fn t(): int { var k: K? = new K(3); k += new K(4); let a = k == null ? 0 : k.n; k += new K(0); return a * 10 + (k == null ? 1 : 0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "var g = init V(1.0);\n"
            "fn t(): int { g *= 6; let f = fn(): int => { g += init V(1.0); return <int>g.x; }; return f(); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v = init V(2.0); let f = fn(): int => { v *= 6; return <int>v.x; }; return f() + <int>v.x; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn m(v: ref V): void { v *= 6; }\n"
            "fn t(): int { var v = init V(2.0); m(ref v); return <int>v.x; }\n"
            "return t();\n"));
}

static void test_an_operand_that_is_null(void) {
    TEST_ASSERT_EQUAL_INT64(32, run_int64(
            "class K { pub var n: int; pub @constructor(n: int) { this.n = n; } pub @add(o: K): K? { if (o.n == 0) { return null; } return new K(this.n + o.n); } pub @mul(o: float): float { return <float>this.n * o; } pub @sub(o: K?): int { if (o == null) { return this.n; } return this.n - o.n; } pub @neg(): int { return 0 - this.n; } }\n"
            "fn t(): int { let a = new K(3); return (a - null) * 10 + (a - new K(1)); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(250, run_int64(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(6.0); let z = v / 0; var n = 0; try { let w = z + v; n = 1; } catch (e) { n = n + 10; } try { let w = z * 2.0; n = 1; } catch (e) { n = n + 20; } try { let w = z - v; } catch (e) { n = n + 40; } try { let w = -z; } catch (e) { n = n + 80; } try { let w = z / 1; } catch (e) { n = n + 100; } return n; }\n"
            "return t();\n"));
}

static void test_wrong_operands_and_results(void) {
    TEST_ASSERT_FALSE(compiles(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { let v = init V(6.0); let w: V = v / 2; return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v = init V(8.0); v /= 2; return <int>v.x; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v = init V(8.0); v -= v; return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct V { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: V): V { return init V(this.x + o.x); } pub @mul(k: float): V { return init V(this.x * k); } pub @sub(o: V): float { return this.x - o.x; } pub @div(o: int): V? { if (o == 0) { return null; } return init V(this.x / <float>o); } pub @mod(o: int): V { return init V(this.x + <float>o * 100.0); } pub @neg(): V { return init V(0.0 - this.x); } }\n"
            "fn t(): int { var v = init V(8.0); v *= \"a\"; return 1; }\n"
            "return t();\n"));
}

static void test_wrong_declarations(void) {
    TEST_ASSERT_FALSE(compiles(
            "struct U { pub var x: float; pub @constructor(x: float) { this.x = x; } pub @add(o: int): int { return 1; } pub @add(o: U): int { return 2; } }\n"
            "fn t(): int { let u = init U(1.0); return (u + 3) * 10 + (u + u); }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "struct S { pub var k: int; pub @constructor(k: int) { this.k = k; } pub @add(o: string): int { return o.length; } }\n"
            "fn t(): int { let s = init S(7); return s + \"abc\"; }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_nullable_results);
    RUN_TEST(test_operands_are_converted);
    RUN_TEST(test_results_have_the_declared_type);
    RUN_TEST(test_compound_assignment);
    RUN_TEST(test_an_operand_that_is_null);
    RUN_TEST(test_wrong_operands_and_results);
    RUN_TEST(test_wrong_declarations);
    return UNITY_END();
}
