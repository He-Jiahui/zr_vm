/* The in-tree machine-code layer: generated code against a reference evaluator on
 * this host, object files for every target, the assembly reader, and the loader. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness/machine_ir_fuzz_support.h"

static const TZrChar *const TARGETS[] = {
        "x86_64-unknown-linux-gnu", "aarch64-unknown-linux-gnu", "x86_64-pc-windows-msvc",
        "x86_64-apple-darwin",      "arm64-apple-darwin",
};
#define TARGET_COUNT (sizeof(TARGETS) / sizeof(TARGETS[0]))

static jmp_buf g_escape;

static void escape_helper(TZrInt64 value) {
    longjmp(g_escape, (int)value);
}

static TZrInt64 text_helper(const TZrChar *text, TZrInt64 value) {
    return (TZrInt64)strlen(text) + value;
}

static TZrPtr resolve(const TZrChar *name, TZrPtr userData) {
    (void)userData;
    if (strcmp(name, "zr_mir_fuzz_helper") == 0) return (TZrPtr)zr_mir_fuzz_helper;
    if (strcmp(name, "escape_helper") == 0) return (TZrPtr)escape_helper;
    if (strcmp(name, "text_helper") == 0) return (TZrPtr)text_helper;
    return ZR_NULL;
}

static void expect_ok(const char *step, EZrMachineStatus status, const SZrMachineDiagnostic *diagnostic) {
    if (status == ZR_MACHINE_OK) return;
    fprintf(stderr, "%s: %s: %s (function %u, instruction %u, line %u)\n", step, ZrCore_Machine_StatusName(status),
            diagnostic->message, (unsigned)diagnostic->function, (unsigned)diagnostic->instruction,
            (unsigned)diagnostic->line);
    abort();
}

static SZrMachineExecutable *load_for_host(const SZrMirModule *module, const SZrMachineTarget *host) {
    SZrMachineDiagnostic diagnostic = {0};
    SZrMachineObject object = {0};
    SZrMachineExecutable *image = ZR_NULL;
    expect_ok("compile", ZrCore_MachineCode_Compile(module, host, &object, &diagnostic), &diagnostic);
    expect_ok("load", ZrCore_MachineExecutable_Load(&object, resolve, ZR_NULL, &image, &diagnostic), &diagnostic);
    ZrCore_MachineObject_Free(&object);
    return image;
}

static void test_generated_code_matches_reference(const SZrMachineTarget *host) {
    unsigned executed = 0u;
    for (TZrUInt64 seed = 1u; seed <= 600u; ++seed) {
        SZrMirModule module = {0};
        SZrMachineExecutable *image;
        FZrMirFuzzEntry entry;
        zr_mir_fuzz_function(&module, "f", seed);
        image = load_for_host(&module, host);
        entry = (FZrMirFuzzEntry)ZrCore_MachineExecutable_Find(image, "f");
        assert(entry != ZR_NULL);
        for (TZrUInt64 k = 0u; k < 4u; ++k) {
            TZrUInt64 arguments[ZR_MIR_FUZZ_PARAMETERS], expected, actual;
            zr_mir_fuzz_arguments(seed * 7u + k, arguments);
            expected = zr_mir_test_run(&module, 0u, arguments, zr_mir_fuzz_hook);
            actual = zr_mir_fuzz_enter(entry, arguments);
            if (expected != actual) {
                fprintf(stderr, "seed %llu arguments %llu: expected %llx, got %llx\n", (unsigned long long)seed,
                        (unsigned long long)k, (unsigned long long)expected, (unsigned long long)actual);
                abort();
            }
            ++executed;
        }
        ZrCore_MachineExecutable_Free(image);
        ZrCore_MachineIr_Free(&module);
    }
    printf("generated_code executed=%u mismatches=0\n", executed);
}

/* The runtime raises exceptions with longjmp, on Windows through the unwind tables. */
static void test_longjmp_leaves_generated_frames(const SZrMachineTarget *host) {
    static const TZrChar TEXT[] =
            "declare void @escape_helper(i64)\n"
            "define i64 @inner(i64 %value) {\nentry:\n"
            "  %slot = alloca i64, align 8\n"
            "  store i64 %value, ptr %slot, align 8\n"
            "  call void @escape_helper(i64 %value)\n"
            "  %again = load i64, ptr %slot, align 8\n"
            "  ret i64 %again\n}\n"
            "define i64 @outer(i64 %value) {\nentry:\n"
            "  %a = add i64 %value, 1\n"
            "  %b = call i64 @inner(i64 %a)\n"
            "  %c = add i64 %a, %b\n"
            "  ret i64 %c\n}\n";
    SZrMirModule module = {0};
    SZrMachineDiagnostic diagnostic = {0};
    SZrMachineExecutable *image;
    TZrInt64 (*volatile outer)(TZrInt64);
    volatile int rounds = 0;
    int code;

    expect_ok("parse", ZrCore_MachineIr_ParseText(TEXT, sizeof(TEXT) - 1u, &module, &diagnostic), &diagnostic);
    image = load_for_host(&module, host);
    outer = (TZrInt64(*)(TZrInt64))ZrCore_MachineExecutable_Find(image, "outer");
    assert(outer != ZR_NULL);
    code = setjmp(g_escape);
    if (code != 0) {
        assert(code == 41 + rounds);
        rounds = rounds + 1;
    }
    if (rounds < 3) {
        outer(40 + rounds);
        abort();
    }
    ZrCore_MachineExecutable_Free(image);
    ZrCore_MachineIr_Free(&module);
    puts("longjmp frames=2 rounds=3");
}

