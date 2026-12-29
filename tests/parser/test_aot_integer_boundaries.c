#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "harness/aot_c_link_support.h"
#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_common/zr_hash_conf.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/task_runtime.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"

void setUp(void) {}
void tearDown(void) {}

static void write_text(const char *path, const char *text) {
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(path));
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL_size_t(strlen(text), fwrite(text, 1, strlen(text), file));
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
}

/* Some frontend parameter rows carry declaration IDs without executable places.
 * Omit optional identities in this fixture so that the unrelated AOT metadata
 * validator does not prevent exercising the actual arithmetic and call thunks. */
static void omit_optional_identities(SZrFunction *function) {
    for (TZrUInt32 i = 0; i < function->typedLocalBindingLength; ++i) {
        function->typedLocalBindings[i].symbolId = 0;
        function->typedLocalBindings[i].typeId = 0;
        function->typedLocalBindings[i].placeId = 0;
    }
    for (TZrUInt32 i = 0; i < function->childFunctionLength; ++i) {
        omit_optional_identities(&function->childFunctionList[i]);
    }
}

/* Compile the actual source into a generated shared library, then execute its
 * entry through the AOT loader. UBSan instruments the generated arithmetic too. */
static void check_source(unsigned caseIndex, const char *source, TZrBool expectedSuccess, TZrInt64 expected) {
#if !defined(ZR_PLATFORM_UNIX)
    TEST_IGNORE_MESSAGE("Generated library execution currently requires the Unix test linker");
#else
    static const char projectJson[] = "{\"name\":\"integer_bounds\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrString *name;
    SZrFunction *function;
    SZrLibrary_Project *project;
    SZrTypeValue result;
    SZrBinaryWriterOptions binaryOptions = {0};
    SZrAotWriterOptions options = {0};
    TZrBytePtr blob = ZR_NULL;
    TZrSize blobLength = 0;
    TZrUInt64 hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;
    char group[96], projectPath[ZR_TESTS_PATH_MAX], sourcePath[ZR_TESTS_PATH_MAX];
    char binaryPath[ZR_TESTS_PATH_MAX], cPath[ZR_TESTS_PATH_MAX], libraryPath[ZR_TESTS_PATH_MAX];
    char hashText[32], command[8192];
    TZrBool success;
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrVmLibContainer_Register(state->global));
    TEST_ASSERT_TRUE(ZrCore_TaskRuntime_RegisterBuiltins(state->global));
    snprintf(group, sizeof(group), "aot_integer_boundaries/case_%u", caseIndex);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(group, "project", "project", ".zrp", projectPath, sizeof(projectPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(group, "project/src", "main", ".zr", sourcePath, sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(group, "project/bin", "main", ".zro", binaryPath, sizeof(binaryPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(group, "project/bin/aot_c/src", "main", ".c", cPath, sizeof(cPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(group, "project/bin/aot_c/lib", "zrvm_aot_main", ".so", libraryPath, sizeof(libraryPath)));
    write_text(projectPath, projectJson);
    write_text(sourcePath, source);
    name = ZrCore_String_Create(state, "main.zr", 7);
    function = ZrParser_Source_Compile(state, source, strlen(source), name);
    TEST_ASSERT_NOT_NULL(function);
    omit_optional_identities(function);
    binaryOptions.moduleName = "main";
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteBinaryFileWithOptions(state, function, binaryPath, &binaryOptions));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(binaryPath, &blob, &blobLength));
    for (TZrSize i = 0; i < blobLength; ++i) {
        hash ^= blob[i];
        hash *= ZR_STABLE_HASH_FNV1A64_PRIME;
    }
    snprintf(hashText, sizeof(hashText), ZR_STABLE_HASH_HEX_PRINTF_FORMAT, (unsigned long long)hash);
    options.moduleName = "main";
    options.inputKind = ZR_AOT_INPUT_KIND_BINARY;
    options.inputHash = hashText;
    options.embeddedModuleBlob = blob;
    options.embeddedModuleBlobLength = blobLength;
    options.requireExecutableLowering = ZR_TRUE;
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(cPath));
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(libraryPath));
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotCFileWithOptions(state, function, cPath, &options));
    snprintf(command, sizeof(command),
             "\"%s\" %s -O2 -std=c11 -fPIC -shared -DZR_PLATFORM_UNIX -DZR_DEBUG "
             "-fsanitize=undefined -fno-sanitize-recover=undefined "
             "-I\"%s/zr_vm_common/include\" -I\"%s/zr_vm_core/include\" -I\"%s/zr_vm_library/include\" "
             "\"%s\" -L\"%s\" -Wl,-rpath,\"%s\" -Wl,--no-undefined "
             /* Clang does not automatically link UBSan into shared libraries. */
             ZR_TESTS_AOT_C_RUNTIME_LINK_FLAGS "-lubsan -o \"%s\"",
             ZR_VM_TESTS_C_COMPILER, ZR_VM_TESTS_C_FLAGS,
             ZR_VM_TESTS_REPO_ROOT, ZR_VM_TESTS_REPO_ROOT, ZR_VM_TESTS_REPO_ROOT,
             cPath, ZR_VM_TESTS_BUILD_LIB_DIR, ZR_VM_TESTS_BUILD_LIB_DIR, libraryPath);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, system(command), command);
    project = ZrLibrary_Project_New(state, (TZrNativeString)projectJson, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    state->global->userData = project;
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_ConfigureGlobal(state->global, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C, ZR_TRUE));
    success = ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_C, &result);
    /* Destroying the state frees the compiled function. Classes still refer to their methods in it. */
    if (success != expectedSuccess) {
        printf("Case %u: %s\n%s\n", caseIndex, source, ZrLibrary_AotRuntime_GetLastError(state->global));
    }
    if (!success) ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    free(blob);
    ZrTests_Runtime_State_Destroy(state);
    TEST_ASSERT_EQUAL_INT(expectedSuccess, success);
    if (success) TEST_ASSERT_EQUAL_INT64(expected, result.value.nativeObject.nativeInt64);
