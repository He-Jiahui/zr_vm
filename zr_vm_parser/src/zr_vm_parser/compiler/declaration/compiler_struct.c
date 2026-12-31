//
// Created by Auto on 2025/01/XX.
//

#include "compiler/compiler_import_type_alias.h"
#include "compiler/compiler_internal.h"
#include "compiler/compiler_type_prototype_lifecycle.h"
#include "compiler/compiler_module_values.h"
#include "compiler/compiler_type_field.h"
#include "compiler/declaration/compiler_interface_contracts.h"

#include "zr_vm_common/zr_ast_constants.h"

typedef char ZrCompilerRefFieldModifierMustMatchCore[
        ZR_DECLARATION_MODIFIER_REF_FIELD ==
                        ZR_COMPILED_MEMBER_MODIFIER_REF_FIELD
                ? 1
                : -1];
#include "compiler/compile_time/compile_time_executor_internal.h"
#include "compiler/declaration/compiler_announced_members.h"
#include "compiler/declaration/compiler_attribute_binding.h"
#include "type_inference/type_inference_internal.h"

SZrTypePrototypeInfo *find_compiler_type_prototype(SZrCompilerState *cs, SZrString *typeName);
TZrBool type_name_is_explicitly_available_in_context_inference(SZrCompilerState *cs, SZrString *typeName);

static void append_member_parameter_type(SZrCompilerState *cs,
                                                  SZrArray *parameterTypes,
                                                  SZrType *typeInfo) {
    SZrInferredType paramType;

    if (cs == ZR_NULL || parameterTypes == ZR_NULL) {
        return;
    }

    if (typeInfo != ZR_NULL && ZrParser_AstTypeToInferredType_Convert(cs, typeInfo, &paramType)) {
        ZrCore_Array_Push(cs->state, parameterTypes, &paramType);
        return;
    }

    ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
    ZrCore_Array_Push(cs->state, parameterTypes, &paramType);
}

void compiler_collect_member_parameter_types(SZrCompilerState *cs,
                                                    SZrArray *parameterTypes,
                                                    SZrAstNodeArray *params,
                                                    SZrAstNode *functionNode) {
    SZrAstNode *previousFunctionNode;

    if (cs == ZR_NULL || parameterTypes == ZR_NULL) {
        return;
    }

    previousFunctionNode = cs->currentFunctionNode;
    if (functionNode != ZR_NULL) {
        cs->currentFunctionNode = functionNode;
    }

    if (params == ZR_NULL || params->count == 0) {
        cs->currentFunctionNode = previousFunctionNode;
        return;
    }

    ZrCore_Array_Init(cs->state, parameterTypes, sizeof(SZrInferredType), params->count);
    for (TZrSize paramIndex = 0; paramIndex < params->count; paramIndex++) {
        SZrAstNode *paramNode = params->nodes[paramIndex];
        if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
            continue;
        }

        append_member_parameter_type(cs, parameterTypes, paramNode->data.parameter.typeInfo);
    }

    cs->currentFunctionNode = previousFunctionNode;
}

/* The parameter that takes the remaining arguments, or null. */
SZrParameter *compiler_member_rest_parameter(const SZrAstNode *declaration) {
    switch (declaration->type) {
        case ZR_AST_CLASS_METHOD:
            return declaration->data.classMethod.args;
        case ZR_AST_STRUCT_METHOD:
            return declaration->data.structMethod.args;
        case ZR_AST_CLASS_META_FUNCTION:
            return declaration->data.classMetaFunction.args;
        case ZR_AST_STRUCT_META_FUNCTION:
            return declaration->data.structMetaFunction.args;
        case ZR_AST_INTERFACE_METHOD_SIGNATURE:
            return declaration->data.interfaceMethodSignature.args;
        case ZR_AST_INTERFACE_META_SIGNATURE:
            return declaration->data.interfaceMetaSignature.args;
        default:
            return ZR_NULL;
    }
}

/* The type of the remaining arguments as a list of no or one type, to compare it like the types of the parameters. */
SZrArray compiler_member_rest_parameter_types(const SZrTypeMemberInfo *memberInfo) {
    SZrArray types;

    ZrCore_Array_Construct(&types);
    if (memberInfo->hasRestParameter) {
        types.head = (TZrBytePtr)&memberInfo->restParameterType;
        types.elementSize = sizeof(SZrInferredType);
        types.length = 1u;
        types.capacity = 1u;
        types.isValid = ZR_TRUE;
    }
    return types;
}

void compiler_collect_member_rest_parameter(SZrCompilerState *cs, SZrTypeMemberInfo *memberInfo,
                                            SZrAstNode *declaration) {
    const SZrParameter *parameter = compiler_member_rest_parameter(declaration);
    SZrAstNode *previousFunctionNode = cs->currentFunctionNode;

    if (parameter == ZR_NULL) {
        return;
    }
    cs->currentFunctionNode = declaration;
    memberInfo->hasRestParameter = (TZrBool)(
            parameter->typeInfo != ZR_NULL &&
            ZrParser_AstTypeToInferredType_Convert(cs, parameter->typeInfo, &memberInfo->restParameterType));
    cs->currentFunctionNode = previousFunctionNode;
    if (!memberInfo->hasRestParameter && !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Cannot bind the variadic array parameter", declaration->location);
    }
}

void compiler_struct_collect_parameter_metadata(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo,
        SZrAstNodeArray *params) {
    TZrUInt32 minArgumentCount;

    if (cs == ZR_NULL || memberInfo == ZR_NULL || params == ZR_NULL ||
        params->count == 0U) {
        return;
    }
    ZrCore_Array_Init(
            cs->state, &memberInfo->parameterNames, sizeof(SZrString *), params->count);
    ZrCore_Array_Init(
            cs->state,
            &memberInfo->parameterHasDefaultValues,
            sizeof(TZrBool),
            params->count);
    ZrCore_Array_Init(
            cs->state,
            &memberInfo->parameterDefaultValues,
            sizeof(SZrTypeValue),
            params->count);
    minArgumentCount = (TZrUInt32)params->count;
    for (TZrSize index = 0U; index < params->count; index++) {
        SZrAstNode *paramNode = params->nodes[index];
        SZrString *name = ZR_NULL;
        TZrBool hasDefault = ZR_FALSE;
        SZrTypeValue defaultValue;

        ZrCore_Value_ResetAsNull(&defaultValue);
        if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
            SZrParameter *parameter = &paramNode->data.parameter;
            name = parameter->name != ZR_NULL ? parameter->name->name : ZR_NULL;
            hasDefault = parameter->defaultValue != ZR_NULL;
            if (hasDefault && !ZrParser_Compiler_EvaluateCompileTimeExpression(
                                      cs, parameter->defaultValue, &defaultValue)) {
                ZrParser_Compiler_Error(
                        cs,
                        "Struct constructor default argument must be compile-time constant",
                        parameter->defaultValue->location);
                return;
            }
        }
        ZrCore_Array_Push(cs->state, &memberInfo->parameterNames, &name);
        ZrCore_Array_Push(
                cs->state, &memberInfo->parameterHasDefaultValues, &hasDefault);
        ZrCore_Array_Push(
                cs->state, &memberInfo->parameterDefaultValues, &defaultValue);
    }
    while (minArgumentCount > 0U) {
        TZrBool *hasDefault = (TZrBool *)ZrCore_Array_Get(
                &memberInfo->parameterHasDefaultValues,
                (TZrSize)minArgumentCount - 1U);
        if (hasDefault == ZR_NULL || !*hasDefault) {
            break;
        }
        minArgumentCount--;
    }
    memberInfo->minArgumentCount = minArgumentCount;
}

static SZrCanonicalParameterContract compiler_struct_parameter_contract(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *memberInfo,
        TZrSize index,
        const SZrCanonicalGenericBinding *genericBindings,
        TZrSize genericBindingCount) {
    SZrCanonicalParameterContract contract;
    const SZrInferredType *type = ZR_NULL;
    const EZrParameterPassingMode *passingMode = ZR_NULL;

    memset(&contract, 0, sizeof(contract));
    if (memberInfo != ZR_NULL && index < memberInfo->parameterTypes.length) {
        type = (const SZrInferredType *)ZrCore_Array_Get(
                (SZrArray *)&memberInfo->parameterTypes, index);
    }
    if (memberInfo != ZR_NULL && index < memberInfo->parameterPassingModes.length) {
        passingMode = (const EZrParameterPassingMode *)ZrCore_Array_Get(
                (SZrArray *)&memberInfo->parameterPassingModes, index);
    }
    contract.typeId = type != ZR_NULL
                              ? ZrParser_CanonicalType_FromInferredWithGenericBindings(
                                        cs->semanticContext,
                                        type,
                                        genericBindings,
                                        genericBindingCount)
                              : ZR_SEMANTIC_ID_INVALID;
    contract.escapeUpperBound = ZR_CANONICAL_ESCAPE_FUNCTION;
    contract.entryInitialization = ZR_CANONICAL_ENTRY_INITIALIZED;
    contract.exitInitialization = ZR_CANONICAL_EXIT_UNCHANGED;
    contract.acceptsTemporary = ZR_TRUE;
    contract.passingForm = ZR_CANONICAL_PASSING_VALUE;
    contract.callSiteMarker = ZR_CANONICAL_CALL_SITE_NONE;
    if (passingMode != ZR_NULL && *passingMode == ZR_PARAMETER_PASSING_MODE_REF) {
        contract.passingForm = ZR_CANONICAL_PASSING_REF;
        contract.acceptsTemporary = ZR_FALSE;
        contract.callSiteMarker = ZR_CANONICAL_CALL_SITE_REF;
    } else if (passingMode != ZR_NULL && *passingMode == ZR_PARAMETER_PASSING_MODE_OUT) {
        contract.passingForm = ZR_CANONICAL_PASSING_OUT;
        contract.entryInitialization = ZR_CANONICAL_ENTRY_UNINITIALIZED;
        contract.exitInitialization = ZR_CANONICAL_EXIT_DEFINITELY_INITIALIZED;
        contract.acceptsTemporary = ZR_FALSE;
        contract.callSiteMarker = ZR_CANONICAL_CALL_SITE_OUT;
    }
    return contract;
}

