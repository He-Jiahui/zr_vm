#include "unity.h"

#include "harness/module_fixture_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/call_binding.h"
#include "zr_vm_core/module.h"

/* 每个 Unity 用例独占运行态和 provider，缓存代际不能泄漏到下一用例。 */
static SZrState *state;
static ZrTestsFixtureSource provider;

/* 模块导入回调借用 provider；只有该用例的 state 存活期间路径和内容才有效。 */
static TZrBool source_loader(SZrState *vm, TZrNativeString path, TZrNativeString hash, SZrIo *io) {
    return ZrTests_Fixture_SourceLoaderFromArray(vm, path, hash, io, &provider, 1u);
}

void setUp(void) {
    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    state->global->sourceLoader = source_loader;
    state->global->compileSource = ZrParser_Source_Compile;
    memset(&provider, 0, sizeof(provider));
    provider.path = "call_binding_provider";
}

/* 销毁运行态时同时结束本轮模块缓存与 provider 回调的使用期。 */
void tearDown(void) {
    ZrTests_Runtime_State_Destroy(state);
    state = ZR_NULL;
}

/* 用固定消费端路径编译，使各用例只比较 provider 绑定契约的差异。 */
static SZrFunction *compile_consumer(const char *source) {
    return ZrParser_Source_Compile(state, source, strlen(source),
            ZrCore_String_CreateFromNative(state, "call_binding_consumer.zr"));
}

/* 只选导入模块的直接调用绑定，排除消费端自身和动态调用缓存。 */
static SZrFunctionCallSiteCacheEntry *module_binding(SZrFunction *function) {
    for (TZrUInt32 index = 0u; index < function->callSiteCacheLength; ++index) {
        SZrFunctionCallSiteCacheEntry *entry = &function->callSiteCaches[index];
        if (entry->bindingLocation.kind == ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
            entry->binding.contract.bindingKind == ZR_CALL_BINDING_DIRECT &&
            entry->binding.contract.moduleSignatureHash != function->moduleSignatureHash) return entry;
    }
    return ZR_NULL;
}

/* 同时验证编译期 token、运行期目标和命中次数，防止结果正确但退化为动态查找。 */
static void assert_module_call(const char *providerSource, const char *consumer, TZrInt64 expected) {
    SZrFunction *function;
    SZrFunctionCallSiteCacheEntry *entry;
    TZrInt64 result = 0;
    provider.source = providerSource;
    function = compile_consumer(consumer);
    TEST_ASSERT_NOT_NULL(function);
    entry = module_binding(function);
    TEST_ASSERT_NOT_NULL_MESSAGE(entry, "Imported call must publish a provider binding");
    TEST_ASSERT_NOT_EQUAL_UINT32(0u, entry->binding.contract.targetMetadataToken);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(expected, result);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_VM, entry->binding.target.targetKind);
    TEST_ASSERT_NOT_NULL(entry->binding.target.vm.function);
    TEST_ASSERT_GREATER_THAN_UINT64(0u, entry->runtimeHitCount);
}

/* 模块级导出应以 provider 的稳定身份绑定。 */
static void test_source_module_function_is_token_bound(void) {
    assert_module_call("pub fn answer(): int { return 31; }",
            "var provider = import(\"call_binding_provider\"); return provider.answer();", 31);
}

static void test_generic_module_function_can_be_called(void) {
    assert_module_call("pub fn last<T>(items: T[], f: fn(T) -> T): T { return f(items[1]); }",
            "var provider = import(\"call_binding_provider\"); "
            "return provider.last<int>([4, 7], fn(k: int): int { return k * 3; });", 21);
}

/* The consumer has no function of its own to bind to, so only the result counts. */
static void assert_module_result(const char *providerSource, const char *consumer, TZrInt64 expected) {
    SZrFunction *function;
    TZrInt64 result = 0;
    provider.source = providerSource;
    function = compile_consumer(consumer);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(expected, result);
}

