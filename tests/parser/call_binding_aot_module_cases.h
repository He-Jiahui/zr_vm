#ifndef ZR_TESTS_CALL_BINDING_AOT_MODULE_CASES_H
#define ZR_TESTS_CALL_BINDING_AOT_MODULE_CASES_H

#include "harness/module_fixture_support.h"
#include "zr_vm_core/gc.h"

#if defined(ZR_TESTS_AOT_SHARED_LIBRARY)
/* 供 sourceLoader 回调借用；每个用例在编译 provider 前重设，回调不得跨用例保留。 */
static ZrTestsFixtureSource binding_aot_provider;

/* 编译 main 时从当前用例的 provider 文本提供导入源码，Io 的关闭由消费方负责。 */
static TZrBool binding_aot_source_loader(SZrState *state, TZrNativeString path,
        TZrNativeString hash, SZrIo *io) {
    return ZrTests_Fixture_SourceLoaderFromArray(state, path, hash, io, &binding_aot_provider, 1u);
}

/* 依次产出二进制模块、嵌入该模块的 AOT 源和共享库，供后续项目加载验证。 */
/* BUG: 读取 blob 后任一 Unity 断言失败都会 longjmp，跳过 blob/function 释放；包含方的空 tearDown 无法回收。 */
static void write_binding_aot_module(SZrState *state, const char *suite,
        const char *module, const char *source, EZrAotBackendKind backend) {
    TZrChar sourcePath[ZR_TESTS_PATH_MAX], binaryPath[ZR_TESTS_PATH_MAX];
    TZrChar generatedPath[ZR_TESTS_PATH_MAX], libraryPath[ZR_TESTS_PATH_MAX];
    TZrChar sourceHash[ZR_STABLE_HASH_HEX_BUFFER_LENGTH], zroHash[ZR_STABLE_HASH_HEX_BUFFER_LENGTH];
    TZrChar libraryName[128], sourceName[128];
    TZrBytePtr blob = ZR_NULL;
    TZrSize blobLength = 0u;
    SZrBinaryWriterOptions binaryOptions = {0};
    SZrAotWriterOptions options = {0};
    SZrFunction *function;
    char command[4096];
    snprintf(sourceName, sizeof(sourceName), "%s.zr", module);
    snprintf(libraryName, sizeof(libraryName), "zrvm_aot_%s", module);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite, "runtime_project/src", module,
            ".zr", sourcePath, sizeof(sourcePath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite, "runtime_project/bin", module,
            ".zro", binaryPath, sizeof(binaryPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite,
            backend == ZR_AOT_BACKEND_KIND_C ? "runtime_project/bin/aot_c/src" : "runtime_project/bin/aot_llvm/src", module,
            backend == ZR_AOT_BACKEND_KIND_C ? ".c" : ".ll", generatedPath, sizeof(generatedPath)));
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite,
            backend == ZR_AOT_BACKEND_KIND_C ? "runtime_project/bin/aot_c/lib" : "runtime_project/bin/aot_llvm/lib", libraryName,
            ZR_TESTS_AOT_LIBRARY_EXTENSION, libraryPath, sizeof(libraryPath)));
    write_text_file_or_fail(sourcePath, source);
    function = compile_source(state, source, sourceName);
    TEST_ASSERT_NOT_NULL(function);
    hash_file_or_fail(sourcePath, sourceHash, sizeof(sourceHash));
    binaryOptions.moduleName = module;
    binaryOptions.moduleHash = sourceHash;
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteBinaryFileWithOptions(state, function, binaryPath, &binaryOptions));
    hash_file_or_fail(binaryPath, zroHash, sizeof(zroHash));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(binaryPath, &blob, &blobLength));
    options.moduleName = module;
    options.inputKind = ZR_AOT_INPUT_KIND_BINARY;
    options.inputHash = zroHash;
    options.embeddedModuleBlob = blob;
    options.embeddedModuleBlobLength = blobLength;
    options.requireExecutableLowering = ZR_TRUE;
    TEST_ASSERT_TRUE(backend == ZR_AOT_BACKEND_KIND_C
            ? ZrParser_Writer_WriteAotCFileWithOptions(state, function, generatedPath, &options)
            : ZrParser_Writer_WriteAotLlvmFileWithOptions(state, function, generatedPath, &options));
    snprintf(command, sizeof(command),
            "\"%s\" %s -fPIC -shared " ZR_TESTS_AOT_PLATFORM_FLAG " -DZR_DEBUG "
            "-I\"%s/zr_vm_common/include\" -I\"%s/zr_vm_core/include\" -I\"%s/zr_vm_library/include\" "
            "\"%s\" -L\"%s\" -Wl,-rpath,\"%s\" " ZR_TESTS_AOT_LINK_FLAGS "-o \"%s\"",
            backend == ZR_AOT_BACKEND_KIND_C ? ZR_VM_TESTS_C_COMPILER : "clang",
            backend == ZR_AOT_BACKEND_KIND_C ? "-std=c11" : ZR_VM_TESTS_LLVM_POINTER_FLAGS,
            ZR_VM_TESTS_REPO_ROOT, ZR_VM_TESTS_REPO_ROOT,
            ZR_VM_TESTS_REPO_ROOT, generatedPath, ZR_VM_TESTS_BUILD_LIB_DIR,
            ZR_VM_TESTS_BUILD_LIB_DIR, libraryPath);
    TEST_ASSERT_EQUAL_INT(0, run_command_expect_success(command));
    free(blob);
    /* The compiler VM keeps class prototypes across module writes. */
    ZrCore_Function_ReleaseHostRoot(state, function);
    ZrCore_GarbageCollector_GcFull(state, ZR_TRUE);
}
#endif

