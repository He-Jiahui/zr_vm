#include "backend_aot/backend_aot_c_emitter.h"
#include "backend_aot/backend_aot_c_scalar_locals.h"

/* 常量版 opcode 从函数常量池读取数值，再生成独立于运行时常量池的 C 字面量。 */
static TZrBool backend_aot_c_format_signed_integer_literal(char *buffer,
                                                           TZrSize bufferSize,
                                                           const SZrTypeValue *constantValue) {
    if (buffer == ZR_NULL || bufferSize == 0 || constantValue == ZR_NULL ||
        !ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type)) {
        return ZR_FALSE;
    }

    snprintf(buffer,
             (size_t)bufferSize,
             "(TZrInt64)%lld",
             (long long)constantValue->value.nativeObject.nativeInt64);
    return ZR_TRUE;
}

static TZrBool backend_aot_c_format_unsigned_integer_literal(char *buffer,
                                                             TZrSize bufferSize,
                                                             const SZrTypeValue *constantValue) {
    if (buffer == ZR_NULL || bufferSize == 0 || constantValue == ZR_NULL ||
        !ZR_VALUE_IS_TYPE_UNSIGNED_INT(constantValue->type)) {
        return ZR_FALSE;
    }

    snprintf(buffer,
             (size_t)bufferSize,
             "(TZrUInt64)%llu",
             (unsigned long long)constantValue->value.nativeObject.nativeUInt64);
    return ZR_TRUE;
}

/* 常量类型与 quickening 预期失配时生成运行时失败，不把错误类型读作整数。 */
static void backend_aot_write_c_direct_typed_arithmetic_const_fail(FILE *file) {
    if (file == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        ZrCore_Debug_RunError(state, \"unsupported typed arithmetic constant\");\n"
            "        ZR_AOT_C_FAIL();\n"
            "    }\n");
}

/* 表示哪些直写算术需要保持解释器可观察的零除数错误。 */
typedef enum EZrAotTypedArithmeticZeroGuard {
    ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE = 0,
    ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE,
    ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO
} EZrAotTypedArithmeticZeroGuard;

static void backend_aot_write_c_direct_integer_zero_guard(FILE *file,
                                                          const char *rightValueText,
                                                          EZrAotTypedArithmeticZeroGuard zeroGuard) {
    if (file == ZR_NULL || rightValueText == ZR_NULL ||
        zeroGuard == ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE) {
        return;
    }

    if (zeroGuard == ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE) {
        fprintf(file,
                "        if (ZR_UNLIKELY(%s == 0)) {\n"
                "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_DIVIDE_ZERO);\n"
                "        }\n",
                rightValueText);
    } else if (zeroGuard == ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO) {
        fprintf(file,
                "        if (ZR_UNLIKELY(%s == 0)) {\n"
                "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO);\n"
                "        }\n",
                rightValueText);
    }
}

void backend_aot_write_c_signed_fault_check(FILE *file,
                                            const char *expressionText,
                                            const char *leftText,
                                            const char *rightText) {
    static const struct {
        const char *prefix;
        char operation;
    } checks[] = {{"ZrCore_Integer_Add(", '+'},      {"ZrCore_Integer_Subtract(", '-'},
                  {"ZrCore_Integer_Multiply(", '*'}, {"ZrCore_Integer_Divide(", '/'},
                  {"ZrCore_Integer_Negate(", 'n'}};
    TZrSize index;

    for (index = 0u; index < sizeof(checks) / sizeof(checks[0]); index++) {
        if (strncmp(expressionText, checks[index].prefix, strlen(checks[index].prefix)) == 0) {
            fprintf(file, "        ZR_AOT_ARITH_CHECK('%c', %s, %s);\n", checks[index].operation, leftText, rightText);
            return;
        }
    }
}

/* A mixed expression may have one unmaterialized scalar and one frame operand. */
static void backend_aot_write_c_signed_operand(FILE *file, const SZrAotExecIrFunction *functionIr,
        const char *side, TZrUInt32 slot, TZrUInt32 instructionIndex) {
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex)) {
        fprintf(file, "        TZrInt64 zr_aot_%s_scalar = zr_aot_s%u;\n", side, (unsigned)slot);
    } else {
        fprintf(file,
                "        const SZrTypeValue *zr_aot_%s = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
                "        if (zr_aot_%s == ZR_NULL || !ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_%s->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n"
                "        TZrInt64 zr_aot_%s_scalar = zr_aot_%s->value.nativeObject.nativeInt64;\n",
                side, (unsigned)slot, side, side, side, side);
    }
}