#define POINT_SOURCE \
    "pub struct Point { pub var x: int; pub var y: int; " \
    "pub @constructor(x: int, y: int = 5) { this.x = x; this.y = y; } " \
    "pub fn sum(): int { return this.x + this.y; } } "

static void test_module_struct_can_be_constructed(void) {
    assert_module_result(POINT_SOURCE,
            "var provider = import(\"call_binding_provider\"); return init provider.Point(3, 4).sum();", 7);
    assert_module_result(POINT_SOURCE,
            "var provider = import(\"call_binding_provider\"); var p = init provider.Point(3); return p.sum();", 8);
    assert_module_result(POINT_SOURCE,
            "var { Point } = import(\"call_binding_provider\"); var p = init Point(y: 1, x: 3); "
            "return p.x * 10 + p.y;", 31);
}

static void test_module_struct_constructor_is_checked(void) {
    provider.source = POINT_SOURCE "pub struct Hidden { pri @constructor(x: int) { } }";
    TEST_ASSERT_NULL(compile_consumer("var provider = import(\"call_binding_provider\"); "
                                      "return init provider.Point(\"a\", 4).x;"));
    TEST_ASSERT_NULL(compile_consumer("var provider = import(\"call_binding_provider\"); "
                                      "return init provider.Point(1, 2, 3).x;"));
    TEST_ASSERT_NULL(compile_consumer("var provider = import(\"call_binding_provider\"); "
                                      "var h = init provider.Hidden(3); return 1;"));
}

/* The class takes a number in the module but not in the consumer. Box and Point have other numbers there. */
static void test_nested_struct_of_a_module_can_be_returned(void) {
    assert_module_result("pub class First { pub var n: int; } " POINT_SOURCE
            "pub struct Box { pub var p: Point; pub @constructor(p: Point) { this.p = p; } } "
            "pub fn box(x: int): Box { return init Box(init Point(x, 2)); }",
            "var provider = import(\"call_binding_provider\"); var a = provider.box(4); "
            "var b = init provider.Box(init provider.Point(6, 7)); "
            "return a.p.x * 1000 + a.p.y * 100 + b.p.x * 10 + b.p.y;", 4267);
}

static void test_array_of_module_structs(void) {
    const char *source = POINT_SOURCE "pub fn points(x: int): Point[] { return [init Point(x), init Point(x + 1)]; } "
            "pub fn total(points: Point[]): int { return points[0].sum() * 100 + points[1].sum(); }";

    assert_module_result(source,
            "var provider = import(\"call_binding_provider\"); "
            "fn last(points: provider.Point[]): provider.Point { return points[points.length - 1]; } "
            "var points: provider.Point[] = [init provider.Point(3, 4), init provider.Point(5)]; "
            "return provider.total(points) * 10 + last(provider.points(7)).x;", 7108);
}

/* The type argument has the same name as the type of the values. */
static void test_module_struct_is_a_type_argument(void) {
    assert_module_result(POINT_SOURCE "pub fn points(x: int): Point[] { return [init Point(x)]; }",
            "var provider = import(\"call_binding_provider\"); "
            "class Box<T> { pub var items: T[]; pub @constructor(items: T[]) { this.items = items; } } "
            "fn first(box: Box<provider.Point>): int { return box.items[0].sum(); } "
            "return first(new Box<provider.Point>(provider.points(3)));", 8);
}

/* The method changes the element of the array, not a copy. */
static void test_method_changes_an_array_element_of_a_module_struct(void) {
    assert_module_result("pub struct Counter { pub var n: int; pub @constructor(n: int) { this.n = n; } "
            "pub fn add(k: int): int { this.n = this.n + k; return this.n; } } "
            "pub fn counters(): Counter[] { return [init Counter(1), init Counter(2)]; }",
            "var provider = import(\"call_binding_provider\"); var items = provider.counters(); "
            "var result = items[1].add(5); return result * 10 + items[1].n;", 77);
}

static void test_generic_module_function_infers_its_type_argument(void) {
    assert_module_call("pub fn count<T>(items: T[]): int { return items.length; }",
            "var provider = import(\"call_binding_provider\"); return provider.count([\"a\", \"b\"]);", 2);
}

