#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_parser.h"

void setUp(void) {}

void tearDown(void) {}

/* A block for the stack never grows in place, and the old block is overwritten, so a stale address shows. */
static TZrPtr moving_stack_allocator(TZrPtr userData, TZrPtr pointer, TZrSize originalSize, TZrSize newSize, TZrInt64 flag) {
    TZrPtr moved;

    if (flag != ZR_MEMORY_NATIVE_TYPE_STACK || pointer == ZR_NULL) {
        return ZrTests_Runtime_Allocator_Default(userData, pointer, originalSize, newSize, flag);
    }
    moved = newSize > 0u ? malloc(newSize) : ZR_NULL;
    if (moved != ZR_NULL) {
        memcpy(moved, pointer, originalSize < newSize ? originalSize : newSize);
    } else if (newSize > 0u) {
        return ZR_NULL;
    }
    memset(pointer, 0xDB, originalSize);
    free(pointer);
    return moved;
}

/* With freeSlots, the stack ends that many slots above its top, so it grows and moves while the program runs. */
static TZrInt64 run_int64(const char *source, TZrSize freeSlots) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrVmLibContainer_Register(state->global));
    function = ZrParser_Source_Compile(
            state, source, strlen(source), ZrCore_String_Create(state, "struct_slots.zr", strlen("struct_slots.zr")));
    TEST_ASSERT_NOT_NULL(function);
    if (freeSlots != 0u) {
        state->global->upstreamAllocator = moving_stack_allocator;
        TEST_ASSERT_TRUE(ZrCore_Stack_GrowTo(state, 1024u, ZR_FALSE));
        state->stackTail.valuePointer = state->stackTop.valuePointer + freeSlots;
    }
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    ZrTests_Runtime_State_Destroy(state);
    return result;
}

/* The temporaries of a call that makes a struct do not use the slots of the arguments after it. */
static void test_struct_arguments_keep_their_values(void) {
    TEST_ASSERT_EQUAL_INT64(12305555314, run_int64(
            "struct One { pub var x: int; pub @constructor(x: int) { this.x = x; } pub fn times(k: int): int { return this.x * k; } }\n"
            "struct Four { pub var a: bool; pub var b: int; pub var c: int; pub var d: string;\n"
            "    pub @constructor(a: bool, b: int, c: int, d: string) { this.a = a; this.b = b; this.c = c; this.d = d; } }\n"
            "fn four(b: int): Four { return init Four(true, b, 1, \"a\"); }\n"
            "fn mix(a: One, b: One, c: Four): int { return a.x * 100 + b.x * 10 + c.b; }\n"
            "fn mixed(a: int, b: Four, c: One, d: Four): int { return a * 1000 + b.b * 100 + c.x * 10 + d.b; }\n"
            "fn arguments(): int {\n"
            "    var m = init One(5); var one = init One(1); var two = init One(2); var b = four(3); var b2 = init Four(true, 4, 9, \"y\");\n"
            "    return mix(one, two, b) * 100000000 + mix(init One(m.times(1)), init One(m.times(1)), four(m.times(1))) * 10000 +\n"
            "           mixed(m.times(1), b, one, b2);\n"
            "}\n"
            "return arguments();\n",
            0u));
}

/* The struct in the first field has no type layout of its own. The string after it is still copied and marked. */
static void test_nested_plain_struct_before_a_string(void) {
    TEST_ASSERT_EQUAL_INT64(78, run_int64(
            "struct Tag { pub var at: int; pub var on: bool; pub @constructor(at: int, on: bool) { this.at = at; this.on = on; } }\n"
            "struct Item { pub var tag: Tag; pub var name: string; pub @constructor(tag: Tag, name: string) { this.tag = tag; this.name = name; } }\n"
            "fn fill(k: int): int { var n = 0; for (var i = 0; i < 20000; i = i + 1) { var s = \"x\" + <string> (i + k); n = n + s.length; } return n; }\n"
            "fn f(k: int): int { var item = init Item(init Tag(k, true), \"item\" + <string> k); var copy = item; fill(k); return copy.name == \"item\" + <string> k && item.name == copy.name ? copy.tag.at : -100; }\n"
            "return f(7) * 10 + f(8);\n",
            0u));
}

/* The constant with the class name keeps its index when slots are renumbered. */
static void test_new_after_an_early_return_makes_its_own_class(void) {
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "class Base { pub var v: int; pub @constructor(v: int, s: string) { this.v = 7; } }\n"
            "class Derived: Base { pub @constructor(v: int, s: string) super(v, s) { } }\n"
            "fn no(): bool { return false; }\n"
            "fn make(v: int): Base { if (no()) { return new Base(1, \"a\"); } v = 5; return new Derived((true ? v : v), \"\"); }\n"
            "return make(3).v;\n",
            0u));
}

/* The first instruction that needs more stack than any before it moves the stack. The programs therefore make their
 * objects first, and then use them in a deeper call. */
static void expect_with_any_free_stack(TZrInt64 expected, const char *source) {
    for (TZrSize freeSlots = 1u; freeSlots < 256u; freeSlots++) {
        char message[64];
        snprintf(message, sizeof(message), "free slots: %u", (unsigned)freeSlots);
        TEST_ASSERT_EQUAL_INT64_MESSAGE(expected, run_int64(source, freeSlots), message);
    }
}

/* The string and its length share a slot. */
static void test_member_results_when_the_stack_moves(void) {
    expect_with_any_free_stack(
            9003,
            "fn body(s: string): int { var a = 9; return a * 1000 + s.length; }\n"
            "fn deeper(k: int, s: string): int { if (k == 0) { return body(s); } return deeper(k - 1, s); }\n"
            "return deeper(3, \"abc\");\n");
}

/* The call copies the list to its window, which can be what moves the stack. */
static void test_native_method_calls_when_the_stack_moves(void) {
    expect_with_any_free_stack(
            2007,
            "let container = import(\"zr.container\");\n"
            "fn body(list: container.Array<int>, v: int): int { list.add(v); list.add(v); return list.length * 1000 + v; }\n"
            "fn deeper(k: int, list: container.Array<int>): int { if (k == 0) { return body(list, 7); } return deeper(k - 1, list); }\n"
            "return deeper(3, new container.Array<int>());\n");
}

static void test_script_accessors_when_the_stack_moves(void) {
    expect_with_any_free_stack(
            1409016044,
            "fn dive(k: int): int { if (k == 0) { return 0; } return dive(k - 1) + 1; }\n"
            "class Node {\n"
            "    pub var v: int = 0; pub var go: fn(int) -> int;\n"
            "    pub @constructor(v: int, go: fn(int) -> int) { this.v = v; this.go = go; }\n"
            "    pub property depth: int { get { var go: fn(int) -> int = this.go; return <int> go(this.v); } set { var go: fn(int) -> int = this.go; this.v = <int> go(value); } }\n"
            "    pub property self: Node { get { var go: fn(int) -> int = this.go; go(this.v); return this; } }\n"
            "}\n"
            "fn read(): int { var a = 14; var n = new Node(90, dive); return a * 1000 + n.self.depth; }\n"
            "fn write(): int { var a = 16; var n = new Node(1, dive); n.self.depth = 44; return a * 1000 + n.self.self.v; }\n"
            "return read() * 100000 + write();\n");
}

/* Constructors are optimised twice, so the second run meets the paired slot resets of the first. */
static void test_constants_are_loaded_again_after_a_paired_reset(void) {
    TEST_ASSERT_EQUAL_INT64(76135, run_int64(
            "struct Pair { pub var a: float; pub var b: int; pub @constructor(a: float, b: int) { this.a = a; this.b = b; } }\n"
            "class Folded {\n"
            "    pub var pair: Pair; pub var again: float;\n"
            "    pub @constructor(n: int) { this.pair = init Pair(1.0, n); this.again = (1.0 * 1.0); }\n"
            "}\n"
            "class Words {\n"
            "    pub var pair: Pair; pub var again: float; pub var last: float;\n"
            "    pub @constructor(n: int) { this.pair = init Pair(2.5, n); this.again = (2.5 * 1.0); this.pair = init Pair(2.5, n + 1); this.last = (2.5 * 1.0); }\n"
            "    pub fn sum(): float { return this.pair.a + this.again + this.last; }\n"
            "}\n"
            "fn total(): int {\n"
            "    var folded = new Folded(3); var words = new Words(4);\n"
            "    var sum = folded.pair.a + folded.again * 10.0 + words.sum() * 100.0;\n"
            "    return <int> sum * 100 + folded.pair.b * 10 + words.pair.b;\n"
            "}\n"
            "return total();\n", 0u));
}

/* The methods of a generic struct are compiled once, so all its instances share one layout. */
static void test_generic_structs_hold_any_type(void) {
    TEST_ASSERT_EQUAL_INT64(7297080791, run_int64(
            "struct Pair<A, B> {\n"
            "    pub var a: A; pub var b: B; pub @constructor(a: A, b: B) { this.a = a; this.b = b; }\n"
            "    pub fn first(): A { return this.a; }\n"
            "    pub fn second(): B { return this.b; }\n"
            "    pub fn change(a: A): int { this.a = a; return 1; }\n"
            "}\n"
            "struct Counted<T> {\n"
            "    pub var v: T; pub var n: int; pub @constructor(v: T, n: int) { this.v = v; this.n = n; }\n"
            "    pub fn take(): T { return this.v; }\n"
            "    pub fn put(v: T): int { this.v = v; this.n = this.n + 1; return this.n; }\n"
            "    pub fn again(v: T): int { this.put(v); return this.put(this.take()); }\n"
            "}\n"
            "struct Point { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } pub fn sum(): int { return this.x * 10 + this.y; } }\n"
            "struct Nest<T> {\n"
            "    pub var p: Pair<T, T>; pub var q: Pair<int, int>; pub @constructor(p: Pair<T, T>, x: T) { this.p = p; this.p = init Pair<T, T>(x, p.b); var k = init Pair<int, int>(3, 4); this.q = k; }\n"
            "    pub fn far(): T { return this.p.a; }\n"
            "}\n"
            "fn wrap<T>(x: T): Counted<T> { return init Counted<T>(x, 3); }\n"
            "fn types(): int {\n"
            "    var p = init Pair<int, string>(4, \"ab\"); var q = init Pair<string, int>(\"abc\", 6); var f = init Pair<float, bool>(1.5, true);\n"
            "    f.change(2.5); var t = 0; if (f.second()) { t = <int> (f.first() * 2.0); }\n"
            "    return p.first() * 10000 + p.second().length * 1000 + q.first().length * 100 + q.second() * 10 + t;\n"
            "}\n"
            "fn copies(): int {\n"
            "    var a = init Counted<int>(5, 1); a.put(7); var b = a; b.again(9); var w = wrap<int>(8);\n"
            "    return a.v * 10000 + a.n * 1000 + b.v * 100 + b.n * 10 + w.take() - w.n;\n"
            "}\n"
            "fn structs(): int {\n"
            "    var a = init Counted<Point>(init Point(3, 4), 1); var p = a.take(); p.x = 9; var b = a; b.v.x = 6; b.v = init Point(b.v.x, 5);\n"
            "    return a.take().sum() * 10000 + p.sum() * 100 + b.take().sum();\n"
            "}\n"
            "fn nested(): int {\n"
            "    var n = init Nest<string>(init Pair<string, string>(\"a\", \"bcd\"), \"xy\"); var m = init Nest<int>(init Pair<int, int>(1, 2), 7);\n"
            "    return n.far().length * 10000 + n.p.b.length * 1000 + m.far() * 100 + m.p.b * 10 + m.q.a + m.q.b;\n"
            "}\n"
            "fn loop(): int {\n"
            "    var total = 0;\n"
            "    for (var i = 0; i < 200; i = i + 1) { var s = init Counted<string>(\"s\" + i, i); s.again(\"t\" + i); total = total + s.take().length + s.n; }\n"
            "    return total;\n"
            "}\n"
            "return types() + copies() * 100000 + structs() * 7 + nested() * 3 + loop();\n", 0u));
}

/* The slot of the constant 2.0 also receives the struct that same() returns. */
static void test_reused_slots_do_not_pass_an_old_struct(void) {
    TEST_ASSERT_EQUAL_INT64(36, run_int64(
            "fn g0(p0: int, p1: int, p2: float): int { return <int> (p2 * p2) + p1; }\n"
            "fn same<T>(x: T): T { return x; }\n"
            "struct S0 { pub var f1: bool; pub var f2: string; pub var f3: int; pub var f4: string; pub @constructor(p0: bool, p1: string, p2: int, p3: string) { this.f1 = p0; this.f2 = p1; this.f3 = p2; this.f4 = p3; } }\n"
            "class C0 { pub var a: int; pub @constructor(p0: int, p1: string) { this.a = p0; } }\n"
            "fn g2(s: string): int {\n"
            "    var t = 0;\n"
            "    for (var k = 0; k < 2; k = k + 1) {\n"
            "        var v = init S0(true, \"x\", 5, s);\n"
            "        for (var j = 0; j < 2; j = j + 1) { var c = new C0(s.length, v.f2); var i = g0(j, v.f3, 2.0); same<S0>(v); t = t + i; }\n"
            "    }\n"
            "    return t;\n"
            "}\n"
            "return g2(\"ab\");\n", 0u));
}

/* A nested call must not put its struct arguments into the slots of the outer call. */
static void test_nested_calls_keep_later_struct_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(630896, run_int64(
            "struct S { pub var a: int; pub var s: string; pub @constructor(a: int, s: string) { this.a = a; this.s = s; } }\n"
            "struct T { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } }\n"
            "fn f(a: int, b: int): int { return a * 10 + b; }\n"
            "fn m(k: int, p: S): int { return p.a + k; }\n"
            "fn m0(p: S): int { return p.a; }\n"
            "fn n(p: T): int { return p.y; }\n"
            "fn n1(p: T, k: int): int { return p.y + k; }\n"
            "fn g(p: S, k: int, q: T): S { return init S(p.a + q.y + k, p.s); }\n"
            "fn gt(p: S, q: T): T { return init T(p.a, q.y); }\n"
            "fn w(p: S, q: T, k: int): int { return p.a * 10 + q.y + k; }\n"
            "struct N { pub var a: int; pub var k: int; pub var y: int; pub @constructor(p: S, k: int, q: T) { this.a = p.a; this.k = k; this.y = q.y; } pub fn sum(): int { return this.a * 100 + this.k * 10 + this.y; } }\n"
            "class Z { pub static fn g(p: S, k: int, q: T): S { return init S(p.a + q.y + k, p.s); } }\n"
            "class C { pub var k: int; pub @constructor(p: S, k: int, q: T) { this.k = p.a * 100 + k * 10 + q.y; } }\n"
            "class D: C { pub @constructor(s: S, t: T) super(Z.g(s, 1, t), 2, t) { } }\n"
            "class H { pub fn m(p: S, k: int, q: T): int { return p.a * 100 + k * 10 + q.y; } pub static fn z(p: S, k: int, q: T): int { return p.a * 100 + k * 10 + q.y; } pub fn d(p: S, k: int, q: T, e: int = 3): int { return p.a * 100 + k * 10 + q.y + e; } }\n"
            "fn h1(s: S, t: T): int { var c = init N(g(s, 1, t), 2, t); return c.sum(); }\n"
            "fn h2(s: S, t: T): int { var c = init N(g(init S(1, \"ab\"), 1, init T(1, 4)), 2, init T(1, 4)); return c.sum(); }\n"
            "fn h3(s: S, t: T): int { var c = new C(g(s, 1, t), 2, t); return c.k; }\n"
            "fn h4(s: S, t: T): int { var c = new C(g(g(s, 1, t), 1, t), 2, gt(s, t)); return c.k; }\n"
            "fn h5(s: S, t: T): int { var h = new H(); return h.m(g(s, 1, t), 2, t) + H.z(g(s, 1, t), 2, t) * 1000 + h.d(g(s, 1, t), 2, t); }\n"
            "fn h6(s: S, t: T): int { var c = new D(s, t); return c.k; }\n"
            "fn h7(s: S, t: T): int { var l = fn(p: S, k: int, q: T): int => { return p.a * 100 + k * 10 + q.y; }; return l(g(s, 1, t), 2, t); }\n"
            "fn h8(s: S, t: T): int { var c = new C(g(s, 1, t).a > 3 ? g(s, 2, t) : s, m(m(1, s), s), gt(g(s, 1, t), t)); return c.k; }\n"
            "fn h9(s: S, t: T): int { var h = new H(); return h.d(q: t, k: m0(g(s, 1, t)), p: g(s, 1, t)); }\n"
            "fn run(): int { var s = init S(1, \"ab\"); var t = init T(3, 4); return h1(s, t) + h2(s, t) + h3(s, t) + h4(s, t) + h5(s, t) + h6(s, t) + h7(s, t) + h8(s, t) + h9(s, t); }\n"
            "return run();\n", 0u));
}