static const TZrChar MODULE_TEXT[] =
        "; comment\n"
        "target triple = \"x86_64-unknown-linux-gnu\"\n"
        "@label = private unnamed_addr constant [4 x i8] c\"a\\22\\5C\\00\"\n"
        "@table = private constant [2 x ptr] [ptr @label, ptr null]\n"
        "declare i64 @text_helper(ptr, i64)\n"
        "define i64 @entry(i32 %kind, i64 %value) {\n"
        "entry:\n"
        "  switch i32 %kind, label %other [\n"
        "    i32 0, label %first\n"
        "    i32 7, label %second\n"
        "  ]\n"
        "first:\n"
        "  %name = load volatile ptr, ptr @table, align 8\n"
        "  %length = call i64 @text_helper(ptr %name, i64 %value)\n"
        "  ret i64 %length\n"
        "second:\n"
        "  %negative = icmp slt i64 %value, 0\n"
        "  %flipped = sub i64 0, %value\n"
        "  %result = select i1 %negative, i64 %flipped, i64 %value\n"
        "  ret i64 %result\n"
        "other:\n"
        "  ret i64 -1\n"
        "}\n";

static void test_text_module_runs(const SZrMachineTarget *host) {
    SZrMirModule module = {0};
    SZrMachineDiagnostic diagnostic = {0};
    SZrMachineExecutable *image;
    TZrInt64 (*entry)(TZrInt32, TZrInt64);

    expect_ok("parse", ZrCore_MachineIr_ParseText(MODULE_TEXT, sizeof(MODULE_TEXT) - 1u, &module, &diagnostic),
              &diagnostic);
    image = load_for_host(&module, host);
    entry = (TZrInt64(*)(TZrInt32, TZrInt64))ZrCore_MachineExecutable_Find(image, "entry");
    assert(entry(0, 40) == 43); /* the label is a, quote, backslash */
    assert(entry(7, -5) == 5 && entry(7, 5) == 5);
    assert(entry(1, 5) == -1);
    assert(ZrCore_MachineExecutable_Find(image, "missing") == ZR_NULL);
    ZrCore_MachineExecutable_Free(image);
    ZrCore_MachineIr_Free(&module);
}

static const TZrChar STACK_ARGUMENTS[] =
        "define i64 @callee(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g, i64 %h, "
        "i32 %word, i8 %byte, i64 %wide) {\nentry:\n"
        "  %x = zext i32 %word to i64\n"
        "  %y = zext i8 %byte to i64\n"
        "  %s = add i64 %x, %y\n"
        "  %t = add i64 %s, %wide\n"
        "  %u = sub i64 %t, %h\n"
        "  ret i64 %u\n}\n"
        "define i64 @caller(i32 %word, i8 %byte, i64 %wide) {\nentry:\n"
        "  %r = call i64 @callee(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, "
        "i32 %word, i8 %byte, i64 %wide)\n"
        "  ret i64 %r\n}\n";

