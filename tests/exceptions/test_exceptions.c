//
// 顶层 tests/CMakeLists.txt 将编译器与运行时异常契约放在同一个 Unity 目标中执行。
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "unity.h"
#include "test_support.h"
#include "zr_vm_common/zr_common_conf.h"
#include "zr_vm_common/zr_instruction_conf.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_lib_system/module.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/parser.h"

/* 当前使用的日志宏只补充 Unity 断言；未使用的 TEST_FAIL_CUSTOM 仍可设置 Unity 失败标志。 */
#define TEST_START(summary)                                                                                            \
    do {                                                                                                               \
        printf("Unit Test - %s\n", summary);                                                                           \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_INFO(summary, details)                                                                                    \
    do {                                                                                                               \
        printf("Testing %s:\n %s\n", summary, details);                                                                \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_PASS_CUSTOM(timer, summary)                                                                               \
    do {                                                                                                               \
        double elapsed = ((double)(timer.endTime - timer.startTime) / CLOCKS_PER_SEC) * 1000.0;                      \
        printf("Pass - Cost Time:%.3fms - %s\n", elapsed, summary);                                                   \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_FAIL_CUSTOM(timer, summary, reason)                                                                       \
    do {                                                                                                               \
        double elapsed = ((double)(timer.endTime - timer.startTime) / CLOCKS_PER_SEC) * 1000.0;                      \
        printf("Fail - Cost Time:%.3fms - %s:\n %s\n", elapsed, summary, reason);                                     \
        fflush(stdout);                                                                                                \
        Unity.CurrentTestFailed = 1;                                                                                   \
        UNITY_OUTPUT_FLUSH();                                                                                          \
    } while (0)

#define TEST_DIVIDER()                                                                                                 \
    do {                                                                                                               \
        printf("----------\n");                                                                                        \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_MODULE_DIVIDER()                                                                                          \
    do {                                                                                                               \
        printf("==========\n");                                                                                        \
        fflush(stdout);                                                                                                \
    } while (0)

/** @brief 让预期的未捕获异常进入测试框架的失败路径，避免直接终止进程。 */
static void test_panic_handler(SZrState *state) {
    ZR_UNUSED_PARAMETER(state);
}

/** @brief 为每个用例创建独立的解析器和 zr.system.exception 注册环境。
 * @return 测试用例拥有的状态；调用方必须交给 destroy_test_state 释放。
 */
static SZrState *create_test_state(void) {
    SZrState *state = ZrTests_State_Create(test_panic_handler);
    if (state != ZR_NULL) {
        ZrParser_ToGlobalState_Register(state);
        ZrVmLibSystem_Register(state->global);
    }
    return state;
}

/** @brief 释放用例的全局状态，包括 GC 管理的编译函数和已注册的 provider 状态。 */
static void destroy_test_state(SZrState *state) {
    ZrTests_State_Destroy(state);
}

/** @brief 运行结果不足以证明异常边界的发射形式时，检查编译器输出。
 * @note 仅供元数据和普通函数测试使用；出现某指令不等于证明该控制流已执行。
 */
static TZrBool function_contains_opcode(SZrFunction *function, EZrInstructionCode opcode) {
    TZrUInt32 index;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < function->instructionsLength; index++) {
        if ((EZrInstructionCode)function->instructionsList[index].instruction.operationCode == opcode) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/** @brief 定位需要检查闭包或异常指令的嵌套函数。
 * @return 借用的子函数指针；父函数释放后即失效。
 */
static SZrFunction *find_child_function_by_name(SZrFunction *function, const TZrChar *nameLiteral) {
    TZrUInt32 index;

    if (function == ZR_NULL || nameLiteral == ZR_NULL || function->childFunctionList == ZR_NULL) {
        return ZR_NULL;
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        SZrFunction *child = &function->childFunctionList[index];
        TZrNativeString functionName;

        if (child == ZR_NULL || child->functionName == ZR_NULL) {
            continue;
        }

        functionName = ZrCore_String_GetNativeStringShort(child->functionName);
        if (functionName != ZR_NULL && strcmp(functionName, nameLiteral) == 0) {
            return child;
        }
    }

    return ZR_NULL;
}

/** @brief 将具名源码样例编译成供异常测试检查或执行的函数。
 * @note 成功后调用方负责保留 *function，直至 Function_Free 或全局状态销毁。
 */
static TZrBool compile_source_to_function(SZrState *state,
                                          const TZrChar *source,
                                          const TZrChar *sourceNameLiteral,
                                          SZrFunction **function) {
    SZrString *sourceName;

    if (state == ZR_NULL || source == ZR_NULL || sourceNameLiteral == ZR_NULL || function == ZR_NULL) {
        return ZR_FALSE;
    }

    sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameLiteral, strlen(sourceNameLiteral));
    if (sourceName == ZR_NULL) {
        return ZR_FALSE;
    }

    *function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    return *function != ZR_NULL;
}

/** @brief 串联解析器、编译器和 VM 执行，并释放临时编译函数。
 * @return 编译、执行或整数结果验证失败时返回 false；state 和 result 仍由调用方持有。
 */
static TZrBool execute_source_expect_int64(SZrState *state,
                                           const TZrChar *source,
                                           const TZrChar *sourceNameLiteral,
                                           TZrInt64 *result) {
    SZrFunction *function = ZR_NULL;
    TZrBool success;

    if (result == ZR_NULL) {
        return ZR_FALSE;
    }

    *result = 0;
    if (!compile_source_to_function(state, source, sourceNameLiteral, &function)) {
        return ZR_FALSE;
    }

    success = ZrTests_Function_ExecuteExpectInt64(state, function, result);
    ZrCore_Function_Free(state, function);
    return success;
}

/* Unity 在断言中断用例体后仍会调用 tearDown。
 * BUG: tearDown 不持有状态；create_test_state 之后的断言失败会跳过用例体的
 * destroy_test_state，使该 VM 全局状态泄漏至测试进程退出。 */
void setUp(void) {}

void tearDown(void) {}

/** @brief 验证标量抛出值会封装成兼容 Error 的捕获值。 */
static void test_throw_string_is_boxed_and_caught_by_base_error(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "try {\n"
            "    throw \"x\";\n"
            "} catch (e) {\n"
            "    if (e.message == \"x\" && e.exception == \"x\") {\n"
            "        return 1;\n"
            "    }\n"
            "    return 0;\n"
            "}\n"
            "return 0;\n";
    TZrInt64 result = 0;
    SZrState *state;

    TEST_START("Throw String Is Boxed As Error");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("throw string boxing",
              "Testing that throw \"x\" is boxed to Error semantics and caught by an untyped catch.");

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, source, "exception_boxing_test.zr", &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Throw String Is Boxed As Error");
    TEST_DIVIDER();
}

/** @brief 根据已注册的 zr.system.exception 原型验证有序类型捕获分派。 */
static void test_derived_exception_prefers_first_matching_catch_clause(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "let exception = import(\"zr.system.exception\");\n"
            "try {\n"
            "    throw new exception.RuntimeError(\"boom\");\n"
            "} catch (e: RuntimeError) {\n"
            "    return 1;\n"
            "} catch (e: Error) {\n"
            "    return 2;\n"
            "}\n"
            "return 0;\n";
    TZrInt64 result = 0;
    SZrState *state;

    TEST_START("Derived Exception Prefers First Matching Catch");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("typed multi-catch ordering",
              "Testing RuntimeError matching and ordered catch clause dispatch through zr.system.exception.");

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, source, "exception_multicatch_test.zr", &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Derived Exception Prefers First Matching Catch");
    TEST_DIVIDER();
}

/** @brief 验证限定类型捕获记录成员类型，而非导入模块名称。
 * @note 此测试只检查编译元数据，不执行限定类型的处理分支。
 */
static void test_qualified_exception_catch_uses_member_type_name(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "let exception = import(\"zr.system.exception\");\n"
            "try {\n"
            "    throw \"boom\";\n"
            "} catch (e: exception.RuntimeError) {\n"
            "    return 1;\n"
            "} catch (e: Error) {\n"
            "    return 2;\n"
            "}\n"
            "return 0;\n";
    SZrFunction *function = ZR_NULL;
    SZrState *state;
    TZrNativeString typeName;

    TEST_START("Qualified Exception Catch Uses Member Type Name");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("qualified typed catch",
              "Testing that catch (e: exception.RuntimeError) matches the RuntimeError prototype, not the module.");

    TEST_ASSERT_TRUE(compile_source_to_function(state, source, "exception_qualified_catch_test.zr", &function));
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_EQUAL_UINT32(2, function->catchClauseCount);
    TEST_ASSERT_NOT_NULL(function->catchClauseList);
    TEST_ASSERT_NOT_NULL(function->catchClauseList[0].typeName);
    typeName = ZrCore_String_GetNativeString(function->catchClauseList[0].typeName);
    TEST_ASSERT_NOT_NULL(typeName);
    TEST_ASSERT_EQUAL_STRING("RuntimeError", typeName);

    ZrCore_Function_Free(state, function);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Qualified Exception Catch Uses Member Type Name");
    TEST_DIVIDER();
}

/** @brief 用独立样例验证正常结束、return 和 throw 路径都会经过 finally。 */
static void test_finally_runs_for_normal_return_and_throw_paths(void) {
    SZrTestTimer timer = {0};
    const TZrChar *normalSource =
            "var value = 0;\n"
            "try {\n"
            "    value = 1;\n"
            "} finally {\n"
            "    value = value + 1;\n"
            "}\n"
            "return value;\n";
    const TZrChar *returnSource =
            "var marker = 0;\n"
            "fn run(): int {\n"
            "    try {\n"
            "        return 7;\n"
            "    } finally {\n"
            "        marker = 9;\n"
            "    }\n"
            "}\n"
            "var result = run();\n"
            "if (result == 7 && marker == 9) {\n"
            "    return 1;\n"
            "}\n"
            "return 0;\n";
    const TZrChar *throwSource =
            "var marker = 0;\n"
            "try {\n"
            "    try {\n"
            "        throw \"boom\";\n"
            "    } finally {\n"
            "        marker = 5;\n"
            "    }\n"
            "} catch (e) {\n"
            "    return marker;\n"
            "}\n"
            "return 0;\n";
    TZrInt64 normalResult = 0;
    TZrInt64 returnResult = 0;
    TZrInt64 throwResult = 0;
    SZrState *state;

    TEST_START("Finally Runs For All Control Paths");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("finally semantics",
              "Testing finally execution on normal completion, return, and throw paths.");

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, normalSource, "finally_normal_test.zr", &normalResult));
    TEST_ASSERT_EQUAL_INT64(2, normalResult);

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, returnSource, "finally_return_test.zr", &returnResult));
    TEST_ASSERT_EQUAL_INT64(1, returnResult);

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, throwSource, "finally_throw_test.zr", &throwResult));
    TEST_ASSERT_EQUAL_INT64(5, throwResult);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Finally Runs For All Control Paths");
    TEST_DIVIDER();
}

