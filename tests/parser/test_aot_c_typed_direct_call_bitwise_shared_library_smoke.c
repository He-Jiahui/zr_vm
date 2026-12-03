/* i64 typed 调用位运算矩阵：按按位非、与、或、异或检查生成 thunk 及直接调用，并用共享 fixture 验证运行结果。 */
#include "aot_c_typed_direct_call_bitwise_smoke_support.h"

#define ZR_AOT_BITWISE_TWO_ARG_DECL \
    "static TZrInt64 zr_aot_typed_i64_fn_1(TZrInt64 zr_aot_arg0, TZrInt64 zr_aot_arg1);"
#define ZR_AOT_BITWISE_TWO_ARG_DEF \
    "static TZrInt64 zr_aot_typed_i64_fn_1(TZrInt64 zr_aot_arg0, TZrInt64 zr_aot_arg1) {"
#define ZR_AOT_BITWISE_ONE_ARG_DECL \
    "static TZrInt64 zr_aot_typed_i64_fn_1(struct SZrState *state, TZrInt64 zr_aot_arg0);"
#define ZR_AOT_BITWISE_ONE_ARG_DEF \
    "static TZrInt64 zr_aot_typed_i64_fn_1(struct SZrState *state, TZrInt64 zr_aot_arg0) {"

static void test_aot_c_generated_shared_library_executes_static_i64_two_arg_bitwise_or_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn join(left: int, right: int): int {\n"
            "    return left | right;\n"
            "}\n"
            "var left: int = 34;\n"
            "var right: int = 10;\n"
            "var value: int = join(left, right);\n"
            "return value;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-or-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_or_project",
            "static_i64_bitwise_or_typed_call_smoke",
            ZR_AOT_BITWISE_TWO_ARG_DECL,
            ZR_AOT_BITWISE_TWO_ARG_DEF,
            "return (TZrInt64)(zr_aot_arg0 | zr_aot_arg1);",
            "/* zr_aot_static_i64_two_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(zr_aot_s",
            "/* zr_aot_static_i64_two_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

static void test_aot_c_generated_shared_library_executes_static_i64_two_arg_bitwise_xor_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn toggle(left: int, right: int): int {\n"
            "    return left ^ right;\n"
            "}\n"
            "var left: int = 58;\n"
            "var right: int = 16;\n"
            "var value: int = toggle(left, right);\n"
            "return value;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-xor-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_xor_project",
            "static_i64_bitwise_xor_typed_call_smoke",
            ZR_AOT_BITWISE_TWO_ARG_DECL,
            ZR_AOT_BITWISE_TWO_ARG_DEF,
            "return (TZrInt64)(zr_aot_arg0 ^ zr_aot_arg1);",
            "/* zr_aot_static_i64_two_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(zr_aot_s",
            "/* zr_aot_static_i64_two_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

/* 单参数按位非易与逻辑否定混淆，固定生成表达式和真实返回值。 */
static void test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_not_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn invert(value: int): int {\n"
            "    return ~value;\n"
            "}\n"
            "var seed: int = 0;\n"
            "var value: int = invert(seed);\n"
            "return value + 43;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-not-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_not_project",
            "static_i64_bitwise_not_typed_call_smoke",
            ZR_AOT_BITWISE_ONE_ARG_DECL,
            ZR_AOT_BITWISE_ONE_ARG_DEF,
            "return (TZrInt64)(~zr_aot_arg0);",
            "/* zr_aot_static_i64_one_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(state, zr_aot_s",
            "/* zr_aot_static_i64_one_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

static void test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_and_const_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn maskBy(value: int): int {\n"
            "    return value & 47;\n"
            "}\n"
            "var seed: int = 58;\n"
            "var value: int = maskBy(seed);\n"
            "return value;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-and-const-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_and_const_project",
            "static_i64_bitwise_and_const_typed_call_smoke",
            ZR_AOT_BITWISE_ONE_ARG_DECL,
            ZR_AOT_BITWISE_ONE_ARG_DEF,
            "return (TZrInt64)(zr_aot_arg0 & (TZrInt64)47);",
            "/* zr_aot_static_i64_one_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(state, zr_aot_s",
            "/* zr_aot_static_i64_one_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

static void test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_or_const_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn flags(value: int): int {\n"
            "    return value | 10;\n"
            "}\n"
            "var seed: int = 32;\n"
            "var value: int = flags(seed);\n"
            "return value;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-or-const-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_or_const_project",
            "static_i64_bitwise_or_const_typed_call_smoke",
            ZR_AOT_BITWISE_ONE_ARG_DECL,
            ZR_AOT_BITWISE_ONE_ARG_DEF,
            "return (TZrInt64)(zr_aot_arg0 | (TZrInt64)10);",
            "/* zr_aot_static_i64_one_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(state, zr_aot_s",
            "/* zr_aot_static_i64_one_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

static void test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_xor_const_typed_thunk(void) {
    const SZrAotTypedDirectCallBitwiseSmokeCase testCase = {
            "fn flip(value: int): int {\n"
            "    return value ^ 6;\n"
            "}\n"
            "var seed: int = 44;\n"
            "var value: int = flip(seed);\n"
            "return value;",
            "{"
            "\"name\":\"aot-runtime-static-i64-bitwise-xor-const-typed-call-smoke\","
            "\"source\":\"src\","
            "\"binary\":\"bin\","
            "\"entry\":\"main\""
            "}",
            "runtime_static_i64_bitwise_xor_const_project",
            "static_i64_bitwise_xor_const_typed_call_smoke",
            ZR_AOT_BITWISE_ONE_ARG_DECL,
            ZR_AOT_BITWISE_ONE_ARG_DEF,
            "return (TZrInt64)(zr_aot_arg0 ^ (TZrInt64)6);",
            "/* zr_aot_static_i64_one_arg_direct_call */",
            "zr_aot_typed_i64_fn_1(state, zr_aot_s",
            "/* zr_aot_static_i64_one_arg_direct_call_sync_stack_slot */",
            42
    };

    aot_c_bitwise_smoke_run_case(&testCase);
}

/* TODO: 此目标在 tests/CMakeLists.txt 创建，但未列入 language_pipeline；
 * 验收文档按可执行文件手工运行。核对是否应加入常规 CTest 回归入口。 */
int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_two_arg_bitwise_or_typed_thunk);
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_two_arg_bitwise_xor_typed_thunk);
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_not_typed_thunk);
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_and_const_typed_thunk);
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_or_const_typed_thunk);
    RUN_TEST(test_aot_c_generated_shared_library_executes_static_i64_one_arg_bitwise_xor_const_typed_thunk);
    return UNITY_END();
}