static void test_methods_change_struct_fields(void) {
    TEST_ASSERT_EQUAL_INT64(179664, run_int64(
            "struct P { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn add(k: int): int { this.x = this.x + k; this.s = this.s + \"z\"; return this.x * 100 + this.s.length; } pub fn peek(): int { return this.x * 100 + this.s.length; } pub fn copy(): P { return init P(this.x + 1, this.s); } }\n"
            "struct W { pub var n: int; pub var p: P; pub var q: P; pub @constructor(n: int, p: P) { this.n = n; this.p = p; this.q = p; } pub fn both(k: int): int { this.p.add(k); return this.q.add(k + 1); } pub fn see(): int { return this.p.peek() + this.q.peek(); } }\n"
            "class B { pub var w: W; pub static var st: P = init P(1, \"s\"); pub @constructor(w: W) { this.w = w; } pub fn go(k: int): int { return this.w.p.add(k); } pub fn all(k: int): int { return this.w.both(k); } }\n"
            "class D: B { pub @constructor(w: W) super(w) { } pub fn up(k: int): int { this.w.q.add(k); return this.w.q.peek(); } }\n"
            "struct G<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "struct V { pub var w: W; pub var k: int; pub @constructor(w: W) { this.w = w; this.k = 0; } pub fn put(k: int): int { this.k = k; return 1; } pub fn both(): int { this.w.p.add(this.put(4)); return this.k * 1000 + this.w.p.x; } }\n"
            "fn newW(): W { return init W(1, init P(2, \"ab\")); }\n"
            "fn same(b: B): B { return b; }\n"
            "fn bump(w: ref W): int { return w.p.add(4); }\n"
            "fn change(b: B): int { b.w.n = 50; b.w.q.x = 9; return 1; }\n"
            "fn f1(): int { var w = init W(1, init P(2, \"ab\")); var r = w.p.add(4); return r + w.p.peek() + w.q.peek(); }\n"
            "fn f2(): int { var w = init W(1, init P(2, \"ab\")); w.both(3); return w.p.peek() * 10 + w.q.peek() + w.see(); }\n"
            "fn f3(): int { var w = init W(1, init P(2, \"ab\")); return bump(ref w) + w.p.peek(); }\n"
            "fn f4(b: B): int { b.go(3); b.all(1); return b.w.p.peek() * 10 + b.w.q.peek(); }\n"
            "fn f5(): int { var d = new D(newW()); var r = d.up(5); d.w.q.add(1); return r * 10 + d.w.q.peek(); }\n"
            "fn f6(b: B): int { return same(b).w.p.add(4) * 10 + b.w.p.peek(); }\n"
            "fn f7(): int { B.st.add(4); return B.st.peek(); }\n"
            "fn f8(): int { var w = init W(1, init P(2, \"ab\")); for (var i = 0; i < 50; i = i + 1) { w.p.add(i); w.q.add(w.n); } return w.p.peek() + w.q.peek(); }\n"
            "fn f9(b: B): int { b.w.p.add(change(b)); return b.w.n * 100 + b.w.q.x * 10 + b.w.p.x; }\n"
            "fn g1(): int { var v = init V(newW()); v.w.p.add(v.w.q.add(1)); return v.w.q.peek() * 10 + v.both(); }\n"
            "fn g2(): int { var g = init G<P>(init P(2, \"ab\")); g.v.add(4); return g.v.peek(); }\n"
            "fn g3(): int { var w = init W(1, init P(2, \"ab\")); w.p = init P(5, \"abcd\"); var v = w; v.p.add(1); var c = w.p.copy(); c.add(1); return w.p.peek() + v.p.peek() * 10 + c.peek(); }\n"
            "fn g4(b: B): int { var f = fn(k: int): int => { return b.w.p.add(k); }; f(3); f(1); return b.w.p.peek(); }\n"
            "fn run(): int { return f1() + f2() + f3() + f4(new B(newW())) + f5() + f6(new B(newW())) + f7() + f8() + f9(new B(newW())) + g1() + g2() + g3() + g4(new B(newW())); }\n"
            "return run();\n", 0u));
}

static void test_const_methods_view_their_struct(void) {
    TEST_ASSERT_EQUAL_INT64(433542, run_int64(
            "struct Z { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub const fn a(): int { return this.x + this.s.length; } pub const fn b(k: int): int { return this.a() * 10 + k; } pub const fn c(k: int): int { var r = this.b(k); return r + this.b(this.a()); } pub const fn next(): Z { return init Z(this.x + 1, this.s); } pub fn grow(k: int): int { this.x = this.x + k; return this.b(k); } }\n"
            "readonly struct R { pub var v: int; pub @constructor(v: int) { this.v = v; } pub fn show(k: int): int { return this.v + k; } }\n"
            "struct E { pub var a: int; pub var b: int; pub @constructor(a: int, b: int) { this.a = a; this.b = b; } pub const fn sum(): int { return this.a + this.b; } }\n"
            "struct U { pub var a: string; pub var b: int; pub var c: int; pub @constructor(a: string, b: int, c: int) { this.a = a; this.b = b; this.c = c; } pub const fn sum(): int { return this.a.length + this.b * 10 + this.c; } }\n"
            "struct S { pub var z: Z; pub var n: int; pub @constructor(z: Z) { this.z = z; this.n = 1; } pub const fn t(): int { return this.z.a() + this.z.next().b(this.n); } }\n"
            "class K { pub var z: Z; pub @constructor(z: Z) { this.z = z; } pub const fn part(): Z { return this.z; } pub const fn see(): int { return this.z.b(1) + this.part().a(); } }\n"
            "fn mk(k: int): Z { return init Z(k, \"ab\"); }\n"
            "fn f(z: Z): int { return z.x; }\n"
            "fn e(x: E): int { return x.b; }\n"
            "fn u(x: U): int { return x.c; }\n"
            "fn h(s: string): int { return s.length; }\n"
            "fn far(n: int): int { var z = mk(n); if (n == 0) { return z.a(); } return far(n - 1) + z.a(); }\n"
            "fn pick(y: U, z: Z, k: int): int { if (k == 0) { return y.sum(); } if (k == 1) { return z.a(); } if (k == 2) { return u(y); } return f(z); }\n"
            "fn t1(): int { var z = init Z(2, \"ab\"); return z.a(); }\n"
            "fn t2(): int { var z = mk(3); return z.c(1) * 1000 + z.grow(5); }\n"
            "fn t3(): int { return mk(3).next().next().c(1) + mk(1).a() + mk(2).b(mk(3).a()); }\n"
            "fn t4(): int { var t = 0; for (var i = 0; i < 100; i = i + 1) { t = t + mk(i).next().b(i); } return t; }\n"
            "fn t5(): int { var k = new K(mk(5)); return k.see() * 1000 + k.part().next().b(2) + k.z.c(3); }\n"
            "fn t6(): int { var s = init S(mk(2)); return s.t() * 100 + s.z.next().a(); }\n"
            "fn t7(): int { var r = init R(5); return r.show(2) * 10 + r.show(r.show(1)); }\n"
            "fn t8(): int { var z = mk(2); var x = init E(3, 4); var y = init U(\"abc\", 5, 6); var r = 0; var i = 0; while (i < 3) { r = r + z.a(); r = r + f(z); r = r + x.sum(); r = r + e(x); r = r + y.sum(); r = r + u(y); r = r + h(\"abc\"); i = i + 1; } return r; }\n"
            "fn t9(): int { var y = init U(\"abc\", 5, 6); var z = mk(2); return pick(y, z, 0) * 1000 + pick(y, z, 1) * 100 + pick(y, z, 2) * 10 + pick(y, z, 3); }\n"
            "fn run(): int { return t1() + t2() + t3() + t4() + t5() + t6() + t7() + t8() + t9() + far(500); }\n"
            "return run();\n", 0u));
}

static void test_generic_struct_views_and_changed_parameters(void) {
    TEST_ASSERT_EQUAL_INT64(35096, run_int64(
            "struct D<T, U> { pub var a: T; pub var k: int; pub var b: U; pub @constructor(a: T, b: U) { this.a = a; this.k = 1; this.b = b; } pub const fn left(): T { return this.a; } pub const fn right(): U { return this.b; } pub const fn far(): U { return this.right(); } pub fn put(a: T, b: U): int { this.a = a; this.b = b; this.k = this.k + 1; return this.k; } }\n"
            "struct S { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub const fn sum(): int { return this.x + this.s.length; } pub const fn twice(): int { return this.later() * 2; } pub const fn later(): int { return this.sum(); } }\n"
            "class Q { pub var n: int; pub var f: D<string, bool>; pub @constructor(n: int, s: string) { this.n = n; this.f = init D<string, bool>(s, true); } pub fn m(k: int): int { return this.n + k; } }\n"
            "class O { pub var p: S; pub var d: D<int, string>; pub @constructor() { this.p = init S(3, \"ab\"); this.d = init D<int, string>(4, \"abc\"); } pub const fn t(): int { return this.p.sum() * 100 + this.d.left() * 10 + this.d.far().length; } }\n"
            "fn deep(n: int): int { if (n < 1) { return 0; } return 1 + deep(n - 1); }\n"
            "fn mk(): D<D<int, D<string, bool>>, D<int, D<string, bool>>> { return init D<D<int, D<string, bool>>, D<int, D<string, bool>>>(init D<int, D<string, bool>>(1, init D<string, bool>(\"a\", false)), init D<int, D<string, bool>>(2, init D<string, bool>(\"b\", true))); }\n"
            "fn t1(): int { var o = new O(); return o.t() * 10 + o.p.twice(); }\n"
            "fn t2(): int { var d = init D<S, int>(init S(1, \"a\"), 5); var e = init D<D<int, int>, int>(init D<int, int>(1, 2), 5); return d.left().sum() * 1000 + d.right() * 100 + e.left().right() * 10 + e.far(); }\n"
            "fn t3(p: D<string, float>): int { var i = 0; while (i < 2) { i = i + 1; if (i == 1) { continue; } var w: D<string, float> = p; i = i + w.left().length; } var u: D<string, float> = p; var b = new Q(p.k, u.left()); return i * 100 + b.m(3) * 10 + b.f.left().length; }\n"
            "fn t4(p: S): int { var q = 1; for (var i = 0; i < 2; i = i + 1) { var w: S = p; w.x = 9; q = q + ((q >= q) ? w.sum() : i); } var o = new Q(q, \"x\"); return q + o.m(p.sum()); }\n"
            "fn t5(x: int, s: string): int { var u: D<string, S> = init D<string, S>(\"bc\", init S(x, s)); var v: D<Q, S> = init D<Q, S>(new Q(x, s), init S(u.k, s)); return v.far().sum() * 100 + v.left().m(1); }\n"
            "fn g1(p: D<D<int, D<string, bool>>, D<int, D<string, bool>>>): int { try { var q = new Q(p.b.put(3, p.b.right()), \"\"); deep(3); var t = 0; for (var i = 0; i < 5; i = i + 1) { t = t + deep(p.b.put(p.k, q.f)); } p.k = t; } catch (e) { return -1; } return p.k * 10 + p.b.k; }\n"
            "fn g2(p: D<D<int, D<string, bool>>, D<int, D<string, bool>>>): D<D<int, D<string, bool>>, D<int, D<string, bool>>> { p.b.put(5, init D<string, bool>(\"c\", true)); deep(2); p.b.put(6, p.b.right()); return p; }\n"
            "fn t6(): int { var d = mk(); var r = g1(d); return r * 100 + d.b.k * 10 + d.b.a; }\n"
            "fn t7(): int { var d = mk(); var e = g2(d); e.b.put(1, e.b.right()); return e.b.k * 100 + d.b.k * 10 + g2(e).b.k; }\n"
            "fn run(): int { return t1() + t2() + t3(init D<string, float>(\"abc\", 1.0)) + t4(init S(3, \"abc\")) + t5(3, \"abc\") + t6() + t7(); }\n"
            "return run();\n", 0u));
}

static void test_struct_arguments_after_a_string(void) {
    TEST_ASSERT_EQUAL_INT64(51209, run_int64(
            "struct D { pub var a: int; pub var k: int; pub var b: string; pub @constructor(a: int, b: string) { this.a = a; this.k = 1; this.b = b; } pub const fn left(): int { return this.a; } pub fn plain(): int { return this.a; } }\n"
            "struct E { pub var s: string; pub @constructor(s: string) { this.s = s; } }\n"
            "struct T3 { pub var x: float; pub var y: string; pub var z: int; pub @constructor(z: int) { this.x = 1.5; this.y = \"yy\"; this.z = z; } }\n"
            "struct W { pub var d: D; pub var e: E; pub var t: T3; pub @constructor(d: D, e: E, t: T3) { this.d = d; this.e = e; this.t = t; } }\n"
            "class A { pub var w: W; pub @constructor(w: W) { this.w = w; } pub virtual fn m(s: string, p: D, q: E, r: T3): int { return p.a * 100 + q.s.length * 10 + r.z; } pub fn n(s: string): int { return this.m(s, this.w.d, this.w.e, this.w.t); } }\n"
            "class B: A { pub @constructor(w: W) super(w) { } pub override fn m(s: string, p: D, q: E, r: T3): int { return super.m(s, p, q, r) + 1; } }\n"
            "struct M { pub var v: int; pub @constructor(v: int) { this.v = v; } pub fn h(s: string, p: D, q: E, r: T3): int { this.v = this.v + 1; return this.v + p.a * 100 + q.s.length * 10 + r.z; } }\n"
            "fn f(s: string, p: D, q: E, r: T3): int { return p.a * 100 + q.s.length * 10 + r.z; }\n"
            "fn c(s: string, p: ref D, q: E, r: T3): int { p.a = p.a + 1; return p.a * 100 + q.s.length * 10 + r.z; }\n"
            "fn id(p: D): D { return p; }\n"
            "fn t1(s: string, p: D, q: E, r: T3): int { return f(s, p, q, r); }\n"
            "fn t2(s: string, p: D, q: E, r: T3, n: int): int { if (n == 0) { return f(s, p, q, r); } return t2(s, p, q, r, n - 1) + f(s, p, q, r); }\n"
            "fn t3(s: string, p: D, q: E, r: T3): int { var g = fn(s: string, p: D, q: E, r: T3): int => { return p.a * 100 + q.s.length * 10 + r.z; }; return g(s, p, q, r) + g(s + s, id(p), q, r); }\n"
            "fn t4(s: string, p: D, q: E, r: T3): int { var t = 0; for (var i = 0; i < 100; i = i + 1) { t = t + f(s, i % 2 == 0 ? p : init D(1, \"z\"), q, r); } return t; }\n"
            "fn t5(s: string, p: D, q: E, r: T3): int { var d = p; var x = c(s, ref d, q, r); return x * 10 + d.a; }\n"
            "fn t6(s: string, p: D, q: E, r: T3): int { var m = init M(1000); return m.h(s, p, q, r) + m.h(s, p, q, r); }\n"
            "fn run(): int { var d = init D(5, \"x\"); var e = init E(\"abc\"); var t = init T3(7); var w = init W(d, e, t); var b = new B(w); return t1(\"a\", d, e, t) + t2(\"a\", d, e, t, 9) + t3(\"a\", d, e, t) + t4(\"a\", d, e, t) + t5(\"a\", d, e, t) + t6(\"a\", d, e, t) + b.n(\"a\") + f(\"a\", w.d, w.e, w.t); }\n"
            "return run();\n", 0u));
}

/* Arrays from a literal hold struct objects, and arrays from a declaration without a value hold the structs in one
 * block. Both kinds must give the same results. */
