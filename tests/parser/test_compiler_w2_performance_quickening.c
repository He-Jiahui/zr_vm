/* W2 回归同时检查优化后的字节码形状与关键可执行语义。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "matrix_add_2d_compile_fixture.h"
#include "path_support.h"
#include "unity.h"
#include "runtime_support.h"
#include "zr_test_log_macros.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/string.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_lib_system/module.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_parser.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/writer.h"
#include "compiler/compiler_internal.h"

typedef struct SZrRegressionTestTimer {
    clock_t startTime;
    clock_t endTime;
} SZrRegressionTestTimer;

void test_matrix_add_2d_compile_binds_super_array_items_for_hot_typed_int_paths(void);
void test_w2_load_typed_arithmetic_probe_reports_residual_candidates(void);
void test_w2_scalar_self_alias_stores_preserve_loop_results(void);
void test_w2_numeric_literal_folding_preserves_runtime_overflow(void);
void test_w2_scalar_arguments_load_directly_into_call_window(void);
void test_w2_result_moves_respect_owners_and_live_temps(void);
void test_w2_result_moves_preserve_struct_copies_and_conditions(void);
void test_w2_index_reads_keep_lookup_results_and_errors(void);
void test_w2_array_loop_slots_get_their_own_storage(void);

void test_w2_dispatch_loops_materialized_constant_signed_arithmetic_fuses(void);
void test_w2_signed_equality_branch_fuses_slot_operands(void);
void test_w2_signed_greater_equal_branch_reuses_greater_signed_jump(void);
void test_w2_signed_greater_branch_fuses_to_less_equal_jump(void);
void test_w2_signed_less_branch_reuses_less_equal_jump(void);
void test_w2_static_iterator_move_next_branch_fuses(void);
void test_w2_static_iterator_plain_dest_state_does_not_cross_loop_exit(void);
void test_w2_super_array_add_variable_value_elides_dead_receiver_setup(void);
void test_w2_get_member_slot_direct_result_store_elides_temp_copy(void);
void test_w2_known_native_member_call_skips_argument_loads(void);
void test_w2_set_member_slot_null_fuses_dead_null_temp(void);
void test_w2_set_member_slot_null_does_not_kill_slot_zero_forwarding(void);
void test_w2_set_member_slot_cache_index_does_not_kill_slot_zero_forwarding(void);
void test_w2_set_member_slot_receiver_forwarding_rewrites_receiver(void);
void test_w2_null_not_equal_branch_fuses_dead_null_temp(void);
void test_w2_get_stack_set_member_slot_value_forwards_source(void);
void test_w2_left_constant_add_mul_fold_to_existing_const_opcodes(void);
void test_w2_right_constant_mod_fold_uses_cfg_liveness_across_branch(void);
void test_w2_late_forward_get_stack_after_member_call_specialization(void);

static TZrUInt32 count_opcode_recursive(const SZrFunction *function, EZrInstructionCode opcode) {
    TZrUInt32 count = 0;
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return 0;
    }

    for (index = 0; index < function->instructionsLength; index++) {
        if ((EZrInstructionCode)function->instructionsList[index].instruction.operationCode == opcode) {
            count++;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        count += count_opcode_recursive(&function->childFunctionList[index], opcode);
    }

    return count;
}

static const TZrInstruction *find_first_opcode(const SZrFunction *function, EZrInstructionCode opcode) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_NULL;
    }

    for (index = 0; index < function->instructionsLength; index++) {
        if ((EZrInstructionCode)function->instructionsList[index].instruction.operationCode == opcode) {
            return &function->instructionsList[index];
        }
    }

    return ZR_NULL;
}

static TZrBool function_has_adjacent_get_member_slot_set_stack_temp_store_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index + 1u < function->instructionsLength; index++) {
        const TZrInstruction *memberInstruction = &function->instructionsList[index];
        const TZrInstruction *storeInstruction = &function->instructionsList[index + 1u];
        TZrUInt32 temporarySlot;

        if ((EZrInstructionCode)memberInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT) ||
            (EZrInstructionCode)storeInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(SET_STACK)) {
            continue;
        }

        temporarySlot = memberInstruction->instruction.operandExtra;
        if ((TZrUInt32)storeInstruction->instruction.operand.operand2[0] == temporarySlot &&
            storeInstruction->instruction.operandExtra != temporarySlot) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_adjacent_get_member_slot_set_stack_temp_store_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_reset_stack_null_set_member_slot_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index + 1u < function->instructionsLength; index++) {
        const TZrInstruction *nullInstruction = &function->instructionsList[index];
        const TZrInstruction *setInstruction = &function->instructionsList[index + 1u];

        if ((EZrInstructionCode)nullInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL) &&
            (EZrInstructionCode)setInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT) &&
            setInstruction->instruction.operandExtra == nullInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_reset_stack_null_set_member_slot_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_reset_null_not_equal_jump_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index + 2u < function->instructionsLength; index++) {
        const TZrInstruction *nullInstruction = &function->instructionsList[index];
        const TZrInstruction *compareInstruction = &function->instructionsList[index + 1u];
        const TZrInstruction *jumpInstruction = &function->instructionsList[index + 2u];
        TZrUInt32 nullSlot;
        TZrUInt32 compareSlot;

        if ((EZrInstructionCode)nullInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(RESET_STACK_NULL) ||
            (EZrInstructionCode)compareInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL) ||
            (EZrInstructionCode)jumpInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(JUMP_IF)) {
            continue;
        }

        nullSlot = nullInstruction->instruction.operandExtra;
        compareSlot = compareInstruction->instruction.operandExtra;
        if (jumpInstruction->instruction.operandExtra == compareSlot &&
            (compareInstruction->instruction.operand.operand1[0] == nullSlot ||
             compareInstruction->instruction.operand.operand1[1] == nullSlot)) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_reset_null_not_equal_jump_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_get_stack_set_member_slot_value_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index + 1u < function->instructionsLength; index++) {
        const TZrInstruction *copyInstruction = &function->instructionsList[index];
        const TZrInstruction *setInstruction = &function->instructionsList[index + 1u];

        if ((EZrInstructionCode)copyInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_STACK) &&
            (EZrInstructionCode)setInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT) &&
            setInstruction->instruction.operandExtra == copyInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_get_stack_set_member_slot_value_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_logical_greater_signed_jump_if_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index + 1u < function->instructionsLength; index++) {
        const TZrInstruction *compareInstruction = &function->instructionsList[index];
        const TZrInstruction *jumpInstruction = &function->instructionsList[index + 1u];

        if ((EZrInstructionCode)compareInstruction->instruction.operationCode ==
                    ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED) &&
            (EZrInstructionCode)jumpInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(JUMP_IF) &&
            jumpInstruction->instruction.operandExtra == compareInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_logical_greater_signed_jump_if_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_left_constant_add_mul_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 1; index < function->instructionsLength; index++) {
        const TZrInstruction *loadInstruction = &function->instructionsList[index - 1];
        const TZrInstruction *arithmeticInstruction = &function->instructionsList[index];
        EZrInstructionCode arithmeticOpcode = (EZrInstructionCode)arithmeticInstruction->instruction.operationCode;

        if ((EZrInstructionCode)loadInstruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(GET_CONSTANT)) {
            continue;
        }

        if (arithmeticOpcode != ZR_INSTRUCTION_ENUM(ADD_SIGNED) &&
            arithmeticOpcode != ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST) &&
            arithmeticOpcode != ZR_INSTRUCTION_ENUM(MUL_SIGNED) &&
            arithmeticOpcode != ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST)) {
            continue;
        }

        if (arithmeticInstruction->instruction.operand.operand1[0] == loadInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_left_constant_add_mul_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 读取 writer 产物供针脚断言；返回的缓冲由调用方 free。 */
static char *read_text_file_owned(const TZrChar *path) {
    FILE *file;
    long fileSize;
    char *buffer;

    if (path == ZR_NULL) {
        return ZR_NULL;
    }

    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ZR_NULL;
    }

    fileSize = ftell(file);
    if (fileSize < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ZR_NULL;
    }

    buffer = (char *)malloc((size_t)fileSize + 1u);
    if (buffer == ZR_NULL) {
        fclose(file);
        return ZR_NULL;
    }

    if (fileSize > 0 && fread(buffer, 1u, (size_t)fileSize, file) != (size_t)fileSize) {
        free(buffer);
        fclose(file);
        return ZR_NULL;
    }

    buffer[fileSize] = '\0';
    fclose(file);
    return buffer;
}

