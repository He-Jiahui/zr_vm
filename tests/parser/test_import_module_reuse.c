/* An importer reuses the compiled function of an unchanged module. */
#include "unity.h"
#include "module_fixture_support.h"
#include "runtime_support.h"
#include "zr_vm_parser/compiler.h"

#include <stdlib.h>
#include <string.h>

#define MODULE_CAPACITY 16u
#define SOURCE_CAPACITY 2048u

typedef struct ModuleSource {
    char name[16];
    char text[SOURCE_CAPACITY];
    unsigned compiles;
    TZrByte *binary; /* the module without its source */
    TZrSize binaryLength;
} ModuleSource;

static SZrState *g_state;
static ModuleSource g_modules[MODULE_CAPACITY];
static size_t g_moduleCount;
static TZrBool g_binaryModules;

static ModuleSource *find_module(const char *name) {
    for (size_t i = 0; i < g_moduleCount; ++i) {
        if (strcmp(g_modules[i].name, name) == 0) {
            return &g_modules[i];
        }
    }
    return NULL;
}

static void set_module(const char *name, const char *text) {
    ModuleSource *module = find_module(name);
    if (module == NULL) {
        TEST_ASSERT_LESS_THAN(MODULE_CAPACITY, g_moduleCount);
        module = &g_modules[g_moduleCount++];
    }
    snprintf(module->name, sizeof(module->name), "%s", name);
    snprintf(module->text, sizeof(module->text), "%s", text);
    if (g_binaryModules) {
        char path[512];
        snprintf(path, sizeof(path), "%s/import_module_reuse_%s.zro", ZR_VM_TESTS_BINARY_DIR, name);
        module->binary = ZrTests_Fixture_BuildBinaryFile(g_state, text, path, ZR_FALSE, &module->binaryLength);
        remove(path);
        TEST_ASSERT_NOT_NULL_MESSAGE(module->binary, name);
    }
}

static unsigned compiles_of(const char *name) {
    ModuleSource *module = find_module(name);
    TEST_ASSERT_NOT_NULL_MESSAGE(module, name);
    return module->compiles;
}

static TZrBool load_source(SZrState *state, TZrNativeString path, TZrNativeString md5, SZrIo *io) {
    ModuleSource *module = find_module(path);
    ZrTestsFixtureReader *reader;

    ZR_UNUSED_PARAMETER(md5);
    if (module == NULL) {
        return ZR_FALSE;
    }
    reader = calloc(1u, sizeof(*reader));
    if (reader == NULL) {
        return ZR_FALSE;
    }
    reader->bytes = module->binary != NULL ? module->binary : (const TZrByte *)module->text;
    reader->length = module->binary != NULL ? module->binaryLength : strlen(module->text);
    ZrCore_Io_Init(state, io, ZrTests_Fixture_ReaderRead, ZrTests_Fixture_ReaderClose, reader);
    io->isBinary = (TZrBool)(module->binary != NULL);
    return ZR_TRUE;
}

static void count_compile(SZrString *name) {
    ModuleSource *module = name != ZR_NULL ? find_module(ZrCore_String_GetNativeString(name)) : NULL;
    if (module != NULL) {
        module->compiles++;
    }
}

static SZrFunction *compile_counted(SZrState *state, const TZrChar *source, TZrSize length, SZrString *name) {
    count_compile(name);
    return ZrParser_Source_Compile(state, source, length, name);
}

static SZrFunction *compile_metadata_counted(SZrState *state, const TZrChar *source, TZrSize length, SZrString *name) {
    count_compile(name);
    return ZrParser_Source_CompileImportMetadata(state, source, length, name);
}

static SZrFunction *compile_root(const char *source) {
    SZrString *name = ZrCore_String_CreateFromNative(g_state, "root");
    return ZrParser_Source_Compile(g_state, source, strlen(source), name);
}

static void release_root(SZrFunction *function) {
    TEST_ASSERT_NOT_NULL(function);
    ZrCore_Function_ReleaseHostRoot(g_state, function);
}

static TZrInt64 run_root(const char *source) {
    TZrInt64 result = 0;
    SZrFunction *function = compile_root(source);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(g_state, function, &result));
    ZrCore_Function_ReleaseHostRoot(g_state, function);
    return result;
}