/* Give the constructor a symbol and publish its parameters, so struct init can choose it. */
static TZrBool compiler_struct_register_constructor(SZrCompilerState *cs,
                                                    TZrTypeId typeId,
                                                    SZrTypeMemberInfo *member,
                                                    const SZrArray *genericBindings) {
    const TZrSize parameterCount = member->parameterCount;
    SZrCanonicalConstructorParameter *parameters = ZR_NULL;
    TZrBool registered = ZR_FALSE;

    if (member->symbolId == ZR_SEMANTIC_ID_INVALID) {
        member->symbolId = ZrParser_Semantic_RegisterSymbol(
                cs->semanticContext,
                member->name,
                ZR_SEMANTIC_SYMBOL_KIND_FUNCTION,
                typeId,
                ZR_SEMANTIC_ID_INVALID,
                member->declarationNode,
                member->declarationNode != ZR_NULL ? member->declarationNode->location : (SZrFileRange){0});
        if (member->symbolId == ZR_SEMANTIC_ID_INVALID) {
            return ZR_FALSE;
        }
    }
    if (parameterCount > 0U) {
        parameters = (SZrCanonicalConstructorParameter *)ZrCore_Memory_RawMallocWithType(
                cs->state->global,
                sizeof(SZrCanonicalConstructorParameter) * parameterCount,
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (parameters == ZR_NULL) {
            return ZR_FALSE;
        }
        memset(parameters, 0, sizeof(SZrCanonicalConstructorParameter) * parameterCount);
        for (TZrSize index = 0U; index < parameterCount; index++) {
            SZrString **name = index < member->parameterNames.length
                                       ? (SZrString **)ZrCore_Array_Get(&member->parameterNames, index)
                                       : ZR_NULL;
            TZrBool *hasDefault = index < member->parameterHasDefaultValues.length
                                          ? (TZrBool *)ZrCore_Array_Get(&member->parameterHasDefaultValues, index)
                                          : ZR_NULL;
            parameters[index].name = name != ZR_NULL ? *name : ZR_NULL;
            parameters[index].contract = compiler_struct_parameter_contract(
                    cs,
                    member,
                    index,
                    genericBindings != ZR_NULL ? (const SZrCanonicalGenericBinding *)genericBindings->head : ZR_NULL,
                    genericBindings != ZR_NULL ? genericBindings->length : 0U);
            parameters[index].hasDefaultValue = hasDefault != ZR_NULL ? *hasDefault : ZR_FALSE;
            if (parameters[index].contract.typeId == ZR_SEMANTIC_ID_INVALID) {
                goto cleanup;
            }
        }
    }
    registered = ZrParser_CanonicalType_RegisterConstructorContract(
            cs->semanticContext,
            typeId,
            member->symbolId,
            parameters,
            parameterCount,
            member->accessModifier == ZR_ACCESS_PUBLIC);

cleanup:
    if (parameters != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(
                cs->state->global,
                parameters,
                sizeof(SZrCanonicalConstructorParameter) * parameterCount,
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    return registered;
}

/* Fills genericBindings, which the caller frees, when the struct has type parameters. */
static TZrBool compiler_struct_register_definition(SZrCompilerState *cs,
                                                   const SZrTypePrototypeInfo *info,
                                                   TZrTypeId typeId,
                                                   TZrSymbolId ownerSymbolId,
                                                   TZrUInt32 capabilityFlags,
                                                   SZrArray *genericBindings) {
    const TZrSize parameterCount = info->genericParameters.length;
    SZrArray genericParameterKinds;
    TZrBool registered = ZR_TRUE;

    if (parameterCount == 0U) {
        return ZrParser_CanonicalType_RegisterDefinition(
                cs->semanticContext, typeId, capabilityFlags, ZR_CANONICAL_GC_SCAN_FREE);
    }
    ZrCore_Array_Init(cs->state, &genericParameterKinds, sizeof(EZrCanonicalGenericArgumentKind), parameterCount);
    ZrCore_Array_Init(cs->state, genericBindings, sizeof(SZrCanonicalGenericBinding), parameterCount);
    for (TZrSize index = 0U; registered && index < parameterCount; index++) {
        const SZrTypeGenericParameterInfo *parameter = (const SZrTypeGenericParameterInfo *)ZrCore_Array_Get(
                (SZrArray *)&info->genericParameters, index);
        const TZrBool isType =
                (TZrBool)(parameter != ZR_NULL && parameter->genericKind == ZR_GENERIC_PARAMETER_TYPE);
        EZrCanonicalGenericArgumentKind parameterKind =
                isType ? ZR_CANONICAL_GENERIC_ARGUMENT_TYPE : ZR_CANONICAL_GENERIC_ARGUMENT_CONST_INT;
        SZrCanonicalGenericBinding binding;

        if (parameter == ZR_NULL || parameter->name == ZR_NULL ||
            (!isType && parameter->genericKind != ZR_GENERIC_PARAMETER_CONST_INT)) {
            registered = ZR_FALSE;
            break;
        }
        binding.name = parameter->name;
        binding.kind = isType ? ZR_CANONICAL_GENERIC_ARGUMENT_TYPE : ZR_CANONICAL_GENERIC_ARGUMENT_CONST_PARAMETER;
        binding.ownerSymbolId = ownerSymbolId;
        binding.ordinal = (TZrUInt32)index;
        binding.typeId = isType ? ZrParser_CanonicalType_InternGenericParameter(
                                          cs->semanticContext, ownerSymbolId, (TZrUInt32)index)
                                : ZR_SEMANTIC_ID_INVALID;
        registered = (TZrBool)(!isType || binding.typeId != ZR_SEMANTIC_ID_INVALID);
        ZrCore_Array_Push(cs->state, &genericParameterKinds, &parameterKind);
        ZrCore_Array_Push(cs->state, genericBindings, &binding);
    }
    registered = (TZrBool)(registered &&
                           ZrParser_CanonicalType_RegisterGenericDefinitionEx(
                                   cs->semanticContext,
                                   typeId,
                                   ownerSymbolId,
                                   (const EZrCanonicalGenericArgumentKind *)genericParameterKinds.head,
                                   genericParameterKinds.length,
                                   capabilityFlags,
                                   ZR_CANONICAL_GC_SCAN_FREE));
    ZrCore_Array_Free(cs->state, &genericParameterKinds);
    return registered;
}

static TZrBool compiler_struct_register_constructors(SZrCompilerState *cs,
                                                     SZrTypePrototypeInfo *info,
                                                     TZrTypeId typeId,
                                                     const SZrArray *genericBindings) {
    for (TZrSize index = 0U; index < info->members.length; index++) {
        SZrTypeMemberInfo *member = (SZrTypeMemberInfo *)ZrCore_Array_Get(&info->members, index);

        if (member != ZR_NULL && member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR &&
            member->name != ZR_NULL &&
            !compiler_struct_register_constructor(
                    cs, typeId, member, genericBindings->isValid ? genericBindings : ZR_NULL)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* Struct init of a type of another module chooses among the constructors its module exports. */
TZrBool compiler_struct_register_imported_definition(SZrCompilerState *cs, SZrTypePrototypeInfo *info) {
    TZrUInt32 capabilityFlags =
            ZR_CANONICAL_TYPE_CAPABILITY_VALUE_TYPE |
            ZR_CANONICAL_TYPE_CAPABILITY_VALUE_CONSTRUCTIBLE;
    TZrTypeId typeId;
    TZrSymbolId ownerSymbolId = ZR_SEMANTIC_ID_INVALID;
    SZrArray genericBindings;
    TZrBool registered;

    if (cs == ZR_NULL || info == ZR_NULL || info->name == ZR_NULL ||
        info->type != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT || cs->semanticContext == ZR_NULL) {
        return ZR_TRUE;
    }
    typeId = ZrParser_CanonicalType_FromName(cs->semanticContext, info->name);
    if (typeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    if ((info->modifierFlags & ZR_DECLARATION_MODIFIER_READONLY) != 0U) {
        capabilityFlags |= ZR_CANONICAL_TYPE_CAPABILITY_READONLY_TYPE;
    }
    if ((info->modifierFlags & ZR_DECLARATION_MODIFIER_REF_LIKE) != 0U) {
        capabilityFlags |= ZR_CANONICAL_TYPE_CAPABILITY_REF_LIKE;
    }
    if (info->genericParameters.length > 0U) {
        ownerSymbolId = ZrParser_Semantic_RegisterSymbol(cs->semanticContext, info->name,
                                                         ZR_SEMANTIC_SYMBOL_KIND_TYPE, typeId,
                                                         ZR_SEMANTIC_ID_INVALID, ZR_NULL, (SZrFileRange){0});
        if (ownerSymbolId == ZR_SEMANTIC_ID_INVALID) {
            return ZR_FALSE;
        }
    }
    ZrCore_Array_Construct(&genericBindings);
    registered = (TZrBool)(compiler_struct_register_definition(
                                   cs, info, typeId, ownerSymbolId, capabilityFlags, &genericBindings) &&
                           compiler_struct_register_constructors(cs, info, typeId, &genericBindings));
    if (genericBindings.isValid) {
        ZrCore_Array_Free(cs->state, &genericBindings);
    }
    return registered;
}

static TZrBool compiler_struct_register_canonical_definition(
        SZrCompilerState *cs,
        SZrString *typeName,
        SZrTypePrototypeInfo *info) {
    const SZrNamedTypeBinding *declarationBinding;
    const SZrSemanticSymbolRecord *typeSymbol;
    SZrArray genericBindings;
    TZrTypeId typeId;
    TZrSymbolId ownerSymbolId;
    TZrBool registered;
    TZrUInt32 capabilityFlags =
            ZR_CANONICAL_TYPE_CAPABILITY_VALUE_TYPE |
            ZR_CANONICAL_TYPE_CAPABILITY_VALUE_CONSTRUCTIBLE;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL || cs->typeEnv == ZR_NULL ||
        typeName == ZR_NULL || info == ZR_NULL || info->declarationNode == ZR_NULL ||
        info->declarationNode->type != ZR_AST_STRUCT_DECLARATION ||
        info->declarationNode->data.structDeclaration.name == ZR_NULL) {
        return ZR_FALSE;
    }
    declarationBinding = ZrParser_TypeEnvironment_FindTypeBindingWithContext(
            cs->typeEnv, typeName,
            info->declarationNode->data.structDeclaration.name->syntaxContext);
    if (declarationBinding == ZR_NULL ||
        declarationBinding->declarationNode != info->declarationNode ||
        declarationBinding->typeId == ZR_SEMANTIC_ID_INVALID ||
        declarationBinding->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    /* Copy identity before canonical interning or symbol publication grows tables. */
    typeId = declarationBinding->typeId;
    ownerSymbolId = declarationBinding->symbolId;
    typeSymbol = ZrParser_Semantic_FindSymbolById(cs->semanticContext, ownerSymbolId);
    if (typeSymbol == ZR_NULL || typeSymbol->kind != ZR_SEMANTIC_SYMBOL_KIND_TYPE ||
        typeSymbol->astNode != info->declarationNode) {
        return ZR_FALSE;
    }
    ZrCore_Array_Construct(&genericBindings);
    if (info != ZR_NULL &&
        (info->modifierFlags & ZR_DECLARATION_MODIFIER_READONLY) != 0U) {
        capabilityFlags |= ZR_CANONICAL_TYPE_CAPABILITY_READONLY_TYPE;
    }
    if (info != ZR_NULL &&
        (info->modifierFlags & ZR_DECLARATION_MODIFIER_REF_LIKE) != 0U) {
        capabilityFlags |= ZR_CANONICAL_TYPE_CAPABILITY_REF_LIKE;
    }

    if (!compiler_struct_register_definition(
                cs, info, typeId, ownerSymbolId, capabilityFlags, &genericBindings)) {
        if (genericBindings.isValid) {
            ZrCore_Array_Free(cs->state, &genericBindings);
        }
        return ZR_FALSE;
    }
    if (info == ZR_NULL) {
        if (genericBindings.isValid) {
            ZrCore_Array_Free(cs->state, &genericBindings);
        }
        return ZR_TRUE;
    }
    for (TZrSize memberIndex = 0U; memberIndex < info->members.length; memberIndex++) {
        SZrTypeMemberInfo *member = (SZrTypeMemberInfo *)ZrCore_Array_Get(
                &info->members, memberIndex);

        if (member == ZR_NULL || member->declarationNode == ZR_NULL ||
            member->declarationNode->type != ZR_AST_STRUCT_METHOD ||
            member->name == ZR_NULL || member->symbolId != ZR_SEMANTIC_ID_INVALID) {
            continue;
        }
        if (!compiler_type_member_register_function_symbol(cs, member)) {
            if (genericBindings.isValid) {
                ZrCore_Array_Free(cs->state, &genericBindings);
            }
            return ZR_FALSE;
        }
    }
    registered = compiler_struct_register_constructors(cs, info, typeId, &genericBindings);
    if (genericBindings.isValid) {
        ZrCore_Array_Free(cs->state, &genericBindings);
    }
    return registered;
}

void compiler_collect_parameter_passing_modes(SZrState *state,
                                              SZrArray *parameterPassingModes,
                                              SZrAstNodeArray *params) {
    if (state == ZR_NULL || parameterPassingModes == ZR_NULL || params == ZR_NULL || params->count == 0) {
        return;
    }

    ZrCore_Array_Init(state, parameterPassingModes, sizeof(EZrParameterPassingMode), params->count);
    for (TZrSize paramIndex = 0; paramIndex < params->count; paramIndex++) {
        SZrAstNode *paramNode = params->nodes[paramIndex];
        EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
        if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
            continue;
        }

        passingMode = paramNode->data.parameter.passingMode;
        ZrCore_Array_Push(state, parameterPassingModes, &passingMode);
    }
}

SZrString *get_type_name_from_inferred_type(SZrCompilerState *cs, const SZrInferredType *inferredType) {
    if (cs == ZR_NULL || inferredType == ZR_NULL) {
        return ZR_NULL;
    }
    
    // 如果有用户定义类型名，直接返回
    if (inferredType->typeName != ZR_NULL) {
        return inferredType->typeName;
    }
    
    // 根据基础类型返回对应的类型名称字符串
    const char *typeNameStr = ZR_NULL;
    switch (inferredType->baseType) {
        case ZR_VALUE_TYPE_INT8: typeNameStr = "i8"; break;
        case ZR_VALUE_TYPE_INT16: typeNameStr = "i16"; break;
        case ZR_VALUE_TYPE_INT32: typeNameStr = "i32"; break;
        case ZR_VALUE_TYPE_INT64: typeNameStr = "int"; break;
        case ZR_VALUE_TYPE_UINT8: typeNameStr = "u8"; break;
        case ZR_VALUE_TYPE_UINT16: typeNameStr = "u16"; break;
        case ZR_VALUE_TYPE_UINT32: typeNameStr = "u32"; break;
        case ZR_VALUE_TYPE_UINT64: typeNameStr = "uint"; break;
        case ZR_VALUE_TYPE_FLOAT: typeNameStr = "float"; break;
        case ZR_VALUE_TYPE_DOUBLE: typeNameStr = "double"; break;
        case ZR_VALUE_TYPE_BOOL: typeNameStr = "bool"; break;
        case ZR_VALUE_TYPE_STRING: typeNameStr = "string"; break;
        case ZR_VALUE_TYPE_OBJECT: typeNameStr = "object"; break;
        default: typeNameStr = "object"; break;
    }
    
    if (typeNameStr != ZR_NULL) {
        return ZrCore_String_CreateFromNative(cs->state, (TZrNativeString)typeNameStr);
    }
    
    return ZR_NULL;
}

static TZrBool compiler_append_text_fragment(char *buffer,
                                             TZrSize bufferSize,
                                             TZrSize *offset,
                                             const TZrChar *fragment) {
    TZrSize fragmentLength;

    if (buffer == ZR_NULL || offset == ZR_NULL || fragment == ZR_NULL) {
        return ZR_FALSE;
    }

    fragmentLength = strlen(fragment);
    if (*offset + fragmentLength + 1 > bufferSize) {
        return ZR_FALSE;
    }

    memcpy(buffer + *offset, fragment, fragmentLength);
    *offset += fragmentLength;
    buffer[*offset] = '\0';
    return ZR_TRUE;
}

static TZrBool compiler_append_ast_node_display_text(SZrCompilerState *cs,
                                                     const SZrAstNode *node,
                                                     char *buffer,
                                                     TZrSize bufferSize,
                                                     TZrSize *offset) {
    if (cs == ZR_NULL || node == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (node->type) {
        case ZR_AST_TYPE: {
            SZrString *typeName = extract_type_name_string(cs, (SZrType *)&node->data.type);
            return typeName != ZR_NULL &&
                   compiler_append_text_fragment(buffer, bufferSize, offset, ZrCore_String_GetNativeString(typeName));
        }
        case ZR_AST_IDENTIFIER_LITERAL:
            return node->data.identifier.name != ZR_NULL &&
                   compiler_append_text_fragment(buffer,
                                                bufferSize,
                                                offset,
                                                ZrCore_String_GetNativeString(node->data.identifier.name));
        case ZR_AST_INTEGER_LITERAL:
            if (node->data.integerLiteral.literal != ZR_NULL) {
                return compiler_append_text_fragment(buffer,
                                                     bufferSize,
                                                     offset,
                                                     ZrCore_String_GetNativeString(node->data.integerLiteral.literal));
            }
            {
                char integerBuffer[ZR_PARSER_INTEGER_BUFFER_LENGTH];
                snprintf(integerBuffer, sizeof(integerBuffer), "%lld", (long long)node->data.integerLiteral.value);
                return compiler_append_text_fragment(buffer, bufferSize, offset, integerBuffer);
            }
        case ZR_AST_FLOAT_LITERAL:
            if (node->data.floatLiteral.literal != ZR_NULL) {
                return compiler_append_text_fragment(buffer,
                                                     bufferSize,
                                                     offset,
                                                     ZrCore_String_GetNativeString(node->data.floatLiteral.literal));
            }
            return ZR_FALSE;
        case ZR_AST_UNARY_EXPRESSION:
            return node->data.unaryExpression.op.op != ZR_NULL &&
                   compiler_append_text_fragment(buffer, bufferSize, offset, node->data.unaryExpression.op.op) &&
                   compiler_append_ast_node_display_text(cs,
                                                        node->data.unaryExpression.argument,
                                                        buffer,
                                                        bufferSize,
                                                        offset);
        case ZR_AST_BINARY_EXPRESSION:
            return compiler_append_ast_node_display_text(cs,
                                                        node->data.binaryExpression.left,
                                                        buffer,
                                                        bufferSize,
                                                        offset) &&
                   compiler_append_text_fragment(buffer, bufferSize, offset, " ") &&
                   node->data.binaryExpression.op.op != ZR_NULL &&
                   compiler_append_text_fragment(buffer, bufferSize, offset, node->data.binaryExpression.op.op) &&
                   compiler_append_text_fragment(buffer, bufferSize, offset, " ") &&
                   compiler_append_ast_node_display_text(cs,
                                                        node->data.binaryExpression.right,
                                                        buffer,
                                                        bufferSize,
                                                        offset);
        default:
            return ZR_FALSE;
    }
}

static SZrString *compiler_extract_unqualified_type_head_name(const SZrType *typeInfo) {
    if (typeInfo == ZR_NULL || typeInfo->name == ZR_NULL || typeInfo->subType != ZR_NULL) {
        return ZR_NULL;
    }

    if (typeInfo->name->type == ZR_AST_IDENTIFIER_LITERAL) {
        return typeInfo->name->data.identifier.name;
    }

    if (typeInfo->name->type == ZR_AST_GENERIC_TYPE &&
        typeInfo->name->data.genericType.name != ZR_NULL) {
        return typeInfo->name->data.genericType.name->name;
    }

    return ZR_NULL;
}

static const TZrChar *compiler_builtin_canonical_name(const TZrChar *typeNameText) {
    if (typeNameText == ZR_NULL) {
        return ZR_NULL;
    }

    if (strcmp(typeNameText, "Iterable") == 0) {
        return "zr.iteration.Iterable";
    }
    if (strcmp(typeNameText, "Enumerator") == 0) {
        return "zr.iteration.Enumerator";
    }
    if (strcmp(typeNameText, "Iterator") == 0) {
        return "zr.iteration.Iterator";
    }
    if (strcmp(typeNameText, "ArrayLike") == 0) {
        return "zr.builtin.IArrayLike";
    }
    if (strcmp(typeNameText, "Equatable") == 0) {
        return "zr.builtin.IEquatable";
    }
    if (strcmp(typeNameText, "Hashable") == 0) {
        return "zr.builtin.IHashable";
    }
    if (strcmp(typeNameText, "Comparable") == 0) {
        return "zr.builtin.IComparable";
    }
    if (strcmp(typeNameText, "zr.system.reflect.Type") == 0 ||
        strcmp(typeNameText, "zr.system.reflect.CallableType") == 0 ||
        strcmp(typeNameText, "TypeInfo") == 0) {
        return "zr.builtin.TypeInfo";
    }
    if (strcmp(typeNameText, "IArrayLike") == 0) {
        return "zr.builtin.IArrayLike";
    }
    if (strcmp(typeNameText, "IEquatable") == 0) {
        return "zr.builtin.IEquatable";
    }
    if (strcmp(typeNameText, "IHashable") == 0) {
        return "zr.builtin.IHashable";
    }
    if (strcmp(typeNameText, "IComparable") == 0) {
        return "zr.builtin.IComparable";
    }
    if (strcmp(typeNameText, "IComparer") == 0) {
        return "zr.builtin.IComparer";
    }
    if (strcmp(typeNameText, "Object") == 0) {
        return "zr.builtin.Object";
    }
    if (strcmp(typeNameText, "Module") == 0) {
        return "zr.builtin.Module";
    }
    if (strcmp(typeNameText, "Integer") == 0) {
        return "zr.builtin.Integer";
    }
    if (strcmp(typeNameText, "Float") == 0) {
        return "zr.builtin.Float";
    }
    if (strcmp(typeNameText, "Double") == 0) {
        return "zr.builtin.Double";
    }
    if (strcmp(typeNameText, "String") == 0) {
        return "zr.builtin.String";
    }
    if (strcmp(typeNameText, "Bool") == 0) {
        return "zr.builtin.Bool";
    }
    if (strcmp(typeNameText, "Byte") == 0) {
        return "zr.builtin.Byte";
    }
    if (strcmp(typeNameText, "Char") == 0) {
        return "zr.builtin.Char";
    }
    if (strcmp(typeNameText, "UInt64") == 0) {
        return "zr.builtin.UInt64";
    }

    return ZR_NULL;
}

static TZrBool compiler_report_missing_explicit_type_binding(SZrCompilerState *cs,
                                                             SZrString *typeName,
                                                             SZrFileRange location) {
    TZrNativeString typeNameText = ZR_NULL;
    TZrChar errorBuffer[ZR_PARSER_ERROR_BUFFER_LENGTH];
    const TZrChar *canonicalBuiltinName = ZR_NULL;

    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeName->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        typeNameText = ZrCore_String_GetNativeStringShort(typeName);
    } else {
        typeNameText = ZrCore_String_GetNativeString(typeName);
    }

    canonicalBuiltinName = compiler_builtin_canonical_name(typeNameText);

    if (typeNameText != ZR_NULL && canonicalBuiltinName != ZR_NULL) {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Type name '%s' is not implicitly visible; use '%s' via explicit import or module qualifier",
                 typeNameText,
                 canonicalBuiltinName);
    } else if (typeNameText != ZR_NULL) {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Unqualified type name '%s' requires an explicit module qualifier or destructuring import",
                 typeNameText);
    } else {
        snprintf(errorBuffer,
                 sizeof(errorBuffer),
                 "Unqualified type name requires an explicit module qualifier or destructuring import");
    }

    ZrParser_Compiler_Error(cs, errorBuffer, location);
    return ZR_FALSE;
}

static TZrBool compiler_type_requires_explicit_binding(SZrCompilerState *cs,
                                                       const SZrType *typeInfo,
                                                       SZrFileRange location) {
    SZrString *headTypeName;
    SZrString *qualifiedTypeName;
    SZrTypePrototypeInfo *prototype;
    TZrNativeString headTypeNameText = ZR_NULL;
    TZrNativeString qualifiedTypeNameText = ZR_NULL;

    if (cs == ZR_NULL || typeInfo == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeInfo->isImplicitBuiltinType) {
        return ZR_FALSE;
    }

    qualifiedTypeName = extract_type_name_string(cs, (SZrType *)typeInfo);
    if (qualifiedTypeName != ZR_NULL) {
        qualifiedTypeNameText = ZrCore_String_GetNativeString(qualifiedTypeName);
        if (qualifiedTypeNameText != ZR_NULL &&
            compiler_builtin_canonical_name(qualifiedTypeNameText) != ZR_NULL &&
            find_compiler_type_prototype(cs, qualifiedTypeName) == ZR_NULL) {
            compiler_report_missing_explicit_type_binding(cs, qualifiedTypeName, location);
            return ZR_TRUE;
        }
    }

    headTypeName = compiler_extract_unqualified_type_head_name(typeInfo);
    if (headTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype(cs, headTypeName);
    if (headTypeName->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        headTypeNameText = ZrCore_String_GetNativeStringShort(headTypeName);
    } else {
        headTypeNameText = ZrCore_String_GetNativeString(headTypeName);
    }

    if (type_name_is_explicitly_available_in_context_inference(cs, headTypeName)) {
        return ZR_FALSE;
    }

    if ((prototype == ZR_NULL || prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) &&
        compiler_builtin_canonical_name(headTypeNameText) == ZR_NULL) {
        return ZR_FALSE;
    }

    compiler_report_missing_explicit_type_binding(cs, headTypeName, location);
    return ZR_TRUE;
}

static SZrString *append_array_dimensions_to_type_name(SZrCompilerState *cs,
                                                       SZrString *typeName,
                                                       TZrInt32 dimensions) {
    char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
    TZrSize offset = 0;

    if (dimensions == 0) {
        return typeName;
    }
    buffer[0] = '\0';
    if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ZrCore_String_GetNativeString(typeName))) {
        return ZR_NULL;
    }
    for (TZrInt32 index = 0; index < dimensions; index++) {
        if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, "[]")) {
            return ZR_NULL;
        }
    }
    return ZrCore_String_Create(cs->state, buffer, offset);
}

static SZrString *append_nullable_annotation_to_type_name(SZrCompilerState *cs, const SZrType *type, SZrString *typeName) {
    char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
    TZrSize offset = 0;

    if (typeName == ZR_NULL || !type->nullableAnnotation) {
        return typeName;
    }
    buffer[0] = '\0';
    if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ZrCore_String_GetNativeString(typeName)) ||
        !compiler_append_text_fragment(buffer, sizeof(buffer), &offset, "?")) {
        return ZR_NULL;
    }
    return ZrCore_String_Create(cs->state, buffer, offset);
}

