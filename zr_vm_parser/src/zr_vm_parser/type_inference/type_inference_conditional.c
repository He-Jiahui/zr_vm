#include "type_inference/type_inference_internal.h"

static TZrBool is_plain_value(const SZrInferredType *type) {
    return (TZrBool)(type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                     type->referenceAccess == ZR_REFERENCE_ACCESS_NONE && type->gcBridgeKind == ZR_GC_BRIDGE_NONE);
}

TZrBool type_inference_conditional_needs_target(const SZrInferredType *type) {
    return (TZrBool)(type->adaptingExpression != ZR_NULL &&
                     type->adaptingExpression->type == ZR_AST_CONDITIONAL_EXPRESSION &&
                     type->baseType == ZR_VALUE_TYPE_OBJECT && type->typeName == ZR_NULL);
}

static TZrBool has_known_type(const SZrInferredType *type) {
    return (TZrBool)(type->baseType != ZR_VALUE_TYPE_NULL &&
                     (type->baseType != ZR_VALUE_TYPE_OBJECT || type->typeName != ZR_NULL));
}

static TZrBool value_fits(SZrCompilerState *cs, const SZrInferredType *type, const SZrInferredType *targetType) {
    return (TZrBool)(ZrParser_InferredType_IsCompatible(type, targetType) ||
                     inferred_type_can_use_named_constraint_fallback(cs, type, targetType));
}

/* What is known about the value of one branch is not known about the result. */
static void set_result(SZrCompilerState *cs, SZrInferredType *result, const SZrInferredType *type, TZrBool isNullable) {
    ZrParser_InferredType_Copy(cs->state, result, type);
    result->isNullable = isNullable;
    result->hasKnownBoolValue = ZR_FALSE;
    result->hasRangeConstraint = ZR_FALSE;
    result->minValue = result->maxValue = 0;
    ZrParser_InferredType_ResetRangeSegments(result);
}

/* The type of the branch that also accepts the value of the other branch, for example a base class. */
static TZrBool wider_branch_type(SZrCompilerState *cs, SZrInferredType *result, const SZrInferredType *thenType,
                                 const SZrInferredType *elseType) {
    const SZrInferredType *branches[2] = {thenType, elseType};
    const TZrBool isNullable = (TZrBool)(thenType->isNullable || elseType->isNullable);

    for (TZrSize index = 0u; index < 2u; index++) {
        const SZrInferredType *other = branches[1u - index];

        set_result(cs, result, branches[index], isNullable);
        if (value_fits(cs, other, result)) {
            result->isReadonlyView = (TZrBool)(thenType->isReadonlyView || elseType->isReadonlyView);
            result->hasPackedStructElements =
                    (TZrBool)(thenType->hasPackedStructElements && elseType->hasPackedStructElements);
            return ZR_TRUE;
        }
        ZrParser_InferredType_Free(cs->state, result);
    }
    return ZR_FALSE;
}

/* The nearest base class that both classes have. Every class has zr.builtin.Object, which says nothing. */
static TZrBool common_base_class(SZrCompilerState *cs, SZrInferredType *result, const SZrInferredType *thenType,
                                 const SZrInferredType *elseType) {
    SZrString *typeName = thenType->typeName;

    if (thenType->baseType != ZR_VALUE_TYPE_OBJECT || elseType->baseType != ZR_VALUE_TYPE_OBJECT ||
        elseType->typeName == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize depth = 0u; typeName != ZR_NULL && depth < ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH; depth++) {
        const SZrTypePrototypeInfo *prototype = find_compiler_type_prototype_inference(cs, typeName);

        if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_CLASS ||
            (typeName = prototype->extendsTypeName) == ZR_NULL ||
            ZrCore_String_Equal(typeName, ZrCore_String_CreateFromNative(cs->state, "zr.builtin.Object"))) {
            return ZR_FALSE;
        }
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        if (inferred_type_from_type_name(cs, typeName, result)) {
            result->isNullable = (TZrBool)(thenType->isNullable || elseType->isNullable);
            result->isReadonlyView = (TZrBool)(thenType->isReadonlyView || elseType->isReadonlyView);
            if (value_fits(cs, elseType, result)) {
                return ZR_TRUE;
            }
        }
        ZrParser_InferredType_Free(cs->state, result);
    }
    return ZR_FALSE;
}