/* 静态类型方法也需保留所属 provider 的绑定身份。 */
static void test_source_module_static_type_method_is_token_bound(void) {
    assert_module_call("pub class Math { pub static fn answer(): int { return 37; } }",
            "var provider = import(\"call_binding_provider\"); return provider.Math.answer();", 37);
}

static void test_source_module_call_meta_is_token_bound(void) {
    assert_module_call("pub class Callable { pub @call(value: int): int { return value + 5; } }",
            "var provider = import(\"call_binding_provider\"); "
            "var callable = new provider.Callable(); return callable(3);", 8);
}

/* 直接绑定不得绕开模块初始化产生的闭包状态。 */
static void test_module_function_keeps_captured_module_state(void) {
    assert_module_call("var offset: int = 41; pub fn answer(): int { return offset; }",
            "var provider = import(\"call_binding_provider\"); return provider.answer();", 41);
}

static void test_imported_instance_method_keeps_captured_module_state(void) {
    assert_module_call("let bias = 40; pub class Counter { pub fn add(value: int): int { return value + bias; } }",
            "var provider = import(\"call_binding_provider\"); var counter = new provider.Counter(); "
            "return counter.add(2);", 42);
}

static void test_imported_static_method_keeps_captured_module_state(void) {
    assert_module_call("let bias = 42; pub class Counter { pub static fn answer(): int { return bias; } }",
            "var provider = import(\"call_binding_provider\"); return provider.Counter.answer();", 42);
}

/* 二进制 provider 与源码 provider 应暴露相同的函数、类型绑定契约。 */
static void test_binary_provider_keeps_function_and_type_contracts(void) {
    TZrChar path[512];
    TZrByte *bytes;
    SZrFunction *consumer;
    TZrInt64 result = 0;
    snprintf(path, sizeof(path), "%s/call_binding_provider.zro", ZR_VM_TESTS_BINARY_DIR);
    bytes = ZrTests_Fixture_BuildBinaryFile(state,
            "pub fn answer(): int { return 7; } "
            "pub fn last<T>(items: T[], f: fn(T) -> T): T { return f(items[1]); } "
            "pub class Math { pub static fn answer(): int { return 13; } "
            "pub @call(value: int): int { return value + 5; } }",
            path, ZR_FALSE, &provider.length);
    TEST_ASSERT_NOT_NULL(bytes);
    provider.bytes = bytes;
    provider.isBinary = ZR_TRUE;
    consumer = compile_consumer("var provider = import(\"call_binding_provider\"); "
            "var callable = new provider.Math(); "
            "return provider.answer() + provider.Math.answer() + callable(3) + "
            "provider.last<int>([1, 2], fn(k: int): int { return k * 50; });");
    TEST_ASSERT_NOT_NULL(consumer);
    TEST_ASSERT_NOT_NULL(module_binding(consumer));
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, consumer, &result));
    TEST_ASSERT_EQUAL_INT64(128, result);
    free(bytes);
    remove(path);
}

/* 清除旧模块缓存后，已编译消费端必须拒绝旧代际并重新解析到新函数。 */
static void test_provider_reload_rebinds_existing_calls(void) {
    SZrFunction *consumer;
    SZrFunctionCallSiteCacheEntry *entry;
    SZrFunction *oldFunction;
    SZrCallBinding staleBinding;
    SZrCallBindingDiagnostic diagnostic = {0};
    TZrInt64 result = 0;
    provider.source = "pub fn answer(): int { return 43; }";
    consumer = compile_consumer("var provider = import(\"call_binding_provider\"); return provider.answer();");
    TEST_ASSERT_NOT_NULL(consumer);
    entry = module_binding(consumer);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, consumer, &result));
    TEST_ASSERT_EQUAL_INT64(43, result);
    oldFunction = entry->binding.target.vm.function;
    staleBinding = entry->binding;
    ZrCore_Module_RemoveFromCache(state, ZrCore_String_CreateFromNative(state, "call_binding_provider"));
    TEST_ASSERT_NULL(ZrCore_Module_GetFromCache(state,
            ZrCore_String_CreateFromNative(state, "call_binding_provider")));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION,
            ZrCore_CallBinding_Validate(&staleBinding, consumer->callBindingGeneration, &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, diagnostic.status);
    provider.source = "pub fn answer(): int { return 47; }";
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, consumer, &result));
    TEST_ASSERT_EQUAL_INT64(47, result);
    TEST_ASSERT_NOT_NULL(entry->binding.target.vm.function);
    TEST_ASSERT_TRUE(entry->binding.target.vm.function != oldFunction);
}