SZrString *extract_generic_argument_name_string(SZrCompilerState *cs, SZrAstNode *node) {
    char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
    TZrSize offset = 0;
    SZrInferredType inferredType;

    if (cs == ZR_NULL || node == ZR_NULL) {
        return ZR_NULL;
    }

    if (node->type == ZR_AST_TYPE) {
        if (compiler_type_requires_explicit_binding(cs, &node->data.type, node->location)) {
            return ZR_NULL;
        }

        if (node->data.type.name != ZR_NULL &&
            (node->data.type.name->type == ZR_AST_IDENTIFIER_LITERAL ||
             node->data.type.name->type == ZR_AST_GENERIC_TYPE ||
             node->data.type.name->type == ZR_AST_TUPLE_TYPE)) {
            /* `module.Name` and the type itself must give the same generic instance. */
            SZrString *moduleTypeName = type_inference_script_module_type_name(cs, &node->data.type);
            SZrString *displayTypeName = moduleTypeName != ZR_NULL
                    ? append_array_dimensions_to_type_name(cs, moduleTypeName, node->data.type.dimensions)
                    : extract_type_name_string(cs, &node->data.type);
            if (displayTypeName != ZR_NULL) {
                return append_nullable_annotation_to_type_name(cs, &node->data.type, displayTypeName);
            }
        }

        ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_AstTypeToInferredType_Convert(cs, &node->data.type, &inferredType)) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            return ZR_NULL;
        }

        if (inferredType.typeName != ZR_NULL) {
            SZrString *result = inferredType.typeName;
            inferredType.typeName = ZR_NULL;
            ZrParser_InferredType_Free(cs->state, &inferredType);
            return append_nullable_annotation_to_type_name(cs, &node->data.type, result);
        }

        ZrParser_InferredType_Free(cs->state, &inferredType);
    }

    if (node->type != ZR_AST_TYPE) {
        SZrTypeValue evaluatedValue;
        if (ZrParser_Compiler_EvaluateCompileTimeExpression(cs, node, &evaluatedValue)) {
            char integerBuffer[ZR_PARSER_INTEGER_BUFFER_LENGTH];

            switch (evaluatedValue.type) {
                case ZR_VALUE_TYPE_INT8:
                case ZR_VALUE_TYPE_INT16:
                case ZR_VALUE_TYPE_INT32:
                case ZR_VALUE_TYPE_INT64:
                    snprintf(integerBuffer,
                             sizeof(integerBuffer),
                             "%lld",
                             (long long)evaluatedValue.value.nativeObject.nativeInt64);
                    return ZrCore_String_CreateFromNative(cs->state, integerBuffer);
                case ZR_VALUE_TYPE_UINT8:
                case ZR_VALUE_TYPE_UINT16:
                case ZR_VALUE_TYPE_UINT32:
                case ZR_VALUE_TYPE_UINT64:
                    snprintf(integerBuffer,
                             sizeof(integerBuffer),
                             "%llu",
                             (unsigned long long)evaluatedValue.value.nativeObject.nativeUInt64);
                    return ZrCore_String_CreateFromNative(cs->state, integerBuffer);
                default:
                    break;
            }
        }
    }

    if (!compiler_append_ast_node_display_text(cs, node, buffer, sizeof(buffer), &offset)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(cs->state, buffer, offset);
}