static TZrBool function_has_adjacent_right_constant_mod_signed_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 1; index < function->instructionsLength; index++) {
        const TZrInstruction *loadInstruction = &function->instructionsList[index - 1];
        const TZrInstruction *modInstruction = &function->instructionsList[index];

        if ((EZrInstructionCode)loadInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_CONSTANT) &&
            (EZrInstructionCode)modInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(MOD_SIGNED) &&
            modInstruction->instruction.operand.operand1[1] == loadInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_adjacent_right_constant_mod_signed_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_adjacent_signed_equality_const_jump_if_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 1; index < function->instructionsLength; index++) {
        const TZrInstruction *compareInstruction = &function->instructionsList[index - 1];
        const TZrInstruction *jumpInstruction = &function->instructionsList[index];

        if ((EZrInstructionCode)compareInstruction->instruction.operationCode ==
                    ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED_CONST) &&
            (EZrInstructionCode)jumpInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(JUMP_IF) &&
            compareInstruction->instruction.operandExtra == jumpInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_adjacent_signed_equality_const_jump_if_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_adjacent_iter_move_next_jump_if_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 1; index < function->instructionsLength; index++) {
        const TZrInstruction *moveNextInstruction = &function->instructionsList[index - 1];
        const TZrInstruction *jumpInstruction = &function->instructionsList[index];

        if ((EZrInstructionCode)moveNextInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(ITER_MOVE_NEXT) &&
            (EZrInstructionCode)jumpInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(JUMP_IF) &&
            moveNextInstruction->instruction.operandExtra == jumpInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_adjacent_iter_move_next_jump_if_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_has_adjacent_get_stack_to_mod_signed_const_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 1; index < function->instructionsLength; index++) {
        const TZrInstruction *loadInstruction = &function->instructionsList[index - 1];
        const TZrInstruction *modInstruction = &function->instructionsList[index];
        EZrInstructionCode modOpcode = (EZrInstructionCode)modInstruction->instruction.operationCode;

        if ((EZrInstructionCode)loadInstruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_STACK) &&
            (modOpcode == ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST) ||
             modOpcode == ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST)) &&
            modInstruction->instruction.operand.operand1[0] == loadInstruction->instruction.operandExtra) {
            return ZR_TRUE;
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_adjacent_get_stack_to_mod_signed_const_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 在已见到 known member call 的直线段内查找仍喂给有符号算术的 GET_STACK。 */
static TZrBool function_has_post_member_call_get_stack_typed_arithmetic_pair_recursive(const SZrFunction *function) {
    TZrUInt32 index;
    TZrBool afterMemberCall = ZR_FALSE;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < function->instructionsLength; index++) {
        const TZrInstruction *instruction = &function->instructionsList[index];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL)) {
            afterMemberCall = ZR_TRUE;
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST) ||
            opcode == ZR_INSTRUCTION_ENUM(FUNCTION_RETURN)) {
            afterMemberCall = ZR_FALSE;
            continue;
        }

        if (afterMemberCall && opcode == ZR_INSTRUCTION_ENUM(GET_STACK) && index + 1 < function->instructionsLength) {
            const TZrInstruction *consumer = &function->instructionsList[index + 1];
            EZrInstructionCode consumerOpcode = (EZrInstructionCode)consumer->instruction.operationCode;
            TZrUInt32 copiedSlot = instruction->instruction.operandExtra;

            if ((consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST)) &&
                (consumer->instruction.operand.operand1[0] == copiedSlot ||
                 consumer->instruction.operand.operand1[1] == copiedSlot)) {
                return ZR_TRUE;
            }
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_post_member_call_get_stack_typed_arithmetic_pair_recursive(&function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 与上项对应，检查直线段内常量临时槽是否仍直接喂给有符号算术。 */
static TZrBool function_has_post_member_call_get_constant_typed_arithmetic_pair_recursive(
        const SZrFunction *function) {
    TZrUInt32 index;
    TZrBool afterMemberCall = ZR_FALSE;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < function->instructionsLength; index++) {
        const TZrInstruction *instruction = &function->instructionsList[index];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL)) {
            afterMemberCall = ZR_TRUE;
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST) ||
            opcode == ZR_INSTRUCTION_ENUM(FUNCTION_RETURN)) {
            afterMemberCall = ZR_FALSE;
            continue;
        }

        if (afterMemberCall && opcode == ZR_INSTRUCTION_ENUM(GET_CONSTANT) &&
            index + 1 < function->instructionsLength) {
            const TZrInstruction *consumer = &function->instructionsList[index + 1];
            EZrInstructionCode consumerOpcode = (EZrInstructionCode)consumer->instruction.operationCode;
            TZrUInt32 copiedSlot = instruction->instruction.operandExtra;

            if ((consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(SUB_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(DIV_SIGNED) ||
                 consumerOpcode == ZR_INSTRUCTION_ENUM(MOD_SIGNED)) &&
                (consumer->instruction.operand.operand1[0] == copiedSlot ||
                 consumer->instruction.operand.operand1[1] == copiedSlot)) {
                return ZR_TRUE;
            }
        }
    }

    for (index = 0; index < function->childFunctionLength; index++) {
        if (function_has_post_member_call_get_constant_typed_arithmetic_pair_recursive(
                    &function->childFunctionList[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 真实矩阵基准应把循环中的 Array<int> 索引访问降到 cached-items 形式。 */
void test_matrix_add_2d_compile_binds_super_array_items_for_hot_typed_int_paths(void) {
    SZrRegressionTestTimer timer;
    ZrMatrixAdd2dCompileFixture fixture;

    timer.startTime = clock();
    ZR_TEST_START("Matrix Add 2D Binds Super Array Items For Hot Typed Int Paths");
    ZR_TEST_INFO("Array<int> loop-local items cache",
                 "Testing that typed Array<int> hot paths bind hidden items once and then use cached-items get/set opcodes.");

    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_PrepareMatrixAdd2dCompileFixture(&fixture, "w2_items_cache"),
            "Failed to prepare fresh matrix_add_2d compile fixture");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(fixture.function, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS)),
            "matrix_add_2d should bind Array<int> hidden items for repeated hot-loop indexed access");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(fixture.function, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST)),
            "matrix_add_2d should use cached-items plain-destination Array<int> reads");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(fixture.function, ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS)),
            "matrix_add_2d should use cached-items Array<int> writes");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "Matrix Add 2D Binds Super Array Items For Hot Typed Int Paths");
    ZrTests_FreeMatrixAdd2dCompileFixture(&fixture);
    ZR_TEST_DIVIDER();
}

void test_w2_load_typed_arithmetic_probe_reports_residual_candidates(void) {
    SZrRegressionTestTimer timer;
    ZrMatrixAdd2dCompileFixture fixture;
    SZrQuickeningLoadTypedArithmeticProbeStats stats;

    timer.startTime = clock();
    ZR_TEST_START("W2 Load Typed Arithmetic Probe Reports Residual Candidates");
    ZR_TEST_INFO("Load/typed arithmetic probe",
                 "Testing that W2 exposes a post-quickening statistics gate for residual GET_STACK/GET_CONSTANT plus typed arithmetic patterns.");

    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_PrepareMatrixAdd2dCompileFixture(&fixture, "w2_load_typed_arithmetic_probe"),
            "Failed to prepare fresh matrix_add_2d compile fixture");

    memset(&stats, 0, sizeof(stats));
    TEST_ASSERT_TRUE_MESSAGE(
            ZrParser_Quickening_CollectLoadTypedArithmeticProbeStats(fixture.function, &stats),
            "Expected load/typed arithmetic probe stats collection to succeed");
    /* BUG: Unity 检查 actual >= threshold；分类数若超过总 pair 数，此方向仍通过，漏报探针过计数。 */
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32_MESSAGE(
            stats.getStackTypedArithmeticPairs + stats.getConstantTypedArithmeticPairs,
            stats.safeFusionCandidates + stats.materializedLoadCandidates,
            "Total residual load/typed arithmetic pairs should cover safe and materialized-blocked candidates");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Load Typed Arithmetic Probe Reports Residual Candidates");
    ZrTests_FreeMatrixAdd2dCompileFixture(&fixture);
    ZR_TEST_DIVIDER();
}