#endif
}

static void test_generated_integer_boundaries(void) {
    unsigned n = 0;
    check_source(n++, "return 9223372036854775807 + 1;", ZR_FALSE, 0);
    check_source(n++, "return (-9223372036854775807 - 1) - 1;", ZR_FALSE, 0);
    check_source(n++, "var x: int = (-9223372036854775807 - 1); return -x;", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int): int { return x + 1; } return f(9223372036854775807);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int): int { return x - 1; } return f(-9223372036854775807 - 1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int): int { return -x; } return f(-9223372036854775807 - 1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int, y: int): int { return x + y; } return f(9223372036854775807, 1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int, y: int): int { return x - y; } return f(-9223372036854775807 - 1, 1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int, y: int, z: int): int { return x + y + z; } return f(9223372036854775807, 1, -1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int, y: int): int { return (x + y) % 7; } return f(9223372036854775807, 1);", ZR_FALSE, 0);
    check_source(n++, "fn f(x: int): int { return x + 1; } return f(41);", ZR_TRUE, 42);
    check_source(n++, "var x: int = -2; var k: int = 65; var r: int = x >> k; return r + k;", ZR_TRUE, 64);
    check_source(n++, "var x: int = 1; var k: int = -1; return x << k;", ZR_TRUE, INT64_MIN);
    check_source(n++, "var x: int = -1; var k: int = 64; return x << k;", ZR_TRUE, -1);
    check_source(n++, "var x: uint = <uint>1; var k: int = 64; return <int>(x << k);", ZR_TRUE, 1);
    check_source(n++, "var a: int[] = [1, 2]; a[0] = 3; return a[0] + a[1];", ZR_TRUE, 5);
}

