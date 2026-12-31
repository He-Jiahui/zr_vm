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
            state, source, strlen(source), ZrCore_String_Create(state, "enum_values.zr", strlen("enum_values.zr")));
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

static void test_conversions(void) {
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "return <int>Color.Blue;\n"));
    TEST_ASSERT_EQUAL_INT64(57, run_int64(
            "enum Color { Red = 5, Green = 7, Blue }\n"
            "return <int>Color.Red * 10 + <int>Color.Green;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "let c = <Color> 2;\n"
            "return c == Color.Blue ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "enum Color { Red = 5, Green = 7, Blue }\n"
            "return <int>Color.Blue;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "return <int>Color.Blue > <int>Color.Green ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "enum Name: string { A = \"abc\", B = \"de\" }\n"
            "return (<string>Name.A).length;\n"));
    TEST_ASSERT_EQUAL_INT64(150, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn next(c: Color): Color { if (c == Color.Red) { return Color.Green; } if (c == Color.Green) { return Color.Blue; } return Color.Red; }\n"
            "fn t(): int { var c = Color.Red; var s = 0; for (var i = 0; i < 150; i = i + 1) { s = s + <int>c; c = next(c); } return s; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(25, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "let f = <float>Color.Blue;\n"
            "return <int>((f + 0.5) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "let o: object = Color.Blue;\n"
            "let c = <Color> o;\n"
            "return c == Color.Blue ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Flag { None = 0, A = 1, B = 2, AB = 3 }\n"
            "let v = <Flag>(<int>Flag.A + <int>Flag.B);\n"
            "return v == Flag.AB ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "let c = <Color> 7;\n"
            "return c == Color.Red ? 0 : <int>c;\n"));
    TEST_ASSERT_EQUAL_INT64(44, run_int64(
            "enum E { A = 300 }\n"
            "return <int><i8>E.A;\n"));
    TEST_ASSERT_EQUAL_INT64(250, run_int64(
            "enum E: u8 { A = 250 }\n"
            "return <int>E.A;\n"));
}

static void test_values(void) {
    TEST_ASSERT_EQUAL_INT64(-3, run_int64(
            "enum E { A = -3, B }\n"
            "return <int>E.A;\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "enum F { None = 0, A = 1, B = 1 << 1, C = 4, All = A | B | C }\n"
            "return <int>F.All;\n"));
    TEST_ASSERT_EQUAL_INT64(2331, run_int64(
            "enum F { A = 1, B = F.A + 1, C, D = -7 >> 1, E = 100 / 3 % 20 - 12 + A - 2 + (C + 1) }\n"
            "return <int>F.B * 1000 + <int>F.C * 100 + (<int>F.D + 7) * 10 + <int>F.E - 3;\n"));
    TEST_ASSERT_EQUAL_INT64(25, run_int64(
            "enum E: float { A = 1.5, B = 1 }\n"
            "return <int>((<float>E.A + <float>E.B) * 10.0);\n"));
    TEST_ASSERT_EQUAL_INT64(-6, run_int64(
            "enum E { A = ~5 }\n"
            "return <int>E.A;\n"));
    TEST_ASSERT_EQUAL_INT64(23, run_int64(
            "enum E: string { A = \"a\" + \"b\", B = A + \"c\" }\n"
            "return (<string>E.A).length * 10 + (<string>E.B).length;\n"));
    TEST_ASSERT_EQUAL_INT64(111, run_int64(
            "enum E { A = 1, B = 1, C = 2, D = A | C, F = 3 }\n"
            "return (E.A == E.B ? 1 : 0) + (<E> 3 == E.D ? 10 : 0) + (<E> 3 == E.F ? 100 : 0);\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "enum E { A = 1, B = 1 }\n"
            "fn f(e: E): int { switch (e) { (E.B) { return 5; } () { return 2; } } return 0; }\n"
            "return f(<E> 1);\n"));
}

static void test_uses(void) {
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn f(c: Color): int { switch (c) { (Color.Red) { return 1; } (Color.Blue) { return 3; } () { return 9; } } return 0; }\n"
            "return f(Color.Blue) * 10 + f(Color.Red);\n"));
    TEST_ASSERT_EQUAL_INT64(110, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn f(a: Color, b: Color): int { return a == b ? 1 : 0; }\n"
            "return f(Color.Red, Color.Red) * 100 + (Color.Red != Color.Blue ? 10 : 0) + f(Color.Red, Color.Green);\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "var xs: Color[] = [Color.Red, Color.Blue, Color.Blue];\n"
            "var n = 0;\n"
            "for (let x in xs) { if (x == Color.Blue) { n = n + 6; } }\n"
            "return n;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "class C { pub var c: Color = Color.Green; }\n"
            "return new C().c == Color.Green ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "struct S { pub var c: Color; pub var n: int; }\n"
            "fn t(): int { let s = init S(); s.c = Color.Blue; let q = s; return q.c == Color.Blue ? 1 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn f(c: Color?): int { return c == null ? 1 : 0; }\n"
            "return f(null) * 10 + f(Color.Red);\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "fn same<T>(a: T): T { return a; }\n"
            "return same(Color.Blue) == Color.Blue ? 1 : 0;\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "union Opt<T> { Some(v: T); None; }\n"
            "fn t(): int { let o = Opt.Some(Color.Blue); switch (o) { (Opt.Some(v)) { return v == Color.Blue ? 1 : 0; } () { return 5; } } return 6; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "enum Color { Red, Green, Blue }\n"
            "enum Size { Small, Large }\n"
            "class C { pub var c: Color; pub var s: Size; pub @constructor(c: Color, s: Size) { this.c = c; this.s = s; } pub fn f(): int { return <int>this.c + <int>this.s; } }\n"
            "return new C(Color.Green, Size.Large).f();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "enum E { A, B, C }\n"
            "class K { pub var e: E; pub @constructor(e: E) { this.e = e; } pub property n: int { get { return <int>this.e; } } }\n"
            "return new K(E.C).n;\n"));
    TEST_ASSERT_EQUAL_INT64(1002, run_int64(
            "enum E { A, B, C }\n"
            "fn t(): int { let xs = [E.A, E.B, E.C]; var s = 0; for (var i = 0; i < 1002; i = i + 1) { s = s + <int>xs[i % 3]; } return s; }\n"
            "return t();\n"));
}

static void test_errors(void) {
    TEST_ASSERT_FALSE(compiles(
            "enum Color { Red, Green, Blue }\n"
            "fn f(n: int): int { return n; }\n"
            "return f(Color.Blue);\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum Color { Red, Green, Blue }\n"
            "let c: Color = 1;\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum Color { Red, Green, Blue }\n"
            "let c = Color.Purple;\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum E: string { A = 1 }\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum E { A = \"x\" }\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum E { A, B, A }\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum E: u8 { A = 300 }\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "fn f(): int { return 1; }\n"
            "enum E { A = f() }\n"
            "return 0;\n"));
    TEST_ASSERT_FALSE(compiles(
            "enum E { A = 1 / 0 }\n"
            "return 0;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_conversions);
    RUN_TEST(test_values);
    RUN_TEST(test_uses);
    RUN_TEST(test_errors);
    return UNITY_END();
}
