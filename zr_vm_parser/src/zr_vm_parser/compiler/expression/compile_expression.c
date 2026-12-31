//
// Created by Auto on 2025/01/XX.
//

#include "compiler/expression/compile_expression_internal.h"
#include "compiler/expression/compile_expression_contiguous_view.h"
#include "compiler/expression/compile_expression_binary.h"
#include "type_inference/type_inference_semantic_facts.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_parser/const_assignment.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "zr_vm_core/integer.h"
#include <math.h>

static TZrBool note_inline_struct_field_result_slot(SZrCompilerState *cs,
                                                    TZrUInt32 stackSlot,
                                                    SZrString *fieldTypeName);

static void compile_assignment_report_const(
        SZrCompilerState *cs,
        EZrConstAssignmentTargetKind targetKind,
        SZrString *targetName,
        SZrFileRange assignmentRange,
        SZrFileRange declarationRange) {
    SZrConstAssignmentResult result;
    SZrStructuredDiagnostic diagnostic;

    if (cs == ZR_NULL) {
        return;
    }
    memset(&result, 0, sizeof(result));
    result.targetKind = targetKind;
    result.targetName = targetName;
    result.assignmentRange = assignmentRange;
    result.declarationRange = declarationRange;
    result.isConstTarget = ZR_TRUE;
    result.isViolation = ZR_TRUE;
    ZrParser_StructuredDiagnostic_Init(&diagnostic);
    if (ZrParser_ConstAssignment_BuildDiagnostic(
                cs->state, &result, &diagnostic)) {
        ZrParser_Compiler_StructuredError(cs, &diagnostic);
    } else {
        ZrParser_Compiler_Error(
                cs, "Cannot assign to immutable target", assignmentRange);
    }
}

TZrBool compile_type_has_protocol_mask(
        SZrCompilerState *cs,
        SZrString *typeName,
        TZrUInt64 protocolMask) {
    SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || typeName == ZR_NULL || protocolMask == 0U) {
        return ZR_FALSE;
    }
    prototype = find_compiler_type_prototype(cs, typeName);
    return prototype != ZR_NULL &&
           (prototype->protocolMask & protocolMask) == protocolMask;
}

static const TZrChar *compound_assignment_base_operator(const TZrChar *op) {
    if (op == ZR_NULL) {
        return ZR_NULL;
    }
    if (strcmp(op, "+=") == 0) {
        return "+";
    }
    if (strcmp(op, "-=") == 0) {
        return "-";
    }
    if (strcmp(op, "*=") == 0) {
        return "*";
    }
    if (strcmp(op, "/=") == 0) {
        return "/";
    }
    if (strcmp(op, "%=") == 0) {
        return "%";
    }
    return ZR_NULL;
}

static TZrBool compile_type_cast_try_infer_source_base_type(SZrCompilerState *cs,
                                                            SZrAstNode *expression,
                                                            EZrValueType *outBaseType) {
    SZrInferredType sourceType;
    TZrBool hasTypeInfo;

    if (outBaseType != ZR_NULL) {
        *outBaseType = ZR_VALUE_TYPE_OBJECT;
    }

    if (cs == ZR_NULL || expression == ZR_NULL || outBaseType == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    hasTypeInfo = ZrParser_ExpressionType_Infer(cs, expression, &sourceType);
    if (hasTypeInfo) {
        *outBaseType = sourceType.baseType;
    }
    ZrParser_InferredType_Free(cs->state, &sourceType);
    return hasTypeInfo;
}

static TZrBool compile_type_cast_is_signed_int(EZrValueType type) {
    return (TZrBool)ZR_VALUE_IS_TYPE_SIGNED_INT(type);
}

static TZrBool compile_type_cast_is_unsigned_int(EZrValueType type) {
    return (TZrBool)ZR_VALUE_IS_TYPE_UNSIGNED_INT(type);
}

static TZrBool compile_type_cast_is_float(EZrValueType type) {
    return (TZrBool)ZR_VALUE_IS_TYPE_FLOAT(type);
}

static TZrBool compile_type_cast_is_bool(EZrValueType type) {
    return (TZrBool)ZR_VALUE_IS_TYPE_BOOL(type);
}

static TZrBool compile_type_cast_is_string(EZrValueType type) {
    return (TZrBool)ZR_VALUE_IS_TYPE_STRING(type);
}

static TZrBool compile_assignment_capture_identifier_binding(SZrCompilerState *cs,
                                                             SZrAstNode *left,
                                                             SZrInferredType *outType,
                                                             SZrTypeBinding *outBinding) {
    const SZrTypeBinding *binding;

    if (cs == ZR_NULL ||
        left == ZR_NULL ||
        left->type != ZR_AST_IDENTIFIER_LITERAL ||
        left->data.identifier.name == ZR_NULL ||
        cs->typeEnv == ZR_NULL) {
        return ZR_FALSE;
    }

    binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(
            cs->typeEnv,
            left->data.identifier.name,
            left->data.identifier.syntaxContext);
    if (binding == ZR_NULL) {
        return ZR_FALSE;
    }

    if (outType != ZR_NULL) {
        ZrParser_InferredType_Copy(cs->state, outType, &binding->type);
    }
    if (outBinding != ZR_NULL) {
        *outBinding = *binding;
    }
    return ZR_TRUE;
}

static void compile_assignment_record_identifier_write_fact(SZrCompilerState *cs,
                                                            SZrAstNode *left,
                                                            TZrBool hasBinding,
                                                            const SZrTypeBinding *binding) {
    if (cs == ZR_NULL || cs->hasError || !hasBinding || binding == ZR_NULL) {
        return;
    }
    type_inference_record_identifier_write_reference_fact(cs, left, binding);
}

static void compile_type_cast_emit_conversion(SZrCompilerState *cs,
                                              TZrUInt32 destSlot,
                                              TZrUInt32 srcSlot,
                                              EZrInstructionCode opcode) {
    emit_type_conversion(cs, destSlot, srcSlot, opcode);
    cs->lastExpressionSlot = destSlot;
}

static void compile_type_cast_emit_conversion_with_prototype(SZrCompilerState *cs,
                                                             TZrUInt32 destSlot,
                                                             TZrUInt32 srcSlot,
                                                             EZrInstructionCode opcode,
                                                             TZrUInt32 prototypeIndex) {
    emit_type_conversion_with_prototype(cs, destSlot, srcSlot, opcode, prototypeIndex);
    cs->lastExpressionSlot = destSlot;
}

static TZrBool compile_type_cast_find_sized_int(const TZrChar *name, TZrUInt32 *outBits, TZrBool *outSigned) {
    static const struct {
        const TZrChar *name;
        TZrUInt32 bits;
        TZrBool isSigned;
    } types[] = {
            {"i8", 8u, ZR_TRUE},   {"u8", 8u, ZR_FALSE},   {"i16", 16u, ZR_TRUE},
            {"u16", 16u, ZR_FALSE}, {"i32", 32u, ZR_TRUE}, {"u32", 32u, ZR_FALSE},
    };

    for (TZrSize index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
        if (strcmp(name, types[index].name) == 0) {
            *outBits = types[index].bits;
            *outSigned = types[index].isSigned;
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static void compile_type_cast_emit_int_operation(SZrCompilerState *cs,
                                                 EZrInstructionCode opcode,
                                                 TZrUInt32 slot,
                                                 TZrInt64 operand) {
    TZrUInt32 operandSlot = allocate_stack_slot(cs);
    SZrTypeValue value;

    ZrCore_Value_InitAsInt(cs->state, &value, operand);
    emit_constant_to_slot(cs, operandSlot, &value);
    emit_instruction(cs, create_instruction_2(opcode, ZR_COMPILE_SLOT_U16(slot), ZR_COMPILE_SLOT_U16(slot),
                                              ZR_COMPILE_SLOT_U16(operandSlot)));
    collapse_stack_to_slot(cs, slot);
}

/* A cast to a sized integer keeps the low bits, as a store into a struct field of that type does. */
static void compile_type_cast_to_sized_int(SZrCompilerState *cs,
                                           TZrUInt32 destSlot,
                                           TZrUInt32 srcSlot,
                                           EZrInstructionCode toIntOpcode,
                                           TZrUInt32 bits,
                                           TZrBool isSigned) {
    compile_type_cast_emit_conversion(cs, destSlot, srcSlot, toIntOpcode);
    if (isSigned) {
        compile_type_cast_emit_int_operation(cs, ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT), destSlot, (TZrInt64)(64u - bits));
        compile_type_cast_emit_int_operation(cs, ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT), destSlot, (TZrInt64)(64u - bits));
    } else {
        compile_type_cast_emit_int_operation(
                cs, ZR_INSTRUCTION_ENUM(BITWISE_AND), destSlot, (TZrInt64)(((TZrUInt64)1u << bits) - 1u));
        emit_type_conversion(cs, destSlot, destSlot, ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED));
    }
    cs->lastExpressionSlot = destSlot;
}

/* Whether the value already has the struct type that it is cast to. */
static TZrBool compile_type_cast_source_has_type(SZrCompilerState *cs, SZrAstNode *expression, SZrString *typeName) {
    SZrInferredType sourceType;
    TZrBool result;

    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    result = (TZrBool)(ZrParser_ExpressionType_Infer(cs, expression, &sourceType) && sourceType.typeName != ZR_NULL &&
                       ZrCore_String_Equal(sourceType.typeName, typeName));
    ZrParser_InferredType_Free(cs->state, &sourceType);
    return result;
}

static TZrBool compile_type_cast_target_is_plain_value(const TZrChar *name) {
    static const TZrChar *const names[] = {"int",    "i64", "uint", "u64", "float", "f64", "f32",
                                           "string", "i8",  "u8",   "i16", "u16",   "i32", "u32"};

    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(names); index++) {
        if (strcmp(name, names[index]) == 0) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* A cast of an enum member to a number or string converts the value of the member. */
static TZrUInt32 compile_type_cast_load_enum_value(SZrCompilerState *cs, SZrAstNode *expression, TZrUInt32 srcSlot,
                                                   TZrUInt32 destSlot, EZrValueType *outBaseType) {
    const SZrTypePrototypeInfo *prototype = ZR_NULL;
    const TZrChar *valueTypeName;
    SZrInferredType sourceType;
    TZrUInt32 memberId;

    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, expression, &sourceType) && sourceType.typeName != ZR_NULL &&
        !ZR_VALUE_IS_TYPE_ARRAY(sourceType.baseType)) {
        prototype = find_compiler_type_prototype(cs, sourceType.typeName);
    }
    ZrParser_InferredType_Free(cs->state, &sourceType);
    if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_ENUM) {
        return srcSlot;
    }
    valueTypeName = prototype->enumValueTypeName != ZR_NULL
                            ? ZrCore_String_GetNativeString(prototype->enumValueTypeName)
                            : "";
    *outBaseType = strcmp(valueTypeName, "int") == 0      ? ZR_VALUE_TYPE_INT64
                   : strcmp(valueTypeName, "float") == 0  ? ZR_VALUE_TYPE_DOUBLE
                   : strcmp(valueTypeName, "bool") == 0   ? ZR_VALUE_TYPE_BOOL
                   : strcmp(valueTypeName, "string") == 0 ? ZR_VALUE_TYPE_STRING
                                                          : ZR_VALUE_TYPE_OBJECT;
    memberId = compiler_get_or_add_member_entry(cs, ZrCore_String_CreateFromNative(cs->state, "__zr_enumValue"));
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to read the value of an enum member", expression->location);
        return srcSlot;
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), ZR_COMPILE_SLOT_U16(destSlot),
                                              ZR_COMPILE_SLOT_U16(srcSlot), (TZrUInt16)memberId));
    return destSlot;
}

static TZrBool compile_type_cast_source_is_nullable(SZrCompilerState *cs, SZrAstNode *expression) {
    SZrInferredType sourceType;
    TZrBool result;

    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    result = (TZrBool)(ZrParser_ExpressionType_Infer(cs, expression, &sourceType) &&
                       (sourceType.isNullable || sourceType.baseType == ZR_VALUE_TYPE_NULL));
    ZrParser_InferredType_Free(cs->state, &sourceType);
    return result;
}

/* An operator that a type declares takes its operand as the type of the parameter. */
static void compile_assignment_convert_operand(SZrCompilerState *cs, const TZrChar *op, SZrAstNode *left,
                                               SZrAstNode *right, TZrUInt32 rightSlot) {
    const SZrTypeMemberInfo *operatorMember;
    const SZrInferredType *parameterType;
    SZrInferredType leftType;
    SZrInferredType rightType;

    ZrParser_InferredType_Init(cs->state, &leftType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &rightType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, left, &leftType) && ZrParser_ExpressionType_Infer(cs, right, &rightType) &&
        (operatorMember = type_inference_compound_operator(cs, op, &leftType, &rightType)) != ZR_NULL &&
        (parameterType = type_inference_operator_parameter(operatorMember)) != ZR_NULL &&
        ZR_VALUE_IS_TYPE_NUMBER(rightType.baseType) && ZR_VALUE_IS_TYPE_NUMBER(parameterType->baseType) &&
        !rightType.isNullable) {
        EZrInstructionCode conversion = ZrParser_InferredType_GetConversionOpcode(&rightType, parameterType);

        if (conversion != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
            emit_type_conversion(cs, rightSlot, rightSlot, conversion);
        }
    }
    ZrParser_InferredType_Free(cs->state, &leftType);
    ZrParser_InferredType_Free(cs->state, &rightType);
}

static EZrInstructionCode compile_assignment_select_compound_opcode(SZrCompilerState *cs,
                                                                    const TZrChar *op,
                                                                    SZrAstNode *left,
                                                                    SZrAstNode *right) {
    EZrValueType leftType = ZR_VALUE_TYPE_OBJECT;
    EZrValueType rightType = ZR_VALUE_TYPE_OBJECT;
    const TZrChar *baseOperator = compound_assignment_base_operator(op);
    TZrBool hasTypeInfo;

    if (baseOperator == ZR_NULL) {
        return ZR_INSTRUCTION_ENUM(ENUM_MAX);
    }

    hasTypeInfo = compiler_try_infer_expression_base_type(cs, left, &leftType) &&
                  compiler_try_infer_expression_base_type(cs, right, &rightType);
    return compiler_select_binary_arithmetic_opcode(baseOperator, hasTypeInfo, leftType, leftType, rightType);
}