static void test_struct_arrays(void) {
    TEST_ASSERT_EQUAL_INT64(73787, run_int64(
            "struct P { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub const fn sum(): int { return this.x + this.s.length; } }\n"
            "struct N { pub var p: P; pub var f: float; pub var q: P; pub @constructor(k: int) { this.p = init P(k, \"n\" + <string> k); this.f = 0.5; this.q = init P(k + 1, \"q\"); } }\n"
            "struct D<T, U> { pub var a: T; pub var k: int; pub var b: U; pub @constructor(a: T, b: U) { this.a = a; this.k = 1; this.b = b; } pub const fn left(): T { return this.a; } }\n"
            "class C { pub var l: P[]; pub @constructor(l: P[]) { this.l = l; } pub fn at(i: int): int { return this.l[i].sum(); } pub fn put(i: int, p: P): int { this.l[i] = p; return this.l.length; } }\n"
            "fn churn(n: int): int { var t = 0; for (var i = 0; i < n; i = i + 1) { var s = \"x\" + <string> i; t = t + s.length; } return t; }\n"
            "class H { pub var a: P[2]; pub @constructor() { this.a = [init P(1, \"a\"), init P(2, \"b\")]; } }\n"
            "fn mk(k: int): P[2] { var l: P[2]; l[0] = init P(k, \"a\"); l[1] = init P(k + 1, \"bc\"); return l; }\n"
            "fn t1(): int { var l: P[3]; var a = init P(5, \"abc\"); l[0] = a; a.x = 6; l[1] = a; l[2] = l[0]; l[0].x = 9; return l[0].x * 100 + l[1].x * 10 + l[2].x; }\n"
            "fn t2(): int { var l: N[2]; l[0] = init N(3); l[1] = init N(4); l[1].p.x = 8; l[0].q = l[1].p; churn(3000); return l[1].p.x * 1000 + l[0].q.x * 100 + l[0].p.x * 10 + l[1].p.s.length + l[0].q.s.length; }\n"
            "fn t3(): int { var l: D<int, string>[2]; l[0] = init D<int, string>(3, \"ab\"); l[1] = init D<int, string>(4, \"abc\"); l[1].b = \"abcd\"; var t = 0; for (var d in l) { t = t * 10 + d.left() + d.b.length; } return t; }\n"
            "fn t4(): int { var l: P[2]; l[0] = init P(1, \"a\"); l[1] = init P(2, \"bc\"); var c = new C(l); c.put(0, init P(7, \"xyz\")); c.l[1].x = 5; return c.at(0) * 100 + c.at(1) * 10 + l[1].x + l[0].x; }\n"
            "fn t5(): int { var l: P[2]; l[0] = init P(1, \"a\"); l[1] = init P(2, \"bc\"); var f = fn(k: int): int => { return l[k].x + l.length; }; l[1].x = 6; return f(1); }\n"
            "fn t6(): int { var l: P[2]; l[1] = init P(2, \"bc\"); l[1].x = l[1].x + 5; l[1].x += 3; l[1].s = l[1].s + \"d\"; return l[1].sum() * 10 + l[1].s.length; }\n"
            "fn t7(): int { var o = [init N(3), init N(4)]; o[1].p.x = 8; var q = o[1]; q.p.x = 1; return o[1].p.x * 10 + o[0].p.sum(); }\n"
            "fn t8(): int { var h = new H(); h.a[1].x = 5; return h.a[1].x * 10 + h.a[0].x; }\n"
            "fn t9(): int { var l = [init P(1, \"a\"), init P(2, \"bc\")]; var m: P[2]; m[0] = init P(3, \"z\"); l = m; return l[0].x; }\n"
            "fn t10(): int { var m: P[2]; m[0] = init P(3, \"z\"); var l = m; return l[0].x; }\n"
            "fn t11(): int { var l: P[2]; l = [init P(1, \"a\"), init P(2, \"bc\")]; l[0].x = 4; return l[0].x; }\n"
            "fn t12(): int { var l: P[] = [init P(1, \"a\"), init P(2, \"bc\")]; var m: P[2]; m[1] = init P(3, \"z\"); l = m; return l[1].x; }\n"
            "fn t13(): int { var l = [init P(1, \"a\"), init P(2, \"bc\")]; for (var p in l) { p.x = 50; } return l[0].x + l[1].x; }\n"
            "fn t14(): int { var t = 0; var l = [init P(1, \"a\"), init P(2, \"bc\"), init P(3, \"d\")]; for (var p in l) { if (p.x == 1) { continue; } if (p.x == 3) { break; } var f = fn(k: int): int => { return k + 1; }; t = t + f(p.sum()); } return t; }\n"
            "fn t15(): int { var l: P[2]; return l[0].x; }\n"
            "fn t16(): int { var l: P[2]; return l.length; }\n"
            "fn t17(): int { var l: P[50]; for (var i = 0; i < 50; i = i + 1) { l[i] = init P(i, \"s\" + <string> i); } churn(3000); var t = 0; var s = \"\"; for (var p in l) { t = t + p.x + p.s.length; churn(20); } for (var i = 0; i < 50; i = i + 7) { s = s + l[i].s; } return t + s.length; }\n"
            "fn t18(): int { var a = mk(1); var b = mk(5); a[0].x = 9; return a[0].x * 1000 + a[1].x * 100 + b[0].x * 10 + b[1].x + mk(3)[1].x; }\n"
            "fn t19(k: int): int { var l: P[2]; var t = 0; for (var p in l) { p.x = k; t = t + p.x + l[0].x; } return t; }\n"
            "fn t20(): int { var s = \"\"; for (var o in [init N(3), init N(5)]) { for (var p in [o.p, o.q]) { s = s + p.s + <string> p.sum(); } } return s.length; }\n"
            "fn idx(i: int, n: int): int { return i % n; }\n"
            "fn cut(s: string): string { return s; }\n"
            "class Q { pub var a: int; pub @constructor(a: int, s: string) { this.a = a % 7 + s.length; } }\n"
            "fn t21(): int { var l = [init P(1, \"a\"), init P(2, \"b\")]; var t = 0; for (var q in l) { t = t + q.x; } var c = new Q(l[idx(1, l.length)].x, cut(\"bc\" + \"a\")); for (var q in l) { t = t + q.sum(); } return t * 10 + new Q(l[0].x, l[1].s).a + c.a; }\n"
            "fn t22(): int { var l: D<int, string>[2]; var f = fn(k: int): int => { return l[k].left() + l.length; }; l[1] = init D<int, string>(3, \"ab\"); return f(1); }\n"
            "fn t23(c: bool): int { var l: P[2]; l[0] = init P(1, \"a\"); if (c) { l = [init P(8, \"z\"), init P(9, \"z\")]; } return l[0].x; }\n"
            "fn t24(): int { var f = fn(k: int): int => { var l: P[2]; l[0] = init P(1, \"a\"); while (l[0].x < k) { l = [init P(l[0].x + 1, \"z\"), init P(9, \"z\")]; } return l[0].x + l[1].x; }; return f(5); }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t1()); r = mix(r, t2()); r = mix(r, t3()); r = mix(r, t4()); r = mix(r, t5()); r = mix(r, t6()); r = mix(r, t7()); r = mix(r, t8()); r = mix(r, t9()); r = mix(r, t10()); r = mix(r, t11()); r = mix(r, t12()); r = mix(r, t13()); r = mix(r, t14()); r = mix(r, t15()); r = mix(r, t16()); r = mix(r, t17()); r = mix(r, t18()); r = mix(r, t19(5)); r = mix(r, t20()); r = mix(r, t21()); r = mix(r, t22()); r = mix(r, t23(true) * 10 + t23(false)); r = mix(r, t24()); return r; }\n"
            "var kept: D<int, string>[2];\n"
            "kept[0] = init D<int, string>(3, \"ab\");\n"
            "return mix(run(), kept[0].k + kept.length);\n", 0u));
}

static void test_methods_change_array_elements(void) {
    TEST_ASSERT_EQUAL_INT64(140906, run_int64(
            "struct P { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn put(k: int): int { this.x = k; return k; } pub fn plain(): int { return this.x + this.s.length; } pub fn put2(k: int): int { return this.put(k) + 1; } pub const fn sum(): int { return this.x + this.s.length; } }\n"
            "struct N { pub var p: P; pub var f: float; pub var q: P; pub @constructor(k: int) { this.p = init P(k, \"n\" + <string> k); this.f = 0.5; this.q = init P(k + 1, \"q\"); } }\n"
            "struct D<T, U> { pub var a: T; pub var k: int; pub var b: U; pub @constructor(a: T, b: U) { this.a = a; this.k = 1; this.b = b; } pub const fn left(): T { return this.a; } }\n"
            "class C { pub var l: P[]; pub @constructor(l: P[]) { this.l = l; } pub fn at(i: int): int { return this.l[i].sum(); } pub fn put(i: int, p: P): int { this.l[i] = p; return this.l.length; } }\n"
            "fn churn(n: int): int { var t = 0; for (var i = 0; i < n; i = i + 1) { var s = \"x\" + <string> i; t = t + s.length; } return t; }\n"
            "struct Z { pub var p: P; pub var n: int; pub @constructor() { this.p = init P(1, \"a\"); this.n = 0; } pub fn sw(p: ref P): int { p.x = 77; return 1; } pub fn t(): int { return this.sw(ref this.p); } pub fn t2(): int { var q = this.p; this.sw(ref q); this.p = q; return 1; } pub fn u(): int { this.n += 5; return this.n; } }\n"
            "class H { pub var a: P[]; pub @constructor() { this.a = [init P(1, \"a\"), init P(2, \"b\")]; } pub fn t(k: int): int { return this.a[k].put(k + 7); } }\n"
            "struct W { pub var n: int; pub var s: string; pub @constructor(n: int) { this.n = n; this.s = \"w\"; } pub fn name(k: string): int { this.s = this.s + k; return this.s.length; } }\n"
            "fn t1(): int { var l = [init P(1, \"a\"), init P(2, \"bc\")]; l[1].put(9); return l[1].x * 10 + l[0].x; }\n"
            "fn t2(): int { var l: P[2]; l[1] = init P(2, \"bc\"); var r = l[1].put(9); return l[1].x * 10 + r; }\n"
            "fn h3(l: P[]): int { return l[0].put2(5); }\n"
            "fn t3(): int { var l = [init P(1, \"a\")]; return h3(l) * 10 + l[0].x; }\n"
            "fn t4(): int { var o = [init N(3), init N(4)]; o[1].p.put(8); o[0].q.put2(6); return o[1].p.x * 1000 + o[1].q.x * 100 + o[0].q.x * 10 + o[0].p.x; }\n"
            "fn t5(): int { var h = new H(); h.t(1); h.a[0].put(5); return h.a[1].x * 10 + h.a[0].x; }\n"
            "fn t6(): int { var l = [init P(1, \"a\"), init P(2, \"bc\")]; var i = 0; l[i].put(l[1].x + 3); i = 1; l[i].put(l[0].put(6) + 1); return l[0].x * 10 + l[1].x; }\n"
            "fn t7(): int { var l = [init P(1, \"a\"), init P(2, \"bc\")]; var f = fn(k: int): int => { return l[k].put(4); }; f(1); return l[1].x; }\n"
            "fn t8(): int { var l = [init D<int, string>(3, \"ab\")]; var t = 0; for (var i = 0; i < 100; i = i + 1) { t = t + l[0].left(); } return t; }\n"
            "fn t9(): int { var l = [[init P(1, \"a\")], [init P(2, \"b\")]]; l[1][0].put(7); return l[1][0].x * 10 + l[0][0].x; }\n"
            "fn h10(l: in P[]): int { return l[0].plain() + l[0].put(3) + l[0].x; }\n"
            "fn t10(): int { var l = [init P(1, \"a\")]; return h10(l); }\n"
            "fn t11(): int { let l = [init P(1, \"a\")]; l[0].x = 4; l[0].put(l[0].x + 1); return l[0].x; }\n"
            "fn t12(): int { var l = [init P(1, \"a\"), init P(2, \"b\")]; var t = 0; for (var i = 0; i < 2000; i = i + 1) { t = t + l[i % 2].put(l[(i + 1) % 2].x + 1); if (t > 100000) { t = t % 1000; } } return t + churn(500) + l[0].x; }\n"
            "fn t13(): int { var l = [init Z()]; l[0].t2(); return l[0].p.x; }\n"
            "fn h14(l: ref P[1]): int { l[0].put(3); return l[0].x; }\n"
            "fn t14(): int { var l = [init P(1, \"a\")]; return h14(ref l) * 10 + l[0].x; }\n"
            "fn names(): int { var l: W[2]; l[0] = init W(1); l[1] = init W(2); for (var i = 0; i < 5; i = i + 1) { l[i % 2].name(<string> i); } return l[0].s == \"w024\" && l[1].s == \"w13\" ? 1 : 0; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t1()); r = mix(r, t2()); r = mix(r, t3()); r = mix(r, t4()); r = mix(r, t5()); r = mix(r, t6()); r = mix(r, t7()); r = mix(r, t8()); r = mix(r, t9()); r = mix(r, t10()); r = mix(r, t11()); r = mix(r, t12()); r = mix(r, t13()); r = mix(r, t14()); r = mix(r, names()); return r; }\n"
            "return run();\n", 0u));
}

static void test_struct_properties(void) {
    TEST_ASSERT_EQUAL_INT64(654437, run_int64(
            "struct S { pri var v: int; pub var t: string; pub @constructor(v: int) { this.v = v; this.t = \"s\"; } pub property value: int { get { return this.v; } set { this.v = value; } } pub property label: string { get { return this.t + <string> this.v; } set { this.t = value; } } pub fn twice(): int { return this.value * 2; } pub fn setIt(k: int): int { this.value = k; this.label = this.label + \"!\"; return this.v; } }\n"
            "fn t0(): int { var a = init S(5); a.value = 7; return a.value; }\n"
            "fn t1(): int { var a = init S(5); return a.value + a.twice(); }\n"
            "fn t2(): int { var a = init S(5); a.setIt(9); return a.value; }\n"
            "fn t3(): int { var a = init S(5); a.value += 7; return a.value; }\n"
            "struct O4 { pub var s: S; pub @constructor() { this.s = init S(1); } }\n"
            "fn t4(): int { var o = init O4(); o.s.value = 7; return o.s.value; }\n"
            "class O5 { pub var s: S; pub @constructor() { this.s = init S(1); } }\n"
            "fn t5(): int { var o = new O5(); o.s.value = 7; return o.s.value; }\n"
            "fn t6(): int { var l = [init S(1)]; l[0].value = 7; return l[0].value; }\n"
            "fn h7(s: ref S): int { s.value = 8; return s.value; }\n"
            "fn t7(): int { var a = init S(5); h7(ref a); return a.value; }\n"
            "fn t8(): int { var a = init S(5); var b = a; b.value = 7; return a.value * 10 + b.value; }\n"
            "fn t9(): int { var l = [init S(1), init S(2)]; var t = 0; for (var i = 0; i < 500; i = i + 1) { l[i % 2].value = l[(i + 1) % 2].value + 1; t = t + l[i % 2].value; l[i % 2].label = <string> i; } return t; }\n"
            "struct O10 { pub var s: S; pub @constructor() { this.s = init S(1); } }\n"
            "fn t10(): int { var o = init O10(); o.s.value += 5; return o.s.value; }\n"
            "fn t11(): int { var l: S[2]; l[0] = init S(1); l[1] = init S(2); l[1].value = 7; var t = 0; for (var s in l) { t = t * 10 + s.value; } return t * 10 + l[1].value; }\n"
            "fn text(): int { var a = init S(5); a.label = \"x\"; a.value = 7; a.setIt(8); return a.label == \"x8!8\" ? 1 : 0; }\n"
            "struct G<T> { pri var v: T; pub @constructor(v: T) { this.v = v; } pub property value: T { get { return this.v; } set { this.v = value; } } }\n"
            "fn generic(): int { var a = init G<int>(5); a.value = 7; var b = init G<string>(\"abc\"); b.value = b.value + \"d\"; var x = (a.value = 8); return a.value * 100 + b.value.length * 10 + x; }\n"
            "class K { pri var v: int; pub @constructor(v: int) { this.v = v; } pub property value: int { get { return this.v; } set { this.v = value; } } }\n"
            "class W { pub var k: K; pub var s: S; pub @constructor() { this.k = new K(1); this.s = init S(2); } }\n"
            "fn nested(): int { var w = new W(); w.k.value += 5; w.s.value += 6; return w.k.value * 10 + w.s.value; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t0()); r = mix(r, t1()); r = mix(r, t2()); r = mix(r, t3()); r = mix(r, t4()); r = mix(r, t5()); r = mix(r, t6()); r = mix(r, t7()); r = mix(r, t8()); r = mix(r, t9()); r = mix(r, t10()); r = mix(r, t11()); r = mix(r, text()); r = mix(r, generic()); r = mix(r, nested()); return r; }\n"
            "return run();\n", 0u));
}