/* Generated C keeps numbers in C locals, and other instructions read them from the frame. */
static void test_generated_locals_match_the_frame(void) {
    unsigned n = 100;
    /* Recursive calls pass arguments that only a C local holds. */
    check_source(n++,
                 "fn ack(m: int, n: int): int { if (m == 0) { return n + 1; } if (n == 0) { return ack(m - 1, 1); } return ack(m - 1, ack(m, n - 1)); } "
                 "return ack(2, 3); ",
                 ZR_TRUE, 9);
    check_source(n++,
                 "fn down(m: int, n: int): int { if (m == 0) { return n; } return down(m - 1, 1); } "
                 "return down(4, 3); ",
                 ZR_TRUE, 1);
    check_source(n++,
                 "fn f(n: int): int { if (n == 0) { return 1; } return f(n - 1) + f(n - 1); } "
                 "return f(4); ",
                 ZR_TRUE, 16);
    /* A fused instruction also loads its constant into a slot. */
    check_source(n++,
                 "fn f0(p1: int, p2: int, p3: bool): int { var v2: int = 64; return ((-(1)) + ((p3 ? p1 : p2) - (-(v2)))); } "
                 "return f0(5, 7, true); ",
                 ZR_TRUE, 68);
    check_source(n++,
                 "fn f3(p1: int, p2: int): int { return p1 + p2; } "
                 "fn t(p0: int): int { var s: int = 0; for (var k = 0; k < 4; k = k + 1) { var v: int = k; s = s + f3(p0, v); } return s; } "
                 "return t(9); ",
                 ZR_TRUE, 42);
    check_source(n++,
                 "fn t(p0: int, p3: bool): int { if (p0 <= 0) { return p0 * p0; } var b: bool = false; return t(p0 - 1, !b) % 1000003 + 1; } "
                 "return t(4, false); ",
                 ZR_TRUE, 4);
    check_source(n++,
                 "fn t(p0: int): int { var r: int = p0; if (p0 > 0) { var v: int = 6; p0 = v * v; } return p0 + r; } return t(3); ",
                 ZR_TRUE, 39);
    /* The left operand can be the constant that the instruction loads. */
    check_source(n++,
                 "fn t(p0: int): int { if (p0 > 0) { var v10: int = 6; p0 = v10 - v10; } if (p0 == 0) { return 5; } return p0; } "
                 "return t(3); ",
                 ZR_TRUE, 5);
    check_source(n++,
                 "fn t(p0: int): int { if (p0 > 0) { var a: int = 41; p0 = p0 + a; } if (p0 > 0) { var v: int = 6; p0 = v - v; } return p0 + 5; } "
                 "return t(3); ",
                 ZR_TRUE, 5);
    check_source(n++,
                 "fn f1(p0: bool, p1: int, p2: int, p3: int): int { return 1; } "
                 "fn t(p0: bool): int { "
                 "    if (true) { if (p0) { var v10: int = 0; p0 = ((((v10 * v10)) % 1) != 1); } } "
                 "    if (true) { var v19: float = 1.5; var v20: int = 1; var v22: bool = (true || (-1 >= f1(p0, 64, 10, 2))); } "
                 "    return 1; "
                 "} "
                 "return t(true); ",
                 ZR_TRUE, 1);
    /* One slot holds values of different types in turn. */
    check_source(n++,
                 "fn f0(p0: bool): int { return -1; } "
                 "fn t(p0: bool, p1: int): bool { if (p0) { if (true) { p1 = f0(true); p1 = p1; } p0 = (p1 > ((p1 | 0) * -1)); } return (<float>(p1) < 1.5) && p0; } "
                 "return t(true, 1) ? 1 : 2; ",
                 ZR_TRUE, 2);
    check_source(n++,
                 "fn t(p0: int, p1: float, p3: bool): bool { if (p3) { p1 = p1; } return 0.5 <= p1; } "
                 "return (t(1, -2.25, false) ? 1 : 2) * 10 + (t(1, 2.25, true) ? 1 : 2); ",
                 ZR_TRUE, 21);
    check_source(n++,
                 "fn t(p0: int, p1: float, p2: int): int { for (var k = 0; k < 4; k = k + 1) { p0 = p0; if (false) { } } return p0; } "
                 "return t(9, 1.5, 3); ",
                 ZR_TRUE, 9);
    check_source(n++,
                 "fn t(p0: int): int { var v: int = p0; if (true) { var w: int = v; p0 = p0; } return v; } "
                 "return t(30); ",
                 ZR_TRUE, 30);
    check_source(n++,
                 "fn t(p0: int, p1: float, p3: bool): int { if (p0 <= 0) { return p0; } if (p3) { p1 = p1; } return t(p0 - 1, 1.5, true); } "
                 "return t(5, -2.25, true); ",
                 ZR_TRUE, 0);
    check_source(n++,
                 "fn f1(p0: int, p1: bool, p2: int): int { "
                 "    if (p0 <= 0) { return 1; } "
                 "    var v8: bool = (((-3.0 + 0.5) * (-3.0 * 0.5)) >= 1.5); "
                 "    return (f1(p0 - 1, (-3.0 >= 2.25), 1)) % 1000003 + 1; "
                 "} "
                 "return f1(2, true, -1); ",
                 ZR_TRUE, 3);
    check_source(n++,
                 "fn g(a: int, b: int): int { if (a <= 0) { return b; } return a + b; } "
                 "fn t(p0: int, p1: int): int { "
                 "    if (p0 > 100) { var a: bool = p0 > 5; if (a) { return 1; } } "
                 "    if (p0 > 1) { var v9: int = 3; p1 = g(v9, p1) ^ g(p0, p1); v9 = p0 / v9; return p1 + v9; } "
                 "    return p1; "
                 "} "
                 "return t(9, 5); ",
                 ZR_TRUE, 9);
    check_source(n++,
                 "fn g(a: int, b: int): int { if (a <= 0) { return b; } return a + b; } "
                 "fn h(a: uint, b: int): int { return <int>a + b; } "
                 "fn t(p0: int, p1: int): int { "
                 "    if (p0 > 1) { var a: uint = <uint>7; p1 = h(a, p1); } "
                 "    if (p0 > 2) { var v9: int = 3; p1 = g(v9, p1) ^ g(p0, p1); } "
                 "    if (p0 > 3) { var f: float = 2.5; p1 = p1 + <int>(f * 2.0); } "
                 "    if (p0 > 4) { var b: bool = p1 > 3; if (b) { p1 = p1 + 1; } } "
                 "    return p1; "
                 "} "
                 "return t(9, 5); ",
                 ZR_TRUE, 32);
    /* A bitwise instruction does not make the result of a call unsigned. */
    check_source(n++,
                 "fn f0(p0: int): int { return 2; } "
                 "fn f1(p0: int): int { var v2: int = f0(p0 % 7); v2 = (3 ^ (2 ^ v2)) + 1; return v2; } "
                 "return f1(-1); ",
                 ZR_TRUE, 4);
    /* A callee writes the slot through a reference. */
    check_source(n++,
                 "fn add(x: ref int, a: int): int { x = x + a; return 1; } "
                 "fn run(): int { var total = 0; var i = 0; while (i < 5) { add(ref total, i); i = i + 1; } total = total + 7; return total; } "
                 "return run(); ",
                 ZR_TRUE, 17);
    check_source(n++,
                 "fn add(x: ref int, a: int): int { x = x + a; return 1; } "
                 "var total: int = 1; var other: int = total; add(ref total, 4); other = other + total; total = total * 2; return total * 100 + other; ",
                 ZR_TRUE, 1006);
    check_source(n++,
                 "fn bump(x: ref int, a: int): int { x = x % 1009 + a % 1009; return 1; } "
                 "fn t(): int { var v: int = 3; bump(ref v, 1); return v; } "
                 "return t(); ",
                 ZR_TRUE, 4);
    /* A loop outside any function runs without a frame. */
    check_source(n++,
                 "var i = 0; var sum = 0; while (i < 2000) { sum = sum + (i & 7); i = i + 1; } return sum; ",
                 ZR_TRUE, 7000);
}

