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

static TZrBool constructor_parameter_has_default(const SZrTypeMemberInfo *constructor, TZrSize index) {
    const SZrAstNodeArray *parameters = type_inference_member_parameter_list(constructor->declarationNode);
    const TZrBool *hasDefault;

    if (parameters != ZR_NULL && index < parameters->count) {
        const SZrAstNode *parameter = parameters->nodes[index];

        return (TZrBool)(parameter != ZR_NULL && parameter->type == ZR_AST_PARAMETER &&
                         parameter->data.parameter.defaultValue != ZR_NULL);
    }
    hasDefault = index < constructor->parameterHasDefaultValues.length
                         ? (const TZrBool *)ZrCore_Array_Get((SZrArray *)&constructor->parameterHasDefaultValues, index)
                         : ZR_NULL;
    return (TZrBool)(hasDefault != ZR_NULL && *hasDefault);
}

static TZrBool constructor_has_all_arguments(const SZrTypeMemberInfo *constructor, const SZrFunctionCall *call,
                                             TZrSize argumentCount, TZrBool *outUsesDefault) {
    *outUsesDefault = ZR_FALSE;
    for (TZrSize index = 0u; index < constructor->parameterTypes.length; index++) {
        TZrSize argument = 0u;

        while (argument < argumentCount &&
               type_inference_constructor_parameter_index(constructor, call, argument) != index) {
            argument++;
        }
        if (argument == argumentCount) {
            if (!constructor_parameter_has_default(constructor, index)) {
                return ZR_FALSE;
            }
            *outUsesDefault = ZR_TRUE;
        }
    }
    return ZR_TRUE;
}

/* How well the arguments fit, or -1. Lower is better. Without a difference in conversions, a constructor that takes
 * exactly these arguments is better than one with default values or a variable number of arguments. */
static TZrInt32 constructor_score(SZrCompilerState *cs, const SZrTypeMemberInfo *constructor,
                                  const SZrFunctionCall *call, const SZrArray *argumentTypes) {
    TZrInt32 score = 0;
    TZrSize count = argumentTypes->length;
    TZrBool usesDefault;

    if (!constructor_has_all_arguments(constructor, call, count, &usesDefault) ||
        (constructor->hasRestParameter && !type_inference_member_rest_arguments_match(cs, call, constructor))) {
        return -1;
    }
    if (constructor->hasRestParameter && count > constructor->parameterTypes.length) {
        count = constructor->parameterTypes.length;
    }
    for (TZrSize index = 0u; index < count; index++) {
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
        score += 2 * type_inference_argument_match_score(actual, expected);
    }
    return usesDefault || constructor->hasRestParameter ? score + 1 : score;
}

/* A type can have several constructors. The best one takes the arguments with the fewest conversions. */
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

static TZrBool is_constructor(const SZrTypeMemberInfo *member) {
    return (TZrBool)(member != ZR_NULL && member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR);
}

/* A type with one constructor leaves no choice, and what does not fit is reported for that constructor. The runtime
 * chooses between the constructors of a native type. */
const SZrTypeMemberInfo *type_inference_call_constructor(SZrCompilerState *cs, SZrString *typeName,
                                                         const SZrFunctionCall *call, TZrSize *outCount,
                                                         TZrBool *outIsAmbiguous) {
    const SZrTypePrototypeInfo *prototype = find_compiler_type_prototype_inference(cs, typeName);
    SZrString *instanceName = ZR_NULL;
    const SZrTypeMemberInfo *first = ZR_NULL;

    *outCount = 0u;
    *outIsAmbiguous = ZR_FALSE;
    for (TZrSize index = 0u; prototype != ZR_NULL && index < prototype->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&prototype->members, index);

        if (is_constructor(member)) {
            first = first != ZR_NULL ? first : member;
            (*outCount)++;
        }
    }
    if (*outCount <= 1u || prototype->isNativeRuntime) {
        return first;
    }
    /* "new Box(1)" names the generic type, whose parameters fit no argument. */
    if (prototype->genericParameters.length > 0u && call->args != ZR_NULL && call->args->count > 0u) {
        TZrChar diagnostic[ZR_PARSER_ERROR_BUFFER_LENGTH];

        if (type_inference_constructed_generic_type(cs, typeName, prototype, call->args, &instanceName, diagnostic,
                                                    sizeof(diagnostic)) == ZR_GENERIC_CALL_RESOLVE_OK &&
            instanceName != ZR_NULL) {
            ensure_generic_instance_type_prototype(cs, instanceName);
            typeName = instanceName;
        }
    }
    return type_inference_best_constructor(cs, typeName, call, outIsAmbiguous);
}

/* The instance that "new Box(1)" creates of a generic type: the first constructor decides that takes the arguments. */
EZrGenericCallResolveStatus type_inference_constructed_generic_type(SZrCompilerState *cs, SZrString *typeName,
                                                                    const SZrTypePrototypeInfo *prototype,
                                                                    SZrAstNodeArray *arguments,
                                                                    SZrString **outTypeName, TZrChar *diagnostic,
                                                                    TZrSize diagnosticSize) {
    /* Creating prototypes of generic types moves the prototypes, but not their members. */
    const SZrArray genericParameters = prototype->genericParameters;
    SZrArray members = prototype->members;
    const SZrFunctionCall call = {.args = arguments};
    EZrGenericCallResolveStatus status = ZR_GENERIC_CALL_RESOLVE_OK;
    const SZrTypeMemberInfo *first = ZR_NULL;
    TZrSize tried = 0u;

    *outTypeName = ZR_NULL;
    for (TZrSize index = 0u; index < members.length; index++) {
        const SZrTypeMemberInfo *constructor = (const SZrTypeMemberInfo *)ZrCore_Array_Get(&members, index);
        TZrBool usesDefault;

        if (!is_constructor(constructor)) {
            continue;
        }
        first = first != ZR_NULL ? first : constructor;
        if (!constructor_has_all_arguments(constructor, &call, arguments->count, &usesDefault) ||
            (arguments->count > constructor->parameterTypes.length && !constructor->hasRestParameter)) {
            continue;
        }
        tried++;
        status = resolve_generic_constructed_type_name(cs, typeName, &genericParameters, &constructor->parameterTypes,
                                                       arguments, outTypeName, diagnostic, diagnosticSize);
        if (status == ZR_GENERIC_CALL_RESOLVE_OK) {
            return status;
        }
    }
    return first != ZR_NULL && tried == 0u
                   ? resolve_generic_constructed_type_name(cs, typeName, &genericParameters, &first->parameterTypes,
                                                           arguments, outTypeName, diagnostic, diagnosticSize)
                   : status;
}