static TZrBool backend_aot_c_direct_signed_binary_can_use_scalar_operands(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 leftSlot,
        TZrUInt32 rightSlot,
        TZrUInt32 execInstructionIndex) {
    return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot) &&
                     backend_aot_c_scalar_locals_i64_written_before(functionIr, leftSlot, execInstructionIndex) &&
                     backend_aot_c_scalar_locals_i64_written_before(functionIr, rightSlot, execInstructionIndex));
}

/* 有符号算术对可省略值槽的 ExecIR 使用标量局部值，其余路径回写现役 VM 栈；
 * 两条路径均保留运行时零除数检查，只有可观察的目的值槽才需物化。 */
/* Signed add/subtract/multiply expressions call the shared checked helpers. */
static void backend_aot_write_c_direct_signed_binary(FILE *file,
                                                     const SZrAotExecIrFunction *functionIr,
                                                     const char *expressionText,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 leftSlot,
                                                     TZrUInt32 rightSlot,
                                                     TZrUInt32 execInstructionIndex,
                                                     EZrAotTypedArithmeticZeroGuard zeroGuard) {
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot);
    TZrBool useScalarOperands =
            backend_aot_c_direct_signed_binary_can_use_scalar_operands(functionIr,
                                                                       leftSlot,
                                                                       rightSlot,
                                                                       execInstructionIndex);
    TZrBool canSkipValueSlot =
            (TZrBool)(useScalarDestination &&
                      useScalarOperands &&
                      backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(
                              functionIr, destinationSlot, execInstructionIndex));

    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    if (useScalarOperands) {
        if (canSkipValueSlot) {
            fprintf(file,
                    "    {\n"
                    "        /* zr_aot_arith_exec_signed_scalar_operands */\n"
                    "        TZrInt64 zr_aot_left_scalar = zr_aot_s%u;\n"
                    "        TZrInt64 zr_aot_right_scalar = zr_aot_s%u;\n"
                    "        TZrInt64 zr_aot_result;\n",
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        } else {
            fprintf(file,
                    "    {\n"
                    "        /* zr_aot_arith_exec_signed_scalar_operands */\n"
                    "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
                    "        TZrInt64 zr_aot_left_scalar = zr_aot_s%u;\n"
                    "        TZrInt64 zr_aot_right_scalar = zr_aot_s%u;\n"
                    "        TZrInt64 zr_aot_result;\n"
                    "        if (zr_aot_destination == ZR_NULL) {\n"
                    "            ZR_AOT_C_FAIL();\n"
                    "        }\n",
                    (unsigned)destinationSlot,
                    (unsigned)leftSlot,
                    (unsigned)rightSlot);
        }
        backend_aot_write_c_direct_integer_zero_guard(file, "zr_aot_right_scalar", zeroGuard);
        backend_aot_write_c_signed_fault_check(file, expressionText, "zr_aot_left_scalar", "zr_aot_right_scalar");
        fprintf(file,
                "        zr_aot_result = %s;\n",
                expressionText);
        if (useScalarDestination) {
            fprintf(file,
                    "        zr_aot_s%u = zr_aot_result;\n",
                    (unsigned)destinationSlot);
        }
        if (!canSkipValueSlot) {
            fprintf(file,
                    "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
                    "                          nativeInt64,\n"
                    "                          zr_aot_result,\n"
                    "                          ZR_VALUE_TYPE_INT64);\n");
        }
        fprintf(file, "    }\n");
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_signed */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrInt64 zr_aot_result;\n"
            "        if (zr_aot_destination == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n",
            (unsigned)destinationSlot);
    backend_aot_write_c_signed_operand(file, functionIr, "left", leftSlot, execInstructionIndex);
    backend_aot_write_c_signed_operand(file, functionIr, "right", rightSlot, execInstructionIndex);
    backend_aot_write_c_direct_integer_zero_guard(file, "zr_aot_right_scalar", zeroGuard);
    backend_aot_write_c_signed_fault_check(file, expressionText, "zr_aot_left_scalar", "zr_aot_right_scalar");
    fprintf(file,
            "        zr_aot_result = %s;\n",
            expressionText);
    if (useScalarDestination) {
        fprintf(file,
                "        zr_aot_s%u = zr_aot_result;\n",
                (unsigned)destinationSlot);
    }
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeInt64,\n"
            "                          zr_aot_result,\n"
            "                          ZR_VALUE_TYPE_INT64);\n"
            "    }\n");
}

