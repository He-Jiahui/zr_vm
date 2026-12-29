#include "unity.h"

#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser.h"

void setUp(void) {}

void tearDown(void) {}

static SZrFunction *compile(SZrState *state, const char *source) {
    TEST_ASSERT_NOT_NULL(state);
    return ZrParser_Source_Compile(
            state, source, strlen(source), ZrCore_String_Create(state, "open_members.zr", strlen("open_members.zr")));
}

static TZrInt64 run_int64(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile(state, source);
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    ZrTests_Runtime_State_Destroy(state);
    return result;
}

static void expect_rejected(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);

    TEST_ASSERT_NULL(compile(state, source));
    ZrTests_Runtime_State_Destroy(state);
}

/* A method can call one that comes later, itself, and an override in a derived class. */
static void test_methods_call_later_methods_and_themselves(void) {
    TEST_ASSERT_EQUAL_INT64(120243, run_int64(
            "class Steps {\n"
            "    pub fn power(n: int): int { if (n < 2) { return 1; } return n * this.power(n - 1); }\n"
            "    pub fn even(n: int): bool { if (n == 0) { return true; } return this.odd(n - 1); }\n"
            "    pub fn odd(n: int): bool { if (n == 0) { return false; } return this.even(n - 1); }\n"
            "}\n"
            "class Shape {\n"
            "    pub virtual fn area(n: int): int { if (n < 1) { return 0; } return this.area(n - 1) + this.unit(); }\n"
            "    pub virtual fn unit(): int { return 1; }\n"
            "}\n"
            "class Wide: Shape { pub override fn unit(): int { return 10; } }\n"
            "var s = new Steps();\n"
            "return s.power(5) * 1000 + (s.even(7) ? 1 : 2) * 100 + new Shape().area(3) + new Wide().area(4);\n"));
}

/* The constructor may come after the method, or the compiler may add it for the field initializers. */
static void test_methods_create_their_own_class(void) {
    TEST_ASSERT_EQUAL_INT64(10408, run_int64(
            "class Node {\n"
            "    pub var v: int;\n"
            "    pub fn chain(n: int): int { if (n == 0) { return this.v; } return new Node(this.v + n).chain(n - 1) + 1; }\n"
            "    pub @constructor(v: int) { this.v = v; }\n"
            "}\n"
            "class Count { pub var n: int = 4; pub fn other(): Count { return new Count(); } }\n"
            "class Late: Count { pub fn twice(): int { return new Late().n + this.other().n; } }\n"
            "return new Node(1).chain(3) * 1000 + new Count().other().n * 100 + new Late().twice();\n"));
}

/* A struct receiver that is not `this` calls a later method as well. */
static void test_struct_methods_create_and_use_their_own_struct(void) {
    TEST_ASSERT_EQUAL_INT64(42103, run_int64(
            "struct Name {\n"
            "    pub var v: int;\n"
            "    pub var text: string;\n"
            "    pub fn pair(): int { var next = init Name(this.v + 1, this.text + \"b\"); return next.size() * 10 + this.size(); }\n"
            "    pub fn down(n: int): int { if (n < 1) { return this.v; } var next = init Name(this.v + n, this.text); return next.down(n - 1) + 1; }\n"
            "    pub fn copy(): Name { return init Name(this.v, this.text + \"c\"); }\n"
            "    pub fn size(): int { return this.v + this.text.length; }\n"
            "    pub @constructor(v: int, text: string) { this.v = v; this.text = text; }\n"
            "}\n"
            "var name = init Name(1, \"a\");\n"
            "var copy = name.copy();\n"
            "return name.pair() * 1000 + name.down(3) * 10 + copy.size();\n"));
}

/* Box<T> and Box<string> are used while Box is still being compiled. */
static void test_generic_class_uses_its_own_instances(void) {
    TEST_ASSERT_EQUAL_INT64(55345, run_int64(
            "class Box<T> {\n"
            "    pub var v: T;\n"
            "    pub fn twice(): T { return this.read(); }\n"
            "    pub fn copy(): Box<T> { return new Box<T>(this.read()); }\n"
            "    pub fn length(o: Box<string>): int { return o.v.length; }\n"
            "    pub fn pick(o: Box<T>, d: T): T { return o.v == d ? this.v : d; }\n"
            "    pub fn read(): T { return this.v; }\n"
            "    pub fn next(): int { return this.length(new Box<string>(\"abcd\")); }\n"
            "    pub @constructor(v: T) { this.v = v; }\n"
            "}\n"
            "var a = new Box<int>(5);\n"
            "var b = new Box<string>(\"xyz\");\n"
            "return a.twice() * 10000 + a.copy().v * 1000 + b.copy().v.length * 100 + a.next() * 10 + a.pick(new Box<int>(2), 2);\n"));
}

