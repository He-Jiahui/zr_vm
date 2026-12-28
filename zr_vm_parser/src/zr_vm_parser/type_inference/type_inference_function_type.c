#include "type_inference_function_type.h"
#include "compiler_internal.h"
#include "type_inference_internal.h"

#include "zr_vm_common/zr_parser_conf.h"
#include "zr_vm_core/array.h"
#include "zr_vm_core/string.h"

#include <string.h>

const SZrFunctionType *type_inference_function_field_type(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL ||
        (memberInfo->memberType != ZR_AST_CLASS_FIELD && memberInfo->memberType != ZR_AST_STRUCT_FIELD) ||
        memberInfo->fieldType == ZR_NULL || memberInfo->fieldType->name == ZR_NULL ||
        memberInfo->fieldType->name->type != ZR_AST_FUNCTION_TYPE) {
        return ZR_NULL;
    }
    return &memberInfo->fieldType->name->data.functionType;
}

TZrBool type_inference_is_function_type_name(SZrString *typeName) {
    const TZrChar *text = typeName != ZR_NULL ? ZrCore_String_GetNativeString(typeName) : ZR_NULL;

    return (TZrBool)(text != ZR_NULL && strncmp(text, "fn(", 3u) == 0);
}

typedef struct SZrFunctionTypeParameterPrefix {
    const TZrChar *text;
    EZrParameterSourcePassingForm form;
    EZrParameterPassingMode mode;
} SZrFunctionTypeParameterPrefix;

/* A text that starts with another one comes first. */
static const SZrFunctionTypeParameterPrefix CZrFunctionTypeParameterPrefixes[] = {
        {"in ", ZR_PARAMETER_SOURCE_IN, ZR_PARAMETER_PASSING_MODE_IN},
        {"out ", ZR_PARAMETER_SOURCE_OUT, ZR_PARAMETER_PASSING_MODE_OUT},
        {"scoped ref readonly ", ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY, ZR_PARAMETER_PASSING_MODE_REF},
        {"scoped ref ", ZR_PARAMETER_SOURCE_SCOPED_REF, ZR_PARAMETER_PASSING_MODE_REF},
        {"ref readonly ", ZR_PARAMETER_SOURCE_REF_READONLY, ZR_PARAMETER_PASSING_MODE_REF},
        {"ref ", ZR_PARAMETER_SOURCE_REF, ZR_PARAMETER_PASSING_MODE_REF},
};

static const TZrChar *function_type_parameter_prefix(EZrParameterSourcePassingForm form) {
    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(CZrFunctionTypeParameterPrefixes); index++) {
        if (CZrFunctionTypeParameterPrefixes[index].form == form) {
            return CZrFunctionTypeParameterPrefixes[index].text;
        }
    }
    return "";
}

static TZrBool function_type_name_append(TZrChar *buffer,
                                         TZrSize bufferSize,
                                         TZrSize *writeIndex,
                                         const TZrChar *text) {
    TZrSize length;

    if (buffer == ZR_NULL || writeIndex == ZR_NULL || text == ZR_NULL) {
        return ZR_FALSE;
    }

    length = strlen(text);
    if (*writeIndex + length >= bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer + *writeIndex, text, length);
    *writeIndex += length;
    buffer[*writeIndex] = '\0';
    return ZR_TRUE;
}