/* Whether the ARM64 code holds the instruction, whichever register it moves. */
static TZrBool has_arm64_access(const SZrMachineObject *object, TZrUInt32 instruction) {
    const SZrMachineBuffer *text = &object->sections[ZR_MACHINE_SECTION_TEXT];
    for (TZrSize i = 0u; i + 4u <= text->size; i += 4u) {
        TZrUInt32 word = (TZrUInt32)text->bytes[i] | (TZrUInt32)text->bytes[i + 1u] << 8 |
                         (TZrUInt32)text->bytes[i + 2u] << 16 | (TZrUInt32)text->bytes[i + 3u] << 24;
        if ((word & ~31u) == instruction) return ZR_TRUE;
    }
    return ZR_FALSE;
}

/* Apple packs stack arguments at their natural size; every other ARM64 system gives each one
 * eight bytes. Only this check covers the Apple layout where no Apple computer runs the tests. */
static void test_arm64_stack_arguments(void) {
    /* Stores relative to sp, then loads relative to x29, which points 16 bytes below the arguments. */
    static const TZrUInt32 APPLE[] = {0xB90003E0u, 0x390013E0u, 0xF90007E0u, 0xB94013A0u, 0x394053A0u, 0xF9400FA0u};
    static const TZrUInt32 LINUX[] = {0xF90003E0u, 0xF90007E0u, 0xF9000BE0u, 0xB94013A0u, 0x394063A0u, 0xF94013A0u};
    for (int apple = 0; apple < 2; ++apple) {
        const TZrUInt32 *expected = apple ? APPLE : LINUX;
        SZrMirModule module = {0};
        SZrMachineDiagnostic diagnostic = {0};
        SZrMachineObject object = {0};
        SZrMachineTarget target;
        assert(ZrCore_MachineTarget_FromTriple(apple ? "arm64-apple-darwin" : "aarch64-unknown-linux-gnu", &target));
        expect_ok("parse", ZrCore_MachineIr_ParseText(STACK_ARGUMENTS, sizeof(STACK_ARGUMENTS) - 1u, &module,
                                                      &diagnostic), &diagnostic);
        expect_ok("compile", ZrCore_MachineCode_Compile(&module, &target, &object, &diagnostic), &diagnostic);
        for (size_t i = 0u; i < 6u; ++i) {
            if (!has_arm64_access(&object, expected[i])) {
                fprintf(stderr, "%s: no access %08x\n", apple ? "apple" : "linux", (unsigned)expected[i]);
                abort();
            }
        }
        assert(has_arm64_access(&object, 0x390013E0u) == (TZrBool)(apple != 0));
        ZrCore_MachineObject_Free(&object);
        ZrCore_MachineIr_Free(&module);
    }
}

static void test_stack_arguments_run(const SZrMachineTarget *host) {
    typedef TZrInt64 (*FCallee)(TZrInt64, TZrInt64, TZrInt64, TZrInt64, TZrInt64, TZrInt64, TZrInt64, TZrInt64,
                                TZrUInt32, TZrUInt8, TZrInt64);
    SZrMirModule module = {0};
    SZrMachineDiagnostic diagnostic = {0};
    SZrMachineExecutable *image;
    FCallee callee;
    TZrInt64 (*caller)(TZrUInt32, TZrUInt8, TZrInt64);
    expect_ok("parse", ZrCore_MachineIr_ParseText(STACK_ARGUMENTS, sizeof(STACK_ARGUMENTS) - 1u, &module,
                                                  &diagnostic), &diagnostic);
    image = load_for_host(&module, host);
    callee = (FCallee)ZrCore_MachineExecutable_Find(image, "callee");
    caller = (TZrInt64(*)(TZrUInt32, TZrUInt8, TZrInt64))ZrCore_MachineExecutable_Find(image, "caller");
    assert(callee != ZR_NULL && caller != ZR_NULL);
    assert(callee(1, 2, 3, 4, 5, 6, 7, 8, 4000000000u, 200u, 1000) == 4000001192);
    assert(caller(4000000000u, 200u, 1000) == 4000001192);
    ZrCore_MachineExecutable_Free(image);
    ZrCore_MachineIr_Free(&module);
}