/** @brief 检查嵌套 finally 的捕获元数据，并另行执行兄弟函数可见性样例。
 * TODO: 闭包样例只编译未执行，捕获的 marker 更新尚未得到运行时验证。
 */
static void test_named_function_finally_closure_and_sibling_function_metadata(void) {
    SZrTestTimer timer = {0};
    const TZrChar *closureSource =
            "var marker = 0;\n"
            "fn run(): int {\n"
            "    try {\n"
            "        return 7;\n"
            "    } finally {\n"
            "        marker = 9;\n"
            "    }\n"
            "}\n"
            "return 0;\n";
    const TZrChar *siblingSource =
            "fn outer(): int {\n"
            "    return inner();\n"
            "}\n"
            "fn inner(): int {\n"
            "    return 1;\n"
            "}\n"
            "return outer();\n";
    SZrState *state;
    SZrFunction *closureFunction = ZR_NULL;
    SZrFunction *siblingFunction = ZR_NULL;
    SZrFunction *runChild;
    TZrInt64 siblingResult = 0;

    TEST_START("Named Function Metadata Supports Finally Closures And Sibling Calls");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_ASSERT_TRUE(compile_source_to_function(state, closureSource, "named_finally_closure_metadata.zr", &closureFunction));
    runChild = find_child_function_by_name(closureFunction, "run");
    TEST_ASSERT_NOT_NULL(runChild);
    TEST_ASSERT_EQUAL_UINT32(1, runChild->closureValueLength);
    TEST_ASSERT_TRUE(function_contains_opcode(runChild, ZR_INSTRUCTION_ENUM(SETUPVAL)));
    TEST_ASSERT_TRUE(function_contains_opcode(runChild, ZR_INSTRUCTION_ENUM(END_FINALLY)));

    TEST_ASSERT_TRUE(compile_source_to_function(state, siblingSource, "sibling_function_visibility.zr", &siblingFunction));
    TEST_ASSERT_TRUE(execute_source_expect_int64(state, siblingSource, "sibling_function_visibility.zr", &siblingResult));
    TEST_ASSERT_EQUAL_INT64(1, siblingResult);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Named Function Metadata Supports Finally Closures And Sibling Calls");
    TEST_DIVIDER();
}