/* The accessors are not compiled yet when the methods above them are. */
static void test_methods_use_later_properties(void) {
    TEST_ASSERT_EQUAL_INT64(727, run_int64(
            "class A {\n"
            "    var n: int = 1;\n"
            "    pub fn m(): int { this.v += 4; this.v = this.v * 2; return this.v + this.next; }\n"
            "    pub static fn go(): int { A.s = 5; A.s += 2; return A.s; }\n"
            "    pub property next: int { get { return this.v + A.s; } }\n"
            "    pub property v: int { get { return this.n; } set { this.n = value; } }\n"
            "    pub static var held: int = 1;\n"
            "    pub static property s: int { get { return A.held; } set { A.held = value; } }\n"
            "}\n"
            "return A.go() * 100 + new A().m();\n"));
    TEST_ASSERT_EQUAL_INT64(18710, run_int64(
            "abstract class Shape {\n"
            "    pub fn twice(): int { return this.area * 2; }\n"
            "    pub fn name(): int { return this.id; }\n"
            "    pub abstract property area: int { get; }\n"
            "    pub virtual property id: int { get { return 1; } }\n"
            "}\n"
            "class Square : Shape {\n"
            "    pub fn grow(): int { return this.area + super.id; }\n"
            "    pub override property area: int { get { return 9; } }\n"
            "    pub override property id: int { get { return super.id + 6; } }\n"
            "}\n"
            "var s = new Square();\n"
            "return s.twice() * 1000 + s.name() * 100 + s.grow();\n"));
}

/* The getter's result is copied to another slot, and the constant then goes to the slot of the call. */
static void test_later_getter_results_are_kept_for_the_addition(void) {
    TEST_ASSERT_EQUAL_INT64(123, run_int64(
            "class A {\n"
            "    pub static fn count(): int { A.made = A.made + 1; return A.made; }\n"
            "    pub static var total: int = 0;\n"
            "    pub static property made: int { get { return A.total; } set { A.total = value; } }\n"
            "}\n"
            "return (A.count() * 10 + A.count()) * 10 + A.count();\n"));
}

static void test_structs_and_generic_classes_use_later_properties(void) {
    TEST_ASSERT_EQUAL_INT64(12003, run_int64(
            "struct Point { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } }\n"
            "struct Pair {\n"
            "    pub var at: Point;\n"
            "    pub @constructor(at: Point) { this.at = at; }\n"
            "    pub fn m(): int { this.first = init Point(3, 4); var copy = this.first; copy.x = 50; return this.sum * 10 + copy.x; }\n"
            "    pub property sum: int { get { return this.at.x + this.at.y; } }\n"
            "    pub property first: Point { get { return this.at; } set { this.at = value; } }\n"
            "}\n"
            "var p = init Pair(init Point(1, 1));\n"
            "return p.m() * 100 + p.at.x;\n"));
    TEST_ASSERT_EQUAL_INT64(172, run_int64(
            "struct P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "class A {\n"
            "    var p: P = init P(3);\n"
            "    pub fn m(): int { this.r.x = 8; return this.r.x + this.p.x; }\n"
            "    pub property r: ref P { get { return ref this.p; } }\n"
            "}\n"
            "class G<T> {\n"
            "    var x: T;\n"
            "    pub @constructor(x: T) { this.x = x; }\n"
            "    pub fn m(): T { return this.v; }\n"
            "    pub property v: T { get { return this.x; } }\n"
            "}\n"
            "return new A().m() * 10 + new G<int>(9).m() + new G<string>(\"abc\").m().length;\n"));
}

static void test_calls_of_later_members_are_checked(void) {
    expect_rejected("class C { pub fn f(): int { return this.missing(1); } pub fn g(a: int): int { return a; } }\n"
                    "return new C().f();\n");
    expect_rejected("class C { pub fn f(): int { return this.g(\"a\"); } pub fn g(a: int): int { return a; } }\n"
                    "return new C().f();\n");
    expect_rejected("class C { pub fn f(): C { return new C(\"a\"); } pub var v: int; pub @constructor(v: int) { this.v = v; } }\n"
                    "return new C(1).f().v;\n");
    expect_rejected("struct S { pub fn f(): S { return init S(\"a\"); } pub var v: int; pub @constructor(v: int) { this.v = v; } }\n"
                    "var s = init S(1); return s.f().v;\n");
    expect_rejected("class C { pub fn f(): int { this.v = 1; return 0; } pub property v: int { get { return 1; } } }\n"
                    "return new C().f();\n");
    expect_rejected("class C { pub fn f(): string { let t: string = this.v; return t; } pub property v: int { get { return 1; } } }\n"
                    "return new C().f().length;\n");
    expect_rejected("class C { pub static fn f(): int { return C.v; } pub property v: int { get { return 1; } } }\n"
                    "return C.f();\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_methods_call_later_methods_and_themselves);
    RUN_TEST(test_methods_create_their_own_class);
    RUN_TEST(test_struct_methods_create_and_use_their_own_struct);
    RUN_TEST(test_generic_class_uses_its_own_instances);
    RUN_TEST(test_methods_use_later_properties);
    RUN_TEST(test_later_getter_results_are_kept_for_the_addition);
    RUN_TEST(test_structs_and_generic_classes_use_later_properties);
    RUN_TEST(test_calls_of_later_members_are_checked);
    return UNITY_END();
}