/* 真实 dispatch_loops 基准既检查融合 opcode，也检查 writer 的可读中间表示。 */
void test_w2_dispatch_loops_materialized_constant_signed_arithmetic_fuses(void) {
    static const char *intermediatePath = "w2_dispatch_loops_add_mod_const_writer_test.zri";
    SZrRegressionTestTimer timer;
    char projectPath[ZR_TESTS_PATH_MAX];
    char sourcePath[ZR_TESTS_PATH_MAX];
    char *source;
    char *intermediateText;
    SZrGlobalState *global;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrUInt32 fusedConstantCount;
    TZrUInt32 fusedStackCount;
    TZrUInt32 fusedDeadStackCount;
    TZrUInt32 fusedStackLoadConstantCount;
    TZrUInt32 fusedSignedEqualityBranchCount;
    TZrUInt32 fusedAddModConstCount;
    TZrUInt32 genericArithmeticCount;
    TZrUInt32 resetNullCount;
    TZrUInt32 resetNull2Count;
    SZrQuickeningLoadTypedArithmeticProbeStats stats;
    int written;

    timer.startTime = clock();
    ZR_TEST_START("W2 Dispatch Loops Materialized Constant Signed Arithmetic Fuses");
    ZR_TEST_INFO("Load/typed arithmetic fusion",
                 "Testing that the real dispatch_loops hot pattern emits materialized GET_CONSTANT plus signed arithmetic fusion opcodes.");

    written = snprintf(projectPath,
                       sizeof(projectPath),
                       "%s/benchmarks/cases/dispatch_loops/zr/benchmark_dispatch_loops.zrp",
                       ZR_VM_TESTS_SOURCE_DIR);
    TEST_ASSERT_TRUE_MESSAGE(written > 0 && (TZrSize)written < sizeof(projectPath),
                             "Failed to build dispatch_loops project path");
    written = snprintf(sourcePath,
                       sizeof(sourcePath),
                       "%s/benchmarks/cases/dispatch_loops/zr/src/main.zr",
                       ZR_VM_TESTS_SOURCE_DIR);
    TEST_ASSERT_TRUE_MESSAGE(written > 0 && (TZrSize)written < sizeof(sourcePath),
                             "Failed to build dispatch_loops source path");

    global = ZrLibrary_CommonState_CommonGlobalState_New(projectPath);
    TEST_ASSERT_NOT_NULL_MESSAGE(global, "Failed to create dispatch_loops project global state");
    state = global->mainThreadState;
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to get dispatch_loops main thread state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibSystem_Register(global), "Failed to register zr.system for dispatch_loops compile");

    source = ZrTests_ReadTextFile(sourcePath, ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(source, "Failed to read dispatch_loops source");

    sourceName = ZrCore_String_CreateFromNative(state, sourcePath);
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to allocate source name");

    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile dispatch_loops source");

    fusedConstantCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST)) +
                         count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST)) +
                         count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST)) +
                         count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST)) +
                         count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST));
    fusedStackCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST)) +
                      count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST)) +
                      count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST)) +
                      count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST)) +
                      count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST));
    fusedDeadStackCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK)) +
                          count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK));
    fusedStackLoadConstantCount =
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST));
    fusedSignedEqualityBranchCount =
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST));
    fusedAddModConstCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST));
    genericArithmeticCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD)) +
                             count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL)) +
                             count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MOD));
    resetNullCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(RESET_STACK_NULL));
    resetNull2Count = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2));
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            fusedConstantCount,
            "Expected at least one materialized GET_CONSTANT plus signed arithmetic fused opcode");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            fusedStackCount,
            "Expected at least one materialized GET_STACK plus signed const arithmetic fused opcode");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            fusedDeadStackCount,
            "Expected at least one dead GET_STACK plus signed arithmetic fused opcode");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            fusedStackLoadConstantCount,
            "Dead constant materialization in GET_STACK plus GET_CONSTANT signed arithmetic should dematerialize");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            fusedSignedEqualityBranchCount,
            "Expected at least one signed equality const plus branch fused opcode");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            fusedAddModConstCount,
            "Expected adjacent signed add plus const modulo to fuse");
    /* writer 使用工作目录中的固定文件名；用前清旧产物，用后释放缓冲并删除。 */
    remove(intermediatePath);
    TEST_ASSERT_TRUE_MESSAGE(ZrParser_Writer_WriteIntermediateFile(state, function, intermediatePath),
                             "Expected intermediate writer to handle ADD_SIGNED_MOD_CONST");
    intermediateText = read_text_file_owned(intermediatePath);
    TEST_ASSERT_NOT_NULL_MESSAGE(intermediateText, "Failed to read dispatch_loops intermediate output");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(intermediateText, "ADD_SIGNED_MOD_CONST"),
                                 "Intermediate output should name ADD_SIGNED_MOD_CONST");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(intermediateText, "constant_index="),
                                 "Intermediate output should include ADD_SIGNED_MOD_CONST operands");
    free(intermediateText);
    remove(intermediatePath);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            resetNullCount + (resetNull2Count * 2u),
            "Expected null constant temp clears to lower to RESET_STACK_NULL forms");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            resetNull2Count,
            "Expected adjacent null temp clears to fuse into RESET_STACK_NULL2");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            genericArithmeticCount,
            "dispatch_loops typed member arithmetic should not fall back to generic ADD/MUL/MOD opcodes");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_adjacent_signed_equality_const_jump_if_pair_recursive(function),
            "No adjacent LOGICAL_EQUAL_SIGNED_CONST -> JUMP_IF pair should remain in dispatch_loops");
    memset(&stats, 0, sizeof(stats));
    TEST_ASSERT_TRUE_MESSAGE(
            ZrParser_Quickening_CollectLoadTypedArithmeticProbeStats(function, &stats),
            "Expected dispatch_loops residual load/typed arithmetic probe collection to succeed");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            stats.getStackTypedArithmeticPairs + stats.getConstantTypedArithmeticPairs,
            "dispatch_loops should not leave residual GET_STACK/GET_CONSTANT plus typed arithmetic pairs after W2 fusion");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Dispatch Loops Materialized Constant Signed Arithmetic Fuses");
    ZrCore_Function_Free(state, function);
    free(source);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    ZR_TEST_DIVIDER();
}

void test_w2_signed_equality_branch_fuses_slot_operands(void) {
    static const char *source =
            "var left: int = 17;\n"
            "var right: int = 19;\n"
            "if (left == right) {\n"
            "    return 1;\n"
            "}\n"
            "return 2;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;

    timer.startTime = clock();
    ZR_TEST_START("W2 Signed Equality Branch Fuses Slot Operands");
    ZR_TEST_INFO("Load/branch fusion",
                 "Testing that signed equality followed by JUMP_IF fuses into a slot-slot branch opcode.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_signed_equality_branch_fusion.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile signed equality branch source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED)),
            "Expected signed equality plus branch to fuse into JUMP_IF_NOT_EQUAL_SIGNED");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Signed Equality Branch Fuses Slot Operands");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_signed_greater_equal_branch_reuses_greater_signed_jump(void) {
    static const char *source =
            "var cursor: int = 3;\n"
            "var floor: int = 0;\n"
            "if (cursor >= floor) {\n"
            "    return 1;\n"
            "}\n"
            "return 2;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;

    timer.startTime = clock();
    ZR_TEST_START("W2 Signed Greater Equal Branch Reuses Greater Signed Jump");
    ZR_TEST_INFO("Load/branch fusion",
                 "Testing that signed >= followed by JUMP_IF fuses through the existing greater-signed branch opcode.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_signed_greater_equal_branch_fusion.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile signed greater-equal branch source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED)),
            "Expected signed >= plus branch to reuse JUMP_IF_GREATER_SIGNED with swapped operands");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED)),
            "No LOGICAL_GREATER_EQUAL_SIGNED should remain for the fused branch pattern");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Signed Greater Equal Branch Reuses Greater Signed Jump");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_signed_greater_branch_fuses_to_less_equal_jump(void) {
    static const char *source =
            "fn work(limit: int): int {\n"
            "    var sum = 0;\n"
            "    var cursor = limit;\n"
            "    while (cursor > 0) {\n"
            "        sum = sum + cursor;\n"
            "        cursor = cursor - 1;\n"
            "    }\n"
            "    return sum;\n"
            "}\n"
            "return work(4);\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Signed Greater Branch Fuses To Less Equal Jump");
    ZR_TEST_INFO("Load/branch fusion",
                 "Testing that signed > followed by JUMP_IF fuses into a less-equal branch opcode.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_signed_greater_branch_fusion.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile signed greater branch source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED)),
            "Expected signed > plus branch to fuse into JUMP_IF_LESS_EQUAL_SIGNED");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_logical_greater_signed_jump_if_pair_recursive(function),
            "No adjacent LOGICAL_GREATER_SIGNED -> JUMP_IF pair should remain");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "JUMP_IF_LESS_EQUAL_SIGNED should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(10, result, "Signed greater fused loop result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Signed Greater Branch Fuses To Less Equal Jump");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_signed_less_branch_reuses_less_equal_jump(void) {
    const char *source =
            "fn work(limit: int): int { var sum = 0; var i = 0;"
            "while (i < limit) { sum = sum + i; i = i + 1; } return sum; }"
            "return work(5) + work(0) + work(-3);";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TZrInt64 result = 0;
    TEST_ASSERT_NOT_NULL(state);
    ZrParser_ToGlobalState_Register(state);
    SZrFunction *function = ZrParser_Source_Compile(state, source, strlen(source),
            ZrCore_String_CreateFromNative(state, "w2_signed_less_branch.zr"));
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_THAN_UINT32(0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED)));
    TEST_ASSERT_EQUAL_UINT32(0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED)));
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(10, result);
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
}