static SZrString *compiler_extract_type_name_node_string(SZrCompilerState *cs, SZrAstNode *typeNameNode) {
    if (cs == ZR_NULL || typeNameNode == ZR_NULL) {
        return ZR_NULL;
    }

    if (typeNameNode->type == ZR_AST_IDENTIFIER_LITERAL) {
        return typeNameNode->data.identifier.name;
    }

    if (typeNameNode->type == ZR_AST_GENERIC_TYPE) {
        SZrGenericType *genericType = &typeNameNode->data.genericType;
        char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
        TZrSize offset = 0;

        if (genericType->name == ZR_NULL || genericType->name->name == ZR_NULL) {
            return ZR_NULL;
        }

        buffer[0] = '\0';
        if (!compiler_append_text_fragment(buffer,
                                           sizeof(buffer),
                                           &offset,
                                           ZrCore_String_GetNativeString(compiler_imported_generic_name(
                                                   cs,
                                                   genericType->name->name,
                                                   genericType->name->syntaxContext))) ||
            !compiler_append_text_fragment(buffer, sizeof(buffer), &offset, "<")) {
            return ZR_NULL;
        }

        if (genericType->params != ZR_NULL) {
            for (TZrSize index = 0; index < genericType->params->count; index++) {
                SZrAstNode *paramNode = genericType->params->nodes[index];
                SZrString *paramTypeName;

                if (index > 0 && !compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ", ")) {
                    return ZR_NULL;
                }

                paramTypeName = extract_generic_argument_name_string(cs, paramNode);
                if (paramTypeName == ZR_NULL ||
                    !compiler_append_text_fragment(buffer,
                                                   sizeof(buffer),
                                                   &offset,
                                                   ZrCore_String_GetNativeString(paramTypeName))) {
                    return ZR_NULL;
                }
            }
        }

        if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ">")) {
            return ZR_NULL;
        }

        return ZrCore_String_Create(cs->state, buffer, offset);
    }

    if (typeNameNode->type == ZR_AST_TUPLE_TYPE) {
        SZrTupleType *tupleType = &typeNameNode->data.tupleType;
        char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
        TZrSize offset = 0;

        buffer[0] = '\0';
        if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, "(")) {
            return ZR_NULL;
        }

        if (tupleType->elements != ZR_NULL) {
            for (TZrSize index = 0; index < tupleType->elements->count; index++) {
                SZrAstNode *elemNode = tupleType->elements->nodes[index];
                SZrString *elemTypeName;

                if (index > 0 && !compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ", ")) {
                    return ZR_NULL;
                }

                elemTypeName = extract_generic_argument_name_string(cs, elemNode);
                if (elemTypeName == ZR_NULL ||
                    !compiler_append_text_fragment(buffer,
                                                   sizeof(buffer),
                                                   &offset,
                                                   ZrCore_String_GetNativeString(elemTypeName))) {
                    return ZR_NULL;
                }
            }
        }

        if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ")")) {
            return ZR_NULL;
        }

        return ZrCore_String_Create(cs->state, buffer, offset);
    }

    return ZR_NULL;
}