static void compile_unary_expression(SZrCompilerState *cs, SZrAstNode *node) {
    EZrInstructionCode logicalNotOpcode;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_UNARY_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected unary expression", node->location);
        return;
    }
    
    const TZrChar *op = node->data.unaryExpression.op.op;
    SZrAstNode *arg = node->data.unaryExpression.argument;
    
    TZrUInt32 destSlot = allocate_stack_slot(cs);
    
    if (strcmp(op, "$") == 0 || strcmp(op, "new") == 0) {
        ZrParser_Compiler_Error(cs,
                                "Legacy unary constructor syntax is no longer supported; use init Type(...) for values or new Type(...) for GC classes",
                                node->location);
        return;
    } else {
        // 其他一元操作符：先编译操作数
        compile_expression_non_tail(cs, arg);
        TZrUInt32 argSlot = cs->lastExpressionSlot;
        if (argSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to compile unary operand", node->location);
            return;
        }
        
        if (strcmp(op, "!") == 0) {
            EZrValueType argType = ZR_VALUE_TYPE_OBJECT;

            logicalNotOpcode = ZR_INSTRUCTION_ENUM(LOGICAL_NOT);
            if (compiler_try_infer_expression_base_type(cs, arg, &argType) && ZR_VALUE_IS_TYPE_BOOL(argType)) {
                logicalNotOpcode = ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL);
            }

            // 逻辑非
            TZrInstruction inst = create_instruction_2(
                    logicalNotOpcode,
                    ZR_COMPILE_SLOT_U16(destSlot),
                    ZR_COMPILE_SLOT_U16(argSlot),
                    0);
            emit_instruction(cs, inst);
        } else if (strcmp(op, "~") == 0) {
            // 位非
            TZrInstruction inst = create_instruction_2(
                    ZR_INSTRUCTION_ENUM(BITWISE_NOT),
                    ZR_COMPILE_SLOT_U16(destSlot),
                    ZR_COMPILE_SLOT_U16(argSlot),
                    0);
            emit_instruction(cs, inst);
        } else if (strcmp(op, "-") == 0) {
            EZrValueType argType = ZR_VALUE_TYPE_OBJECT;
            EZrInstructionCode negOpcode = ZR_INSTRUCTION_ENUM(NEG);

            if (compiler_try_infer_expression_base_type(cs, arg, &argType)) {
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(argType)) {
                    negOpcode = ZR_INSTRUCTION_ENUM(NEG_SIGNED);
                } else if (ZR_VALUE_IS_TYPE_FLOAT(argType)) {
                    negOpcode = ZR_INSTRUCTION_ENUM(NEG_FLOAT);
                }
            }

            SZrInferredType resultType;
            if (ZrParser_UnaryExpressionType_Infer(cs, node, &resultType)) {
                if (!resultType.isNullable) {
                    (void)note_inline_struct_result_slot(cs, destSlot, resultType.typeName);
                }
                ZrParser_InferredType_Free(cs->state, &resultType);
            }

            // 取负
            TZrInstruction inst = create_instruction_2(
                    negOpcode,
                    ZR_COMPILE_SLOT_U16(destSlot),
                    ZR_COMPILE_SLOT_U16(argSlot),
                    0);
            emit_instruction(cs, inst);
        } else if (strcmp(op, "+") == 0) {
            // 正号：直接使用操作数（不需要额外指令）
            // 将结果复制到目标槽位
            TZrInstruction inst = create_instruction_1(
                    ZR_INSTRUCTION_ENUM(GET_STACK),
                    ZR_COMPILE_SLOT_U16(destSlot),
                    (TZrInt32)argSlot);
            emit_instruction(cs, inst);
        } else {
            ZrParser_Compiler_Error(cs, "Unknown unary operator", node->location);
        }

        if (!cs->hasError) {
            collapse_stack_to_slot(cs, destSlot);
        }
    }
}

// 编译类型转换表达式
static void compile_type_cast_expression(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_TYPE_CAST_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected type cast expression", node->location);
        return;
    }
    
    SZrType *targetType = node->data.typeCastExpression.targetType;
    SZrAstNode *expression = node->data.typeCastExpression.expression;
    
    if (targetType == ZR_NULL || expression == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Invalid type cast expression", node->location);
        return;
    }
    
    // 先编译要转换的表达式
    compile_expression_non_tail(cs, expression);
    
    TZrUInt32 srcSlot = cs->lastExpressionSlot;
    if (srcSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to compile cast source expression", node->location);
        return;
    }
    TZrUInt32 destSlot = allocate_stack_slot(cs);
    
    // 根据目标类型生成相应的转换指令
    // 首先检查类型名称
    if (targetType->name != ZR_NULL && targetType->name->type == ZR_AST_IDENTIFIER_LITERAL &&
        targetType->subType == ZR_NULL && targetType->dimensions == 0 &&
        !(targetType->nullableAnnotation && compile_type_cast_source_is_nullable(cs, expression))) {
        SZrString *typeName = targetType->name->data.identifier.name;
        TZrNativeString typeNameStr = ZrCore_String_GetNativeString(typeName);
        EZrValueType sourceBaseType = ZR_VALUE_TYPE_OBJECT;
        TZrBool hasSourceTypeInfo;

        hasSourceTypeInfo = compile_type_cast_try_infer_source_base_type(cs, expression, &sourceBaseType);
        if (compile_type_cast_target_is_plain_value(typeNameStr)) {
            srcSlot = compile_type_cast_load_enum_value(cs, expression, srcSlot, destSlot, &sourceBaseType);
        }

        {
            TZrUInt32 bits = 0u;
            TZrBool isSigned = ZR_FALSE;

            if (compile_type_cast_find_sized_int(typeNameStr, &bits, &isSigned)) {
                EZrInstructionCode toInt = ZR_INSTRUCTION_ENUM(TO_INT);

                if (hasSourceTypeInfo && compile_type_cast_is_float(sourceBaseType)) {
                    toInt = ZR_INSTRUCTION_ENUM(TO_INT_FLOAT);
                } else if (hasSourceTypeInfo && compile_type_cast_is_unsigned_int(sourceBaseType)) {
                    toInt = ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED);
                }
                compile_type_cast_to_sized_int(cs, destSlot, srcSlot, toInt, bits, isSigned);
                return;
            }
        }

        // 检查基本类型
        if (strcmp(typeNameStr, "int") == 0 || strcmp(typeNameStr, "i64") == 0) {
            if (hasSourceTypeInfo && compile_type_cast_is_signed_int(sourceBaseType)) {
                collapse_stack_to_slot(cs, srcSlot);
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_float(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_INT_FLOAT));
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_unsigned_int(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED));
                return;
            }
            // 转换为 int
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_INT));
            return;
        } else if (strcmp(typeNameStr, "uint") == 0 || strcmp(typeNameStr, "u64") == 0) {
            if (hasSourceTypeInfo && compile_type_cast_is_unsigned_int(sourceBaseType)) {
                collapse_stack_to_slot(cs, srcSlot);
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_float(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT));
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_signed_int(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED));
                return;
            }
            // 转换为 uint
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_UINT));
            return;
        } else if (strcmp(typeNameStr, "f32") == 0) {
            SZrClosureNative *helper = ZrCore_ClosureNative_New(cs->state, 0);
            SZrTypeValue callable;
            if (helper == ZR_NULL) {
                ZrParser_Compiler_Error(cs, "failed to create f32 conversion helper", node->location);
                return;
            }
            helper->nativeFunction = ZrCore_Value_Float32NativeEntry;
            ZrCore_RawObject_MarkAsPermanent(cs->state, ZR_CAST_RAW_OBJECT_AS_SUPER(helper));
            ZrCore_Value_InitAsRawObject(cs->state, &callable, ZR_CAST_RAW_OBJECT_AS_SUPER(helper));
            callable.isNative = ZR_TRUE;
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_FLOAT));
            TZrUInt32 functionSlot = allocate_stack_slot(cs);
            emit_constant_to_slot(cs, functionSlot, &callable);
            TZrUInt32 argumentSlot = allocate_stack_slot(cs);
            emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                    ZR_COMPILE_SLOT_U16(argumentSlot), (TZrInt32)destSlot));
            emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
                    ZR_COMPILE_SLOT_U16(destSlot), ZR_COMPILE_SLOT_U16(functionSlot), 1));
            cs->lastExpressionSlot = destSlot;
            return;
        } else if (strcmp(typeNameStr, "float") == 0 || strcmp(typeNameStr, "f64") == 0) {
            if (hasSourceTypeInfo && compile_type_cast_is_float(sourceBaseType)) {
                collapse_stack_to_slot(cs, srcSlot);
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_signed_int(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED));
                return;
            }
            if (hasSourceTypeInfo && compile_type_cast_is_unsigned_int(sourceBaseType)) {
                compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED));
                return;
            }
            // 转换为 float
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_FLOAT));
            return;
        } else if (strcmp(typeNameStr, "string") == 0) {
            if (hasSourceTypeInfo && compile_type_cast_is_string(sourceBaseType)) {
                collapse_stack_to_slot(cs, srcSlot);
                return;
            }
            // 转换为 string
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_STRING));
            return;
        } else if (strcmp(typeNameStr, "bool") == 0) {
            if (hasSourceTypeInfo && compile_type_cast_is_bool(sourceBaseType)) {
                collapse_stack_to_slot(cs, srcSlot);
                return;
            }
            // 转换为 bool
            compile_type_cast_emit_conversion(cs, destSlot, srcSlot, ZR_INSTRUCTION_ENUM(TO_BOOL));
            return;
        }
        
        // 对于 struct 和 class 类型，查找类型定义
        SZrAstNode *typeDecl = find_type_declaration(cs, typeName);
        if (typeDecl != ZR_NULL && typeDecl->type == ZR_AST_STRUCT_DECLARATION &&
            compile_type_cast_source_has_type(cs, expression, typeName)) {
            collapse_stack_to_slot(cs, srcSlot);
            return;
        }
        if (typeDecl != ZR_NULL) {
            // 将类型名称作为常量存储（运行时通过类型名称查找或创建原型）
            SZrTypeValue typeNameValue;
            ZrCore_Value_ResetAsNull(&typeNameValue);
            ZrCore_Value_InitAsRawObject(cs->state, &typeNameValue, ZR_CAST_RAW_OBJECT_AS_SUPER(typeName));
            typeNameValue.type = ZR_VALUE_TYPE_STRING;
            TZrUInt32 typeNameConstantIndex = add_constant(cs, &typeNameValue);
            
            // 根据类型声明类型生成相应的转换指令
            if (typeDecl->type == ZR_AST_STRUCT_DECLARATION) {
                // 生成 TO_STRUCT 指令，将类型名称常量索引作为操作数
                compile_type_cast_emit_conversion_with_prototype(cs, destSlot, srcSlot,
                                                                 ZR_INSTRUCTION_ENUM(TO_STRUCT),
                                                                 typeNameConstantIndex);
                return;
            } else if (typeDecl->type == ZR_AST_CLASS_DECLARATION || typeDecl->type == ZR_AST_ENUM_DECLARATION) {
                // 生成 TO_OBJECT 指令，将类型名称常量索引作为操作数
                compile_type_cast_emit_conversion_with_prototype(cs, destSlot, srcSlot,
                                                                 ZR_INSTRUCTION_ENUM(TO_OBJECT),
                                                                 typeNameConstantIndex);
                return;
            }
        }
    }

    /* A cast to object, an interface, an array, a generic or an imported type changes the static type only. So does a
     * cast of a value that can be null to a nullable type. */
    collapse_stack_to_slot(cs, srcSlot);
}



// 辅助函数：检查变量名是否在 const 数组中
static TZrBool is_const_variable(SZrCompilerState *cs, SZrString *name, SZrArray *constArray) {
    if (cs == ZR_NULL || name == ZR_NULL || constArray == ZR_NULL) {
        return ZR_FALSE;
    }
    
    for (TZrSize i = 0; i < constArray->length; i++) {
        SZrString **varNamePtr = (SZrString **)ZrCore_Array_Get(constArray, i);
        if (varNamePtr != ZR_NULL && *varNamePtr != ZR_NULL) {
            if (ZrCore_String_Equal(*varNamePtr, name)) {
                return ZR_TRUE;
            }
        }
    }
    
    return ZR_FALSE;
}

/* Copies of a nullable struct can share one object. A change is made on a struct of its own, which is then stored in the
 * place that held the old one. */
static TZrBool assignment_root_is_nullable_struct(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType type;
    TZrBool result;

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    result = (TZrBool)(ZrParser_ExpressionType_Infer(cs, node, &type) &&
                       compiler_type_is_nullable_struct(cs, &type));
    ZrParser_InferredType_Free(cs->state, &type);
    return result;
}

static TZrUInt32 copy_present_struct(SZrCompilerState *cs, TZrUInt32 nullableSlot, SZrString *structName) {
    TZrUInt32 structSlot;

    emit_instruction(cs, create_instruction_0(ZR_INSTRUCTION_ENUM(REQUIRE_NON_NULL), (TZrUInt16)nullableSlot));
    structSlot = allocate_fresh_stack_slot_after(cs, nullableSlot);
    if (structSlot == ZR_PARSER_SLOT_NONE || !note_inline_struct_result_slot(cs, structSlot, structName)) {
        return ZR_PARSER_SLOT_NONE;
    }
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)structSlot,
                                              (TZrInt32)nullableSlot));
    return structSlot;
}

static TZrUInt32 assignment_target_direct_local_slot(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || node->type != ZR_AST_IDENTIFIER_LITERAL ||
        node->data.identifier.name == ZR_NULL || assignment_root_is_nullable_struct(cs, node)) {
        return ZR_PARSER_SLOT_NONE;
    }

    TZrUInt32 slot = find_local_var_with_context(
            cs, node->data.identifier.name, node->data.identifier.syntaxContext);
    /* A ref/out parameter contains a managed reference, not its referent. */
    return slot != ZR_PARSER_SLOT_NONE && compiler_stack_slot_is_reference_parameter(cs, slot)
                   ? ZR_PARSER_SLOT_NONE
                   : slot;
}

static TZrBool note_inline_struct_field_result_slot(SZrCompilerState *cs,
                                                    TZrUInt32 stackSlot,
                                                    SZrString *fieldTypeName) {
    SZrTypePrototypeInfo *prototypeInfo;
    SZrInferredType fieldType;
    TZrBool ok;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE || fieldTypeName == ZR_NULL) {
        return ZR_TRUE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, fieldTypeName);
    if (prototypeInfo == ZR_NULL ||
        (prototypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
         prototypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_UNION)) {
        return ZR_TRUE;
    }

    ZrParser_InferredType_InitFull(cs->state, &fieldType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, fieldTypeName);
    ok = compiler_register_stack_slot_type_hint(cs, stackSlot, &fieldType);
    ZrParser_InferredType_Free(cs->state, &fieldType);
    return ok;
}

typedef struct SZrAssignmentInlineStructParentWriteback {
    TZrUInt32 parentSlot;
    TZrUInt32 childSlot;
    TZrUInt32 memberId;
    TZrUInt32 indexSlot;
    TZrBool propertyReference;
    /* The parent slot is the variable itself. */
    TZrBool isLocal;
    SZrFileRange location;
    /* Set if the child came from a property of the parent. */
    const SZrTypeMemberInfo *setter;
    SZrString *setterTypeName;
    SZrString *propertyName;
    TZrBool setsThroughSuper;
    TZrUInt32 superReceiverSlot;
} SZrAssignmentInlineStructParentWriteback;

#define ZR_ASSIGNMENT_INLINE_STRUCT_WRITEBACK_MAX 32u

static TZrBool assignment_field_type_is_inline_struct(SZrCompilerState *cs, SZrString *fieldTypeName) {
    SZrTypePrototypeInfo *prototypeInfo;

    if (cs == ZR_NULL || fieldTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, fieldTypeName);
    return (TZrBool)(prototypeInfo != ZR_NULL &&
                     (prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                      prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION));
}

static TZrBool emit_assignment_inline_struct_writebacks(
        SZrCompilerState *cs,
        const SZrAssignmentInlineStructParentWriteback *writebacks,
        TZrSize writebackCount) {
    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    for (TZrSize index = writebackCount; index > 0u; index--) {
        const SZrAssignmentInlineStructParentWriteback *writeback = &writebacks[index - 1u];
        if (writeback->setter != ZR_NULL) {
            const TZrSize stackSlotCount = cs->stackSlotCount;
            TZrUInt32 receiverSlot = writeback->parentSlot;

            if (writeback->setsThroughSuper) {
                const TZrUInt32 callSlot = allocate_fresh_stack_slot_after(
                        cs, writeback->childSlot > receiverSlot ? writeback->childSlot : receiverSlot);

                if (callSlot == ZR_PARSER_SLOT_NONE) {
                    return ZR_FALSE;
                }
                emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)callSlot,
                                                          (TZrInt32)receiverSlot));
                if (!emit_super_accessor_call_from_prototype(cs, callSlot, writeback->superReceiverSlot,
                                                             writeback->setter->name, &writeback->childSlot, 1u,
                                                             writeback->location)) {
                    return ZR_FALSE;
                }
                cs->stackSlotCount = stackSlotCount;
                continue;
            }

            /* The setter of a struct changes the struct in this slot. An object is copied, because the call puts its
             * result in the slot of the receiver. */
            if (!assignment_field_type_is_inline_struct(cs, writeback->setterTypeName)) {
                receiverSlot = allocate_fresh_stack_slot_after(
                        cs, writeback->childSlot > receiverSlot ? writeback->childSlot : receiverSlot);
                if (receiverSlot == ZR_PARSER_SLOT_NONE) {
                    return ZR_FALSE;
                }
                emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)receiverSlot,
                                                          (TZrInt32)writeback->parentSlot));
            }
            if (emit_property_setter_call(cs, receiverSlot, writeback->setterTypeName,
                                          writeback->propertyName, writeback->setter, writeback->childSlot,
                                          writeback->location) == ZR_PARSER_SLOT_NONE) {
                return ZR_FALSE;
            }
            cs->stackSlotCount = stackSlotCount;
            continue;
        }
        if (writeback->indexSlot != ZR_PARSER_SLOT_NONE) {
            emit_instruction(cs, create_instruction_2(
                    ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                    (TZrUInt16)writeback->childSlot,
                    (TZrUInt16)writeback->parentSlot,
                    (TZrUInt16)writeback->indexSlot));
            if (cs->hasError) {
                return ZR_FALSE;
            }
            continue;
        }
        TZrBool stored = writeback->isLocal
                                 ? compiler_semantic_ir_lower_store(
                                           cs, writeback->parentSlot, writeback->childSlot, writeback->location)
                         : writeback->propertyReference
                                 ? compiler_property_reference_store(
                                           cs,
                                           writeback->parentSlot,
                                           writeback->childSlot,
                                           writeback->location)
                                 : emit_member_slot_set(
                                           cs,
                                           writeback->childSlot,
                                           writeback->parentSlot,
                                           writeback->memberId,
                                           writeback->location);

        if (!stored) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrUInt32 compile_assignment_safe_member_key_target_slot(const SZrCompilerState *cs,
                                                                TZrUInt32 preferredSlot,
                                                                TZrUInt32 preservedSlot) {
    if (cs == ZR_NULL ||
        preservedSlot == ZR_PARSER_SLOT_NONE ||
        preferredSlot > preservedSlot) {
        return preferredSlot;
    }

    return (TZrUInt32)cs->stackSlotCount;
}

