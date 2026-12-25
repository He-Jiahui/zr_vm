/* The dispatcher is one very large function. An optimiser that moves work common to
 * many opcodes in front of the opcode switch makes every instruction pay for it, and
 * the interpreter still gives correct results while running tens of times slower. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "unity.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/execution_budget.h"
#include "zr_vm_core/memory.h"

#if defined(_WIN32)
#include <windows.h>
#endif

void setUp(void) {}
void tearDown(void) {}

enum { BODY_COUNT = 62, LOOP_COUNT = BODY_COUNT + 2, SAMPLE_COUNT = 5 };

/* A healthy optimised build needs a few nanoseconds per instruction. The broken one
 * needed more than one hundred on the same machine. */
#define INSTRUCTIONS_PER_SAMPLE ((TZrUInt64)8000000u)
#define MAX_NANOSECONDS_PER_INSTRUCTION 40.0

/* CPU time of this process, so other work on the machine does not count. */
static double cpu_seconds(void) {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    ULARGE_INTEGER kernelTicks, userTicks;
    TEST_ASSERT_TRUE(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user));
    kernelTicks.LowPart = kernel.dwLowDateTime;
    kernelTicks.HighPart = kernel.dwHighDateTime;
    userTicks.LowPart = user.dwLowDateTime;
    userTicks.HighPart = user.dwHighDateTime;
    return (double)(kernelTicks.QuadPart + userTicks.QuadPart) * 1e-7;
#else
    return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

/* An endless loop of simple instructions; the instruction limit ends each sample. */
static SZrFunction *new_loop(SZrState *state) {
    SZrFunction *function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrCore_Function_AcquireHostRoot(state, function));
    function->instructionsList = ZrCore_Memory_RawMallocWithType(state->global,
            LOOP_COUNT * sizeof(TZrInstruction), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    function->constantValueList = ZrCore_Memory_RawMallocWithType(state->global,
            sizeof(SZrTypeValue), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL(function->instructionsList);
    TEST_ASSERT_NOT_NULL(function->constantValueList);
    memset(function->instructionsList, 0, LOOP_COUNT * sizeof(TZrInstruction));
    function->instructionsLength = LOOP_COUNT;
    function->constantValueLength = 1u;
    function->stackSize = 1u;
    for (unsigned pc = 0u; pc < BODY_COUNT; ++pc) {
        function->instructionsList[pc].instruction.operationCode =
                pc % 2u == 0u ? ZR_INSTRUCTION_ENUM(GET_CONSTANT) : ZR_INSTRUCTION_ENUM(NOP);
    }
    function->instructionsList[BODY_COUNT].instruction.operationCode = ZR_INSTRUCTION_ENUM(JUMP);
    function->instructionsList[BODY_COUNT].instruction.operand.operand2[0] = -(BODY_COUNT + 1);
    function->instructionsList[BODY_COUNT + 1].instruction.operationCode = ZR_INSTRUCTION_ENUM(FUNCTION_RETURN);
    function->instructionsList[BODY_COUNT + 1].instruction.operandExtra = 1u;
    ZrCore_Value_InitAsInt(state, function->constantValueList, 42);
    return function;
}

static void test_simple_instructions_do_not_pay_for_other_opcodes(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    double best = 0.0;
    char message[96];
    TEST_ASSERT_NOT_NULL(state);
    SZrFunction *function = new_loop(state);
    for (unsigned sample = 0u; sample < SAMPLE_COUNT; ++sample) {
        SZrExecutionBudget budget = {0};
        SZrTypeValue result;
        double started, nanoseconds;
        ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
        budget.hasInstructionLimit = ZR_TRUE;
        budget.maxInstructions = INSTRUCTIONS_PER_SAMPLE;
        state->executionBudget = &budget;
        started = cpu_seconds();
        TEST_ASSERT_FALSE(ZrTests_Runtime_Function_ExecuteCaptureFailure(state, function, &result));
        nanoseconds = (cpu_seconds() - started) * 1e9 / (double)INSTRUCTIONS_PER_SAMPLE;
        state->executionBudget = ZR_NULL;
        TEST_ASSERT_EQUAL_INT(ZR_EXECUTION_TERMINATION_INSTRUCTION_LIMIT, budget.termination);
        TEST_ASSERT_EQUAL_UINT64(INSTRUCTIONS_PER_SAMPLE, budget.executedInstructions);
        if (sample == 0u || nanoseconds < best) best = nanoseconds;
    }
    ZrTests_Runtime_State_Destroy(state);
    snprintf(message, sizeof(message), "%.2f ns of CPU time per instruction", best);
    TEST_MESSAGE(message);
    TEST_ASSERT_TRUE_MESSAGE(best < MAX_NANOSECONDS_PER_INSTRUCTION, message);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_simple_instructions_do_not_pay_for_other_opcodes);
    return UNITY_END();
}
