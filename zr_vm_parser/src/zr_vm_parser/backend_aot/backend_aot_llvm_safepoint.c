/* Emits the points where generated code lets the collector and other threads interrupt it. */
#include "backend_aot/backend_aot_llvm_safepoint.h"

#include <stdlib.h>

#include "backend_aot/backend_aot_llvm_text_emit.h"

/* The interpreter polls every 256 instructions. A loop pass is often about 16. */
#define ZR_AOT_LLVM_SAFEPOINT_LOOP_PASSES 16u

static TZrInt64 safepoint_jump_target(const TZrInstruction *instruction, TZrUInt32 index) {
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(JUMP):
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NULL):
            return (TZrInt64)index + instruction->instruction.operand.operand2[0] + 1;
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return (TZrInt64)index + (TZrInt16)instruction->instruction.operand.operand1[1] + 1;
        case ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE):
            return (TZrInt64)index + (TZrInt16)instruction->instruction.operand.operand1[1] + 2;
        case ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE):
            /* This one holds the target itself. */
            return instruction->instruction.operand.operand2[0];
        default:
            return (TZrInt64)index + 1;
    }
}

TZrBool backend_aot_llvm_safepoints_init(SZrAotLlvmSafepoints *safepoints, const SZrFunction *function) {
    safepoints->hasLoops = ZR_FALSE;
    safepoints->pollOnEntry = ZR_FALSE;
    safepoints->loopHeaders = calloc((size_t)function->instructionsLength + 1u, sizeof(*safepoints->loopHeaders));
    if (safepoints->loopHeaders == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 index = 0u; index < function->instructionsLength; index++) {
        const TZrInstruction *instruction = &function->instructionsList[index];
        TZrInt64 target = safepoint_jump_target(instruction, index);
        if (target >= 0 && target <= (TZrInt64)index) {
            safepoints->loopHeaders[target] = ZR_TRUE;
            safepoints->hasLoops = ZR_TRUE;
        }
        if ((backend_aot_c_step_flags_for_instruction(function, instruction) & ZR_AOT_EMITTER_STEP_FLAG_CALL) != 0u) {
            safepoints->pollOnEntry = ZR_TRUE;
        }
    }
    return ZR_TRUE;
}

void backend_aot_llvm_safepoints_free(SZrAotLlvmSafepoints *safepoints) {
    free(safepoints->loopHeaders);
    safepoints->loopHeaders = ZR_NULL;
}

static void write_poll(FILE *file) {
    fprintf(file, "  call void @ZrLibrary_AotRuntime_SafePoint(ptr %%state, ptr %%frame)\n");
}

void backend_aot_llvm_write_safepoint_budget(FILE *file, const SZrAotLlvmSafepoints *safepoints) {
    if (!safepoints->hasLoops) return;
    fprintf(file, "  %%safepoint_budget = alloca i32, align 4\n");
    fprintf(file, "  store i32 %u, ptr %%safepoint_budget, align 4\n", ZR_AOT_LLVM_SAFEPOINT_LOOP_PASSES);
}

void backend_aot_llvm_write_entry_safepoint(FILE *file, const SZrAotLlvmSafepoints *safepoints) {
    if (safepoints->pollOnEntry) write_poll(file);
}

void backend_aot_llvm_write_allocation_safepoint(FILE *file, TZrUInt32 opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(TO_STRING):
        case ZR_INSTRUCTION_ENUM(ADD_STRING):
        case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
        case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
        case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
        case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
            write_poll(file);
            break;
        default:
            break;
    }
}

void backend_aot_llvm_write_loop_safepoint(FILE *file,
                                           TZrUInt32 *tempCounter,
                                           const SZrAotLlvmSafepoints *safepoints,
                                           TZrUInt32 instructionIndex) {
    TZrUInt32 budget;
    TZrUInt32 left;
    TZrUInt32 spent;

    if (!safepoints->loopHeaders[instructionIndex]) return;
    budget = backend_aot_llvm_next_temp(tempCounter);
    left = backend_aot_llvm_next_temp(tempCounter);
    spent = backend_aot_llvm_next_temp(tempCounter);
    fprintf(file,
            "  %%t%u = load i32, ptr %%safepoint_budget, align 4\n"
            "  %%t%u = sub i32 %%t%u, 1\n"
            "  store i32 %%t%u, ptr %%safepoint_budget, align 4\n"
            "  %%t%u = icmp eq i32 %%t%u, 0\n"
            "  br i1 %%t%u, label %%zr_aot_poll_%u, label %%zr_aot_polled_%u\n"
            "zr_aot_poll_%u:\n"
            "  store i32 %u, ptr %%safepoint_budget, align 4\n",
            budget, left, budget, left, spent, left, spent, spent, spent, spent, ZR_AOT_LLVM_SAFEPOINT_LOOP_PASSES);
    write_poll(file);
    fprintf(file, "  br label %%zr_aot_polled_%u\nzr_aot_polled_%u:\n", spent, spent);
}
