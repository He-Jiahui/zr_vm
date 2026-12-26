#include "backend_aot/backend_aot_c_scalar_binary.h"
#include "backend_aot/backend_aot_c_scalar_locals.h"

static const char *backend_aot_c_scalar_i64_operator(TZrUInt32 semIrOpcode) {
    switch ((EZrSemIrOpcode)semIrOpcode) {
        case ZR_SEMIR_OPCODE_ADD:
            return "+";
        case ZR_SEMIR_OPCODE_SUB:
            return "-";
        case ZR_SEMIR_OPCODE_MUL:
            return "*";
        case ZR_SEMIR_OPCODE_DIV:
            return "/";
        case ZR_SEMIR_OPCODE_MOD:
            return "%";
        default:
            return ZR_NULL;
    }
}

static const char *backend_aot_c_scalar_u64_operator(TZrUInt32 semIrOpcode) {
    switch ((EZrSemIrOpcode)semIrOpcode) {
        case ZR_SEMIR_OPCODE_ADD:
            return "+";
        case ZR_SEMIR_OPCODE_SUB:
            return "-";
        case ZR_SEMIR_OPCODE_MUL:
            return "*";
        case ZR_SEMIR_OPCODE_DIV:
            return "/";
        case ZR_SEMIR_OPCODE_MOD:
            return "%";
        default:
            return ZR_NULL;
    }
}

static const char *backend_aot_c_scalar_f64_operator(TZrUInt32 semIrOpcode) {
    switch ((EZrSemIrOpcode)semIrOpcode) {
        case ZR_SEMIR_OPCODE_ADD:
            return "+";
        case ZR_SEMIR_OPCODE_SUB:
            return "-";
        case ZR_SEMIR_OPCODE_MUL:
            return "*";
        case ZR_SEMIR_OPCODE_DIV:
            return "/";
        case ZR_SEMIR_OPCODE_MOD:
            return "%";
        default:
            return ZR_NULL;
    }
}

static TZrBool backend_aot_c_scalar_opcode_is_binary_arithmetic(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT):
        case ZR_INSTRUCTION_ENUM(SUB_FLOAT):
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT):
        case ZR_INSTRUCTION_ENUM(DIV_FLOAT):
        case ZR_INSTRUCTION_ENUM(MOD_FLOAT):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_read_i64_constant(const SZrFunction *function,
                                                      TZrUInt32 constantIndex,
                                                      TZrInt64 *outValue) {
    const SZrTypeValue *constantValue;

    if (function == ZR_NULL ||
        function->constantValueList == ZR_NULL ||
        constantIndex >= function->constantValueLength ||
        outValue == ZR_NULL) {
        return ZR_FALSE;
    }

    constantValue = &function->constantValueList[constantIndex];
    if (!ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type)) {
        return ZR_FALSE;
    }

    *outValue = constantValue->value.nativeObject.nativeInt64;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_read_u64_constant(const SZrFunction *function,
                                                      TZrUInt32 constantIndex,
                                                      TZrUInt64 *outValue) {
    const SZrTypeValue *constantValue;

    if (function == ZR_NULL ||
        function->constantValueList == ZR_NULL ||
        constantIndex >= function->constantValueLength ||
        outValue == ZR_NULL) {
        return ZR_FALSE;
    }

    constantValue = &function->constantValueList[constantIndex];
    if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(constantValue->type)) {
        return ZR_FALSE;
    }

    *outValue = constantValue->value.nativeObject.nativeUInt64;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_decode_float_binary_operands(const TZrInstruction *instruction,
                                                                 TZrUInt32 *outDestinationSlot,
                                                                 TZrUInt32 *outLeftSlot,
                                                                 TZrUInt32 *outRightSlot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL ||
        outDestinationSlot == ZR_NULL ||
        outLeftSlot == ZR_NULL ||
        outRightSlot == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (!backend_aot_c_scalar_opcode_is_binary_arithmetic(opcode)) {
        return ZR_FALSE;
    }

    *outDestinationSlot = instruction->instruction.operandExtra;
    *outLeftSlot = instruction->instruction.operand.operand1[0];
    *outRightSlot = instruction->instruction.operand.operand1[1];
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_decode_signed_binary_operands(const SZrFunction *function,
                                                                  const TZrInstruction *instruction,
                                                                  TZrUInt32 *outDestinationSlot,
                                                                  TZrUInt32 *outLeftSlot,
                                                                  TZrUInt32 *outRightSlot,
                                                                  TZrBool *outHasRightLiteral,
                                                                  TZrInt64 *outRightLiteral) {
    EZrInstructionCode opcode;
    TZrUInt32 constantIndex;

    if (instruction == ZR_NULL ||
        outDestinationSlot == ZR_NULL ||
        outLeftSlot == ZR_NULL ||
        outRightSlot == ZR_NULL ||
        outHasRightLiteral == ZR_NULL ||
        outRightLiteral == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    *outDestinationSlot = instruction->instruction.operandExtra;
    *outLeftSlot = instruction->instruction.operand.operand1[0];
    *outRightSlot = instruction->instruction.operand.operand1[1];
    *outHasRightLiteral = ZR_FALSE;
    *outRightLiteral = 0;

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
            return ZR_TRUE;

        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
            *outLeftSlot = instruction->instruction.operand.operand0[0];
            *outRightSlot = instruction->instruction.operand.operand0[1];
            return ZR_TRUE;

        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST):
            constantIndex = instruction->instruction.operand.operand1[1];
            break;

        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
            *outLeftSlot = instruction->instruction.operand.operand0[0];
            constantIndex = instruction->instruction.operand.operand1[1];
            break;

        default:
            return ZR_FALSE;
    }

    if (!backend_aot_c_scalar_read_i64_constant(function, constantIndex, outRightLiteral)) {
        return ZR_FALSE;
    }

    *outHasRightLiteral = ZR_TRUE;
    *outRightSlot = UINT32_MAX;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_decode_unsigned_binary_operands(const SZrFunction *function,
                                                                    const TZrInstruction *instruction,
                                                                    TZrUInt32 *outDestinationSlot,
                                                                    TZrUInt32 *outLeftSlot,
                                                                    TZrUInt32 *outRightSlot,
                                                                    TZrBool *outHasRightLiteral,
                                                                    TZrUInt64 *outRightLiteral) {
    EZrInstructionCode opcode;
    TZrUInt32 constantIndex;

    if (instruction == ZR_NULL ||
        outDestinationSlot == ZR_NULL ||
        outLeftSlot == ZR_NULL ||
        outRightSlot == ZR_NULL ||
        outHasRightLiteral == ZR_NULL ||
        outRightLiteral == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    *outDestinationSlot = instruction->instruction.operandExtra;
    *outLeftSlot = instruction->instruction.operand.operand1[0];
    *outRightSlot = instruction->instruction.operand.operand1[1];
    *outHasRightLiteral = ZR_FALSE;
    *outRightLiteral = 0u;

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED):
            return ZR_TRUE;

        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST_PLAIN_DEST):
            constantIndex = instruction->instruction.operand.operand1[1];
            break;

        default:
            return ZR_FALSE;
    }

    if (!backend_aot_c_scalar_read_u64_constant(function, constantIndex, outRightLiteral)) {
        return ZR_FALSE;
    }

    *outHasRightLiteral = ZR_TRUE;
    *outRightSlot = UINT32_MAX;
    return ZR_TRUE;
}