static void test_unresolved_symbol_is_reported(const SZrMachineTarget *host) {
    static const TZrChar TEXT[] = "declare void @absent()\ndefine void @f() {\nentry:\n"
                                  "  call void @absent()\n  ret void\n}\n";
    SZrMirModule module = {0};
    SZrMachineDiagnostic diagnostic = {0};
    SZrMachineObject object = {0};
    SZrMachineExecutable *image = ZR_NULL;
    expect_ok("parse", ZrCore_MachineIr_ParseText(TEXT, sizeof(TEXT) - 1u, &module, &diagnostic), &diagnostic);
    expect_ok("compile", ZrCore_MachineCode_Compile(&module, host, &object, &diagnostic), &diagnostic);
    assert(ZrCore_MachineExecutable_Load(&object, resolve, ZR_NULL, &image, &diagnostic) ==
           ZR_MACHINE_UNRESOLVED_SYMBOL);
    assert(image == ZR_NULL && strstr(diagnostic.message, "absent") != ZR_NULL);
    ZrCore_MachineObject_Free(&object);
    ZrCore_MachineIr_Free(&module);
}

/* Every host cross-compiles: headers must match the target and output must be repeatable. */
static void test_objects_for_every_target(void) {
    static const TZrByte MAGIC[TARGET_COUNT][4] = {
            {0x7F, 'E', 'L', 'F'}, {0x7F, 'E', 'L', 'F'}, {0x64, 0x86, 0, 0}, {0xCF, 0xFA, 0xED, 0xFE}, {0xCF, 0xFA, 0xED, 0xFE},
    };
    for (TZrUInt64 seed = 1u; seed <= 40u; ++seed) {
        SZrMirModule module = {0};
        zr_mir_fuzz_function(&module, "f", seed);
        for (size_t t = 0u; t < TARGET_COUNT; ++t) {
            SZrMachineTarget target;
            TZrByte *bytes[2] = {ZR_NULL, ZR_NULL};
            TZrSize sizes[2] = {0u, 0u};
            assert(ZrCore_MachineTarget_FromTriple(TARGETS[t], &target));
            for (int round = 0; round < 2; ++round) {
                SZrMachineObject object = {0};
                SZrMachineDiagnostic diagnostic = {0};
                expect_ok(TARGETS[t], ZrCore_MachineCode_Compile(&module, &target, &object, &diagnostic), &diagnostic);
                expect_ok(TARGETS[t], ZrCore_MachineObject_Serialize(&object, &bytes[round], &sizes[round], &diagnostic),
                          &diagnostic);
                ZrCore_MachineObject_Free(&object);
            }
            /* COFF has only the machine number at the start; the next field is a section count. */
            assert(memcmp(bytes[0], MAGIC[t], target.os == ZR_MACHINE_OS_WINDOWS ? 2u : 4u) == 0);
            assert(sizes[0] == sizes[1] && memcmp(bytes[0], bytes[1], sizes[0]) == 0);
            free(bytes[0]);
            free(bytes[1]);
        }
        ZrCore_MachineIr_Free(&module);
    }
}

static void test_unsupported_targets(void) {
    SZrMachineTarget target;
    assert(!ZrCore_MachineTarget_FromTriple("wasm32-unknown-unknown", &target));
    assert(!ZrCore_MachineTarget_FromTriple("riscv64-unknown-linux-gnu", &target));
    assert(!ZrCore_MachineTarget_FromTriple("", &target));
    assert(!ZrCore_MachineTarget_FromTriple(ZR_NULL, &target));
}

