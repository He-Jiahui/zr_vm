#include "type_inference/type_inference_internal.h"

static const struct {
    const TZrChar *op;
    EZrMetaType metaType;
} binary_operators[] = {
        {"+", ZR_META_ADD}, {"-", ZR_META_SUB}, {"*", ZR_META_MUL}, {"/", ZR_META_DIV}, {"%", ZR_META_MOD},
};

static EZrMetaType binary_operator_meta_type(const TZrChar *op) {
    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(binary_operators); index++) {
        if (strcmp(op, binary_operators[index].op) == 0) {
            return binary_operators[index].metaType;
        }
    }
    return ZR_META_ENUM_MAX;
}

TZrBool type_inference_is_operator(EZrMetaType metaType) {
    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(binary_operators); index++) {
        if (metaType == binary_operators[index].metaType) {
            return ZR_TRUE;
        }
    }
    return (TZrBool)(metaType == ZR_META_NEG);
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

/* The same for an assignment such as "+=". */
const SZrTypeMemberInfo *type_inference_compound_operator(SZrCompilerState *cs, const TZrChar *op,
                                                          const SZrInferredType *leftType,
                                                          const SZrInferredType *rightType) {
    const TZrChar base[2] = {op[0], '\0'};

    return op[0] != '\0' && op[1] == '=' && op[2] == '\0' ? type_inference_binary_operator(cs, base, leftType, rightType)
                                                         : ZR_NULL;
}

const SZrTypeMemberInfo *type_inference_unary_operator(SZrCompilerState *cs, const TZrChar *op,
                                                       const SZrInferredType *operandType) {
    return operator_member(cs, operandType,
                           strcmp(op, "-") == 0 ? ZR_META_NEG : ZR_META_ENUM_MAX);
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
