#include "type_inference/type_inference_internal.h"

static const SZrInferredType *array_element_type(const SZrInferredType *type) {
    return type->baseType == ZR_VALUE_TYPE_ARRAY && type->elementTypes.length == 1u
                   ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&type->elementTypes, 0u)
                   : ZR_NULL;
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
    elements = literalType->arrayLiteral->data.arrayLiteral.elements;
    count = elements != ZR_NULL ? elements->count : 0u;
    if (targetType->hasArraySizeConstraint && targetType->arrayFixedSize > 0u && targetType->arrayFixedSize != count) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < count; ++index) {
        SZrInferredType elementType;
        TZrBool fits;

        if (elements->nodes[index] == ZR_NULL) {
            continue;
        }
        ZrParser_InferredType_Init(cs->state, &elementType, ZR_VALUE_TYPE_OBJECT);
        fits = (TZrBool)(ZrParser_ExpressionType_Infer(cs, elements->nodes[index], &elementType) &&
                         (ZrParser_InferredType_IsCompatible(&elementType, targetElement) ||
                          inferred_type_can_use_named_constraint_fallback(cs, &elementType, targetElement)));
        ZrParser_InferredType_Free(cs->state, &elementType);
        if (!fits) {
            return ZR_FALSE;
        }
    }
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

void type_inference_copy_argument_type(SZrState *state, SZrInferredType *dest, const SZrInferredType *src) {
    ZrParser_InferredType_Copy(state, dest, src);
    dest->arrayLiteral = src->arrayLiteral;
}