/* 常量算术可复用已初始化的左标量值，但当前结果仍写回目的值槽，供后续非标量路径读取。 */
/* Constant arithmetic uses the same checked helpers as slot operands. */
static void backend_aot_write_c_direct_signed_const_binary(FILE *file,
                                                           const SZrAotExecIrFunction *functionIr,
                                                           const SZrFunction *function,
                                                           const char *expressionText,
                                                           TZrUInt32 destinationSlot,
                                                           TZrUInt32 leftSlot,
                                                           TZrUInt32 constantIndex,
                                                           TZrUInt32 execInstructionIndex,
                                                           EZrAotTypedArithmeticZeroGuard zeroGuard) {
    const SZrTypeValue *constantValue;
    TZrBool useScalarLeft;
    TZrBool useScalarDestination;
    char rightLiteral[64];

    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    constantValue = backend_aot_c_get_constant_value(function, (TZrInt32)constantIndex);
    if (!backend_aot_c_format_signed_integer_literal(rightLiteral, (TZrSize)sizeof(rightLiteral), constantValue)) {
        backend_aot_write_c_direct_typed_arithmetic_const_fail(file);
        return;
    }

    useScalarLeft = (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
                              backend_aot_c_scalar_locals_i64_written_before(
                                      functionIr, leftSlot, execInstructionIndex));
    useScalarDestination = backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot);

    if (useScalarLeft) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_arith_exec_signed_const */\n"
                "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
                "        TZrInt64 zr_aot_left_scalar;\n"
                "        TZrInt64 zr_aot_right_literal = %s;\n"
                "        TZrInt64 zr_aot_result;\n"
                "        if (zr_aot_destination == ZR_NULL) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n"
                "        zr_aot_left_scalar = zr_aot_s%u;\n",
                (unsigned)destinationSlot,
                rightLiteral,
                (unsigned)leftSlot);
    } else {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_arith_exec_signed_const */\n"
                "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
                "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
                "        TZrInt64 zr_aot_left_scalar;\n"
                "        TZrInt64 zr_aot_right_literal = %s;\n"
                "        TZrInt64 zr_aot_result;\n"
                "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n"
                "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_left->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n"
                "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeInt64;\n",
                (unsigned)destinationSlot,
                (unsigned)leftSlot,
                rightLiteral);
    }
    backend_aot_write_c_direct_integer_zero_guard(file, "zr_aot_right_literal", zeroGuard);
    backend_aot_write_c_signed_fault_check(file, expressionText, "zr_aot_left_scalar", "zr_aot_right_literal");
    fprintf(file,
            "        zr_aot_result = %s;\n",
            expressionText);
    if (useScalarDestination) {
        fprintf(file,
                "        zr_aot_s%u = zr_aot_result;\n",
                (unsigned)destinationSlot);
    }
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeInt64,\n"
            "                          zr_aot_result,\n"
            "                          ZR_VALUE_TYPE_INT64);\n"
            "    }\n");
}

/* unsigned opcode 独立检查实际类型，避免把有符号栈值按 uint64 字段解释。 */
static void backend_aot_write_c_direct_unsigned_binary(FILE *file,
                                                       const char *expressionText,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 leftSlot,
                                                       TZrUInt32 rightSlot,
                                                       EZrAotTypedArithmeticZeroGuard zeroGuard) {
    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_unsigned */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrUInt64 zr_aot_left_scalar;\n"
            "        TZrUInt64 zr_aot_right_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeUInt64;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeUInt64;\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot);
    backend_aot_write_c_direct_integer_zero_guard(file, "zr_aot_right_scalar", zeroGuard);
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeUInt64,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_UINT64);\n"
            "    }\n",
            expressionText);
}

static void backend_aot_write_c_direct_unsigned_const_binary(FILE *file,
                                                             const SZrFunction *function,
                                                             const char *expressionText,
                                                             TZrUInt32 destinationSlot,
                                                             TZrUInt32 leftSlot,
                                                             TZrUInt32 constantIndex,
                                                             EZrAotTypedArithmeticZeroGuard zeroGuard) {
    const SZrTypeValue *constantValue;
    char rightLiteral[64];

    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    constantValue = backend_aot_c_get_constant_value(function, (TZrInt32)constantIndex);
    if (!backend_aot_c_format_unsigned_integer_literal(rightLiteral, (TZrSize)sizeof(rightLiteral), constantValue)) {
        backend_aot_write_c_direct_typed_arithmetic_const_fail(file);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_unsigned_const */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrUInt64 zr_aot_left_scalar;\n"
            "        TZrUInt64 zr_aot_right_literal = %s;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_left->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeUInt64;\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            rightLiteral);
    backend_aot_write_c_direct_integer_zero_guard(file, "zr_aot_right_literal", zeroGuard);
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeUInt64,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_UINT64);\n"
            "    }\n",
            expressionText);
}