TZrBool type_inference_conditional_common_type(SZrCompilerState *cs, const SZrAstNode *node,
                                               const SZrInferredType *thenType, const SZrInferredType *elseType,
                                               SZrInferredType *result) {
    const TZrBool thenIsNull = (TZrBool)(thenType->baseType == ZR_VALUE_TYPE_NULL);
    const TZrBool elseIsNull = (TZrBool)(elseType->baseType == ZR_VALUE_TYPE_NULL);
    const TZrBool needsTarget = (TZrBool)(type_inference_conditional_needs_target(thenType) ||
                                          type_inference_conditional_needs_target(elseType));
    /* When a branch depends on the target, so does the result. A null only fits a nullable target. */
    const SZrAstNode *adaptingExpression =
            thenType->adaptingExpression != ZR_NULL || elseType->adaptingExpression != ZR_NULL ||
                            (thenIsNull && has_known_type(elseType)) || (elseIsNull && has_known_type(thenType))
                    ? node
                    : ZR_NULL;

    if (!needsTarget &&
        (thenIsNull || elseIsNull || thenType->baseType == elseType->baseType ||
         (ZR_VALUE_IS_TYPE_NUMBER(thenType->baseType) && ZR_VALUE_IS_TYPE_NUMBER(elseType->baseType))) &&
        ZrParser_InferredType_GetCommonType(cs->state, result, thenType, elseType)) {
        result->adaptingExpression = adaptingExpression;
        return ZR_TRUE;
    }
    if (!is_plain_value(thenType) || !is_plain_value(elseType)) {
        return ZR_FALSE;
    }
    if (!needsTarget) {
        if (thenIsNull || elseIsNull) {
            set_result(cs, result, thenIsNull ? elseType : thenType, ZR_TRUE);
            result->adaptingExpression = adaptingExpression;
            return ZR_TRUE;
        }
        if (wider_branch_type(cs, result, thenType, elseType)) {
            result->adaptingExpression = adaptingExpression;
            return ZR_TRUE;
        }
        if (common_base_class(cs, result, thenType, elseType)) {
            /* The target can also be an interface that the classes have in common. */
            result->adaptingExpression = node;
            return ZR_TRUE;
        }
    }
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
    result->isNullable = ZR_TRUE;
    result->adaptingExpression = node;
    return ZR_TRUE;
}

/* The branches have converted their values once the target is known. */
void type_inference_conditional_apply_target_number(const SZrAstNode *node, SZrInferredType *type) {
    const EZrValueType numberType = node->data.conditionalExpression.targetNumberType;

    if (numberType != ZR_VALUE_TYPE_NULL && ZR_VALUE_IS_TYPE_NUMBER(type->baseType)) {
        type->baseType = numberType;
    }
}

/* The branches of a conditional expression that is used without a target, such as "let x = c ? 1 : \"a\"". */
void type_inference_report_conditional_without_type(SZrCompilerState *cs, const SZrAstNode *node) {
    const SZrConditionalExpression *conditional = &node->data.conditionalExpression;
    SZrInferredType thenType;
    SZrInferredType elseType;

    ZrParser_InferredType_Init(cs->state, &thenType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &elseType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, conditional->consequent, &thenType) &&
        ZrParser_ExpressionType_Infer(cs, conditional->alternate, &elseType)) {
        ZrParser_TypeError_Report(cs, "Incompatible types in conditional expression branches", &thenType, &elseType,
                                  node->location);
    }
    ZrParser_InferredType_Free(cs->state, &elseType);
    ZrParser_InferredType_Free(cs->state, &thenType);
}