static void test_assignment_values(void) {
    TEST_ASSERT_EQUAL_INT64(462802, run_int64(
            "let c = import(\"zr.container\");\n"
            "class K { pub var f: int; pub static var st: int = 1; pri var v: int; pub @constructor(v: int) { this.v = v; this.f = v; } pub property value: int { get { return this.v; } set { this.v = value; } } pub static property sp: int { get { return K.st; } set { K.st = value; } } }\n"
            "class B { pri var v: int; pub @constructor(v: int) { this.v = v; } pub virtual property value: int { get { return this.v; } set { this.v = value; } } }\n"
            "class D : B { pub @constructor(v: int) super(v) { } pub override property value: int { get { return super.value + 100; } set { super.value = value * 2; } } pub fn up(): int { super.value += 3; return super.value; } pub fn up2(): int { var x = (super.value += 3); return x; } pub fn up3(): int { var x = (super.value = 8); return x; } }\n"
            "struct S { pub var f: int; pri var v: int; pub @constructor(v: int) { this.v = v; this.f = v; } pub property value: int { get { return this.v; } set { this.v = value; } } }\n"
            "fn t0(): int { var a = new K(1); var x = (a.f += 3); return x * 10 + a.f; }\n"
            "fn t1(): int { var a = new K(1); var x = (a.f = 3); return x * 10 + a.f; }\n"
            "fn t2(): int { var l = [1, 2]; var x = (l[0] += 3); return x * 10 + l[0]; }\n"
            "fn t3(): int { var l = [1, 2]; var x = (l[0] = 3); return x * 10 + l[0]; }\n"
            "fn t4(): int { var a = init S(1); var x = (a.f += 3); return x * 10 + a.f; }\n"
            "fn t5(): int { var a = init S(1); var x = (a.f = 3); return x * 10 + a.f; }\n"
            "fn t6(): int { var x = (K.st += 3); return x * 10 + K.st; }\n"
            "fn t7(): int { var x = (K.sp += 3); return x * 10 + K.sp; }\n"
            "fn t8(): int { var x = (K.sp = 3); return x * 10 + K.sp; }\n"
            "fn t9(): int { var d = new D(1); return d.up(); }\n"
            "fn t10(): int { var d = new D(1); return d.up2(); }\n"
            "fn t11(): int { var d = new D(1); return d.up3() * 1000 + d.value; }\n"
            "fn t12(): int { var a = 1; var x = (a += 3); var y = (a = x + 1); return x * 100 + y * 10 + a; }\n"
            "fn t13(): int { var l = [init S(1)]; var x = (l[0].f += 3); var y = (l[0].f = x + 1); return x * 100 + y * 10 + l[0].f; }\n"
            "fn t14(): int { var l = [init S(1)]; var x = (l[0].value += 3); var y = (l[0].value = x + 1); return x * 100 + y * 10 + l[0].value; }\n"
            "fn g15(a: int, b: int): int { return a * 10 + b; }\n"
            "fn t15(): int { var p = 1; var q = 2; var r = g15(p = 5, q += 3); return r * 100 + p * 10 + q; }\n"
            "fn t16(): int { var a = 1; var b = 2; var c = 3; a = b = c = 7; a += b += 2; return a * 100 + b * 10 + c; }\n"
            "fn t17(): int { var i = 0; var n = 0; while ((i += 2) < 9) { n += i; } if ((n = n + 1) > 20) { return n; } return 0; }\n"
            "fn t18(): int { var a = 5; var b = 2; var x = (a += b); return x * 100 + a * 10 + b; }\n"
            "fn t19(): int { var n = 1; var h = fn(k: int): int => { var x = (n += k); var y = (n = x + 1); return x * 10 + y; }; return h(4) * 10 + n; }\n"
            "fn t20(): int { var s = init S(1); var o = init S(2); var x = (s = init S(9)); x.f = 4; return s.f * 10 + x.f; }\n"
            "struct T21 { pub var s: S; pub @constructor() { this.s = init S(1); } }\n"
            "fn t21(): int { var t = init T21(); var x = (t.s = init S(8)); x.f = 3; return t.s.f * 10 + x.f; }\n"
            "fn t22(): int { var a = 1; return a += 4; }\n"
            "fn t23(): int { var m = new c.Map<string, int>(); var x = (m[\"k\"] = 4); var y = (m[\"k\"] += 5); return x * 100 + y * 10 + m[\"k\"]; }\n"
            "fn t24(): int { var p = init S(9); var x = 5; p.value -= 42; return x * 100 + p.value; }\n"
            "fn t25(): int { var p = init S(9); var x = 5; var y = 7; var z = (p.value += 1); return x * 10000 + y * 1000 + z * 10 + p.value; }\n"
            "fn t26(): int { var o = [init S(1), init S(2)]; var x = 5; o[1].value += 3; var y = (o[0].value -= 1); return x * 100 + o[1].value * 10 + y; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t0()); r = mix(r, t1()); r = mix(r, t2()); r = mix(r, t3()); r = mix(r, t4()); r = mix(r, t5()); r = mix(r, t6()); r = mix(r, t7()); r = mix(r, t8()); r = mix(r, t9()); r = mix(r, t10()); r = mix(r, t11()); r = mix(r, t12()); r = mix(r, t13()); r = mix(r, t14()); r = mix(r, t15()); r = mix(r, t16()); r = mix(r, t17()); r = mix(r, t18()); r = mix(r, t19()); r = mix(r, t20()); r = mix(r, t21()); r = mix(r, t22()); r = mix(r, t23()); r = mix(r, t24()); r = mix(r, t25()); r = mix(r, t26()); return r; }\n"
            "return run();\n", 0u));
}

/* Code in a generic body calls methods on instances of generic classes other than its own. */
static void test_generic_bodies_call_methods_of_generic_instances(void) {
    TEST_ASSERT_EQUAL_INT64(427208, run_int64(
            "class Q { pub var q: int = 7; pub fn base(): int { return this.q; } }\n"
            "interface I<T> { pub fn take(): T; }\n"
            "class A<T> : I<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub fn take(): T { return this.v; } pub virtual fn look(): T { return this.v; } pub property p: T { get { return this.v; } set { this.v = value; } }\n"
            "  pub fn other(o: A<T>): T { return o.take(); } pub fn swap(o: A<T>): void { var x = o.p; o.p = this.p; this.p = x; } }\n"
            "class B<T> : A<T> { pub var w: T; pub @constructor(v: T, w: T) super(v) { this.w = w; } pub override fn look(): T { return this.w; } }\n"
            "class C : A<int> { pub @constructor(v: int) super(v) { } pub override fn look(): int { return this.v * 2; } }\n"
            "class D<T> : Q { pub var v: T; pub @constructor(v: T) super() { this.v = v; } pub fn take(): T { return this.v; } pub virtual fn look(): T { return this.v; } pub fn other(o: D<T>): T { return o.take(); } pub fn view(o: D<T>): T { return o.look(); } }\n"
            "class P<K, V> { pub var k: K; pub var v: V; pub @constructor(k: K, v: V) { this.k = k; this.v = v; } pub fn key(): K { return this.k; } pub fn val(): V { return this.v; } pub fn swap(): P<V, K> { return new P<V, K>(this.v, this.k); } }\n"
            "class U<T> { pub fn make(t: T): A<T> { var a = new A<T>(t); a.p = t; return a; } pub fn go(o: A<T>): T { return o.take(); } pub fn see(o: A<T>): T { return o.look(); } pub fn face(o: I<T>): T { return o.take(); } pub fn first(o: P<int, T>): int { return o.key(); } }\n"
            "fn read<T>(x: A<T>): T { return x.take(); }\n"
            "fn wrap<T>(x: T): A<T> { return new A<T>(x); }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; var u = new U<int>(); var s = new U<string>();\n"
            "  var a = new A<int>(3); var b = new B<int>(4, 5); var c = new C(6); var d = new D<int>(8);\n"
            "  for (var i = 0; i < 6; i = i + 1) { r = mix(r, u.see(a)); r = mix(r, u.see(b)); r = mix(r, u.see(c)); r = mix(r, u.face(b) + u.go(c) * i); r = mix(r, a.other(b)); r = mix(r, d.other(new D<int>(i)) + d.view(d)); a.swap(b); }\n"
            "  r = mix(r, a.v * 10 + b.v); r = mix(r, read<int>(wrap<int>(9))); r = mix(r, u.make(12).take()); r = mix(r, s.see(s.make(\"abc\")).length);\n"
            "  var p = new P<int, string>(4, \"xy\"); var q = p.swap(); r = mix(r, q.val() + q.key().length); r = mix(r, s.first(p)); r = mix(r, s.go(new B<string>(\"k\", \"lmno\")).length + s.see(new B<string>(\"k\", \"lmno\")).length); return r; }\n"
            "return run();\n", 0u));
}

/* Calls through an interface, placed before the classes that implement it, reach the methods and accessors of the
 * class of the object, also when a derived class overrides them. */
static void test_interface_calls_reach_the_class_of_the_object(void) {
    TEST_ASSERT_EQUAL_INT64(636444, run_int64(
            "interface I { pub fn t(x: int, s: string): int; pub property p: int { get; set; } }\n"
            "interface N { pub fn name(): string; }\n"
            "interface G<T> { pub fn put(x: T, i: int): T; pub property last: T { get; set; } }\n"
            "interface W { pub fn wide(x: f32, y: S, z: K, o: I): int; pub fn touch(); }\n"
            "fn call(o: I, x: int): int { o.p = o.p + x; return o.t(x, \"ab\") * 7 + o.p; }\n"
            "fn early(o: N): int { return o.name().length; }\n"
            "fn keep(o: G<int>, x: int): int { o.last = o.last + 2; return o.put(x, 1) * 5 + o.last; }\n"
            "fn words(o: G<string>, x: string): int { return o.put(x, 2).length * 5 + o.last.length; }\n"
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "class K { pub var b: int; pub @constructor(b: int) { this.b = b; } }\n"
            "class A : I, N { pub var q: int; pub @constructor(q: int) { this.q = q; } pub virtual fn t(x: int, s: string): int { return x + s.length; } pub virtual property p: int { get { return this.q; } set { this.q = value; } } pub fn name(): string { return \"plain\"; } }\n"
            "class B : A { pub @constructor(q: int) super(q) { } pub override fn t(x: int, s: string): int { return x * 3; } }\n"
            "class C : B { pub var r: int; pub @constructor(q: int) super(q) { this.r = 0; } pub override property p: int { get { return this.q + this.r; } set { this.r = value % 11; } } }\n"
            "class D : C { pub @constructor(q: int) super(q) { } pub override fn t(x: int, s: string): int { return super.t(x, s) + 1; } }\n"
            "abstract class E : I { pub var q: int; pub @constructor(q: int) { this.q = q; } pub abstract fn t(x: int, s: string): int; pub abstract property p: int { get; set; } }\n"
            "class F : E { pub @constructor(q: int) super(q) { } pub override fn t(x: int, s: string): int { return this.q - x; } pub override property p: int { get { return this.q * 2; } set { this.q = value - 1; } } }\n"
            "class H<T> : G<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } pub virtual fn put(x: T, i: int): T { var old = this.v; this.v = x; return this.back(this, old); } pub fn back(o: H<T>, x: T): T { return x; } pub virtual property last: T { get { return this.v; } set { this.v = value; } } }\n"
            "class J : H<int> { pub @constructor(v: int) super(v) { } pub override fn put(x: int, i: int): int { this.v = this.v + x * i; return this.v; } }\n"
            "class M<T> : H<T> { pub var w: T; pub @constructor(v: T) super(v) { this.w = v; } pub override property last: T { get { return this.w; } set { this.v = value; } } }\n"
            "class L : G<int>, W { pub var n: int; pub @constructor() { this.n = 1; } pub fn put(x: int, i: int): int { return x - i; } pub property last: int { get { return this.n; } set { this.n = value; } } pub fn wide(x: f32, y: S, z: K, o: I): int { return <int> x + y.a + z.b + o.t(1, \"abc\"); } pub fn touch() { this.n = this.n + 1; } }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn many(o: W, i: int): int { o.touch(); return o.wide(<f32> 2.5, init S(i), new K(4), new B(1)); }\n"
            "fn run(): int { var r = 0; var a = new A(3); var b = new B(4); var c = new C(5); var d = new D(6); var f = new F(7); var h = new H<int>(8); var j = new J(9); var l = new L(); var m = new M<int>(6); var s = new H<string>(\"abc\");\n"
            "  for (var i = 0; i < 9; i = i + 1) { r = mix(r, call(a, i)); r = mix(r, call(b, i)); r = mix(r, call(c, i)); r = mix(r, call(d, i)); r = mix(r, call(f, i) + 1000); r = mix(r, keep(h, i) + keep(j, i)); r = mix(r, keep(l, i) + keep(m, i) + 10); r = mix(r, many(l, i)); r = mix(r, words(s, i % 2 == 0 ? \"x\" : \"yz\")); }\n"
            "  return mix(r, early(d) * 10 + l.n); }\n"
            "return run();\n", 0u));
}

/* Casts to sized numbers, object, interfaces, arrays and generic types used to turn the value into a string. */
static void test_casts_keep_or_convert_the_value(void) {
    TEST_ASSERT_EQUAL_INT64(866358968, run_int64(
            "interface I { pub fn g(): int; }\n"
            "class A : I { pub var n: int; pub @constructor(n: int) { this.n = n; } pub fn g(): int { return this.n; } }\n"
            "class B : A { pub var m: int; pub @constructor(n: int) super(n) { this.m = n + 1; } }\n"
            "class Z { pub var q: int; pub @constructor() { this.q = 3; } }\n"
            "class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; } }\n"
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "enum E { X = 3; Y = 4; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + ((v % 1000003) + 1000003) % 1000003) % 1000003; }\n"
            "fn num(x: int, y: float): int { var r = 0;\n"
            "  r = mix(r, <int> <i8> x); r = mix(r, <int> <u8> x); r = mix(r, <int> <i16> x); r = mix(r, <int> <u16> x);\n"
            "  r = mix(r, <int> <i32> x); r = mix(r, <int> <u32> x); r = mix(r, <i64> x); r = mix(r, <int> <u64> x);\n"
            "  r = mix(r, <int> <i8> y); r = mix(r, <int> <u8> y); r = mix(r, <int> <i16> y); r = mix(r, <int> <u32> y);\n"
            "  var a = <i16> x; var b = <u32> x; r = mix(r, <int> (<float> a * 2.0)); r = mix(r, <int> (<float> b / 2.0)); r = mix(r, <int> <u8> a); r = mix(r, <int> <i8> b);\n"
            "  var c: i8 = <i8> x; var d: int = c + 1; r = mix(r, d); return r; }\n"
            "fn numbers(): int { var r = 0; var v = [0, 1, -1, 127, 128, 255, 256, 300, -129, 32768, 65535, 70000, 2147483648, 4294967296, -2147483649, 123456789012]; for (var i = 0; i < 16; i = i + 1) { r = mix(r, num(v[i], <float> v[i])); } return r; }\n"
            "fn unbox(o: object): int { return (<S> o).a; }\n"
            "fn refs(): int { var r = 0;\n"
            "  var b = new B(5); var a = <A> b; a.n = 9; r = mix(r, b.n); r = mix(r, a == b ? 1 : 0); r = mix(r, (<B> a).m);\n"
            "  var o = <object> b; (<A> o).n += 2; r = mix(r, b.n); r = mix(r, (<I> b).g()); var i = <I> a; r = mix(r, i.g());\n"
            "  var s = init S(4); var t = <S> s; t.a = 5; r = mix(r, s.a * 10 + t.a); var u: object = init S(6); r = mix(r, (<S> u).a); r = mix(r, unbox(s)); var w = <S> { a: 7 }; r = mix(r, w.a);\n"
            "  var l: object = [4, 5]; r = mix(r, (<int[]> l)[1]); var x = new Box<int>(8); r = mix(r, (<Box<int>> x).v);\n"
            "  r = mix(r, <E> 4 == E.Y ? 1 : 0); r = mix(r, <E> 3 == E.Y ? 1 : 0); r = mix(r, <object> null == null ? 1 : 0); r = mix(r, <int?> null == null ? 1 : 0); var p = <A> { n: 6 }; r = mix(r, p.g());\n"
            "  r = mix(r, (true ? s : t).a); r = mix(r, (a = new A(11)).n); return r; }\n"
            "return numbers() * 1000 + refs() % 1000;\n", 0u));
}

/* Elements read from a struct used to be moved into the storage of that struct, and the array got the struct. */
static void test_array_elements_read_from_a_struct(void) {
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "struct P { pub var a: int; pub var s: string; pub @constructor(a: int, s: string) { this.a = a; this.s = s; } pub property v: int { get { return this.a; } set { this.a = value % 1009; } } }\n"
            "fn a1(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v.a, 7]; r = r * 100 + a[0] * 10 + a[1]; } return r; }\n"
            "fn a2(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v.a]; r = r + a[0] + i; } return r; }\n"
            "fn a3(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v.a > 3, false]; if (a[0]) { r = r + 1; } if (a[1]) { r = r + 10; } } return r; }\n"
            "fn a4(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [[v.a, 7], [8, v.a]]; r = r + a[0][1] * 10 + a[1][1]; } return r; }\n"
            "fn a5(): int { var v = init P(9, \"xy\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v.s, \"xy\", \"z\"]; if (a[0] == a[1]) { r = r + 1; } if (a[1] == a[2]) { r = r + 10; } } return r; }\n"
            "fn a6(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v, init P(4, \"\")]; var b = [v.a, 5]; r = r + a[0].a * 10 + a[1].a + b[1]; } return r; }\n"
            "fn a7(): int { var v = init P(9, \"\"); var r = 0; for (var i = 0; i < 2; i = i + 1) { var a = [v.v, i, v.v + 1]; a[1] += 3; r = r * 7 + a[0] * 100 + a[1] * 10 + a[2]; } return r; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, a1()); r = mix(r, a2()); r = mix(r, a3()); r = mix(r, a4()); r = mix(r, a5()); r = mix(r, a6()); r = mix(r, a7()); return r; }\n"
            "return run();\n", 0u));
}