static TZrBool compile_assignment_target_member_prefix(SZrCompilerState *cs,
                                                       SZrPrimaryExpression *primary,
                                                       TZrBool captureRootValue,
                                                       TZrUInt32 preservedSlot,
                                                       TZrUInt32 *outObjectSlot,
                                                       SZrString **ioRootTypeName,
                                                       TZrBool *ioRootIsTypeReference,
                                                       EZrOwnershipQualifier *ioRootOwnershipQualifier,
                                                       TZrBool *outUsesSuperLookup,
                                                       TZrUInt32 *outSuperReceiverSlot,
                                                       SZrAssignmentInlineStructParentWriteback *writebacks,
                                                       TZrSize writebackCapacity,
                                                       TZrSize *outWritebackCount) {
    TZrUInt32 currentSlot;
    SZrString *rootTypeName;
    TZrBool rootIsTypeReference;
    EZrOwnershipQualifier rootOwnershipQualifier;
    TZrBool usesSuperLookup = ZR_FALSE;
    TZrUInt32 superReceiverSlot = ZR_PARSER_SLOT_NONE;

    if (cs == ZR_NULL || primary == ZR_NULL || outObjectSlot == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (outUsesSuperLookup != ZR_NULL) {
        *outUsesSuperLookup = ZR_FALSE;
    }
    if (outSuperReceiverSlot != ZR_NULL) {
        *outSuperReceiverSlot = ZR_PARSER_SLOT_NONE;
    }
    if (outWritebackCount != ZR_NULL) {
        *outWritebackCount = 0u;
    }
    if (writebacks != ZR_NULL) {
        memset(writebacks, 0, writebackCapacity * sizeof(*writebacks));
    }

    if (primary->property == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Primary expression property is null", (SZrFileRange){0});
        return ZR_FALSE;
    }

    rootTypeName = ioRootTypeName != ZR_NULL ? *ioRootTypeName : ZR_NULL;
    rootIsTypeReference = ioRootIsTypeReference != ZR_NULL ? *ioRootIsTypeReference : ZR_FALSE;
    rootOwnershipQualifier =
            ioRootOwnershipQualifier != ZR_NULL ? *ioRootOwnershipQualifier : ZR_OWNERSHIP_QUALIFIER_NONE;

    if (compiler_is_super_identifier_node(primary->property)) {
        if (!compiler_resolve_super_member_context(cs,
                                                   primary->property->location,
                                                   &rootTypeName,
                                                   &superReceiverSlot,
                                                   &rootOwnershipQualifier)) {
            return ZR_FALSE;
        }
        currentSlot = emit_load_base_prototype(cs, rootTypeName, primary->property->location);
        if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            ZrParser_Compiler_Error(cs,
                                    "Failed to resolve direct base prototype for super.member",
                                    primary->property->location);
            return ZR_FALSE;
        }
        rootIsTypeReference = ZR_FALSE;
        usesSuperLookup = ZR_TRUE;
    } else {
        TZrUInt32 directLocalCandidate =
                assignment_target_direct_local_slot(cs, primary->property);
        TZrBool directLocalSingleComputedMember =
                primary->members != ZR_NULL && primary->members->count == 1U &&
                primary->members->nodes[0] != ZR_NULL &&
                primary->members->nodes[0]->type == ZR_AST_MEMBER_EXPRESSION &&
                primary->members->nodes[0]->data.memberExpression.computed;
        if (directLocalCandidate != ZR_PARSER_SLOT_NONE &&
            directLocalSingleComputedMember) {
            resolve_expression_root_type(
                    cs, primary->property, &rootTypeName, &rootIsTypeReference);
            if (cs->hasError) {
                return ZR_FALSE;
            }
        }
        TZrBool directLocalCandidateIsInlineStruct =
                directLocalCandidate != ZR_PARSER_SLOT_NONE &&
                assignment_field_type_is_inline_struct(cs, rootTypeName);
        TZrUInt32 directLocalSlot =
                (primary->members != ZR_NULL && primary->members->count > 1u) ||
                                (captureRootValue && directLocalCandidateIsInlineStruct) ||
                                (directLocalSingleComputedMember &&
                                 directLocalCandidateIsInlineStruct)
                        ? directLocalCandidate
                        : ZR_PARSER_SLOT_NONE;
        EZrOwnershipQualifier directLocalOwnershipQualifier =
                directLocalSlot != ZR_PARSER_SLOT_NONE
                        ? infer_expression_ownership_qualifier_local(cs, primary->property)
                        : ZR_OWNERSHIP_QUALIFIER_NONE;
        TZrBool directLocalIsInlineStruct =
                directLocalSlot != ZR_PARSER_SLOT_NONE &&
                directLocalCandidateIsInlineStruct;
        if (captureRootValue &&
            directLocalSlot != ZR_PARSER_SLOT_NONE &&
            directLocalOwnershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE) {
            currentSlot = allocate_stack_slot(cs);
            emit_instruction(
                    cs,
                    create_instruction_2(
                            ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED),
                            ZR_COMPILE_SLOT_U16(currentSlot),
                            ZR_COMPILE_SLOT_U16(directLocalSlot),
                            0));
        } else if (directLocalSlot != ZR_PARSER_SLOT_NONE &&
                   (!captureRootValue || directLocalIsInlineStruct)) {
            currentSlot = directLocalSlot;
        } else {
            ZrParser_Expression_Compile(cs, primary->property);
            if (cs->hasError) {
                return ZR_FALSE;
            }

            currentSlot = cs->lastExpressionSlot;
            if (currentSlot == ZR_PARSER_SLOT_NONE) {
                ZrParser_Compiler_Error(cs, "Primary assignment target did not produce a value", primary->property->location);
                return ZR_FALSE;
            }
        }

        resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference);
        rootOwnershipQualifier = infer_expression_ownership_qualifier_local(cs, primary->property);
        if (cs->hasError) {
            return ZR_FALSE;
        }
        if (primary->property->type == ZR_AST_IDENTIFIER_LITERAL &&
            writebacks != ZR_NULL && outWritebackCount != ZR_NULL &&
            assignment_field_type_is_inline_struct(cs, rootTypeName)) {
            TZrUInt32 referenceSlot = find_local_var_with_context(
                    cs,
                    primary->property->data.identifier.name,
                    primary->property->data.identifier.syntaxContext);
            const TZrBool isNullable = assignment_root_is_nullable_struct(cs, primary->property);

            if (isNullable) {
                currentSlot = copy_present_struct(cs, currentSlot, rootTypeName);
                if (currentSlot == ZR_PARSER_SLOT_NONE) {
                    return ZR_FALSE;
                }
            }
            if (referenceSlot != ZR_PARSER_SLOT_NONE &&
                (isNullable || compiler_stack_slot_is_reference_parameter(cs, referenceSlot))) {
                if (*outWritebackCount >= writebackCapacity) {
                    ZrParser_Compiler_Error(cs, "Too many inline struct parent writebacks", primary->property->location);
                    return ZR_FALSE;
                }
                /* Record the root first so nested parents are stored before
                 * the final write through the parameter reference. */
                SZrAssignmentInlineStructParentWriteback *writeback = &writebacks[(*outWritebackCount)++];
                writeback->parentSlot = referenceSlot;
                writeback->childSlot = currentSlot;
                writeback->memberId = ZR_PARSER_MEMBER_ID_NONE;
                writeback->indexSlot = ZR_PARSER_SLOT_NONE;
                writeback->propertyReference = compiler_stack_slot_is_reference_parameter(cs, referenceSlot);
                writeback->isLocal = (TZrBool)!writeback->propertyReference;
                writeback->location = primary->property->location;
            }
        }
    }

    if (primary->members != ZR_NULL && primary->members->count > 1) {
        for (TZrSize memberIndex = 0; memberIndex + 1 < primary->members->count; memberIndex++) {
            SZrAstNode *memberNode = primary->members->nodes[memberIndex];
            SZrMemberExpression *memberExpr;
            SZrString *memberName = ZR_NULL;
            SZrTypeMemberInfo *typeMember = ZR_NULL;
            SZrTypeMemberInfo *getterAccessor = ZR_NULL;
            TZrBool isStaticMember = ZR_FALSE;
            SZrString *declaredFieldTypeName = ZR_NULL;
            EZrOwnershipQualifier declaredFieldOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            TZrBool declaredFieldMatch = ZR_FALSE;

            if (memberNode == ZR_NULL) {
                continue;
            }

            if (memberNode->type != ZR_AST_MEMBER_EXPRESSION) {
                ZrParser_Compiler_Error(cs,
                                        "Assignment targets only support member-access prefixes",
                                        memberNode->location);
                return ZR_FALSE;
            }

            memberExpr = &memberNode->data.memberExpression;
            if (!memberExpr->computed && memberExpr->property != ZR_NULL &&
                memberExpr->property->type == ZR_AST_IDENTIFIER_LITERAL) {
                memberName = memberExpr->property->data.identifier.name;
            }

            if (rootTypeName != ZR_NULL && memberName != ZR_NULL) {
                typeMember = find_compiler_type_member(cs, rootTypeName, memberName);
                if (typeMember != ZR_NULL && typeMember->isStatic) {
                    isStaticMember = ZR_TRUE;
                }
                declaredFieldMatch = resolve_declared_field_member_access(cs,
                                                                          rootTypeName,
                                                                          memberName,
                                                                          &declaredFieldTypeName,
                                                                          &isStaticMember,
                                                                          &declaredFieldOwnershipQualifier);

                getterAccessor = find_hidden_property_accessor_member(
                        cs, rootTypeName, memberName, ZR_PROPERTY_ACCESSOR_ROLE_GET);
                if (!can_use_property_accessor(rootIsTypeReference, getterAccessor)) {
                    getterAccessor = ZR_NULL;
                }
            }

            if (getterAccessor != ZR_NULL && memberName != ZR_NULL && !memberExpr->computed) {
                TZrUInt32 destinationSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                TZrBool returnsPropertyReference =
                        typeMember != ZR_NULL &&
                        typeMember->hasStructuredReturnType &&
                        typeMember->structuredReturnType.referenceAccess !=
                                ZR_REFERENCE_ACCESS_NONE;

                if (destinationSlot == ZR_PARSER_SLOT_NONE) {
                    return ZR_FALSE;
                }
                if (usesSuperLookup && memberIndex == 0) {
                    if (!emit_super_property_getter_call(cs,
                                                         destinationSlot,
                                                         currentSlot,
                                                         superReceiverSlot,
                                                         typeMember,
                                                         getterAccessor,
                                                         memberNode->location)) {
                        return ZR_FALSE;
                    }
                } else {
                    if (!emit_property_getter_call(cs,
                                                   destinationSlot,
                                                   currentSlot,
                                                   memberIndex == 0U &&
                                                                   assignment_target_direct_local_slot(
                                                                           cs, primary->property) !=
                                                                           ZR_PARSER_SLOT_NONE
                                                           ? assignment_target_direct_local_slot(
                                                                     cs, primary->property)
                                                           : currentSlot,
                                                   rootTypeName,
                                                   memberName,
                                                   typeMember,
                                                   getterAccessor,
                                                   memberNode->location)) {
                        return ZR_FALSE;
                    }
                }
                SZrString *propertyOwnerTypeName = rootTypeName;
                rootTypeName = getterAccessor->returnTypeName;
                if (returnsPropertyReference) {
                    TZrUInt32 referenceSlot = destinationSlot;
                    TZrUInt32 valueSlot = allocate_fresh_stack_slot_after(
                            cs, referenceSlot);

                    if (valueSlot == ZR_PARSER_SLOT_NONE ||
                        !compiler_property_reference_load(
                                cs,
                                referenceSlot,
                                valueSlot,
                                memberNode->location)) {
                        return ZR_FALSE;
                    }
                    if (assignment_field_type_is_inline_struct(
                                cs, rootTypeName) &&
                        writebacks != ZR_NULL &&
                        outWritebackCount != ZR_NULL) {
                        if (*outWritebackCount >= writebackCapacity) {
                            ZrParser_Compiler_Error(
                                    cs,
                                    "Too many nested struct fields in assignment target",
                                    memberNode->location);
                            return ZR_FALSE;
                        }
                        writebacks[*outWritebackCount].parentSlot =
                                referenceSlot;
                        writebacks[*outWritebackCount].childSlot = valueSlot;
                        writebacks[*outWritebackCount].memberId =
                                ZR_PARSER_MEMBER_ID_NONE;
                        writebacks[*outWritebackCount].indexSlot = ZR_PARSER_SLOT_NONE;
                        writebacks[*outWritebackCount].propertyReference =
                                ZR_TRUE;
                        writebacks[*outWritebackCount].location =
                                memberNode->location;
                        (*outWritebackCount)++;
                    }
                    currentSlot = valueSlot;
                } else {
                    if (writebacks != ZR_NULL && outWritebackCount != ZR_NULL &&
                        assignment_field_type_is_inline_struct(cs, rootTypeName)) {
                        /* The getter gave a copy of the struct, so the setter has to store it again. */
                        const SZrTypeMemberInfo *setter = find_hidden_property_accessor_member(
                                cs, propertyOwnerTypeName, memberName, ZR_PROPERTY_ACCESSOR_ROLE_SET);

                        if (setter == ZR_NULL) {
                            TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];

                            snprintf(errorMsg, sizeof(errorMsg),
                                     "Property '%s' has no setter, so its struct value cannot be changed",
                                     ZrCore_String_GetNativeString(memberName));
                            ZrParser_Compiler_Error(cs, errorMsg, memberNode->location);
                            return ZR_FALSE;
                        }
                        if (*outWritebackCount >= writebackCapacity) {
                            ZrParser_Compiler_Error(
                                    cs, "Too many nested struct fields in assignment target", memberNode->location);
                            return ZR_FALSE;
                        }
                        writebacks[*outWritebackCount] = (SZrAssignmentInlineStructParentWriteback){
                                .parentSlot = currentSlot,
                                .childSlot = destinationSlot,
                                .memberId = ZR_PARSER_MEMBER_ID_NONE,
                                .indexSlot = ZR_PARSER_SLOT_NONE,
                                .location = memberNode->location,
                                .setter = setter,
                                .setterTypeName = propertyOwnerTypeName,
                                .propertyName = memberName,
                                .setsThroughSuper = (TZrBool)(usesSuperLookup && memberIndex == 0),
                                .superReceiverSlot = superReceiverSlot};
                        (*outWritebackCount)++;
                    }
                    currentSlot = destinationSlot;
                }
                rootIsTypeReference = getterAccessor->isStatic &&
                                      rootTypeName != ZR_NULL &&
                                      find_compiler_type_prototype(cs, rootTypeName) != ZR_NULL;
                rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                usesSuperLookup = ZR_FALSE;
                continue;
            }

            if (!memberExpr->computed && typeMember != ZR_NULL &&
                typeMember->memberType == ZR_AST_PROPERTY_DECLARATION) {
                ZrParser_Compiler_Error(
                        cs,
                        "Property does not declare an accessible getter",
                        memberNode->location);
                return ZR_FALSE;
            }

            if (!memberExpr->computed) {
                SZrString *memberSymbol = resolve_member_expression_symbol(cs, memberExpr);
                TZrUInt32 memberId = compiler_get_or_add_member_entry_for_type_member(cs,
                                                                                      memberSymbol,
                                                                                      typeMember,
                                                                                      0);
                TZrBool canEmitMemberSlot = declaredFieldMatch;

                if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
                    ZrParser_Compiler_Error(cs, "Failed to register assignment member symbol", memberNode->location);
                    return ZR_FALSE;
                }

                if (canEmitMemberSlot) {
                    TZrUInt32 parentSlot = currentSlot;
                    SZrString *fieldTypeName = typeMember != ZR_NULL ? typeMember->fieldTypeName
                                                                      : declaredFieldTypeName;
                    TZrBool fieldIsInlineStruct = assignment_field_type_is_inline_struct(cs, fieldTypeName);
                    TZrUInt32 destinationSlot = allocate_fresh_stack_slot_after(cs, parentSlot);

                    if (destinationSlot == ZR_PARSER_SLOT_NONE) {
                        return ZR_FALSE;
                    }

                    if (fieldIsInlineStruct &&
                        find_type_member_is_const(cs, rootTypeName, memberName)) {
                        TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                        TZrNativeString fieldNameText =
                                ZrCore_String_GetNativeStringShort(memberName);
                        if (fieldNameText != ZR_NULL) {
                            snprintf(errorMsg,
                                     sizeof(errorMsg),
                                     "Cannot mutate a subfield of immutable field '%s'",
                                     fieldNameText);
                        } else {
                            snprintf(errorMsg,
                                     sizeof(errorMsg),
                                     "Cannot mutate a subfield of an immutable field");
                        }
                        ZrParser_Compiler_Error(cs, errorMsg, memberNode->location);
                        return ZR_FALSE;
                    }

                    if (!emit_member_slot_get(cs, destinationSlot, parentSlot, memberId, memberNode->location)) {
                        return ZR_FALSE;
                    }
                    if (fieldIsInlineStruct && typeMember != ZR_NULL && typeMember->fieldType != ZR_NULL &&
                        typeMember->fieldType->nullableAnnotation) {
                        destinationSlot = copy_present_struct(cs, destinationSlot, fieldTypeName);
                        if (destinationSlot == ZR_PARSER_SLOT_NONE) {
                            return ZR_FALSE;
                        }
                    } else if (!note_inline_struct_field_result_slot(cs, destinationSlot, fieldTypeName)) {
                        return ZR_FALSE;
                    }
                    if (fieldIsInlineStruct &&
                        writebacks != ZR_NULL &&
                        outWritebackCount != ZR_NULL) {
                        if (*outWritebackCount >= writebackCapacity) {
                            ZrParser_Compiler_Error(cs, "Too many nested struct fields in assignment target", memberNode->location);
                            return ZR_FALSE;
                        }
                        writebacks[*outWritebackCount].parentSlot = parentSlot;
                        writebacks[*outWritebackCount].childSlot = destinationSlot;
                        writebacks[*outWritebackCount].memberId = memberId;
                        writebacks[*outWritebackCount].indexSlot = ZR_PARSER_SLOT_NONE;
                        writebacks[*outWritebackCount].propertyReference =
                                ZR_FALSE;
                        writebacks[*outWritebackCount].location = memberNode->location;
                        (*outWritebackCount)++;
                    }
                    currentSlot = destinationSlot;
                } else {
                    TZrUInt32 destinationSlot = allocate_fresh_stack_slot_after(cs, currentSlot);

                    if (destinationSlot == ZR_PARSER_SLOT_NONE) {
                        return ZR_FALSE;
                    }
                    emit_instruction(cs,
                                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                                          (TZrUInt16)destinationSlot,
                                                          (TZrUInt16)currentSlot,
                                                          (TZrUInt16)memberId));
                    currentSlot = destinationSlot;
                }
            } else {
                if (usesSuperLookup && memberIndex == 0) {
                    ZrParser_Compiler_Error(cs,
                                            "super only supports direct member names, not computed member access",
                                            memberNode->location);
                    return ZR_FALSE;
                }
                /* Keep the evaluated index alive until all nested value fields
                 * have been copied back, including compound assignments. */
                TZrUInt32 keyTargetSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                TZrUInt32 keySlot = compile_member_key_into_slot(cs, memberExpr, keyTargetSlot);
                if (keySlot == ZR_PARSER_SLOT_NONE) {
                    return ZR_FALSE;
                }

                {
                    TZrUInt32 parentSlot = currentSlot;
                    TZrUInt32 destinationSlot = allocate_fresh_stack_slot_after(cs, currentSlot);
                    SZrAstNode prefixNode = {0};
                    SZrAstNodeArray prefixMembers = *primary->members;
                    SZrInferredType elementType;
                    TZrBool inlineElement;

                    if (destinationSlot == ZR_PARSER_SLOT_NONE) {
                        return ZR_FALSE;
                    }
                    /* Infer this prefix, not the final field's scalar type. */
                    prefixMembers.count = memberIndex + 1u;
                    prefixNode.type = ZR_AST_PRIMARY_EXPRESSION;
                    prefixNode.location = memberNode->location;
                    prefixNode.data.primaryExpression = *primary;
                    prefixNode.data.primaryExpression.members = &prefixMembers;
                    ZrParser_InferredType_Init(cs->state, &elementType, ZR_VALUE_TYPE_OBJECT);
                    if (!ZrParser_PrimaryExpressionType_Infer(cs, &prefixNode, &elementType)) {
                        ZrParser_InferredType_Free(cs->state, &elementType);
                        return ZR_FALSE;
                    }
                    inlineElement = compiler_find_inline_type_layout_for_inferred(
                            cs, &elementType, ZR_NULL, ZR_NULL, ZR_NULL);
                    rootTypeName = get_type_name_from_inferred_type(cs, &elementType);
                    if (!inlineElement && find_compiler_type_prototype(cs, rootTypeName) == ZR_NULL) {
                        rootTypeName = ZR_NULL;
                    }
                    if (inlineElement && !compiler_register_stack_slot_type_hint(cs, destinationSlot, &elementType)) {
                        ZrParser_InferredType_Free(cs->state, &elementType);
                        return ZR_FALSE;
                    }
                    ZrParser_InferredType_Free(cs->state, &elementType);
                    emit_instruction(cs,
                                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_BY_INDEX),
                                                          (TZrUInt16)destinationSlot,
                                                          (TZrUInt16)currentSlot,
                                                          (TZrUInt16)keySlot));
                    if (inlineElement && writebacks != ZR_NULL && outWritebackCount != ZR_NULL) {
                        if (*outWritebackCount >= writebackCapacity) {
                            ZrParser_Compiler_Error(cs, "Too many nested struct elements in assignment target", memberNode->location);
                            return ZR_FALSE;
                        }
                        writebacks[*outWritebackCount].parentSlot = parentSlot;
                        writebacks[*outWritebackCount].childSlot = destinationSlot;
                        writebacks[*outWritebackCount].memberId = ZR_PARSER_MEMBER_ID_NONE;
                        writebacks[*outWritebackCount].indexSlot = keySlot;
                        writebacks[*outWritebackCount].propertyReference = ZR_FALSE;
                        writebacks[*outWritebackCount].location = memberNode->location;
                        (*outWritebackCount)++;
                    }
                    currentSlot = destinationSlot;
                    collapse_stack_to_slot(cs, currentSlot);
                }
                rootIsTypeReference = ZR_FALSE;
                rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                usesSuperLookup = ZR_FALSE;
                continue;
            }

            if (declaredFieldMatch) {
                rootTypeName = typeMember != ZR_NULL ? typeMember->fieldTypeName : declaredFieldTypeName;
                rootOwnershipQualifier = typeMember != ZR_NULL ? typeMember->ownershipQualifier
                                                               : declaredFieldOwnershipQualifier;
                rootIsTypeReference = isStaticMember &&
                                      rootTypeName != ZR_NULL &&
                                      find_compiler_type_prototype(cs, rootTypeName) != ZR_NULL;
            } else if (typeMember != ZR_NULL) {
                rootTypeName = ZR_NULL;
                rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                rootIsTypeReference = ZR_FALSE;
            } else if (!isStaticMember) {
                rootTypeName = ZR_NULL;
                rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                rootIsTypeReference = ZR_FALSE;
            }
            usesSuperLookup = ZR_FALSE;
        }
    }

    if (ioRootTypeName != ZR_NULL) {
        *ioRootTypeName = rootTypeName;
    }
    if (ioRootIsTypeReference != ZR_NULL) {
        *ioRootIsTypeReference = rootIsTypeReference;
    }
    if (ioRootOwnershipQualifier != ZR_NULL) {
        *ioRootOwnershipQualifier = rootOwnershipQualifier;
    }
    if (outUsesSuperLookup != ZR_NULL) {
        *outUsesSuperLookup = usesSuperLookup;
    }
    if (outSuperReceiverSlot != ZR_NULL) {
        *outSuperReceiverSlot = superReceiverSlot;
    }
    *outObjectSlot = currentSlot;
    return ZR_TRUE;
}