/** @brief 验证经过 catch/finally 返回后，调用方后续循环不再受旧异常处理器影响。 */
static void test_return_from_catch_discards_frame_exception_handlers(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "fn guarded(flag: int): int {\n"
            "    var marker = 0;\n"
            "    try {\n"
            "        try {\n"
            "            if (flag != 0) {\n"
            "                throw \"boom\";\n"
            "            }\n"
            "            return 0;\n"
            "        } finally {\n"
            "            marker = marker + 7;\n"
            "        }\n"
            "    } catch (e) {\n"
            "        return marker + 1;\n"
            "    }\n"
            "}\n"
            "var value = guarded(1);\n"
            "var after = 0;\n"
            "while (after < 3) {\n"
            "    after = after + 1;\n"
            "}\n"
            "return value + after;\n";
    TZrInt64 result = 0;
    SZrState *state;

    TEST_START("Return From Catch Discards Frame Exception Handlers");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("catch return handler cleanup",
              "Testing that returning from a catch after an inner finally leaves no stale handlers on the caller path.");

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, source, "catch_return_handler_cleanup.zr", &result));
    TEST_ASSERT_EQUAL_INT64(11, result);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Return From Catch Discards Frame Exception Handlers");
    TEST_DIVIDER();
}

/** @brief 验证捕获的 Error 先呈现抛出帧再呈现调用帧，并保留源码身份。 */
static void test_caught_error_exposes_stack_frames_in_throw_order(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "fn outer(): void {\n"
            "    inner();\n"
            "}\n"
            "fn inner(): void {\n"
            "    throw \"boom\";\n"
            "}\n"
            "try {\n"
            "    outer();\n"
            "} catch (e) {\n"
            "    if (e.stacks[0].functionName == \"inner\" &&\n"
            "        e.stacks[1].functionName == \"outer\" &&\n"
            "        e.stacks[0].sourceFile == \"stack_frames_test.zr\") {\n"
            "        return 1;\n"
            "    }\n"
            "    return 0;\n"
            "}\n"
            "return 0;\n";
    TZrInt64 result = 0;
    SZrState *state;

    TEST_START("Caught Error Exposes Stack Frames");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("stack frames",
              "Testing that caught exceptions expose StackFrame values in throw-first order.");

    TEST_ASSERT_TRUE(execute_source_expect_int64(state, source, "stack_frames_test.zr", &result));
    TEST_ASSERT_EQUAL_INT64(1, result);

    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Caught Error Exposes Stack Frames");
    TEST_DIVIDER();
}