/* The slot of a value loaded through a reference can be used again. */
static void test_reference_parameters_in_ordinary_code(void) {
    TEST_ASSERT_EQUAL_INT64(307793, run_int64(
            "struct S { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "class K { pub var n: int; pub @constructor() { this.n = 4; } }\n"
            "fn h_a4(p: ref int): int { var x = p; x = x + 3; return x + 1; }\n"
            "fn t_a4(): int { var a = 1; return h_a4(ref a); }\n"
            "fn h_b1(p: ref int): int { var x = p * 2; for (var i = 0; i < 3; i = i + 1) { x = x + p; } return x; }\n"
            "fn t_b1(): int { var a = 1; return h_b1(ref a); }\n"
            "fn h_c1(p: ref S): int { var x = p; var y = 1; var z = y + 2; return x.x + z; }\n"
            "fn t_c1(): int { var a = init S(4); return h_c1(ref a); }\n"
            "fn h_c2(p: ref S): int { var t = p.x + 1; t = t + p.x; p.x = t; return t + 2; }\n"
            "fn t_c2(): int { var a = init S(4); return h_c2(ref a) * 100 + a.x; }\n"
            "fn h_c3(p: ref int, q: ref int): int { var t = p; p = q; q = t; t = t + 1; return t * 100 + p * 10 + q; }\n"
            "fn t_c3(): int { var a = 1; var b = 2; return h_c3(ref a, ref b) * 100 + a * 10 + b; }\n"
            "fn h_c4(p: ref bool): int { var t = p; p = !t; t = !p; return (t ? 10 : 20) + (p ? 1 : 2); }\n"
            "fn t_c4(): int { var a = true; return h_c4(ref a) * 10 + (a ? 1 : 0); }\n"
            "fn h_c6(p: ref int): int { var n = 0; while (p > 0) { n = n + p; p = p - 1; } return n; }\n"
            "fn t_c6(): int { var a = 4; return h_c6(ref a) * 10 + a; }\n"
            "fn h_c7(p: ref int): int { p += 2; p -= 1; var x = (p *= 3); x += p; return x; }\n"
            "fn t_c7(): int { var a = 4; return h_c7(ref a) * 100 + a; }\n"
            "fn swap_d1(a: ref int, b: ref int): void { var t = a; a = b; b = t; }\n"
            "fn t_d1(): int { var l = [5, 2, 9, 1]; for (var i = 0; i < 4; i = i + 1) { for (var j = 0; j < 3; j = j + 1) { if (l[j] > l[j + 1]) { swap_d1(ref l[j], ref l[j + 1]); } } } return l[0] * 1000 + l[1] * 100 + l[2] * 10 + l[3]; }\n"
            "fn fib_d2(n: int, a: ref int, b: ref int): void { for (var i = 0; i < n; i = i + 1) { var t = a + b; a = b; b = t; } }\n"
            "fn t_d2(): int { var a = 0; var b = 1; fib_d2(20, ref a, ref b); return a * 100000 + b; }\n"
            "fn h_d3(p: ref int): int { for (p = 0; p < 10; p = p + 1) { if (p == 5) { break; } } return p; }\n"
            "fn t_d3(): int { var a = 7; return h_d3(ref a) * 10 + a; }\n"
            "fn g_d4(p: ref int): int { p = p * 2; return p; }\n"
            "fn h_d4(p: ref int): int { var t = g_d4(ref p) + p; t = t + g_d4(ref p); return t; }\n"
            "fn t_d4(): int { var a = 3; return h_d4(ref a) * 100 + a; }\n"
            "fn h_d5(p: ref int): int { var g = fn(k: int): int => { return k * 2; }; var t = g(p); t = t + p; p = t; return t; }\n"
            "fn t_d5(): int { var a = 3; return h_d5(ref a) * 100 + a; }\n"
            "fn h_d6(p: ref int): int { var s = 0; try { s = s + p; p = p + 1; s = s + p; } finally { p = p * 10; } return s; }\n"
            "fn t_d6(): int { var a = 3; return h_d6(ref a) * 1000 + a; }\n"
            "fn h_d7(p: ref int): int { var x = p; x = x + 1; p = x; x = x * p; return x; }\n"
            "fn t_d7(): int { var k = new K(); return h_d7(ref k.n) * 100 + k.n; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t_a4()); r = mix(r, t_b1()); r = mix(r, t_c1()); r = mix(r, t_c2()); r = mix(r, t_c3()); r = mix(r, t_c4()); r = mix(r, t_c6()); r = mix(r, t_c7()); r = mix(r, t_d1()); r = mix(r, t_d2()); r = mix(r, t_d3()); r = mix(r, t_d4()); r = mix(r, t_d5()); r = mix(r, t_d6()); r = mix(r, t_d7()); return r; }\n"
            "return run();\n", 0u));
}

/* The struct_slots program must not compile. */
static void expect_rejected(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NULL(ZrParser_Source_Compile(
            state, source, strlen(source), ZrCore_String_Create(state, "struct_slots.zr", strlen("struct_slots.zr"))));
    ZrTests_Runtime_State_Destroy(state);
}

#define CLASSES_A_B_C                                                                                                  \
    "class A { pub var v: int; pub @constructor(v: int) { this.v = v; } pub virtual fn n(): int { return this.v; } }\n" \
    "class B : A { pub var w: int; pub @constructor(v: int) super(v) { this.w = v * 2; } pub override fn n(): int { return this.w + 100; } pub fn only(): int { return this.w; } }\n" \
    "class C : A { pub @constructor(v: int) super(v) { } }\n"

/* A variable accepts every value of its declared type, whatever was assigned before. */
/* A `ref readonly S` or `in S` argument names a struct in the frame of the caller, for every kind of call. */
static void test_struct_arguments_passed_by_reference(void) {
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn read(x: ref readonly S): int { return x.a; }\n"
            "fn go(k: int): int { var v = init S(k); return read(ref v); }\n"
            "return go(5);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "interface I { pub fn t(x: ref readonly S, k: int): int; }\n"
            "class A : I { pub @constructor() { } pub fn t(x: ref readonly S, k: int): int { return x.a * k; } }\n"
            "fn go(o: I): int { var v = init S(6); return o.t(ref v, 7); }\n"
            "return go(new A());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(162374, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn add(a: int, b: int, c: int, d: int): int { return a + b + c + d; }\n"
            "struct B { pub var n: int; pub @constructor(n: int) { this.n = n; } pub fn t(x: ref readonly S): int { this.n = this.n + x.a; return this.n; } pub const fn u(x: in S): int { return this.n * 10 + x.a; } }\n"
            "fn go(): int { var v = init S(4); var b = init B(3); var r = add(1, 2, 3, add(1, 2, 3, 4)); r = r * 100 + b.t(ref v); r = r + add(1, 2, 3, add(1, 2, 3, 4)); return r * 100 + b.u(v); }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(88, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "class A { var s: S; pub @constructor() { this.s = init S(1); } pub property p: S { get { return this.s; } set { this.s = value; } } pub static fn t(x: ref readonly S): int { return x.a; } }\n"
            "fn go(): int { var o = new A(); o.p = init S(8); var w = o.p; return A.t(ref w) * 10 + o.p.a; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn move(x: ref S, y: ref readonly S) { x.a = y.a; }\n"
            "fn go(): int { var v = init S(1); var w = init S(9); move(ref v, ref w); return v.a; }\n"
            "return go();\n", 0u));
}

/* The left side of the addition is still needed while the arguments of the call are compiled. */
static void test_struct_reference_call_keeps_the_enclosing_expression(void) {
    TEST_ASSERT_EQUAL_INT64(1625, run_int64(
            "struct S { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "fn weigh(k: int, x: ref readonly S): int { return x.a * k; }\n"
            "fn add(a: int, b: int, c: int, d: int): int { return a + b + c + d; }\n"
            "fn go(): int { var v = init S(5); var r = add(1, 2, 3, add(1, 2, 3, 4)); r = r * 100 + weigh(2, ref v); return r + weigh(3, ref v); }\n"
            "return go();\n", 0u));
}

static void test_assigned_variables_keep_their_declared_type(void) {
    TEST_ASSERT_EQUAL_INT64(378981, run_int64(
            CLASSES_A_B_C
            "fn t_a1(): int { var p: A = new A(1); p = new B(2); p = new A(3); return p.n(); }\n"
            "fn t_a2(): int { var p = new A(1); p = new B(2); p = new A(3); return p.n(); }\n"
            "fn t_a3(): int { var p: A = new A(1); p = new B(2); p = new C(3); return p.n(); }\n"
            "fn t_a4(): int { var p: A? = null; p = new A(1); p = null; return p == null ? 1 : 0; }\n"
            "fn t_a5(): int { var n: int? = null; n = 5; n = null; return n == null ? 1 : 0; }\n"
            "fn t_a8(): int { var p: A = new A(1); p = new B(2); return p.only(); }\n"
            "fn t_a9(q: A): int { q = new B(2); q = new A(3); return q.n(); }\n"
            "fn t_b1(): int { var p: A = new A(1); for (var i = 0; i < 4; i = i + 1) { if (i % 2 == 0) { p = new B(i); } else { p = new A(i); } } return p.n(); }\n"
            "fn t_b4(): int { var x: object = 1; x = \"s\"; x = 2; return <int> x; }\n"
            "fn t_d3(c: bool): int { var p: A = new A(1); p = new B(2); if (c) { p = new A(3); } return p.n(); }\n"
            "fn t_d4(c: bool): int { var n: int? = null; n = 5; if (c) { n = null; } return n == null ? 1 : 0; }\n"
            "fn t_d8(): int { var p: A = new A(1); for (var i = 0; i < 4; i = i + 1) { p = new B(i); if (i > 1) { p = new A(i); } } p = new C(7); return p.n(); }\n"
            "fn t_d9(): int { var p: A = new A(1); p = new B(2); let g = fn(k: int): int => { p = new B(k); return p.n(); }; let r = g(5); p = new A(3); return r * 10 + p.n(); }\n"
            "fn t_e1(): float { var a: float = 1.0; var x = (a = 3); return x + a; }\n"
            "fn t_e2(): float { var a: float = 1.0; var x = (a += 3); return x + a + 1; }\n"
            "fn t_e4(): float { var a: float? = null; a = 3; return a + a; }\n"
            "fn t_e5(): float { var s: float = 0.0; for (var i = 0; i < 5; i = i + 1) { s = i; s = s + 0.5; } return s + s; }\n"
            "class K_e6 { pub var f: float; pub @constructor() { this.f = 1.0; } }\n"
            "fn t_e6(): float { var k = new K_e6(); var x = (k.f = 3); var y = (k.f += 2); return x * 100 + y * 10 + k.f; }\n"
            "fn g_e7(x: float): float { x = 2; return x + x; }\n"
            "fn t_b7(): float { var a: float = 1.5; a = 3; a += 0.5; return a; }\n"
            "fn mix(r: int, v: int): int { return (r * 31 + v) % 1000003; }\n"
            "fn run(): int { var r = 0; r = mix(r, t_a1()); r = mix(r, t_a2()); r = mix(r, t_a3()); r = mix(r, t_a4()); r = mix(r, t_a5()); r = mix(r, t_a8()); r = mix(r, t_a9(new A(1))); r = mix(r, t_b1()); r = mix(r, t_b4()); r = mix(r, t_d3(true) * 1000 + t_d3(false)); r = mix(r, t_d4(true) * 10 + t_d4(false)); r = mix(r, t_d8()); r = mix(r, t_d9()); r = mix(r, <int> ((t_e1()) * 2.0)); r = mix(r, <int> ((t_e2()) * 2.0)); r = mix(r, <int> ((t_e4()) * 2.0)); r = mix(r, <int> ((t_e5()) * 2.0)); r = mix(r, <int> ((t_e6()) * 2.0)); r = mix(r, <int> ((g_e7(1.0)) * 2.0)); r = mix(r, <int> ((t_b7()) * 2.0)); return r; }\n"
            "return run();\n", 0u));

    /* The start of a loop runs again after the assignment at its end. */
    expect_rejected(CLASSES_A_B_C
            "fn f(): int { var p: A = new A(1); p = new B(2); var s = 0; for (var i = 0; i < 3; i = i + 1) { s = s + p.only(); p = new A(3); } return s; }\n"
            "return f();\n");
    expect_rejected(CLASSES_A_B_C
            "fn f(): int { var p: A = new A(1); for (p = new B(2); p.v < 9; p = new A(p.v + 1)) { p.only(); } return p.v; }\n"
            "return f();\n");
    /* After a branch with an A the variable is no longer known to hold a B. */
    expect_rejected(CLASSES_A_B_C
            "fn f(c: bool): int { var p: A = new A(1); p = new B(2); if (c) { p = new A(3); } return p.only(); }\n"
            "return f(true);\n");
}

/* A variable of an inner block hides an outer one of the same name only until the block ends. */
static void test_names_end_with_their_block(void) {
    TEST_ASSERT_EQUAL_INT64(205, run_int64(
            "struct Q { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "fn go(k: int): int { var v = init Q(2); { var v = init Q(5); k = v.n; } return v.n * 100 + k; }\n"
            "return go(3);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(2, run_int64(
            "fn go(): int { var v = 2; for (var v = 7; v < 9; v = v + 1) { } for (var v in [5, 6]) { } return v; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(41, run_int64(
            "union U { A(n: int), B }\n"
            "fn go(u: U): int { var n = 4; var r = 0; switch (u) { (U.A(n)) { r = n; } () { } } return n * 10 + r; }\n"
            "return go(U.A(1));\n", 0u));
    TEST_ASSERT_EQUAL_INT64(43, run_int64(
            "fn go(): int { var a = 0; { var b = 1; { var c = 2; a = c; } var d = 1; a = a + b + d; } var c = 3; return a * 10 + c; }\n"
            "return go();\n", 0u));
    expect_rejected("fn go(): int { { var x = 5; } return x; }\nreturn go();\n");
    expect_rejected("fn go(): int { for (var i = 0; i < 3; i = i + 1) { } return i; }\nreturn go();\n");
}