typedef enum EZrDirectFieldConstructResult {
    ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE = 0,
    ZR_DIRECT_FIELD_CONSTRUCT_SUCCESS,
    ZR_DIRECT_FIELD_CONSTRUCT_ERROR
} EZrDirectFieldConstructResult;

static EZrDirectFieldConstructResult compile_assignment_try_direct_array_element_construct(
        SZrCompilerState *cs,
        SZrPrimaryExpression *primary,
        SZrAstNode *memberNode,
        SZrAstNode *right,
        const SZrInferredType *rightType,
        SZrFileRange location) {
    SZrMemberExpression *memberExpression;
    SZrInferredType arrayType;
    const SZrInferredType *elementType;
    TZrUInt32 arraySlot;
    TZrUInt32 indexSlot;
    TZrUInt32 functionSlot;
    TZrUInt32 aliasSlot;
    TZrPlaceId arrayPlaceId;
    TZrPlaceId elementPlaceId;
    TZrBool arrayTypeInitialized = ZR_FALSE;
    EZrDirectFieldConstructResult result = ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE;

    if (cs == ZR_NULL || primary == ZR_NULL || memberNode == ZR_NULL ||
        right == ZR_NULL || rightType == ZR_NULL ||
        memberNode->type != ZR_AST_MEMBER_EXPRESSION ||
        !memberNode->data.memberExpression.computed) {
        return result;
    }
    arraySlot = assignment_target_direct_local_slot(cs, primary->property);
    memberExpression = &memberNode->data.memberExpression;
    if (arraySlot == ZR_PARSER_SLOT_NONE || memberExpression->property == ZR_NULL) {
        return result;
    }

    ZrParser_InferredType_Init(cs->state, &arrayType, ZR_VALUE_TYPE_OBJECT);
    arrayTypeInitialized = ZR_TRUE;
    if (!ZrParser_ExpressionType_Infer(cs, primary->property, &arrayType)) {
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    if (arrayType.baseType != ZR_VALUE_TYPE_ARRAY ||
        !arrayType.hasArraySizeConstraint ||
        !arrayType.hasPackedStructElements ||
        arrayType.elementTypes.length != 1u) {
        goto cleanup;
    }
    elementType = (const SZrInferredType *)ZrCore_Array_Get(
            &arrayType.elementTypes, 0u);
    if (elementType == ZR_NULL ||
        !compiler_find_inline_type_layout_for_inferred(
                cs, elementType, ZR_NULL, ZR_NULL, ZR_NULL) ||
        !ZrParser_ArrayIndexBounds_Check(
                cs,
                memberExpression->property,
                &arrayType,
                memberNode->location)) {
        result = cs->hasError
                         ? ZR_DIRECT_FIELD_CONSTRUCT_ERROR
                         : ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE;
        goto cleanup;
    }

    indexSlot = compile_member_key_into_slot(
            cs, memberExpression, allocate_stack_slot(cs));
    compiler_advance_stack_to_fresh_slot(cs);
    functionSlot = allocate_stack_slot(cs);
    aliasSlot = allocate_stack_slot(cs);
    if (indexSlot == ZR_PARSER_SLOT_NONE ||
        functionSlot == ZR_PARSER_SLOT_NONE ||
        aliasSlot == ZR_PARSER_SLOT_NONE ||
        aliasSlot != functionSlot + 1u ||
        !compiler_register_stack_slot_type_hint(cs, aliasSlot, rightType) ||
        !compiler_register_stack_slot_array_element_alias(
                cs, aliasSlot, arraySlot)) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to reserve inline struct array element destination",
                location);
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    emit_instruction(
            cs,
            create_instruction_2(
                    ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE),
                    (TZrUInt16)aliasSlot,
                    (TZrUInt16)arraySlot,
                    (TZrUInt16)indexSlot));

    arrayPlaceId = compiler_semantic_ir_place_for_slot(
            cs, arraySlot, primary->property->location);
    elementPlaceId = compiler_semantic_ir_project_index(
            cs, arrayPlaceId, indexSlot, memberNode->location);
    if (elementPlaceId == ZR_PLACE_ID_INVALID ||
        !compiler_semantic_ir_bind_slot_to_place(
                cs, aliasSlot, elementPlaceId) ||
        compile_struct_init_expression_into_slot_and_place(
                cs, right, aliasSlot, elementPlaceId) == ZR_PARSER_SLOT_NONE) {
        if (!cs->hasError) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to construct inline struct array element destination",
                    location);
        }
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    cs->lastExpressionSlot = aliasSlot;
    result = ZR_DIRECT_FIELD_CONSTRUCT_SUCCESS;

cleanup:
    if (arrayTypeInitialized) {
        ZrParser_InferredType_Free(cs->state, &arrayType);
    }
    return result;
}