// 辅助函数：从类型节点提取类型名称字符串
SZrString *extract_type_name_string(SZrCompilerState *cs, SZrType *type) {
    SZrString *baseName;
    char buffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
    TZrSize offset = 0;
    EZrOwnershipQualifier ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    const SZrType *ownershipInnerType = ZR_NULL;

    if (cs == ZR_NULL || type == ZR_NULL || type->name == ZR_NULL) {
        return ZR_NULL;
    }

    if (ZrParser_AstType_TryUnwrapOwnershipGeneric(type, &ownershipQualifier, &ownershipInnerType)) {
        ZR_UNUSED_PARAMETER(ownershipQualifier);
        return extract_type_name_string(cs, (SZrType *)ownershipInnerType);
    }

    baseName = compiler_extract_type_name_node_string(cs, type->name);
    if (baseName == ZR_NULL) {
        return ZR_NULL;
    }

    buffer[0] = '\0';
    if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ZrCore_String_GetNativeString(baseName))) {
        return ZR_NULL;
    }

    if (type->subType != ZR_NULL) {
        SZrString *subTypeName = extract_type_name_string(cs, type->subType);
        if (subTypeName == ZR_NULL ||
            !compiler_append_text_fragment(buffer, sizeof(buffer), &offset, ".") ||
            !compiler_append_text_fragment(buffer,
                                           sizeof(buffer),
                                           &offset,
                                           ZrCore_String_GetNativeString(subTypeName))) {
            return ZR_NULL;
        }
    }

    for (TZrInt32 index = 0; index < type->dimensions; index++) {
        if (!compiler_append_text_fragment(buffer, sizeof(buffer), &offset, "[]")) {
            return ZR_NULL;
        }
    }

    return ZrCore_String_Create(cs->state, buffer, offset);
}

void compiler_collect_generic_parameter_info(SZrCompilerState *cs,
                                             SZrArray *genericParameters,
                                             SZrGenericDeclaration *genericDeclaration) {
    if (cs == ZR_NULL || genericParameters == ZR_NULL || genericDeclaration == ZR_NULL ||
        genericDeclaration->params == ZR_NULL) {
        return;
    }

    if (!genericParameters->isValid || genericParameters->head == ZR_NULL ||
        genericParameters->capacity == 0 || genericParameters->elementSize == 0) {
        ZrCore_Array_Init(cs->state,
                          genericParameters,
                          sizeof(SZrTypeGenericParameterInfo),
                          genericDeclaration->params->count > 0 ? genericDeclaration->params->count : 1);
    }

    for (TZrSize index = 0; index < genericDeclaration->params->count; index++) {
        SZrAstNode *paramNode = genericDeclaration->params->nodes[index];
        SZrTypeGenericParameterInfo genericInfo;
        SZrParameter *parameter;

        if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
            continue;
        }

        parameter = &paramNode->data.parameter;
        memset(&genericInfo, 0, sizeof(genericInfo));
        genericInfo.name = parameter->name != ZR_NULL ? parameter->name->name : ZR_NULL;
        genericInfo.genericKind = parameter->genericKind;
        genericInfo.variance = parameter->variance;
        genericInfo.requiresClass = parameter->genericRequiresClass;
        genericInfo.requiresStruct = parameter->genericRequiresStruct;
        genericInfo.requiresNew = parameter->genericRequiresNew;
        genericInfo.requiresOwner = parameter->genericRequiresOwner;
        genericInfo.requiredOwnershipQualifier = parameter->genericRequiredOwnershipQualifier;
        ZrCore_Array_Init(cs->state,
                          &genericInfo.constraintTypeNames,
                          sizeof(SZrString *),
                          parameter->genericTypeConstraints != ZR_NULL ? parameter->genericTypeConstraints->count : 1);

        if (parameter->genericTypeConstraints != ZR_NULL) {
            for (TZrSize constraintIndex = 0; constraintIndex < parameter->genericTypeConstraints->count;
                 constraintIndex++) {
                SZrAstNode *constraintNode = parameter->genericTypeConstraints->nodes[constraintIndex];
                SZrString *constraintName;

                if (constraintNode == ZR_NULL || constraintNode->type != ZR_AST_TYPE) {
                    continue;
                }

                constraintName = extract_generic_argument_name_string(cs, constraintNode);
                if (constraintName != ZR_NULL) {
                    ZrCore_Array_Push(cs->state, &genericInfo.constraintTypeNames, &constraintName);
                }
            }
        }

        ZrCore_Array_Push(cs->state, genericParameters, &genericInfo);
    }
}

