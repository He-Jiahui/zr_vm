/* Whole program through the native object writer.
 *
 * "emit DIR" compiles a project and writes its object file, CMake links that object
 * into the module's shared library with the normal host linker, and "run DIR" loads
 * it through the AOT runtime.  No C or LLVM source is involved, on any platform.
 * Without arguments the program checks the writer's target options. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_common/zr_hash_conf.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/machine_code.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"

#define EXPECTED_RESULT 206161 /* 1111 from run(), 5050 from sumTo(100) and two caught stack overflows */

static const char PROJECT[] =
        "{\"name\":\"aot-native-module\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}";

/* Loops, classes, allocation, ownership, exceptions caught across calls, and calls nested too deeply. */
static const char SOURCE[] =
        "resource class Service {\n"
        "    pub const fn add(value: int): int { return value + 10; }\n"
        "    pub const @call(value: int): int {\n"
        "        if (value == 99) { throw \"callable failure\"; }\n"
        "        return value + 20;\n"
        "    }\n"
        "    pub const fn explode(): int { throw \"suffix failure\"; }\n"
        "}\n"
        "fn failIfEvaluated(): int { throw \"evaluated arguments\"; }\n"
        "fn sumTo(limit: int): int {\n"
        "    var total: int = 0;\n"
        "    var index: int = 0;\n"
        "    while (index < limit) {\n"
        "        index = index + 1;\n"
        "        total = total + index;\n"
        "    }\n"
        "    return total;\n"
        "}\n"
        "fn run(): int {\n"
        "    var seed = own Service();\n"
        "    var shared = share(seed);\n"
        "    var weak = degrade(shared);\n"
        "    var live = weak?.add(1);\n"
        "    var liveCallable = weak?.(2);\n"
        "    var observed = 0;\n"
        "    if (live != null) { observed = 10; }\n"
        "    if (liveCallable == 22) { observed = observed + 100; }\n"
        "    var suffixCaught = false;\n"
        "    try { weak.explode(); }\n"
        "    catch (error) { suffixCaught = true; }\n"
        "    var callableCaught = false;\n"
        "    try { weak(99); }\n"
        "    catch (error) { callableCaught = true; }\n"
        "    drop(shared);\n"
        "    var expired = weak?.add(failIfEvaluated());\n"
        "    var caught = 0;\n"
        "    try { weak.add(failIfEvaluated()); }\n"
        "    catch (error: NullReferenceError) { caught = 2; }\n"
        "    if (suffixCaught && callableCaught && expired == null) {\n"
        "        return observed + caught + 999;\n"
        "    }\n"
        "    return 0;\n"
        "}\n"
        "fn deep(depth: int, text: string): int { return 1 + deep(depth + 1, text); }\n"
        "fn overflow(): int {\n"
        "    try { return deep(0, \"x\"); }\n"
        "    catch (error) { return error.message == \"stack overflow\" ? 100000 : 0; }\n"
        "}\n"
        "return run() + sumTo(100) + overflow() + overflow();\n";

static void join(char *buffer, size_t size, const char *directory, const char *name) {
    int length = snprintf(buffer, size, "%s/%s", directory, name);
    assert(length > 0 && (size_t)length < size);
}

static void write_text(const char *path, const char *text) {
    FILE *file;
    assert(ZrTests_Path_EnsureParentDirectory(path));
    file = fopen(path, "wb");
    assert(file != NULL);
    assert(fwrite(text, 1u, strlen(text), file) == strlen(text));
    assert(fclose(file) == 0);
}

static SZrFunction *compile(SZrState *state) {
    SZrString *name = ZrCore_String_Create(state, (TZrNativeString)"main.zr", strlen("main.zr"));
    SZrFunction *function;
    assert(name != ZR_NULL);
    function = ZrParser_Source_Compile(state, SOURCE, strlen(SOURCE), name);
    assert(function != ZR_NULL);
    return function;
}

static void hash_bytes(const TZrByte *bytes, TZrSize length, TZrChar *buffer, TZrSize size) {
    TZrUInt64 hash = ZR_STABLE_HASH_FNV1A64_OFFSET_BASIS;
    for (TZrSize i = 0u; i < length; ++i) {
        hash ^= bytes[i];
        hash *= ZR_STABLE_HASH_FNV1A64_PRIME;
    }
    snprintf(buffer, size, ZR_STABLE_HASH_HEX_PRINTF_FORMAT, (unsigned long long)hash);
}