static EZrDirectFieldConstructResult compile_assignment_try_direct_field_construct(
        SZrCompilerState *cs,
        SZrAstNode *left,
        SZrAstNode *right,
        const SZrInferredType *rightType,
        SZrFileRange location) {
    SZrPrimaryExpression *primary;
    SZrAstNode *memberNode;
    SZrMemberExpression *memberExpression;
    SZrInferredType parentType;
    SZrString *parentTypeName;
    SZrString *memberSymbol;
    SZrTypeMemberInfo *memberInfo;
    SZrTypeMemberInfo writeContract;
    TZrUInt32 parentSlot;
    TZrUInt32 memberEntryIndex;
    TZrUInt32 functionSlot;
    TZrUInt32 aliasSlot;
    TZrPlaceId parentPlaceId;
    TZrPlaceId fieldPlaceId;
    TZrBool parentTypeInitialized = ZR_FALSE;
    EZrDirectFieldConstructResult result =
            ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE;

    if (cs == ZR_NULL || left == ZR_NULL || right == ZR_NULL ||
        rightType == ZR_NULL ||
        right->type != ZR_AST_STRUCT_INIT_EXPRESSION ||
        left->type != ZR_AST_PRIMARY_EXPRESSION) {
        return result;
    }
    primary = &left->data.primaryExpression;
    if (primary->property == ZR_NULL || primary->members == ZR_NULL ||
        primary->members->count != 1U) {
        return result;
    }
    parentSlot = assignment_target_direct_local_slot(cs, primary->property);
    memberNode = primary->members->nodes[0U];
    if (parentSlot == ZR_PARSER_SLOT_NONE || memberNode == ZR_NULL ||
        memberNode->type != ZR_AST_MEMBER_EXPRESSION ||
        memberNode->data.memberExpression.computed) {
        return result;
    }
    memberExpression = &memberNode->data.memberExpression;
    memberSymbol = resolve_member_expression_symbol(cs, memberExpression);
    if (memberSymbol == ZR_NULL) {
        return result;
    }

    ZrParser_InferredType_Init(cs->state, &parentType, ZR_VALUE_TYPE_OBJECT);
    parentTypeInitialized = ZR_TRUE;
    if (!ZrParser_ExpressionType_Infer(cs, primary->property, &parentType)) {
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    parentTypeName = get_type_name_from_inferred_type(cs, &parentType);
    memberInfo = parentTypeName != ZR_NULL
                         ? find_compiler_type_member(
                                   cs, parentTypeName, memberSymbol)
                         : ZR_NULL;
    if (memberInfo == ZR_NULL ||
        memberInfo->memberType != ZR_AST_STRUCT_FIELD ||
        (memberInfo->modifierFlags & ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD) != 0U ||
        !compiler_stack_slot_has_direct_inline_frame_storage(cs, parentSlot) ||
        find_type_member_is_const(cs, parentTypeName, memberSymbol)) {
        goto cleanup;
    }

    memset(&writeContract, 0, sizeof(writeContract));
    writeContract.memberType = memberInfo->memberType;
    writeContract.receiverEffect = ZR_CANONICAL_RECEIVER_MUTABLE;
    if (!compiler_validate_receiver_call(
                cs,
                primary->property,
                parentTypeName,
                parentType.ownershipQualifier,
                &writeContract,
                ZR_TRUE,
                location)) {
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    memberEntryIndex = compiler_get_or_add_member_entry_for_type_member(
            cs, memberSymbol, memberInfo, 0U);
    if (memberEntryIndex == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(
                cs, "Failed to register struct field destination", location);
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }

    compiler_advance_stack_to_fresh_slot(cs);
    functionSlot = allocate_stack_slot(cs);
    aliasSlot = allocate_stack_slot(cs);
    if (functionSlot == ZR_PARSER_SLOT_NONE ||
        aliasSlot == ZR_PARSER_SLOT_NONE || aliasSlot != functionSlot + 1U ||
        !compiler_register_stack_slot_type_hint(cs, aliasSlot, rightType) ||
        !compiler_register_stack_slot_field_alias(
                cs, aliasSlot, parentSlot, memberEntryIndex)) {
        ZrParser_Compiler_Error(
                cs, "Failed to reserve inline struct field destination", location);
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    parentPlaceId = compiler_semantic_ir_place_for_slot(
            cs, parentSlot, primary->property->location);
    fieldPlaceId = compiler_semantic_ir_project_field(
            cs,
            parentPlaceId,
            (TZrSymbolId)memberEntryIndex + 1U,
            memberNode->location);
    if (fieldPlaceId == ZR_PLACE_ID_INVALID ||
        !compiler_semantic_ir_bind_slot_to_place(cs, aliasSlot, fieldPlaceId) ||
        compile_struct_init_expression_into_slot_and_place(
                cs, right, aliasSlot, fieldPlaceId) == ZR_PARSER_SLOT_NONE) {
        if (!cs->hasError) {
            ZrParser_Compiler_Error(
                    cs, "Failed to construct inline struct field destination", location);
        }
        result = ZR_DIRECT_FIELD_CONSTRUCT_ERROR;
        goto cleanup;
    }
    cs->lastExpressionSlot = aliasSlot;
    result = ZR_DIRECT_FIELD_CONSTRUCT_SUCCESS;

cleanup:
    if (parentTypeInitialized) {
        ZrParser_InferredType_Free(cs->state, &parentType);
    }
    return result;
}

typedef enum EZrCompoundPropertyAssignmentResult {
    ZR_COMPOUND_PROPERTY_NOT_APPLICABLE = 0,
    ZR_COMPOUND_PROPERTY_SUCCESS,
    ZR_COMPOUND_PROPERTY_ERROR
} EZrCompoundPropertyAssignmentResult;

static EZrCompoundPropertyAssignmentResult compile_assignment_try_compound_property(
        SZrCompilerState *cs,
        SZrAstNode *left,
        SZrAstNode *right,
        const TZrChar *op,
        SZrFileRange location) {
    SZrPrimaryExpression *primary;
    SZrAstNode *lastMemberNode;
    SZrMemberExpression *lastMember;
    SZrString *propertyName;
    SZrAstNode *receiverNode;
    SZrInferredType receiverType;
    SZrString *receiverTypeName;
    SZrString *resolvedRootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    SZrTypeMemberInfo *propertyMember;
    SZrTypeMemberInfo *getterAccessor;
    SZrTypeMemberInfo *setterAccessor;
    EZrInstructionCode compoundOpcode;
    TZrUInt32 objectSlot = ZR_PARSER_SLOT_NONE;
    EZrOwnershipQualifier rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    TZrBool usesSuperLookup = ZR_FALSE;
    TZrUInt32 superReceiverSlot = ZR_PARSER_SLOT_NONE;
    SZrAssignmentInlineStructParentWriteback inlineWritebacks[ZR_ASSIGNMENT_INLINE_STRUCT_WRITEBACK_MAX];
    TZrSize inlineWritebackCount = 0u;
    TZrUInt32 getterResultSlot;
    TZrUInt32 referenceResultSlot = ZR_PARSER_SLOT_NONE;
    TZrUInt32 rightSlot;
    TZrUInt32 resultSlot;
    TZrUInt32 assignmentResultSlot;

    if (cs == ZR_NULL || left == ZR_NULL || right == ZR_NULL || op == ZR_NULL ||
        strcmp(op, "=") == 0 || left->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    primary = &left->data.primaryExpression;
    if (primary->property == ZR_NULL || primary->members == ZR_NULL ||
        primary->members->count == 0u) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    lastMemberNode = primary->members->nodes[primary->members->count - 1u];
    if (lastMemberNode == ZR_NULL ||
        lastMemberNode->type != ZR_AST_MEMBER_EXPRESSION) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    lastMember = &lastMemberNode->data.memberExpression;
    if (lastMember->computed || lastMember->property == ZR_NULL ||
        lastMember->property->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    propertyName = lastMember->property->data.identifier.name;
    if (propertyName == ZR_NULL) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }

    receiverNode = ZrParser_SemanticContext_CreatePrimaryPrefix(
            cs->semanticContext, left, primary->members->count - 1U);
    if (receiverNode == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to retain property receiver", location);
        return ZR_COMPOUND_PROPERTY_ERROR;
    }

    ZrParser_InferredType_Init(cs->state, &receiverType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, receiverNode, &receiverType)) {
        ZrParser_InferredType_Free(cs->state, &receiverType);
        return cs->hasError ? ZR_COMPOUND_PROPERTY_ERROR
                            : ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    receiverTypeName = get_type_name_from_inferred_type(cs, &receiverType);
    ZrParser_InferredType_Free(cs->state, &receiverType);
    if (receiverTypeName == ZR_NULL) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    (void)resolve_expression_root_type(
            cs, receiverNode, &resolvedRootTypeName, &rootIsTypeReference);

    propertyMember = find_compiler_type_member(cs, receiverTypeName, propertyName);
    if (propertyMember == ZR_NULL ||
        propertyMember->memberType != ZR_AST_PROPERTY_DECLARATION) {
        return ZR_COMPOUND_PROPERTY_NOT_APPLICABLE;
    }
    getterAccessor = find_hidden_property_accessor_member(
            cs, receiverTypeName, propertyName, ZR_PROPERTY_ACCESSOR_ROLE_GET);
    setterAccessor = find_hidden_property_accessor_member(
            cs, receiverTypeName, propertyName, ZR_PROPERTY_ACCESSOR_ROLE_SET);
    if (!can_use_property_accessor(rootIsTypeReference, getterAccessor)) {
        ZrParser_Compiler_Error(
                cs, "Property does not declare an accessible getter", location);
        return ZR_COMPOUND_PROPERTY_ERROR;
    }
    if (!can_use_property_accessor(rootIsTypeReference, setterAccessor) &&
        propertyMember->structuredReturnType.referenceAccess ==
                ZR_REFERENCE_ACCESS_NONE) {
        ZrParser_Compiler_Error(
                cs, "Property does not declare an accessible setter", location);
        return ZR_COMPOUND_PROPERTY_ERROR;
    }
    if (propertyMember->structuredReturnType.referenceAccess ==
                ZR_REFERENCE_ACCESS_READONLY) {
        ZrParser_Compiler_Error(
                cs, "Cannot assign through a ref readonly property", location);
        return ZR_COMPOUND_PROPERTY_ERROR;
    }

    compoundOpcode = compile_assignment_select_compound_opcode(
            cs, op, left, right);
    if (cs->hasError || compoundOpcode == ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        return ZR_COMPOUND_PROPERTY_ERROR;
    }
    if (!compile_assignment_target_member_prefix(
                cs,
                primary,
                ZR_TRUE,
                ZR_PARSER_SLOT_NONE,
                &objectSlot,
                &receiverTypeName,
                &rootIsTypeReference,
                &rootOwnershipQualifier,
                &usesSuperLookup,
                &superReceiverSlot,
                inlineWritebacks,
                ZR_ARRAY_COUNT(inlineWritebacks),
                &inlineWritebackCount)) {
        return ZR_COMPOUND_PROPERTY_ERROR;
    }

    getterResultSlot = allocate_stack_slot(cs);
    if (propertyMember->structuredReturnType.referenceAccess !=
        ZR_REFERENCE_ACCESS_NONE) {
        referenceResultSlot = getterResultSlot;
        getterResultSlot = ZR_PARSER_SLOT_NONE;
    }
    if (usesSuperLookup) {
        /* The setter needs the prototype again. */
        if (!emit_super_property_getter_call(
                    cs,
                    referenceResultSlot != ZR_PARSER_SLOT_NONE ? referenceResultSlot : getterResultSlot,
                    objectSlot,
                    superReceiverSlot,
                    propertyMember,
                    getterAccessor,
                    location)) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
    } else {
        if (!emit_property_getter_call(
                    cs,
                    referenceResultSlot != ZR_PARSER_SLOT_NONE
                            ? referenceResultSlot
                            : getterResultSlot,
                    objectSlot,
                    assignment_target_direct_local_slot(
                            cs, primary->property) != ZR_PARSER_SLOT_NONE
                            ? assignment_target_direct_local_slot(
                                      cs, primary->property)
                            : objectSlot,
                    receiverTypeName,
                    propertyName,
                    propertyMember,
                    getterAccessor,
                    location)) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
    }
    if (referenceResultSlot != ZR_PARSER_SLOT_NONE) {
        /* The call gives back the slots after its result, so a slot reserved before it would be used again. */
        getterResultSlot = allocate_stack_slot(cs);
        if (!compiler_property_reference_load(
                    cs, referenceResultSlot, getterResultSlot, location)) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
    }

    ZrParser_Expression_Compile(cs, right);
    rightSlot = cs->lastExpressionSlot;
    if (cs->hasError || rightSlot == ZR_PARSER_SLOT_NONE) {
        if (!cs->hasError) {
            ZrParser_Compiler_Error(
                    cs, "Assignment expression did not produce a value", right->location);
        }
        return ZR_COMPOUND_PROPERTY_ERROR;
    }
    compile_assignment_convert_operand(cs, op, left, right, rightSlot);

    resultSlot = allocate_stack_slot(cs);
    emit_instruction(
            cs,
            create_instruction_2(
                    compoundOpcode,
                    ZR_COMPILE_SLOT_U16(resultSlot),
                    ZR_COMPILE_SLOT_U16(getterResultSlot),
                    ZR_COMPILE_SLOT_U16(rightSlot)));
    if (referenceResultSlot != ZR_PARSER_SLOT_NONE) {
        if (!compiler_property_reference_store(
                    cs, referenceResultSlot, resultSlot, location)) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
        assignmentResultSlot = resultSlot;
    } else if (usesSuperLookup) {
        /* The arguments of the call follow the prototype, so it needs the top slot. */
        const TZrUInt32 callSlot = allocate_stack_slot(cs);

        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(SET_STACK), ZR_COMPILE_SLOT_U16(callSlot), (TZrInt32)objectSlot));
        if (!emit_super_accessor_call_from_prototype(
                    cs,
                    callSlot,
                    superReceiverSlot,
                    setterAccessor->name,
                    &resultSlot,
                    1u,
                    location)) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
        assignmentResultSlot = resultSlot;
    } else {
        assignmentResultSlot = emit_property_setter_call(
                cs,
                objectSlot,
                receiverTypeName,
                propertyName,
                setterAccessor,
                resultSlot,
                location);
        if (assignmentResultSlot == ZR_PARSER_SLOT_NONE) {
            return ZR_COMPOUND_PROPERTY_ERROR;
        }
    }
    if (!emit_assignment_inline_struct_writebacks(
                cs, inlineWritebacks, inlineWritebackCount)) {
        return ZR_COMPOUND_PROPERTY_ERROR;
    }
    cs->lastExpressionSlot = assignmentResultSlot;
    return ZR_COMPOUND_PROPERTY_SUCCESS;
}

/* The value of `a += b` is the new value of a. It replaces b in its slot, which outlives the other slots of the
 * assignment. */
static void keep_compound_assignment_value(SZrCompilerState *cs,
                                           TZrBool valueIsUsed,
                                           TZrUInt32 rightSlot,
                                           TZrUInt32 resultSlot) {
    if (valueIsUsed) {
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              ZR_COMPILE_SLOT_U16(rightSlot),
                                              (TZrInt32)resultSlot));
    }
}

/* Compiles the assignment. outValueSlot receives the slot of the assigned value, or keeps ZR_PARSER_SLOT_NONE when
 * lastExpressionSlot is already right. */