static void set_diamond(void) {
    set_module("shared", "pub fn value(): int { return 10; }\n");
    set_module("left", "let s = import(\"shared\");\npub fn value(): int { return s.value() + 1; }\n");
    set_module("right", "let s = import(\"shared\");\npub fn value(): int { return s.value() + 2; }\n");
}

static const char *const kDiamondRoot =
        "let l = import(\"left\");\n"
        "let r = import(\"right\");\n"
        "return l.value() + r.value();\n";

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    memset(g_modules, 0, sizeof(g_modules));
    g_moduleCount = 0u;
    g_state->global->sourceLoader = load_source;
    g_state->global->compileSource = compile_counted;
}

void tearDown(void) {
    ZrTests_Runtime_State_Destroy(g_state);
    for (size_t i = 0; i < g_moduleCount; ++i) {
        free(g_modules[i].binary);
    }
    g_binaryModules = ZR_FALSE;
}

static void test_shared_import_compiles_once(void) {
    set_diamond();
    release_root(compile_root(kDiamondRoot));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("shared"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("left"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("right"));
}

/* Two modules in each of five layers used to take 2 + 4 + 8 + 16 + 32 compiles. */
static void test_layers_compile_once_each(void) {
    char name[16];
    char text[SOURCE_CAPACITY];

    for (int layer = 0; layer < 5; ++layer) {
        for (int side = 0; side < 2; ++side) {
            snprintf(name, sizeof(name), "m%d_%d", layer, side);
            if (layer == 0) {
                snprintf(text, sizeof(text), "pub fn value(): int { return %d; }\n", side + 1);
            } else {
                snprintf(text, sizeof(text),
                         "let a = import(\"m%d_0\");\nlet b = import(\"m%d_1\");\n"
                         "pub fn value(): int { return a.value() + b.value(); }\n",
                         layer - 1, layer - 1);
            }
            set_module(name, text);
        }
    }
    release_root(compile_root("let a = import(\"m4_0\");\nlet b = import(\"m4_1\");\n"
                              "return a.value() + b.value();\n"));
    for (size_t i = 0; i < g_moduleCount; ++i) {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, g_modules[i].compiles, g_modules[i].name);
    }
}

static void test_reused_modules_run(void) {
    set_diamond();
    TEST_ASSERT_EQUAL_INT64(23, run_root(kDiamondRoot));
}

static void test_unchanged_sources_are_reused_by_a_later_compile(void) {
    set_diamond();
    release_root(compile_root(kDiamondRoot));
    release_root(compile_root(kDiamondRoot));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("shared"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("left"));
}

