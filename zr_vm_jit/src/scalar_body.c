#include "scalar_provider.h"
#include "zr_vm_core/function.h"

TZrBool zr_jit_decode_add(const SZrFunction *f, ZrJitAddBody *body) {
    if (!f || !body || f->parameterCount != 2 || f->hasVariableArguments ||
        f->closureValueLength || f->exceptionHandlerCount || f->catchClauseCount ||
        f->instructionsLength != 2 || !f->instructionsList || f->stackSize < 2) return ZR_FALSE;
    const TZrInstruction add = f->instructionsList[0], ret = f->instructionsList[1];
    if (add.instruction.operationCode != ZR_INSTRUCTION_ENUM(ADD_SIGNED) ||
        ret.instruction.operationCode != ZR_INSTRUCTION_ENUM(FUNCTION_RETURN) ||
        ret.instruction.operandExtra != 1 || ret.instruction.operand.operand1[1] != 0 ||
        add.instruction.operandExtra >= f->stackSize ||
        ret.instruction.operand.operand1[0] != add.instruction.operandExtra ||
        add.instruction.operand.operand1[0] >= 2 || add.instruction.operand.operand1[1] >= 2) return ZR_FALSE;
    body->lhs = add.instruction.operand.operand1[0];
    body->rhs = add.instruction.operand.operand1[1];
    return ZR_TRUE;
}