static void compile_assignment(SZrCompilerState *cs,
                               SZrAstNode *node,
                               TZrBool valueIsUsed,
                               TZrUInt32 *outValueSlot) {
    EZrInstructionCode assignmentConversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    TZrBool assignmentKeepsNull = ZR_FALSE;
    SZrTypeBinding identifierWriteBinding;
    SZrInferredType leftType;
    SZrInferredType rightType;
    TZrBool hasIdentifierWriteBinding = ZR_FALSE;
    TZrBool hasCompatibleSimpleAssignment = ZR_FALSE;
    TZrBool useDirectInlineRightSlot = ZR_FALSE;
    TZrBool isImmutableFieldInitialization = ZR_FALSE;
    TZrUInt32 directInlineRightSlot = ZR_PARSER_SLOT_NONE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_ASSIGNMENT_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected assignment expression", node->location);
        return;
    }
    
    const TZrChar *op = node->data.assignmentExpression.op.op;
    SZrAstNode *left = node->data.assignmentExpression.left;
    SZrAstNode *right = node->data.assignmentExpression.right;
    memset(&identifierWriteBinding, 0, sizeof(identifierWriteBinding));

    ZrParser_InferredType_Init(cs->state, &leftType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &rightType, ZR_VALUE_TYPE_OBJECT);
    if (strcmp(op, "=") == 0) {
        TZrBool hasLeftType =
                compile_assignment_capture_identifier_binding(cs,
                                                              left,
                                                              &leftType,
                                                              &identifierWriteBinding);
        if (hasLeftType) {
            hasIdentifierWriteBinding = ZR_TRUE;
        }
        if ((hasLeftType || ZrParser_ExpressionType_Infer(cs, left, &leftType)) &&
            ZrParser_ExpressionType_Infer(cs, right, &rightType)) {
            if (left != ZR_NULL &&
                left->type == ZR_AST_PRIMARY_EXPRESSION &&
                leftType.referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
                leftType.referenceAccess = ZR_REFERENCE_ACCESS_NONE;
            }
            if (leftType.referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                rightType.referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
                (void)compiler_expression_consume_auto_loaded_property_reference(
                        right, &rightType);
            }
            if (hasLeftType) {
                type_inference_select_assignment_target_type(cs, &identifierWriteBinding, &rightType, &leftType);
            }
            if (!ZrParser_AssignmentCompatibility_Check(cs, &leftType, &rightType, node->location)) {
                ZrParser_InferredType_Free(cs->state, &leftType);
                ZrParser_InferredType_Free(cs->state, &rightType);
                return;
            }
            assignmentConversionOpcode =
                    type_inference_set_target_and_select_conversion(right, &rightType, &leftType);
            assignmentKeepsNull = conversion_keeps_null(&rightType, &leftType);
            hasCompatibleSimpleAssignment = ZR_TRUE;
            if (assignmentConversionOpcode == ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
                useDirectInlineRightSlot =
                        compile_expression_try_get_inline_union_identifier_slot_for_type(cs,
                                                                                         right,
                                                                                         &leftType,
                                                                                         &directInlineRightSlot);
            }
        }
    }
    if (hasCompatibleSimpleAssignment && !valueIsUsed &&
        assignmentConversionOpcode == ZR_INSTRUCTION_ENUM(ENUM_MAX) &&
        right->type == ZR_AST_STRUCT_INIT_EXPRESSION) {
        EZrDirectFieldConstructResult directResult = ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE;
        /* Array elements have their own indirect-place construction contract. */
        if (left->type == ZR_AST_PRIMARY_EXPRESSION) {
            SZrPrimaryExpression *primary = &left->data.primaryExpression;
            if (primary->property != ZR_NULL && primary->members != ZR_NULL && primary->members->count == 1u) {
                SZrAstNode *member = primary->members->nodes[0u];
                if (member != ZR_NULL && member->type == ZR_AST_MEMBER_EXPRESSION &&
                    member->data.memberExpression.computed) {
                    directResult = compile_assignment_try_direct_array_element_construct(
                            cs, primary, member, right, &rightType, node->location);
                }
            }
        }
        if (directResult == ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE) {
            directResult = compile_assignment_try_direct_field_construct(
                    cs, left, right, &rightType, node->location);
        }
        if (directResult != ZR_DIRECT_FIELD_CONSTRUCT_NOT_APPLICABLE) {
            ZrParser_InferredType_Free(cs->state, &leftType);
            ZrParser_InferredType_Free(cs->state, &rightType);
            return;
        }
    }
    ZrParser_InferredType_Free(cs->state, &leftType);
    ZrParser_InferredType_Free(cs->state, &rightType);

    if (strcmp(op, "=") != 0) {
        EZrCompoundPropertyAssignmentResult propertyResult =
                compile_assignment_try_compound_property(
                        cs, left, right, op, node->location);
        if (propertyResult != ZR_COMPOUND_PROPERTY_NOT_APPLICABLE) {
            return;
        }
    }
    
    // 编译右值
    EZrInstructionCode compoundAssignmentOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    TZrUInt32 rightSlot = directInlineRightSlot;
    if (!useDirectInlineRightSlot) {
        ZrParser_Expression_Compile(cs, right);
        rightSlot = cs->lastExpressionSlot;
    }
    if (!cs->hasError && rightSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Assignment expression did not produce a value", right->location);
        return;
    }
    if (!cs->hasError && assignmentConversionOpcode != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        emit_value_conversion(cs, rightSlot, rightSlot, assignmentConversionOpcode, assignmentKeepsNull);
    }
    *outValueSlot = rightSlot;
    if (!cs->hasError && strcmp(op, "=") != 0) {
        compoundAssignmentOpcode = compile_assignment_select_compound_opcode(cs, op, left, right);
        compile_assignment_convert_operand(cs, op, left, right, rightSlot);
    }
    
    // 处理左值（标识符）
    if (left->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *name = left->data.identifier.name;
        
        // 检查是否是 const 函数参数
        if (is_const_variable(cs, name, &cs->constParameters)) {
            compile_assignment_report_const(
                    cs,
                    ZR_CONST_ASSIGNMENT_TARGET_PARAMETER,
                    name,
                    node->location,
                    hasIdentifierWriteBinding &&
                            identifierWriteBinding.hasDeclarationRange
                            ? identifierWriteBinding.declarationRange
                            : left->location);
            return;
        }
        
        // 检查是否是 const 局部变量
        if (is_const_variable(cs, name, &cs->constLocalVars)) {
            compile_assignment_report_const(
                    cs,
                    ZR_CONST_ASSIGNMENT_TARGET_LOCAL,
                    name,
                    node->location,
                    hasIdentifierWriteBinding &&
                            identifierWriteBinding.hasDeclarationRange
                            ? identifierWriteBinding.declarationRange
                            : left->location);
            return;
        }

        if (!hasIdentifierWriteBinding) {
            hasIdentifierWriteBinding =
                    compile_assignment_capture_identifier_binding(cs,
                                                                  left,
                                                                  ZR_NULL,
                                                                  &identifierWriteBinding);
        }
        
        TZrUInt32 localVarIndex = find_local_var_with_context(
                cs, name, left->data.identifier.syntaxContext);
        
        if (localVarIndex != ZR_PARSER_SLOT_NONE) {
            // 简单赋值
            if (strcmp(op, "=") == 0) {
                if (!compiler_semantic_ir_lower_store(
                            cs, localVarIndex, rightSlot, left->location)) {
                    ZrParser_Compiler_Error(
                            cs, "Failed to lower store through pre-execution Semantic IR", left->location);
                    return;
                }
                /* Assigning through a parameter reference changes its
                 * referent, not the declared parameter binding or role. */
                if (!compiler_stack_slot_is_reference_parameter(cs, localVarIndex)) {
                    update_identifier_assignment_type_environment(cs, name, right);
                }
                compile_assignment_record_identifier_write_fact(cs,
                                                                left,
                                                                hasIdentifierWriteBinding,
                                                                &identifierWriteBinding);
            } else {
                // 复合赋值：先读取左值，执行运算，再赋值
                TZrUInt32 leftSlot = allocate_stack_slot(cs);
                if (!compiler_semantic_ir_lower_load(
                            cs, localVarIndex, leftSlot, left->location)) {
                    ZrParser_Compiler_Error(
                            cs, "Failed to lower load through pre-execution Semantic IR", left->location);
                    return;
                }
                
                TZrUInt32 resultSlot = allocate_stack_slot(cs);
                TZrInstruction opInst = create_instruction_2(
                        compoundAssignmentOpcode,
                        ZR_COMPILE_SLOT_U16(resultSlot),
                        ZR_COMPILE_SLOT_U16(leftSlot),
                        ZR_COMPILE_SLOT_U16(rightSlot));
                emit_instruction(cs, opInst);
                keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);
                
                // 赋值
                if (!compiler_semantic_ir_lower_store(
                            cs, localVarIndex, resultSlot, left->location)) {
                    ZrParser_Compiler_Error(
                            cs, "Failed to lower store through pre-execution Semantic IR", left->location);
                    return;
                }
                compile_assignment_record_identifier_write_fact(cs,
                                                                left,
                                                                hasIdentifierWriteBinding,
                                                                &identifierWriteBinding);
            }
        } else {
            // 查找闭包变量
            TZrUInt32 closureVarIndex = find_closure_var_with_context(
                    cs, name, left->data.identifier.syntaxContext);
            if (closureVarIndex != ZR_PARSER_INDEX_NONE) {
                // 获取闭包变量信息以检查 inStack 标志
                SZrFunctionClosureVariable *closureVar = (SZrFunctionClosureVariable *)ZrCore_Array_Get(&cs->closureVars, closureVarIndex);
                TZrBool useUpval = (closureVar != ZR_NULL && closureVar->inStack);
                
                // 闭包变量：根据 inStack 标志选择使用 SET_CLOSURE 还是 SETUPVAL
                // 简单赋值
                if (strcmp(op, "=") == 0) {
                    if (useUpval) {
                        // SETUPVAL 格式: operandExtra = sourceSlot, operand1[0] = closureVarIndex, operand1[1] = 0
                        TZrInstruction setUpvalInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SETUPVAL), (TZrUInt16)rightSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, setUpvalInst);
                    } else {
                        // SET_CLOSURE 格式: operandExtra = sourceSlot, operand1[0] = closureVarIndex, operand1[1] = 0
                        TZrInstruction setClosureInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_CLOSURE), (TZrUInt16)rightSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, setClosureInst);
                    }
                    update_identifier_assignment_type_environment(cs, name, right);
                    compile_assignment_record_identifier_write_fact(cs,
                                                                    left,
                                                                    hasIdentifierWriteBinding,
                                                                    &identifierWriteBinding);
                } else {
                    // 复合赋值：先读取，执行运算，再写入
                    TZrUInt32 leftSlot = allocate_stack_slot(cs);
                    if (useUpval) {
                        TZrInstruction getUpvalInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GETUPVAL), (TZrUInt16)leftSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, getUpvalInst);
                    } else {
                        TZrInstruction getClosureInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_CLOSURE), (TZrUInt16)leftSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, getClosureInst);
                    }
                    
                    TZrUInt32 resultSlot = allocate_stack_slot(cs);
                    TZrInstruction opInst = create_instruction_2(
                            compoundAssignmentOpcode,
                            ZR_COMPILE_SLOT_U16(resultSlot),
                            ZR_COMPILE_SLOT_U16(leftSlot),
                            ZR_COMPILE_SLOT_U16(rightSlot));
                    emit_instruction(cs, opInst);
                    keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);
                    
                    // 写入闭包变量
                    if (useUpval) {
                        TZrInstruction setUpvalInst2 = create_instruction_2(ZR_INSTRUCTION_ENUM(SETUPVAL), (TZrUInt16)resultSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, setUpvalInst2);
                    } else {
                        TZrInstruction setClosureInst2 = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_CLOSURE), (TZrUInt16)resultSlot, (TZrUInt16)closureVarIndex, 0);
                        emit_instruction(cs, setClosureInst2);
                    }
                    compile_assignment_record_identifier_write_fact(cs,
                                                                    left,
                                                                    hasIdentifierWriteBinding,
                                                                    &identifierWriteBinding);
                    
                    // 释放临时栈槽
                    ZrParser_Compiler_TrimStackBy(cs, 2); // leftSlot 和 resultSlot
                }
                return;
            }
            
            // 尝试作为全局变量访问（使用 GET_GLOBAL + SET_MEMBER）
            // 1. 获取全局对象（zr 对象）
            TZrUInt32 globalSlot = allocate_stack_slot(cs);
            TZrInstruction getGlobalInst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_GLOBAL), (TZrUInt16)globalSlot, 0);
            emit_instruction(cs, getGlobalInst);
            TZrUInt32 memberId = compiler_get_or_add_member_entry(cs, name);
            
            // 对于复合赋值，需要先读取值，执行运算，再写入
            if (strcmp(op, "=") != 0) {
                // 读取全局变量值
                TZrUInt32 leftSlot = allocate_stack_slot(cs);
                TZrInstruction getTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), (TZrUInt16)leftSlot, (TZrUInt16)globalSlot, (TZrUInt16)memberId);
                emit_instruction(cs, getTableInst);
                
                TZrUInt32 resultSlot = allocate_stack_slot(cs);
                TZrInstruction opInst = create_instruction_2(
                        compoundAssignmentOpcode,
                        ZR_COMPILE_SLOT_U16(resultSlot),
                        ZR_COMPILE_SLOT_U16(leftSlot),
                        ZR_COMPILE_SLOT_U16(rightSlot));
                emit_instruction(cs, opInst);
                keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);
                
                TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER), (TZrUInt16)resultSlot, (TZrUInt16)globalSlot, (TZrUInt16)memberId);
                emit_instruction(cs, setTableInst);
                compile_assignment_record_identifier_write_fact(cs,
                                                                left,
                                                                hasIdentifierWriteBinding,
                                                                &identifierWriteBinding);
                
                // 释放临时栈槽
                ZrParser_Compiler_TrimStackBy(cs, 2); // leftSlot, globalSlot (resultSlot 会被保留)
            } else {
                TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER), (TZrUInt16)rightSlot, (TZrUInt16)globalSlot, (TZrUInt16)memberId);
                emit_instruction(cs, setTableInst);
                update_identifier_assignment_type_environment(cs, name, right);
                compile_assignment_record_identifier_write_fact(cs,
                                                                left,
                                                                hasIdentifierWriteBinding,
                                                                &identifierWriteBinding);
                
                // 释放临时栈槽
                ZrParser_Compiler_TrimStackBy(cs, 1); // globalSlot
            }
        }
    } else {
        // 处理成员访问等复杂左值
        // 支持 obj.prop = value 和 arr[index] = value
        // 注意：成员访问在 primary expression 中处理，这里需要处理 primary expression 作为左值
        if (left->type == ZR_AST_PRIMARY_EXPRESSION) {
            SZrPrimaryExpression *primary = &left->data.primaryExpression;
            
            // 检查是否是成员访问（members 数组不为空且最后一个成员是 MemberExpression）
            if (primary->members != ZR_NULL && primary->members->count > 0) {
                SZrAstNode *lastMember = primary->members->nodes[primary->members->count - 1];
                if (lastMember != ZR_NULL && lastMember->type == ZR_AST_MEMBER_EXPRESSION) {
                    // 编译整个 primary expression 以获取对象和键
                    if (primary->property != ZR_NULL) {
                        TZrUInt32 objSlot = ZR_PARSER_SLOT_NONE;
                        SZrString *rootTypeName = ZR_NULL;
                        TZrBool rootIsTypeReference = ZR_FALSE;
                        EZrOwnershipQualifier rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                        TZrBool rootUsesSuperLookup = ZR_FALSE;
                        TZrUInt32 superReceiverSlot = ZR_PARSER_SLOT_NONE;
                        SZrAssignmentInlineStructParentWriteback inlineWritebacks[ZR_ASSIGNMENT_INLINE_STRUCT_WRITEBACK_MAX];
                        TZrSize inlineWritebackCount = 0u;

                        if (!compile_assignment_target_member_prefix(cs,
                                                                     primary,
                                                                     ZR_FALSE,
                                                                     rightSlot,
                                                                     &objSlot,
                                                                     &rootTypeName,
                                                                     &rootIsTypeReference,
                                                                     &rootOwnershipQualifier,
                                                                     &rootUsesSuperLookup,
                                                                     &superReceiverSlot,
                                                                     inlineWritebacks,
                                                                     ZR_ARRAY_COUNT(inlineWritebacks),
                                                                     &inlineWritebackCount)) {
                            return;
                        }

                        if (!rootIsTypeReference) {
                            SZrTypeMemberInfo writeContract;
                            memset(&writeContract, 0, sizeof(writeContract));
                            writeContract.memberType = ZR_AST_CLASS_FIELD;
                            writeContract.receiverEffect =
                                    ZR_CANONICAL_RECEIVER_MUTABLE;
                            if (!compiler_validate_receiver_call(
                                        cs,
                                        primary->property,
                                        rootTypeName,
                                        rootOwnershipQualifier,
                                        &writeContract,
                                        ZR_TRUE,
                                        node->location)) {
                                return;
                            }
                        }

                        // 处理成员访问链，获取最后一个成员访问的键
                        SZrMemberExpression *memberExpr = &lastMember->data.memberExpression;
                        if (memberExpr->property != ZR_NULL) {
                            if (memberExpr->computed &&
                                compile_type_has_protocol_mask(
                                        cs,
                                        rootTypeName,
                                        ZR_PROTOCOL_BIT(
                                                ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_READONLY))) {
                                ZrParser_Compiler_Error(
                                        cs,
                                        "Cannot assign through a read-only contiguous view",
                                        node->location);
                                return;
                            }
                            TZrBool targetsThis = ZR_FALSE;

                            if (primary->property != ZR_NULL &&
                                primary->property->type == ZR_AST_IDENTIFIER_LITERAL &&
                                primary->property->data.identifier.name != ZR_NULL) {
                                TZrNativeString objNameStr =
                                        ZrCore_String_GetNativeStringShort(primary->property->data.identifier.name);
                                targetsThis = objNameStr != ZR_NULL && strcmp(objNameStr, "this") == 0;
                            }
                            if (targetsThis && rootTypeName == ZR_NULL &&
                                cs->currentTypeName != ZR_NULL) {
                                rootTypeName = cs->currentTypeName;
                            }

                            if (!memberExpr->computed && memberExpr->property->type == ZR_AST_IDENTIFIER_LITERAL) {
                                SZrString *fieldName = memberExpr->property->data.identifier.name;
                                if (fieldName != ZR_NULL && rootTypeName != ZR_NULL &&
                                    find_type_member_is_const(cs, rootTypeName, fieldName)) {
                                    SZrTypeMemberInfo *constMember =
                                            find_compiler_type_member(
                                                    cs,
                                                    rootTypeName,
                                                    fieldName);
                                    SZrFileRange declarationRange =
                                            constMember != ZR_NULL &&
                                                    constMember->declarationNode != ZR_NULL
                                                    ? constMember->declarationNode->location
                                                    : memberExpr->property->location;

                                    if (rootIsTypeReference) {
                                        compile_assignment_report_const(
                                                cs,
                                                ZR_CONST_ASSIGNMENT_TARGET_STATIC_FIELD,
                                                fieldName,
                                                node->location,
                                                declarationRange);
                                        return;
                                    }

                                    if (!targetsThis ||
                                        cs->initializationPhase ==
                                                ZR_COMPILER_INITIALIZATION_NONE) {
                                        compile_assignment_report_const(
                                                cs,
                                                ZR_CONST_ASSIGNMENT_TARGET_INSTANCE_FIELD,
                                                fieldName,
                                                node->location,
                                                declarationRange);
                                        return;
                                    }

                                    if (!compiler_record_constructor_const_field_assignment(cs,
                                                                                           fieldName,
                                                                                           op,
                                                                                           node->location)) {
                                        return;
                                    }
                                    isImmutableFieldInitialization = ZR_TRUE;
                                }

                                SZrTypeMemberInfo *setterAccessor = ZR_NULL;
                                if (!rootIsTypeReference && targetsThis &&
                                    cs->initializationPhase !=
                                            ZR_COMPILER_INITIALIZATION_NONE) {
                                    setterAccessor = find_hidden_property_accessor_member(
                                            cs,
                                            rootTypeName,
                                            fieldName,
                                            ZR_PROPERTY_ACCESSOR_ROLE_INIT);
                                }
                                if (setterAccessor == ZR_NULL) {
                                    setterAccessor = find_hidden_property_accessor_member(
                                            cs,
                                            rootTypeName,
                                            fieldName,
                                            ZR_PROPERTY_ACCESSOR_ROLE_SET);
                                }
                                if (can_use_property_accessor(rootIsTypeReference, setterAccessor)) {
                                    if (strcmp(op, "=") != 0) {
                                        ZrParser_Compiler_Error(cs,
                                                        "Compound assignment to property accessors is not supported yet",
                                                        node->location);
                                        return;
                                    }

                                    if (rootUsesSuperLookup) {
                                        TZrUInt32 setterArgSlot = rightSlot;
                                        if (!emit_super_accessor_call_from_prototype(cs,
                                                                                     objSlot,
                                                                                     superReceiverSlot,
                                                                                     setterAccessor->name,
                                                                                     &setterArgSlot,
                                                                                     1,
                                                                                     node->location)) {
                                            return;
                                        }
                                    } else if (emit_property_setter_call(cs,
                                                                         objSlot,
                                                                         rootTypeName,
                                                                         fieldName,
                                                                         setterAccessor,
                                                                         rightSlot,
                                                                         node->location) == ZR_PARSER_SLOT_NONE) {
                                        return;
                                    }
                                    if (primary->members != ZR_NULL && primary->members->count == 1u &&
                                        assignment_field_type_is_inline_struct(cs, rootTypeName)) {
                                        TZrUInt32 localSlot = rootUsesSuperLookup
                                                                      ? superReceiverSlot
                                                                      : assignment_target_direct_local_slot(cs, primary->property);
                                        TZrUInt32 receiverSlot = rootUsesSuperLookup ? superReceiverSlot : objSlot;
                                        if (localSlot != ZR_PARSER_SLOT_NONE && localSlot != receiverSlot &&
                                            !compiler_semantic_ir_lower_store(cs, localSlot, receiverSlot, node->location)) {
                                            ZrParser_Compiler_Error(cs, "Failed to lower property receiver writeback", node->location);
                                            return;
                                        }
                                    }
                                    if (!emit_assignment_inline_struct_writebacks(cs, inlineWritebacks, inlineWritebackCount)) {
                                        return;
                                    }
                                    return;
                                }


                                {
                                    SZrTypeMemberInfo *propertyMember =
                                            find_compiler_type_member(
                                                    cs, rootTypeName, fieldName);
                                    if (propertyMember != ZR_NULL &&
                                        propertyMember->memberType ==
                                                ZR_AST_PROPERTY_DECLARATION) {
                                        SZrTypeMemberInfo *getterAccessor =
                                                find_hidden_property_accessor_member(
                                                        cs,
                                                        rootTypeName,
                                                        fieldName,
                                                        ZR_PROPERTY_ACCESSOR_ROLE_GET);
                                        if (propertyMember->structuredReturnType.referenceAccess ==
                                                    ZR_REFERENCE_ACCESS_WRITABLE &&
                                            can_use_property_accessor(
                                                    rootIsTypeReference,
                                                    getterAccessor)) {
                                            TZrUInt32 referenceSlot =
                                                    allocate_stack_slot(cs);
                                            if (!(rootUsesSuperLookup
                                                    ? emit_super_property_getter_call(
                                                              cs,
                                                              referenceSlot,
                                                              objSlot,
                                                              superReceiverSlot,
                                                              propertyMember,
                                                              getterAccessor,
                                                              node->location)
                                                    : emit_property_getter_call(
                                                    cs,
                                                    referenceSlot,
                                                    objSlot,
                                                    assignment_target_direct_local_slot(
                                                            cs, primary->property) !=
                                                                    ZR_PARSER_SLOT_NONE
                                                            ? assignment_target_direct_local_slot(
                                                                      cs, primary->property)
                                                            : objSlot,
                                                    rootTypeName,
                                                    fieldName,
                                                    propertyMember,
                                                    getterAccessor,
                                                    node->location)) ||
                                                !compiler_property_reference_store(
                                                        cs,
                                                        referenceSlot,
                                                        rightSlot,
                                                        node->location)) {
                                                return;
                                            }
                                            cs->lastExpressionSlot = rightSlot;
                                            return;
                                        }
                                        if (propertyMember->structuredReturnType.referenceAccess ==
                                            ZR_REFERENCE_ACCESS_READONLY) {
                                            ZrParser_Compiler_Error(
                                                    cs,
                                                    "Cannot assign through a ref readonly property",
                                                    node->location);
                                            return;
                                        }
                                        ZrParser_Compiler_Error(
                                                cs,
                                                "Property does not declare an accessible setter",
                                                node->location);
                                        return;
                                    }
                                }
                            }
                            
                            if (!memberExpr->computed) {
                                SZrString *memberSymbol = resolve_member_expression_symbol(cs, memberExpr);
                                SZrTypeMemberInfo *typeMember =
                                        (rootTypeName != ZR_NULL && memberSymbol != ZR_NULL)
                                                ? find_compiler_type_member(cs, rootTypeName, memberSymbol)
                                                : ZR_NULL;
                                TZrBool declaredCurrentTypeField =
                                        (typeMember == ZR_NULL && rootTypeName != ZR_NULL && memberSymbol != ZR_NULL)
                                                ? find_current_type_field_metadata(cs,
                                                                                   rootTypeName,
                                                                                   memberSymbol,
                                                                                   ZR_NULL,
                                                                                   ZR_NULL)
                                                : ZR_FALSE;

                                if (typeMember != ZR_NULL || declaredCurrentTypeField) {
                                    TZrUInt32 receiverSlotForWrite = objSlot;
                                    TZrUInt32 memberId = compiler_get_or_add_member_entry_for_type_member(cs,
                                                                                                          memberSymbol,
                                                                                                          typeMember,
                                                                                                          isImmutableFieldInitialization
                                                                                                                  ? ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE
                                                                                                                  : 0u);

                                    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
                                        ZrParser_Compiler_Error(cs, "Failed to register assignment member symbol", node->location);
                                        return;
                                    }

                                    if (primary->members != ZR_NULL && primary->members->count == 1) {
                                        TZrUInt32 directLocalSlot =
                                                assignment_target_direct_local_slot(cs, primary->property);
                                        if (directLocalSlot != ZR_PARSER_SLOT_NONE) {
                                            receiverSlotForWrite = directLocalSlot;
                                        }
                                    }

                                    if (strcmp(op, "=") == 0) {
                                        if (!emit_member_slot_set(
                                                    cs,
                                                    rightSlot,
                                                    receiverSlotForWrite,
                                                    memberId,
                                                    node->location)) {
                                            return;
                                        }
                                        if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                      inlineWritebacks,
                                                                                      inlineWritebackCount)) {
                                            return;
                                        }
                                    } else {
                                        TZrUInt32 leftValueSlot = allocate_stack_slot(cs);
                                        if (!emit_member_slot_get(
                                                    cs,
                                                    leftValueSlot,
                                                    receiverSlotForWrite,
                                                    memberId,
                                                    node->location)) {
                                            return;
                                        }

                                        TZrUInt32 resultSlot = allocate_stack_slot(cs);
                                        TZrInstruction opInst = create_instruction_2(
                                                compoundAssignmentOpcode,
                                                ZR_COMPILE_SLOT_U16(resultSlot),
                                                ZR_COMPILE_SLOT_U16(leftValueSlot),
                                                ZR_COMPILE_SLOT_U16(rightSlot));
                                        emit_instruction(cs, opInst);
                                        keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);

                                        if (!emit_member_slot_set(
                                                    cs,
                                                    resultSlot,
                                                    receiverSlotForWrite,
                                                    memberId,
                                                    node->location)) {
                                            return;
                                        }
                                        if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                      inlineWritebacks,
                                                                                      inlineWritebackCount)) {
                                            return;
                                        }

                                        ZrParser_Compiler_TrimStackBy(cs, 2); // leftValueSlot 和 resultSlot
                                    }
                                } else {
                                    TZrUInt32 keyTargetSlot =
                                            compile_assignment_safe_member_key_target_slot(cs, objSlot + 1, rightSlot);
                                    TZrUInt32 keySlot = compile_member_key_into_slot(cs, memberExpr, keyTargetSlot);
                                    if (keySlot == ZR_PARSER_SLOT_NONE) {
                                        return;
                                    }

                                    if (strcmp(op, "=") == 0) {
                                        TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX), (TZrUInt16)rightSlot, (TZrUInt16)objSlot, (TZrUInt16)keySlot);
                                        emit_instruction(cs, setTableInst);
                                        if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                      inlineWritebacks,
                                                                                      inlineWritebackCount)) {
                                            return;
                                        }
                                    } else {
                                        TZrUInt32 leftValueSlot = allocate_stack_slot(cs);
                                        TZrInstruction getTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_BY_INDEX), (TZrUInt16)leftValueSlot, (TZrUInt16)objSlot, (TZrUInt16)keySlot);
                                        emit_instruction(cs, getTableInst);

                                        TZrUInt32 resultSlot = allocate_stack_slot(cs);
                                        TZrInstruction opInst = create_instruction_2(
                                                compoundAssignmentOpcode,
                                                ZR_COMPILE_SLOT_U16(resultSlot),
                                                ZR_COMPILE_SLOT_U16(leftValueSlot),
                                                ZR_COMPILE_SLOT_U16(rightSlot));
                                        emit_instruction(cs, opInst);
                                        keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);

                                        TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX), (TZrUInt16)resultSlot, (TZrUInt16)objSlot, (TZrUInt16)keySlot);
                                        emit_instruction(cs, setTableInst);
                                        if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                      inlineWritebacks,
                                                                                      inlineWritebackCount)) {
                                            return;
                                        }

                                        ZrParser_Compiler_TrimStackBy(cs, 2); // leftValueSlot 和 resultSlot
                                    }

                                    ZrParser_Compiler_TrimStackBy(cs, 1); // keySlot
                                }
                            } else {
                                TZrUInt32 keyTargetSlot =
                                        compile_assignment_safe_member_key_target_slot(cs, objSlot + 1, rightSlot);
                                TZrUInt32 keySlot = compile_member_key_into_slot(cs, memberExpr, keyTargetSlot);
                                if (keySlot == ZR_PARSER_SLOT_NONE) {
                                    return;
                                }

                                if (strcmp(op, "=") == 0) {
                                    EZrCompilerContiguousViewLoweringResult loweringResult =
                                            compiler_contiguous_view_lower_index_set(
                                                    cs,
                                                    rootTypeName,
                                                    objSlot,
                                                    keySlot,
                                                    memberExpr->property,
                                                    rightSlot,
                                                    node->location);
                                    if (loweringResult ==
                                            ZR_COMPILER_CONTIGUOUS_VIEW_ERROR) {
                                        if (!cs->hasError) {
                                            ZrParser_Compiler_Error(
                                                    cs,
                                                    "Failed to lower contiguous view index assignment",
                                                    node->location);
                                        }
                                        return;
                                    }
                                    if (loweringResult ==
                                            ZR_COMPILER_CONTIGUOUS_VIEW_NOT_APPLICABLE) {
                                        TZrInstruction setTableInst = create_instruction_2(
                                                ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                                (TZrUInt16)rightSlot,
                                                (TZrUInt16)objSlot,
                                                (TZrUInt16)keySlot);
                                        emit_instruction(cs, setTableInst);
                                    }
                                    if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                  inlineWritebacks,
                                                                                  inlineWritebackCount)) {
                                        return;
                                    }
                                } else {
                                    TZrUInt32 leftValueSlot = allocate_stack_slot(cs);
                                    EZrCompilerContiguousViewLoweringResult getLoweringResult =
                                            compiler_contiguous_view_lower_index_get(
                                                    cs,
                                                    rootTypeName,
                                                    objSlot,
                                                    keySlot,
                                                    memberExpr->property,
                                                    leftValueSlot,
                                                    node->location);
                                    if (getLoweringResult ==
                                            ZR_COMPILER_CONTIGUOUS_VIEW_ERROR) {
                                        if (!cs->hasError) {
                                            ZrParser_Compiler_Error(
                                                    cs,
                                                    "Failed to lower contiguous view index read",
                                                    node->location);
                                        }
                                        return;
                                    }
                                    if (getLoweringResult ==
                                            ZR_COMPILER_CONTIGUOUS_VIEW_NOT_APPLICABLE) {
                                        TZrInstruction getTableInst = create_instruction_2(
                                                ZR_INSTRUCTION_ENUM(GET_BY_INDEX),
                                                (TZrUInt16)leftValueSlot,
                                                (TZrUInt16)objSlot,
                                                (TZrUInt16)keySlot);
                                        emit_instruction(cs, getTableInst);
                                    }
                                    
                                    TZrUInt32 resultSlot = allocate_stack_slot(cs);
                                    TZrInstruction opInst = create_instruction_2(
                                            compoundAssignmentOpcode,
                                            ZR_COMPILE_SLOT_U16(resultSlot),
                                            ZR_COMPILE_SLOT_U16(leftValueSlot),
                                        ZR_COMPILE_SLOT_U16(rightSlot));
                                    emit_instruction(cs, opInst);
                                    keep_compound_assignment_value(cs, valueIsUsed, rightSlot, resultSlot);
                                    
                                    {
                                        EZrCompilerContiguousViewLoweringResult setLoweringResult =
                                                compiler_contiguous_view_lower_index_set(
                                                        cs,
                                                        rootTypeName,
                                                    objSlot,
                                                    keySlot,
                                                    memberExpr->property,
                                                    resultSlot,
                                                        node->location);
                                        if (setLoweringResult ==
                                                ZR_COMPILER_CONTIGUOUS_VIEW_ERROR) {
                                            if (!cs->hasError) {
                                                ZrParser_Compiler_Error(
                                                        cs,
                                                        "Failed to lower contiguous view compound assignment",
                                                        node->location);
                                            }
                                            return;
                                        }
                                        if (setLoweringResult ==
                                                ZR_COMPILER_CONTIGUOUS_VIEW_NOT_APPLICABLE) {
                                            TZrInstruction setTableInst = create_instruction_2(
                                                    ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                                    (TZrUInt16)resultSlot,
                                                    (TZrUInt16)objSlot,
                                                    (TZrUInt16)keySlot);
                                            emit_instruction(cs, setTableInst);
                                        }
                                    }
                                    if (!emit_assignment_inline_struct_writebacks(cs,
                                                                                  inlineWritebacks,
                                                                                  inlineWritebackCount)) {
                                        return;
                                    }
                                    
                                    ZrParser_Compiler_TrimStackBy(cs, 2); // leftValueSlot 和 resultSlot
                                }

                                ZrParser_Compiler_TrimStackBy(cs, 2); // objSlot 和 keySlot
                                return;
                            }
                            
                            // 释放临时栈槽
                            ZrParser_Compiler_TrimStackBy(cs, 1); // objSlot
                            return;
                        }
                    }
                }
            }
        }
        
        // 其他复杂左值暂不支持
        ZrParser_Compiler_Error(cs, "Complex left-hand side not supported yet", node->location);
    }
}