/* 浮点基础算术写回 double 栈值；MOD_FLOAT 的零除数处理在专用文件中。 */
static void backend_aot_write_c_direct_float_binary(FILE *file,
                                                    const char *expressionText,
                                                    TZrUInt32 destinationSlot,
                                                    TZrUInt32 leftSlot,
                                                    TZrUInt32 rightSlot,
                                                    TZrBool checkDivideByZero) {
    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_float */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrFloat64 zr_aot_left_scalar;\n"
            "        TZrFloat64 zr_aot_right_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_FLOAT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_FLOAT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeDouble;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeDouble;\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot);
    /* Floating division follows IEEE infinity/NaN semantics. */
    ZR_UNUSED_PARAMETER(checkDivideByZero);
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeDouble,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_DOUBLE);\n"
            "    }\n",
            expressionText);
}

static void backend_aot_write_c_direct_signed_unary(FILE *file,
                                                    const SZrAotExecIrFunction *functionIr,
                                                    const char *expressionText,
                                                    TZrUInt32 destinationSlot,
                                                    TZrUInt32 sourceSlot) {
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot);

    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_signed_unary */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_source = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrInt64 zr_aot_source_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_source == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_source->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_source_scalar = zr_aot_source->value.nativeObject.nativeInt64;\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot);
    backend_aot_write_c_signed_fault_check(file, expressionText, "zr_aot_source_scalar", "0");
    fprintf(file,
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeInt64,\n"
            "                          %s,\n"
            "                          zr_aot_source->type);\n",
            expressionText);
    if (useScalarDestination) {
        fprintf(file,
                "        zr_aot_s%u = %s;\n",
                (unsigned)destinationSlot,
                expressionText);
    }
    fprintf(file,
            "    }\n");
}

static void backend_aot_write_c_direct_float_unary(FILE *file,
                                                   const SZrAotExecIrFunction *functionIr,
                                                   const char *expressionText,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 sourceSlot) {
    TZrBool useScalarDestination = backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot);

    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_float_unary */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_source = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrFloat64 zr_aot_source_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_source == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_FLOAT(zr_aot_source->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_source_scalar = zr_aot_source->value.nativeObject.nativeDouble;\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeDouble,\n"
            "                          %s,\n"
            "                          zr_aot_source->type);\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            expressionText);
    if (useScalarDestination) {
        fprintf(file,
                "        zr_aot_f%u = %s;\n",
                (unsigned)destinationSlot,
                expressionText);
    }
    fprintf(file,
            "    }\n");
}

/* 数值比较按 signed、unsigned、float 分开提取操作数，统一产出 bool 标签。 */
static void backend_aot_write_c_direct_signed_comparison(FILE *file,
                                                         const char *expressionText,
                                                         TZrUInt32 destinationSlot,
                                                         TZrUInt32 leftSlot,
                                                         TZrUInt32 rightSlot) {
    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_compare_exec_signed */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrInt64 zr_aot_left_scalar;\n"
            "        TZrInt64 zr_aot_right_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeInt64;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeInt64;\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeBool,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_BOOL);\n"
            "    }\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            expressionText);
}

static void backend_aot_write_c_direct_unsigned_comparison(FILE *file,
                                                           const char *expressionText,
                                                           TZrUInt32 destinationSlot,
                                                           TZrUInt32 leftSlot,
                                                           TZrUInt32 rightSlot) {
    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_compare_exec_unsigned */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrUInt64 zr_aot_left_scalar;\n"
            "        TZrUInt64 zr_aot_right_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeUInt64;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeUInt64;\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeBool,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_BOOL);\n"
            "    }\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            expressionText);
}

