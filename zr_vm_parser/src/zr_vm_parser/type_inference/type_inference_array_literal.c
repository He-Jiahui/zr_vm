#include "compiler/declaration/compiler_union_import.h"
#include "type_inference/type_inference_internal.h"

static const SZrInferredType *array_element_type(const SZrInferredType *type) {
    return type->baseType == ZR_VALUE_TYPE_ARRAY && type->elementTypes.length == 1u
                   ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&type->elementTypes, 0u)
                   : ZR_NULL;
}

TZrBool type_inference_expression_adapts(const SZrAstNode *node) {
    return (TZrBool)(node != ZR_NULL &&
                     (node->type == ZR_AST_ARRAY_LITERAL || node->type == ZR_AST_CONDITIONAL_EXPRESSION));
}

TZrBool type_inference_expression_fits(SZrCompilerState *cs, SZrAstNode *node, const SZrInferredType *targetType) {
    SZrInferredType type;
    TZrBool fits;

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    fits = (TZrBool)(ZrParser_ExpressionType_Infer(cs, node, &type) &&
                     (ZrParser_InferredType_IsCompatible(&type, targetType) ||
                      inferred_type_can_use_named_constraint_fallback(cs, &type, targetType)));
    ZrParser_InferredType_Free(cs->state, &type);
    return fits;
}

/* An array variable can only be used as an array of the same element type, because both names refer to one array. The
 * array of a literal is new, so it can hold everything that fits the element type of the target. */
TZrBool type_inference_adapting_expression_fits(SZrCompilerState *cs, const SZrInferredType *literalType,
                                                const SZrInferredType *targetType) {
    const SZrInferredType *targetElement;
    const SZrAstNodeArray *elements;
    TZrSize count;

    if (cs == ZR_NULL || literalType == ZR_NULL || targetType == ZR_NULL || literalType->adaptingExpression == ZR_NULL ||
        targetType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
        targetType->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return ZR_FALSE;
    }
    if (literalType->adaptingExpression->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        const SZrConditionalExpression *conditional = &literalType->adaptingExpression->data.conditionalExpression;

        return (TZrBool)(type_inference_expression_fits(cs, conditional->consequent, targetType) &&
                         type_inference_expression_fits(cs, conditional->alternate, targetType));
    }
    if (literalType->adaptingExpression->type == ZR_AST_PRIMARY_EXPRESSION) {
        return compiler_union_expression_fits(cs, literalType->adaptingExpression, targetType->typeName);
    }
    if ((targetElement = array_element_type(targetType)) == ZR_NULL) {
        return ZR_FALSE;
    }
    elements = literalType->adaptingExpression->data.arrayLiteral.elements;
    count = elements != ZR_NULL ? elements->count : 0u;
    if (targetType->hasArraySizeConstraint && targetType->arrayFixedSize > 0u && targetType->arrayFixedSize != count) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < count; ++index) {
        if (elements->nodes[index] != ZR_NULL && !type_inference_expression_fits(cs, elements->nodes[index], targetElement)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* The element type of two arrays, at least one of which is a literal. A literal adapts to the other array; two literals
 * without a type in common give an object[], like a literal with such elements. */
static TZrBool conditional_array_element_type(SZrCompilerState *cs, const SZrInferredType *thenType,
                                              const SZrInferredType *elseType, SZrInferredType *outElement) {
    const SZrInferredType *branches[2] = {thenType, elseType};

    ZrParser_InferredType_Init(cs->state, outElement, ZR_VALUE_TYPE_OBJECT);
    for (TZrSize index = 0u; index < 2u; index++) {
        const SZrInferredType *element = array_element_type(branches[index]);
        const SZrInferredType *other = branches[1u - index];
        SZrInferredType target;
        TZrBool fits;

        if (element == ZR_NULL) {
            continue;
        }
        if (array_element_type(other) == ZR_NULL) {
            ZrParser_InferredType_Copy(cs->state, outElement, element);
            return ZR_TRUE;
        }
        if (other->adaptingExpression == ZR_NULL) {
            continue;
        }
        ZrParser_InferredType_Init(cs->state, &target, ZR_VALUE_TYPE_ARRAY);
        ZrParser_InferredType_Copy(cs->state, &target, branches[index]);
        target.hasArraySizeConstraint = ZR_FALSE;
        fits = type_inference_adapting_expression_fits(cs, other, &target);
        ZrParser_InferredType_Free(cs->state, &target);
        if (fits) {
            ZrParser_InferredType_Copy(cs->state, outElement, element);
            return ZR_TRUE;
        }
    }
    return (TZrBool)(thenType->adaptingExpression != ZR_NULL && elseType->adaptingExpression != ZR_NULL);
}

static TZrBool conditional_array_branch(const SZrInferredType *type) {
    return (TZrBool)((type->baseType == ZR_VALUE_TYPE_ARRAY || type->baseType == ZR_VALUE_TYPE_NULL) &&
                     type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                     type->referenceAccess == ZR_REFERENCE_ACCESS_NONE);
}

TZrBool type_inference_conditional_array_type(SZrCompilerState *cs, const SZrAstNode *node,
                                              const SZrInferredType *thenType, const SZrInferredType *elseType,
                                              SZrInferredType *result) {
    SZrInferredType element;
    TZrBool hasElement;
    TZrBool hasSize;

    if ((thenType->adaptingExpression == ZR_NULL && elseType->adaptingExpression == ZR_NULL) ||
        !conditional_array_branch(thenType) || !conditional_array_branch(elseType)) {
        return ZR_FALSE;
    }
    hasElement = (TZrBool)(array_element_type(thenType) != ZR_NULL || array_element_type(elseType) != ZR_NULL);
    if (!conditional_array_element_type(cs, thenType, elseType, &element)) {
        ZrParser_InferredType_Free(cs->state, &element);
        return ZR_FALSE;
    }
    ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_ARRAY);
    result->protocolMask = ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE);
    result->adaptingExpression = node;
    result->isNullable = (TZrBool)(thenType->baseType == ZR_VALUE_TYPE_NULL || thenType->isNullable ||
                                   elseType->baseType == ZR_VALUE_TYPE_NULL || elseType->isNullable);
    if (!hasElement) {
        ZrParser_InferredType_Free(cs->state, &element);
        return ZR_TRUE;
    }
    hasSize = (TZrBool)(thenType->hasArraySizeConstraint && elseType->hasArraySizeConstraint &&
                        thenType->arrayFixedSize > 0u && thenType->arrayFixedSize == elseType->arrayFixedSize);
    if (hasSize) {
        result->hasArraySizeConstraint = ZR_TRUE;
        result->arrayFixedSize = result->arrayMinSize = result->arrayMaxSize = thenType->arrayFixedSize;
    }
    result->typeName = type_inference_array_type_name(cs->state, &element, hasSize, result->arrayFixedSize);
    ZrCore_Array_Init(cs->state, &result->elementTypes, sizeof(SZrInferredType), 1u);
    ZrCore_Array_Push(cs->state, &result->elementTypes, &element);
    return ZR_TRUE;
}