SZrString *type_inference_build_callable_type_name_from_signature(SZrState *state,
                                                          const SZrInferredType *returnType,
                                                          const SZrArray *paramTypes,
                                                          const SZrArray *parameterPassingModes) {
    TZrChar buffer[ZR_PARSER_DETAIL_BUFFER_LENGTH];
    TZrSize writeIndex = 0;
    TZrChar nestedBuffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];

    if (state == ZR_NULL || returnType == ZR_NULL) {
        return ZR_NULL;
    }

    buffer[0] = '\0';
    if (!function_type_name_append(buffer, sizeof(buffer), &writeIndex, "fn(")) {
        return ZR_NULL;
    }

    if (paramTypes != ZR_NULL) {
        for (TZrSize index = 0; index < paramTypes->length; index++) {
            SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get((SZrArray *)paramTypes, index);
            EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
            EZrParameterPassingMode *modePtr = parameterPassingModes != ZR_NULL
                                                       ? (EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)parameterPassingModes,
                                                                                                     index)
                                                       : ZR_NULL;
            const TZrChar *paramText;

            if (index > 0 && !function_type_name_append(buffer, sizeof(buffer), &writeIndex, ", ")) {
                return ZR_NULL;
            }

            if (modePtr != ZR_NULL) {
                passingMode = *modePtr;
            }

            if (!function_type_name_append(buffer,
                                           sizeof(buffer),
                                           &writeIndex,
                                           function_type_parameter_prefix(
                                                   ZrParser_InferredType_ParameterForm(paramType, passingMode)))) {
                return ZR_NULL;
            }

            paramText = ZrParser_TypeNameString_Get(state,
                                                    paramType,
                                                    nestedBuffer,
                                                    sizeof(nestedBuffer));
            if (!function_type_name_append(buffer,
                                           sizeof(buffer),
                                           &writeIndex,
                                           paramText != ZR_NULL ? paramText : "unknown")) {
                return ZR_NULL;
            }
        }
    }

    if (!function_type_name_append(buffer, sizeof(buffer), &writeIndex, ") -> ")) {
        return ZR_NULL;
    }

    {
        const TZrChar *returnText =
                ZrParser_TypeNameString_Get(state, returnType, nestedBuffer, sizeof(nestedBuffer));
        if (!function_type_name_append(buffer,
                                       sizeof(buffer),
                                       &writeIndex,
                                       returnText != ZR_NULL ? returnText : "unknown")) {
            return ZR_NULL;
        }
    }

    return ZrCore_String_Create(state, buffer, writeIndex);
}

static void function_type_signature_release(SZrCompilerState *cs,
                                            SZrArray *paramTypes,
                                            SZrArray *parameterPassingModes,
                                            SZrInferredType *returnType) {
    free_inferred_type_array(cs->state, paramTypes);
    if (parameterPassingModes->isValid) {
        ZrCore_Array_Free(cs->state, parameterPassingModes);
    }
    ZrParser_InferredType_Free(cs->state, returnType);
    ZrCore_Array_Construct(paramTypes);
    ZrCore_Array_Construct(parameterPassingModes);
    ZrParser_InferredType_Init(cs->state, returnType, ZR_VALUE_TYPE_OBJECT);
}