void test_w2_static_iterator_move_next_branch_fuses(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var values = new container.Array<int>();\n"
            "values.add(3);\n"
            "values.add(5);\n"
            "var total = 0;\n"
            "for (var value in values) {\n"
            "    total = total + value;\n"
            "}\n"
            "return total;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Static Iterator Move Next Branch Fuses");
    ZR_TEST_INFO("iterator loop guard fusion",
                 "Testing that typed foreach lowers ITER_MOVE_NEXT plus JUMP_IF to a static iterator superinstruction.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for static iterator fusion test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_static_iterator_loop_guard_fusion.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile static iterator fusion source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE)),
            "Expected typed foreach loop guard to fuse into SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_adjacent_iter_move_next_jump_if_pair_recursive(function),
            "No adjacent ITER_MOVE_NEXT -> JUMP_IF pair should remain for typed foreach loop guards");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "Fused static iterator loop guard should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(8, result, "Fused static iterator loop should preserve foreach semantics");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Static Iterator Move Next Branch Fuses");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_static_iterator_plain_dest_state_does_not_cross_loop_exit(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "let {Pair} = import(\"zr.container\");\n"
            "var values = new container.Set<Pair<int, string>>();\n"
            "var score = 0;\n"
            "if (values.add(new container.Pair<int, string>(1, \"a\"))) { score = score + 10; }\n"
            "if (!values.add(new container.Pair<int, string>(1, \"a\"))) { score = score + 20; }\n"
            "if (values.add(new container.Pair<int, string>(2, \"b\"))) { score = score + 30; }\n"
            "for (var item in values) {\n"
            "    score = score + item.first;\n"
            "}\n"
            "return values.count * 100 + score;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Static Iterator Plain Dest State Does Not Cross Loop Exit");
    ZR_TEST_INFO("iterator CFG",
                 "Testing that static iterator fused branch exits reset plain-destination state before post-loop arithmetic.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for static iterator CFG test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_static_iterator_plain_dest_cfg_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile static iterator CFG test source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE)),
            "Expected typed Set foreach loop guard to fuse into SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "Static iterator loop followed by typed arithmetic should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(263, result, "Set<Pair<int,string>> uniqueness and post-loop arithmetic changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Static Iterator Plain Dest State Does Not Cross Loop Exit");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

#include "test_compiler_w2_quickening_array_add.inc"

void test_w2_get_member_slot_direct_result_store_elides_temp_copy(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var queue = new container.LinkedList<int>();\n"
            "queue.addLast(7);\n"
            "queue.addLast(11);\n"
            "var head = queue.first;\n"
            "var firstValue = head.value;\n"
            "var tailValue = queue.last.value;\n"
            "return <int> firstValue * 10 + <int> tailValue;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Get Member Slot Direct Result Store Elides Temp Copy");
    ZR_TEST_INFO("member slot direct result",
                 "Testing that GET_MEMBER_SLOT assignments store directly into the target stack slot.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for member slot direct result test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_get_member_slot_direct_result_store.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile member slot direct result source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT)),
            "Expected member access to lower to GET_MEMBER_SLOT");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_adjacent_get_member_slot_set_stack_temp_store_recursive(function),
            "No adjacent GET_MEMBER_SLOT -> SET_STACK temp store should remain");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "GET_MEMBER_SLOT direct result store should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(81, result, "LinkedList member read result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Get Member Slot Direct Result Store Elides Temp Copy");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_known_native_member_call_skips_argument_loads(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var queue = new container.LinkedList<int>();\n"
            "var base = 10;\n"
            "queue.addLast(base);\n"
            "queue.addLast(base + 5);\n"
            "return <int> queue.first.value + <int> queue.last.value;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Known Native Member Call Skips Argument Loads");
    ZR_TEST_INFO("native member call fusion",
                 "Testing that argument GET_STACK/GET_CONSTANT setup does not block KNOWN_NATIVE_MEMBER_CALL.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for native member call fusion test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_known_native_member_call_argument_loads.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile native member call fusion source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            1u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8)),
            "Expected LinkedList.addLast calls to fold loaded/computed arguments and receiver setup into RECV_U8 form");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "KNOWN_NATIVE_MEMBER_CALL with loaded arguments should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(25, result, "LinkedList native member call result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Known Native Member Call Skips Argument Loads");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_set_member_slot_null_fuses_dead_null_temp(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var queue = new container.LinkedList<int>();\n"
            "queue.addLast(7);\n"
            "queue.addLast(9);\n"
            "var head = queue.first;\n"
            "var next = head.next;\n"
            "next.previous = null;\n"
            "head.next = null;\n"
            "head.previous = null;\n"
            "return <int> head.value + <int> next.value;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Set Member Slot Null Fuses Dead Null Temp");
    ZR_TEST_INFO("member slot null store fusion",
                 "Testing that RESET_STACK_NULL plus SET_MEMBER_SLOT lowers to SET_MEMBER_SLOT_NULL when the temp dies.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for member slot null fusion test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_set_member_slot_null_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile member slot null fusion source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT_NULL)),
            "Expected null member stores to lower to SET_MEMBER_SLOT_NULL");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_reset_stack_null_set_member_slot_pair_recursive(function),
            "No adjacent RESET_STACK_NULL -> SET_MEMBER_SLOT dead-temp pair should remain");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "SET_MEMBER_SLOT_NULL should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(16, result, "LinkedList node value result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Set Member Slot Null Fuses Dead Null Temp");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_set_member_slot_null_does_not_kill_slot_zero_forwarding(void) {
    const TZrUInt32 instructionCount = 4u;
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrFunction *function;
    TZrInstruction *instructions;
    const TZrInstruction *foldedAddInstruction;
    TZrUInt32 cachedGeneratedFrameSlotCount;

    timer.startTime = clock();
    ZR_TEST_START("W2 Set Member Slot Null Does Not Kill Slot Zero Forwarding");
    ZR_TEST_INFO("member slot null liveness",
                 "Testing that SET_MEMBER_SLOT_NULL is not treated as a write to operandExtra slot 0.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to allocate synthetic quickening function");
    instructions = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                     sizeof(*instructions) * instructionCount,
                                                                     ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL_MESSAGE(instructions, "Failed to allocate synthetic quickening instructions");

    function->stackSize = 5u;
    function->localVariableLength = 2u;
    function->instructionsLength = instructionCount;
    function->instructionsList = instructions;
    instructions[0] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK), 2u, 0);
    instructions[1] = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT_NULL), 0u, 1u, 0u);
    instructions[2] = create_instruction_4(ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK), 3u, 2u, 4u, 0u, 0u);
    instructions[3] = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 3u, 0u);

    TEST_ASSERT_TRUE_MESSAGE(compiler_quicken_execbc_function(state, function),
                             "Synthetic quickening stream should optimize successfully");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(
            0u,
            function->generatedFrameSlotCountPlusOne,
            "Quickening should republish the generated frame-slot summary");
    /* 暂时清空缓存以强制重新扫描，再比较 quickening 发布的帧槽摘要。 */
    cachedGeneratedFrameSlotCount =
            function->generatedFrameSlotCountPlusOne - 1u;
    function->generatedFrameSlotCountPlusOne = 0u;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            cachedGeneratedFrameSlotCount,
            ZrCore_Function_GetGeneratedFrameSlotCount(function),
            "Quickening summary should match a fresh scan of the rewritten stream");
    function->generatedFrameSlotCountPlusOne =
            cachedGeneratedFrameSlotCount + 1u;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(GET_STACK)),
            "GET_STACK copy from slot 0 should be forwarded across SET_MEMBER_SLOT_NULL");
    foldedAddInstruction = find_first_opcode(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK));
    TEST_ASSERT_NOT_NULL_MESSAGE(foldedAddInstruction, "Expected ADD_SIGNED_LOAD_STACK to remain after forwarding");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            foldedAddInstruction->instruction.operand.operand0[0],
            "Forwarded ADD_SIGNED_LOAD_STACK should read original slot 0");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Set Member Slot Null Does Not Kill Slot Zero Forwarding");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

/* 合成 SET_MEMBER_SLOT 以区分缓存索引 0 与真正读取的 stack slot 0。 */
void test_w2_set_member_slot_cache_index_does_not_kill_slot_zero_forwarding(void) {
    const TZrUInt32 instructionCount = 4u;
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrFunction *function;
    TZrInstruction *instructions;
    const TZrInstruction *foldedAddInstruction;

    timer.startTime = clock();
    ZR_TEST_START("W2 Set Member Slot Cache Index Does Not Kill Slot Zero Forwarding");
    ZR_TEST_INFO("member slot liveness",
                 "Testing that SET_MEMBER_SLOT cache index 0 is not treated as a stack-slot read or write.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to allocate synthetic quickening function");
    instructions = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                     sizeof(*instructions) * instructionCount,
                                                                     ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL_MESSAGE(instructions, "Failed to allocate synthetic quickening instructions");

    function->stackSize = 5u;
    function->localVariableLength = 2u;
    function->instructionsLength = instructionCount;
    function->instructionsList = instructions;
    instructions[0] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK), 2u, 0);
    instructions[1] = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT), 4u, 1u, 0u);
    instructions[2] = create_instruction_4(ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK), 3u, 2u, 4u, 0u, 0u);
    instructions[3] = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 3u, 0u);

    TEST_ASSERT_TRUE_MESSAGE(compiler_quicken_execbc_function(state, function),
                             "Synthetic quickening stream should optimize successfully");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(GET_STACK)),
            "GET_STACK copy from slot 0 should be forwarded across SET_MEMBER_SLOT cache index 0");
    foldedAddInstruction = find_first_opcode(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK));
    TEST_ASSERT_NOT_NULL_MESSAGE(foldedAddInstruction, "Expected ADD_SIGNED_LOAD_STACK to remain after forwarding");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            foldedAddInstruction->instruction.operand.operand0[0],
            "Forwarded ADD_SIGNED_LOAD_STACK should read original slot 0");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Set Member Slot Cache Index Does Not Kill Slot Zero Forwarding");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

