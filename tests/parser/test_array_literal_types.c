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
            state, source, strlen(source), ZrCore_String_Create(state, "array_literal.zr", strlen("array_literal.zr")));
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

#define ANIMALS                                                                                                        \
    "class Animal { pub var n: int; pub @constructor(n: int) { this.n = n; }\n"                                        \
    "  pub virtual fn sound(): int { return this.n; } }\n"                                                             \
    "class Dog: Animal { pub @constructor(n: int) super(n) { } pub override fn sound(): int { return this.n * 10; } }\n" \
    "class Cat: Animal { pub @constructor(n: int) super(n) { } pub override fn sound(): int { return this.n * 100; } }\n" \
    "fn total(a: Animal[]): int { var s = 0; for (var i = 0; i < a.length; i = i + 1) { s = s + a[i].sound(); } return s; }\n"

static void test_elements_of_derived_classes(void) {
    TEST_ASSERT_EQUAL_INT64(210, run_int64(ANIMALS "var a: Animal[] = [new Dog(1), new Cat(2)]; return total(a);\n"));
    TEST_ASSERT_EQUAL_INT64(210, run_int64(ANIMALS "return total([new Dog(1), new Cat(2)]);\n"));
    TEST_ASSERT_EQUAL_INT64(34, run_int64(ANIMALS "fn make(): Animal[] { return [new Dog(3), new Animal(4)]; }\n"
                                                  "return total(make());\n"));
    /* The variable keeps its declared type. */
    TEST_ASSERT_EQUAL_INT64(104, run_int64(ANIMALS "fn f(): int { var a: Animal[] = []; a = [new Dog(1), new Cat(1)];\n"
                                                   "  a[0] = new Animal(4); return total(a); }\n"
                                                   "return f();\n"));
    TEST_ASSERT_EQUAL_INT64(43, run_int64(
            "interface Named { fn id(): int; }\n"
            "class A: Named { pub fn id(): int { return 3; } }\n"
            "class B: Named { pub fn id(): int { return 40; } }\n"
            "var a: Named[] = [new A(), new B()]; return a[0].id() + a[1].id();\n"));
}

static void test_empty_arrays(void) {
    TEST_ASSERT_EQUAL_INT64(7, run_int64(ANIMALS "return total([]) + 7;\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "struct P { pub var x: int; }\n"
            "fn count(a: P[]): int { return a.length; }\n"
            "var a: P[] = []; var b: int[] = []; return count(a) + count([]) + b.length + 3;\n"));
}

static void test_nested_arrays(void) {
    TEST_ASSERT_EQUAL_INT64(23, run_int64("var a: int[][] = [[1, 2], [3]]; return a[0][1] * 10 + a[1][0];\n"));
    TEST_ASSERT_EQUAL_INT64(11, run_int64(
            "var a: float[][] = [[1, 2], [3]]; return <int>(a[0][1] * 2.5 + a[1][0] * 2.0);\n"));
}

static void test_numbers_are_converted(void) {
    TEST_ASSERT_EQUAL_INT64(3, run_int64("var a: u8[] = [1, 2]; return a[0] + a[1];\n"));
    TEST_ASSERT_EQUAL_INT64(202, run_int64("var u: u8 = 200; var a: int[] = [u, 2]; return a[0] + a[1];\n"));
    TEST_ASSERT_EQUAL_INT64(11, run_int64(
            "var x = 2; var a = [x, 1.5, 3]; return <int>(a[0] * 1.5 + a[1] * 2.0 + a[2]) + x;\n"));
    TEST_ASSERT_EQUAL_INT64(120, run_int64("class C { pub fn f(a: float[]): int { return 1; } pub fn f(a: int[]): int { return 2; } }\n"
                                           "var c = new C(); return c.f([1.5]) * 100 + c.f([1, 2]) * 10;\n"));
}

static void test_numbers_are_converted_in_fields_and_payloads(void) {
    TEST_ASSERT_EQUAL_INT64(8, run_int64("union W { F(a: u8, b: float); N(); }\n"
                                         "fn f(w: W): int { switch (w) { (W.F(a, b)) { return a + <int>(b * 2.5); } () { return 0; } } }\n"
                                         "return f(W.F(3, 2));\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64("union Opt<T> { Some(v: T); None(); }\n"
                                         "fn f(o: Opt<float>): int { switch (o) { (Opt.Some(v)) { return <int>(v * 2.5); } () { return 0; } } }\n"
                                         "return f(Opt<float>.Some(3));\n"));
    TEST_ASSERT_EQUAL_INT64(15, run_int64("class C { pub var u: u8 = 3; pub var x: float; pub static var q: float = 2;\n"
                                          "  pub @constructor(x: float) { this.x = x; } }\n"
                                          "var c = new C(3); return c.u + <int>(C.q * 2.5) + <int>(c.x * 2.5);\n"));
}

static void test_wrong_elements(void) {
    TEST_ASSERT_FALSE(compiles(ANIMALS "var a: Dog[] = [new Dog(1), new Cat(2)]; return 0;\n"));
    TEST_ASSERT_FALSE(compiles(ANIMALS "var a: Animal[] = [new Dog(1), 5]; return 0;\n"));
    TEST_ASSERT_FALSE(compiles(ANIMALS "fn make(): Dog[] { return [new Cat(3)]; } return make().length;\n"));
    TEST_ASSERT_FALSE(compiles("var a: int[] = [1, 2.5]; return 0;\n"));
    TEST_ASSERT_FALSE(compiles("var a: float[2] = [1, 2, 3]; return 0;\n"));
    TEST_ASSERT_FALSE(compiles("union Opt<T> { Some(v: T); None(); }\nvar o = Opt<int>.Some(\"x\"); return 0;\n"));
    TEST_ASSERT_FALSE(compiles("class C { pub var x: int = \"x\"; }\nreturn 0;\n"));
}

/* Both names refer to one array, so the element types must be the same. */
static void test_array_variables_keep_their_element_type(void) {
    TEST_ASSERT_FALSE(compiles(ANIMALS "var d: Dog[] = [new Dog(1)]; var a: Animal[] = d; return 0;\n"));
    TEST_ASSERT_FALSE(compiles(ANIMALS "var d = [new Dog(1)]; var a: Animal[] = d; return 0;\n"));
    TEST_ASSERT_FALSE(compiles("var a = [1, 2]; var b: float[] = a; return 0;\n"));
    TEST_ASSERT_FALSE(compiles("var a: int[] = [1, 2]; var b: u8[] = a; return 0;\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_elements_of_derived_classes);
    RUN_TEST(test_empty_arrays);
    RUN_TEST(test_nested_arrays);
    RUN_TEST(test_numbers_are_converted);
    RUN_TEST(test_numbers_are_converted_in_fields_and_payloads);
    RUN_TEST(test_wrong_elements);
    RUN_TEST(test_array_variables_keep_their_element_type);
    return UNITY_END();
}