static void test_generated_object_operations(void) {
    unsigned n = 200;
    /* Operators declared by a struct. The field x reaches 18, which is also the number of a value type. */
    check_source(n++,
                 "struct Vec { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } "
                 "pub static @add(a: Vec, b: Vec): Vec { return init Vec(a.x + b.x, a.y + b.y); } "
                 "pub static @mul(a: Vec, b: int): Vec { return init Vec(a.x * b, a.y * b); } } "
                 "fn f(): int { var s = init Vec(0, 0); var i = 0; while (i < 6) { s = s + init Vec(3, i); i = i + 1; } return s.x * 100 + s.y; } "
                 "return f(); ",
                 ZR_TRUE, 1815);
    check_source(n++,
                 "struct Vec { pub var x: int; pub var y: int; pub @constructor(x: int, y: int) { this.x = x; this.y = y; } "
                 "pub static @add(a: Vec, b: Vec): Vec { return init Vec(a.x + b.x, a.y + b.y); } "
                 "pub static @mul(a: Vec, b: int): Vec { return init Vec(a.x * b, a.y * b); } } "
                 "fn f(): int { var s = init Vec(1, 2); var i = 0; while (i < 3) { s = s * 2; i = i + 1; } return s.x * 100 + s.y; } "
                 "return f(); ",
                 ZR_TRUE, 816);
    /* A rest parameter is an array of the remaining arguments. */
    check_source(n++,
                 "fn total(first: int, ...xs: int[]): int { var s = first * 1000; var i = 0; while (i < xs.length) { s = s + xs[i]; i = i + 1; } return s; } "
                 "fn f(): int { return total(1, 2, 3, 4) + total(5); } "
                 "return f(); ",
                 ZR_TRUE, 6009);
    /* A reference parameter passed on to another call stays a reference. */
    check_source(n++,
                 "fn walk(x: ref int, n: int): int { if (n == 0) { return x; } x = x + n; return walk(ref x, n - 1); } "
                 "fn f(): int { var v = 1; var r = walk(ref v, 4); return r * 100 + v; } "
                 "return f(); ",
                 ZR_TRUE, 1111);
    /* Null stored in a field, by a constructor and by an assignment. */
    check_source(n++,
                 "class N { pub var x: int = 3; pub var m: N? = null; } "
                 "fn f(): int { var n = new N(); n.m = new N(); var y = n.m?.x; n.m = null; var z = n.m?.x; if (z == null) { return y == 3 ? 8 : 7; } return 9; } "
                 "return f(); ",
                 ZR_TRUE, 8);
    /* Equality of values that are not numbers. */
    check_source(n++,
                 "enum E { A; B; C; } "
                 "fn f(e: E, s: string): int { var r = 0; if (e == E.B) { r = r + 1; } if (e != E.C) { r = r + 10; } if (s == \"ab\") { r = r + 100; } return r; } "
                 "return f(E.B, \"a\" + \"b\") * 1000 + f(E.C, \"b\"); ",
                 ZR_TRUE, 111000);
    /* A comparison with a constant stored in a field. */
    check_source(n++,
                 "class Q { pub var b: bool = false; } "
                 "fn f(q: Q, x: int): int { q.b = x == 5; return q.b ? 6 : 7; } "
                 "return f(new Q(), 5) * 10 + f(new Q(), 4); ",
                 ZR_TRUE, 67);
    /* A native member call copies its receiver from another slot. */
    check_source(n++,
                 "let c = import(\"zr.container\"); "
                 "fn f(): int { var a = new c.Array<int>(); var i = 0; while (i < 50) { a.add(i); i = i + 1; } return a.length * 100 + a[49]; } "
                 "return f(); ",
                 ZR_TRUE, 5049);
    /* Generated code starts an async function as a task. */
    check_source(n++,
                 "let t = import(\"zr.task\"); "
                 "async fn plus(value: int): t.Task<int> { var local = value + 3; await t.yieldNow(); return local + 8; } "
                 "fn f(): int { var total = 0; var i = 0; while (i < 3) { total = total + plus(i).result(); i = i + 1; } return total; } "
                 "return f(); ",
                 ZR_TRUE, 36);
}