/* 分别用编译 VM 和运行 VM 检验跨模块绑定；重载后的缓存必须指向 provider thunk 且发生命中。 */
/* BUG: 创建 state/project 后断言失败会跳过局部清理；包含方 tearDown 为空，VM 与项目资源遗留到进程退出。 */
static void assert_aot_module_binding_backend(const char *suite, const char *providerSource,
        const char *consumerSource, EZrAotBackendKind backend, TZrInt64 expected, TZrUInt32 expectedImports) {
#if !defined(ZR_TESTS_AOT_SHARED_LIBRARY)
    (void)suite; (void)providerSource; (void)consumerSource; (void)backend;
    (void)expected; (void)expectedImports;
    TEST_IGNORE_MESSAGE("AOT module binding execution uses the Unix shared-library loader");
#else
    const char *projectJson = "{\"name\":\"call-binding-modules\",\"source\":\"src\",\"binary\":\"bin\",\"entry\":\"main\"}";
    TZrChar projectPath[ZR_TESTS_PATH_MAX];
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrLibrary_Project *project;
    SZrObjectModule *module;
    SZrMetadataRuntime *metadata;
    SZrTypeValue result;
    TZrUInt32 boundCalls = 0u;
    TEST_ASSERT_NOT_NULL(state);
    /* 编译阶段回调只在首个 VM 有效，输出落盘后销毁该 VM，再由项目运行时加载。 */
    if (providerSource != ZR_NULL) {
        binding_aot_provider = (ZrTestsFixtureSource)ZR_TESTS_FIXTURE_SOURCE_TEXT("provider", providerSource);
        state->global->sourceLoader = binding_aot_source_loader;
        state->global->compileSource = ZrParser_Source_Compile;
        write_binding_aot_module(state, suite, "provider", providerSource, backend);
    }
    write_binding_aot_module(state, suite, "main", consumerSource, backend);
    ZrTests_Runtime_State_Destroy(state);

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(suite, "runtime_project", "project",
            ".zrp", projectPath, sizeof(projectPath)));
    write_text_file_or_fail(projectPath, projectJson);
    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    project = ZrLibrary_Project_New(state, (TZrNativeString)projectJson, projectPath);
    TEST_ASSERT_NOT_NULL(project);
    state->global->userData = project;
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_ConfigureGlobal(state->global,
            backend == ZR_AOT_BACKEND_KIND_C ? ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_C : ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM,
            ZR_TRUE));
    ZrCore_Value_ResetAsNull(&result);
    TEST_ASSERT_TRUE_MESSAGE(ZrLibrary_AotRuntime_ExecuteEntry(state, backend, &result),
            ZrLibrary_AotRuntime_GetLastError(state->global));
    TEST_ASSERT_TRUE(ZR_VALUE_IS_TYPE_INT(result.type));
    TEST_ASSERT_EQUAL_INT64(expected, result.value.nativeObject.nativeInt64);
    TEST_ASSERT_EQUAL_INT(backend == ZR_AOT_BACKEND_KIND_C ? ZR_LIBRARY_EXECUTED_VIA_AOT_C : ZR_LIBRARY_EXECUTED_VIA_AOT_LLVM,
                          ZrLibrary_AotRuntime_GetExecutedVia(state->global));
    module = ZrLibrary_AotRuntime_ModuleLoader(state, ZrCore_String_CreateFromNative(state, "main"), project->aotRuntime);
    TEST_ASSERT_NOT_NULL(module);
    metadata = ZrCore_Module_GetMetadataRuntime(module);
    TEST_ASSERT_NOT_NULL(metadata);
    for (TZrUInt32 index = 0u; index < metadata->metadataFunction->callSiteCacheLength; ++index) {
        SZrFunctionCallSiteCacheEntry *entry = &metadata->metadataFunction->callSiteCaches[index];
        if (entry->bindingLocation.kind != ZR_CALL_BINDING_RELOCATION_VM_MODULE) continue;
        TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_AOT, entry->binding.target.targetKind);
        TEST_ASSERT_NOT_NULL(entry->binding.target.aot.thunk);
        TEST_ASSERT_GREATER_THAN_UINT64(0u, entry->runtimeHitCount);
        ++boundCalls;
    }
    TEST_ASSERT_EQUAL_UINT32(expectedImports, boundCalls);
    /* userData 借用 project，必须先解除引用再释放项目和运行 VM。 */
    state->global->userData = ZR_NULL;
    ZrLibrary_Project_Free(state, project);
    ZrTests_Runtime_State_Destroy(state);