/* 删除 receiver 拷贝时，还须同步改写 SET_MEMBER_SLOT 对 receiver 槽的引用。 */
void test_w2_set_member_slot_receiver_forwarding_rewrites_receiver(void) {
    const TZrUInt32 instructionCount = 4u;
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrFunction *function;
    TZrInstruction *instructions;
    const TZrInstruction *setInstruction;
    const TZrInstruction *foldedAddInstruction;

    timer.startTime = clock();
    ZR_TEST_START("W2 Set Member Slot Receiver Forwarding Rewrites Receiver");
    ZR_TEST_INFO("member slot receiver forwarding",
                 "Testing that removing a receiver GET_STACK copy also rewrites SET_MEMBER_SLOT receiver reads.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    function = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to allocate synthetic quickening function");
    instructions = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                     sizeof(*instructions) * instructionCount,
                                                                     ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    TEST_ASSERT_NOT_NULL_MESSAGE(instructions, "Failed to allocate synthetic quickening instructions");

    function->stackSize = 5u;
    function->localVariableLength = 2u;
    function->instructionsLength = instructionCount;
    function->instructionsList = instructions;
    instructions[0] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK), 2u, 0);
    instructions[1] = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT), 4u, 2u, 0u);
    instructions[2] = create_instruction_4(ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK), 3u, 2u, 4u, 0u, 0u);
    instructions[3] = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 3u, 0u);

    TEST_ASSERT_TRUE_MESSAGE(compiler_quicken_execbc_function(state, function),
                             "Synthetic quickening stream should optimize successfully");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(GET_STACK)),
            "GET_STACK copy should be removable only after all downstream reads are rewritten");
    setInstruction = find_first_opcode(function, ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT));
    TEST_ASSERT_NOT_NULL_MESSAGE(setInstruction, "Expected SET_MEMBER_SLOT to remain after forwarding");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            setInstruction->instruction.operand.operand1[0],
            "SET_MEMBER_SLOT receiver should be rewritten to the original source slot");
    foldedAddInstruction = find_first_opcode(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK));
    TEST_ASSERT_NOT_NULL_MESSAGE(foldedAddInstruction, "Expected ADD_SIGNED_LOAD_STACK to remain after forwarding");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            0u,
            foldedAddInstruction->instruction.operand.operand0[0],
            "Forwarded ADD_SIGNED_LOAD_STACK should read original slot 0");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Set Member Slot Receiver Forwarding Rewrites Receiver");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_null_not_equal_branch_fuses_dead_null_temp(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var queue = new container.LinkedList<int>();\n"
            "queue.addLast(7);\n"
            "queue.addLast(9);\n"
            "var head = queue.first;\n"
            "var next = head.next;\n"
            "var value = 0;\n"
            "if (next != null) {\n"
            "    value = <int> next.value;\n"
            "} else {\n"
            "    value = 99;\n"
            "}\n"
            "return value;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Null Not Equal Branch Fuses Dead Null Temp");
    ZR_TEST_INFO("null branch fusion",
                 "Testing that null materialization plus != null branch lowers to JUMP_IF_NULL.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for null branch fusion test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_null_not_equal_branch_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile null branch fusion source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(JUMP_IF_NULL)),
            "Expected != null branch to lower to JUMP_IF_NULL");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_reset_null_not_equal_jump_pair_recursive(function),
            "No RESET_STACK_NULL -> LOGICAL_NOT_EQUAL -> JUMP_IF dead-temp branch should remain");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "JUMP_IF_NULL should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(9, result, "LinkedList null branch result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Null Not Equal Branch Fuses Dead Null Temp");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_get_stack_set_member_slot_value_forwards_source(void) {
    static const char *source =
            "let container = import(\"zr.container\");\n"
            "var queue = new container.LinkedList<int>();\n"
            "queue.addLast(7);\n"
            "queue.addLast(9);\n"
            "var head = queue.first;\n"
            "var next = head.next;\n"
            "if (next != null) {\n"
            "    queue.first = next;\n"
            "}\n"
            "return <int> queue.first.value;\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;
    TZrInt64 result = 0;

    timer.startTime = clock();
    ZR_TEST_START("W2 Get Stack Set Member Slot Value Forwards Source");
    ZR_TEST_INFO("member slot value forwarding",
                 "Testing that GET_STACK staging before SET_MEMBER_SLOT is forwarded to the original source slot.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);
    TEST_ASSERT_TRUE_MESSAGE(ZrVmLibContainer_Register(state->global),
                             "Failed to register zr.container for member slot value forwarding test");

    sourceName = ZrCore_String_CreateFromNative(state, "w2_get_stack_set_member_slot_value_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to create source name");
    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile member slot value forwarding source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT)),
            "Expected queue.first assignment to lower to SET_MEMBER_SLOT");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_get_stack_set_member_slot_value_pair_recursive(function),
            "No adjacent GET_STACK -> SET_MEMBER_SLOT staged value pair should remain");
    TEST_ASSERT_TRUE_MESSAGE(
            ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result),
            "SET_MEMBER_SLOT forwarded value should execute successfully");
    TEST_ASSERT_EQUAL_INT64_MESSAGE(9, result, "LinkedList forwarded first node result changed");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Get Stack Set Member Slot Value Forwards Source");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_left_constant_add_mul_fold_to_existing_const_opcodes(void) {
    static const char *source =
            "fn work(input: int): int {\n"
            "    var scaled = 24 * input;\n"
            "    var biased = 7 + scaled;\n"
            "    return biased;\n"
            "}\n"
            "return work(3);\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;

    timer.startTime = clock();
    ZR_TEST_START("W2 Left Constant Add Mul Fold To Existing Const Opcodes");
    ZR_TEST_INFO("Load/typed arithmetic fusion",
                 "Testing that left constant ADD/MUL materialized temporaries fold to existing *_CONST opcodes.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_left_const_add_mul_fold_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to allocate source name");

    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile left-constant arithmetic test source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST)),
            "24 * input should reuse the existing right-constant signed multiply opcode after operand swap");
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST)),
            "7 + scaled should reuse the existing right-constant signed add opcode after operand swap");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_left_constant_add_mul_pair_recursive(function),
            "No adjacent GET_CONSTANT -> left ADD/MUL_SIGNED pair should remain for the folded pattern");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Left Constant Add Mul Fold To Existing Const Opcodes");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_right_constant_mod_fold_uses_cfg_liveness_across_branch(void) {
    static const char *source =
            "fn work(value: int): int {\n"
            "    var remainder = value % 7;\n"
            "    if (remainder == 0) {\n"
            "        return value + 1;\n"
            "    }\n"
            "    return remainder + value;\n"
            "}\n"
            "return work(31);\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;

    timer.startTime = clock();
    ZR_TEST_START("W2 Right Constant Mod Fold Uses CFG Liveness Across Branch");
    ZR_TEST_INFO("Load/typed arithmetic fusion",
                 "Testing that right constant signed modulo folds even when the temp dies across a following branch.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_right_const_mod_cfg_liveness_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to allocate source name");

    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile right-constant modulo test source");

    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST)),
            "value % 7 should fold to MOD_SIGNED_CONST when CFG liveness proves the constant temp dead");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_adjacent_right_constant_mod_signed_pair_recursive(function),
            "No adjacent GET_CONSTANT -> MOD_SIGNED right-constant pair should remain for the folded pattern");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_adjacent_get_stack_to_mod_signed_const_pair_recursive(function),
            "No adjacent GET_STACK -> MOD_SIGNED_CONST pair should remain when CFG liveness proves the copied temp dead");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Right Constant Mod Fold Uses CFG Liveness Across Branch");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}

void test_w2_late_forward_get_stack_after_member_call_specialization(void) {
    static const char *source =
            "class Worker {\n"
            "    pri var state: int;\n"
            "    pub @constructor(seed: int) { this.state = seed; }\n"
            "    pub fn step(delta: int): int {\n"
            "        this.state = (this.state + delta) % 10007;\n"
            "        return this.state;\n"
            "    }\n"
            "}\n"
            "fn work(): int {\n"
            "    var checksum = 0;\n"
            "    var delta = 5;\n"
            "    var worker = new Worker(1);\n"
            "    var value = worker.step(delta);\n"
            "    checksum = (checksum + value * 2 + delta % 29) % 1000000007;\n"
            "    return checksum;\n"
            "}\n"
            "return work();\n";
    SZrRegressionTestTimer timer;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *function;

    timer.startTime = clock();
    ZR_TEST_START("W2 Late Forward Get Stack After Member Call Specialization");
    ZR_TEST_INFO("Load/typed arithmetic fusion",
                 "Testing that late known member call specialization is followed by GET_STACK copy forwarding.");

    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL_MESSAGE(state, "Failed to create test runtime state");
    ZrParser_ToGlobalState_Register(state);

    sourceName = ZrCore_String_CreateFromNative(state, "w2_late_forward_after_member_call_test.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(sourceName, "Failed to allocate source name");

    function = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL_MESSAGE(function, "Failed to compile late member-call forwarding test source");

    /* BUG: 此处接受 LOAD1_U8 融合调用，但下方两个残余拷贝扫描器只在见到 KNOWN_VM_MEMBER_CALL 后启用；仅有融合调用时会漏检。 */
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(
            0u,
            count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL)) +
                    count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)),
            "The fixture should lower worker.step(delta) to a known or fused VM member call");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_post_member_call_get_stack_typed_arithmetic_pair_recursive(function),
            "Late member-call specialization should not leave GET_STACK copies feeding typed arithmetic");
    TEST_ASSERT_FALSE_MESSAGE(
            function_has_post_member_call_get_constant_typed_arithmetic_pair_recursive(function),
            "Late member-call specialization should not leave GET_CONSTANT copies feeding typed arithmetic");

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Late Forward Get Stack After Member Call Specialization");
    ZrCore_Function_Free(state, function);
    ZrTests_Runtime_State_Destroy(state);
    ZR_TEST_DIVIDER();
}