// 编译赋值表达式
static void compile_assignment_expression(SZrCompilerState *cs, SZrAstNode *node) {
    TZrUInt32 valueSlot = ZR_PARSER_SLOT_NONE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    compile_assignment(cs, node, (TZrBool)(cs->discardedExpression != node), &valueSlot);
    if (!cs->hasError && valueSlot != ZR_PARSER_SLOT_NONE) {
        cs->lastExpressionSlot = valueSlot;
    }
}

// 编译条件表达式（三元运算符）
/* The common type of an int and a float is float. The code that uses the result relies on that, so the int is
 * converted in its branch. */
static TZrUInt32 compile_conditional_branch(SZrCompilerState *cs, SZrAstNode *branch, TZrUInt32 resultSlot,
                                            const SZrInferredType *commonType, TZrBool isNullableStruct) {
    /* A slot with struct storage cannot hold null. A call that returns a struct gives its result slot such storage, so
     * each branch has a slot of its own, and only the finished value goes to the slot of the result. */
    if (isNullableStruct) {
        TZrUInt32 branchSlot;

        compiler_advance_stack_to_fresh_slot(cs);
        branchSlot = allocate_stack_slot(cs);
        if (branchSlot == ZR_PARSER_SLOT_NONE ||
            compile_expression_into_slot(cs, branch, branchSlot) == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }
        if (!compiler_semantic_ir_transfer_expression_result(cs, branchSlot, resultSlot, branch->location)) {
            ZrParser_Compiler_Error(cs, "Failed to transfer conditional value in pre-execution Semantic IR",
                                    branch->location);
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)resultSlot,
                                                  (TZrInt32)branchSlot));
        collapse_stack_to_slot(cs, resultSlot);
        return cs->hasError ? ZR_PARSER_SLOT_NONE : resultSlot;
    }
    return ZR_VALUE_IS_TYPE_NUMBER(commonType->baseType)
                   ? compile_value_of_type_into_slot(cs, branch, resultSlot, commonType, ZR_FALSE)
                   : compile_expression_into_slot(cs, branch, resultSlot);
}