/* Running the consumer again would import the provider again and link a fresh target, so this asks the call
 * site directly. */
static void test_module_call_rejects_a_stale_target(void) {
    SZrFunction *function;
    SZrFunctionCallSiteCacheEntry *entry;
    SZrCallBindingDiagnostic diagnostic;
    SZrTypeValue callable;
    TZrUInt64 hits;
    TZrInt64 result = 0;

    provider.source = "pub fn answer(): int { return 31; }";
    function = compile_consumer("var provider = import(\"call_binding_provider\"); return provider.answer();");
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(31, result);
    entry = module_binding(function);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_EQUAL_UINT32(0u, entry->binding.contract.ownerTypeToken);
    TEST_ASSERT_EQUAL_UINT32(ZR_CALL_BINDING_TARGET_VM, entry->binding.target.targetKind);
    TEST_ASSERT_TRUE(entry->binding.target.targetGeneration != 0u);

    ZrCore_Value_ResetAsNull(&callable);
    hits = entry->runtimeHitCount;
    TEST_ASSERT_TRUE(ZrCore_CallBinding_TryPrepareKnownCall(
            state, function, entry->instructionIndex, &callable, &diagnostic));
    TEST_ASSERT_TRUE(entry->runtimeHitCount == hits + 1u);
    ++entry->binding.target.vm.function->callBindingGeneration;
    TEST_ASSERT_FALSE(ZrCore_CallBinding_TryPrepareKnownCall(
            state, function, entry->instructionIndex, &callable, &diagnostic));
    TEST_ASSERT_EQUAL_INT(ZR_CALL_BINDING_STALE_GENERATION, diagnostic.status);
}

#include "test_call_binding_module_imported_meta.inc"
#include "test_call_binding_module_imported_instance.inc"
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_source_module_function_is_token_bound);
    RUN_TEST(test_generic_module_function_can_be_called);
    RUN_TEST(test_generic_module_function_infers_its_type_argument);
    RUN_TEST(test_module_struct_can_be_constructed);
    RUN_TEST(test_module_struct_constructor_is_checked);
    RUN_TEST(test_nested_struct_of_a_module_can_be_returned);
    RUN_TEST(test_array_of_module_structs);
    RUN_TEST(test_module_struct_is_a_type_argument);
    RUN_TEST(test_method_changes_an_array_element_of_a_module_struct);
    RUN_TEST(test_source_module_static_type_method_is_token_bound);
    RUN_TEST(test_source_module_call_meta_is_token_bound);
    RUN_TEST(test_module_function_keeps_captured_module_state);
    RUN_TEST(test_imported_instance_method_keeps_captured_module_state);
    RUN_TEST(test_imported_static_method_keeps_captured_module_state);
    RUN_TEST(test_binary_provider_keeps_function_and_type_contracts);
    RUN_TEST(test_provider_reload_rebinds_existing_calls);
    RUN_TEST(test_module_call_rejects_a_stale_target);
    RUN_TEST(test_source_module_meta_call_is_token_bound);
    RUN_TEST(test_imported_meta_rejects_missing_or_wrong_call_slot);
    RUN_TEST(test_imported_meta_rejects_ambiguous_meta_function);
    RUN_TEST(test_imported_meta_rejects_static_call_receiver_abi);
    RUN_TEST(test_imported_meta_keeps_contract_layout_and_receiver_guards);
    RUN_TEST(test_source_module_instance_method_uses_provider_dispatch);
    return UNITY_END();
}
