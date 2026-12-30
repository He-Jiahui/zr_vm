#include "type_inference/type_inference_internal.h"

static EZrMetaType binary_operator_meta_type(const TZrChar *op) {
    static const struct {
        const TZrChar *op;
        EZrMetaType metaType;
    } operators[] = {
            {"+", ZR_META_ADD},         {"-", ZR_META_SUB},         {"*", ZR_META_MUL},     {"/", ZR_META_DIV},
            {"%", ZR_META_MOD},         {"**", ZR_META_POW},        {"<<", ZR_META_SHIFT_LEFT},
            {">>", ZR_META_SHIFT_RIGHT}, {"&", ZR_META_BIT_AND},    {"|", ZR_META_BIT_OR},  {"^", ZR_META_BIT_XOR},
    };

    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(operators); index++) {
        if (strcmp(op, operators[index].op) == 0) {
            return operators[index].metaType;
        }
    }
    return ZR_META_ENUM_MAX;
}

static const SZrTypeMemberInfo *operator_member(SZrCompilerState *cs, const SZrInferredType *operand,
                                                EZrMetaType metaType) {
    /* Operators of the language itself, such as those of numbers and strings, have their own rules. */
    if (metaType == ZR_META_ENUM_MAX || operand->typeName == ZR_NULL || ZR_VALUE_IS_TYPE_NUMBER(operand->baseType) ||
        ZR_VALUE_IS_TYPE_BOOL(operand->baseType) || operand->baseType == ZR_VALUE_TYPE_STRING) {
        return ZR_NULL;
    }
    return find_compiler_type_meta_member_inference(cs, operand->typeName, metaType);
}

/* The operator that the type of the left operand declares, or null. "+" with a string joins strings. */
const SZrTypeMemberInfo *type_inference_binary_operator(SZrCompilerState *cs, const TZrChar *op,
                                                        const SZrInferredType *leftType,
                                                        const SZrInferredType *rightType) {
    return strcmp(op, "+") == 0 && rightType->baseType == ZR_VALUE_TYPE_STRING
                   ? ZR_NULL
                   : operator_member(cs, leftType, binary_operator_meta_type(op));
}

const SZrTypeMemberInfo *type_inference_unary_operator(SZrCompilerState *cs, const TZrChar *op,
                                                       const SZrInferredType *operandType) {
    return operator_member(cs, operandType,
                           strcmp(op, "-") == 0   ? ZR_META_NEG
                           : strcmp(op, "~") == 0 ? ZR_META_BIT_NOT
                                                  : ZR_META_ENUM_MAX);
}

/* The type of the right operand that an operator takes, or null when it is not known. */
const SZrInferredType *type_inference_operator_parameter(const SZrTypeMemberInfo *operatorMember) {
    return operatorMember->parameterTypes.isValid && operatorMember->parameterTypes.length == 1u
                   ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&operatorMember->parameterTypes, 0u)
                   : ZR_NULL;
}

/* The declared result type, with its "?". Initialises the result. */
TZrBool type_inference_operator_result(SZrCompilerState *cs, const SZrTypeMemberInfo *operatorMember,
                                       SZrInferredType *result) {
    if (operatorMember->hasStructuredReturnType) {
        ZrParser_InferredType_Copy(cs->state, result, &operatorMember->structuredReturnType);
        return ZR_TRUE;
    }
    if (operatorMember->returnTypeName == ZR_NULL) {
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        return ZR_TRUE;
    }
    return inferred_type_from_type_name(cs, operatorMember->returnTypeName, result);
}