/* Between two functions, [1, 2] is an int[] rather than a float[], and Opt.Some(1) an Opt<int>. */
TZrInt32 type_inference_argument_match_score(const SZrInferredType *argumentType, const SZrInferredType *parameterType) {
    const SZrInferredType *element =
            argumentType->adaptingExpression != ZR_NULL ? array_element_type(argumentType) : ZR_NULL;
    const SZrInferredType *target = array_element_type(parameterType);

    if (argumentType->adaptingExpression != ZR_NULL &&
        argumentType->adaptingExpression->type == ZR_AST_PRIMARY_EXPRESSION && argumentType->typeName != ZR_NULL &&
        parameterType->typeName != ZR_NULL && !ZrCore_String_Equal(argumentType->typeName, parameterType->typeName)) {
        return 2;
    }
    return element != ZR_NULL && target != ZR_NULL && element->baseType != target->baseType ? 2 : 1;
}

/* The elements are converted when they are stored, for example an int in a float[]. */
void type_inference_set_target_type(SZrAstNode *node, const SZrInferredType *targetType) {
    const SZrInferredType *targetElement;

    if (node != ZR_NULL && node->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        node->data.conditionalExpression.hasTargetType = (TZrBool)(targetType != ZR_NULL);
        node->data.conditionalExpression.targetNumberType =
                targetType != ZR_NULL && ZR_VALUE_IS_TYPE_NUMBER(targetType->baseType) ? targetType->baseType
                                                                                       : ZR_VALUE_TYPE_NULL;
        type_inference_set_target_type(node->data.conditionalExpression.consequent, targetType);
        type_inference_set_target_type(node->data.conditionalExpression.alternate, targetType);
        return;
    }
    if (node != ZR_NULL && node->type == ZR_AST_PRIMARY_EXPRESSION) {
        node->data.primaryExpression.targetTypeName = targetType != ZR_NULL ? targetType->typeName : ZR_NULL;
        return;
    }
    if (node == ZR_NULL || node->type != ZR_AST_ARRAY_LITERAL || targetType == ZR_NULL ||
        (targetElement = array_element_type(targetType)) == ZR_NULL) {
        return;
    }
    node->data.arrayLiteral.targetElementType = targetElement->baseType;
    for (TZrSize index = 0u;
         node->data.arrayLiteral.elements != ZR_NULL && index < node->data.arrayLiteral.elements->count; ++index) {
        type_inference_set_target_type(node->data.arrayLiteral.elements->nodes[index], targetElement);
    }
}

EZrInstructionCode type_inference_set_target_and_select_conversion(SZrAstNode *node, const SZrInferredType *valueType,
                                                                   const SZrInferredType *targetType) {
    type_inference_set_target_type(node, targetType);
    return node != ZR_NULL && node->type == ZR_AST_CONDITIONAL_EXPRESSION &&
                           node->data.conditionalExpression.targetNumberType != ZR_VALUE_TYPE_NULL
                   ? ZR_INSTRUCTION_ENUM(ENUM_MAX)
                   : ZrParser_InferredType_GetConversionOpcode(valueType, targetType);
}

void type_inference_copy_argument_type(SZrState *state, SZrInferredType *dest, const SZrInferredType *src) {
    ZrParser_InferredType_Copy(state, dest, src);
    dest->adaptingExpression = src->adaptingExpression;
}