TZrBool type_inference_infer_function_type_signature(SZrCompilerState *cs,
                                                  const SZrFunctionType *funcType,
                                                  SZrArray *paramTypes,
                                                  SZrArray *parameterPassingModes,
                                                  SZrInferredType *returnType) {
    if (cs == ZR_NULL || funcType == ZR_NULL || paramTypes == ZR_NULL ||
        parameterPassingModes == ZR_NULL || returnType == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Array_Construct(paramTypes);
    ZrCore_Array_Construct(parameterPassingModes);
    ZrParser_InferredType_Init(cs->state, returnType, ZR_VALUE_TYPE_OBJECT);

    ZrCore_Array_Init(cs->state,
                      paramTypes,
                      sizeof(SZrInferredType),
                      funcType->params != ZR_NULL ? funcType->params->count : 0);
    ZrCore_Array_Init(cs->state,
                      parameterPassingModes,
                      sizeof(EZrParameterPassingMode),
                      funcType->params != ZR_NULL ? funcType->params->count : 0);

    if (funcType->params != ZR_NULL) {
        for (TZrSize index = 0; index < funcType->params->count; index++) {
            SZrAstNode *paramNode = funcType->params->nodes[index];
            SZrInferredType paramType;
            EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;

            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
                SZrParameter *param = &paramNode->data.parameter;
                passingMode = param->passingMode;
                if (param->typeInfo != ZR_NULL &&
                    !ZrParser_AstTypeToInferredType_Convert(cs, param->typeInfo, &paramType)) {
                    ZrParser_InferredType_Free(cs->state, &paramType);
                    function_type_signature_release(cs, paramTypes,
                                                    parameterPassingModes, returnType);
                    return ZR_FALSE;
                }
            }

            ZrCore_Array_Push(cs->state, paramTypes, &paramType);
            ZrCore_Array_Push(cs->state, parameterPassingModes, &passingMode);
        }
    }

    if (funcType->returnType != ZR_NULL &&
        !ZrParser_AstTypeToInferredType_Convert(cs, funcType->returnType, returnType)) {
        function_type_signature_release(cs, paramTypes, parameterPassingModes, returnType);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* The end of the type that starts at text: a comma, a closing bracket or the end of the text. */
static TZrSize function_type_name_end(const TZrChar *text) {
    TZrSize depth = 0u;
    TZrSize index;

    for (index = 0u; text[index] != '\0'; index++) {
        const TZrChar current = text[index];

        if (current == '-' && text[index + 1u] == '>') {
            index++;
        } else if (current == '(' || current == '<' || current == '[') {
            depth++;
        } else if (current == ')' || current == '>' || current == ']') {
            if (depth == 0u) {
                break;
            }
            depth--;
        } else if (current == ',' && depth == 0u) {
            break;
        }
    }
    return index;
}

typedef struct SZrFunctionTypePart {
    const SZrFunctionTypeParameterPrefix *prefix; /* null for a value parameter and for the return type */
    const TZrChar *text;
    TZrSize length;
    TZrBool isReturnType;
} SZrFunctionTypePart;

/* Reads the parameters of a function type and then its return type. The first call gets the text behind "fn(". */
static TZrBool function_type_next_part(const TZrChar **ioText, SZrFunctionTypePart *part) {
    const TZrChar *text = *ioText;

    memset(part, 0, sizeof(*part));
    if (*text == ')') {
        if (strncmp(text, ") -> ", 5u) != 0) {
            return ZR_FALSE;
        }
        part->text = text + 5;
        part->length = strlen(part->text);
        part->isReturnType = ZR_TRUE;
        return (TZrBool)(part->length > 0u);
    }
    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(CZrFunctionTypeParameterPrefixes) && part->prefix == ZR_NULL; index++) {
        const SZrFunctionTypeParameterPrefix *prefix = &CZrFunctionTypeParameterPrefixes[index];

        if (strncmp(text, prefix->text, strlen(prefix->text)) == 0) {
            part->prefix = prefix;
            text += strlen(prefix->text);
        }
    }
    part->text = text;
    part->length = function_type_name_end(text);
    text += part->length;
    if (part->length == 0u || (*text != ',' && *text != ')')) {
        return ZR_FALSE;
    }
    *ioText = strncmp(text, ", ", 2u) == 0 ? text + 2 : text;
    return ZR_TRUE;
}

/* The printed name of an array repeats the element: "int[]<int>". Returns the length of the part before the "<", or
 * zero for another type. */
static TZrSize function_type_array_prefix_length(const TZrChar *text, TZrSize length) {
    TZrSize depth = 0u;

    for (TZrSize index = length; index > 1u; index--) {
        const TZrChar current = text[index - 1u];

        if (current == '>' && text[index - 2u] != '-') {
            depth++;
        } else if (current == '<' && --depth == 0u) {
            return text[index - 2u] == ']' ? index - 1u : 0u;
        }
        if (depth == 0u) {
            break;
        }
    }
    return 0u;
}

static TZrBool function_type_name_part(SZrCompilerState *cs, const TZrChar *text, TZrSize length,
                                       SZrInferredType *result) {
    const TZrBool isFunction = (TZrBool)(strncmp(text, "fn(", 3u) == 0);
    const TZrSize arrayPrefix = function_type_array_prefix_length(text, length);
    TZrSize depth = 0u;
    SZrString *name;

    if (length == 0u || (length == 7u && memcmp(text, "unknown", 7u) == 0)) {
        return ZR_FALSE;
    }
    if (arrayPrefix != 0u) {
        SZrInferredType elementType;

        ZrParser_InferredType_Init(cs->state, &elementType, ZR_VALUE_TYPE_OBJECT);
        if (text[arrayPrefix - 2u] != '[' ||
            !function_type_name_part(cs, text + arrayPrefix + 1u, length - arrayPrefix - 2u, &elementType)) {
            ZrParser_InferredType_Free(cs->state, &elementType);
            return ZR_FALSE;
        }
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_ARRAY);
        result->protocolMask = ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE);
        result->typeName = ZrCore_String_Create(cs->state, (TZrNativeString)text, arrayPrefix);
        ZrCore_Array_Init(cs->state, &result->elementTypes, sizeof(SZrInferredType), 1u);
        ZrCore_Array_Push(cs->state, &result->elementTypes, &elementType);
        return ZR_TRUE;
    }
    /* A suffix can belong to the function type or to its return type. */
    if (isFunction && (text[length - 1u] == '?' || text[length - 1u] == ']')) {
        return ZR_FALSE;
    }
    /* A name with a word in front, such as "readonly P", has a meaning that the plain name does not have. */
    for (TZrSize index = 0u; !isFunction && index < length; index++) {
        if (text[index] == '<') {
            depth++;
        } else if (text[index] == '>') {
            depth--;
        } else if (text[index] == ' ' && depth == 0u) {
            return ZR_FALSE;
        }
    }
    name = ZrCore_String_Create(cs->state, (TZrNativeString)text, length);
    if (name == ZR_NULL) {
        return ZR_FALSE;
    }
    if (isFunction) {
        ZrParser_InferredType_InitFull(cs->state, result, ZR_VALUE_TYPE_CLOSURE, ZR_FALSE, name);
        return ZR_TRUE;
    }
    return inferred_type_from_type_name(cs, name, result);
}