static void compile_conditional_expression(SZrCompilerState *cs, SZrAstNode *node) {
    TZrUInt32 resultSlot;
    SZrInferredType commonType;
    TZrBool hasCommonType;
    TZrBool isNullableStruct;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_CONDITIONAL_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected conditional expression", node->location);
        return;
    }
    
    SZrAstNode *test = node->data.conditionalExpression.test;
    SZrAstNode *consequent = node->data.conditionalExpression.consequent;
    SZrAstNode *alternate = node->data.conditionalExpression.alternate;

    ZrParser_InferredType_Init(cs->state, &commonType, ZR_VALUE_TYPE_OBJECT);
    hasCommonType = ZrParser_ExpressionType_Infer(cs, node, &commonType);
    if (hasCommonType && !node->data.conditionalExpression.hasTargetType) {
        if (type_inference_conditional_needs_target(&commonType)) {
            type_inference_report_conditional_without_type(cs, node);
        } else {
            type_inference_set_target_type(node, &commonType);
        }
    }
    if (cs->hasError) {
        ZrParser_InferredType_Free(cs->state, &commonType);
        return;
    }

    // 编译条件
    compile_expression_non_tail(cs, test);
    TZrUInt32 testSlot = cs->lastExpressionSlot;
    if (testSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_InferredType_Free(cs->state, &commonType);
        ZrParser_Compiler_Error(cs, "Failed to compile conditional test", node->location);
        return;
    }
    isNullableStruct = (TZrBool)(hasCommonType && compiler_type_is_nullable_struct(cs, &commonType));
    if (isNullableStruct) {
        compiler_advance_stack_to_fresh_slot(cs);
    }
    resultSlot = allocate_stack_slot(cs);
    
    // 创建 else 和 end 标签
    TZrSize elseLabelId = create_label(cs);
    TZrSize endLabelId = create_label(cs);
    
    // JUMP_IF false -> else
    TZrInstruction jumpIfInst = compiler_create_jump_if_false_for_condition(cs, test, testSlot);
    TZrSize jumpIfIndex = cs->instructionCount;
    emit_instruction(cs, jumpIfInst);
    add_pending_jump(cs, jumpIfIndex, elseLabelId);
    
    // 编译 then 分支
    if (compile_conditional_branch(cs, consequent, resultSlot, &commonType, isNullableStruct) == ZR_PARSER_SLOT_NONE) {
        ZrParser_InferredType_Free(cs->state, &commonType);
        return;
    }
    
    // JUMP -> end
    TZrInstruction jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
    TZrSize jumpEndIndex = cs->instructionCount;
    emit_instruction(cs, jumpEndInst);
    add_pending_jump(cs, jumpEndIndex, endLabelId);
    
    // 解析 else 标签
    resolve_label(cs, elseLabelId);
    
    // 编译 else 分支
    if (compile_conditional_branch(cs, alternate, resultSlot, &commonType, isNullableStruct) == ZR_PARSER_SLOT_NONE) {
        ZrParser_InferredType_Free(cs->state, &commonType);
        return;
    }
    ZrParser_InferredType_Free(cs->state, &commonType);
    
    // 解析 end 标签
    resolve_label(cs, endLabelId);
    collapse_stack_to_slot(cs, resultSlot);
    if (isNullableStruct) {
        compiler_keep_nullable_struct_slots(cs);
    }
}

// 在脚本 AST 中查找函数声明

static void compile_expression_cold_case(SZrCompilerState *cs, SZrAstNode *node) {
    switch (node->type) {
        case ZR_AST_GENERATOR_EXPRESSION:
            if (node->data.generatorExpression.block == ZR_NULL) {
                ZrParser_Compiler_Error(cs, "Generator expression block is null", node->location);
                break;
            }
            compile_block_as_expression(cs, node->data.generatorExpression.block);
            break;
        // 控制流结构和语句不应该作为表达式编译，应该先转换为语句
        case ZR_AST_IF_EXPRESSION:
        case ZR_AST_SWITCH_EXPRESSION:
        case ZR_AST_WHILE_LOOP:
        case ZR_AST_FOR_LOOP:
        case ZR_AST_FOREACH_LOOP:
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
        case ZR_AST_OUT_STATEMENT:
        case ZR_AST_THROW_STATEMENT:
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            ZrParser_Compiler_Error(cs, "Loop or statement cannot be used as expression", node->location);
            break;

        // 解构对象和数组不是表达式，不应该在这里处理
        case ZR_AST_DESTRUCTURING_OBJECT:
        case ZR_AST_DESTRUCTURING_ARRAY:
            // 这些类型应该在变量声明中处理，不应该作为表达式编译
            ZrParser_Compiler_Error(cs, "Destructuring pattern cannot be used as expression", node->location);
            break;

        default:
            // 未处理的表达式类型
            if (node->type == ZR_AST_DESTRUCTURING_OBJECT || node->type == ZR_AST_DESTRUCTURING_ARRAY) {
                // 这不应该作为表达式编译，应该在变量声明中处理
                ZrParser_Compiler_Error(cs, "Destructuring pattern cannot be used as expression", node->location);
            } else {
                // 创建详细的错误消息，包含类型名称和位置信息
                static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                const TZrChar *typeName = "UNKNOWN";
                switch (node->type) {
                    case ZR_AST_INTERFACE_METHOD_SIGNATURE: typeName = "INTERFACE_METHOD_SIGNATURE"; break;
                    case ZR_AST_INTERFACE_FIELD_DECLARATION: typeName = "INTERFACE_FIELD_DECLARATION"; break;
                    case ZR_AST_INTERFACE_PROPERTY_SIGNATURE: typeName = "INTERFACE_PROPERTY_SIGNATURE"; break;
                    case ZR_AST_INTERFACE_META_SIGNATURE: typeName = "INTERFACE_META_SIGNATURE"; break;
                    case ZR_AST_STRUCT_FIELD: typeName = "STRUCT_FIELD"; break;
                    case ZR_AST_STRUCT_METHOD: typeName = "STRUCT_METHOD"; break;
                    case ZR_AST_STRUCT_META_FUNCTION: typeName = "STRUCT_META_FUNCTION"; break;
                    case ZR_AST_CLASS_FIELD: typeName = "CLASS_FIELD"; break;
                    case ZR_AST_CLASS_METHOD: typeName = "CLASS_METHOD"; break;
                    case ZR_AST_CLASS_PROPERTY: typeName = "CLASS_PROPERTY"; break;
                    case ZR_AST_PROPERTY_DECLARATION: typeName = "PROPERTY_DECLARATION"; break;
                    case ZR_AST_PROPERTY_ACCESSOR: typeName = "PROPERTY_ACCESSOR"; break;
                    case ZR_AST_CLASS_META_FUNCTION: typeName = "CLASS_META_FUNCTION"; break;
                    case ZR_AST_FUNCTION_DECLARATION: typeName = "FUNCTION_DECLARATION"; break;
                    case ZR_AST_STRUCT_DECLARATION: typeName = "STRUCT_DECLARATION"; break;
                    case ZR_AST_CLASS_DECLARATION: typeName = "CLASS_DECLARATION"; break;
                    case ZR_AST_INTERFACE_DECLARATION: typeName = "INTERFACE_DECLARATION"; break;
                    case ZR_AST_ENUM_DECLARATION: typeName = "ENUM_DECLARATION"; break;
                    case ZR_AST_UNION_DECLARATION: typeName = "UNION_DECLARATION"; break;
                    case ZR_AST_ENUM_MEMBER: typeName = "ENUM_MEMBER"; break;
                    case ZR_AST_UNION_VARIANT: typeName = "UNION_VARIANT"; break;
                    case ZR_AST_MODULE_DECLARATION: typeName = "MODULE_DECLARATION"; break;
                    case ZR_AST_IMPORT_EXPRESSION: typeName = "IMPORT_EXPRESSION"; break;
                    case ZR_AST_TYPE_QUERY_EXPRESSION: typeName = "TYPE_QUERY_EXPRESSION"; break;
                    case ZR_AST_TYPE_LITERAL_EXPRESSION: typeName = "TYPE_LITERAL_EXPRESSION"; break;
                    case ZR_AST_SCRIPT: typeName = "SCRIPT"; break;
                    default: break;
                }
                snprintf(errorMsg, sizeof(errorMsg),
                        "Unexpected expression type: %s (type %d) at line %d:%d. "
                        "This node type should not be compiled as an expression. "
                        "Please check if it was incorrectly placed in an expression context.",
                        typeName, node->type,
                        node->location.start.line, node->location.start.column);
                ZrParser_Compiler_Error(cs, errorMsg, node->location);
            }
            break;
    }
}

ZR_PARSER_API void ZrParser_Expression_Compile(SZrCompilerState *cs, SZrAstNode *node) {
    SZrAstNode *oldCurrentAst;
    SZrExpressionTypeCache typeCache = {0};

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    oldCurrentAst = cs->currentAst;
    cs->currentAst = node;
    type_inference_cache_begin(cs, node, &typeCache);
    
    switch (node->type) {
        // 字面量
        case ZR_AST_BOOLEAN_LITERAL:
        case ZR_AST_INTEGER_LITERAL:
        case ZR_AST_FLOAT_LITERAL:
        case ZR_AST_STRING_LITERAL:
        case ZR_AST_CHAR_LITERAL:
        case ZR_AST_NULL_LITERAL:
            compile_literal(cs, node);
            break;

        case ZR_AST_TEMPLATE_STRING_LITERAL:
            compile_template_string_literal(cs, node);
            break;
        
        case ZR_AST_IDENTIFIER_LITERAL:
            compile_identifier(cs, node);
            break;
        
        // 表达式
        case ZR_AST_AWAIT_EXPRESSION: {
            TZrBool tail = cs->isInTailCallContext;
            cs->isInTailCallContext = ZR_FALSE;
            ZrParser_Expression_Compile(cs, node->data.awaitExpression.operand);
            cs->isInTailCallContext = tail;
            if (!cs->hasError) {
                TZrUInt32 src = cs->lastExpressionSlot, dest = allocate_stack_slot(cs);
                emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(AWAIT_TASK), dest, src, 0));
                cs->lastExpressionSlot = dest;
            }
            break;
        }
        case ZR_AST_UNARY_EXPRESSION:
            compile_unary_expression(cs, node);
            break;
        
        case ZR_AST_TYPE_CAST_EXPRESSION:
            compile_type_cast_expression(cs, node);
            break;
        
        case ZR_AST_BINARY_EXPRESSION:
            compile_binary_expression(cs, node);
            break;
        
        case ZR_AST_LOGICAL_EXPRESSION:
            compile_logical_expression(cs, node);
            break;
        
        case ZR_AST_ASSIGNMENT_EXPRESSION:
            compile_assignment_expression(cs, node);
            break;
        
        case ZR_AST_CONDITIONAL_EXPRESSION:
            compile_conditional_expression(cs, node);
            break;
        
        case ZR_AST_FUNCTION_CALL:
            compile_function_call(cs, node);
            break;

        case ZR_AST_IMPORT_EXPRESSION:
            compile_import_expression(cs, node);
            break;

        case ZR_AST_TYPE_QUERY_EXPRESSION:
            compile_type_query_expression(cs, node);
            break;

        case ZR_AST_TYPE_LITERAL_EXPRESSION:
            compile_type_literal_expression(cs, node);
            break;
        
        case ZR_AST_MEMBER_EXPRESSION:
            compile_member_expression(cs, node);
            break;

        case ZR_AST_PRIMARY_EXPRESSION:
            compile_primary_expression(cs, node);
            break;

        case ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION:
            compile_prototype_reference_expression(cs, node);
            break;

        case ZR_AST_CONSTRUCT_EXPRESSION:
            compile_construct_expression(cs, node);
            break;

        case ZR_AST_OWNERSHIP_INTRINSIC_EXPRESSION:
            compile_ownership_intrinsic_expression(cs, node);
            break;

        case ZR_AST_STRUCT_INIT_EXPRESSION:
            compile_struct_init_expression(cs, node);
            break;

        case ZR_AST_ARRAY_LITERAL:
            compile_array_literal(cs, node);
            break;
        
        case ZR_AST_OBJECT_LITERAL:
            compile_object_literal(cs, node);
            break;
        
        case ZR_AST_LAMBDA_EXPRESSION:
            compile_lambda_expression(cs, node);
            break;

        case ZR_AST_GENERATOR_EXPRESSION:
            compile_expression_cold_case(cs, node);
            break;
        
        case ZR_AST_BLOCK:
            // 块作为表达式使用时，编译块并提取最后一个表达式的值
            compile_block_as_expression(cs, node);
            break;
        
        // 控制流结构和语句不应该作为表达式编译，应该先转换为语句
        case ZR_AST_IF_EXPRESSION:
        case ZR_AST_SWITCH_EXPRESSION:
        case ZR_AST_WHILE_LOOP:
        case ZR_AST_FOR_LOOP:
        case ZR_AST_FOREACH_LOOP:
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
        case ZR_AST_OUT_STATEMENT:
        case ZR_AST_THROW_STATEMENT:
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
        case ZR_AST_DESTRUCTURING_OBJECT:
        case ZR_AST_DESTRUCTURING_ARRAY:
        default:
            compile_expression_cold_case(cs, node);
            break;
    }

    type_inference_cache_end(cs, &typeCache);
    cs->currentAst = oldCurrentAst;
}