static int emit_project(const char *directory) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrBinaryWriterOptions binary;
    SZrAotWriterOptions options;
    TZrBytePtr blob = ZR_NULL;
    TZrSize blobLength = 0u;
    TZrChar hash[ZR_STABLE_HASH_HEX_BUFFER_LENGTH];
    TZrInt64 interpreted = 0;
    char path[ZR_TESTS_PATH_MAX];

    assert(state != ZR_NULL);
    function = compile(state);
    join(path, sizeof(path), directory, "native.zrp");
    write_text(path, PROJECT);
    join(path, sizeof(path), directory, "src/main.zr");
    write_text(path, SOURCE);

    memset(&binary, 0, sizeof(binary));
    binary.moduleName = "main";
    join(path, sizeof(path), directory, "bin/main.zro");
    assert(ZrTests_Path_EnsureParentDirectory(path));
    assert(ZrParser_Writer_WriteBinaryFileWithOptions(state, function, path, &binary));
    assert(ZrTests_ReadFileBytes(path, &blob, &blobLength) && blob != ZR_NULL && blobLength != 0u);
    hash_bytes(blob, blobLength, hash, sizeof(hash));

    memset(&options, 0, sizeof(options));
    options.moduleName = "main";
    options.inputKind = ZR_AOT_INPUT_KIND_BINARY;
    options.inputHash = hash;
    options.embeddedModuleBlob = blob;
    options.embeddedModuleBlobLength = blobLength;
    options.requireExecutableLowering = ZR_TRUE;
    join(path, sizeof(path), directory, "obj/main.obj");
    assert(ZrTests_Path_EnsureParentDirectory(path));
    if (!ZrParser_Writer_WriteAotObjectFileWithOptions(state, function, path, &options)) {
        fprintf(stderr, "native object was not written\n");
        return 1;
    }
    free(blob);

    /* The interpreter defines the expected value. */
    assert(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &interpreted));
    if (interpreted != EXPECTED_RESULT) {
        fprintf(stderr, "interpreter returned %lld\n", (long long)interpreted);
        return 1;
    }
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    return 0;
}

static int run_project(const char *directory) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrLibrary_Project *project;
    SZrTypeValue result;
    char path[ZR_TESTS_PATH_MAX];

    assert(state != ZR_NULL);
    join(path, sizeof(path), directory, "native.zrp");
    project = ZrLibrary_Project_New(state, (TZrNativeString)PROJECT, (TZrNativeString)path);
    assert(project != ZR_NULL);
    state->global->userData = project;
    assert(ZrLibrary_AotRuntime_ConfigureGlobal(state->global, ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_NATIVE, ZR_TRUE));
    ZrCore_Value_ResetAsNull(&result);
    if (!ZrLibrary_AotRuntime_ExecuteEntry(state, ZR_AOT_BACKEND_KIND_NATIVE, &result)) {
        const char *error = ZrLibrary_AotRuntime_GetLastError(state->global);
        fprintf(stderr, "native entry failed: %s\n", error != NULL ? error : "no diagnostic");
        return 1;
    }
    if (!ZR_VALUE_IS_TYPE_INT(result.type) || result.value.nativeObject.nativeInt64 != EXPECTED_RESULT ||
        ZrLibrary_AotRuntime_GetExecutedVia(state->global) != ZR_LIBRARY_EXECUTED_VIA_AOT_NATIVE) {
        fprintf(stderr, "result type %u value %lld via %s\n", (unsigned)result.type,
                (long long)result.value.nativeObject.nativeInt64,
                ZrLibrary_AotRuntime_ExecutedViaName(ZrLibrary_AotRuntime_GetExecutedVia(state->global)));
        return 1;
    }
    printf("executed_via=%s result=%lld\n",
           ZrLibrary_AotRuntime_ExecutedViaName(ZrLibrary_AotRuntime_GetExecutedVia(state->global)),
           (long long)result.value.nativeObject.nativeInt64);
    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    ZrTests_Runtime_State_Destroy(state);
    return 0;
}

static TZrBool read_all(const char *path, char **text, TZrSize *length) {
    TZrBytePtr bytes = ZR_NULL;
    if (!ZrTests_ReadFileBytes(path, &bytes, length) || bytes == ZR_NULL) return ZR_FALSE;
    *text = (char *)malloc((size_t)*length + 1u);
    assert(*text != NULL);
    memcpy(*text, bytes, (size_t)*length);
    (*text)[*length] = '\0';
    free(bytes);
    return ZR_TRUE;
}