static void backend_aot_write_c_direct_float_comparison(FILE *file,
                                                        const char *expressionText,
                                                        TZrUInt32 destinationSlot,
                                                        TZrUInt32 leftSlot,
                                                        TZrUInt32 rightSlot) {
    if (file == ZR_NULL || expressionText == ZR_NULL) {
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_compare_exec_float */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrFloat64 zr_aot_left_scalar;\n"
            "        TZrFloat64 zr_aot_right_scalar;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_FLOAT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_FLOAT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeDouble;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeDouble;\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeBool,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_BOOL);\n"
            "    }\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            expressionText);
}

void backend_aot_write_c_direct_add_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 leftSlot,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_binary(file,
                                             functionIr,
                                             "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar)",
                                             destinationSlot,
                                             leftSlot,
                                             rightSlot,
                                             execInstructionIndex,
                                             ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_add_unsigned(FILE *file,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt32 leftSlot,
                                             TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_binary(file,
                                               "zr_aot_left_scalar + zr_aot_right_scalar",
                                               destinationSlot,
                                               leftSlot,
                                               rightSlot,
                                               ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_add_signed_const(FILE *file,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 const SZrFunction *function,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 leftSlot,
                                                 TZrUInt32 constantIndex,
                                                 TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_const_binary(file,
                                                   functionIr,
                                                   function,
                                                   "ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_literal)",
                                                   destinationSlot,
                                                   leftSlot,
                                                   constantIndex,
                                                   execInstructionIndex,
                                                   ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_add_unsigned_const(FILE *file,
                                                   const SZrFunction *function,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 constantIndex) {
    backend_aot_write_c_direct_unsigned_const_binary(file,
                                                     function,
                                                     "zr_aot_left_scalar + zr_aot_right_literal",
                                                     destinationSlot,
                                                     leftSlot,
                                                     constantIndex,
                                                     ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_sub_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 leftSlot,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_binary(file,
                                             functionIr,
                                             "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_scalar)",
                                             destinationSlot,
                                             leftSlot,
                                             rightSlot,
                                             execInstructionIndex,
                                             ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_sub_unsigned(FILE *file,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt32 leftSlot,
                                             TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_binary(file,
                                               "zr_aot_left_scalar - zr_aot_right_scalar",
                                               destinationSlot,
                                               leftSlot,
                                               rightSlot,
                                               ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_sub_signed_const(FILE *file,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 const SZrFunction *function,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 leftSlot,
                                                 TZrUInt32 constantIndex,
                                                 TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_const_binary(file,
                                                   functionIr,
                                                   function,
                                                   "ZrCore_Integer_Subtract(state, zr_aot_left_scalar, zr_aot_right_literal)",
                                                   destinationSlot,
                                                   leftSlot,
                                                   constantIndex,
                                                   execInstructionIndex,
                                                   ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_sub_unsigned_const(FILE *file,
                                                   const SZrFunction *function,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 constantIndex) {
    backend_aot_write_c_direct_unsigned_const_binary(file,
                                                     function,
                                                     "zr_aot_left_scalar - zr_aot_right_literal",
                                                     destinationSlot,
                                                     leftSlot,
                                                     constantIndex,
                                                     ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_mul_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 leftSlot,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_binary(file,
                                             functionIr,
                                             "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_scalar)",
                                             destinationSlot,
                                             leftSlot,
                                             rightSlot,
                                             execInstructionIndex,
                                             ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_mul_unsigned(FILE *file,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt32 leftSlot,
                                             TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_binary(file,
                                               "zr_aot_left_scalar * zr_aot_right_scalar",
                                               destinationSlot,
                                               leftSlot,
                                               rightSlot,
                                               ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_mul_signed_const(FILE *file,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 const SZrFunction *function,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 leftSlot,
                                                 TZrUInt32 constantIndex,
                                                 TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_const_binary(file,
                                                   functionIr,
                                                   function,
                                                   "ZrCore_Integer_Multiply(state, zr_aot_left_scalar, zr_aot_right_literal)",
                                                   destinationSlot,
                                                   leftSlot,
                                                   constantIndex,
                                                   execInstructionIndex,
                                                   ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_mul_unsigned_const(FILE *file,
                                                   const SZrFunction *function,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 constantIndex) {
    backend_aot_write_c_direct_unsigned_const_binary(file,
                                                     function,
                                                     "zr_aot_left_scalar * zr_aot_right_literal",
                                                     destinationSlot,
                                                     leftSlot,
                                                     constantIndex,
                                                     ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_NONE);
}

void backend_aot_write_c_direct_div_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 leftSlot,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_binary(file,
                                             functionIr,
                                             "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_scalar)",
                                             destinationSlot,
                                             leftSlot,
                                             rightSlot,
                                             execInstructionIndex,
                                             ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE);
}

void backend_aot_write_c_direct_div_unsigned(FILE *file,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt32 leftSlot,
                                             TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_binary(file,
                                               "zr_aot_left_scalar / zr_aot_right_scalar",
                                               destinationSlot,
                                               leftSlot,
                                               rightSlot,
                                               ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE);
}

void backend_aot_write_c_direct_div_signed_const(FILE *file,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 const SZrFunction *function,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 leftSlot,
                                                 TZrUInt32 constantIndex,
                                                 TZrUInt32 execInstructionIndex) {
    backend_aot_write_c_direct_signed_const_binary(file,
                                                   functionIr,
                                                   function,
                                                   "ZrCore_Integer_Divide(state, zr_aot_left_scalar, zr_aot_right_literal)",
                                                   destinationSlot,
                                                   leftSlot,
                                                   constantIndex,
                                                   execInstructionIndex,
                                                   ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE);
}

void backend_aot_write_c_direct_div_unsigned_const(FILE *file,
                                                   const SZrFunction *function,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 constantIndex) {
    backend_aot_write_c_direct_unsigned_const_binary(file,
                                                     function,
                                                     "zr_aot_left_scalar / zr_aot_right_literal",
                                                     destinationSlot,
                                                     leftSlot,
                                                     constantIndex,
                                                     ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_DIVIDE);
}

void backend_aot_write_c_direct_mod_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 leftSlot,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 execInstructionIndex) {
    if (file != ZR_NULL) {
        fprintf(file, "    /* zr_aot_arith_exec_signed_mod */\n");
    }
    backend_aot_write_c_direct_signed_binary(file,
                                             functionIr,
                                             "zr_aot_left_scalar % zr_aot_right_scalar",
                                             destinationSlot,
                                             leftSlot,
                                             rightSlot,
                                             execInstructionIndex,
                                             ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO);
}

void backend_aot_write_c_direct_mod_unsigned(FILE *file,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt32 leftSlot,
                                             TZrUInt32 rightSlot) {
    if (file != ZR_NULL) {
        fprintf(file, "    /* zr_aot_arith_exec_unsigned_mod */\n");
    }
    backend_aot_write_c_direct_unsigned_binary(file,
                                               "zr_aot_left_scalar % zr_aot_right_scalar",
                                               destinationSlot,
                                               leftSlot,
                                               rightSlot,
                                               ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO);
}

void backend_aot_write_c_direct_mod_signed_const(FILE *file,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 const SZrFunction *function,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 leftSlot,
                                                 TZrUInt32 constantIndex,
                                                 TZrUInt32 execInstructionIndex) {
    if (file != ZR_NULL) {
        fprintf(file, "    /* zr_aot_arith_exec_signed_mod */\n");
    }
    backend_aot_write_c_direct_signed_const_binary(file,
                                                   functionIr,
                                                   function,
                                                   "zr_aot_left_scalar % zr_aot_right_literal",
                                                   destinationSlot,
                                                   leftSlot,
                                                   constantIndex,
                                                   execInstructionIndex,
                                                   ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO);
}

/* ADD_SIGNED_MOD_CONST 是融合 opcode；保持单一目的槽写回与常量除数检查。 */
/* Check the intermediate sum before computing the fused remainder. */
void backend_aot_write_c_direct_add_signed_mod_const(FILE *file,
                                                     const SZrFunction *function,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 leftSlot,
                                                     TZrUInt32 rightSlot,
                                                     TZrUInt32 constantIndex) {
    const char *expressionText = "ZrCore_Integer_Modulo(state, ZrCore_Integer_Add(state, zr_aot_left_scalar, zr_aot_right_scalar), zr_aot_mod_literal)";
    const SZrTypeValue *constantValue;
    char modLiteral[64];

    if (file == ZR_NULL) {
        return;
    }

    constantValue = backend_aot_c_get_constant_value(function, (TZrInt32)constantIndex);
    if (!backend_aot_c_format_signed_integer_literal(modLiteral, (TZrSize)sizeof(modLiteral), constantValue)) {
        backend_aot_write_c_direct_typed_arithmetic_const_fail(file);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_arith_exec_signed_add_mod_const */\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_right = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        TZrInt64 zr_aot_left_scalar;\n"
            "        TZrInt64 zr_aot_right_scalar;\n"
            "        TZrInt64 zr_aot_mod_literal = %s;\n"
            "        if (zr_aot_destination == ZR_NULL || zr_aot_left == ZR_NULL || zr_aot_right == ZR_NULL) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_left->type) || !ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_right->type)) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        if (ZR_UNLIKELY(zr_aot_mod_literal == 0)) {\n"
            "            ZR_AOT_ARITH_FAULT(ZR_AOT_ARITHMETIC_MODULO_ZERO);\n"
            "        }\n"
            "        zr_aot_left_scalar = zr_aot_left->value.nativeObject.nativeInt64;\n"
            "        zr_aot_right_scalar = zr_aot_right->value.nativeObject.nativeInt64;\n"
            "        ZR_AOT_ARITH_CHECK('+', zr_aot_left_scalar, zr_aot_right_scalar);\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination,\n"
            "                          nativeInt64,\n"
            "                          %s,\n"
            "                          ZR_VALUE_TYPE_INT64);\n"
            "    }\n",
            (unsigned)destinationSlot,
            (unsigned)leftSlot,
            (unsigned)rightSlot,
            modLiteral,
            expressionText);
}

void backend_aot_write_c_direct_mod_unsigned_const(FILE *file,
                                                   const SZrFunction *function,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 constantIndex) {
    if (file != ZR_NULL) {
        fprintf(file, "    /* zr_aot_arith_exec_unsigned_mod */\n");
    }
    backend_aot_write_c_direct_unsigned_const_binary(file,
                                                     function,
                                                     "zr_aot_left_scalar % zr_aot_right_literal",
                                                     destinationSlot,
                                                     leftSlot,
                                                     constantIndex,
                                                     ZR_AOT_TYPED_ARITHMETIC_ZERO_GUARD_MODULO);
}

void backend_aot_write_c_direct_add_float(FILE *file,
                                          TZrUInt32 destinationSlot,
                                          TZrUInt32 leftSlot,
                                          TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_binary(file,
                                            "zr_aot_left_scalar + zr_aot_right_scalar",
                                            destinationSlot,
                                            leftSlot,
                                            rightSlot,
                                            ZR_FALSE);
}

void backend_aot_write_c_direct_sub_float(FILE *file,
                                          TZrUInt32 destinationSlot,
                                          TZrUInt32 leftSlot,
                                          TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_binary(file,
                                            "zr_aot_left_scalar - zr_aot_right_scalar",
                                            destinationSlot,
                                            leftSlot,
                                            rightSlot,
                                            ZR_FALSE);
}

void backend_aot_write_c_direct_mul_float(FILE *file,
                                          TZrUInt32 destinationSlot,
                                          TZrUInt32 leftSlot,
                                          TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_binary(file,
                                            "zr_aot_left_scalar * zr_aot_right_scalar",
                                            destinationSlot,
                                            leftSlot,
                                            rightSlot,
                                            ZR_FALSE);
}

void backend_aot_write_c_direct_div_float(FILE *file,
                                          TZrUInt32 destinationSlot,
                                          TZrUInt32 leftSlot,
                                          TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_binary(file,
                                            "zr_aot_left_scalar / zr_aot_right_scalar",
                                            destinationSlot,
                                            leftSlot,
                                            rightSlot,
                                            ZR_TRUE);
}

/* NEG_SIGNED/NEG_FLOAT 有可省略值槽的专用标量路径，其他情况借助通用一元发射器。 */
/* Scalar and boxed negation both preserve checked int64 semantics. */
void backend_aot_write_c_direct_neg_signed(FILE *file,
                                           const SZrAotExecIrFunction *functionIr,
                                           TZrUInt32 destinationSlot,
                                           TZrUInt32 sourceSlot,
                                           TZrUInt32 execInstructionIndex) {
    if (file != ZR_NULL &&
        backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot) &&
        backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, sourceSlot, execInstructionIndex) &&
        backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(functionIr, destinationSlot, execInstructionIndex)) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_exec_i64_unary dstSlot=%u sourceSlot=%u */\n"
                "        ZR_AOT_ARITH_CHECK('n', zr_aot_s%u, 0);\n"
                "        zr_aot_s%u = ZrCore_Integer_Negate(state, zr_aot_s%u);\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    backend_aot_write_c_direct_signed_unary(file,
                                            functionIr,
                                            "ZrCore_Integer_Negate(state, zr_aot_source_scalar)",
                                            destinationSlot,
                                            sourceSlot);
}

void backend_aot_write_c_direct_neg_float(FILE *file,
                                          const SZrAotExecIrFunction *functionIr,
                                          TZrUInt32 destinationSlot,
                                          TZrUInt32 sourceSlot,
                                          TZrUInt32 execInstructionIndex) {
    if (file != ZR_NULL &&
        backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot) &&
        backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_f64_written_before(functionIr, sourceSlot, execInstructionIndex) &&
        backend_aot_c_scalar_locals_f64_result_can_skip_value_slot(functionIr, destinationSlot, execInstructionIndex)) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_exec_f64_unary dstSlot=%u sourceSlot=%u */\n"
                "        zr_aot_f%u = -zr_aot_f%u;\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    backend_aot_write_c_direct_float_unary(file,
                                           functionIr,
                                           "-zr_aot_source_scalar",
                                           destinationSlot,
                                           sourceSlot);
}

void backend_aot_write_c_direct_logical_equal_signed(FILE *file,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 leftSlot,
                                                     TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar == zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_not_equal_signed(FILE *file,
                                                         TZrUInt32 destinationSlot,
                                                         TZrUInt32 leftSlot,
                                                         TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar != zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_equal_unsigned(FILE *file,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 leftSlot,
                                                       TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar == zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_not_equal_unsigned(FILE *file,
                                                           TZrUInt32 destinationSlot,
                                                           TZrUInt32 leftSlot,
                                                           TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar != zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_equal_float(FILE *file,
                                                    TZrUInt32 destinationSlot,
                                                    TZrUInt32 leftSlot,
                                                    TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar == zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

void backend_aot_write_c_direct_logical_not_equal_float(FILE *file,
                                                        TZrUInt32 destinationSlot,
                                                        TZrUInt32 leftSlot,
                                                        TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar != zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

void backend_aot_write_c_direct_logical_less_signed(FILE *file,
                                                    TZrUInt32 destinationSlot,
                                                    TZrUInt32 leftSlot,
                                                    TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar < zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_less_unsigned(FILE *file,
                                                      TZrUInt32 destinationSlot,
                                                      TZrUInt32 leftSlot,
                                                      TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar < zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_less_float(FILE *file,
                                                   TZrUInt32 destinationSlot,
                                                   TZrUInt32 leftSlot,
                                                   TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar < zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

void backend_aot_write_c_direct_logical_greater_signed(FILE *file,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 leftSlot,
                                                       TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar > zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_greater_unsigned(FILE *file,
                                                         TZrUInt32 destinationSlot,
                                                         TZrUInt32 leftSlot,
                                                         TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar > zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_greater_float(FILE *file,
                                                      TZrUInt32 destinationSlot,
                                                      TZrUInt32 leftSlot,
                                                      TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar > zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

void backend_aot_write_c_direct_logical_less_equal_signed(FILE *file,
                                                          TZrUInt32 destinationSlot,
                                                          TZrUInt32 leftSlot,
                                                          TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar <= zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_less_equal_unsigned(FILE *file,
                                                            TZrUInt32 destinationSlot,
                                                            TZrUInt32 leftSlot,
                                                            TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar <= zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_less_equal_float(FILE *file,
                                                         TZrUInt32 destinationSlot,
                                                         TZrUInt32 leftSlot,
                                                         TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar <= zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

void backend_aot_write_c_direct_logical_greater_equal_signed(FILE *file,
                                                             TZrUInt32 destinationSlot,
                                                             TZrUInt32 leftSlot,
                                                             TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_signed_comparison(file,
                                                 "zr_aot_left_scalar >= zr_aot_right_scalar",
                                                 destinationSlot,
                                                 leftSlot,
                                                 rightSlot);
}

void backend_aot_write_c_direct_logical_greater_equal_unsigned(FILE *file,
                                                               TZrUInt32 destinationSlot,
                                                               TZrUInt32 leftSlot,
                                                               TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_unsigned_comparison(file,
                                                   "zr_aot_left_scalar >= zr_aot_right_scalar",
                                                   destinationSlot,
                                                   leftSlot,
                                                   rightSlot);
}

void backend_aot_write_c_direct_logical_greater_equal_float(FILE *file,
                                                            TZrUInt32 destinationSlot,
                                                            TZrUInt32 leftSlot,
                                                            TZrUInt32 rightSlot) {
    backend_aot_write_c_direct_float_comparison(file,
                                                "zr_aot_left_scalar >= zr_aot_right_scalar",
                                                destinationSlot,
                                                leftSlot,
                                                rightSlot);
}

/* Literal operands remain in the function pool; no temporary stack copy. */
void backend_aot_write_c_direct_float_const(FILE *file, const SZrFunction *function,
                                            TZrUInt32 destinationSlot, TZrUInt32 leftSlot,
                                            TZrUInt32 constantIndex, TZrBool multiply) {
    const SZrTypeValue *constant = function != ZR_NULL && constantIndex < function->constantValueLength
            ? &function->constantValueList[constantIndex] : ZR_NULL;
    if (constant == ZR_NULL || !ZR_VALUE_IS_TYPE_FLOAT(constant->type)) {
        fprintf(file, "    ZR_AOT_C_FAIL();\n");
        return;
    }
    fprintf(file,
            "    {\n"
            "        SZrTypeValue *zr_aot_destination = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        const SZrTypeValue *zr_aot_left = ZrCore_Stack_GetValue(frame.slotBase + %u);\n"
            "        if (!ZR_VALUE_IS_TYPE_FLOAT(zr_aot_left->type)) { ZR_AOT_C_FAIL(); }\n"
            "        TZrFloat64 zr_aot_result = zr_aot_left->value.nativeObject.nativeDouble %s %a;\n"
            "        ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, zr_aot_destination);\n"
            "        ZR_VALUE_FAST_SET(zr_aot_destination, nativeDouble, zr_aot_result, ZR_VALUE_TYPE_DOUBLE);\n"
            "    }\n", (unsigned)destinationSlot, (unsigned)leftSlot,
            multiply ? "*" : "+", constant->value.nativeObject.nativeDouble);
}