#endif
}

/* C 后端的固定入口，和 LLVM 用例共用跨模块重定位断言。 */
static void assert_aot_module_binding(const char *suite, const char *providerSource, const char *consumerSource) {
    assert_aot_module_binding_backend(suite, providerSource, consumerSource, ZR_AOT_BACKEND_KIND_C, 42, 1u);
}

/* LLVM 导入 provider 时也必须从模块元数据恢复可调用目标。 */
static void test_aot_llvm_imports_provider_without_internal_bindings(void) {
    assert_aot_module_binding_backend("aot_llvm_binding_module_function", "pub fn answer(): int { return 42; }",
            "var provider = import(\"provider\"); return provider.answer();", ZR_AOT_BACKEND_KIND_LLVM, 42, 1u);
}

static void check_imported_capture_with_later_loop(const char *suite, EZrAotBackendKind backend) {
    assert_aot_module_binding_backend(suite,
            "pub fn f0(): int { return 40; } pub fn f1(): int { return 41; } "
            "pub fn f2(): int { return 42; } pub fn f3(): int { return f2(); } "
            "fn g(): int { for (var i = 0; i < 3; i += 1) { var x = i; } return 0; }",
            "let v = import(\"provider\"); return v.f3();",
            backend, 42, 1u);
}

static void test_aot_c_imported_capture_with_later_loop(void) {
    check_imported_capture_with_later_loop("aot_c_binding_capture_with_later_loop", ZR_AOT_BACKEND_KIND_C);
}

static void test_aot_llvm_imported_capture_with_later_loop(void) {
    check_imported_capture_with_later_loop("aot_llvm_binding_capture_with_later_loop", ZR_AOT_BACKEND_KIND_LLVM);
}

/* 带源码哈希的嵌套函数在常量池和子函数表中应共用一个 thunk。 */
static void check_imported_nested_function(const char *suite, EZrAotBackendKind backend) {
    assert_aot_module_binding_backend(suite,
            "pub fn answer(n: int): int { fn inner(): int { return n + 2; } return inner(); }",
            "let v = import(\"provider\"); return v.answer(40);",
            backend, 42, 1u);
}

static void test_aot_c_imported_nested_function(void) {
    check_imported_nested_function("aot_c_binding_nested_function", ZR_AOT_BACKEND_KIND_C);
}

static void test_aot_llvm_imported_nested_function(void) {
    check_imported_nested_function("aot_llvm_binding_nested_function", ZR_AOT_BACKEND_KIND_LLVM);
}

static void check_imported_null_argument(const char *suite, EZrAotBackendKind backend) {
    assert_aot_module_binding_backend(suite,
            "pub fn g(): string { return \"9\"; } "
            "pub fn f(a: object, b: string): int { if (a == null) { return 42; } return 0; }",
            "let v = import(\"provider\"); fn consume(x: string): string { return x; } "
            "consume(v.g()); return v.f(null, \"\");",
            backend, 42, 2u);
}

static void test_aot_c_imported_null_argument(void) {
    check_imported_null_argument("aot_c_binding_null_argument", ZR_AOT_BACKEND_KIND_C);
}

static void test_aot_llvm_imported_null_argument(void) {
    check_imported_null_argument("aot_llvm_binding_null_argument", ZR_AOT_BACKEND_KIND_LLVM);
}

/* 普通导出函数经 C AOT 模块导入后应绑定到 provider thunk。 */
static void test_aot_imported_module_function_uses_provider_thunk(void) {
    assert_aot_module_binding("aot_binding_module_function", "pub fn answer(): int { return 42; }",
            "var provider = import(\"provider\"); return provider.answer();");
}

/* 静态成员调用经过模块导入后仍应使用 provider 的 AOT 目标。 */
static void test_aot_imported_static_method_uses_provider_thunk(void) {
    assert_aot_module_binding("aot_binding_module_static", "pub class Math { pub static fn answer(): int { return 42; } }",
            "var provider = import(\"provider\"); return provider.Math.answer();");
}

/* provider 函数读取模块变量时，跨模块绑定不得丢失其模块捕获。 */
static void test_aot_imported_function_preserves_module_capture(void) {
    assert_aot_module_binding("aot_binding_module_capture", "var offset: int = 42; pub fn answer(): int { return offset; }",
            "var provider = import(\"provider\"); return provider.answer();");
}