static TZrBool contains_bytes(const char *data, TZrSize length, const char *needle) {
    size_t size = strlen(needle);
    for (size_t i = 0u; i + size <= length; ++i) {
        if (memcmp(data + i, needle, size) == 0) return ZR_TRUE;
    }
    return ZR_FALSE;
}

static int check_targets(void) {
    static const struct {
        const char *triple;
        TZrByte magic[2];
    } TARGETS[] = {{"x86_64-unknown-linux-gnu", {0x7F, 'E'}},
                   {"aarch64-unknown-linux-gnu", {0x7F, 'E'}},
                   {"x86_64-pc-windows-msvc", {0x64, 0x86}},
                   {"x86_64-apple-darwin", {0xCF, 0xFA}},
                   {"arm64-apple-darwin", {0xCF, 0xFA}}};
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    SZrAotWriterOptions options;
    char path[ZR_TESTS_PATH_MAX], expected[128];
    char *text = NULL;
    TZrSize length = 0u;

    assert(state != ZR_NULL);
    function = compile(state);
    memset(&options, 0, sizeof(options));
    options.moduleName = "quoted \"name\" with \\ and \x01";
    options.requireExecutableLowering = ZR_TRUE;

    for (size_t i = 0u; i < sizeof(TARGETS) / sizeof(TARGETS[0]); ++i) {
        assert(ZrTests_Path_GetGeneratedArtifact("aot_native_module", "cross", TARGETS[i].triple, ".o", path, sizeof(path)));
        options.targetTriple = TARGETS[i].triple;
        assert(ZrParser_Writer_WriteAotObjectFileWithOptions(state, function, path, &options));
        assert(read_all(path, &text, &length));
        assert(memcmp(text, TARGETS[i].magic, 2u) == 0);
        assert(contains_bytes(text, length, "ZrVm_GetAotCompiledModule"));
        assert(contains_bytes(text, length, "ZrLibrary_AotRuntime_"));
        assert(contains_bytes(text, length, options.moduleName));
        free(text);
    }

    /* 32-bit WebAssembly has no in-tree encoder; LLVM text for it uses the wasm32 value layout. */
    assert(ZrTests_Path_GetGeneratedArtifact("aot_native_module", "cross", "wasm32", ".o", path, sizeof(path)));
    remove(path);
    options.targetTriple = "wasm32-unknown-emscripten";
    assert(!ZrParser_Writer_WriteAotObjectFileWithOptions(state, function, path, &options));
    assert(!read_all(path, &text, &length));
    assert(ZrTests_Path_GetGeneratedArtifact("aot_native_module", "cross", "wasm32", ".ll", path, sizeof(path)));
    assert(ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, path, &options));
    assert(read_all(path, &text, &length));
    assert(strstr(text, "target triple = \"wasm32-unknown-emscripten\"") != NULL);
    assert(strstr(text, "%SZrTypeValue = type { [32 x i8] }") != NULL);
    assert(strstr(text, "%SZrTypeValueOnStack = type { [40 x i8] }") != NULL);
    assert(strstr(text, "quoted \\22name\\22 with \\5C and \\01") != NULL);
    free(text);

    /* A triple that would break the assembly is refused, and an old file survives. */
    options.targetTriple = "x\"\n";
    assert(!ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, path, &options));
    assert(read_all(path, &text, &length) && length != 0u);
    free(text);

    /* Without a triple the text keeps the host layout. */
    options.targetTriple = ZR_NULL;
    assert(ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, path, &options));
    assert(read_all(path, &text, &length));
    snprintf(expected, sizeof(expected), "%%SZrTypeValue = type { [%u x i8] }", (unsigned)sizeof(SZrTypeValue));
    assert(strstr(text, expected) != NULL && strstr(text, "target triple") == NULL);
    free(text);

    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    puts("aot_native_module: target checks passed");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 1) return check_targets();
    if (argc == 3 && strcmp(argv[1], "emit") == 0) return emit_project(argv[2]);
    if (argc == 3 && strcmp(argv[1], "run") == 0) return run_project(argv[2]);
    fprintf(stderr, "usage: test_aot_native_module [emit DIR | run DIR]\n");
    return 2;
}