static SZrFunction *w2_compile_scalar_fixture(SZrState *state, const char *source) {
    return ZrParser_Source_Compile(state, source, strlen(source),
            ZrCore_String_CreateFromNative(state, "w2_scalar_results.zr"));
}

void test_w2_scalar_self_alias_stores_preserve_loop_results(void) {
    const char *source = "var sum = 0; var acc: float = 0.5; var i = 0; "
            "while (i < 100) { sum = sum + i; acc = acc + 1.25 * 2.0; i = i + 1; } "
            "return sum + <int>acc;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrFunction *function = w2_compile_scalar_fixture(state, source);
    TEST_ASSERT_NOT_NULL(function);
    for (TZrUInt32 i = 0u; i + 1u < function->instructionsLength; ++i) {
        TZrUInt16 op = function->instructionsList[i].instruction.operationCode;
        if (op == ZR_INSTRUCTION_ENUM(ADD_SIGNED) || op == ZR_INSTRUCTION_ENUM(ADD_FLOAT))
            TEST_ASSERT_NOT_EQUAL(ZR_INSTRUCTION_ENUM(SET_STACK), function->instructionsList[i + 1u].instruction.operationCode);
    }
    TZrInt64 result;
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(5200, result);
    ZrTests_Runtime_State_Destroy(state);
}

void test_w2_numeric_literal_folding_preserves_runtime_overflow(void) {
    const char *sources[] = {"return (20000000 - 1) + 2;", "return <int>((0.5 + 0.25) * 4.0);",
                            "return 9223372036854775807 + 1;"};
    const TZrInt64 expected[] = {20000001, 3, 0};
    for (unsigned i = 0u; i < ZR_ARRAY_COUNT(sources); ++i) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        TEST_ASSERT_NOT_NULL(state);
        SZrFunction *function = w2_compile_scalar_fixture(state, sources[i]);
        TEST_ASSERT_NOT_NULL(function);
        SZrTypeValue result;
        TZrBool success = ZrTests_Runtime_Function_ExecuteCaptureFailure(state, function, &result);
        if (i < 2u) {
            TEST_ASSERT_TRUE(success);
            TEST_ASSERT_EQUAL_INT64(expected[i], result.value.nativeObject.nativeInt64);
            TEST_ASSERT_EQUAL_UINT32(0u, count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SUB_SIGNED)));
            TEST_ASSERT_EQUAL_UINT32(0u, count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_FLOAT)));
            if (i == 0u) TEST_ASSERT_LESS_OR_EQUAL_UINT32(3u, function->instructionsLength);
        } else TEST_ASSERT_FALSE(success);
        ZrTests_Runtime_State_Destroy(state);
    }
}

void test_w2_scalar_arguments_load_directly_into_call_window(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
    SZrFunction *function = w2_compile_scalar_fixture(state,
            "fn next(n: int): int { return n + 1; } var sum = 41; var result = next(sum); return result;");
    TEST_ASSERT_NOT_NULL(function);
    for (TZrUInt32 i = 1u; i < function->instructionsLength; ++i) {
        if (function->instructionsList[i].instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_STACK))
            TEST_ASSERT_NOT_EQUAL(ZR_INSTRUCTION_ENUM(GET_STACK), function->instructionsList[i - 1u].instruction.operationCode);
    }
    TZrInt64 result;
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(42, result);
    ZrTests_Runtime_State_Destroy(state);
}

void test_w2_constant_loops_have_compact_bodies(void) {
    const char *sources[] = {
        "var sum = 0; var i = 0; while (i < 100) { sum = sum + i; i = i + 1; } return sum;",
        "var sum = 0; var i = 0; while (i <= 100 - 1) { sum = sum + i; i = i + 1; } return sum;",
        "var i = 0; var x: float = 0.5; var acc: float = 0.0; while (i < 100) { "
        "acc = acc + x * 1.0001; x = x * 0.99999 + 0.00001; i = i + 1; } return <int>acc;"
    };
    for (unsigned n = 0u; n < ZR_ARRAY_COUNT(sources); ++n) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        TEST_ASSERT_NOT_NULL(state);
        SZrFunction *function = w2_compile_scalar_fixture(state, sources[n]);
        TEST_ASSERT_NOT_NULL(function);
        unsigned backEdges = 0u;
        for (TZrUInt32 i = 0u; i < function->instructionsLength; ++i) {
            const SZrInstruction *ins = &function->instructionsList[i].instruction;
            if (ins->operationCode != ZR_INSTRUCTION_ENUM(JUMP) || ins->operand.operand2[0] >= 0) continue;
            TZrInt32 length = -ins->operand.operand2[0];
            TEST_ASSERT_LESS_OR_EQUAL_INT32(n < 2u ? 4 : 8, length);
            ++backEdges;
        }
        TEST_ASSERT_EQUAL_UINT32(1u, backEdges);
        TEST_ASSERT_GREATER_THAN_UINT32(0u, count_opcode_recursive(function,
                n == 1u ? ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST) :
                          ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST)));
        if (n == 2u) TEST_ASSERT_EQUAL_UINT32(2u, count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST)));
        TZrInt64 result;
        TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
        TEST_ASSERT_EQUAL_INT64(n < 2u ? 4950 : 50, result);
        ZrTests_Runtime_State_Destroy(state);
    }
}

void test_w2_stack_load_const_add_fuses_only_representable_operands(void);

typedef struct SZrW2StackLoadConstAddCase {
    const TZrChar *name;
    TZrUInt8 sourceSlot;
    TZrUInt8 constantSlot;
    TZrBool expectFused;
    TZrInt64 expectedResult;
} SZrW2StackLoadConstAddCase;

/* ADD_SIGNED_LOAD_STACK_LOAD_CONST 的常量物化槽 operand0[2] 与常量下标 operand1[1] 共用一个字节。
 * 下标 257 的两个字节都是 1，因此无论字节序如何，共用字节指向的都是槽 1。
 * 常量 i 的值为 1000 + i；结果累加所有相关槽，任何一个槽被写错或漏写都会改变结果。 */