/* right does not import extra, so only the changed path is compiled again. */
static void test_changed_source_recompiles_its_importers(void) {
    set_diamond();
    set_module("extra", "pub fn value(): int { return 5; }\n");
    set_module("left", "let e = import(\"extra\");\npub fn value(): int { return e.value(); }\n");
    release_root(compile_root(kDiamondRoot));
    set_module("extra", "pub fn value(): int { return 6; }\npub fn added(): int { return 7; }\n");
    release_root(compile_root(kDiamondRoot));
    TEST_ASSERT_EQUAL_UINT(2u, compiles_of("extra"));
    TEST_ASSERT_EQUAL_UINT(2u, compiles_of("left"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("right"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("shared"));
}

static void test_changed_export_type_reaches_the_importer(void) {
    set_module("shared", "pub fn value(): int { return 1; }\n");
    release_root(compile_root("let s = import(\"shared\");\nvar v: int = s.value();\nreturn v;\n"));
    set_module("shared", "pub fn value(): string { return \"one\"; }\n");
    release_root(compile_root("let s = import(\"shared\");\nvar v: string = s.value();\nreturn 0;\n"));
    TEST_ASSERT_EQUAL_UINT(2u, compiles_of("shared"));
}

/* What a cycle member sees depends on where the cycle was entered. */
static void test_cycle_members_are_not_reused(void) {
    static const char *const root = "let a = import(\"a\");\nreturn a.value();\n";
    unsigned first;

    set_module("leaf", "pub fn value(): int { return 3; }\n");
    set_module("a", "let b = import(\"b\");\npub fn value(): int { return 1; }\n"
                    "pub fn viaB(): int { return b.value(); }\n");
    set_module("b", "let a = import(\"a\");\nlet leaf = import(\"leaf\");\n"
                    "pub fn value(): int { return leaf.value(); }\npub fn viaA(): int { return a.value(); }\n");
    release_root(compile_root(root));
    first = compiles_of("a");
    release_root(compile_root(root));
    TEST_ASSERT_EQUAL_UINT(first * 2u, compiles_of("a"));
    TEST_ASSERT_EQUAL_UINT(1u, compiles_of("leaf"));
}

static void test_metadata_compiles_do_not_reuse(void) {
    set_diamond();
    g_state->global->compileSource = compile_metadata_counted;
    release_root(ZrParser_Source_CompileImportMetadata(
            g_state, kDiamondRoot, strlen(kDiamondRoot), ZrCore_String_CreateFromNative(g_state, "root")));
    TEST_ASSERT_EQUAL_UINT(2u, compiles_of("shared"));
}

static void test_failed_import_is_retried(void) {
    set_module("broken", "pub fn value(): int { return missingName; }\n");
    TEST_ASSERT_NULL(compile_root("let b = import(\"broken\");\nreturn b.value();\n"));
    set_module("broken", "pub fn value(): int { return 4; }\n");
    release_root(compile_root("let b = import(\"broken\");\nreturn b.value();\n"));
}

/* A host may keep the VM for its next compile only while no program code ran in it. */
static void test_plain_compile_runs_no_program_code(void) {
    TEST_ASSERT_TRUE(ZrParser_HasRunCompileTimeCode(ZR_NULL));
    set_diamond();
    release_root(compile_root(kDiamondRoot));
    TEST_ASSERT_FALSE(ZrParser_HasRunCompileTimeCode(g_state->global));
}

static void test_compile_time_code_is_noted(void) {
    set_module("shared", "pub var count: int = 10;\n");
    release_root(compile_root("let s = import(\"shared\");\nreturn 0;\n"));
    TEST_ASSERT_FALSE(ZrParser_HasRunCompileTimeCode(g_state->global));
    release_root(compile_root("comptime {\n    let s = import(\"shared\");\n}\nreturn 0;\n"));
    TEST_ASSERT_TRUE(ZrParser_HasRunCompileTimeCode(g_state->global));
}

static void set_library(void) {
    set_module("lib",
               "pub struct P { pub var x: int; pub var s: string;\n"
               "  pub @constructor(x: int, s: string) { this.x = x; this.s = s; }\n"
               "  pub fn sum(): int { return this.x + this.s.length; } }\n"
               "pub class C { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n"
               "pub fn add(a: int, b: int = 5): int { return a + b; }\n"
               "pub fn bump(n: ref int): void { n = n + 1; }\n"
               "pub fn same<T>(x: T): T { return x; }\n"
               "pub fn find(n: int): P? { if (n == 0) { return null; } return init P(n, \"\"); }\n"
               "pub fn count(...c: int[]): int { return c.length; }\n");
}

/* The names of a destructured import are types like any other. */
static void test_destructured_types_in_signatures(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(68, run_root("let { P, Counter: C } = import(\"lib\");\n"
                                         "class K { pub var p: P; pub @constructor() { this.p = init P(3, \"abc\"); }\n"
                                         "  pub fn part(): P { return this.p; } }\n"
                                         "fn f(p: P): int { return p.sum(); }\n"
                                         "fn g(c: Counter): int { return c.n; }\n"
                                         "return f(new K().part()) * 10 + g(new Counter(8));\n"));
}

static void test_destructured_functions_keep_their_signature(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(6374, run_root("let { plus: add, bump, same } = import(\"lib\");\n"
                                           "fn f(): int { var n = 1; bump(ref n); bump(ref n); return n; }\n"
                                           "let g = fn(a: int): int => plus(a, 1);\n"
                                           "return plus(1) * 1000 + f() * 100 + g(5) * 10 + same<string>(\"four\").length +\n"
                                           "       same(10);\n"));
    TEST_ASSERT_NULL(compile_root("let { add } = import(\"lib\");\nreturn add(\"a\", 1);\n"));
    TEST_ASSERT_NULL(compile_root("let { bump } = import(\"lib\");\nvar n = 1;\nbump(n);\nreturn n;\n"));
}

/* A parameter with the same name is not the function, and the function is still a value. */
static void test_destructured_function_names_can_be_hidden(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(863, run_root("let { add } = import(\"lib\");\n"
                                          "fn f(add: int): int { return add * 2; }\n"
                                          "fn g(add: fn(int, int) -> int): int { return add(3, 2); }\n"
                                          "let h: fn(int, int) -> int = add;\n"
                                          "return f(4) * 100 + g(fn(a: int, b: int): int => a * b) * 10 + h(1, 2);\n"));
}

static void test_destructured_variadic_function_can_be_called(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(3, run_root("let { count } = import(\"lib\");\nreturn count(4, 5, 6);\n"));
    TEST_ASSERT_NULL(compile_root("let { count } = import(\"lib\");\nreturn count(4, \"5\");\n"));
}

static void set_variadic_library(void) {
    set_module("lib", "pub struct P { pub var x: int; pub @constructor(x: int) { this.x = x; } }\n"
                      "pub fn add(a: int, b: int): int { return a * 10 + b; }\n"
                      "pub fn sum(a: int, b: int = 5, ...c: int[]): int {\n"
                      "  var t = a * 100 + b * 10; for (var i = 0; i < c.length; i = i + 1) { t = t + c[i]; } return t; }\n"
                      "pub fn count(...c: int[]): int { return c.length; }\n"
                      "pub fn last(...c: P[]): P { return c[c.length - 1]; }\n"
                      "pub fn first<T>(d: T, ...c: T[]): T { return c.length > 0 ? c[0] : d; }\n");
}

static void test_variadic_functions_of_a_module(void) {
    set_variadic_library();
    TEST_ASSERT_EQUAL_INT64(150 + 120 + 127 + 1000 * 3,
                            run_root("let lib = import(\"lib\");\n"
                                     "return lib.sum(1) + lib.sum(1, 2) + lib.sum(1, 2, 3, 4) +\n"
                                     "       1000 * (lib.count() + lib.count(7, 8, 9));\n"));
    TEST_ASSERT_EQUAL_INT64(8534, run_root("let lib = import(\"lib\");\n"
                                           "fn f(n: int): int { return lib.last(init lib.P(1), init lib.P(n)).x; }\n"
                                           "return f(8) * 1000 + lib.first(4, 5, 6) * 100 + lib.first(3) * 10 +\n"
                                           "       lib.first(\"a\", \"four\").length;\n"));
    TEST_ASSERT_NULL(compile_root("return import(\"lib\").sum();\n"));
    TEST_ASSERT_NULL(compile_root("return import(\"lib\").sum(1, 2, \"3\");\n"));
    TEST_ASSERT_NULL(compile_root("return import(\"lib\").first(1, \"3\");\n"));
}

/* The elements of the array are arguments of the parameters, and the remaining ones when the function takes more. */
static void test_spread_arguments_of_members(void) {
    set_variadic_library();
    TEST_ASSERT_EQUAL_INT64(12463, run_root("let lib = import(\"lib\");\nlet xs: int[] = [1, 2];\n"
                                            "return lib.add(...xs) * 1000 + lib.sum(4, 6, ...xs);\n"));
    TEST_ASSERT_EQUAL_INT64(23, run_root("let lib = import(\"lib\");\nlet xs: int[] = [2, 3];\n"
                                         "return lib.count(...xs) * 10 + lib.first(...xs);\n"));
    TEST_ASSERT_EQUAL_INT64(412312,
                            run_root("class K { pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
                                     "  pub fn at(a: int, b: int): int { return this.n * 100 + a * 10 + b; } }\n"
                                     "struct S { pub var n: int; pub @constructor(n: int) { this.n = n; }\n"
                                     "  pub fn at(a: int, b: int): int { return this.n * 100 + a * 10 + b; } }\n"
                                     "let xs: int[] = [1, 2];\nlet s = init S(4);\n"
                                     "return s.at(...xs) * 1000 + new K(3).at(1, ...[2]);\n"));
    TEST_ASSERT_NULL(compile_root("let xs: string[] = [\"1\"];\nreturn import(\"lib\").count(...xs);\n"));
}

/* No function type can say that a function takes more arguments. */
static void test_variables_hold_variadic_functions(void) {
    set_variadic_library();
    TEST_ASSERT_EQUAL_INT64(127, run_root("let lib = import(\"lib\");\nlet f = lib.sum;\nreturn f(1, 2, 3, 4);\n"));
    TEST_ASSERT_EQUAL_INT64(3, run_root("let { count } = import(\"lib\");\nlet f = count;\nreturn f(1, 2, 3);\n"));
    TEST_ASSERT_EQUAL_INT64(2, run_root("fn count(...c: int[]): int { return c.length; }\n"
                                        "let f = count;\nreturn f(1, 2);\n"));
}

/* Null must reach the caller, and a parameter that the caller passes it to. */
static void test_imported_functions_return_null_structs(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(511, run_root("let lib = import(\"lib\");\n"
                                          "fn f(n: int): int { let p = lib.find(n); return p == null ? 1 : p.x; }\n"
                                          "fn g(p: lib.P?): int { return p == null ? 1 : p.x; }\n"
                                          "return f(5) * 100 + f(0) * 10 + g(lib.find(0));\n"));
}

/* The variable S holds the type, and the method returns a struct of that type. */
static void test_static_methods_of_destructured_structs(void) {
    set_module("lib", "pub struct S { pub var a: int; pub @constructor(a: int) { this.a = a; }\n"
                      "  pub static fn of(a: int): S { return init S(a); } }\n");
    TEST_ASSERT_EQUAL_INT64(64, run_root("let { T: S } = import(\"lib\");\n"
                                         "fn f(): T { return T.of(6); }\n"
                                         "return f().a * 10 + T.of(T.of(4).a).a;\n"));
}

/* The receiver k is copied to a slot above every other slot of the function. */
static void test_receiver_of_an_argument_call_has_a_slot(void) {
    set_library();
    TEST_ASSERT_EQUAL_INT64(6, run_root("let { P } = import(\"lib\");\n"
                                        "class K { pub var p: P; pub @constructor() { this.p = init P(3, \"abc\"); }\n"
                                        "  pub fn part(): P { return this.p; } }\n"
                                        "fn f(p: P): int { return p.sum(); }\n"
                                        "let k = new K();\n"
                                        "return f(k.part());\n"));
}

static void test_classes_with_the_same_name(void) {
    set_module("lib", "pub class Base { pub var n: int; pub @constructor(n: int) { this.n = n; } }\n");
    set_module("dep", "pub class Base { pub var k: int; pub @constructor() { this.k = 9; } }\n");
    TEST_ASSERT_EQUAL_INT64(49, run_root("let { A: Base } = import(\"lib\");\nlet { B: Base } = import(\"dep\");\n"
                                         "fn f(a: A, b: B): int { return a.n * 10 + b.k; }\n"
                                         "return f(new A(4), new B());\n"));
    TEST_ASSERT_EQUAL_INT64(49, run_root("let lib = import(\"lib\");\nlet dep = import(\"dep\");\n"
                                         "fn f(a: lib.Base, b: dep.Base): int { return a.n * 10 + b.k; }\n"
                                         "return f(new lib.Base(4), new dep.Base());\n"));
}

static void set_generic_library(void) {
    set_module("lib", "pub class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; }\n"
                      "  pub fn value(): T { return this.v; } pub virtual fn tag(): int { return 1; } }\n"
                      "pub struct Pair<A, B> { pub var a: A; pub var b: B;\n"
                      "  pub @constructor(a: A, b: B) { this.a = a; this.b = b; } pub fn first(): A { return this.a; } }\n"
                      "pub union Opt<T> { Some(v: T); None; }\n"
                      "pub interface Src<T> { fn next(): T; }\n"
                      "pub class Animal { pub var legs: int; pub @constructor(l: int) { this.legs = l; } }\n"
                      "pub class Holder<T> where T: Animal { pub var it: T; pub @constructor(it: T) { this.it = it; } }\n"
                      "pub fn open(b: Box<int>): int { return b.value() * 10 + b.tag(); }\n"
                      "pub fn pull(s: Src<int>): int { return s.next() + s.next(); }\n"
                      "pub fn sum(p: Pair<int, int>): int { return p.a + p.b; }\n"
                      "pub fn take(o: Opt<int>): int { switch (o) { (Opt.Some(v)) { return v; } () { return 9; } } return 0; }\n");
}

/* The type arguments give the members their types, in the module that imports the type and in the one that declares it. */
static void test_generic_classes_and_structs_of_a_module(void) {
    set_generic_library();
    TEST_ASSERT_EQUAL_INT64(4137, run_root("let lib = import(\"lib\");\n"
                                           "let b = new lib.Box<string>(\"four\");\n"
                                           "let p = init lib.Pair<int, string>(3, \"seven77\");\n"
                                           "return b.value().length * 1000 + b.tag() * 100 + p.first() * 10 + p.b.length;\n"));
    TEST_ASSERT_EQUAL_INT64(519, run_root("let lib = import(\"lib\");\n"
                                          "return lib.open(new lib.Box<int>(5)) * 10 + lib.sum(init lib.Pair<int, int>(4, 5));\n"));
    TEST_ASSERT_EQUAL_INT64(34, run_root("let lib = import(\"lib\");\n"
                                         "let b = new lib.Box<lib.Pair<int, int>>(init lib.Pair<int, int>(3, 4));\n"
                                         "return b.value().a * 10 + b.v.b;\n"));
    TEST_ASSERT_NULL(compile_root("let lib = import(\"lib\");\nlet b = new lib.Box<int>(\"5\");\nreturn 1;\n"));
    TEST_ASSERT_NULL(compile_root("let lib = import(\"lib\");\nreturn lib.open(new lib.Box<string>(\"5\"));\n"));
    TEST_ASSERT_NULL(compile_root("let lib = import(\"lib\");\nlet p = init lib.Pair<int>(5, 5);\nreturn 1;\n"));
}

static void test_constraints_of_generic_types_of_a_module(void) {
    set_generic_library();
    TEST_ASSERT_EQUAL_INT64(4, run_root("let lib = import(\"lib\");\n"
                                        "class Dog : lib.Animal { pub @constructor() super(4) { } }\n"
                                        "return new lib.Holder<Dog>(new Dog()).it.legs;\n"));
    TEST_ASSERT_NULL(compile_root("let lib = import(\"lib\");\nlet h = new lib.Holder<string>(\"a\");\nreturn 1;\n"));
}

static void test_generic_bases_of_a_module(void) {
    set_generic_library();
    TEST_ASSERT_EQUAL_INT64(6214, run_root("let lib = import(\"lib\");\n"
                                           "class Big : lib.Box<int> { pub @constructor(v: int) super(v) { }\n"
                                           "  pub override fn tag(): int { return 2; } }\n"
                                           "class Seven : lib.Src<int> { pub @constructor() { } pub fn next(): int { return 7; } }\n"
                                           "return lib.open(new Big(6)) * 100 + lib.pull(new Seven());\n"));
}

/* `lib.Opt<int>.Some(5)` is a value of the instance. */
static void test_generic_unions_of_a_module(void) {
    set_generic_library();
    TEST_ASSERT_EQUAL_INT64(593, run_root("let lib = import(\"lib\");\n"
                                          "fn size(o: lib.Opt<string>): int {\n"
                                          "  switch (o) { (lib.Opt.Some(s)) { return s.length; } () { return 9; } } return 0; }\n"
                                          "return lib.take(lib.Opt<int>.Some(5)) * 100 + size(lib.Opt<string>.None) * 10 +\n"
                                          "       size(lib.Opt<string>.Some(\"abc\"));\n"));
    TEST_ASSERT_EQUAL_INT64(59, run_root("let { Opt, take } = import(\"lib\");\n"
                                         "return take(Opt<int>.Some(5)) * 10 + take(Opt<int>.None);\n"));
    TEST_ASSERT_NULL(compile_root("let lib = import(\"lib\");\nreturn lib.take(lib.Opt<string>.Some(\"5\"));\n"));
}

static void test_renamed_generic_types(void) {
    set_generic_library();
    TEST_ASSERT_EQUAL_INT64(5344, run_root("let { B: Box, P: Pair, O: Opt, A: Animal } = import(\"lib\");\n"
                                           "fn f(b: B<P<int, int>>): int { return b.v.a * 10 + b.value().b; }\n"
                                           "fn g(o: O<int>): int { switch (o) { (O.Some(v)) { return v; } () { return 0; } } return 1; }\n"
                                           "let a = new B<A>(new A(4));\n"
                                           "return g(O<int>.Some(5)) * 1000 + f(new B<P<int, int>>(init P<int, int>(3, 4))) * 10 + a.v.legs;\n"));
}

/* `dep.Box<int>` is an instance of the class of dep. */
static void test_generic_classes_with_the_same_name(void) {
    set_generic_library();
    set_module("dep", "pub class Box<T> { pub var v: T; pub @constructor(v: T) { this.v = v; }\n"
                      "  pub fn value(): T { return this.v; } pub fn twice(): int { return 2; } }\n");
    TEST_ASSERT_EQUAL_INT64(3421, run_root("let lib = import(\"lib\");\nlet dep = import(\"dep\");\n"
                                           "let a = new lib.Box<int>(3);\nlet b = new dep.Box<int>(4);\n"
                                           "return a.value() * 1000 + b.value() * 100 + b.twice() * 10 + a.tag();\n"));
    TEST_ASSERT_EQUAL_INT64(3481, run_root("let { L: Box, open } = import(\"lib\");\nlet { D: Box } = import(\"dep\");\n"
                                           "return new L<int>(3).value() * 1000 + new D<int>(4).value() * 100 + open(new L<int>(8));\n"));
}

static void test_name_can_be_imported_once(void) {
    set_library();
    TEST_ASSERT_NULL(compile_root("let { P } = import(\"lib\");\nlet { P } = import(\"lib\");\nreturn 1;\n"));
}

/* A module that is available only as .zro gives the importer the same types and signatures as its source. */
#define BINARY_TEST(name)              \
    static void name##_binary(void) {  \
        g_binaryModules = ZR_TRUE;     \
        name();                        \
    }

BINARY_TEST(test_destructured_types_in_signatures)
BINARY_TEST(test_destructured_functions_keep_their_signature)
BINARY_TEST(test_variadic_functions_of_a_module)
BINARY_TEST(test_spread_arguments_of_members)
BINARY_TEST(test_imported_functions_return_null_structs)
BINARY_TEST(test_static_methods_of_destructured_structs)
BINARY_TEST(test_classes_with_the_same_name)
BINARY_TEST(test_generic_classes_and_structs_of_a_module)
BINARY_TEST(test_constraints_of_generic_types_of_a_module)
BINARY_TEST(test_generic_bases_of_a_module)
BINARY_TEST(test_generic_unions_of_a_module)
BINARY_TEST(test_renamed_generic_types)
BINARY_TEST(test_generic_classes_with_the_same_name)

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_destructured_types_in_signatures);
    RUN_TEST(test_destructured_functions_keep_their_signature);
    RUN_TEST(test_destructured_function_names_can_be_hidden);
    RUN_TEST(test_destructured_variadic_function_can_be_called);
    RUN_TEST(test_variadic_functions_of_a_module);
    RUN_TEST(test_spread_arguments_of_members);
    RUN_TEST(test_variables_hold_variadic_functions);
    RUN_TEST(test_imported_functions_return_null_structs);
    RUN_TEST(test_static_methods_of_destructured_structs);
    RUN_TEST(test_receiver_of_an_argument_call_has_a_slot);
    RUN_TEST(test_classes_with_the_same_name);
    RUN_TEST(test_generic_classes_and_structs_of_a_module);
    RUN_TEST(test_constraints_of_generic_types_of_a_module);
    RUN_TEST(test_generic_bases_of_a_module);
    RUN_TEST(test_generic_unions_of_a_module);
    RUN_TEST(test_renamed_generic_types);
    RUN_TEST(test_generic_classes_with_the_same_name);
    RUN_TEST(test_name_can_be_imported_once);
    RUN_TEST(test_destructured_types_in_signatures_binary);
    RUN_TEST(test_destructured_functions_keep_their_signature_binary);
    RUN_TEST(test_variadic_functions_of_a_module_binary);
    RUN_TEST(test_spread_arguments_of_members_binary);
    RUN_TEST(test_imported_functions_return_null_structs_binary);
    RUN_TEST(test_static_methods_of_destructured_structs_binary);
    RUN_TEST(test_classes_with_the_same_name_binary);
    RUN_TEST(test_generic_classes_and_structs_of_a_module_binary);
    RUN_TEST(test_constraints_of_generic_types_of_a_module_binary);
    RUN_TEST(test_generic_bases_of_a_module_binary);
    RUN_TEST(test_generic_unions_of_a_module_binary);
    RUN_TEST(test_renamed_generic_types_binary);
    RUN_TEST(test_generic_classes_with_the_same_name_binary);
    RUN_TEST(test_shared_import_compiles_once);
    RUN_TEST(test_layers_compile_once_each);
    RUN_TEST(test_reused_modules_run);
    RUN_TEST(test_unchanged_sources_are_reused_by_a_later_compile);
    RUN_TEST(test_changed_source_recompiles_its_importers);
    RUN_TEST(test_changed_export_type_reaches_the_importer);
    RUN_TEST(test_cycle_members_are_not_reused);
    RUN_TEST(test_metadata_compiles_do_not_reuse);
    RUN_TEST(test_failed_import_is_retried);
    RUN_TEST(test_plain_compile_runs_no_program_code);
    RUN_TEST(test_compile_time_code_is_noted);
    return UNITY_END();
}