/* A lambda declared inside another lambda has a known result type, so its calls fit where that type is needed. */
static void test_calls_of_lambdas_inside_lambdas(void) {
    TEST_ASSERT_EQUAL_INT64(63, run_int64(
            "struct Q { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "fn go(k: int): int { var f = fn(a: int): int { var g = fn(b: int): Q => init Q(b + a); var q = g(3); var r = init Q(q.n + 1); return r.n * 10 + g(1).n; }; return f(k); }\n"
            "return go(2);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "struct Q { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "fn go(k: int): int { var f = fn(a: int) { var g = fn(b: int) => b + a; var r = g(3); return r * 2; }; var v = init Q(f(k)); return v.n; }\n"
            "return go(2);\n", 0u));
    expect_rejected(
            "struct Q { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "fn go(k: int): int { var f = fn(a: int): int { var g = fn(b: int): string => \"x\"; var v = init Q(g(1)); return v.n; }; return f(k); }\n"
            "return go(2);\n");
}

#define NESTED_STRUCTS \
    "struct A { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n" \
    "struct P { pub var a: A; pub var c: int; pub @constructor(n: int) { this.a = init A(n); this.c = n; } }\n" \
    "fn bump(x: ref int): int { x = x + 1; return x; }\n" \
    "fn twice(x: ref A): int { x.n = x.n * 2; return bump(ref x.n); }\n"

/* A reference to a field of a struct inside something else changes that field, not a copy. */
static void test_references_to_fields_of_nested_structs(void) {
    TEST_ASSERT_EQUAL_INT64(40404, run_int64(
            NESTED_STRUCTS "fn go(p: ref P): int { return bump(ref p.c) * 100 + p.c; }\n"
            "var q = init P(3); return go(ref q) * 100 + q.c;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(70707, run_int64(
            NESTED_STRUCTS "fn go(p: ref P): int { return twice(ref p.a) * 100 + p.a.n; }\n"
            "var q = init P(3); return go(ref q) * 100 + q.a.n;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(505, run_int64(
            NESTED_STRUCTS "class K { pub var p: P; pub @constructor() { this.p = init P(4); } }\n"
            "fn go(k: K): int { return bump(ref k.p.a.n) * 100 + k.p.a.n; }\nreturn go(new K());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(303, run_int64(
            NESTED_STRUCTS "fn go(ps: P[]): int { return bump(ref ps[1].c) * 100 + ps[1].c; }\n"
            "return go([init P(1), init P(2)]);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(606, run_int64(
            NESTED_STRUCTS "class K { var m: P; pub @constructor() { this.m = init P(5); }\n"
            "  pub property q: P { get { return this.m; } set { this.m = value; } } }\n"
            "fn go(k: K): int { return bump(ref k.q.a.n) * 100 + k.q.a.n; }\nreturn go(new K());\n", 0u));
}

static void test_references_need_writable_members(void) {
    expect_rejected(
            NESTED_STRUCTS "class K { pub let p: P; pub @constructor() { this.p = init P(4); } }\n"
            "fn go(k: K): int { return bump(ref k.p.c); }\nreturn go(new K());\n");
    expect_rejected(
            NESTED_STRUCTS "class K { var m: P; pub @constructor() { this.m = init P(5); }\n"
            "  pub property q: P { get { return this.m; } } }\n"
            "fn go(k: K): int { return bump(ref k.q.c); }\nreturn go(new K());\n");
}

#define PROPERTY_STRUCTS \
    NESTED_STRUCTS \
    "class J { var m: P; pub var first: int; pub property r: ref P { get { return ref this.m; } }\n" \
    "  pub property v: P { get { return this.m; } set { this.m = value; } } pub var last: int;\n" \
    "  pub @constructor() { this.first = 1; this.m = init P(5); this.last = 7; } }\n"

static void test_members_declared_after_a_property(void) {
    TEST_ASSERT_EQUAL_INT64(881, run_int64(
            PROPERTY_STRUCTS "fn go(j: J): int { return bump(ref j.last) * 100 + j.last * 10 + j.first; }\n"
            "return go(new J());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(271, run_int64(
            PROPERTY_STRUCTS "var j = new J(); var t = 0;\n"
            "for (var i = 0; i < 3; i = i + 1) { j.last = j.last + 1; t = t + j.last; }\n"
            "return t * 10 + j.first;\n", 0u));
}

static void test_changes_through_struct_properties(void) {
    TEST_ASSERT_EQUAL_INT64(4305, run_int64(
            PROPERTY_STRUCTS "fn go(j: J): int { j.v.a.n = 41; j.v.c = 5; j.v.a.n += 2; return j.v.a.n * 100 + j.v.c; }\n"
            "return go(new J());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(4305, run_int64(
            PROPERTY_STRUCTS "fn go(j: J): int { j.r.a.n = 41; j.r.c = 5; j.r.a.n += 2; return j.r.a.n * 100 + j.r.c; }\n"
            "return go(new J());\n", 0u));
    expect_rejected(
            NESTED_STRUCTS "class K { var m: P; pub @constructor() { this.m = init P(5); }\n"
            "  pub property q: P { get { return this.m; } } }\n"
            "fn go(k: K): int { k.q.c = 9; return k.q.c; }\nreturn go(new K());\n");
}

static void test_methods_and_readonly_arguments_through_reference_properties(void) {
#define COUNTER \
    "struct A { pub var n: int; pub @constructor(n: int) { this.n = n; }\n" \
    "  pub fn up(k: int): int { this.n = this.n + k; return this.n; } }\n" \
    "struct B { pub var a: A; pub @constructor(n: int) { this.a = init A(n); } }\n" \
    "class J { var a: A; var b: B; pub property r: ref A { get { return ref this.a; } }\n" \
    "  pub property s: ref B { get { return ref this.b; } }\n" \
    "  pub @constructor() { this.a = init A(5); this.b = init B(6); } }\n" \
    "fn seen(a: ref readonly A): int { return a.n * 7; }\nfn copied(a: A): int { return a.n * 3; }\n"
    TEST_ASSERT_EQUAL_INT64(8008, run_int64(
            COUNTER "fn go(j: J): int { var t = j.r.up(3); return t * 1000 + j.r.n; }\nreturn go(new J());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(10010, run_int64(
            COUNTER "fn go(j: J): int { return j.s.a.up(4); }\nvar j = new J(); return go(j) * 1000 + j.s.a.n;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(35, run_int64(
            COUNTER "fn go(j: J): int { return seen(ref j.r); }\nreturn go(new J());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(42, run_int64(
            COUNTER "fn go(j: J): int { return seen(ref j.s.a); }\nreturn go(new J());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(15, run_int64(
            COUNTER "fn go(j: J): int { return copied(j.r); }\nreturn go(new J());\n", 0u));
#undef COUNTER
}

static void test_compound_assignment_through_reference_properties(void) {
#define NUMBERS \
    "class N { var c: int; pub property r: ref int { get { return ref this.c; } }\n" \
    "  pub @constructor() { this.c = 3; } pub fn now(): int { return this.c; } }\n"
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            NUMBERS "fn go(n: N): int { n.r += 2; return n.now(); }\nreturn go(new N());\n", 0u));
    TEST_ASSERT_EQUAL_INT64(4141, run_int64(
            NUMBERS "fn go(n: N): int { n.r = 8; n.r *= n.r - 2; n.r -= 8; return (n.r += 1) * 100 + n.now(); }\n"
            "return go(new N());\n", 0u));
#undef NUMBERS
}

static void test_reference_properties_of_the_base_class(void) {
#define BASE_AND_CLASS(body) \
    "struct P { pub var n: int; pub @constructor(n: int) { this.n = n; }\n" \
    "  pub fn up(k: int): int { this.n = this.n + k; return this.n; } }\n" \
    "class N { var p: P; pub @constructor() { this.p = init P(4); } pub fn now(): int { return this.p.n; }\n" \
    "  pub virtual property c: ref int { get { return ref this.p.n; } }\n" \
    "  pub virtual property r: ref P { get { return ref this.p; } }\n" \
    "  pub virtual property q: P { get { return this.p; } set { this.p = value; } } }\n" \
    "class M : N { var o: P; pub @constructor() super() { this.o = init P(100); }\n" \
    "  pub override property c: ref int { get { return ref this.o.n; } }\n" \
    "  pub override property r: ref P { get { return ref this.o; } }\n" \
    "  pub override property q: P { get { return this.o; } set { this.o = value; } }\n" \
    "  pub fn go(): int { " body " return this.now() * 1000 + this.o.n; } }\nreturn (new M()).go();\n"
    TEST_ASSERT_EQUAL_INT64(9100, run_int64(BASE_AND_CLASS("super.c = 9;"), 0u));
    TEST_ASSERT_EQUAL_INT64(7100, run_int64(BASE_AND_CLASS("super.c += 3;"), 0u));
    TEST_ASSERT_EQUAL_INT64(13100, run_int64(BASE_AND_CLASS("super.r.n += 9;"), 0u));
    TEST_ASSERT_EQUAL_INT64(13100, run_int64(BASE_AND_CLASS("super.q.n += 9;"), 0u));
    TEST_ASSERT_EQUAL_INT64(9100, run_int64(BASE_AND_CLASS("super.r.up(5);"), 0u));
#undef BASE_AND_CLASS
}

static void test_closures_use_reference_parameters(void) {
#define STRUCT_AND_BUMP \
    "struct P { pub var n: int; pub @constructor(n: int) { this.n = n; }\n" \
    "  pub fn up(k: int): int { this.n = this.n + k; return this.n; }\n" \
    "  pub const fn times(k: int): int { return this.n * k; } }\n" \
    "fn bump(x: ref int): int { x = x + 1; return x; }\n"
    TEST_ASSERT_EQUAL_INT64(70707, run_int64(
            "fn go(x: ref int): int { var f = fn(k: int): int { x = x + k; return x; }; var t = f(2);\n"
            "  return t * 100 + x; }\nvar a = 5; return go(ref a) * 100 + a;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(90909, run_int64(
            STRUCT_AND_BUMP "fn go(x: ref P): int { x.n = 6; var f = fn(k: int): int { x.n += k; x.up(1); return x.n; };\n"
            "  var t = f(2); return t * 100 + x.n; }\nvar a = init P(5); return go(ref a) * 100 + a.n;\n", 0u));
}

static void test_closures_pass_captured_variables_by_reference(void) {
    TEST_ASSERT_EQUAL_INT64(504, run_int64(
            STRUCT_AND_BUMP "fn go(): int { var c = 3; var f = fn(k: int): int => bump(ref c) + k; var t = f(1);\n"
            "  return t * 100 + c; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(904, run_int64(
            STRUCT_AND_BUMP "fn go(c: int): int { var f = fn(k: int): int {\n"
            "    var g = fn(m: int): int => bump(ref c) + m; return g(k) + c; };\n"
            "  var t = f(1); return t * 100 + c; }\nreturn go(3);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(1049, run_int64(
            STRUCT_AND_BUMP "fn go(): int { var t = 0; for (var v in [3, 5, 8]) {\n"
            "    var f = fn(k: int): int => bump(ref v) + k; t = t * 10 + f(1) + v; } return t; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(404, run_int64(
            STRUCT_AND_BUMP "var c = 3;\nfn go(): int { return bump(ref c); }\nvar t = go(); return t * 100 + c;\n", 0u));
}

static void test_captured_constant_cannot_be_passed_by_reference(void) {
    expect_rejected(
            "fn bump(x: ref int): int { x = x + 1; return x; }\n"
            "fn go(): int { let c = 3; var f = fn(k: int): int => bump(ref c) + k; return f(1); }\nreturn go();\n");
}

static void test_returned_functions_keep_the_variables_they_refer_to(void) {
#define MAKE_ADDER \
    "fn adder(x: ref int): fn(int) -> int { return fn(k: int): int { x = x + k; return x; }; }\n"
    /* The last call replaces the frame of go. */
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            MAKE_ADDER "fn go(): int { var a = 5; var f = adder(ref a); a = 8; return f(1); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(79, run_int64(
            MAKE_ADDER "fn make(): fn(int) -> int { var a = 5; return adder(ref a); }\n"
            "var f = make(); var g = make(); f(1); return f(1) * 10 + g(4);\n", 0u));
#undef MAKE_ADDER
}

static void test_struct_shared_with_a_closure_is_loaded_into_an_unused_slot(void) {
    TEST_ASSERT_EQUAL_INT64(998, run_int64(
            STRUCT_AND_BUMP "fn go(m: ref int, k: int): int { var p = init P(5); if (k > 1) { m -= k; }\n"
            "  var same = fn(): P => p; var r = p.times(2); return r; }\n"
            "var c = 3; return go(ref c, 5) * 100 + c;\n", 0u));
#undef STRUCT_AND_BUMP
}

static void test_function_values_have_a_typed_result(void) {
#define ADDER "fn adder(x: int): fn(int) -> int { return fn(k: int): int { return x + k; }; }\n"
    TEST_ASSERT_EQUAL_INT64(54, run_int64(
            ADDER "fn go(): int { var f = adder(3); var r: int = f(2); f = adder(40); return r + f(9); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(561, run_int64(
            ADDER "fn go(): int { var t: int = adder(3)(2); var fs = [adder(5), adder(0)]; t = t * 10 + fs[0](1);\n"
            "  for (var f in fs) { t = t * 1 + f(0); } return t * 10 + fs[1](0) + 1 - 50; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(39, run_int64(
            "fn pair(x: int): fn(int) -> int[] { return fn(k: int): int[] { return [x, k]; }; }\n"
            "fn go(): int { var f = pair(3); var a = f(9); return a[0] * 10 + a[1]; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(66, run_int64(
            "fn next(): fn(ref int) -> int { return fn(k: ref int): int { k = k + 1; return k; }; }\n"
            "fn go(): int { var d = 5; var f = next(); var r: int = f(ref d); return r * 10 + d; }\nreturn go();\n", 0u));
    expect_rejected(ADDER "fn go(): int { var f = adder(3); return f(\"x\"); }\nreturn go();\n");
    expect_rejected(ADDER "fn go(): int { var f = adder(3); return f(); }\nreturn go();\n");
#undef ADDER
}

static void test_functions_in_members_have_a_typed_result(void) {
    TEST_ASSERT_EQUAL_INT64(482, run_int64(
            "class A { var g: fn(int) -> int; pub @constructor(g: fn(int) -> int) { this.g = g; }\n"
            "  pub property q: fn(int) -> int { get { return this.g; } set { this.g = value; } }\n"
            "  pub fn give(): fn(int) -> int { return this.g; } }\n"
            "fn two(k: int): int { return k * 2; }\n"
            "fn go(): int { var a = new A(fn(k: int): int => k + 1); var t: int = a.give()(3); a.q = two;\n"
            "  return t * 100 + a.q(4) * 10 + a.q(1); }\nreturn go();\n", 0u));
}

static void test_anonymous_function_can_be_assigned(void) {
    TEST_ASSERT_EQUAL_INT64(577, run_int64(
            "fn go(): int { var n = 3; var f = fn(): int => n; n = 5; var a = f(); f = fn(): int { n = n + 1; return n; };\n"
            "  f(); return a * 100 + f() * 10 + n; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(7110, run_int64(
            "class H { pub var f: fn(int) -> int; pub @constructor(n: int) { this.f = fn(k: int): int { return k + n; }; } }\n"
            "fn go(): int { var h = new H(4); var r = h.f(1); h.f = fn(k: int): int => k * 7; var fs = [h.f];\n"
            "  r = r * 10 + fs[0](3); fs[0] = fn(k: int): int => k - 1; return r * 100 + fs[0](11); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(10, run_int64(
            "fn go(): int { var f = fn(k: int): int => k; f = fn(k: int): int { if (k == 0) { return 0; } return k + f(k - 1); };\n"
            "  return f(4); }\nreturn go();\n", 0u));
    expect_rejected("fn go(): int { var f = fn(k: int): int => k; f = fn(k: float): float => k; return f(1); }\nreturn go();\n");
}

static void test_each_loop_round_has_its_own_captured_variables(void) {
    /* One function for each round, for the three kinds of loop, with a change through the function. */
    TEST_ASSERT_EQUAL_INT64(246, run_int64(
            "fn go(): int { var fs = [fn(): int => 0, fn(): int => 0, fn(): int => 0];\n"
            "  for (var i = 0; i < 3; i = i + 1) { var j = i * 2; fs[i] = fn(): int { j = j + 1; return j; }; j = j + 1; }\n"
            "  return fs[0]() * 100 + fs[1]() * 10 + fs[2](); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(123, run_int64(
            "fn go(): int { var fs = [fn(): int => 0, fn(): int => 0, fn(): int => 0]; var i = 0;\n"
            "  for (var x in [1, 2, 3]) { fs[i] = fn(): int => x; i = i + 1; }\n"
            "  return fs[0]() * 100 + fs[1]() * 10 + fs[2](); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(147, run_int64(
            "var fs = [fn(): int => 0, fn(): int => 0, fn(): int => 0]; var i = 0;\n"
            "while (i < 3) { var j = i * 3; fs[i] = fn(): int => j + 1; i = i + 1; }\n"
            "return fs[0]() * 100 + fs[1]() * 10 + fs[2]();\n", 0u));
    /* continue, break and return also end a round. */
    TEST_ASSERT_EQUAL_INT64(203, run_int64(
            "fn go(): int { var fs = [fn(): int => 0, fn(): int => 0, fn(): int => 0];\n"
            "  for (var i = 0; i < 9; i = i + 1) { var j = i + 2; fs[i] = fn(): int => j; if (i == 0) { continue; }\n"
            "    if (i == 1) { fs[1] = fs[2]; break; } j = 9; }\n"
            "  var z = 7; return fs[0]() * 100 + fs[1]() * 10 + z - 4; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(35, run_int64(
            "fn make(n: int): fn() -> int { while (true) { var j = n; var f = fn(): int { j = j + 1; return j; };\n"
            "  if (n > 1) { return f; } n = n + 1; } return fn(): int => 0; }\n"
            "fn go(): int { var a = make(1); var b = make(4); return a() * 10 + b(); }\nreturn go();\n", 0u));
    /* Functions of one round share its variables, and the variables outside the body stay shared by all rounds. */
    TEST_ASSERT_EQUAL_INT64(1310, run_int64(
            "class P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
            "fn go(): int { var gs = [fn(): int => 0, fn(): int => 0]; var sum = 0;\n"
            "  for (var i = 0; i < 2; i = i + 1) { var p = new P(i); var k = i;\n"
            "    var up = fn(): int { k = k + 1; p.x = p.x + 10; sum = sum + 1; return k; }; up(); up();\n"
            "    gs[i] = fn(): int => k + p.x; }\n"
            "  return gs[0]() * 50 + gs[1]() * 8 + sum + 14; }\nreturn go();\n", 0u));
}