// 辅助函数：计算类型的大小（字节数）
// 返回0表示未知类型，需要在运行时确定
static TZrUInt32 compiler_inferred_type_field_size(EZrValueType baseType) {
    switch (baseType) {
        case ZR_VALUE_TYPE_INT8: return sizeof(TZrInt8);
        case ZR_VALUE_TYPE_INT16: return sizeof(TZrInt16);
        case ZR_VALUE_TYPE_INT32: return sizeof(TZrInt32);
        case ZR_VALUE_TYPE_INT64: return sizeof(TZrInt64);
        case ZR_VALUE_TYPE_UINT8: return sizeof(TZrUInt8);
        case ZR_VALUE_TYPE_UINT16: return sizeof(TZrUInt16);
        case ZR_VALUE_TYPE_UINT32: return sizeof(TZrUInt32);
        case ZR_VALUE_TYPE_UINT64: return sizeof(TZrUInt64);
        case ZR_VALUE_TYPE_FLOAT: return sizeof(TZrFloat32);
        case ZR_VALUE_TYPE_DOUBLE: return sizeof(TZrDouble);
        case ZR_VALUE_TYPE_BOOL: return sizeof(TZrBool);
        case ZR_VALUE_TYPE_STRING:
        case ZR_VALUE_TYPE_OBJECT:
        case ZR_VALUE_TYPE_ARRAY:
        case ZR_VALUE_TYPE_CLOSURE:
            return sizeof(SZrTypeValue);
        default:
            return sizeof(SZrTypeValue);
    }
}

