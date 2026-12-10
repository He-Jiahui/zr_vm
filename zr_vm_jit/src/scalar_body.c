#include "scalar_provider.h"
#include "zr_vm_core/function.h"

TZrBool zr_jit_decode_binary(const SZrFunction *f, ZrJitBinaryBody *body) {
    if (!f || !body || f->parameterCount != 2 || f->hasVariableArguments ||
        f->closureValueLength || f->exceptionHandlerCount || f->catchClauseCount ||
        f->instructionsLength != 2 || !f->instructionsList || f->stackSize < 2) return ZR_FALSE;
    const TZrInstruction binary = f->instructionsList[0], ret = f->instructionsList[1];
    if (ret.instruction.operationCode != ZR_INSTRUCTION_ENUM(FUNCTION_RETURN) ||
        ret.instruction.operandExtra != 1 || ret.instruction.operand.operand1[1] != 0 ||
        binary.instruction.operandExtra >= f->stackSize ||
        ret.instruction.operand.operand1[0] != binary.instruction.operandExtra ||
        binary.instruction.operand.operand1[0] >= 2 || binary.instruction.operand.operand1[1] >= 2) return ZR_FALSE;
    switch (binary.instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED): body->op = ZR_JIT_ADD_I64; break;
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED): body->op = ZR_JIT_SUB_I64; break;
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED): body->op = ZR_JIT_MUL_I64; break;
        default: return ZR_FALSE;
    }
    body->lhs = binary.instruction.operand.operand1[0];
    body->rhs = binary.instruction.operand.operand1[1];
    return ZR_TRUE;
}