static void test_using_blocks_close_only_their_own_resource(void) {
    /* Functions keep their variables when a block that uses a resource ends. */
    TEST_ASSERT_EQUAL_INT64(99, run_int64(
            "class R { pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { this.n = 0; } }\n"
            "fn go(): int {\n"
            "  var n = 1; var f = fn(): int => n; using (new R(3)) { n = 4; } n = n + 5; return f() * 10 + n; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(1515, run_int64(
            "class R { pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { this.n = 0; } }\n"
            "fn go(): int {\n"
            "  var n = 1; var f = fn(): int { n = n + 1; return n; }; for (var i = 0; i < 2; i = i + 1) { using (new R(3)) { n = n + 3; f(); } } n = n + 5; return f() * 100 + n; }\n"
            "return go();\n", 0u));
    /* A function that is called inside the block does not close the resource. */
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "class R { pub static var closed: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { R.closed = R.closed * 10 + this.n; } }\n"
            "fn go(): int {\n"
            "  var a = 0; using (new R(3)) { var f = fn(): int => 1; f(); a = R.closed; } return a * 100 + R.closed; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(443, run_int64(
            "class R { pub static var closed: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { R.closed = R.closed * 10 + this.n; } }\n"
            "fn go(): int {\n"
            "  var a = 0; using (new R(3)) { var f = fn(k: int): int { using (new R(4)) { return k; } }; f(1); a = R.closed; } return a * 100 + R.closed; }\n"
            "return go();\n", 0u));
    /* Nested blocks: a string, a struct, and a resource after a struct variable. */
    TEST_ASSERT_EQUAL_INT64(40108, run_int64(
            "class U { pub static var c: int = 1; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = (U.c * 3 + this.n) % 1009; } }\n"
            "fn go(k: int): int {\n"
            "  using (new U(5)) { using (\"x\") { k = k + 1; } k = k * 100 + U.c; } return k * 100 + U.c; }\n"
            "return go(3);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(40108, run_int64(
            "class U { pub static var c: int = 1; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = (U.c * 3 + this.n) % 1009; } }\n"
            "struct R { pub var n: int; pub var m: int; pub @constructor(n: int) { this.n = n; this.m = 1; } }\n"
            "fn go(k: int): int {\n"
            "  using (new U(5)) { using (init R(2)) { k = k + 1; } k = k * 100 + U.c; } return k * 100 + U.c; }\n"
            "return go(3);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(50520, run_int64(
            "class U { pub static var c: int = 1; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = (U.c * 3 + this.n) % 1009; } }\n"
            "struct S { pub var a: int; pub var b: int; pub @constructor(a: int, b: int) { this.a = a; this.b = b; } }\n"
            "fn go(k: int): int {\n"
            "  var s = init S(k, 2); using (new U(5)) { using (new U(2)) { k = k + s.b; } k = k * 100 + U.c; } return k * 100 + U.c; }\n"
            "return go(3);\n", 0u));
}

#define FAILING_RESOURCE \
    "class U { pub static var c: int = 1; pub var n: int; pub @constructor(n: int) { this.n = n; }\n" \
    "    pub @close(error: object) { U.c = U.c * 10 + this.n; if (this.n == 2) { this.n = 1 / (this.n - 2); } } }\n"

static void test_errors_of_close_methods_can_be_caught(void) {
    /* The error ends the blocks around it, and they close their resources. */
    TEST_ASSERT_EQUAL_INT64(11101321, run_int64(
            FAILING_RESOURCE "fn go(): int { var k = 0;\n"
            "  try { using (new U(1)) { using (new U(2)) { using (new U(3)) { k = 1; } } } }\n"
            "  catch (e) { k = k + 10; } finally { k = k + 100; } return k * 100000 + U.c; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(42101142, run_int64(
            FAILING_RESOURCE "fn go(): int { var k = 0;\n"
            "  try { using (new U(1)) { k = 1; } } catch (e) { k = 5; }\n"
            "  finally { using (new U(4)) { k = k + 100; } try { using (new U(2)) { k = k + 20; } } catch (e) { k = k + 300; } }\n"
            "  return k * 100000 + U.c; }\nreturn go();\n", 0u));
    /* In a loop, and thrown while a value is returned. */
    TEST_ASSERT_EQUAL_INT64(309046, run_int64(
            "class U { pub static var c: int = 1; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c + 10 / this.n; } }\n"
            "fn go(n: int): int { var k = 0; for (var i = 0; i < n; i = i + 1) {\n"
            "  try { using (new U(i % 3)) { k = k + 1; } } catch (e) { k = k + 100; } } return k * 1000 + U.c; }\nreturn go(9);\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(712, run_int64(
            FAILING_RESOURCE "fn one(): int { using (new U(2)) { return 5; } return 6; }\n"
            "fn go(): int { try { return one(); } catch (e) { return 700 + U.c; } }\nreturn go();\n", 0u));
}

static void test_leaving_a_try_block_removes_its_handler(void) {
    /* The later error belongs to the outer catch clause, not to the block that the loop left. */
    TEST_ASSERT_EQUAL_INT64(110, run_int64(
            "fn go(z: int): int { var r = 0;\n"
            "  try { while (true) { try { r = r + 10; break; } catch (e) { r = r + 1; } } r = r + 10 / z; }\n"
            "  catch (e) { r = r + 100; } return r; }\nreturn go(0);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(130, run_int64(
            "fn go(z: int): int { var r = 0;\n"
            "  try { for (var i = 0; i < 3; i = i + 1) { try { r = r + 10; continue; } catch (e) { r = r + 1; } } r = r + 10 / z; }\n"
            "  catch (e) { r = r + 100; } return r; }\nreturn go(0);\n", 0u));
    /* Out of a catch clause. */
    TEST_ASSERT_EQUAL_INT64(110, run_int64(
            "fn go(z: int): int { var r = 0;\n"
            "  try { while (true) { try { r = r + 10 / z; } catch (e) { r = r + 10; break; } } r = r + 10 / z; }\n"
            "  catch (e) { r = r + 100; } return r; }\nreturn go(0);\n", 0u));
}

static void test_blocks_are_left_from_the_inside_out(void) {
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; } }\n"
            "fn go(): int { for (var i = 0; i < 3; i = i + 1) { using (new U(1)) { try { break; } finally { U.c = U.c * 10 + 2; } } }\n"
            "  return U.c; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(2121, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; } }\n"
            "fn go(): int { for (var i = 0; i < 2; i = i + 1) { using (new U(1)) { try { continue; } finally { U.c = U.c * 10 + 2; } } }\n"
            "  return U.c; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(3412, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; } }\n"
            "fn go(): int { while (true) { try { using (new U(1)) { try { using (new U(3)) { break; } }\n"
            "  finally { U.c = U.c * 10 + 4; } } } finally { U.c = U.c * 10 + 2; } } return U.c; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(73412, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; } }\n"
            "fn go(): int { try { using (new U(1)) { try { using (new U(3)) { return 7; } }\n"
            "  finally { U.c = U.c * 10 + 4; } } } finally { U.c = U.c * 10 + 2; } return 8; }\nreturn go() * 10000 + U.c;\n", 0u));
}

static void test_errors_while_blocks_are_left_reach_the_next_catch(void) {
    /* The value is on its way out when the resource between the two try statements fails to close. */
    TEST_ASSERT_EQUAL_INT64(600297, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; U.c = U.c + 0 / (9 - this.n); } }\n"
            "fn go(): int { try { using (new U(9)) { try { return 5; } finally { U.c = U.c * 10 + 2; } } }\n"
            "  catch (e) { U.c = U.c * 10 + 7; } return 6; }\nreturn go() * 100000 + U.c;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(600297, run_int64(
            "class U { pub static var c: int = 0; pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
            "    pub @close(error: object) { U.c = U.c * 10 + this.n; U.c = U.c + 0 / (9 - this.n); } }\n"
            "fn go(): int { while (true) { try { using (new U(9)) { try { break; } finally { U.c = U.c * 10 + 2; } } }\n"
            "  catch (e) { U.c = U.c * 10 + 7; return 6; } } return 5; }\nreturn go() * 100000 + U.c;\n", 0u));
}

static void test_struct_slots_do_not_depend_on_the_place_of_a_return(void) {
    /* The number of additions moves the place behind the finally block through the numbers of the slots that follow. */
    for (int count = 0; count < 12; count++) {
        char source[2048];
        size_t length = (size_t)snprintf(
                source, sizeof(source), "%s",
                "struct S { pub var a: int; pub var b: int; pub @constructor(a: int, b: int) { this.a = a; this.b = b; }\n"
                "    pub property w: int { get { return this.a - this.b; } } }\n"
                "var m = init S(9, 2);\nfn go(k: int): int {\n");

        for (int index = 0; index < count; index++) {
            length += (size_t)snprintf(source + length, sizeof(source) - length, "  k = k + 1;\n");
        }
        length += (size_t)snprintf(source + length, sizeof(source) - length, "%s",
                                   "  try { if (k > 60) { return k; } } finally { k = k + 1; }\n");
        for (int index = 0; index < 10; index++) {
            length += (size_t)snprintf(source + length, sizeof(source) - length, "  var v%d = m.w;\n", index);
        }
        (void)snprintf(source + length, sizeof(source) - length, "%s", "  return v0 + v9; }\nreturn go(0);\n");
        TEST_ASSERT_EQUAL_INT64(14, run_int64(source, 0u));
    }
}

static void test_generic_functions_take_functions(void) {
    TEST_ASSERT_EQUAL_INT64(5, run_int64(
            "fn app<T>(f: fn(T) -> T, x: T): T { return f(x); }\nreturn app<int>(fn(k: int): int { return k + 1; }, 4);\n", 0u));
    /* The type arguments can come from the function alone. */
    TEST_ASSERT_EQUAL_INT64(91, run_int64(
            "fn fold<T, A>(xs: T[], a: A, f: fn(A, T) -> A): A { var r = a; for (var x in xs) { r = f(r, x); } return r; }\n"
            "return fold([1, 2, 3], 10, fn(a: int, x: int): int { return a * 2 + x; });\n", 0u));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "fn app<T>(f: fn(int) -> T): T { return f(2); }\n"
            "return app(fn(k: int): string { return k > 1 ? \"y\" : \"n\"; }) == \"y\" ? 1 : 0;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "struct P { pub var a: int; pub @constructor(a: int) { this.a = a; } }\n"
            "class L<T> { pub var v: T; pub @constructor(v: T) { this.v = v; }\n"
            "    pub fn map(f: fn(T) -> T): T { this.v = f(this.v); return this.v; } }\n"
            "var b = new L<P>(init P(20)); return b.map(fn(p: P): P { return init P(p.a + 1); }).a;\n", 0u));
    /* A generic function can return a function that uses its type parameters. */
    TEST_ASSERT_EQUAL_INT64(7, run_int64(
            "fn twice<T>(f: fn(T) -> T): fn(T) -> T { return fn(x: T): T { return f(f(x)); }; }\n"
            "var g = twice<int>(twice<int>(fn(k: int): int { return k + 1; })); return g(3);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(21, run_int64(
            "class B<T> { pub var f: fn(T) -> T; pub @constructor(f: fn(T) -> T) { this.f = f; } }\n"
            "var b = new B<int>(fn(k: int): int { return k * 2; }); b.f = fn(k: int): int { return k * 3; }; return b.f(7);\n", 0u));
    TEST_ASSERT_EQUAL_INT64(211, run_int64(
            "fn id<T>(x: T?): int { return x == null ? 1 : 2; }\n"
            "var a: int? = 3; var b: int? = null; return id<int>(a) * 100 + id<int>(b) * 10 + id<int>(null);\n", 0u));
    expect_rejected("fn app<T, U>(f: fn(T) -> T, g: fn(U) -> U): int { f = g; return 1; }\n"
                    "return app<int, float>(fn(k: int): int { return k; }, fn(k: float): float { return k; });\n");
    expect_rejected("fn len<T>(xs: T[], ys: T[]): int { return xs.length; }\nreturn len([1, 2], [\"a\"]);\n");
    expect_rejected("fn app<T>(f: fn(T) -> T, x: T): T { return f(x); }\nreturn app<int>(fn(k: float): float { return k; }, 4);\n");
    expect_rejected("fn app<T>(f: fn(T) -> T, x: T): T { return f(x); }\nreturn app(fn(k: int, j: int): int { return k; }, 4);\n");
}

static void test_break_does_not_leave_a_function(void) {
    expect_rejected("fn go(): int { while (true) { var f = fn(): int { break; return 1; }; return f(); } return 2; }\nreturn go();\n");
}

static void test_same_constant_can_be_assigned_again(void) {
    /* A function changed the variable since it last got this constant. */
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "fn go(): int { var c = 3; var f = fn(): int { c = c + 5; return c; }; f(); c = 3; return c; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(83, run_int64(
            "fn h(x: ref int, k: int): int { x = x + k; return k; }\n"
            "fn go(): int { var c = 3; h(ref c, 5); var d = c; c = 3; return d * 10 + c; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "fn h(x: ref int, k: int): int { x = x + k; return k; }\n"
            "var c = 3;\n"
            "h(ref c, 5);\n"
            "c = 3;\n"
            "return c;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(3, run_int64(
            "var c = 3;\n"
            "var f = fn(): int { c = c + 5; return c; };\n"
            "f();\n"
            "c = 3;\n"
            "return c;\n", 0u));
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "fn h(x: ref int, k: int): int { x = x + k; return k; }\n"
            "fn go(): int { var c = 3; h(ref c, 5); c = 3; h(ref c, 1); return c; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            "fn h(x: ref int, k: int): int { x = x + k; return k; }\n"
            "fn go(): int {\n"
            "  var b = true; var c = 3.5; var t = \"x\"; var r = fn(x: ref bool, y: ref float, z: ref string): int { x = false; y = 1.0; z = \"q\"; return 1; };\n"
            "  r(ref b, ref c, ref t); b = true; c = 3.5; t = \"x\"; return b && c > 3.0 && t == \"x\" ? 1 : 0; }\n"
            "return go();\n", 0u));
}

static void test_returned_function_has_the_declared_type(void) {
    expect_rejected(
            "fn make(): fn(int) -> int { return fn(k: float): float { return k; }; }\nvar f = make(); return f(4);\n");
    TEST_ASSERT_EQUAL_INT64(4, run_int64(
            "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "class D: C { pub @constructor(n: int) super(n) { } }\n"
            "fn make(): fn(int) -> C { return fn(k: int): C { return new D(k); }; }\n"
            "var f = make(); return f(4).n;\n", 0u));
}

static void test_function_value_can_take_more_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            "fn sum(a: int, ...b: int[]): int { var t = a; for (var x in b) { t = t + x; } return t; }\n"
            "fn go(): int { var fs = [sum]; return <int> fs[0](1, 2, 3); }\nreturn go();\n", 0u));
}

#define PAIR_AND_READERS \
    "struct P { pub var a: int; pub var b: int; pub @constructor(a: int, b: int) { this.a = a; this.b = b; } }\n" \
    "fn first(p: ref readonly P): int { return p.a; }\n" \
    "fn grow(p: scoped ref P, k: int): int { p.a = p.a + k; return p.a; }\n" \
    "fn sum(p: in P): int { return p.a * 10 + p.b; }\n"

static void test_function_types_keep_how_parameters_are_passed(void) {
    TEST_ASSERT_EQUAL_INT64(388084, run_int64(
            PAIR_AND_READERS "fn use(f: fn(ref readonly P) -> int, p: ref readonly P): int { return f(ref p); }\n"
            "fn go(): int { var p = init P(3, 4); var f = first; var g = grow; var h: fn(in P) -> int = sum;\n"
            "  return ((f(ref p) * 10 + g(ref p, 5)) * 10 + use(first, ref p)) * 1000 + h(p); }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(17, run_int64(
            "fn make(k: int): fn(scoped ref readonly int) -> int { return fn(p: scoped ref readonly int): int => p + k; }\n"
            "fn go(): int { var c = 3; var f = make(10); return f(ref c) + make(1)(ref c); }\nreturn go();\n", 0u));
}

static void test_functions_in_arrays_take_references(void) {
    TEST_ASSERT_EQUAL_INT64(84, run_int64(
            PAIR_AND_READERS "fn go(): int { var fs = [grow]; var p = init P(3, 4); fs[0](ref p, 5); return [sum][0](p); }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(44, run_int64(
            "fn go(): int { var fs = [fn(p: ref int): int { p = p + 1; return p; }]; var c = 3; var i = 0;\n"
            "  var r = fs[i](ref c); return r * 10 + c; }\nreturn go();\n", 0u));
}

static void test_function_types_with_other_references_do_not_match(void) {
    expect_rejected(PAIR_AND_READERS "fn set(p: ref P): int { p.a = 9; return 1; }\n"
                    "fn use(f: fn(ref readonly P) -> int): int { var p = init P(1, 2); return f(ref p); }\nreturn use(set);\n");
    expect_rejected("fn set(p: scoped ref int): int { p = 9; return 1; }\nvar f: fn(ref int) -> int = set; return 1;\n");
#undef PAIR_AND_READERS
}

#define CONSTRUCTORS_WITH_REFERENCES \
    "class K { pub var n: int; pub @constructor(x: ref int, y: int = 4) { this.n = x + y; x = x * 2; } }\n" \
    "class L: K { pub @constructor(x: ref int) super(ref x, 1) { x = x + 5; } }\n" \
    "struct S { pub var n: int; pub @constructor(y: int, x: ref int) { this.n = x + y; x = x + 1; } }\n"

static void test_constructors_change_reference_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(70614, run_int64(
            CONSTRUCTORS_WITH_REFERENCES
            "fn go(): int { var c = 3; var k = new K(ref c); return k.n * 10000 + c * 100 + init S(8, ref c).n; }\n"
            "return go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(411, run_int64(
            CONSTRUCTORS_WITH_REFERENCES
            "fn go(): int { var a: int[] = [1, 3]; return new L(ref a[1]).n * 100 + a[1]; }\nreturn go();\n", 0u));
    TEST_ASSERT_EQUAL_INT64(50708, run_int64(
            CONSTRUCTORS_WITH_REFERENCES
            "var g = 3;\nvar s = init S(2, ref g);\n"
            "fn go(): int { var c = 3; var f = fn(k: int): int { return init S(k, ref c).n; }; return f(4) * 100 + c * 2; }\n"
            "return s.n * 10000 + go();\n", 0u));
}