static void test_aot_imported_instance_method_preserves_module_capture(void) {
    assert_aot_module_binding("aot_binding_instance_capture",
            "let n = 42; pub class Box { pub fn read(): int { return n; } }",
            "let p = import(\"provider\"); var a = new p.Box(); return a.read();");
}

static void test_aot_imported_static_method_preserves_module_capture(void) {
    assert_aot_module_binding("aot_binding_static_capture",
            "let n = 42; pub class Box { pub static fn read(): int { return n; } }",
            "let p = import(\"provider\"); return p.Box.read();");
}

static const char sharedReads[] =
        "let p = import(\"provider\"); var a = new p.Box(); var b = new p.Box(); "
        "var x = a.read(); var y = b.read(); var z = a.read(); return x*100+y*10+z;";

static void test_aot_imported_shared_counter_mixes_scalar_and_frame(void) {
    assert_aot_module_binding_backend("aot_binding_shared_counter",
            "var n: int = 0; pub class Box { pub fn read(): int { n = n + 1; return n; } }",
            sharedReads, ZR_AOT_BACKEND_KIND_C, 123, 3u);
}

static void test_aot_imported_plain_reads_mix_scalar_and_frame(void) {
    assert_aot_module_binding_backend("aot_binding_plain_reads",
            "pub class Box { pub fn read(): int { return 1; } }",
            sharedReads, ZR_AOT_BACKEND_KIND_C, 111, 3u);
}

/* Keep the methods on one source line: their names and instruction counts match. */
#define AOT_TEST_VALUES "let baseValue = 9; let firstValue = 17; let secondValue = 25; "
#define AOT_TEST_VIRTUAL AOT_TEST_VALUES \
        "pub class Base { pub virtual fn read(): int { return baseValue; } } " \
        "pub class First : Base { pub override fn read(): int { return firstValue; } } " \
        "pub class Second : Base { pub override fn read(): int { return secondValue; } } "
#define AOT_TEST_INTERFACE AOT_TEST_VALUES \
        "pub interface Base { fn read(): int; } " \
        "pub class First : Base { pub fn read(): int { return firstValue; } } " \
        "pub class Second : Base { pub fn read(): int { return secondValue; } } "
#define AOT_TEST_LOCAL_CALLS "fn readValue(x: Base): int { return x.read(); } " \
        "return readValue(new First())*10000 + readValue(new Second())*100 + readValue(new First());"

static void test_aot_local_virtual_distinct_thunks(void) {
    assert_aot_module_binding_backend("aot_binding_local_virtual", ZR_NULL,
            AOT_TEST_VIRTUAL AOT_TEST_LOCAL_CALLS, ZR_AOT_BACKEND_KIND_C, 172517, 0u);
}

static void test_aot_local_interface_distinct_thunks(void) {
    assert_aot_module_binding_backend("aot_binding_local_interface", ZR_NULL,
            AOT_TEST_INTERFACE AOT_TEST_LOCAL_CALLS, ZR_AOT_BACKEND_KIND_C, 172517, 0u);
}

static const char typedRead[] = "let p = import(\"provider\"); var a: p.Base = new p.First(); return a.read();";

static void test_aot_imported_virtual_uses_override_capture(void) {
    assert_aot_module_binding_backend("aot_binding_typed_virtual", AOT_TEST_VIRTUAL,
            typedRead, ZR_AOT_BACKEND_KIND_C, 17, 1u);
}

static void test_aot_imported_interface_uses_implementation_capture(void) {
    /* This consumer uses a dynamic member lookup, not a VM_MODULE relocation. */
    assert_aot_module_binding_backend("aot_binding_typed_interface", AOT_TEST_INTERFACE,
            typedRead, ZR_AOT_BACKEND_KIND_C, 17, 0u);
}

static const char importedReads[] =
        "let p = import(\"provider\"); fn readValue(x: p.Base): int { return x.read(); } "
        "return readValue(new p.First())*10000 + readValue(new p.Second())*100 + readValue(new p.First());";

static void test_aot_imported_virtual_alternates_receivers(void) {
    assert_aot_module_binding_backend("aot_binding_virtual_receivers", AOT_TEST_VIRTUAL,
            importedReads, ZR_AOT_BACKEND_KIND_C, 172517, 0u);
}

static void test_aot_imported_interface_alternates_receivers(void) {
    assert_aot_module_binding_backend("aot_binding_interface_receivers", AOT_TEST_INTERFACE,
            importedReads, ZR_AOT_BACKEND_KIND_C, 172517, 0u);
}

#undef AOT_TEST_LOCAL_CALLS
#undef AOT_TEST_INTERFACE
#undef AOT_TEST_VIRTUAL
#undef AOT_TEST_VALUES

#endif