/* A struct goes straight into the caller's variable, which may also be the argument or receiver. */
static void test_generated_struct_results(void) {
    unsigned n = 300;

    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn me(): V { return this; } } "
                 "fn f(): int { var v = init V(3, \"ab\"); v = v.me(); v = v.me(); var w = v.me(); return v.x * 100 + w.s.length * 10 + v.s.length; } "
                 "return f(); ",
                 ZR_TRUE, 322);
    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn me(): V { return this; } } "
                 "fn next(v: V): V { return init V(v.x + 1, v.s + \"z\"); } "
                 "fn same(v: V): V { return v; } "
                 "fn f(): int { var v = init V(1, \"a\"); var i = 0; while (i < 50) { v = next(v); v = same(v); i = i + 1; } return v.x * 1000 + v.s.length; } "
                 "return f(); ",
                 ZR_TRUE, 51051);
    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn me(): V { return this; } } "
                 "struct W { pub var a: V; pub var k: int; pub @constructor(a: V, k: int) { this.a = a; this.k = k; } } "
                 "fn mk(i: int): W { return init W(init V(i, \"n\" + i), i * 2); } "
                 "fn inner(w: W): V { return w.a; } "
                 "fn f(): int { var t = 0; var i = 0; while (i < 300) { var w = mk(i); var v = inner(w); var u = inner(mk(i + 1)); t = t + w.k + v.x + v.s.length + u.x + w.a.s.length; i = i + 1; } return t; } "
                 "return f(); ",
                 ZR_TRUE, 181880);
    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn me(): V { return this; } } "
                 "var log = 0; "
                 "fn g(n: int): V { var v = init V(n, \"q\"); try { return v; } finally { v.x = 99; log = log + 1; } } "
                 "fn f(): int { var a = g(4); var b = g(5); return a.x * 100 + b.x * 10 + a.s.length; } "
                 "return f() * 10 + log; ",
                 ZR_TRUE, 4512);
    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } } "
                 "fn g(n: int): V { var v = init V(n, \"q\"); "
                 "try { try { if (n % 2 == 0) { return v; } } finally { v.x = v.x + 50; } v.x = v.x * 2; return v; } finally { v.x = 1000; } } "
                 "fn f(): int { var t = 0; var i = 0; while (i < 10) { var v = g(i); t = t + v.x + v.s.length; i = i + 1; } return t; } "
                 "return f(); ",
                 ZR_TRUE, 580);
    check_source(n++,
                 "struct V { pub var x: int; pub var s: string; pub @constructor(x: int, s: string) { this.x = x; this.s = s; } pub fn me(): V { return this; } } "
                 "fn g(n: int): V { var d = 6 / (3 - n); return init V(n, \"e\"); } "
                 "fn f(): int { var v = init V(9, \"nine\"); try { v = g(1); v = g(3); } catch (e) { v.x = v.x + 100; } return v.x * 10 + v.s.length; } "
                 "return f(); ",
                 ZR_TRUE, 1011);
}