static void test_constructors_fill_out_arguments(void) {
    TEST_ASSERT_EQUAL_INT64(89, run_int64(
            "class K { pub @constructor(x: out int) { x = 8; } }\n"
            "struct S { pub var n: int; pub @constructor(x: out int) { x = 9; this.n = 1; } }\n"
            "fn go(): int { var a: int; var b: int; var k = new K(out a); var s = init S(out b); return a * 10 + b; }\n"
            "return go();\n", 0u));
}

static void test_constructor_references_need_the_marker(void) {
    expect_rejected(
            CONSTRUCTORS_WITH_REFERENCES "fn go(): int { var c = 3; return new K(c).n; }\nreturn go();\n");
    expect_rejected(
            CONSTRUCTORS_WITH_REFERENCES "fn go(): int { var c = 3; return new K(ref c, ref c).n; }\nreturn go();\n");
    expect_rejected(
            CONSTRUCTORS_WITH_REFERENCES "fn go(): int { var c = 3.5; return new K(ref c).n; }\nreturn go();\n");
}

/* A payload that is not a number or bool needs a whole value, not only the size of a pointer. */
static void test_unions_store_objects_and_structs(void) {
    const char *source =
            "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "struct P { pub var a: int; pub var b: int; pub @constructor(a: int, b: int) { this.a = a; this.b = b; } }\n"
            "union U { Object(c: C); Values(xs: int[], p: P); Call(f: fn(int) -> int); Maybe(n: int?); Inner(u: U); None; }\n"
            "fn value(u: U): int { switch (u) {\n"
            "    (U.Object(c)) { return c.n; } (U.Values(xs, p)) { return xs[1] * 10 + p.b; }\n"
            "    (U.Call(f)) { return f(4); } (U.Maybe(n)) { if (n == null) { return 1; } return 2; }\n"
            "    (U.Inner(i)) { return value(i) + 1; } () { return 0; } } return -1; }\n"
            "var object = U.Object(new C(5));\n"
            "var inner = U.Inner(object);\n"
            "return value(object) * 1000000 + value(U.Values([3, 4], init P(1, 2))) * 10000 +\n"
            "       value(U.Call(fn(k: int): int => k * 2)) * 1000 + value(U.Maybe(null)) * 100 + value(inner) * 10 + value(U.None);\n";

    TEST_ASSERT_EQUAL_INT64(5428160, run_int64(source, 0u));
    TEST_ASSERT_EQUAL_INT64(5428160, run_int64(source, 8u));
}

/* A switch on a reference to a union must load the union first. */
static void test_unions_are_matched_through_references_and_closures(void) {
    TEST_ASSERT_EQUAL_INT64(4096, run_int64(
            "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
            "union U { A(c: C); B; }\n"
            "fn take(u: ref U): int { var copy = u; switch (u) { (U.A(c)) { u = U.B; return c.n; } () { return 0; } } return -1; }\n"
            "fn next(): fn() -> int { var u = U.B;\n"
            "    return fn(): int { switch (u) { (U.A(c)) { u = U.A(new C(c.n + 3)); return c.n; } () { u = U.A(new C(3)); return 0; } } return -1; }; }\n"
            "var u = U.A(new C(4));\n"
            "fn seen(): int { switch (u) { (U.A(c)) { return c.n; } () { return 9; } } return -1; }\n"
            "var first = take(ref u);\n"
            "var f = next(); f(); f();\n"
            "return first * 1000 + take(ref u) * 100 + seen() * 10 + f();\n",
            0u));
}

#define NULLABLE_POINT \
    "struct P { pub var a: int; pub var b: int; pub @constructor(a: int, b: int = 2) { this.a = a; this.b = b; } " \
    "pub fn add(k: int): int { this.a = this.a + k; return this.a; } }\n"

/* A nullable struct keeps null: as an argument, a variable, a field, a result, in a closure and through a
 * reference. */
static void test_nullable_structs_hold_null(void) {
    TEST_ASSERT_EQUAL_INT64(53, run_int64(
            NULLABLE_POINT
            "fn f(u: P?): int { if (u == null) { return 5; } return u.a; }\n"
            "return f(null) * 10 + f(init P(3));\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(22, run_int64(
            NULLABLE_POINT
            "fn f(k: int): P? { if (k == 0) { return null; } return init P(k); }\n"
            "var s = 0; for (var i = 0; i < 4; i = i + 1) { var q = f(i % 2); if (q != null) { s = s + q.a; } else { s = s + 10; } } return s;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(82, run_int64(
            NULLABLE_POINT
            "struct Q { pub var p: P?; pub @constructor(p: P?) { this.p = p; } }\n"
            "var z: P? = null; var s = init Q(z); if (s.p == null) { s.p = init P(8); }\n"
            "var t = s; t.p.a = 2; return s.p.a * 10 + t.p.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(46, run_int64(
            NULLABLE_POINT
            "var u: P? = null; var f = fn(): int { if (u == null) { return 4; } return u.a; };\n"
            "var a = f(); u = init P(6); return a * 10 + f();\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(1, run_int64(
            NULLABLE_POINT
            "fn f(u: ref P?): void { u = null; }\n"
            "var u: P? = init P(3); f(ref u); if (u == null) { return 1; } return 0;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(6, run_int64(
            NULLABLE_POINT
            "var u: P? = null; try { u.a = 4; } catch (e: Error) { return 6; } return 7;\n",
            0u));
}

/* Two variables with the same nullable struct are changed independently. */
static void test_nullable_structs_are_copied_values(void) {
    TEST_ASSERT_EQUAL_INT64(35, run_int64(
            NULLABLE_POINT
            "var u: P? = init P(3); var v = u; v.a = 5; return u.a * 10 + v.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(58, run_int64(
            NULLABLE_POINT
            "var u: P? = init P(3); var t = u; u.add(1); u.add(1); t.add(5); return u.a * 10 + t.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(113, run_int64(
            NULLABLE_POINT
            "fn f(u: ref P?): void { if (u != null) { u.a = 9; u.add(2); } }\n"
            "var v: P? = init P(3); var w = v; f(ref v); return v.a * 10 + w.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(73, run_int64(
            NULLABLE_POINT
            "class H { pub var p: P?; pub @constructor(p: P?) { this.p = p; } }\n"
            "var h = new H(init P(3)); var q = h.p; h.p.add(4); return h.p.a * 10 + q.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(339, run_int64(
            NULLABLE_POINT
            "var p = init P(3); var u: P? = p; var v: P? = null; v = p; p.a = 9; return u.a * 100 + v.a * 10 + p.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(83, run_int64(
            NULLABLE_POINT
            "struct Q { pub var p: P?; pub @constructor(p: P?) { this.p = p; } }\n"
            "var s: Q? = init Q(<P?> init P(3)); var t = s; s.p.add(5); return s.p.a * 10 + t.p.a;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(48, run_int64(
            NULLABLE_POINT
            "class D { pub var q: P?; pub property v: P? { get { return this.q; } set { this.q = value; } } pub @constructor() { this.q = null; } }\n"
            "var d = new D(); if (d.v == null) { d.v = init P(4); } var x = d.v; d.v.a = 8; return x.a * 10 + d.v.a;\n",
            0u));
}

/* A setter called in a loop gets null and not the struct of the round before. */
static void test_null_reaches_a_setter_in_a_loop(void) {
    TEST_ASSERT_EQUAL_INT64(1030, run_int64(
            NULLABLE_POINT
            "struct D { pub var q: P?; pub property v: P? { get { return this.q; } set { this.q = value; } } pub @constructor(q: P?) { this.q = q; } }\n"
            "var d = init D(<P?> init P(4)); var s = 0;\n"
            "for (var i = 0; i < 4; i = i + 1) { d.v = i % 2 == 0 ? <P?> init P(i) : null;\n"
            "    if (d.v != null) { s = s * 10 + d.v.a + 1; } else { s = s * 10; } } return s;\n",
            0u));
}

/* Unions can be null in the same places. */
static void test_nullable_unions_hold_null(void) {
    TEST_ASSERT_EQUAL_INT64(537, run_int64(
            NULLABLE_POINT
            "union U { A(n: int); B(p: P); C(xs: int[]); D; }\n"
            "fn f(u: U?): int { if (u == null) { return 5; } switch (u) { (U.A(n)) { return n; } (U.B(p)) { return p.a; } () { return 1; } } return 0; }\n"
            "return f(null) * 100 + f(U.A(3)) * 10 + f(U.B(init P(7)));\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(9, run_int64(
            NULLABLE_POINT
            "union U { A(n: int); B(p: P); C(xs: int[]); D; }\n"
            "class H { pub var u: U?; pub @constructor(u: U?) { this.u = u; } }\n"
            "var h = new H(null); if (h.u == null) { h.u = U.C([8, 9]); } var w = h.u;\n"
            "if (w != null) { switch (w) { (U.C(xs)) { return xs[1]; } () { return 1; } } } return 0;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(34, run_int64(
            NULLABLE_POINT
            "union U { A(n: int); B(p: P); C(xs: int[]); D; }\n"
            "var u: U? = U.A(3); var f = fn(): int { if (u == null) { return 4; } switch (u) { (U.A(n)) { return n; } () { return 1; } } return 0; };\n"
            "var a = f(); u = null; return a * 10 + f();\n",
            0u));
}

#define STRUCT_WITH_UNION \
    "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n" \
    "union U { A(c: C); D(a: int, b: int, c: int, d: int); N(c: C?); T(s: string, x: int); Z; }\n" \
    "struct W { pub var k: int; pub var u: U; pub @constructor(u: U, k: int) { this.k = k; this.u = u; } }\n" \
    "fn val(u: U): int { switch (u) { (U.A(c)) { return c.n; } (U.D(a, b, c, d)) { return a + b + c + d; } (U.N(c)) { if (c == null) { return 7; } return c.n; } (U.T(s, x)) { return s.length + x; } () { return 0; } } return -1; }\n" \
    "fn mk(i: int): U { if (i == 0) { return U.A(new C(41)); } if (i == 1) { return U.D(17, 18, 17, 18); } if (i == 2) { return U.N(new C(5)); } if (i == 3) { return U.T(\"abc\", 9); } if (i == 4) { return U.N(null); } return U.Z; }\n"

/* The variants of a union use the same bytes, also when the union is a field of a struct. */
static void test_structs_hold_unions_with_several_objects(void) {
    TEST_ASSERT_EQUAL_INT64(135 + 15, run_int64(
            STRUCT_WITH_UNION
            "var t = 0; for (var i = 0; i < 6; i = i + 1) { var w = init W(mk(i), i); var x = w; w.u = U.Z; t = t + val(x.u) + x.k + val(w.u); } return t;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(135 + 15, run_int64(
            STRUCT_WITH_UNION
            "var w = init W(U.Z, 0); var t = 0; for (var i = 0; i < 6; i = i + 1) { w = init W(mk(i), i); var ws: W[] = [w, w]; ws[0] = ws[1]; t = t + val(ws[0].u) + ws[1].k; } return t;\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(70 * 1000 + 100, run_int64(
            STRUCT_WITH_UNION
            "struct V { pub var w: W; pub var c: C; pub @constructor(w: W) { this.w = w; this.c = new C(3); } }\n"
            "fn f(v: V): V { v.w.u = U.N(new C(100)); return v; }\n"
            "var v = init V(init W(mk(1), 2)); var q = f(v); return val(v.w.u) * 1000 + val(q.w.u);\n",
            0u));
}

static void test_returned_unions_are_changed_by_reference(void) {
    TEST_ASSERT_EQUAL_INT64(4151, run_int64(
            STRUCT_WITH_UNION
            "fn add(u: ref U): void { u = U.A(new C(val(u) + 10)); }\n"
            "var u = mk(0); var before = u; add(ref u); return val(before) * 100 + val(u);\n",
            0u));
    TEST_ASSERT_EQUAL_INT64(24, run_int64(
            STRUCT_WITH_UNION
            "fn add(u: ref U): void { u = U.A(new C(val(u) + 12)); }\n"
            "var u = mk(5); for (var i = 2; i < 4; i = i + 1) { u = mk(i); add(ref u); } return val(u);\n",
            0u));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_struct_arguments_keep_their_values);
    RUN_TEST(test_nested_plain_struct_before_a_string);
    RUN_TEST(test_new_after_an_early_return_makes_its_own_class);
    RUN_TEST(test_member_results_when_the_stack_moves);
    RUN_TEST(test_native_method_calls_when_the_stack_moves);
    RUN_TEST(test_script_accessors_when_the_stack_moves);
    RUN_TEST(test_constants_are_loaded_again_after_a_paired_reset);
    RUN_TEST(test_generic_structs_hold_any_type);
    RUN_TEST(test_reused_slots_do_not_pass_an_old_struct);
    RUN_TEST(test_nested_calls_keep_later_struct_arguments);
    RUN_TEST(test_methods_change_struct_fields);
    RUN_TEST(test_const_methods_view_their_struct);
    RUN_TEST(test_generic_struct_views_and_changed_parameters);
    RUN_TEST(test_struct_arguments_after_a_string);
    RUN_TEST(test_struct_arrays);
    RUN_TEST(test_methods_change_array_elements);
    RUN_TEST(test_struct_properties);
    RUN_TEST(test_assignment_values);
    RUN_TEST(test_generic_bodies_call_methods_of_generic_instances);
    RUN_TEST(test_interface_calls_reach_the_class_of_the_object);
    RUN_TEST(test_casts_keep_or_convert_the_value);
    RUN_TEST(test_array_elements_read_from_a_struct);
    RUN_TEST(test_reference_parameters_in_ordinary_code);
    RUN_TEST(test_assigned_variables_keep_their_declared_type);
    RUN_TEST(test_struct_arguments_passed_by_reference);
    RUN_TEST(test_struct_reference_call_keeps_the_enclosing_expression);
    RUN_TEST(test_names_end_with_their_block);
    RUN_TEST(test_calls_of_lambdas_inside_lambdas);
    RUN_TEST(test_references_to_fields_of_nested_structs);
    RUN_TEST(test_references_need_writable_members);
    RUN_TEST(test_members_declared_after_a_property);
    RUN_TEST(test_changes_through_struct_properties);
    RUN_TEST(test_methods_and_readonly_arguments_through_reference_properties);
    RUN_TEST(test_compound_assignment_through_reference_properties);
    RUN_TEST(test_reference_properties_of_the_base_class);
    RUN_TEST(test_closures_use_reference_parameters);
    RUN_TEST(test_closures_pass_captured_variables_by_reference);
    RUN_TEST(test_captured_constant_cannot_be_passed_by_reference);
    RUN_TEST(test_function_values_have_a_typed_result);
    RUN_TEST(test_functions_in_members_have_a_typed_result);
    RUN_TEST(test_anonymous_function_can_be_assigned);
    RUN_TEST(test_each_loop_round_has_its_own_captured_variables);
    RUN_TEST(test_using_blocks_close_only_their_own_resource);
    RUN_TEST(test_errors_of_close_methods_can_be_caught);
    RUN_TEST(test_leaving_a_try_block_removes_its_handler);
    RUN_TEST(test_blocks_are_left_from_the_inside_out);
    RUN_TEST(test_errors_while_blocks_are_left_reach_the_next_catch);
    RUN_TEST(test_struct_slots_do_not_depend_on_the_place_of_a_return);
    RUN_TEST(test_generic_functions_take_functions);
    RUN_TEST(test_break_does_not_leave_a_function);
    RUN_TEST(test_same_constant_can_be_assigned_again);
    RUN_TEST(test_returned_function_has_the_declared_type);
    RUN_TEST(test_function_value_can_take_more_arguments);
    RUN_TEST(test_function_types_keep_how_parameters_are_passed);
    RUN_TEST(test_functions_in_arrays_take_references);
    RUN_TEST(test_function_types_with_other_references_do_not_match);
    RUN_TEST(test_constructors_change_reference_arguments);
    RUN_TEST(test_constructors_fill_out_arguments);
    RUN_TEST(test_constructor_references_need_the_marker);
    RUN_TEST(test_returned_functions_keep_the_variables_they_refer_to);
    RUN_TEST(test_struct_shared_with_a_closure_is_loaded_into_an_unused_slot);
    RUN_TEST(test_unions_store_objects_and_structs);
    RUN_TEST(test_unions_are_matched_through_references_and_closures);
    RUN_TEST(test_nullable_structs_hold_null);
    RUN_TEST(test_nullable_structs_are_copied_values);
    RUN_TEST(test_null_reaches_a_setter_in_a_loop);
    RUN_TEST(test_nullable_unions_hold_null);
    RUN_TEST(test_structs_hold_unions_with_several_objects);
    RUN_TEST(test_returned_unions_are_changed_by_reference);
    return UNITY_END();
}