void test_w2_stack_load_const_add_fuses_only_representable_operands(void) {
    enum {
        W2_COPY_SLOT = 3,
        W2_SUM_SLOT = 5,
        W2_STACK_SIZE = 10,
        W2_CONSTANT_INDEX = 257,
        W2_CONSTANT_COUNT = 258,
        W2_MAX_INSTRUCTIONS = 9
    };
    static const SZrW2StackLoadConstAddCase cases[] = {
            /* 共用字节指向加法自己的源局部变量，对应 interp_fused_add_loop/repro.zr 的循环变量。 */
            {"constant slot 4, shared index byte names the source local", 1u, 4u, ZR_FALSE, 6517},
            /* 共用字节指向一个与本次加法无关、但之后仍被读取的局部变量。 */
            {"constant slot 4, shared index byte names an unrelated local", 0u, 4u, ZR_FALSE, 6515},
            /* 槽号与下标在共用字节上一致，尽管下标本身并不等于槽号。 */
            {"constant slot 1 equals the shared index byte", 0u, 1u, ZR_TRUE, 6771},
    };
    SZrRegressionTestTimer timer;
    TZrUInt32 index;

    timer.startTime = clock();
    ZR_TEST_START("W2 Stack Load Const Add Fuses Only Representable Operands");
    ZR_TEST_INFO("fused add operand packing",
                 "Testing that GET_STACK plus ADD_SIGNED_LOAD_CONST fuses only when the constant slot survives the byte it shares with the constant index.");

    for (index = 0; index < ZR_ARRAY_COUNT(cases); index++) {
        const SZrW2StackLoadConstAddCase *testCase = &cases[index];
        EZrInstructionCode expectedOpcode = testCase->expectFused
                                                    ? ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST)
                                                    : ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST);
        TZrInstruction code[W2_MAX_INSTRUCTIONS];
        TZrInstruction observed;
        const TZrInstruction *found;
        SZrState *state;
        SZrFunction *function;
        SZrTypeValue *constants;
        TZrUInt32 instructionCount = 0u;
        TZrUInt32 constantIndex;
        TZrUInt32 fusedCount;
        TZrUInt32 unfusedCount;
        TZrBool quickened;
        TZrBool foundExpected;
        TZrBool executed = ZR_FALSE;
        TZrInt64 result = 0;

        code[instructionCount++] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), 0u, 0);
        if (testCase->constantSlot != 1u) {
            code[instructionCount++] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), 1u, 1);
        }
        code[instructionCount++] = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK),
                                                        W2_COPY_SLOT,
                                                        testCase->sourceSlot);
        code[instructionCount] = create_instruction_4(ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST),
                                                      W2_SUM_SLOT,
                                                      W2_COPY_SLOT,
                                                      testCase->constantSlot,
                                                      0u,
                                                      0u);
        code[instructionCount++].instruction.operand.operand1[1] = W2_CONSTANT_INDEX;
        code[instructionCount++] = create_instruction_2(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 6u, W2_SUM_SLOT, 0u);
        code[instructionCount++] = create_instruction_2(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 7u, 6u, 1u);
        code[instructionCount++] = create_instruction_2(ZR_INSTRUCTION_ENUM(ADD_SIGNED), 8u, 7u, W2_COPY_SLOT);
        code[instructionCount++] = create_instruction_2(ZR_INSTRUCTION_ENUM(ADD_SIGNED),
                                                        9u,
                                                        8u,
                                                        testCase->constantSlot);
        code[instructionCount++] = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 9u, 0u);

        state = ZrTests_Runtime_State_Create(ZR_NULL);
        TEST_ASSERT_NOT_NULL_MESSAGE(state, testCase->name);
        ZrParser_ToGlobalState_Register(state);
        function = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL_MESSAGE(function, testCase->name);
        function->instructionsList =
                (TZrInstruction *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                  sizeof(*code) * instructionCount,
                                                                  ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        constants = (SZrTypeValue *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                    sizeof(*constants) * W2_CONSTANT_COUNT,
                                                                    ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        TEST_ASSERT_NOT_NULL_MESSAGE(function->instructionsList, testCase->name);
        TEST_ASSERT_NOT_NULL_MESSAGE(constants, testCase->name);
        memcpy(function->instructionsList, code, sizeof(*code) * instructionCount);
        for (constantIndex = 0; constantIndex < W2_CONSTANT_COUNT; constantIndex++) {
            ZrCore_Value_InitAsInt(state, &constants[constantIndex], 1000 + (TZrInt64)constantIndex);
        }
        function->instructionsLength = instructionCount;
        function->constantValueList = constants;
        function->constantValueLength = W2_CONSTANT_COUNT;
        function->stackSize = W2_STACK_SIZE;

        quickened = compiler_quicken_execbc_function(state, function);
        fusedCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST));
        unfusedCount = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST));
        memset(&observed, 0, sizeof(observed));
        found = find_first_opcode(function, expectedOpcode);
        foundExpected = found != ZR_NULL;
        if (foundExpected) {
            observed = *found;
        }
        if (quickened) {
            executed = ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result);
            if (!executed) {
                ZrCore_State_ResetThread(state, ZR_THREAD_STATUS_FINE);
            }
        }
        /* 断言可能 longjmp 离开用例，先释放 VM 再检查已拷贝出来的观测值。 */
        ZrCore_Function_Free(state, function);
        ZrTests_Runtime_State_Destroy(state);

        TEST_ASSERT_TRUE_MESSAGE(quickened, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->expectFused ? 1u : 0u, fusedCount, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->expectFused ? 0u : 1u, unfusedCount, testCase->name);
        TEST_ASSERT_TRUE_MESSAGE(foundExpected, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(W2_CONSTANT_INDEX,
                                         observed.instruction.operand.operand1[1],
                                         testCase->name);
        if (testCase->expectFused) {
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->sourceSlot,
                                             observed.instruction.operand.operand0[0],
                                             testCase->name);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(W2_COPY_SLOT,
                                             observed.instruction.operand.operand0[1],
                                             testCase->name);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->constantSlot,
                                             observed.instruction.operand.operand0[2],
                                             testCase->name);
        } else {
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->constantSlot,
                                             observed.instruction.operand.operand0[1],
                                             testCase->name);
        }
        TEST_ASSERT_TRUE_MESSAGE(executed, testCase->name);
        TEST_ASSERT_EQUAL_INT64_MESSAGE(testCase->expectedResult, result, testCase->name);
    }

    timer.endTime = clock();
    ZR_TEST_PASS(timer, "W2 Stack Load Const Add Fuses Only Representable Operands");
    ZR_TEST_DIVIDER();
}

typedef struct SZrW2ResultMoveCase {
    const char *name;
    EZrInstructionCode producer;
    TZrUInt32 expectedStores;
    TZrUInt32 expectedProducerSlot;
    TZrUInt32 expectedBranchSlot;
    TZrUInt32 instructionCount;
    TZrInstruction code[10];
} SZrW2ResultMoveCase;

/* Slot 0 is an untyped parameter, slot 3 the temp. */
void test_w2_result_moves_respect_owners_and_live_temps(void) {
    enum { W2_MOVE_CONSTANT_COUNT = 2, W2_NO_BRANCH = 0xFFFF };
    const EZrInstructionCode less = ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT);
    const EZrInstructionCode copy = ZR_INSTRUCTION_ENUM(GET_STACK);
    const TZrInstruction left = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), 1u, 0);
    const TZrInstruction right = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), 2u, 1);
    const TZrInstruction compare = create_instruction_2(less, 3u, 1u, 2u);
    const TZrInstruction copyParameter = create_instruction_1(copy, 3u, 0);
    const TZrInstruction storeLocal = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), 4u, 3);
    const TZrInstruction storeParameter = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), 0u, 3);
    const TZrInstruction branchOnTemp = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE), 3u, 1);
    const TZrInstruction returnLocal = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 4u, 0u);
    const TZrInstruction returnParameter = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 0u, 0u);
    const TZrInstruction returnTemp = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u, 3u, 0u);
    const SZrW2ResultMoveCase cases[] = {
            {"a comparison writes a fresh local, and its branch reads that local", less, 0u, 4u, 4u, 7u,
             {left, right, compare, storeLocal, branchOnTemp, returnLocal, returnLocal}},
            {"a parameter could hold an owner that a comparison would not release", less, 1u, 3u, W2_NO_BRANCH, 5u,
             {left, right, compare, storeParameter, returnParameter}},
            {"a cleared parameter holds no owner", less, 0u, 0u, W2_NO_BRANCH, 6u,
             {left, right, create_instruction_1(ZR_INSTRUCTION_ENUM(RESET_STACK_NULL), 0u, 0), compare,
              storeParameter, returnParameter}},
            {"an unknown value from the previous iteration could be an owner", less, 1u, 3u, 1u, 8u,
             {left, right, compare, storeLocal, create_instruction_1(ZR_INSTRUCTION_ENUM(GETUPVAL), 4u, 0),
              create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE), 1u, 1),
              create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0u, -5), returnLocal}},
            {"a temp that is read again keeps its store", less, 1u, 3u, W2_NO_BRANCH, 5u,
             {left, right, compare, storeLocal, returnTemp}},
            {"a copy releases the old destination itself", copy, 0u, 4u, W2_NO_BRANCH, 3u,
             {copyParameter, storeLocal, returnLocal}},
            {"a slot registered for closing keeps its store", copy, 1u, 3u, W2_NO_BRANCH, 4u,
             {copyParameter, storeLocal, create_instruction_0(ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED), 4u),
              returnLocal}},
    };

    for (TZrUInt32 index = 0u; index < ZR_ARRAY_COUNT(cases); index++) {
        const SZrW2ResultMoveCase *testCase = &cases[index];
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        SZrFunction *function;
        SZrTypeValue *constants;
        const TZrInstruction *producer;
        const TZrInstruction *branch;
        TZrUInt32 producerSlot;
        TZrUInt32 branchSlot;
        TZrUInt32 stores;
        TZrBool quickened;

        TEST_ASSERT_NOT_NULL_MESSAGE(state, testCase->name);
        ZrParser_ToGlobalState_Register(state);
        function = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL_MESSAGE(function, testCase->name);
        function->instructionsList = (TZrInstruction *)ZrCore_Memory_RawMallocWithType(
                state->global, sizeof(TZrInstruction) * testCase->instructionCount, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        constants = (SZrTypeValue *)ZrCore_Memory_RawMallocWithType(
                state->global, sizeof(*constants) * W2_MOVE_CONSTANT_COUNT, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        TEST_ASSERT_NOT_NULL_MESSAGE(function->instructionsList, testCase->name);
        TEST_ASSERT_NOT_NULL_MESSAGE(constants, testCase->name);
        memcpy(function->instructionsList, testCase->code, sizeof(TZrInstruction) * testCase->instructionCount);
        ZrCore_Value_InitAsFloat(state, &constants[0], 1.5);
        ZrCore_Value_InitAsFloat(state, &constants[1], 2.5);
        function->instructionsLength = testCase->instructionCount;
        function->constantValueList = constants;
        function->constantValueLength = W2_MOVE_CONSTANT_COUNT;
        function->parameterCount = 1u;
        function->stackSize = 5u;

        quickened = compiler_quicken_execbc_function(state, function);
        stores = count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(SET_STACK));
        producer = find_first_opcode(function, testCase->producer);
        producerSlot = producer != ZR_NULL ? producer->instruction.operandExtra : UINT32_MAX;
        branch = find_first_opcode(function, ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE));
        branchSlot = branch != ZR_NULL ? branch->instruction.operandExtra : (TZrUInt32)W2_NO_BRANCH;
        ZrCore_Function_Free(state, function);
        ZrTests_Runtime_State_Destroy(state);

        TEST_ASSERT_TRUE_MESSAGE(quickened, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->expectedStores, stores, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->expectedProducerSlot, producerSlot, testCase->name);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(testCase->expectedBranchSlot, branchSlot, testCase->name);
    }
}

