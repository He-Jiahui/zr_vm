#include "unity.h"

#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_parser.h"

// 每个场景自建 VM，Unity fixture 不分配共享状态。
void setUp(void) {}

// BUG: 断言失败会从测试体 longjmp 到 Unity；本地 state 的末尾 Destroy 因而被跳过。
void tearDown(void) {}

// 以独立源文件编译测试程序；返回的函数随 state 的 GC 生命周期存在。
static SZrFunction *compile_source(SZrState *state, const char *source, const char *sourceNameText) {
    SZrString *sourceName;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_NOT_NULL(sourceNameText);

    sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
    TEST_ASSERT_NOT_NULL(sourceName);
    return ZrParser_Source_Compile(state, source, strlen(source), sourceName);
}

// 创建函数返回的闭包必须延长捕获局部值的寿命，离开 makeRunner 后仍可读 seed。
static void test_returned_lambda_preserves_captured_local_value(void) {
    const char *source =
            "fn makeRunner() {\n"
            "    var seed = 4;\n"
            "    return fn() => {\n"
            "        return seed + 1;\n"
            "    };\n"
            "}\n"
            "var runner = makeRunner();\n"
            "return runner();";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = compile_source(state, source, "closure_capture_runtime_fixture.zr");
    TEST_ASSERT_NOT_NULL(function);

    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(5, result);

    ZrTests_Runtime_State_Destroy(state);
}

static void test_comptime_if_captures_only_the_selected_arm(void) {
    const char *source =
            "var discarded = 17;\n"
            "var selected = 42;\n"
            "var runner = fn() => {\n"
            "    comptime if (false) { return discarded; } else { return selected; }\n"
            "};\n"
            "return runner();";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source, "comptime_capture.zr");
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_EQUAL_UINT32(1, function->childFunctionLength);
    TEST_ASSERT_EQUAL_UINT32(1, function->childFunctionList[0].closureValueLength);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(42, result);
    ZrTests_Runtime_State_Destroy(state);
}

static TZrInt64 run_int64(const char *source) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function = compile_source(state, source, "closure_return_runtime.zr");
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    ZrTests_Runtime_State_Destroy(state);
    return result;
}

/* The arguments of init and the parts of a template string are expressions like any other. */
static void test_lambda_captures_names_in_init_arguments_and_template_strings(void) {
    TEST_ASSERT_EQUAL_INT64(
            304,
            run_int64("struct P { pub var x: int; pub var y: int;\n"
                      "  pub @constructor(x: int, y: int) { this.x = x; this.y = y; } }\n"
                      "fn f(): int { var a = 3; var g = fn(k: int): int => { var p = init P(a, k); return p.x * 100 + p.y; };\n"
                      "  return g(4); }\n"
                      "return f();"));
    TEST_ASSERT_EQUAL_INT64(
            6,
            run_int64("fn f(): int { var name = \"item\"; var g = fn(k: int): string => { return `${name}-${k}`; };\n"
                      "  return g(4).length; }\n"
                      "return f();"));
}

/* An integer result of a callable that is declared to return a float is a float, so 3 / 2 is 1.5. */
static void test_integer_results_convert_to_the_declared_float(void) {
    TEST_ASSERT_EQUAL_INT64(
            15, run_int64("fn g(k: int): float { return k; }\n"
                          "return <int> (g(3) / 2 * 10);"));
    TEST_ASSERT_EQUAL_INT64(
            15, run_int64("fn h(k: int): int { return k; }\nfn g(k: int): float { return h(k); }\n"
                          "return <int> (g(3) / 2 * 10);"));
    TEST_ASSERT_EQUAL_INT64(
            15, run_int64("class C { pub fn g(k: int): float { return k; } }\n"
                          "return <int> (new C().g(3) / 2 * 10);"));
    TEST_ASSERT_EQUAL_INT64(
            15, run_int64("fn f(): int { var g: fn(int) -> float = fn(k: int): float => { return k; };\n"
                          "  return <int> (g(3) / 2 * 10); }\n"
                          "return f();"));
    TEST_ASSERT_EQUAL_INT64(
            153, run_int64("var seen = 0;\n"
                           "fn g(k: int): float { var v = k; try { return v; } finally { seen = v; } }\n"
                           "var r = <int> (g(3) / 2 * 10); return r * 10 + seen;"));
}

/* Returning from a closure does not leave the try statement that the closure is written in, and a closure's own
 * try statements are numbered from 0 again. */
static void test_lambda_in_try_finally_returns_to_its_caller(void) {
    TEST_ASSERT_EQUAL_INT64(
            53, run_int64("fn f(): int { var x = 0;\n"
                          "  try { var g = fn(k: int): int => { return k + 1; }; x = g(4); } finally { x = x * 10 + 3; }\n"
                          "  return x; }\n"
                          "return f();"));
    TEST_ASSERT_EQUAL_INT64(
            47, run_int64("fn f(): int { var x = 0;\n"
                          "  try { var g = fn(k: int): int => { try { return k; } finally { x = x + 7; } }; x = g(4) * 10 + x; }\n"
                          "  finally { x = x + 0; } return x; }\n"
                          "return f();"));
    TEST_ASSERT_EQUAL_INT64(
            36, run_int64("fn f(): int { var x = 0;\n"
                          "  try { var g = fn(k: int): int => { try { return k; } catch (e) { } return 0; };\n"
                          "        try { x = g(4); } finally { x = x * 8; } } catch (e) { x = 1; } finally { x = x + 4; }\n"
                          "  return x; }\n"
                          "return f();"));
}

// 独立 Unity 入口，确保该跨调用帧捕获场景在构建系统中执行。
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_returned_lambda_preserves_captured_local_value);
    RUN_TEST(test_comptime_if_captures_only_the_selected_arm);
    RUN_TEST(test_lambda_captures_names_in_init_arguments_and_template_strings);
    RUN_TEST(test_integer_results_convert_to_the_declared_float);
    RUN_TEST(test_lambda_in_try_finally_returns_to_its_caller);
    return UNITY_END();
}