static void backend_aot_write_c_scalar_plain_i64_result(FILE *file, const char *resultExpression) {
    if (file == ZR_NULL || resultExpression == ZR_NULL) {
        return;
    }

    fprintf(file,
            "        if (zr_aot_destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||\n"
            "            zr_aot_destination->isGarbageCollectable) {\n"
            "            ZrCore_Ownership_ReleaseValue(state, zr_aot_destination);\n"
            "        }\n"
            "        zr_aot_destination->type = ZR_VALUE_TYPE_INT64;\n"
            "        zr_aot_destination->value.nativeObject.nativeInt64 = %s;\n"
            "        zr_aot_destination->isGarbageCollectable = ZR_FALSE;\n"
            "        zr_aot_destination->isNative = ZR_TRUE;\n"
            "        zr_aot_destination->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;\n"
            "        zr_aot_destination->ownershipControl = ZR_NULL;\n"
            "        zr_aot_destination->ownershipWeakRef = ZR_NULL;\n",
            resultExpression);
}

static void backend_aot_write_c_scalar_plain_u64_result(FILE *file, const char *resultExpression) {
    if (file == ZR_NULL || resultExpression == ZR_NULL) {
        return;
    }

    fprintf(file,
            "        if (zr_aot_destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||\n"
            "            zr_aot_destination->isGarbageCollectable) {\n"
            "            ZrCore_Ownership_ReleaseValue(state, zr_aot_destination);\n"
            "        }\n"
            "        zr_aot_destination->type = ZR_VALUE_TYPE_UINT64;\n"
            "        zr_aot_destination->value.nativeObject.nativeUInt64 = %s;\n"
            "        zr_aot_destination->isGarbageCollectable = ZR_FALSE;\n"
            "        zr_aot_destination->isNative = ZR_TRUE;\n"
            "        zr_aot_destination->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;\n"
            "        zr_aot_destination->ownershipControl = ZR_NULL;\n"
            "        zr_aot_destination->ownershipWeakRef = ZR_NULL;\n",
            resultExpression);
}