/** @brief A full stack raises an error that a script can catch, more than once, with a bounded frame list. */
static void test_stack_overflow_is_caught(void) {
    const TZrChar *source =
            "fn deep(n: int, text: string): int { return 1 + deep(n + 1, text); }\n"
            "fn plain(n: int): int { return 1 + plain(n + 1); }\n"
            "fn once(): int {\n"
            "    try { return deep(0, \"x\"); }\n"
            "    catch (e) { return e.message == \"stack overflow\" && e.stacks[999].functionName == \"deep\" ? 1 : 0; }\n"
            "}\n"
            "fn other(): int { try { return plain(0); } catch (e) { return 1; } }\n"
            "return once() + once() * 10 + other() * 100;\n";
    TZrInt64 result = 0;
    SZrState *state = create_test_state();

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(execute_source_expect_int64(state, source, "stack_overflow_test.zr", &result));
    TEST_ASSERT_EQUAL_INT64(111, result);
    destroy_test_state(state);
}

/** @brief Operators that call themselves nest the interpreter. That raises an error before the process runs out of stack. */
static void test_nested_operator_calls_raise_an_error(void) {
    const TZrChar *source =
            "class V { pub var x: int = 1; pub @add(other: V): V { return this + other; } }\n"
            "var v = new V();\n"
            "var w = v + v;\n"
            "return w.x;\n";
    TZrInt64 result = 0;
    SZrState *state = create_test_state();

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_FALSE(execute_source_expect_int64(state, source, "nested_operator_test.zr", &result));
    destroy_test_state(state);
}