// 编译 struct 声明
/* Fills in everything but the members. */
static TZrBool struct_describe(SZrCompilerState *cs, SZrAstNode *node, SZrTypePrototypeInfo *info) {
    SZrStructDeclaration *structDecl = &node->data.structDeclaration;
    SZrString *typeName = structDecl->name->name;

    // 创建 prototype 信息结构
    memset(info, 0, sizeof(*info));
    info->name = typeName;
    info->declarationNode = node;
    info->type = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
    info->accessModifier = structDecl->accessModifier;
    info->modifierFlags = ZR_DECLARATION_MODIFIER_NONE;
    if (structDecl->isReadonly) {
        info->modifierFlags |= ZR_DECLARATION_MODIFIER_READONLY;
    }
    if (structDecl->isRefLike) {
        info->modifierFlags |= ZR_DECLARATION_MODIFIER_REF_LIKE;
    }
    info->isImportedNative = ZR_FALSE;
    info->allowValueConstruction = ZR_TRUE;
    info->allowBoxedConstruction = (TZrBool)!structDecl->isRefLike;
    info->hasDecoratorMetadata = ZR_FALSE;
    info->layoutByteSize = 0;
    info->layoutByteAlign = 0;
    ZrCore_Value_ResetAsNull(&info->decoratorMetadataValue);

    if (cs->typeEnv != ZR_NULL &&
        !ZrParser_TypeEnvironment_RegisterTypeDeclaration(
                cs->state, cs->typeEnv, typeName, node)) {
        ZrParser_Compiler_Error(cs, "Failed to register struct symbol before expansion", node->location);
        return ZR_FALSE;
    }

    if (cs->typeEnv != ZR_NULL) {
        const SZrNamedTypeBinding *binding =
                ZrParser_TypeEnvironment_FindTypeBindingWithContext(
                        cs->typeEnv, typeName, structDecl->name->syntaxContext);

        if (binding == ZR_NULL || binding->declarationNode != node) {
            ZrParser_Compiler_Error(
                    cs, "Failed to pre-register canonical struct definition", node->location);
            return ZR_FALSE;
        }
    }

    if (!ZrParser_Metadata_RegisterAttributeSchema(cs, node)) {
        return ZR_FALSE;
    }
    // 初始化继承数组
    ZrCore_Array_Init(cs->state, &info->inherits, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &info->implements, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(cs->state,
                      &info->genericParameters,
                      sizeof(SZrTypeGenericParameterInfo),
                      structDecl->generic != ZR_NULL && structDecl->generic->params != ZR_NULL
                              ? structDecl->generic->params->count
                              : 1);
    ZrCore_Array_Init(cs->state, &info->decorators, sizeof(SZrTypeDecoratorInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    compiler_collect_generic_parameter_info(cs, &info->genericParameters, structDecl->generic);
    if (info->genericParameters.length > 0u) {
        info->modifierFlags |= ZR_TYPE_MODIFIER_FLAG_OPEN_GENERIC;
    }
    
    // 处理继承关系
    if (structDecl->inherits != ZR_NULL && structDecl->inherits->count > 0) {
        for (TZrSize i = 0; i < structDecl->inherits->count; i++) {
            SZrAstNode *inheritType = structDecl->inherits->nodes[i];
            if (inheritType != ZR_NULL && inheritType->type == ZR_AST_TYPE) {
                SZrString *inheritTypeName = extract_type_name_string(cs, &inheritType->data.type);
                if (inheritTypeName != ZR_NULL) {
                    SZrTypePrototypeInfo *inheritPrototype =
                            find_compiler_type_prototype(cs, inheritTypeName);
                    ZrCore_Array_Push(cs->state, &info->inherits, &inheritTypeName);
                    if (!compiler_publish_type_hierarchy_relation(
                                cs, node, inheritPrototype, ZR_FALSE) ||
                        (inheritPrototype != ZR_NULL &&
                         inheritPrototype->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE &&
                         !compiler_publish_type_hierarchy_relation(
                                 cs, node, inheritPrototype, ZR_TRUE))) {
                        ZrParser_Compiler_Error(
                                cs, "Failed to publish resolved struct type relation", node->location);
                        return ZR_FALSE;
                    }
                    if (info->extendsTypeName == ZR_NULL) {
                        info->extendsTypeName = inheritTypeName;
                    }
                }
            }
        }
    }

    // 初始化成员数组
    ZrCore_Array_Init(cs->state, &info->members, sizeof(SZrTypeMemberInfo), ZR_PARSER_INITIAL_CAPACITY_MEDIUM);
    return ZR_TRUE;
}

/* First the fields and the signatures of the other members, then their bodies. */
static void compile_struct_stage(SZrCompilerState *cs, SZrAstNode *node, TZrBool compilesBodies) {
    SZrStructDeclaration *structDecl = &node->data.structDeclaration;
    
    // 获取类型名称
    if (structDecl->name == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Struct declaration must have a valid name", node->location);
        return;
    }
    
    SZrString *typeName = structDecl->name->name;
    if (typeName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Struct name is null", node->location);
        return;
    }
    
    // 设置当前类型名称（用于成员字段 const 检查）
    SZrString *oldTypeName = cs->currentTypeName;
    SZrTypePrototypeInfo *oldTypePrototypeInfo = cs->currentTypePrototypeInfo;
    SZrAstNode *oldTypeNode = cs->currentTypeNode;
    cs->currentTypeName = typeName;
    cs->currentTypeNode = node;
    
    SZrTypePrototypeInfo info;

    memset(&info, 0, sizeof(info));
    if (compilesBodies ? !compiler_type_open(cs, node, &info) : !struct_describe(cs, node, &info)) {
        compiler_type_prototype_free_owned_metadata(cs->state, &info);
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }
    cs->currentTypePrototypeInfo = &info;

    if (!compilesBodies && !compiler_struct_register_canonical_definition(cs, typeName, &info)) {
        ZrParser_Compiler_Error(
                cs, "Failed to pre-register canonical struct definition", node->location);
        compiler_type_prototype_free_owned_metadata(cs->state, &info);
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }
    
    // 处理成员信息
    if (structDecl->members != ZR_NULL && structDecl->members->count > 0) {
        const TZrUInt32 endPhase = compilesBodies ? 3U : 1U;
        for (TZrUInt32 memberPhase = compilesBodies ? 1U : 0U; memberPhase < endPhase; memberPhase++) {
            for (TZrSize i = 0; i <= structDecl->members->count; i++) {
                SZrAstNode *member = i < structDecl->members->count ? structDecl->members->nodes[i]
                                                                    : structDecl->defaultConstructor;
                TZrUInt32 actualPhase;
                if (member == ZR_NULL) {
                    continue;
                }
                actualPhase = member->type == ZR_AST_STRUCT_FIELD
                                      ? 0U
                                      : (member->type == ZR_AST_STRUCT_META_FUNCTION ? 2U : 1U);
                if (actualPhase != memberPhase) {
                    continue;
                }
                if (memberPhase != 0U) {
                    type_inference_refresh_generic_instances(cs, info.declarationNode);
                }

            if (!compiler_test_validate_non_module_roles(cs, member)) {
                compiler_type_prototype_free_owned_metadata(cs->state, &info);
                cs->currentTypeName = oldTypeName;
                cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                cs->currentTypeNode = oldTypeNode;
                return;
            }

            if (member->type == ZR_AST_PROPERTY_DECLARATION) {
                if (!compiler_property_compile_accessors(cs, &info, member, ZR_NULL)) {
                    compiler_type_prototype_free_owned_metadata(cs->state, &info);
                    cs->currentTypeName = oldTypeName;
                    cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                    cs->currentTypeNode = oldTypeNode;
                    return;
                }
                continue;
            }
            
            SZrTypeMemberInfo memberInfo;
            memset(&memberInfo, 0, sizeof(memberInfo));
            memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;

            // 初始化所有字段
            memberInfo.memberType = member->type;
            memberInfo.isStatic = ZR_FALSE;
            memberInfo.isConst = ZR_FALSE;
            memberInfo.reservedRemovedUsingManaged = ZR_FALSE;
            memberInfo.ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            memberInfo.gcBridgeKind = ZR_GC_BRIDGE_NONE;
            memberInfo.receiverQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            memberInfo.receiverEffect = ZR_CANONICAL_RECEIVER_NONE;
            memberInfo.callsClose = ZR_FALSE;
            memberInfo.callsDestructor = ZR_FALSE;
            memberInfo.declarationOrder = (TZrUInt32)i;
            memberInfo.accessModifier = ZR_ACCESS_PRIVATE;
            memberInfo.name = ZR_NULL;
            memberInfo.fieldType = ZR_NULL;
            memberInfo.fieldTypeName = ZR_NULL;
            memberInfo.fieldOffset = 0;
            memberInfo.fieldSize = 0;
            memberInfo.compiledFunction = ZR_NULL;
            memberInfo.functionConstantIndex = 0;
            memberInfo.symbolId = ZR_SEMANTIC_ID_INVALID;
            memberInfo.parameterCount = 0;
            ZrCore_Array_Construct(&memberInfo.parameterTypes);
            ZrCore_Array_Construct(&memberInfo.parameterNames);
            ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
            ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
            ZrCore_Array_Construct(&memberInfo.genericParameters);
            ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
            ZrCore_Array_Construct(&memberInfo.decorators);
            memberInfo.hasDecoratorMetadata = ZR_FALSE;
            ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
            memberInfo.declarationNode = member;
            memberInfo.symbolId = compiler_type_announced_symbol(&info, member);
            memberInfo.metaType = ZR_META_ENUM_MAX;
            memberInfo.isMetaMethod = ZR_FALSE;
            memberInfo.returnTypeName = ZR_NULL;
            memberInfo.ownerTypeName = typeName;
            memberInfo.baseDefinitionOwnerTypeName = typeName;
            memberInfo.baseDefinitionName = ZR_NULL;
            
            // 根据成员类型提取信息
            switch (member->type) {
                case ZR_AST_STRUCT_FIELD: {
                    SZrStructField *field = &member->data.structField;
                    memberInfo.accessModifier = field->access;
                    memberInfo.isStatic = field->isStatic;
                    memberInfo.isConst = field->isConst ||
                                         (structDecl->isReadonly && !field->isStatic);
                    if (field->name != ZR_NULL) {
                        memberInfo.name = field->name->name;
                    }
                    
                    // 处理字段类型信息
                    if (field->typeInfo != ZR_NULL) {
                        EZrOwnershipQualifier intrinsicOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                        const SZrType *intrinsicInnerType = ZR_NULL;
                        EZrGcBridgeKind intrinsicGcBridgeKind = ZR_GC_BRIDGE_NONE;
                        const SZrType *intrinsicGcBridgeInnerType = ZR_NULL;
                        memberInfo.fieldType = field->typeInfo;
                        memberInfo.fieldTypeName = extract_type_name_string(cs, field->typeInfo);
                        if (!compiler_type_field_capture_annotation(
                                    cs, &memberInfo, field->typeInfo)) {
                            compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                            compiler_type_prototype_free_owned_metadata(cs->state, &info);
                            cs->currentTypeName = oldTypeName;
                            cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                            cs->currentTypeNode = oldTypeNode;
                            return;
                        }
                        memberInfo.ownershipQualifier = field->typeInfo->ownershipQualifier;
                        if (field->typeInfo->referenceAccess !=
                            ZR_REFERENCE_ACCESS_NONE) {
                            memberInfo.modifierFlags |=
                                    ZR_DECLARATION_MODIFIER_REF_FIELD;
                        }
                        if (ZrParser_AstType_TryUnwrapOwnershipGeneric(field->typeInfo,
                                                                       &intrinsicOwnershipQualifier,
                                                                       &intrinsicInnerType)) {
                            ZR_UNUSED_PARAMETER(intrinsicInnerType);
                            memberInfo.ownershipQualifier = intrinsicOwnershipQualifier;
                        }
                        if (ZrParser_AstType_TryUnwrapGcBridgeGeneric(
                                    field->typeInfo,
                                    &intrinsicGcBridgeKind,
                                    &intrinsicGcBridgeInnerType)) {
                            memberInfo.gcBridgeKind = intrinsicGcBridgeKind;
                            memberInfo.fieldTypeName = extract_type_name_string(
                                    cs, (SZrType *)intrinsicGcBridgeInnerType);
                        }
                        // 计算字段大小（用于偏移量计算）
                        memberInfo.fieldSize = calculate_type_size(cs, field->typeInfo);
                    } else if (field->init != ZR_NULL) {
                        // 没有类型注解，从初始值推断类型
                        SZrInferredType inferredType;
                        ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
                        if (ZrParser_ExpressionType_Infer(cs, field->init, &inferredType)) {
                            memberInfo.fieldTypeName = get_type_name_from_inferred_type(cs, &inferredType);
                            memberInfo.ownershipQualifier = inferredType.ownershipQualifier;
                            memberInfo.gcBridgeKind = inferredType.gcBridgeKind;
                            memberInfo.fieldSize = compiler_inferred_type_field_size(inferredType.baseType);
                            compiler_type_field_move_inferred_type(cs, &memberInfo, &inferredType);
                            ZrParser_InferredType_Free(cs->state, &inferredType);
                        } else {
                            ZrParser_InferredType_Free(cs->state, &inferredType);
                            // 类型推断失败，默认为object类型
                            memberInfo.fieldTypeName = ZrCore_String_CreateFromNative(cs->state, "object");
                            memberInfo.fieldSize = sizeof(SZrTypeValue);
                        }
                    } else {
                        // 没有类型注解和初始值，默认为object类型（完整Value槽）
                        memberInfo.fieldTypeName = ZrCore_String_CreateFromNative(cs->state, "object");
                        memberInfo.fieldSize = sizeof(SZrTypeValue);
                    }
                    compiler_struct_field_select_reference_storage(cs, &memberInfo);

                    if (cs->state->global->strictProjectTyping && !field->typeInfo &&
                        (!memberInfo.fieldTypeName || !strcmp(ZrCore_String_GetNativeString(memberInfo.fieldTypeName), "object"))) {
                        compiler_typing_error(cs, member, "strict_field_type", "Field inference produced object.",
                                              "Supply a concrete field type or declare object explicitly.");
                    }

                    if (memberInfo.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
                        memberInfo.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED) {
                        memberInfo.callsClose = ZR_TRUE;
                        memberInfo.callsDestructor = ZR_TRUE;
                    }
                    
                    // 字段偏移量将在所有字段收集后统一计算
                    // 这里先设置为0，后续会根据字段顺序和对齐规则计算
                    break;
                }
                case ZR_AST_STRUCT_METHOD: {
                    SZrStructMethod *method = &member->data.structMethod;
                    TZrUInt32 compiledParameterCount = 0;
                    SZrString *inferredReturnTypeName = ZR_NULL;
                    SZrAstNode *previousFunctionNode = cs->currentFunctionNode;
                    memberInfo.accessModifier = method->access;
                    memberInfo.isStatic = method->isStatic;
                    memberInfo.receiverQualifier = method->receiverQualifier;
                    memberInfo.receiverEffect = get_member_receiver_effect(member);
                    if (method->name != ZR_NULL) {
                        memberInfo.name = method->name->name;
                    }
                    cs->currentFunctionNode = member;
                    // 处理返回类型信息
                    compiler_type_member_capture_structured_return_type(
                            cs,
                            &memberInfo,
                            method->returnType);
                    ZrCore_Array_Init(cs->state,
                                      &memberInfo.genericParameters,
                                      sizeof(SZrTypeGenericParameterInfo),
                                      method->generic != ZR_NULL && method->generic->params != ZR_NULL
                                              ? method->generic->params->count
                                              : 1);
                    compiler_collect_generic_parameter_info(cs, &memberInfo.genericParameters, method->generic);
                    // 方法信息（函数引用等）将在方法编译后设置
                    // 需要将方法编译为函数并存储函数引用索引
                    // 注意：方法编译应该在prototype创建时进行，这里只记录方法信息
                    // 实际的函数编译和引用索引设置需要在方法编译完成后进行
                    compiler_collect_member_rest_parameter(cs, &memberInfo, member);
                    if (method->params != ZR_NULL) {
                        memberInfo.parameterCount = (TZrUInt32)method->params->count;
                        compiler_collect_member_parameter_types(cs, &memberInfo.parameterTypes, method->params, member);
                        compiler_collect_parameter_passing_modes(cs->state,
                                                                 &memberInfo.parameterPassingModes,
                                                                 method->params);
                    }
                    cs->currentFunctionNode = previousFunctionNode;
                    memberInfo.isMetaMethod = ZR_FALSE;
                    {
                        SZrFunction *compiledMethod =
                                compile_class_member_function(cs,
                                                              member,
                                                              ZR_NULL,
                                                              !method->isStatic,
                                                              &compiledParameterCount,
                                                              method->returnType == ZR_NULL ? &inferredReturnTypeName
                                                                                            : ZR_NULL);
                        if (compiledMethod == ZR_NULL) {
                            compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                            compiler_type_prototype_free_owned_metadata(cs->state, &info);
                            cs->currentTypeName = oldTypeName;
                            cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                            cs->currentTypeNode = oldTypeNode;
                            return;
                        }

                        SZrTypeValue functionValue;
                        ZrCore_Value_InitAsRawObject(cs->state,
                                                     &functionValue,
                                                     ZR_CAST_RAW_OBJECT_AS_SUPER(compiledMethod));
                        memberInfo.compiledFunction = compiledMethod;
                        memberInfo.functionConstantIndex = add_constant(cs, &functionValue);
                    }
                    if (memberInfo.returnTypeName == ZR_NULL && inferredReturnTypeName != ZR_NULL) {
                        memberInfo.returnTypeName = inferredReturnTypeName;
                    }
                    break;
                }
                case ZR_AST_STRUCT_META_FUNCTION: {
                    SZrStructMetaFunction *metaFunc = &member->data.structMetaFunction;
                    TZrUInt32 compiledParameterCount = 0;
                    SZrString *inferredReturnTypeName = ZR_NULL;
                    SZrAstNode *previousFunctionNode = cs->currentFunctionNode;
                    memberInfo.accessModifier = metaFunc->access;
                    memberInfo.isStatic = metaFunc->isStatic;
                    memberInfo.receiverEffect = get_member_receiver_effect(member);
                    if (metaFunc->meta != ZR_NULL) {
                        memberInfo.name = metaFunc->meta->name;
                        memberInfo.metaType = compiler_resolve_meta_type_name(metaFunc->meta->name);
                        memberInfo.isMetaMethod = memberInfo.metaType != ZR_META_ENUM_MAX;
                    }
                    cs->currentFunctionNode = member;
                    // 处理返回类型信息
                    compiler_type_member_capture_structured_return_type(
                            cs,
                            &memberInfo,
                            metaFunc->returnType);
                    // 元方法的函数引用索引将在编译后设置
                    // TODO: 需要将元方法编译为函数并存储函数引用索引
                    compiler_collect_member_rest_parameter(cs, &memberInfo, member);
                    if (metaFunc->params != ZR_NULL) {
                        memberInfo.parameterCount = (TZrUInt32)metaFunc->params->count;
                        compiler_collect_member_parameter_types(cs, &memberInfo.parameterTypes, metaFunc->params, member);
                        compiler_collect_parameter_passing_modes(cs->state,
                                                                 &memberInfo.parameterPassingModes,
                                                                 metaFunc->params);
                        compiler_struct_collect_parameter_metadata(
                                cs, &memberInfo, metaFunc->params);
                        if (cs->hasError) {
                            cs->currentFunctionNode = previousFunctionNode;
                            compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                            compiler_type_prototype_free_owned_metadata(cs->state, &info);
                            cs->currentTypeName = oldTypeName;
                            cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                            cs->currentTypeNode = oldTypeNode;
                            return;
                        }
                    }
                    cs->currentFunctionNode = previousFunctionNode;
                    if (memberInfo.isMetaMethod) {
                        SZrFunction *compiledMeta =
                                compile_class_member_function(cs,
                                                              member,
                                                              ZR_NULL,
                                                              !metaFunc->isStatic,
                                                              &compiledParameterCount,
                                                              (metaFunc->returnType == ZR_NULL &&
                                                               memberInfo.metaType != ZR_META_CONSTRUCTOR)
                                                                      ? &inferredReturnTypeName
                                                                      : ZR_NULL);
                        if (compiledMeta == ZR_NULL) {
                            compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                            compiler_type_prototype_free_owned_metadata(cs->state, &info);
                            cs->currentTypeName = oldTypeName;
                            cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                            cs->currentTypeNode = oldTypeNode;
                            return;
                        }

                        SZrTypeValue functionValue;
                        ZrCore_Value_InitAsRawObject(cs->state,
                                                     &functionValue,
                                                     ZR_CAST_RAW_OBJECT_AS_SUPER(compiledMeta));
                        memberInfo.compiledFunction = compiledMeta;
                        memberInfo.functionConstantIndex = add_constant(cs, &functionValue);
                    }
                    if (memberInfo.returnTypeName == ZR_NULL && inferredReturnTypeName != ZR_NULL) {
                        memberInfo.returnTypeName = inferredReturnTypeName;
                    }
                    break;
                }
                default:
                    // 忽略未知成员类型
                    continue;
            }

            if ((member->type == ZR_AST_STRUCT_FIELD || member->type == ZR_AST_STRUCT_METHOD) &&
                !ZrParser_CompileTime_ApplyMemberDecorators(
                        cs,
                        member,
                        member->type == ZR_AST_STRUCT_FIELD
                                ? member->data.structField.decorators
                                : member->data.structMethod.decorators,
                        &memberInfo)) {
                compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                compiler_type_prototype_free_owned_metadata(cs->state, &info);
                cs->currentTypeName = oldTypeName;
                cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                cs->currentTypeNode = oldTypeNode;
                return;
            }
            if ((member->type == ZR_AST_STRUCT_FIELD || member->type == ZR_AST_STRUCT_METHOD) &&
                !ZrParser_Metadata_ApplyMemberAttributes(
                        cs,
                        member->type == ZR_AST_STRUCT_FIELD
                                ? member->data.structField.decorators
                                : member->data.structMethod.decorators,
                        member->type == ZR_AST_STRUCT_FIELD
                                ? ZR_PARSER_ATTRIBUTE_TARGET_FIELD
                                : ZR_PARSER_ATTRIBUTE_TARGET_METHOD,
                        &memberInfo,
                        member->location)) {
                compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                compiler_type_prototype_free_owned_metadata(cs->state, &info);
                cs->currentTypeName = oldTypeName;
                cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                cs->currentTypeNode = oldTypeNode;
                return;
            }

            if (memberInfo.name != ZR_NULL) {
                if (member->type == ZR_AST_STRUCT_FIELD &&
                    !compiler_type_member_register_field_symbol(cs, &memberInfo)) {
                    ZrParser_Compiler_Error(
                            cs,
                            "Failed to register canonical struct field symbol",
                            member->location);
                    compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                    compiler_type_prototype_free_owned_metadata(cs->state, &info);
                    cs->currentTypeName = oldTypeName;
                    cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                    cs->currentTypeNode = oldTypeNode;
                    return;
                }
                if (member->type == ZR_AST_STRUCT_METHOD &&
                    !compiler_type_member_register_function_symbol(cs, &memberInfo)) {
                    ZrParser_Compiler_Error(
                            cs,
                            "Failed to register canonical struct method symbol",
                            member->location);
                    compiler_type_member_free_owned_metadata(cs->state, &memberInfo);
                    compiler_type_prototype_free_owned_metadata(cs->state, &info);
                    cs->currentTypeName = oldTypeName;
                    cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                    cs->currentTypeNode = oldTypeNode;
                    return;
                }
                compiler_type_publish_member(cs, &info, &memberInfo);
                if (memberInfo.isMetaMethod &&
                    memberInfo.metaType == ZR_META_CONSTRUCTOR &&
                    !compiler_struct_register_canonical_definition(
                            cs, typeName, &info)) {
                    ZrParser_Compiler_Error(
                            cs,
                            "Failed to pre-register canonical struct constructor",
                            member->location);
                    compiler_type_prototype_free_owned_metadata(cs->state, &info);
                    cs->currentTypeName = oldTypeName;
                    cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
                    cs->currentTypeNode = oldTypeNode;
                    return;
                }
            }
        }
        }
    }
    if (!compilesBodies) {
        /* The fields are known now, and no body has been compiled yet. */
        if (structDecl->members != ZR_NULL && structDecl->members->count > 0 &&
            (!compiler_type_announce_members(cs, &info, structDecl->members, structDecl->defaultConstructor) ||
             !compiler_struct_register_canonical_definition(cs, typeName, &info))) {
            if (!cs->hasError) {
                ZrParser_Compiler_Error(cs, "Failed to register canonical struct members", node->location);
            }
            compiler_type_prototype_free_owned_metadata(cs->state, &info);
        } else {
            compiler_type_declare(cs, &info);
        }
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }
    compiler_type_members_restore_declaration_order(&info.members);

    if (!ZrParser_Compiler_ApplyCompileTimeTypeDecorators(cs, node, structDecl->decorators, &info)) {
        compiler_type_prototype_free_owned_metadata(cs->state, &info);
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }
    if (!ZrParser_Metadata_ApplyTypeAttributes(
                cs, structDecl->decorators, &info, node->location)) {
        compiler_type_prototype_free_owned_metadata(cs->state, &info);
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }

    if (!compiler_interface_contracts_validate_value_type(
                cs, &info, node->location)) {
        compiler_type_prototype_free_owned_metadata(cs->state, &info);
        cs->currentTypeName = oldTypeName;
        cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
        cs->currentTypeNode = oldTypeNode;
        return;
    }
    
    // 计算struct字段偏移量（仅对非静态字段）
    TZrUInt32 currentOffset = 0;
    TZrUInt32 maxAlign = 0;
    for (TZrSize i = 0; i < info.members.length; i++) {
        SZrTypeMemberInfo *memberInfo = (SZrTypeMemberInfo *)ZrCore_Array_Get(&info.members, i);
        if (memberInfo == ZR_NULL) {
            continue;
        }
        
        // 只处理非静态字段
        if (memberInfo->memberType == ZR_AST_STRUCT_FIELD && !memberInfo->isStatic) {
            // 获取字段对齐要求
            TZrUInt32 align = compiler_struct_field_alignment(cs, memberInfo);
            if (align > maxAlign) {
                maxAlign = align;
            }
            
            // 应用对齐
            currentOffset = align_offset(currentOffset, align);
            
            // 设置字段偏移量
            memberInfo->fieldOffset = currentOffset;
            
            // 增加偏移量（如果字段大小为0，表示未知类型，使用默认大小）
            TZrUInt32 fieldSize = memberInfo->fieldSize;
            if (fieldSize == 0) {
                fieldSize = ZR_ALIGN_SIZE; // 默认大小
            }
            currentOffset += fieldSize;
        }
    }
    info.layoutByteAlign = maxAlign > 0u ? maxAlign : 1u;
    info.layoutByteSize = maxAlign > 0u ? align_offset(currentOffset, maxAlign) : 1u;
    
    // 将 prototype 信息添加到数组
    compiler_type_complete(cs, &info);
    if (!compiler_struct_register_canonical_definition(cs, typeName, &info)) {
        ZrParser_Compiler_Error(
                cs, "Failed to register canonical struct definition", node->location);
    }
    /* The initial values can construct structs of this type. */
    compiler_store_module_values(cs);
    emit_struct_static_field_initializers(cs, node);
    
    // 恢复当前类型名称
    cs->currentTypeName = oldTypeName;
    cs->currentTypePrototypeInfo = oldTypePrototypeInfo;
    cs->currentTypeNode = oldTypeNode;
}

void compile_struct_signature(SZrCompilerState *cs, SZrAstNode *node) {
    compile_struct_stage(cs, node, ZR_FALSE);
}

void compile_struct_bodies(SZrCompilerState *cs, SZrAstNode *node) {
    compile_struct_stage(cs, node, ZR_TRUE);
    compiler_type_close(cs);
}

void compile_struct_declaration(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    if (node->type != ZR_AST_STRUCT_DECLARATION) {
        ZrParser_Statement_Compile(cs, node);
        return;
    }
    compile_struct_signature(cs, node);
    compile_struct_bodies(cs, node);
}