static void backend_aot_write_c_scalar_plain_f64_result(FILE *file, const char *resultExpression) {
    if (file == ZR_NULL || resultExpression == ZR_NULL) {
        return;
    }

    fprintf(file,
            "        if (zr_aot_destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||\n"
            "            zr_aot_destination->isGarbageCollectable) {\n"
            "            ZrCore_Ownership_ReleaseValue(state, zr_aot_destination);\n"
            "        }\n"
            "        zr_aot_destination->type = ZR_VALUE_TYPE_DOUBLE;\n"
            "        zr_aot_destination->value.nativeObject.nativeDouble = %s;\n"
            "        zr_aot_destination->isGarbageCollectable = ZR_FALSE;\n"
            "        zr_aot_destination->isNative = ZR_TRUE;\n"
            "        zr_aot_destination->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;\n"
            "        zr_aot_destination->ownershipControl = ZR_NULL;\n"
            "        zr_aot_destination->ownershipWeakRef = ZR_NULL;\n",
            resultExpression);
}

static void backend_aot_write_c_scalar_i64_binary(FILE *file,
                                                  const SZrAotExecIrFunction *functionIr,
                                                  const SZrAotExecIrInstruction *semIrInstruction,
                                                  const char *operatorText,
                                                  TZrUInt32 destinationSlot,
                                                  TZrUInt32 leftSlot,
                                                  TZrUInt32 rightSlot,
                                                  TZrBool hasRightLiteral,
                                                  TZrInt64 rightLiteral) {
    const char *checkedOperator = operatorText[0] == '+' ? "ZrCore_Integer_Add" :
                                  operatorText[0] == '-' ? "ZrCore_Integer_Subtract" :
                                  operatorText[0] == '*' ? "ZrCore_Integer_Multiply" :
                                  operatorText[0] == '/' ? "ZrCore_Integer_Divide" : "ZrCore_Integer_Modulo";
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot);
    TZrBool useScalarLocals =
            useScalarDestination &&
            backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
            (hasRightLiteral || backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot));
    TZrBool leftLocalWrittenBefore = ZR_FALSE;
    TZrBool rightLocalWrittenBefore = ZR_FALSE;
    TZrBool useWrittenScalarSources = ZR_FALSE;
    TZrBool canSkipValueSlot = ZR_FALSE;

    if (useScalarLocals) {
        leftLocalWrittenBefore =
                backend_aot_c_scalar_locals_i64_written_before(functionIr, leftSlot, semIrInstruction->execInstructionIndex);
        rightLocalWrittenBefore =
                hasRightLiteral ||
                backend_aot_c_scalar_locals_i64_written_before(functionIr, rightSlot, semIrInstruction->execInstructionIndex);
        useWrittenScalarSources = (TZrBool)(leftLocalWrittenBefore && rightLocalWrittenBefore);
        canSkipValueSlot =
                (TZrBool)(useWrittenScalarSources &&
                          backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(
                                  functionIr, destinationSlot, semIrInstruction->execInstructionIndex));
    }

    if (canSkipValueSlot) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_exec_i64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n",
                (unsigned)semIrInstruction->semIrOpcode,
                (unsigned)destinationSlot,
                (unsigned)leftSlot,
                hasRightLiteral ? 0u : (unsigned)rightSlot);
        if (hasRightLiteral) {
            fprintf(file,
                    "        ZR_AOT_ARITH_CHECK('%c', zr_aot_s%u, (TZrInt64)%lld);\n",
                    operatorText[0],
                    (unsigned)leftSlot,
                    (long long)rightLiteral);
            fprintf(file,
                    "        zr_aot_s%u = %s(state, zr_aot_s%u, (TZrInt64)%lld);\n",
                    (unsigned)destinationSlot,
                    checkedOperator,
                    (unsigned)leftSlot,
                    (long long)rightLiteral);
        } else {
            fprintf(file,
                    "        ZR_AOT_ARITH_CHECK('%c', zr_aot_s%u, zr_aot_s%u);\n",
                    operatorText[0],
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
            fprintf(file,
                    "        zr_aot_s%u = %s(state, zr_aot_s%u, zr_aot_s%u);\n",
                    (unsigned)destinationSlot,
                    checkedOperator,
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        }
        fprintf(file, "    }\n");
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_exec_i64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        TZrInt64 zr_aot_s_result;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount",
            (unsigned)semIrInstruction->semIrOpcode,
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            hasRightLiteral ? 0u : (unsigned)rightSlot,
            (unsigned)destinationSlot,
            (unsigned)leftSlot);
    if (!hasRightLiteral) {
        fprintf(file, " ||\n            %u >= frame.generatedFrameSlotCount", (unsigned)rightSlot);
    }
    fprintf(file,
            ") {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot);
    /* A prior scalar result may have skipped its value slot. Check only
     * operands that this instruction actually reloads from the frame. */
    if (!leftLocalWrittenBefore) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(frame.slotBase[%u].value.type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n",
                (unsigned)leftSlot);
    }
    if (!hasRightLiteral && !rightLocalWrittenBefore) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(frame.slotBase[%u].value.type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n",
                (unsigned)rightSlot);
    }
    if (useScalarLocals) {
        if (!leftLocalWrittenBefore) {
            fprintf(file,
                    "        zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;\n",
                    (unsigned)leftSlot,
                    (unsigned)leftSlot);
        }
        if (hasRightLiteral) {
            fprintf(file,
                    "        ZR_AOT_ARITH_CHECK('%c', zr_aot_s%u, (TZrInt64)%lld);\n",
                    operatorText[0],
                    (unsigned)leftSlot,
                    (long long)rightLiteral);
            fprintf(file,
                    "        zr_aot_s%u = %s(state, zr_aot_s%u, (TZrInt64)%lld);\n",
                    (unsigned)destinationSlot,
                    checkedOperator,
                    (unsigned)leftSlot,
                    (long long)rightLiteral);
        } else {
            if (!rightLocalWrittenBefore) {
                fprintf(file,
                        "        zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;\n",
                        (unsigned)rightSlot,
                        (unsigned)rightSlot);
            }
            fprintf(file,
                    "        ZR_AOT_ARITH_CHECK('%c', zr_aot_s%u, zr_aot_s%u);\n",
                    operatorText[0],
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
            fprintf(file,
                    "        zr_aot_s%u = %s(state, zr_aot_s%u, zr_aot_s%u);\n",
                    (unsigned)destinationSlot,
                    checkedOperator,
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        }
        fprintf(file,
                "        zr_aot_s_result = zr_aot_s%u;\n",
                (unsigned)destinationSlot);
    } else {
        fprintf(file,
                "        TZrInt64 zr_aot_s_left;\n"
                "        TZrInt64 zr_aot_s_right;\n"
                "        zr_aot_s_left = frame.slotBase[%u].value.value.nativeObject.nativeInt64;\n",
                (unsigned)leftSlot);
        if (hasRightLiteral) {
            fprintf(file, "        zr_aot_s_right = (TZrInt64)%lld;\n", (long long)rightLiteral);
        } else {
            fprintf(file,
                    "        zr_aot_s_right = frame.slotBase[%u].value.value.nativeObject.nativeInt64;\n",
                    (unsigned)rightSlot);
        }
        fprintf(file, "        ZR_AOT_ARITH_CHECK('%c', zr_aot_s_left, zr_aot_s_right);\n", operatorText[0]);
        fprintf(file,
                "        zr_aot_s_result = %s(state, zr_aot_s_left, zr_aot_s_right);\n",
                checkedOperator);
    }
    if (!useScalarLocals && useScalarDestination) {
        fprintf(file, "        zr_aot_s%u = zr_aot_s_result;\n", (unsigned)destinationSlot);
    }
    backend_aot_write_c_scalar_plain_i64_result(file, "zr_aot_s_result");
    fprintf(file, "    }\n");
}

static void backend_aot_write_c_scalar_u64_binary(FILE *file,
                                                  const SZrAotExecIrFunction *functionIr,
                                                  const SZrAotExecIrInstruction *semIrInstruction,
                                                  const char *operatorText,
                                                  TZrUInt32 destinationSlot,
                                                  TZrUInt32 leftSlot,
                                                   TZrUInt32 rightSlot,
                                                   TZrBool hasRightLiteral,
                                                   TZrUInt64 rightLiteral) {
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot);
    TZrBool useScalarLocals =
            useScalarDestination &&
            backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot) &&
            (hasRightLiteral || backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot));
    TZrBool leftLocalWrittenBefore = ZR_FALSE;
    TZrBool rightLocalWrittenBefore = ZR_FALSE;
    TZrBool useWrittenScalarSources = ZR_FALSE;
    TZrBool canSkipValueSlot = ZR_FALSE;

    if (useScalarLocals) {
        leftLocalWrittenBefore =
                backend_aot_c_scalar_locals_u64_written_before(functionIr, leftSlot, semIrInstruction->execInstructionIndex);
        rightLocalWrittenBefore =
                hasRightLiteral ||
                backend_aot_c_scalar_locals_u64_written_before(functionIr, rightSlot, semIrInstruction->execInstructionIndex);
        useWrittenScalarSources = (TZrBool)(leftLocalWrittenBefore && rightLocalWrittenBefore);
        canSkipValueSlot =
                (TZrBool)(useWrittenScalarSources &&
                          backend_aot_c_scalar_locals_u64_result_can_skip_value_slot(
                                  functionIr, destinationSlot, semIrInstruction->execInstructionIndex));
    }

    if (canSkipValueSlot) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_exec_u64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n",
                (unsigned)semIrInstruction->semIrOpcode,
                (unsigned)destinationSlot,
                (unsigned)leftSlot,
                hasRightLiteral ? 0u : (unsigned)rightSlot);
        if (hasRightLiteral) {
            if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_DIV ||
                semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
                fprintf(file,
                        "        if ((TZrUInt64)%llu == 0u) {\n"
                        "            ZR_AOT_ARITH_FAULT(%s);\n"
                        "        }\n",
                        (unsigned long long)rightLiteral,
                        semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD ? "ZR_AOT_ARITHMETIC_MODULO_ZERO"
                                                                             : "ZR_AOT_ARITHMETIC_DIVIDE_ZERO");
            }
            fprintf(file,
                    "        zr_aot_u%u = zr_aot_u%u %s (TZrUInt64)%llu;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned long long)rightLiteral);
        } else {
            if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_DIV ||
                semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
                fprintf(file,
                        "        if (zr_aot_u%u == 0u) {\n"
                        "            ZR_AOT_ARITH_FAULT(%s);\n"
                        "        }\n",
                        (unsigned)rightSlot,
                        semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD ? "ZR_AOT_ARITHMETIC_MODULO_ZERO"
                                                                             : "ZR_AOT_ARITHMETIC_DIVIDE_ZERO");
            }
            fprintf(file,
                    "        zr_aot_u%u = zr_aot_u%u %s zr_aot_u%u;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned)rightSlot);
        }
        fprintf(file, "    }\n");
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_exec_u64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        TZrUInt64 zr_aot_u_result;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount",
            (unsigned)semIrInstruction->semIrOpcode,
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            hasRightLiteral ? 0u : (unsigned)rightSlot,
            (unsigned)destinationSlot,
            (unsigned)leftSlot);
    if (!hasRightLiteral) {
        fprintf(file, " ||\n            %u >= frame.generatedFrameSlotCount", (unsigned)rightSlot);
    }
    fprintf(file,
            ") {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot);
    if (!useScalarLocals) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(frame.slotBase[%u].value.type)",
                (unsigned)leftSlot);
        if (!hasRightLiteral) {
            fprintf(file,
                    " ||\n"
                    "            !ZR_VALUE_IS_TYPE_UNSIGNED_INT(frame.slotBase[%u].value.type)",
                    (unsigned)rightSlot);
        }
        fprintf(file,
                ") {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n");
    } else {
        if (!leftLocalWrittenBefore) {
            fprintf(file,
                    "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(frame.slotBase[%u].value.type)) {\n"
                    "            ZR_AOT_C_FAIL();\n"
                    "        }\n",
                    (unsigned)leftSlot);
        }
        if (!rightLocalWrittenBefore) {
            fprintf(file,
                    "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(frame.slotBase[%u].value.type)) {\n"
                    "            ZR_AOT_C_FAIL();\n"
                    "        }\n",
                    (unsigned)rightSlot);
        }
    }
    if (useScalarLocals) {
        if (!leftLocalWrittenBefore) {
            fprintf(file,
                    "        zr_aot_u%u = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;\n",
                    (unsigned)leftSlot,
                    (unsigned)leftSlot);
        }
        if (hasRightLiteral) {
            if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_DIV ||
                semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
                fprintf(file,
                        "        if ((TZrUInt64)%llu == 0u) {\n"
                        "            ZR_AOT_ARITH_FAULT(%s);\n"
                        "        }\n",
                        (unsigned long long)rightLiteral,
                        semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD ? "ZR_AOT_ARITHMETIC_MODULO_ZERO"
                                                                             : "ZR_AOT_ARITHMETIC_DIVIDE_ZERO");
            }
            fprintf(file,
                    "        zr_aot_u%u = zr_aot_u%u %s (TZrUInt64)%llu;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned long long)rightLiteral);
        } else {
            if (!rightLocalWrittenBefore) {
                fprintf(file,
                        "        zr_aot_u%u = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;\n",
                        (unsigned)rightSlot,
                        (unsigned)rightSlot);
            }
            if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_DIV ||
                semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
                fprintf(file,
                        "        if (zr_aot_u%u == 0u) {\n"
                        "            ZR_AOT_ARITH_FAULT(%s);\n"
                        "        }\n",
                        (unsigned)rightSlot,
                        semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD ? "ZR_AOT_ARITHMETIC_MODULO_ZERO"
                                                                             : "ZR_AOT_ARITHMETIC_DIVIDE_ZERO");
            }
            fprintf(file,
                    "        zr_aot_u%u = zr_aot_u%u %s zr_aot_u%u;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned)rightSlot);
        }
        fprintf(file,
                "        zr_aot_u_result = zr_aot_u%u;\n",
                (unsigned)destinationSlot);
    } else {
        fprintf(file,
                "        TZrUInt64 zr_aot_u_left;\n"
                "        TZrUInt64 zr_aot_u_right;\n"
                "        zr_aot_u_left = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;\n",
                (unsigned)leftSlot);
        if (hasRightLiteral) {
            fprintf(file, "        zr_aot_u_right = (TZrUInt64)%llu;\n", (unsigned long long)rightLiteral);
        } else {
            fprintf(file,
                    "        zr_aot_u_right = frame.slotBase[%u].value.value.nativeObject.nativeUInt64;\n",
                    (unsigned)rightSlot);
        }
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_DIV ||
            semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        if (zr_aot_u_right == 0u) {\n"
                    "            ZR_AOT_ARITH_FAULT(%s);\n"
                    "        }\n",
                    semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD ? "ZR_AOT_ARITHMETIC_MODULO_ZERO"
                                                                         : "ZR_AOT_ARITHMETIC_DIVIDE_ZERO");
        }
        fprintf(file,
                "        zr_aot_u_result = zr_aot_u_left %s zr_aot_u_right;\n",
                operatorText);
    }
    if (!useScalarLocals && useScalarDestination) {
        fprintf(file, "        zr_aot_u%u = zr_aot_u_result;\n", (unsigned)destinationSlot);
    }
    backend_aot_write_c_scalar_plain_u64_result(file, "zr_aot_u_result");
    fprintf(file, "    }\n");
}