TZrBool type_inference_function_signature_from_type_name(SZrCompilerState *cs, const SZrString *typeName,
                                                         const SZrFunctionCall *call,
                                                         SZrResolvedCallSignature *signature) {
    /* The type of an owner is not in its name. */
    static const TZrChar *const ownerNames[] = {"Unique<", "Shared<", "Weak<", "Gc<", "GcBox<"};
    const TZrChar *text = typeName != ZR_NULL ? ZrCore_String_GetNativeString((SZrString *)typeName) : ZR_NULL;

    if (cs == ZR_NULL || signature == ZR_NULL || text == ZR_NULL || strncmp(text, "fn(", 3u) != 0 ||
        compiler_call_has_spread_argument(call)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(ownerNames); index++) {
        if (strstr(text, ownerNames[index]) != ZR_NULL) {
            return ZR_FALSE;
        }
    }
    ZrParser_InferredType_Init(cs->state, &signature->returnType, ZR_VALUE_TYPE_OBJECT);
    ZrCore_Array_Init(cs->state, &signature->parameterTypes, sizeof(SZrInferredType), 4u);
    ZrCore_Array_Init(cs->state, &signature->parameterPassingModes, sizeof(EZrParameterPassingMode), 4u);

    text += 3;
    for (;;) {
        EZrParameterPassingMode mode;
        SZrFunctionTypePart part;
        SZrInferredType type;

        if (!function_type_next_part(&text, &part)) {
            goto failed;
        }
        if (part.isReturnType) {
            if ((call != ZR_NULL && call->args != ZR_NULL && call->args->count > signature->parameterTypes.length) ||
                !function_type_name_part(cs, part.text, part.length, &signature->returnType)) {
                goto failed;
            }
            break;
        }
        ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
        if (!function_type_name_part(cs, part.text, part.length, &type)) {
            ZrParser_InferredType_Free(cs->state, &type);
            goto failed;
        }
        mode = part.prefix != ZR_NULL ? part.prefix->mode : ZR_PARAMETER_PASSING_MODE_VALUE;
        type.parameterForm = part.prefix != ZR_NULL ? part.prefix->form : ZR_PARAMETER_SOURCE_VALUE;
        ZrCore_Array_Push(cs->state, &signature->parameterTypes, &type);
        ZrCore_Array_Push(cs->state, &signature->parameterPassingModes, &mode);
    }
    return ZR_TRUE;

failed:
    function_type_signature_release(cs, &signature->parameterTypes, &signature->parameterPassingModes,
                                    &signature->returnType);
    return ZR_FALSE;
}