/** @brief 从字节码和执行结果核对普通函数没有被测试专用异常包装覆盖。
 * TODO: 当前只断言执行失败；应捕获逃逸的错误值并核验其身份。
 */
static void test_ordinary_function_throw_is_not_wrapped(void) {
    SZrTestTimer timer = {0};
    const TZrChar *source =
            "fn uncaughtThrow(): int { throw \"boom\"; }\n"
            "return uncaughtThrow();\n";
    SZrFunction *function;
    SZrFunction *throwingFunction;
    SZrState *state;
    TZrInt64 result = 0;

    TEST_START("Test Declaration Uses Real Exception Semantics");
    timer.startTime = clock();

    state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("ordinary function exception flow",
              "Testing that ordinary functions use real exception flow without a synthetic test wrapper.");

    TEST_ASSERT_TRUE(compile_source_to_function(
            state, source, "ordinary_function_uncaught_exception.zr", &function));
    throwingFunction = find_child_function_by_name(function, "uncaughtThrow");
    TEST_ASSERT_NOT_NULL(throwingFunction);
    TEST_ASSERT_FALSE(function_contains_opcode(throwingFunction, ZR_INSTRUCTION_ENUM(TRY)));
    TEST_ASSERT_FALSE(function_contains_opcode(throwingFunction, ZR_INSTRUCTION_ENUM(CATCH)));
    TEST_ASSERT_TRUE(function_contains_opcode(throwingFunction, ZR_INSTRUCTION_ENUM(THROW)));

    TEST_ASSERT_FALSE(ZrTests_Function_ExecuteExpectInt64(state, function, &result));

    ZrCore_Function_Free(state, function);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, "Test Declaration Uses Real Exception Semantics");
    TEST_DIVIDER();
}

#include "test_named_finally_completion_cases.h"

/** @brief Run fifteen exception contracts through the top-level CMake Unity target. */
int main(void) {
    UNITY_BEGIN();

    TEST_MODULE_DIVIDER();
    printf("Exception Handling Tests\n");
    TEST_MODULE_DIVIDER();

    RUN_TEST(test_throw_string_is_boxed_and_caught_by_base_error);
    RUN_TEST(test_derived_exception_prefers_first_matching_catch_clause);
    RUN_TEST(test_qualified_exception_catch_uses_member_type_name);
    RUN_TEST(test_finally_runs_for_normal_return_and_throw_paths);
    RUN_TEST(test_named_function_finally_closure_and_sibling_function_metadata);
    RUN_TEST(test_return_from_catch_discards_frame_exception_handlers);
    RUN_TEST(test_caught_error_exposes_stack_frames_in_throw_order);
    RUN_TEST(test_stack_overflow_is_caught);
    RUN_TEST(test_nested_operator_calls_raise_an_error);
    RUN_TEST(test_ordinary_function_throw_is_not_wrapped);
    RUN_TEST(test_named_conditional_return_preserves_both_pending_values);
    RUN_TEST(test_named_both_arm_returns_preserve_values_and_run_finally_once);
    RUN_TEST(test_named_throw_runs_finally_before_outer_catch);
    RUN_TEST(test_named_linear_finally_conditional_return_preserves_values);
    RUN_TEST(test_named_linear_finally_both_arm_returns_preserve_values);
    RUN_TEST(test_named_linear_finally_throw_preserves_payload);
    RUN_TEST(test_named_linear_finally_void_return_runs_cleanup);

    return UNITY_END();
}