static void backend_aot_write_c_scalar_f64_binary(FILE *file,
                                                  const SZrAotExecIrFunction *functionIr,
                                                  const SZrAotExecIrInstruction *semIrInstruction,
                                                  const char *operatorText,
                                                  TZrUInt32 destinationSlot,
                                                  TZrUInt32 leftSlot,
                                                  TZrUInt32 rightSlot) {
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot);
    TZrBool useScalarLocals =
            useScalarDestination &&
            backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot) &&
            backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot);
    TZrBool leftLocalWrittenBefore = ZR_FALSE;
    TZrBool rightLocalWrittenBefore = ZR_FALSE;
    TZrBool useWrittenScalarSources = ZR_FALSE;
    TZrBool canSkipValueSlot = ZR_FALSE;

    if (useScalarLocals) {
        leftLocalWrittenBefore =
                backend_aot_c_scalar_locals_f64_written_before(functionIr, leftSlot, semIrInstruction->execInstructionIndex);
        rightLocalWrittenBefore =
                backend_aot_c_scalar_locals_f64_written_before(functionIr, rightSlot, semIrInstruction->execInstructionIndex);
        useWrittenScalarSources = (TZrBool)(leftLocalWrittenBefore && rightLocalWrittenBefore);
        canSkipValueSlot =
                (TZrBool)(useWrittenScalarSources &&
                          backend_aot_c_scalar_locals_f64_result_can_skip_value_slot(
                                  functionIr, destinationSlot, semIrInstruction->execInstructionIndex));
    }

    if (canSkipValueSlot) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_exec_f64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n",
                (unsigned)semIrInstruction->semIrOpcode,
                (unsigned)destinationSlot,
                (unsigned)leftSlot,
                (unsigned)rightSlot);
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        if (zr_aot_f%u == 0.0) {\n"
                    "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO);\n"
                    "        }\n",
                    (unsigned)rightSlot);
        }
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        zr_aot_f%u = fmod(zr_aot_f%u, zr_aot_f%u);\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        } else {
            fprintf(file,
                    "        zr_aot_f%u = zr_aot_f%u %s zr_aot_f%u;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned)rightSlot);
        }
        fprintf(file, "    }\n");
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_exec_f64_binary semirOpcode=%u dstSlot=%u leftSlot=%u rightSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        TZrFloat64 zr_aot_f_result;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n",
            (unsigned)semIrInstruction->semIrOpcode,
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            (unsigned)destinationSlot);
    if (!useScalarLocals) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_FLOAT(frame.slotBase[%u].value.type) ||\n"
                "            !ZR_VALUE_IS_TYPE_FLOAT(frame.slotBase[%u].value.type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n",
                (unsigned)leftSlot,
                (unsigned)rightSlot);
    } else {
        if (!leftLocalWrittenBefore) {
            fprintf(file,
                    "        if (!ZR_VALUE_IS_TYPE_FLOAT(frame.slotBase[%u].value.type)) {\n"
                    "            ZR_AOT_C_FAIL();\n"
                    "        }\n",
                    (unsigned)leftSlot);
        }
        if (!rightLocalWrittenBefore) {
            fprintf(file,
                    "        if (!ZR_VALUE_IS_TYPE_FLOAT(frame.slotBase[%u].value.type)) {\n"
                    "            ZR_AOT_C_FAIL();\n"
                    "        }\n",
                    (unsigned)rightSlot);
        }
    }
    if (useScalarLocals) {
        if (!leftLocalWrittenBefore) {
            fprintf(file,
                    "        zr_aot_f%u = frame.slotBase[%u].value.value.nativeObject.nativeDouble;\n",
                    (unsigned)leftSlot,
                    (unsigned)leftSlot);
        }
        if (!rightLocalWrittenBefore) {
            fprintf(file,
                    "        zr_aot_f%u = frame.slotBase[%u].value.value.nativeObject.nativeDouble;\n",
                    (unsigned)rightSlot,
                    (unsigned)rightSlot);
        }
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        if (zr_aot_f%u == 0.0) {\n"
                    "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO);\n"
                    "        }\n",
                    (unsigned)rightSlot);
        }
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        zr_aot_f%u = fmod(zr_aot_f%u, zr_aot_f%u);\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        } else {
            fprintf(file,
                    "        zr_aot_f%u = zr_aot_f%u %s zr_aot_f%u;\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    operatorText,
                    (unsigned)rightSlot);
        }
        fprintf(file,
                "        zr_aot_f_result = zr_aot_f%u;\n",
                (unsigned)destinationSlot);
    } else {
        fprintf(file,
                "        TZrFloat64 zr_aot_f_left;\n"
                "        TZrFloat64 zr_aot_f_right;\n"
                "        zr_aot_f_left = frame.slotBase[%u].value.value.nativeObject.nativeDouble;\n"
                "        zr_aot_f_right = frame.slotBase[%u].value.value.nativeObject.nativeDouble;\n",
                (unsigned)leftSlot,
                (unsigned)rightSlot);
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        if (zr_aot_f_right == 0.0) {\n"
                    "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO);\n"
                    "        }\n");
        }
        if (semIrInstruction->semIrOpcode == ZR_SEMIR_OPCODE_MOD) {
            fprintf(file,
                    "        zr_aot_f_result = fmod(zr_aot_f_left, zr_aot_f_right);\n");
        } else {
            fprintf(file,
                    "        zr_aot_f_result = zr_aot_f_left %s zr_aot_f_right;\n",
                    operatorText);
        }
    }
    if (!useScalarLocals && useScalarDestination) {
        fprintf(file, "        zr_aot_f%u = zr_aot_f_result;\n", (unsigned)destinationSlot);
    }
    backend_aot_write_c_scalar_plain_f64_result(file, "zr_aot_f_result");
    fprintf(file, "    }\n");
}

