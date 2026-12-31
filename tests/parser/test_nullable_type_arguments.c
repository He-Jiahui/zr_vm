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
            ZrCore_String_Create(state, "nullable_type_arguments.zr", strlen("nullable_type_arguments.zr")));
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

static void test_classes(void) {
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<int?>(null); return b.take() == null ? 1 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(60, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<int?>(null); b.v = 5; let x = b.v; if (x == null) { return 0; } let y: int = x; b.put(null); return b.v == null ? (y + 1) * 10 : 1; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<Box<int?>>(new Box<int?>(null)); return b.v.v == null ? 1 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let a = new Box<int>(4); let b = new Box<int?>(null); b.put(5); let z = b.v; if (z == null) { return 0; } let y: int = z; return a.v + y; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn f(b: Box<int?>): int { let x = b.v; if (x == null) { return 5; } return 0; }\n"
            "return f(new Box<int?>(null));\n"));
    TEST_ASSERT_EQUAL_INT64(31, run_int64(
            "class Pair<A, B> { pub var a: A; pub var b: B; pub @constructor(a: A, b: B) { this.a = a; this.b = b; } }\n"
            "fn t(): int { let p = new Pair<int?, string>(null, \"x\"); let q = new Pair<int, string?>(1, null); return (p.a == null ? 10 : 0) + (q.b == null ? 20 : 0) + q.a; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "class W<T> { pri var _v: T; pub @constructor(v: T) { this._v = v; } pub property p: T { get { return this._v; } set { this._v = value; } } }\n"
            "fn t(): int { let w = new W<int?>(1); w.p = null; return w.p == null ? 3 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let n: int? = null; let b = new Box(n); return b.v == null ? 6 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "class N : Box<int?> { pub @constructor() super(null) { } }\n"
            "fn t(): int { let n = new N(); return n.v == null ? 1 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(13, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<float?>(null); var n = b.v == null ? 10 : 0; b.v = 1.5; let x = b.v; if (x == null) { return 0; } let y = <float> x; return n + <int>(y * 2.0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<bool?>(null); var n = b.v == null ? 10 : 0; b.v = false; return n + (b.v == null ? 1 : 2); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<string?>(null); var n = b.v == null ? 10 : 0; b.v = \"ab\"; return n + (b.v == \"ab\" ? 2 : 1); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "enum Color { Red, Green }\n"
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<Color?>(null); var n = b.v == null ? 10 : 0; b.v = Color.Red; return n + (b.v == Color.Red ? 2 : 1); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "class N<T> { pub var v: T?; pub @constructor(v: T?) { this.v = v; } }\n"
            "fn t(): int { let a = new N<int?>(null); let b = new N<int>(null); return (a.v == null ? 10 : 0) + (b.v == null ? 2 : 0); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { let b = new Box<Q?>(null); var n = b.v == null ? 20 : 0; b.v = init Q(4); let q = b.v; if (q == null) { return 1; } return n + q.a; }\n"
            "return t();\n"));
}

static void test_structs(void) {
    TEST_ASSERT_EQUAL_INT64(12, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "fn t(): int { let s = init S<int?>(null); let r = init S<int?>(0); return (s.take() == null ? 10 : 0) + (r.take() == null ? 1 : 2); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "fn t(): int { var s = init S<int?>(7); var n = 0; if (s.v != null) { n = 20; } s.v = null; if (s.v == null) { n = n + 1; } return n; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { var s = init S<Q?>(null); if (s.v != null) { return 0; } s.v = init Q(2); let q = s.v; if (q == null) { return 1; } return q.a; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(46, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn f(s: S<Q?>): int { let q = s.v; if (q == null) { return 40; } return q.a; }\n"
            "fn t(): int { return f(init S<Q?>(null)) + f(init S<Q?>(init Q(6))); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { var s = init S<Q?>(init Q(3)); let q = s.take(); s.v = null; if (s.take() != null) { return 0; } if (q == null) { return 1; } return q.a * 3; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "struct S<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { var s = init S<Q?>(init Q(3)); let r = s; s.v = init Q(2); let a = r.v; let b = s.v; if (a == null) { return 0; } if (b == null) { return 0; } return a.a + b.a; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(33, run_int64(
            "struct T2 { pub var q: Q?; pub @constructor(q: Q?) { this.q = q; } }\n"
            "struct Q { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn t(): int { var s = init T2(null); if (s.q != null) { return 0; } s.q = init Q(33); let q = s.q; if (q == null) { return 1; } return q.a; }\n"
            "return t();\n"));
}

static void test_functions(void) {
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "fn id<T>(x: T): T { return x; }\n"
            "fn t(): int { let n: int? = null; return id(n) == null ? 3 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "fn id<T>(x: T): T { return x; }\n"
            "fn t(): int { return id<int?>(null) == null ? 4 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(8, run_int64(
            "fn id<T>(x: T): T { return x; }\n"
            "fn t(): int { let n: int? = 0; let m = id(n); return m == null ? 1 : 8; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn ap<T>(f: fn(T) -> T, x: T): T { return f(x); }\n"
            "fn t(): int { return ap<int?>(fn(k: int?): int? => k, null) == null ? 7 : 0; }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn orElse<T>(x: T?, d: T): T { if (x == null) { return d; } return <T> x; }\n"
            "fn t(): int { let n: int? = null; return orElse(n, 7); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "fn f(n: int): int? { return n > 3 ? null : n; }\n"
            "fn t(): int { return (f(9) == null ? 1 : 0) + <int> f(2) + (f(3) == null ? 0 : 3); }\n"
            "return t();\n"));
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn both<T>(a: T, b: T): T { return b; }\n"
            "fn t(): int { let n: int? = null; return (both(n, 5) == null ? 1 : 2) + (both<int?>(5, null) == null ? 5 : 0); }\n"
            "return t();\n"));
}

static void test_others(void) {
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "union Opt<T> { Some(v: T); None; }\n"
            "fn f(o: Opt<int?>): int { switch (o) { (Opt.Some(v)) { return v == null ? 1 : 2; } () { return 5; } } return 6; }\n"
            "return f(Opt<int?>.Some(0)) * 10 + f(Opt<int?>.Some(null));\n"));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "interface I<T> { pub fn take(): T; }\n"
            "class A : I<int?> { pub fn take(): int? { return null; } }\n"
            "fn f(i: I<int?>): int { return i.take() == null ? 1 : 0; }\n"
            "return f(new A());\n"));
}

static void test_errors(void) {
    TEST_ASSERT_FALSE(compiles(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let a: Box<int> = new Box<int?>(null); return a.v; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<int>(null); return b.v; }\n"
            "return t();\n"));
    TEST_ASSERT_FALSE(compiles(
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub fn put(v: T): void { this.v = v; } }\n"
            "fn t(): int { let b = new Box<int?>(\"a\"); return 0; }\n"
            "return t();\n"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_classes);
    RUN_TEST(test_structs);
    RUN_TEST(test_functions);
    RUN_TEST(test_others);
    RUN_TEST(test_errors);
    return UNITY_END();
}