static void test_reader_and_verifier_reject_bad_input(void) {
    static const struct {
        const TZrChar *text;
        TZrUInt32 line;
    } CASES[] = {
            {"define i64 @f() {\nentry:\n  %a = fence seq_cst\n  ret i64 0\n}\n", 3u},
            {"define i64 @f() {\nentry:\n  ret i64 %missing\n}\n", 0u},
            {"define i64 @f() {\nentry:\n  br label %nowhere\n}\n", 0u},
            {"define i64 @f() {\nentry:\n  ret i64 0\n", 0u},
            {"@g = private constant [2 x i8] c\"abc\"\n", 1u},
            {"declare i64 @g(i8)\ndefine i64 @f() {\nentry:\n  %a = call i64 @g(i8 signext 1)\n  ret i64 %a\n}\n", 4u},
    };
    for (size_t i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); ++i) {
        SZrMirModule module = {0};
        SZrMachineDiagnostic diagnostic = {0};
        EZrMachineStatus status =
                ZrCore_MachineIr_ParseText(CASES[i].text, strlen(CASES[i].text), &module, &diagnostic);
        /* Dangling names are found by the verifier, which every compile runs. */
        if (status == ZR_MACHINE_OK) status = ZrCore_MachineIr_Verify(&module, &diagnostic);
        if (status == ZR_MACHINE_OK || (CASES[i].line != 0u && diagnostic.line != CASES[i].line)) {
            fprintf(stderr, "case %u: status %s line %u\n", (unsigned)i, ZrCore_Machine_StatusName(status),
                    (unsigned)diagnostic.line);
            abort();
        }
        ZrCore_MachineIr_Free(&module);
    }
    {
        /* A register defined on one path only must not be readable after the join. */
        SZrMirModule module = {0};
        SZrMachineDiagnostic diagnostic = {0};
        EZrMirType parameter = ZR_MIR_TYPE_I1;
        SZrMirFunction *f =
                ZrCore_MachineIr_AddFunction(&module, "f", ZR_TRUE, ZR_MIR_TYPE_I64, &parameter, 1u);
        TZrUInt32 value = ZrCore_MachineIr_NewReg(f, ZR_MIR_TYPE_I64);
        TZrUInt32 entry = ZrCore_MachineIr_NewBlock(f), left = ZrCore_MachineIr_NewBlock(f),
                  join = ZrCore_MachineIr_NewBlock(f);
        SZrMirInstruction *in;
        ZrCore_MachineIr_BeginBlock(f, entry);
        in = ZrCore_MachineIr_Append(f, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
        in->a = ZrCore_MachineIr_Reg(0u);
        in->target0 = left;
        in->target1 = join;
        ZrCore_MachineIr_BeginBlock(f, left);
        in = ZrCore_MachineIr_Append(f, ZR_MIR_OP_MOV, ZR_MIR_TYPE_I64);
        in->dst = value;
        in->a = ZrCore_MachineIr_Imm(1);
        ZrCore_MachineIr_Append(f, ZR_MIR_OP_BR, ZR_MIR_TYPE_VOID)->target0 = join;
        ZrCore_MachineIr_BeginBlock(f, join);
        ZrCore_MachineIr_Append(f, ZR_MIR_OP_RET, ZR_MIR_TYPE_I64)->a = ZrCore_MachineIr_Reg(value);
        assert(ZrCore_MachineIr_Verify(&module, &diagnostic) == ZR_MACHINE_INVALID_IR);
        ZrCore_MachineIr_Free(&module);
    }
}

/* With a directory argument, leaves objects and LLVM text for external tools. */
static void write_artifacts(const char *directory) {
    for (TZrUInt64 seed = 1u; seed <= 8u; ++seed) {
        SZrMirModule module = {0};
        SZrMachineDiagnostic diagnostic = {0};
        TZrChar *text = ZR_NULL;
        TZrSize length = 0u;
        char path[1024];
        FILE *file;
        zr_mir_fuzz_function(&module, "f", seed);
        expect_ok("llvm", ZrCore_MachineIr_WriteLlvm(&module, ZR_NULL, &text, &length, &diagnostic), &diagnostic);
        snprintf(path, sizeof(path), "%s/seed%u.ll", directory, (unsigned)seed);
        file = fopen(path, "wb");
        assert(file != ZR_NULL && fwrite(text, 1u, length, file) == length && fclose(file) == 0);
        free(text);
        ZrCore_MachineIr_Free(&module);
    }
}

int main(int argc, char **argv) {
    SZrMachineTarget host;
    if (argc == 2) {
        write_artifacts(argv[1]);
        return 0;
    }
    test_objects_for_every_target();
    test_arm64_stack_arguments();
    test_unsupported_targets();
    test_reader_and_verifier_reject_bad_input();
    if (!ZrCore_MachineTarget_Host(&host)) {
        puts("SKIP execution: no in-tree encoder for this host");
        return 0;
    }
    printf("host=%s\n", ZrCore_MachineTarget_Triple(&host));
    test_generated_code_matches_reference(&host);
    test_text_module_runs(&host);
    test_stack_arguments_run(&host);
    test_unresolved_symbol_is_reported(&host);
    test_longjmp_leaves_generated_frames(&host);
    puts("machine_code: all checks passed");
    return 0;
}