#define FUSED_NO_SLOT UINT32_MAX

/* A fused instruction stands for a load and an operation, and later instructions may read what it loaded. */
typedef struct SZrAotCFusedSigned {
    TZrUInt32 sources[2];
    TZrUInt32 stackCopySlot; /* receives sources[0] */
    TZrUInt32 constantSlot;
    TZrUInt32 constantIndex;
} SZrAotCFusedSigned;

static TZrBool backend_aot_c_decode_fused_signed(const TZrInstruction *instruction, SZrAotCFusedSigned *outFused) {
    const TZrUInt8 *slots = instruction->instruction.operand.operand0;

    outFused->sources[0] = slots[0];
    outFused->sources[1] = FUSED_NO_SLOT;
    outFused->stackCopySlot = FUSED_NO_SLOT;
    outFused->constantSlot = FUSED_NO_SLOT;
    outFused->constantIndex = instruction->instruction.operand.operand1[1];
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
            outFused->constantSlot = slots[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
            outFused->stackCopySlot = slots[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
            outFused->stackCopySlot = slots[1];
            outFused->constantSlot = slots[2];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
            outFused->sources[1] = slots[1];
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

void backend_aot_write_c_fused_signed_sources(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const TZrInstruction *instruction,
                                              TZrUInt32 instructionIndex) {
    SZrAotCFusedSigned fused;

    if (!backend_aot_c_decode_fused_signed(instruction, &fused)) {
        return;
    }
    for (TZrUInt32 index = 0u; index < 2u; index++) {
        TZrUInt32 slot = fused.sources[index];
        if (slot != FUSED_NO_SLOT && backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
            backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex)) {
            fprintf(file,
                    "    /* zr_aot_fused_source_slot */\n"
                    "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, nativeInt64, zr_aot_s%u, ZR_VALUE_TYPE_INT64);\n",
                    (unsigned)slot, (unsigned)slot);
        }
    }
}

void backend_aot_write_c_fused_signed_results(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const TZrInstruction *instruction) {
    SZrAotCFusedSigned fused;
    TZrUInt32 slots[3];

    if (!backend_aot_c_decode_fused_signed(instruction, &fused)) {
        return;
    }
    slots[0] = fused.stackCopySlot;
    slots[1] = fused.constantSlot;
    slots[2] = instruction->instruction.operandExtra;
    for (TZrUInt32 index = 0u; index < 3u; index++) {
        if (slots[index] != FUSED_NO_SLOT && backend_aot_c_scalar_locals_has_i64_slot(functionIr, slots[index])) {
            fprintf(file,
                    "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_SyncSignedIntLocal(state, &frame, %u, &zr_aot_s%u));\n",
                    (unsigned)slots[index], (unsigned)slots[index]);
        }
    }
}

/* The scalar form computes from C locals, so it stores the loaded operands separately. */
static void backend_aot_write_c_scalar_fused_loads(FILE *file,
                                                   const SZrAotExecIrFunction *functionIr,
                                                   const TZrInstruction *instruction,
                                                   TZrUInt32 instructionIndex) {
    SZrAotCFusedSigned fused;
    TZrInt64 literal;

    if (!backend_aot_c_decode_fused_signed(instruction, &fused)) {
        return;
    }
    if (fused.stackCopySlot != FUSED_NO_SLOT) {
        backend_aot_write_c_fused_signed_sources(file, functionIr, instruction, instructionIndex);
        fprintf(file, "    /* zr_aot_fused_stack_slot */\n    frame.slotBase[%u].value = frame.slotBase[%u].value;\n",
                (unsigned)fused.stackCopySlot, (unsigned)fused.sources[0]);
        if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, fused.stackCopySlot)) {
            fprintf(file, "    zr_aot_s%u = frame.slotBase[%u].value.value.nativeObject.nativeInt64;\n",
                    (unsigned)fused.stackCopySlot, (unsigned)fused.stackCopySlot);
        }
    }
    if (fused.constantSlot != FUSED_NO_SLOT &&
        backend_aot_c_scalar_read_i64_constant(functionIr->function, fused.constantIndex, &literal)) {
        fprintf(file,
                "    /* zr_aot_fused_constant_slot */\n"
                "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, nativeInt64, (TZrInt64)%lld, ZR_VALUE_TYPE_INT64);\n",
                (unsigned)fused.constantSlot, (long long)literal);
        if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, fused.constantSlot)) {
            fprintf(file, "    zr_aot_s%u = (TZrInt64)%lld;\n", (unsigned)fused.constantSlot, (long long)literal);
        }
    }
}