static void test_generated_unions_in_structs(void) {
    unsigned n = 320;

    check_source(n++,
                 "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } } "
                 "union U { A(c: C); D(a: int, b: int, c: int, d: int); N(c: C?); Z; } "
                 "struct W { pub var k: int; pub var u: U; pub @constructor(u: U, k: int) { this.k = k; this.u = u; } } "
                 "fn val(u: U): int { switch (u) { (U.A(c)) { return c.n; } (U.D(a, b, c, d)) { return a + b + c + d; } (U.N(c)) { if (c == null) { return 7; } return c.n; } () { return 0; } } return -1; } "
                 "fn mk(i: int): U { if (i == 0) { return U.A(new C(41)); } if (i == 1) { return U.D(17, 18, 17, 18); } if (i == 2) { return U.N(new C(5)); } if (i == 3) { return U.N(null); } return U.Z; } "
                 "fn f(): int { var t = 0; for (var i = 0; i < 5; i = i + 1) { var w = init W(mk(i), i); var x = w; w.u = U.Z; t = t + val(x.u) + x.k + val(w.u); } return t; } "
                 "return f(); ",
                 ZR_TRUE, 133);
    check_source(n++,
                 "class C { pub var n: int; pub @constructor(n: int) { this.n = n; } } "
                 "union U { A(c: C); I(i: int); } "
                 "fn val(u: U): int { switch (u) { (U.A(c)) { return c.n; } (U.I(i)) { return i; } } return -1; } "
                 "fn mk(i: int): U { return U.I(i); } "
                 "fn add(u: ref U): void { u = U.A(new C(val(u) + 10)); } "
                 "var u = mk(4); var before = u; add(ref u); return val(before) * 100 + val(u); ",
                 ZR_TRUE, 414);
    /* The collector must not read the numbers of one variant as the objects of another. */
    check_source(n++,
                 "class C { pub var n: int; pub var s: string; pub @constructor(n: int) { this.n = n; this.s = \"v\" + n; } } "
                 "union U { A(c: C); D(a: int, b: int, c: int, d: int); N(c: C, e: C); } "
                 "fn mk(i: int): U { if (i % 3 == 0) { return U.A(new C(i)); } if (i % 3 == 1) { return U.D(17, 18, 17, 18); } return U.N(new C(i), new C(1)); } "
                 "fn val(u: U): int { switch (u) { (U.A(c)) { return c.n + c.s.length; } (U.D(a, b, c, d)) { return a + b + c + d; } (U.N(c, e)) { return c.n + e.n + c.s.length; } } return -1; } "
                 "fn f(): int { var keep = mk(3000); var t = 0; for (var i = 0; i < 3000; i = i + 1) { var u = mk(i); var g = new C(i); t = t + val(u) + g.s.length; } return t + val(keep); } "
                 "return f(); ",
                 ZR_TRUE, 3096154);
}