void test_w2_result_moves_preserve_struct_copies_and_conditions(void) {
    const char *source =
            "struct Point {\n"
            "    pub var x: int;\n"
            "    pub var y: int;\n"
            "    pub @constructor(x: int, y: int) { this.x = x; this.y = y; }\n"
            "}\n"
            "class Box {\n"
            "    pub var point: Point;\n"
            "    pub @constructor() { this.point = init Point(1, 2); }\n"
            "}\n"
            "fn within(box, limit) {\n"
            "    var inside = box.point.x < limit && box.point.y < limit;\n"
            "    if (inside) { return 1; }\n"
            "    return 0;\n"
            "}\n"
            "fn change(box: Box) {\n"
            "    var member = box.point;\n"
            "    var second = member;\n"
            "    member.x = 7;\n"
            "    second.y = 8;\n"
            "    return box.point.x * 100000 + box.point.y * 10000 + member.x * 1000 + member.y * 100 + "
            "second.x * 10 + second.y;\n"
            "}\n"
            "var box = new Box();\n"
            "return change(box) * 100 + within(box, 3) * 10 + within(box, 2);";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = w2_compile_scalar_fixture(state, source);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(12721810, result);
    ZrTests_Runtime_State_Destroy(state);
}

/* read() takes untyped operands, so every case below runs the same GET_BY_INDEX instruction. */
#define W2_INDEX_READ_SOURCE                                                                                           \
    "struct Point {\n"                                                                                                 \
    "    pub var x: int;\n"                                                                                            \
    "    pub @constructor(x: int) { this.x = x; }\n"                                                                   \
    "}\n"                                                                                                              \
    "fn read(items, key) { return items[key]; }\n"                                                                     \
    "fn last(node) {\n"                                                                                                \
    "    while (node[\"next\"] != null) { node = node[\"next\"]; }\n"                                                  \
    "    return node[\"id\"];\n"                                                                                       \
    "}\n"                                                                                                              \
    "var words = [\"a\", \"bc\", \"def\"];\n"                                                                          \
    "var numbers = [5, 6, 7];\n"

void test_w2_index_reads_keep_lookup_results_and_errors(void) {
    static const char *const failingReads[] = {
            W2_INDEX_READ_SOURCE "return read(words, 3);",
            W2_INDEX_READ_SOURCE "return read(words, -1);",
            W2_INDEX_READ_SOURCE "return read(numbers, 3);",
            W2_INDEX_READ_SOURCE "return read(5, 0);",
    };
    const char *source = W2_INDEX_READ_SOURCE
            "var part = \"a key that is too long to be interned, \";\n"
            "var entry = {left: 3, right: null};\n"
            "entry[part + \"built twice\"] = 8;\n"
            "var points = [init Point(1), init Point(2)];\n"
            "var total = 0;\n"
            "if (read(words, 1) == \"bc\") { total = total + 1; }\n"
            "if (read(numbers, 2) == 7) { total = total + 2; }\n"
            "if (read(entry, \"left\") == 3) { total = total + 4; }\n"
            "if (read(entry, \"right\") == null) { total = total + 8; }\n"
            "if (read(entry, \"missing\") == null) { total = total + 16; }\n"
            "if (read(entry, part + \"built twice\") == 8) { total = total + 32; }\n"
            "if (read(entry, part + \"never stored\") == null) { total = total + 64; }\n"
            "if (read(points, 1).x == 2) { total = total + 128; }\n"
            "if (last({id: 1, next: {id: 2, next: {id: 3, next: null}}}) == 3) { total = total + 256; }\n"
            "return total;";
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *function;
    TZrInt64 result = 0;

    TEST_ASSERT_NOT_NULL(state);
    function = w2_compile_scalar_fixture(state, source);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, count_opcode_recursive(function, ZR_INSTRUCTION_ENUM(GET_BY_INDEX)));
    TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
    TEST_ASSERT_EQUAL_INT64(511, result);
    ZrTests_Runtime_State_Destroy(state);

    for (TZrUInt32 index = 0u; index < ZR_ARRAY_COUNT(failingReads); index++) {
        SZrTypeValue ignored;

        state = ZrTests_Runtime_State_Create(ZR_NULL);
        TEST_ASSERT_NOT_NULL(state);
        function = w2_compile_scalar_fixture(state, failingReads[index]);
        TEST_ASSERT_NOT_NULL(function);
        ZrCore_Value_ResetAsNull(&ignored);
        TEST_ASSERT_FALSE_MESSAGE(ZrTests_Runtime_Function_Execute(state, function, &ignored), failingReads[index]);
        ZrTests_Runtime_State_Destroy(state);
    }
}

/* Slots that array loops add must not share storage with others, and must not cost a frame of plain values its
 * packed layout. */
void test_w2_array_loop_slots_get_their_own_storage(void) {
    static const char *const sources[] = {
            "let {Array} = import(\"zr.container\");\n"
            "fn fill(count: int): int {\n"
            "    var values = new Array<int>();\n"
            "    var i = 0;\n"
            "    while (i < count) { values.add(i); i = i + 1; }\n"
            "    var sum = 0;\n"
            "    i = 0;\n"
            "    while (i < count) { values[i] = values[i] * 3; sum = sum + values[i]; i = i + 1; }\n"
            "    return sum;\n"
            "}\n"
            "return fill(10);",
            "let {Array} = import(\"zr.container\");\n"
            "struct Pair { pub var x: int; pub var y: int;\n"
            "    pub @constructor(x: int, y: int) { this.x = x; this.y = y; } }\n"
            "fn fill(count: int): int {\n"
            "    var values = new Array<int>();\n"
            "    var pair = init Pair(count, 5);\n"
            "    var i = 0;\n"
            "    while (i < count) { values.add(i); i = i + 1; }\n"
            "    var sum = pair.y - 5;\n"
            "    i = 0;\n"
            "    while (i < count) { values[i] = values[i] * 3; sum = sum + values[i]; i = i + 1; }\n"
            "    return sum + pair.x - count;\n"
            "}\n"
            "return fill(10);",
    };

    for (TZrUInt32 index = 0u; index < ZR_ARRAY_COUNT(sources); index++) {
        SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
        const SZrFunction *fill = ZR_NULL;
        SZrFunction *function;
        TZrInt64 result = 0;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_TRUE(ZrVmLibContainer_Register(state->global));
        function = w2_compile_scalar_fixture(state, sources[index]);
        TEST_ASSERT_NOT_NULL(function);
        for (TZrUInt32 child = 0u; child < function->childFunctionLength; child++) {
            if (count_opcode_recursive(&function->childFunctionList[child],
                                       ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS)) > 0u) {
                fill = &function->childFunctionList[child];
            }
        }
        TEST_ASSERT_NOT_NULL_MESSAGE(fill, "the loop should bind the array's items");
        TEST_ASSERT_EQUAL_UINT32(fill->stackSize, fill->frameSlotLayoutLength);
        TEST_ASSERT_EQUAL(index == 0u, ZrCore_Function_HasDirectValueFrameSlotSummary(fill));
        for (TZrUInt32 slot = 0u; slot < fill->frameSlotLayoutLength; slot++) {
            const SZrFunctionFrameSlotLayout *layout = &fill->frameSlotLayouts[slot];

            if ((layout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u) continue;
            TEST_ASSERT_GREATER_OR_EQUAL_UINT32(fill->stackSize * sizeof(SZrTypeValueOnStack), layout->byteOffset);
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(fill->frameByteSize, layout->byteOffset + layout->byteSize);
            if (layout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE) {
                TEST_ASSERT_EQUAL_UINT32(0u, layout->byteOffset % sizeof(SZrTypeValueOnStack));
            }
            for (TZrUInt32 other = 0u; other < slot; other++) {
                const SZrFunctionFrameSlotLayout *earlier = &fill->frameSlotLayouts[other];

                if ((earlier->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u) continue;
                TEST_ASSERT_TRUE_MESSAGE(earlier->byteOffset + earlier->byteSize <= layout->byteOffset ||
                                                 layout->byteOffset + layout->byteSize <= earlier->byteOffset,
                                         "two slots share storage");
            }
        }
        TEST_ASSERT_TRUE(ZrTests_Runtime_Function_ExecuteExpectInt64(state, function, &result));
        TEST_ASSERT_EQUAL_INT64(135, result);
        ZrTests_Runtime_State_Destroy(state);
    }
}