TZrBool backend_aot_try_write_c_scalar_binary(FILE *file,
                                              const SZrAotExecIrFunction *functionIr,
                                              const SZrAotExecIrInstruction *semIrInstruction,
                                              const TZrInstruction *execInstruction,
                                              EZrStaticCType staticCType) {
    const SZrFunction *function;
    const char *operatorText;
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;
    TZrBool hasRightLiteral;
    TZrInt64 rightLiteral;
    TZrUInt64 unsignedRightLiteral;

    if (file == ZR_NULL || functionIr == ZR_NULL || execInstruction == ZR_NULL || semIrInstruction == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    operatorText = backend_aot_c_scalar_i64_operator(semIrInstruction->semIrOpcode);
    if (operatorText != ZR_NULL &&
        staticCType == ZR_STATIC_C_TYPE_I64 &&
        backend_aot_c_scalar_decode_signed_binary_operands(function,
                                                           execInstruction,
                                                           &destinationSlot,
                                                           &leftSlot,
                                                           &rightSlot,
                                                           &hasRightLiteral,
                                                           &rightLiteral)) {
        backend_aot_write_c_scalar_fused_loads(file, functionIr, execInstruction, semIrInstruction->execInstructionIndex);
        backend_aot_write_c_scalar_i64_binary(file,
                                              functionIr,
                                              semIrInstruction,
                                              operatorText,
                                              destinationSlot,
                                              leftSlot,
                                              rightSlot,
                                              hasRightLiteral,
                                              rightLiteral);
        return ZR_TRUE;
    }

    operatorText = backend_aot_c_scalar_u64_operator(semIrInstruction->semIrOpcode);
    if (operatorText != ZR_NULL &&
        staticCType == ZR_STATIC_C_TYPE_U64 &&
        backend_aot_c_scalar_decode_unsigned_binary_operands(function,
                                                             execInstruction,
                                                             &destinationSlot,
                                                             &leftSlot,
                                                             &rightSlot,
                                                             &hasRightLiteral,
                                                             &unsignedRightLiteral)) {
        backend_aot_write_c_scalar_u64_binary(file,
                                              functionIr,
                                              semIrInstruction,
                                              operatorText,
                                              destinationSlot,
                                              leftSlot,
                                              rightSlot,
                                              hasRightLiteral,
                                              unsignedRightLiteral);
        return ZR_TRUE;
    }

    operatorText = backend_aot_c_scalar_f64_operator(semIrInstruction->semIrOpcode);
    if (operatorText != ZR_NULL &&
        staticCType == ZR_STATIC_C_TYPE_F64 &&
        backend_aot_c_scalar_decode_float_binary_operands(execInstruction,
                                                          &destinationSlot,
                                                          &leftSlot,
                                                          &rightSlot)) {
        backend_aot_write_c_scalar_f64_binary(file,
                                              functionIr,
                                              semIrInstruction,
                                              operatorText,
                                              destinationSlot,
                                              leftSlot,
                                              rightSlot);
        return ZR_TRUE;
    }

    return ZR_FALSE;
}