static void test_generated_nested_struct_fields_as_arguments(void) {
    unsigned n = 330;

    check_source(n++,
                 "struct P { pub var a: int; pub var s: string; pub @constructor(a: int) { this.a = a; this.s = \"xy\"; } } "
                 "struct W { pub var k: int; pub var u: P; pub @constructor(u: P, k: int) { this.k = k; this.u = u; } } "
                 "fn val(u: P): int { return u.a + u.s.length; } "
                 "fn f(): int { var w = init W(init P(70), 2); return val(w.u); } "
                 "return f(); ",
                 ZR_TRUE, 72);
}

static void test_deep_recursion_raises_an_error(void) {
    unsigned n = 9000;

    /* The second overflow finds the stack that the first one left. */
    check_source(n++,
                 "fn h(n: int, t: string): int { return 1 + h(n + 1, t); } "
                 "fn once(): int { try { return h(0, \"x\"); } catch (e) { return 7; } } "
                 "return once() * 10 + once(); ",
                 ZR_TRUE, 77);
    check_source(n++,
                 "fn h(n: int): int { return 1 + h(n + 1); } "
                 "fn once(): int { try { return h(0); } catch (e) { return 8; } } "
                 "return once() * 10 + once(); ",
                 ZR_TRUE, 88);
    /* Each frame has a handler, and the program goes on after the error. */
    check_source(n++,
                 "fn h(n: int, t: string): int { try { return h(n + 1, t); } finally { t = \"y\"; } } "
                 "fn sum(n: int, t: string): int { if (n == 0) { return 0; } return n + sum(n - 1, t); } "
                 "fn f(): int { var r = 0; try { r = h(0, \"x\"); } catch (e) { r = 1; } return r * 1000000 + sum(1000, \"z\"); } "
                 "return f(); ",
                 ZR_TRUE, 1500500);
}

static void test_errors_from_dynamic_calls_are_caught(void) {
    unsigned n = 9100;

    /* An interface call and a call through a variable reach the callee without a known target. */
    check_source(n++,
                 "interface I { fn s(n: int): int; } "
                 "class A : I { pub fn s(n: int): int { if (n > 2) { var most = 9223372036854775807; return most + n; } return 1 + go(this, n + 1); } } "
                 "fn go(i: I, n: int): int { return 1 + i.s(n); } "
                 "fn f(): int { var r = 0; try { r = go(new A(), 0); } catch (e) { r = r + 7; } return r * 10 + go(new A(), 2) ; } "
                 "fn g(): int { try { return f(); } catch (e) { return 5; } } "
                 "return g(); ",
                 ZR_TRUE, 5);
    check_source(n++,
                 "interface I { fn s(n: int): int; } "
                 "class A : I { pub fn s(n: int): int { return 1 + go(this, n + 1); } } "
                 "fn go(i: I, n: int): int { return 1 + i.s(n); } "
                 "fn f(): int { try { return go(new A(), 0); } catch (e) { return 6; } } "
                 "return f() * 10 + f(); ",
                 ZR_TRUE, 66);
}

static void test_compile_time_integer_boundaries(void) {
    const char *sources[] = {
        "comptime { var x: int = 9223372036854775807; var y: int = x + 1; } return 0;",
        "comptime { var x: int = (-9223372036854775807 - 1); var y: int = x - 1; } return 0;",
        "comptime { var x: int = (-9223372036854775807 - 1); var y: int = -x; } return 0;"
    };
    for (unsigned i = 0; i < ZR_ARRAY_COUNT(sources); ++i) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        SZrString *name = ZrCore_String_Create(state, "overflow.zr", 12);
        SZrFunction *function = ZrParser_Source_Compile(state, sources[i], strlen(sources[i]), name);
        TZrBool rejected = function == ZR_NULL;
        if (function != ZR_NULL) ZrCore_Function_Free(state, function);
        ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
        ZrTests_Runtime_State_Destroy(state);
        TEST_ASSERT_TRUE_MESSAGE(rejected, sources[i]);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_generated_integer_boundaries);
    RUN_TEST(test_generated_locals_match_the_frame);
    RUN_TEST(test_generated_object_operations);
    RUN_TEST(test_generated_struct_results);
    RUN_TEST(test_generated_unions_in_structs);
    RUN_TEST(test_generated_nested_struct_fields_as_arguments);
    RUN_TEST(test_deep_recursion_raises_an_error);
    RUN_TEST(test_errors_from_dynamic_calls_are_caught);
    RUN_TEST(test_compile_time_integer_boundaries);
    return UNITY_END();
}