static TZrBool function_type_append_replaced(SZrState *state, TZrChar *buffer, TZrSize bufferSize, TZrSize *writeIndex,
                                             const TZrChar *text, TZrSize length, FZrFunctionTypeNameReplace replace,
                                             TZrPtr userData) {
    const TZrBool isFunction = (TZrBool)(strncmp(text, "fn(", 3u) == 0);
    const TZrSize arrayPrefix = isFunction ? 0u : function_type_array_prefix_length(text, length);
    SZrString *name;

    if (arrayPrefix > 2u && text[arrayPrefix - 2u] == '[') {
        const TZrChar *element = text + arrayPrefix + 1u;
        const TZrSize elementLength = length - arrayPrefix - 2u;

        return (TZrBool)(function_type_append_replaced(state, buffer, bufferSize, writeIndex, element, elementLength,
                                                       replace, userData) &&
                         function_type_name_append(buffer, bufferSize, writeIndex, "[]<") &&
                         function_type_append_replaced(state, buffer, bufferSize, writeIndex, element, elementLength,
                                                       replace, userData) &&
                         function_type_name_append(buffer, bufferSize, writeIndex, ">"));
    }
    if (!isFunction && length > 1u && text[length - 1u] == '?') {
        return (TZrBool)(function_type_append_replaced(state, buffer, bufferSize, writeIndex, text, length - 1u, replace,
                                                       userData) &&
                         function_type_name_append(buffer, bufferSize, writeIndex, "?"));
    }
    name = ZrCore_String_Create(state, (TZrNativeString)text, length);
    name = name != ZR_NULL ? replace(state, name, userData) : ZR_NULL;
    return (TZrBool)(name != ZR_NULL &&
                     function_type_name_append(buffer, bufferSize, writeIndex, ZrCore_String_GetNativeString(name)));
}

SZrString *type_inference_replace_in_function_type_name(SZrState *state, SZrString *typeName,
                                                        FZrFunctionTypeNameReplace replace, TZrPtr userData) {
    TZrChar buffer[ZR_PARSER_DETAIL_BUFFER_LENGTH];
    TZrSize writeIndex = 0u;
    TZrBool isFirst = ZR_TRUE;
    const TZrChar *text;

    if (state == ZR_NULL || replace == ZR_NULL || !type_inference_is_function_type_name(typeName) ||
        !function_type_name_append(buffer, sizeof(buffer), &writeIndex, "fn(")) {
        return ZR_NULL;
    }
    text = ZrCore_String_GetNativeString(typeName) + 3;
    for (;;) {
        SZrFunctionTypePart part;

        if (!function_type_next_part(&text, &part) ||
            !function_type_name_append(buffer, sizeof(buffer), &writeIndex,
                                       part.isReturnType ? ") -> " : isFirst ? "" : ", ") ||
            !function_type_name_append(buffer, sizeof(buffer), &writeIndex,
                                       part.prefix != ZR_NULL ? part.prefix->text : "") ||
            !function_type_append_replaced(state, buffer, sizeof(buffer), &writeIndex, part.text, part.length, replace,
                                           userData)) {
            return ZR_NULL;
        }
        if (part.isReturnType) {
            return ZrCore_String_Create(state, buffer, writeIndex);
        }
        isFirst = ZR_FALSE;
    }
}

TZrBool type_inference_function_field_signature(SZrCompilerState *cs, const SZrTypeMemberInfo *memberInfo,
                                                const SZrFunctionCall *call, SZrResolvedCallSignature *signature) {
    const SZrFunctionType *functionType = type_inference_function_field_type(memberInfo);

    /* The declared type of a field in Box<int> still has the type parameters of Box<T>. */
    if (functionType != ZR_NULL && memberInfo->ownerTypeName != ZR_NULL &&
        strchr(ZrCore_String_GetNativeString(memberInfo->ownerTypeName), '<') != ZR_NULL &&
        type_inference_function_signature_from_type_name(cs, memberInfo->fieldTypeName, ZR_NULL, signature)) {
        return ZR_TRUE;
    }
    if (functionType != ZR_NULL) {
        return type_inference_infer_function_type_signature(
                cs, functionType, &signature->parameterTypes, &signature->parameterPassingModes, &signature->returnType);
    }
    return (TZrBool)(memberInfo != ZR_NULL && memberInfo->fieldType == ZR_NULL &&
                     (memberInfo->memberType == ZR_AST_CLASS_FIELD || memberInfo->memberType == ZR_AST_STRUCT_FIELD) &&
                     type_inference_function_signature_from_type_name(cs, memberInfo->fieldTypeName, call, signature));
}

TZrBool type_inference_property_can_hold_function(const SZrTypeMemberInfo *memberInfo) {
    return (TZrBool)(memberInfo != ZR_NULL && memberInfo->memberType == ZR_AST_PROPERTY_DECLARATION &&
                     (!memberInfo->hasStructuredReturnType ||
                      memberInfo->structuredReturnType.baseType == ZR_VALUE_TYPE_CLOSURE ||
                      memberInfo->structuredReturnType.baseType == ZR_VALUE_TYPE_OBJECT));
}
