#include "type_inference/type_inference_internal.h"

/* The parameter that takes an argument. The result is parameterTypes.length when the constructor has none. */
TZrSize type_inference_constructor_parameter_index(const SZrTypeMemberInfo *constructor, const SZrFunctionCall *call,
                                                   TZrSize argumentIndex) {
    SZrString **name = call->hasNamedArgs && call->argNames != ZR_NULL && argumentIndex < call->argNames->length
                               ? (SZrString **)ZrCore_Array_Get(call->argNames, argumentIndex)
                               : ZR_NULL;
    TZrSize index = argumentIndex;

    if (name != ZR_NULL && *name != ZR_NULL) {
        SZrString *parameterName = ZR_NULL;

        for (index = 0u; index < constructor->parameterTypes.length; index++) {
            if (member_resolution_name_at(constructor, index, &parameterName) &&
                ZrCore_String_Equal(parameterName, *name)) {
                break;
            }
        }
    }
    return index < constructor->parameterTypes.length ? index : constructor->parameterTypes.length;
}

static TZrBool constructor_has_all_arguments(const SZrTypeMemberInfo *constructor, const SZrFunctionCall *call,
                                             TZrSize argumentCount) {
    for (TZrSize index = 0u; index < constructor->parameterTypes.length; index++) {
        const TZrBool *hasDefault =
                index < constructor->parameterHasDefaultValues.length
                        ? (const TZrBool *)ZrCore_Array_Get((SZrArray *)&constructor->parameterHasDefaultValues, index)
                        : ZR_NULL;
        TZrSize argument = 0u;

        while (argument < argumentCount &&
               type_inference_constructor_parameter_index(constructor, call, argument) != index) {
            argument++;
        }
        if (argument == argumentCount && (hasDefault == ZR_NULL || !*hasDefault)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* How well the arguments fit, or -1. Lower is better. */
static TZrInt32 constructor_score(SZrCompilerState *cs, const SZrTypeMemberInfo *constructor,
                                  const SZrFunctionCall *call, const SZrArray *argumentTypes) {
    TZrInt32 score = 0;

    if (!constructor_has_all_arguments(constructor, call, argumentTypes->length)) {
        return -1;
    }
    for (TZrSize index = 0u; index < argumentTypes->length; index++) {
        const TZrSize parameterIndex = type_inference_constructor_parameter_index(constructor, call, index);
        const SZrInferredType *actual = (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)argumentTypes, index);
        const SZrInferredType *expected =
                parameterIndex < constructor->parameterTypes.length
                        ? (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&constructor->parameterTypes,
                                                                    parameterIndex)
                        : ZR_NULL;
        const SZrCallArgumentSyntax *syntax =
                call->argumentMarkers != ZR_NULL && index < call->argumentMarkers->length
                        ? (const SZrCallArgumentSyntax *)ZrCore_Array_Get(call->argumentMarkers, index)
                        : ZR_NULL;

        if (expected == ZR_NULL) {
            return -1;
        }
        if (ZrParser_InferredType_Equal(actual, expected)) {
            continue;
        }
        if ((syntax != ZR_NULL && syntax->marker != ZR_CALL_ARGUMENT_MARKER_NONE) ||
            (!ZrParser_InferredType_IsCompatible(actual, expected) &&
             !inferred_type_can_use_named_constraint_fallback(cs, actual, expected))) {
            return -1;
        }
        score += type_inference_argument_match_score(actual, expected);
    }
    return score;
}

/* A struct can have several constructors. The best one takes the arguments with the fewest conversions. */
const SZrTypeMemberInfo *type_inference_best_constructor(SZrCompilerState *cs, SZrString *typeName,
                                                         const SZrFunctionCall *call, TZrBool *outIsAmbiguous) {
    const SZrTypePrototypeInfo *prototype;
    const SZrTypeMemberInfo *best = ZR_NULL;
    TZrInt32 bestScore = -1;
    SZrArray argumentTypes;
    SZrArray members;

    *outIsAmbiguous = ZR_FALSE;
    if (!infer_function_call_argument_types(cs, call->args, &argumentTypes)) {
        return ZR_NULL;
    }
    prototype = find_compiler_type_prototype_inference(cs, typeName);
    if (prototype != ZR_NULL) {
        /* Comparing types can create prototypes of generic types. That moves the prototypes, but not their members. */
        members = prototype->members;
        for (TZrSize index = 0u; index < members.length; index++) {
            const SZrTypeMemberInfo *member = (const SZrTypeMemberInfo *)ZrCore_Array_Get(&members, index);
            TZrInt32 score;

            if (member == ZR_NULL || !member->isMetaMethod || member->metaType != ZR_META_CONSTRUCTOR ||
                (score = constructor_score(cs, member, call, &argumentTypes)) < 0 ||
                (best != ZR_NULL && score > bestScore)) {
                continue;
            }
            *outIsAmbiguous = (TZrBool)(best != ZR_NULL && score == bestScore);
            best = member;
            bestScore = score;
        }
    }
    free_inferred_type_array(cs->state, &argumentTypes);
    return *outIsAmbiguous ? ZR_NULL : best;
}
