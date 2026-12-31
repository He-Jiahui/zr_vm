#include "type_inference/type_inference_internal.h"

static const SZrInferredType *array_element_type(const SZrInferredType *type) {
    return type->baseType == ZR_VALUE_TYPE_ARRAY && type->elementTypes.length == 1u
                   ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&type->elementTypes, 0u)
                   : ZR_NULL;
}

TZrBool type_inference_is_array_literal(const SZrAstNode *node) {
    if (node == ZR_NULL) {
        return ZR_FALSE;
    }
    if (node->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        return (TZrBool)(type_inference_is_array_literal(node->data.conditionalExpression.consequent) ||
                         type_inference_is_array_literal(node->data.conditionalExpression.alternate));
    }
    return (TZrBool)(node->type == ZR_AST_ARRAY_LITERAL);
}

static TZrBool array_value_fits(SZrCompilerState *cs, SZrAstNode *node, const SZrInferredType *targetType) {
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
TZrBool type_inference_array_literal_fits(SZrCompilerState *cs, const SZrInferredType *literalType,
                                          const SZrInferredType *targetType) {
    const SZrInferredType *targetElement;
    const SZrAstNodeArray *elements;
    TZrSize count;

    if (cs == ZR_NULL || literalType == ZR_NULL || targetType == ZR_NULL || literalType->arrayLiteral == ZR_NULL ||
        targetType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
        targetType->referenceAccess != ZR_REFERENCE_ACCESS_NONE ||
        (targetElement = array_element_type(targetType)) == ZR_NULL) {
        return ZR_FALSE;
    }
    if (literalType->arrayLiteral->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        const SZrConditionalExpression *conditional = &literalType->arrayLiteral->data.conditionalExpression;

        return (TZrBool)(array_value_fits(cs, conditional->consequent, targetType) &&
                         array_value_fits(cs, conditional->alternate, targetType));
    }
    elements = literalType->arrayLiteral->data.arrayLiteral.elements;
    count = elements != ZR_NULL ? elements->count : 0u;
    if (targetType->hasArraySizeConstraint && targetType->arrayFixedSize > 0u && targetType->arrayFixedSize != count) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < count; ++index) {
        if (elements->nodes[index] != ZR_NULL && !array_value_fits(cs, elements->nodes[index], targetElement)) {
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
        if (other->arrayLiteral == ZR_NULL) {
            continue;
        }
        ZrParser_InferredType_Init(cs->state, &target, ZR_VALUE_TYPE_ARRAY);
        ZrParser_InferredType_Copy(cs->state, &target, branches[index]);
        target.hasArraySizeConstraint = ZR_FALSE;
        fits = type_inference_array_literal_fits(cs, other, &target);
        ZrParser_InferredType_Free(cs->state, &target);
        if (fits) {
            ZrParser_InferredType_Copy(cs->state, outElement, element);
            return ZR_TRUE;
        }
    }
    return (TZrBool)(thenType->arrayLiteral != ZR_NULL && elseType->arrayLiteral != ZR_NULL);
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

    if ((thenType->arrayLiteral == ZR_NULL && elseType->arrayLiteral == ZR_NULL) ||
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
    result->arrayLiteral = node;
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

/* Between two functions, [1, 2] is an int[] rather than a float[]. */
TZrInt32 type_inference_argument_match_score(const SZrInferredType *argumentType, const SZrInferredType *parameterType) {
    const SZrInferredType *element = argumentType->arrayLiteral != ZR_NULL ? array_element_type(argumentType) : ZR_NULL;
    const SZrInferredType *target = array_element_type(parameterType);

    return element != ZR_NULL && target != ZR_NULL && element->baseType != target->baseType ? 2 : 1;
}

/* The elements are converted when they are stored, for example an int in a float[]. */
void type_inference_array_literal_set_target(SZrAstNode *node, const SZrInferredType *targetType) {
    const SZrInferredType *targetElement;

    if (node != ZR_NULL && node->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        type_inference_array_literal_set_target(node->data.conditionalExpression.consequent, targetType);
        type_inference_array_literal_set_target(node->data.conditionalExpression.alternate, targetType);
        return;
    }
    if (node == ZR_NULL || node->type != ZR_AST_ARRAY_LITERAL || targetType == ZR_NULL ||
        (targetElement = array_element_type(targetType)) == ZR_NULL) {
        return;
    }
    node->data.arrayLiteral.targetElementType = targetElement->baseType;
    for (TZrSize index = 0u;
         node->data.arrayLiteral.elements != ZR_NULL && index < node->data.arrayLiteral.elements->count; ++index) {
        type_inference_array_literal_set_target(node->data.arrayLiteral.elements->nodes[index], targetElement);
    }
}

static TZrBool conditional_array_needs_target(const SZrAstNode *node) {
    if (node != ZR_NULL && node->type == ZR_AST_CONDITIONAL_EXPRESSION) {
        return (TZrBool)(conditional_array_needs_target(node->data.conditionalExpression.consequent) ||
                         conditional_array_needs_target(node->data.conditionalExpression.alternate));
    }
    return (TZrBool)(node != ZR_NULL && node->type == ZR_AST_ARRAY_LITERAL &&
                     node->data.arrayLiteral.targetElementType == ZR_VALUE_TYPE_NULL);
}

void type_inference_conditional_array_set_default_target(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType type;

    if (!conditional_array_needs_target(node)) {
        return;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, node, &type)) {
        type_inference_array_literal_set_target(node, &type);
    }
    ZrParser_InferredType_Free(cs->state, &type);
}

void type_inference_copy_argument_type(SZrState *state, SZrInferredType *dest, const SZrInferredType *src) {
    ZrParser_InferredType_Copy(state, dest, src);
    dest->arrayLiteral = src->arrayLiteral;
}
