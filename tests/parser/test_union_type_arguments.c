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
            state, source, strlen(source), ZrCore_String_Create(state, "union_type_arguments.zr", strlen("union_type_arguments.zr")));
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

static void test_declared_target(void) {
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(): int { let o: Opt<int> = Opt.Some(5); return val(o); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn t(): int { let o: Opt<float> = Opt.Some(3); switch (o) { (Opt.Some(v)) { return <int>(v * 2.5); } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "class C { pub var o: Opt<int> = Opt.None; pub fn put(n: int): int { this.o = Opt.Some(n); return 1; } }\n"
            "fn t(): int { let c = new C(); let a = val(c.o); c.put(6); return a * 100 + val(c.o); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(): int { var o: Opt<int> = Opt.None; let a = val(o); o = Opt.Some(8); return a * 10 + val(o); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(): int { let o: Opt<Opt<int>> = Opt.Some(Opt.Some(23)); switch (o) { (Opt.Some(i)) { return val(i); } () { return 0; } } return -1; }\n"
            "return t();\n"));
}

static void test_returned(void) {
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn mk(n: int): Opt<int> { if (n == 0) { return Opt.None; } return Opt.Some(n); }\n"
            "return val(mk(0)) * 10 + val(mk(4));\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn mk(s: string): Opt<string> { return Opt.Some(s); }\n"
            "fn t(): int { let o = mk(\"abc\"); switch (o) { (Opt.Some(v)) { return v.length; } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn mk(n: int): Opt<int> { return Opt.Some(n); }\n"
            "fn t(): int { let o = mk(7); switch (o) { (Opt.Some(v)) { return v * 3; } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn first<T>(xs: T[]): Opt<T> { if (xs.length == 0) { return Opt.None; } return Opt.Some(xs[0]); }\n"
            "fn t(): int { switch (first([4, 5])) { (Opt.Some(v)) { return v * 3; } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(375, run_int64(
            "union Res<T, E> { Ok(value: T); Err(error: E); }\n"
            "fn half(n: int): Res<int, string> { if (n % 2 == 0) { return Res.Ok(n / 2); } return Res.Err(\"odd\"); }\n"
            "fn g(n: int): int { switch (half(n)) { (Res.Ok(v)) { return v; } (Res.Err(e)) { return e.length; } } return -1; }\n"
            "return g(74) * 10 + g(9) + 2;\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn wrap<T>(v: T): Opt<T> { return Opt<T>.Some(v); }\n"
            "return val(wrap(4));\n"));
    TEST_ASSERT_EQUAL_INT64(205, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn wrap<T>(v: T): Opt<T> { return Opt.Some(v); }\n"
            "fn s(): int { switch (wrap(\"ab\")) { (Opt.Some(v)) { return v.length; } () { return 0; } } return -1; }\n"
            "fn f(): int { let o = wrap(2.5); switch (o) { (Opt.Some(v)) { return <int>(v * 2); } () { return 0; } } return -1; }\n"
            "return s() * 100 + f();\n"));
    TEST_ASSERT_EQUAL_INT64(73, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "struct P { pub var k: int; }\n"
            "fn mk(k: int): P { let p = init P(); p.k = k; return p; }\n"
            "fn wrap<T>(v: T, c: bool): Opt<T> { return c ? Opt.Some(v) : Opt.None; }\n"
            "fn f(c: bool): int { let o = wrap(mk(7), c); switch (o) { (Opt.Some(p)) { return p.k; } () { return 3; } } return -1; }\n"
            "return f(true) * 10 + f(false);\n"));
}

static void test_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(40, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "return val(Opt.Some(3)) * 10 + val(Opt.None);\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn f(o: Opt<int>): int { return 1; }\n"
            "fn f(o: Opt<string>): int { return 2; }\n"
            "return f(Opt.Some(3)) * 10 + f(Opt.Some(\"a\"));\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(o: Opt<int>): int { return val(o); }\n"
            "return t(Opt.Some(7)) + t(Opt.None);\n"));
}

static void test_inferred_from_payload(void) {
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn t(): int { let o = Opt.Some(5); switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(41, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(c: bool): int { let o = c ? Opt.Some(3) : Opt.None; return val(o); }\n"
            "return t(true) * 10 + (t(false) == 0 ? 1 : 0);\n"));
}

static void test_conditional_and_array(void) {
    TEST_ASSERT_EQUAL_INT64(20, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(c: bool): int { let o: Opt<int> = c ? Opt.Some(1) : Opt.None; return val(o); }\n"
            "return t(true) * 10 + t(false);\n"));
    TEST_ASSERT_EQUAL_INT64(204, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(): int { let xs: Opt<int>[] = [Opt.Some(1), Opt.None, Opt.Some(3)]; return val(xs[0]) * 100 + val(xs[1]) * 10 + val(xs[2]); }\n"
            "return t();\n"));
}

static void test_struct_payload_and_generic_class(void) {
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "union Shape<T> { Box { w: T; h: T; } Empty; }\n"
            "fn t(): int { let s: Shape<float> = Shape.Box { w: 3, h: 2.5 }; switch (s) { (Shape.Box { w: w, h: h }) { return <int>(w / 2 * h * 2.5); } () { return 0; } } return -1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "class Box<T> { pub var o: Opt<T>; pub @constructor(v: T) { this.o = Opt.Some(v); } pub fn pick(d: T): T { switch (this.o) { (Opt.Some(v)) { return v; } () { return d; } } return d; } pub fn clear(): int { this.o = Opt.None; return 0; } }\n"
            "fn t(): int { let b = new Box<int>(1); let x = b.pick(5); b.clear(); return x * 10 + b.pick(5); }\n"
            "return t();\n"));
}

static void test_explicit_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(60, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn t(): int { let o: Opt<int> = Opt<int>.Some(5); return val(o) * 10 + val(Opt<int>.None); }\n"
            "return t();\n"));
}

static void test_wrong_payload(void) {
    TEST_ASSERT_FALSE(compiles(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn t(): int { let o: Opt<int> = Opt.Some(\"x\"); return 1; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn val(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v + 1; } () { return 0; } } return -1; }\n"
            "fn mk(): Opt<int> { return Opt.Some(\"a\"); }\n"
            "return val(mk());\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_declared_target);
    RUN_TEST(test_returned);
    RUN_TEST(test_arguments);
    RUN_TEST(test_inferred_from_payload);
    RUN_TEST(test_conditional_and_array);
    RUN_TEST(test_struct_payload_and_generic_class);
    RUN_TEST(test_explicit_arguments);
    RUN_TEST(test_wrong_payload);
    return UNITY_END();
}
