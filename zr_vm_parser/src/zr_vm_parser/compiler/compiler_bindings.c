//
// Created by Auto on 2025/01/XX.
//

#include "compiler_internal.h"
#include "compiler/compiler_function_overload.h"
#include "compiler/expression/compile_expression_internal.h"
#include "type_inference_internal.h"
#include "compiler/declaration/compiler_attribute_binding.h"
#include "compiler_import_type_alias.h"
#include "compiler_type_value_alias.h"
#include "zr_vm_core/reflection.h"
#include "zr_vm_parser/compile_tool.h"
#include "zr_vm_parser/project_imports.h"
#include "zr_vm_parser/semantic_facts.h"

TZrBool compiler_is_compile_tool_import_declaration(const SZrState *state,
                                                     const SZrAstNode *node) {
    const SZrVariableDeclaration *declaration;
    const SZrAstNode *modulePath;
    const TZrChar *moduleName;

    if (node == ZR_NULL || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return ZR_FALSE;
    }

    declaration = &node->data.variableDeclaration;
    if (declaration->pattern == ZR_NULL ||
        declaration->pattern->type != ZR_AST_IDENTIFIER_LITERAL ||
        declaration->value == ZR_NULL ||
        declaration->value->type != ZR_AST_IMPORT_EXPRESSION) {
        return ZR_FALSE;
    }

    modulePath = declaration->value->data.importExpression.modulePath;
    if (modulePath == ZR_NULL ||
        modulePath->type != ZR_AST_STRING_LITERAL ||
        modulePath->data.stringLiteral.value == ZR_NULL) {
        return ZR_FALSE;
    }

    moduleName = ZrCore_String_GetNativeString(modulePath->data.stringLiteral.value);
    return ZrParser_CompileTool_IsModuleName(moduleName) ||
           ZrParser_ProjectImports_IsBuildDependencySpecifier(state, moduleName);
}

static void compiler_free_collected_generic_parameters(SZrState *state, SZrArray *genericParameters) {
    if (state == ZR_NULL || genericParameters == ZR_NULL ||
        !genericParameters->isValid || genericParameters->head == ZR_NULL ||
        genericParameters->capacity == 0 || genericParameters->elementSize == 0) {
        return;
    }

    for (TZrSize index = 0; index < genericParameters->length; index++) {
        SZrTypeGenericParameterInfo *genericInfo =
                (SZrTypeGenericParameterInfo *)ZrCore_Array_Get(genericParameters, index);
        if (genericInfo != ZR_NULL &&
            genericInfo->constraintTypeNames.isValid &&
            genericInfo->constraintTypeNames.head != ZR_NULL &&
            genericInfo->constraintTypeNames.capacity > 0 &&
            genericInfo->constraintTypeNames.elementSize > 0) {
            ZrCore_Array_Free(state, &genericInfo->constraintTypeNames);
        }
    }

    ZrCore_Array_Free(state, genericParameters);
}

SZrString *extract_simple_type_name_from_type_node(SZrAstNode *typeNode) {
    if (typeNode == ZR_NULL || typeNode->type != ZR_AST_TYPE) {
        return ZR_NULL;
    }

    SZrType *type = &typeNode->data.type;
    if (type->name == ZR_NULL || type->name->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_NULL;
    }

    return type->name->data.identifier.name;
}

TZrBool compiler_type_has_constructor(SZrCompilerState *cs, SZrString *typeName) {
    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    /* The name of an imported base can be qualified, so the plain names of the table are not enough. */
    const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);

    for (TZrSize index = 0u; info != ZR_NULL && index < info->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);

        if (member != ZR_NULL && member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* An imported constructor has no declaration here, only the metadata of its parameters. */
static TZrBool constructor_metadata_needs_no_arguments(const SZrTypeMemberInfo *constructor) {
    if (constructor->parameterCount == 0u) {
        return ZR_TRUE;
    }
    if (constructor->parameterCount == ZR_MEMBER_PARAMETER_COUNT_UNKNOWN ||
        constructor->parameterCount != constructor->parameterHasDefaultValues.length) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < constructor->parameterHasDefaultValues.length; index++) {
        const TZrBool *hasDefault =
                (const TZrBool *)ZrCore_Array_Get((SZrArray *)&constructor->parameterHasDefaultValues, index);

        if (hasDefault == ZR_NULL || !*hasDefault) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool constructor_needs_no_arguments(const SZrTypeMemberInfo *constructor) {
    const SZrAstNodeArray *parameters = type_inference_member_parameter_list(constructor->declarationNode);

    if (parameters == ZR_NULL) {
        return constructor_metadata_needs_no_arguments(constructor);
    }
    for (TZrSize index = 0u; index < parameters->count; index++) {
        const SZrAstNode *parameter = parameters->nodes[index];

        if (parameter == ZR_NULL || parameter->type != ZR_AST_PARAMETER ||
            parameter->data.parameter.defaultValue == ZR_NULL) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* A class without a constructor can only call a base constructor that needs no arguments.
 * Constructors of the native runtime are only called when the class says so. */
TZrBool compiler_type_has_parameterless_constructor(SZrCompilerState *cs, SZrString *typeName) {
    const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);

    if (info == ZR_NULL || info->isNativeRuntime) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0u; index < info->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);

        if (member != ZR_NULL && member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR &&
            constructor_needs_no_arguments(member)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

void emit_constant_to_slot(SZrCompilerState *cs, TZrUInt32 slot, const SZrTypeValue *value) {
    if (cs == ZR_NULL || value == ZR_NULL || cs->hasError) {
        return;
    }

    SZrTypeValue constantValue = *value;
    TZrUInt32 constantIndex = add_constant(cs, &constantValue);
    TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)slot,
                                               (TZrInt32)constantIndex);
    emit_instruction(cs, inst);
}

void emit_string_constant_to_slot(SZrCompilerState *cs, TZrUInt32 slot, SZrString *value) {
    if (cs == ZR_NULL || value == ZR_NULL || cs->hasError) {
        return;
    }

    SZrTypeValue constantValue;
    ZrCore_Value_InitAsRawObject(cs->state, &constantValue, ZR_CAST_RAW_OBJECT_AS_SUPER(value));
    constantValue.type = ZR_VALUE_TYPE_STRING;
    emit_constant_to_slot(cs, slot, &constantValue);
}

/* Freeze the complete annotation while its declaration's aliases are active.
 * Changing typeEnv at a call site cannot restore cs->typeValueAliases. */
static TZrBool compiler_capture_rest_parameter_type(SZrCompilerState *cs,
                                                   SZrFunctionDeclaration *declaration) {
    SZrFunctionTypeInfo *function = ZR_NULL;
    SZrInferredType restType;
    SZrInferredType *ownedType;

    if (declaration->args == ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrSize index = 0u; index < cs->typeEnv->functionReturnTypes.length; ++index) {
        SZrFunctionTypeInfo *const *entry = ZrCore_Array_Get(&cs->typeEnv->functionReturnTypes, index);
        if (entry != ZR_NULL && *entry != ZR_NULL &&
            (*entry)->declarationNode == cs->currentFunctionNode) {
            function = *entry;
            break;
        }
    }
    if (function == ZR_NULL) {
        return ZR_FALSE;
    }
    if (function->restParameterType != ZR_NULL) {
        return ZR_TRUE; /* Predeclaration already owns the contract. */
    }
    ZrParser_InferredType_Init(cs->state, &restType, ZR_VALUE_TYPE_OBJECT);
    if (!type_inference_annotation_type_convert(
                cs, declaration->args->typeInfo, declaration->generic, &restType) ||
        restType.baseType != ZR_VALUE_TYPE_ARRAY || restType.elementTypes.length != 1u ||
        restType.referenceAccess != ZR_REFERENCE_ACCESS_NONE || restType.hasArraySizeConstraint ||
        declaration->args->sourcePassingForm != ZR_PARAMETER_SOURCE_VALUE) {
        ZrParser_InferredType_Free(cs->state, &restType);
        return ZR_FALSE;
    }
    ownedType = ZrCore_Memory_RawMallocWithType(
            cs->state->global, sizeof(*ownedType), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if (ownedType == ZR_NULL) {
        ZrParser_InferredType_Free(cs->state, &restType);
        return ZR_FALSE;
    }
    *ownedType = restType; /* Transfer all nested type/constraint storage. */
    function->restParameterType = ownedType;
    return ZR_TRUE;
}

void compiler_register_function_type_binding(SZrCompilerState *cs, SZrFunctionDeclaration *funcDecl) {
    SZrInferredType returnType;
    SZrArray paramTypes;
    SZrArray genericParameters;
    SZrArray parameterPassingModes;

    if (cs == ZR_NULL || funcDecl == ZR_NULL || cs->typeEnv == ZR_NULL ||
        funcDecl->name == ZR_NULL || funcDecl->name->name == ZR_NULL || cs->hasError) {
        return;
    }

    ZrCore_Array_Construct(&genericParameters);
    ZrCore_Array_Construct(&parameterPassingModes);
    compiler_collect_generic_parameter_info(cs, &genericParameters, funcDecl->generic);
    compiler_collect_parameter_passing_modes(cs->state, &parameterPassingModes, funcDecl->params);

    if (funcDecl->returnType != ZR_NULL) {
        if (ZrParser_AstTypeToInferredType_Convert(cs, funcDecl->returnType, &returnType)) {
            ZrCore_Array_Init(cs->state, &paramTypes, sizeof(SZrInferredType), ZR_PARSER_INITIAL_CAPACITY_SMALL);
            if (funcDecl->params != ZR_NULL) {
                for (TZrSize i = 0; i < funcDecl->params->count; i++) {
                    SZrAstNode *paramNode = funcDecl->params->nodes[i];
                    if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
                        SZrParameter *param = &paramNode->data.parameter;
                        if (param->typeInfo != ZR_NULL) {
                            SZrInferredType paramType;
                            if (ZrParser_AstTypeToInferredType_Convert(cs, param->typeInfo, &paramType)) {
                                ZrCore_Array_Push(cs->state, &paramTypes, &paramType);
                            }
                        } else {
                            SZrInferredType paramType;
                            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
                            ZrCore_Array_Push(cs->state, &paramTypes, &paramType);
                        }
                    }
                }
            }
            ZrParser_TypeEnvironment_RegisterFunctionEx(cs->state,
                                                        cs->typeEnv,
                                                        funcDecl->name->name,
                                                        &returnType,
                                                        &paramTypes,
                                                        &genericParameters,
                                                        &parameterPassingModes,
                                                        funcDecl->name != ZR_NULL ? cs->currentFunctionNode : ZR_NULL);
            ZrParser_InferredType_Free(cs->state, &returnType);
            for (TZrSize i = 0; i < paramTypes.length; i++) {
                SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get(&paramTypes, i);
                if (paramType != ZR_NULL) {
                    ZrParser_InferredType_Free(cs->state, paramType);
                }
            }
            ZrCore_Array_Free(cs->state, &paramTypes);
            compiler_free_collected_generic_parameters(cs->state, &genericParameters);
            if (parameterPassingModes.isValid && parameterPassingModes.head != ZR_NULL) {
                ZrCore_Array_Free(cs->state, &parameterPassingModes);
            }
        }
    } else {
        ZrParser_InferredType_Init(cs->state, &returnType, ZR_VALUE_TYPE_OBJECT);
        ZrCore_Array_Init(cs->state, &paramTypes, sizeof(SZrInferredType), ZR_PARSER_INITIAL_CAPACITY_SMALL);
        if (funcDecl->params != ZR_NULL) {
            for (TZrSize i = 0; i < funcDecl->params->count; i++) {
                SZrAstNode *paramNode = funcDecl->params->nodes[i];
                if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
                    SZrParameter *param = &paramNode->data.parameter;
                    SZrInferredType paramType;

                    if (param->typeInfo != ZR_NULL) {
                        if (!ZrParser_AstTypeToInferredType_Convert(cs, param->typeInfo, &paramType)) {
                            continue;
                        }
                    } else {
                        ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
                    }
                    ZrCore_Array_Push(cs->state, &paramTypes, &paramType);
                }
            }
        }
        ZrParser_TypeEnvironment_RegisterFunctionEx(cs->state,
                                                    cs->typeEnv,
                                                    funcDecl->name->name,
                                                    &returnType,
                                                    &paramTypes,
                                                    &genericParameters,
                                                    &parameterPassingModes,
                                                    funcDecl->name != ZR_NULL ? cs->currentFunctionNode : ZR_NULL);
        ZrParser_InferredType_Free(cs->state, &returnType);
        for (TZrSize i = 0; i < paramTypes.length; i++) {
            SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get(&paramTypes, i);
            if (paramType != ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, paramType);
            }
        }
        ZrCore_Array_Free(cs->state, &paramTypes);
        compiler_free_collected_generic_parameters(cs->state, &genericParameters);
        if (parameterPassingModes.isValid && parameterPassingModes.head != ZR_NULL) {
            ZrCore_Array_Free(cs->state, &parameterPassingModes);
        }
    }
    if (!cs->hasError && !compiler_capture_rest_parameter_type(cs, funcDecl)) {
        ZrParser_Compiler_Error(cs, "Cannot capture the variadic array parameter type", cs->currentFunctionNode->location);
    }
}

static void compiler_collect_callable_parameter_types(SZrCompilerState *cs,
                                                      SZrAstNodeArray *params,
                                                      SZrArray *paramTypes) {
    if (cs == ZR_NULL || paramTypes == ZR_NULL) {
        return;
    }

    ZrCore_Array_Construct(paramTypes);
    if (params == ZR_NULL || params->count == 0) {
        return;
    }

    ZrCore_Array_Init(cs->state, paramTypes, sizeof(SZrInferredType), params->count);
    for (TZrSize index = 0; index < params->count; index++) {
        SZrAstNode *paramNode = params->nodes[index];
        SZrInferredType paramType;

        if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
            continue;
        }

        if (paramNode->data.parameter.typeInfo != ZR_NULL &&
            ZrParser_AstTypeToInferredType_Convert(cs, paramNode->data.parameter.typeInfo, &paramType)) {
            ZrCore_Array_Push(cs->state, paramTypes, &paramType);
            continue;
        }

        ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
        ZrCore_Array_Push(cs->state, paramTypes, &paramType);
    }
}

static void compiler_register_lambda_callable_binding(SZrCompilerState *cs,
                                                      SZrString *name,
                                                      SZrAstNode *lambdaNode,
                                                      SZrSyntaxContext syntaxContext) {
    SZrLambdaExpression *lambda;
    SZrTypeEnvironment *savedEnv;
    SZrTypeEnvironment *lambdaEnv;
    SZrInferredType returnType;
    SZrFunctionTypedTypeRef returnMetadata;
    SZrArray paramTypes;
    SZrArray parameterPassingModes;
    TZrSize bindingIndex;
    TZrBool hasReturnType = ZR_FALSE;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL ||
        name == ZR_NULL || lambdaNode == ZR_NULL ||
        lambdaNode->type != ZR_AST_LAMBDA_EXPRESSION) {
        return;
    }
    lambda = &lambdaNode->data.lambdaExpression;

    lambdaEnv = ZrParser_TypeEnvironment_New(cs->state);
    if (lambdaEnv == ZR_NULL) {
        return;
    }

    lambdaEnv->parent = cs->typeEnv;
    lambdaEnv->semanticContext = cs->typeEnv->semanticContext;
    savedEnv = cs->typeEnv;
    cs->typeEnv = lambdaEnv;

    if (lambda->params != ZR_NULL) {
        for (TZrSize index = 0; index < lambda->params->count; index++) {
            SZrAstNode *paramNode = lambda->params->nodes[index];
            SZrParameter *parameter;
            SZrInferredType paramType;

            if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
                continue;
            }

            parameter = &paramNode->data.parameter;
            if (parameter->name == ZR_NULL || parameter->name->name == ZR_NULL) {
                continue;
            }

            if (parameter->typeInfo != ZR_NULL &&
                ZrParser_AstTypeToInferredType_Convert(cs, parameter->typeInfo, &paramType)) {
                ZrParser_TypeEnvironment_RegisterVariableEx(
                        cs->state,
                        cs->typeEnv,
                        parameter->name->name,
                        &paramType,
                        paramNode,
                        paramNode->location);
                ZrParser_InferredType_Free(cs->state, &paramType);
                continue;
            }

            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            ZrParser_TypeEnvironment_RegisterVariableEx(
                    cs->state,
                    cs->typeEnv,
                    parameter->name->name,
                    &paramType,
                    paramNode,
                    paramNode->location);
            ZrParser_InferredType_Free(cs->state, &paramType);
        }
    }

    ZrParser_InferredType_Init(cs->state, &returnType, ZR_VALUE_TYPE_NULL);
    (void)compiler_build_callable_return_type_metadata_with_inferred(
            cs,
            lambda->returnType,
            lambda->block,
            &returnMetadata,
            &hasReturnType,
            &returnType);

    compiler_collect_callable_parameter_types(cs, lambda->params, &paramTypes);
    ZrCore_Array_Construct(&parameterPassingModes);
    compiler_collect_parameter_passing_modes(cs->state, &parameterPassingModes, lambda->params);

    bindingIndex = savedEnv->functionReturnTypes.length;
    if (ZrParser_TypeEnvironment_RegisterCallableValueFunctionWithContext(
                cs->state,
                savedEnv,
                name,
                &returnType,
                &paramTypes,
                ZR_NULL,
                &parameterPassingModes,
                lambdaNode,
                syntaxContext)) {
        (void)compiler_publish_lambda_callable_binding_identity(
                cs, savedEnv, bindingIndex, lambdaNode);
    }

    if (parameterPassingModes.isValid && parameterPassingModes.head != ZR_NULL) {
        ZrCore_Array_Free(cs->state, &parameterPassingModes);
    }
    if (paramTypes.isValid && paramTypes.head != ZR_NULL) {
        for (TZrSize index = 0; index < paramTypes.length; index++) {
            SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get(&paramTypes, index);
            if (paramType != ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, paramType);
            }
        }
        ZrCore_Array_Free(cs->state, &paramTypes);
    }
    ZrParser_InferredType_Free(cs->state, &returnType);

    cs->typeEnv = savedEnv;
    ZrParser_TypeEnvironment_Free(cs->state, lambdaEnv);
}

/* Bind parameters before inferring a forward declaration's return contract. */
static void compiler_bind_function_parameters_for_return_inference(
        SZrCompilerState *cs,
        SZrAstNodeArray *params) {
    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL || params == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < params->count; index++) {
        SZrAstNode *paramNode = params->nodes[index];
        SZrParameter *parameter;
        SZrInferredType paramType;

        if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
            continue;
        }

        parameter = &paramNode->data.parameter;
        if (parameter->name == ZR_NULL || parameter->name->name == ZR_NULL) {
            continue;
        }

        if (parameter->typeInfo != ZR_NULL &&
            ZrParser_AstTypeToInferredType_Convert(cs, parameter->typeInfo, &paramType)) {
            ZrParser_TypeEnvironment_RegisterVariableExWithContext(
                    cs->state,
                    cs->typeEnv,
                    parameter->name->name,
                    &paramType,
                    paramNode,
                    paramNode->location,
                parameter->name->syntaxContext);
            ZrParser_InferredType_Free(cs->state, &paramType);
            continue;
        }

        ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_TypeEnvironment_RegisterVariableExWithContext(
                cs->state,
                cs->typeEnv,
                parameter->name->name,
                &paramType,
                paramNode,
                paramNode->location,
                parameter->name->syntaxContext);
        ZrParser_InferredType_Free(cs->state, &paramType);
    }
}

static void compiler_infer_unresolved_function_binding_return(
        SZrCompilerState *cs,
        SZrFunctionTypeInfo *functionInfo) {
    SZrTypeEnvironment *savedEnv = cs->typeEnv;
    SZrTypeEnvironment *paramEnv;
    SZrAstNode *savedFunctionNode = cs->currentFunctionNode;
    SZrFunctionDeclaration *declaration;
    SZrFunctionTypedTypeRef returnMetadata;
    SZrInferredType inferredReturnType;
    TZrBool hasReturnType = ZR_FALSE;
    TZrBool isLocalDeclaration = ZR_FALSE;
    TZrBool built;

    /* A compiled declaration owns its scoped contract, including weak Object
     * results. Aliases must never re-infer it in the alias's lexical scope. */
    if (cs->hasError || functionInfo->hasInferredReturnType ||
        functionInfo->isCallableValueBinding ||
        functionInfo->declarationNode == ZR_NULL ||
        functionInfo->declarationNode->type != ZR_AST_FUNCTION_DECLARATION ||
        functionInfo->declarationNode->data.functionDeclaration.returnType != ZR_NULL) {
        return;
    }

    /* Infer forward declarations only in their owning lexical environment.
     * Nested alias scopes may shadow captures and cannot reconstruct it. */
    for (TZrSize index = 0; index < savedEnv->functionReturnTypes.length; index++) {
        SZrFunctionTypeInfo **entry = (SZrFunctionTypeInfo **)ZrCore_Array_Get(
                &savedEnv->functionReturnTypes, index);
        if (entry != ZR_NULL && *entry == functionInfo) {
            isLocalDeclaration = ZR_TRUE;
            break;
        }
    }
    if (!isLocalDeclaration) {
        return;
    }

    paramEnv = ZrParser_TypeEnvironment_New(cs->state);
    if (paramEnv == ZR_NULL) {
        return;
    }
    declaration = &functionInfo->declarationNode->data.functionDeclaration;
    paramEnv->parent = savedEnv;
    paramEnv->semanticContext = savedEnv->semanticContext;
    cs->typeEnv = paramEnv;
    cs->currentFunctionNode = functionInfo->declarationNode;
    compiler_bind_function_parameters_for_return_inference(cs, declaration->params);
    ZrParser_InferredType_Init(cs->state, &inferredReturnType, ZR_VALUE_TYPE_OBJECT);
    built = compiler_build_callable_return_type_metadata_with_inferred(
            cs, ZR_NULL, declaration->body, &returnMetadata,
            &hasReturnType, &inferredReturnType);
    if (built && !cs->hasError && hasReturnType) {
        (void)compiler_refine_function_type_binding_return(
                cs, functionInfo->declarationNode, &inferredReturnType);
        /* Only body compilation finalizes the scoped contract. A forward
         * result may improve as declarations in this environment are bound. */
        functionInfo->hasInferredReturnType = ZR_FALSE;
    }
    ZrParser_InferredType_Free(cs->state, &inferredReturnType);
    cs->typeEnv = savedEnv;
    cs->currentFunctionNode = savedFunctionNode;
    ZrParser_TypeEnvironment_Free(cs->state, paramEnv);
}

static void compiler_register_identifier_callable_binding(SZrCompilerState *cs,
                                                          SZrString *name,
                                                          const SZrIdentifier *source,
                                                          SZrSyntaxContext syntaxContext) {
    SZrArray candidates;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL ||
        name == ZR_NULL || source == ZR_NULL || source->name == ZR_NULL) {
        return;
    }

    ZrCore_Array_Construct(&candidates);
    if (!ZrParser_TypeEnvironment_LookupFunctionsWithContext(
                cs->state, cs->typeEnv, source->name, source->syntaxContext,
                &candidates)) {
        return;
    }

    for (TZrSize index = 0; index < candidates.length; index++) {
        SZrFunctionTypeInfo **candidatePtr =
                (SZrFunctionTypeInfo **)ZrCore_Array_Get(&candidates, index);
        if (candidatePtr == ZR_NULL || *candidatePtr == ZR_NULL ||
            /* The value of a variadic function has no function type, see infer_identifier_callable_type. */
            type_inference_function_rest_parameter(*candidatePtr) != ZR_NULL) {
            continue;
        }

        compiler_infer_unresolved_function_binding_return(cs, *candidatePtr);
        if (cs->hasError) {
            break;
        }
        ZrParser_TypeEnvironment_RegisterCallableValueFunctionWithContext(
                cs->state,
                cs->typeEnv,
                name,
                &(*candidatePtr)->returnType,
                &(*candidatePtr)->paramTypes,
                &(*candidatePtr)->genericParameters,
                &(*candidatePtr)->parameterPassingModes,
                (*candidatePtr)->declarationNode,
                syntaxContext);
    }

    if (candidates.isValid && candidates.head != ZR_NULL) {
        ZrCore_Array_Free(cs->state, &candidates);
    }
}

static TZrBool compiler_reference_is_external_callable_contract(
        const SZrSemanticReferenceFact *reference) {
    return reference != ZR_NULL && reference->isResolved &&
           reference->symbolId != ZR_SEMANTIC_ID_INVALID &&
           reference->hasExternalTarget &&
           reference->externalTargetKind ==
                   ZR_SEMANTIC_EXTERNAL_TARGET_CALLABLE &&
           reference->externalOwnerIdentity != ZR_NULL &&
           ZrCore_String_GetByteLength(reference->externalOwnerIdentity) > 0U &&
           reference->externalMetadataToken != 0U &&
           reference->externalSignatureToken != 0U &&
           reference->externalSignatureHash != 0U;
}

static void compiler_register_external_member_callable_binding(
        SZrCompilerState *cs,
        SZrString *name,
        SZrAstNode *valueNode,
        SZrSyntaxContext syntaxContext) {
    SZrPrimaryExpression *primary;
    SZrAstNode *memberNode;
    SZrAstNode *property;
    const SZrSemanticReferenceFact *reference;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL ||
        cs->semanticContext == ZR_NULL || name == ZR_NULL || valueNode == ZR_NULL ||
        valueNode->type != ZR_AST_PRIMARY_EXPRESSION) {
        return;
    }
    primary = &valueNode->data.primaryExpression;
    if (primary->members == ZR_NULL || primary->members->count == 0U) {
        return;
    }
    memberNode = primary->members->nodes[primary->members->count - 1U];
    if (memberNode == ZR_NULL || memberNode->type != ZR_AST_MEMBER_EXPRESSION) {
        return;
    }
    property = memberNode->data.memberExpression.property;
    reference = ZrParser_SemanticFacts_FindReferenceByNodeAndKind(
            cs->semanticContext,
            property != ZR_NULL ? property : memberNode,
            ZR_SEMANTIC_REFERENCE_MEMBER_ACCESS);
    if (!compiler_reference_is_external_callable_contract(reference) ||
        reference->typeId == ZR_SEMANTIC_ID_INVALID ||
        reference->signatureDisplay == ZR_NULL ||
        reference->declarationRange.source != ZR_NULL ||
        reference->declarationRange.start.offset != 0U ||
        reference->declarationRange.end.offset != 0U) {
        return;
    }
    (void)ZrParser_TypeEnvironment_RegisterExternalCallableAliasWithContext(
            cs->state,
            cs->typeEnv,
            name,
            reference->typeId,
            reference->signatureDisplay,
            syntaxContext);
}

void ZrParser_Compiler_RegisterCallableValueBinding(SZrCompilerState *cs,
                                                     SZrString *name,
                                                     SZrAstNode *valueNode) {
    ZrParser_Compiler_RegisterCallableValueBindingWithContext(
            cs, name, valueNode, ZrParser_SyntaxContext_Root());
}

void ZrParser_Compiler_RegisterCallableValueBindingWithContext(
        SZrCompilerState *cs,
        SZrString *name,
        SZrAstNode *valueNode,
        SZrSyntaxContext syntaxContext) {
    if (cs == ZR_NULL || name == ZR_NULL || valueNode == ZR_NULL || cs->typeEnv == ZR_NULL) {
        return;
    }

    if (valueNode->type == ZR_AST_LAMBDA_EXPRESSION) {
        compiler_register_lambda_callable_binding(cs, name, valueNode, syntaxContext);
        return;
    }

    if (valueNode->type == ZR_AST_IDENTIFIER_LITERAL && valueNode->data.identifier.name != ZR_NULL) {
        compiler_register_identifier_callable_binding(
                cs, name, &valueNode->data.identifier, syntaxContext);
        return;
    }

    compiler_register_external_member_callable_binding(cs, name, valueNode, syntaxContext);
}

void compiler_register_named_value_binding_to_env(SZrCompilerState *cs,
                                                         SZrTypeEnvironment *env,
                                                         SZrString *name,
                                                         SZrString *typeName) {
    SZrInferredType existingType;
    SZrInferredType inferredType;

    if (cs == ZR_NULL || env == ZR_NULL || name == ZR_NULL) {
        return;
    }

    ZrParser_InferredType_Init(cs->state, &existingType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_TypeEnvironment_LookupVariable(cs->state, env, name, &existingType)) {
        ZrParser_InferredType_Free(cs->state, &existingType);
        return;
    }
    ZrParser_InferredType_Free(cs->state, &existingType);

    if (typeName != ZR_NULL) {
        ZrParser_InferredType_InitFull(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, typeName);
    } else {
        ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    }
    ZrParser_TypeEnvironment_RegisterVariable(cs->state, env, name, &inferredType);
    ZrParser_InferredType_Free(cs->state, &inferredType);
}

static TZrBool compiler_convert_extern_type_to_inferred(SZrCompilerState *cs,
                                                        SZrType *typeInfo,
                                                        SZrInferredType *result) {
    TZrBool originalImplicitBuiltinType;
    TZrBool isPointerDescriptor = ZR_FALSE;
    TZrBool converted;

    if (cs == ZR_NULL || typeInfo == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeInfo->name != ZR_NULL && typeInfo->name->type == ZR_AST_GENERIC_TYPE) {
        SZrGenericType *genericType = &typeInfo->name->data.genericType;
        isPointerDescriptor = genericType->name != ZR_NULL &&
                              extern_compiler_string_equals(genericType->name->name, "pointer");
    }

    originalImplicitBuiltinType = typeInfo->isImplicitBuiltinType;
    if (isPointerDescriptor) {
        typeInfo->isImplicitBuiltinType = ZR_TRUE;
    }
    converted = ZrParser_AstTypeToInferredType_Convert(cs, typeInfo, result);
    typeInfo->isImplicitBuiltinType = originalImplicitBuiltinType;
    return converted;
}

void compiler_register_extern_function_type_binding_to_env(SZrCompilerState *cs,
                                                           SZrAstNode *declarationNode,
                                                           SZrTypeEnvironment *env,
                                                           SZrExternFunctionDeclaration *functionDecl) {
    SZrInferredType returnType;
    SZrArray paramTypes;
    SZrArray parameterPassingModes;

    if (cs == ZR_NULL || env == ZR_NULL || functionDecl == ZR_NULL ||
        functionDecl->name == ZR_NULL || functionDecl->name->name == ZR_NULL) {
        return;
    }

    ZrCore_Array_Construct(&parameterPassingModes);
    compiler_collect_parameter_passing_modes(cs->state, &parameterPassingModes, functionDecl->params);

    if (functionDecl->returnType != ZR_NULL) {
        if (!compiler_convert_extern_type_to_inferred(cs, functionDecl->returnType, &returnType)) {
            return;
        }
    } else {
        ZrParser_InferredType_Init(cs->state, &returnType, ZR_VALUE_TYPE_NULL);
    }

    ZrCore_Array_Init(cs->state, &paramTypes, sizeof(SZrInferredType), functionDecl->params != ZR_NULL
                                                                         ? functionDecl->params->count
                                                                         : 0);
    if (functionDecl->params != ZR_NULL) {
        for (TZrSize i = 0; i < functionDecl->params->count; i++) {
            SZrAstNode *paramNode = functionDecl->params->nodes[i];
            SZrInferredType paramType;

            if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
                continue;
            }

            if (paramNode->data.parameter.typeInfo != ZR_NULL) {
                if (!compiler_convert_extern_type_to_inferred(
                            cs, paramNode->data.parameter.typeInfo, &paramType)) {
                    continue;
                }
            } else {
                ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            }
            ZrCore_Array_Push(cs->state, &paramTypes, &paramType);
        }
    }

    ZrParser_TypeEnvironment_RegisterFunctionEx(cs->state,
                                                env,
                                                functionDecl->name->name,
                                                &returnType,
                                                &paramTypes,
                                                ZR_NULL,
                                                &parameterPassingModes,
                                                declarationNode);

    ZrParser_InferredType_Free(cs->state, &returnType);
    for (TZrSize i = 0; i < paramTypes.length; i++) {
        SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get(&paramTypes, i);
        if (paramType != ZR_NULL) {
            ZrParser_InferredType_Free(cs->state, paramType);
        }
    }
    ZrCore_Array_Free(cs->state, &paramTypes);
    if (parameterPassingModes.isValid && parameterPassingModes.head != ZR_NULL) {
        ZrCore_Array_Free(cs->state, &parameterPassingModes);
    }
}

TZrUInt32 find_local_var_in_current_scope(SZrCompilerState *cs, SZrString *name) {
    return find_local_var_in_current_scope_with_context(
            cs, name, ZrParser_SyntaxContext_Root());
}

TZrUInt32 find_local_var_in_current_scope_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext) {
    SZrScope *scope;
    TZrSize startIndex;

    if (cs == ZR_NULL || name == ZR_NULL || cs->scopeStack.length == 0) {
        return ZR_PARSER_SLOT_NONE;
    }

    scope = (SZrScope *)ZrCore_Array_Get(&cs->scopeStack, cs->scopeStack.length - 1);
    startIndex = scope != ZR_NULL ? scope->startVarIndex : 0;
    if (startIndex > cs->localVars.length) {
        startIndex = cs->localVars.length;
    }

    for (TZrSize i = cs->localVars.length; i > startIndex; i--) {
        SZrFunctionLocalVariable *var =
                (SZrFunctionLocalVariable *)ZrCore_Array_Get(&cs->localVars, i - 1);
        if (var != ZR_NULL && var->name != ZR_NULL && var->offsetDead == 0 &&
            ZrCore_String_Equal(var->name, name) &&
            (i - 1U) < cs->localBindingIdentities.length) {
            const SZrCompilerBindingIdentity *identity =
                    (const SZrCompilerBindingIdentity *)ZrCore_Array_Get(
                            &cs->localBindingIdentities, i - 1U);
            if (identity != ZR_NULL &&
                ZrParser_SyntaxContext_Equal(
                        identity->syntaxContext, syntaxContext)) {
                return var->stackSlot;
            }
        }
    }

    return ZR_PARSER_SLOT_NONE;
}

static void compiler_predeclare_visible_module_alias_binding(SZrCompilerState *cs, SZrAstNode *node) {
    SZrVariableDeclaration *decl;
    SZrString *aliasName;
    SZrString *moduleName;
    SZrInferredType moduleType;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL || node == ZR_NULL ||
        node->type != ZR_AST_VARIABLE_DECLARATION) {
        return;
    }

    decl = &node->data.variableDeclaration;
    if (decl->pattern == ZR_NULL || decl->pattern->type != ZR_AST_IDENTIFIER_LITERAL || decl->value == ZR_NULL ||
        decl->value->type != ZR_AST_IMPORT_EXPRESSION ||
        decl->value->data.importExpression.modulePath == ZR_NULL ||
        decl->value->data.importExpression.modulePath->type != ZR_AST_STRING_LITERAL ||
        decl->value->data.importExpression.modulePath->data.stringLiteral.value == ZR_NULL) {
        return;
    }

    aliasName = decl->pattern->data.identifier.name;
    moduleName = decl->value->data.importExpression.modulePath->data.stringLiteral.value;
    if (aliasName == ZR_NULL || moduleName == ZR_NULL) {
        return;
    }

    ZrParser_InferredType_InitFull(cs->state, &moduleType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, moduleName);
    ZrParser_TypeEnvironment_RegisterVariableWithContext(
            cs->state, cs->typeEnv, aliasName, &moduleType,
            decl->pattern->data.identifier.syntaxContext);
    ZrParser_InferredType_Free(cs->state, &moduleType);
}

static void compiler_predeclare_visible_type_value_alias_binding(SZrCompilerState *cs, SZrAstNode *node) {
    SZrVariableDeclaration *decl;

    if (cs == ZR_NULL || cs->state == ZR_NULL || node == ZR_NULL || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return;
    }

    decl = &node->data.variableDeclaration;
    if (decl->pattern == ZR_NULL || decl->pattern->type != ZR_AST_IDENTIFIER_LITERAL || decl->value == ZR_NULL ||
        decl->value->type != ZR_AST_TYPE_LITERAL_EXPRESSION ||
        decl->value->data.typeLiteralExpression.typeInfo == ZR_NULL) {
        return;
    }

    compiler_register_type_value_alias_literal(cs, decl->pattern->data.identifier.name,
            decl->value, decl->pattern->data.identifier.syntaxContext);
}

void ZrParser_Compiler_PredeclareFunctionBindings(SZrCompilerState *cs, SZrAstNodeArray *statements) {
    if (cs == ZR_NULL || statements == ZR_NULL || cs->hasError) {
        return;
    }

    compiler_number_function_overloads(statements);
    for (TZrSize i = 0; i < statements->count; i++) {
        SZrAstNode *stmt = statements->nodes[i];
        SZrFunctionDeclaration *funcDecl;
        SZrString *variableName;
        TZrUInt32 slot;
        SZrTypeValue nullValue;

        if (stmt == ZR_NULL) {
            continue;
        }

        if (compiler_is_compile_tool_import_declaration(cs->state, stmt)) {
            continue;
        }

        if (stmt->type == ZR_AST_COMPILE_TIME_DECLARATION &&
            stmt->data.compileTimeDeclaration.isConditionalPruning &&
            stmt->data.compileTimeDeclaration.selectedBranch != ZR_NULL) {
            SZrAstNode *selectedBranch = stmt->data.compileTimeDeclaration.selectedBranch;
            if (selectedBranch->type == ZR_AST_BLOCK) {
                ZrParser_Compiler_PredeclareFunctionBindings(cs, selectedBranch->data.block.body);
                if (cs->hasError) {
                    return;
                }
                continue;
            }
            stmt = selectedBranch;
        }

        if (stmt->type == ZR_AST_VARIABLE_DECLARATION) {
            compiler_predeclare_visible_module_alias_binding(cs, stmt);
            if (cs->hasError) {
                return;
            }

            compiler_predeclare_visible_type_value_alias_binding(cs, stmt);
            if (cs->hasError || !compiler_register_imported_destructured_type_aliases(cs, stmt)) {
                return;
            }
            continue;
        }

        if (stmt->type != ZR_AST_FUNCTION_DECLARATION) {
            continue;
        }

        funcDecl = &stmt->data.functionDeclaration;
        if (funcDecl->name == ZR_NULL || funcDecl->name->name == ZR_NULL) {
            continue;
        }

        {
            SZrAstNode *previousFunctionNode = cs->currentFunctionNode;
            cs->currentFunctionNode = stmt;
            compiler_register_function_type_binding(cs, funcDecl);
            cs->currentFunctionNode = previousFunctionNode;
        }
        if (!cs->hasError) {
            compiler_check_function_overload(cs, statements, stmt);
        }
        if (cs->hasError) {
            return;
        }

        variableName = compiler_function_variable_name(cs->state, funcDecl);
        if (find_local_var_in_current_scope_with_context(
                    cs,
                    variableName,
                    funcDecl->name->syntaxContext) != ZR_PARSER_SLOT_NONE) {
            continue;
        }

        slot = allocate_local_var_with_context(
                cs, variableName, funcDecl->name->syntaxContext);
        ZrCore_Value_ResetAsNull(&nullValue);
        emit_constant_to_slot(cs, slot, &nullValue);
        if (cs->hasError) {
            return;
        }
    }
}

TZrUInt32 emit_load_global_identifier(SZrCompilerState *cs, SZrString *name) {
    TZrUInt32 globalSlot;
    TZrUInt32 memberId;

    if (cs == ZR_NULL || name == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    globalSlot = allocate_stack_slot(cs);
    TZrInstruction getGlobalInst = create_instruction_0(ZR_INSTRUCTION_ENUM(GET_GLOBAL), (TZrUInt16)globalSlot);
    emit_instruction(cs, getGlobalInst);

    memberId = compiler_get_or_add_member_entry(cs, name);
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                          (TZrUInt16)globalSlot,
                                          (TZrUInt16)globalSlot,
                                          (TZrUInt16)memberId));
    cs->lastExpressionSlot = globalSlot;
    return globalSlot;
}

/* The type that declares the member. All instances of a generic type share the methods of its definition. */
static SZrString *announced_member_type_name(SZrCompilerState *cs, const SZrTypeMemberInfo *member) {
    const TZrChar *owner = ZrCore_String_GetNativeString(member->ownerTypeName);
    const TZrChar *arguments = strchr(owner, '<');

    return arguments != ZR_NULL ? ZrCore_String_Create(cs->state, owner, (TZrSize)(arguments - owner))
                                : member->ownerTypeName;
}

/* The name under which the loaded type has the method. */
SZrString *compiler_runtime_method_name(SZrCompilerState *cs, const SZrTypeMemberInfo *member) {
    const TZrBool isConstructor = (TZrBool)(member->isMetaMethod && member->metaType == ZR_META_CONSTRUCTOR);
    SZrTypePrototypeInfo *type =
            cs->currentTypePrototypeInfo != ZR_NULL && cs->currentTypePrototypeInfo->name != ZR_NULL &&
                            member->ownerTypeName != ZR_NULL &&
                            ZrCore_String_Equal(cs->currentTypePrototypeInfo->name, member->ownerTypeName)
                    ? cs->currentTypePrototypeInfo
                    : find_compiler_type_prototype(cs, member->ownerTypeName);
    TZrSize sameNameCount = 0u;

    for (TZrSize index = 0u; type != ZR_NULL && index < type->members.length; index++) {
        const SZrTypeMemberInfo *other = (const SZrTypeMemberInfo *)ZrCore_Array_Get(&type->members, index);

        if (other->isMetaMethod == member->isMetaMethod &&
            (isConstructor ? other->metaType == member->metaType
                           : (other->memberType == member->memberType && other->name != ZR_NULL &&
                              ZrCore_String_Equal(other->name, member->name)))) {
            sameNameCount++;
        }
    }
    if (sameNameCount > 1u && (isConstructor || !member->isMetaMethod)) {
        TZrChar buffer[ZR_RUNTIME_QUALIFIED_NAME_BUFFER_LENGTH];
        const TZrSize length =
                ZrCore_Module_FormatOverloadName(buffer, sizeof(buffer), member->ownerTypeName,
                                                 isConstructor ? ZR_NULL : member->name, member->declarationOrder);

        if (length > 0u) {
            return ZrCore_String_Create(cs->state, buffer, length);
        }
        ZrParser_Compiler_Error(cs, "The name of an overloaded method is too long",
                                member->declarationNode != ZR_NULL ? member->declarationNode->location
                                                                   : (SZrFileRange){0});
    }
    return isConstructor ? ZrCore_String_CreateFromNative(cs->state, "__constructor") : member->name;
}

/* The callable goes to a new slot. The complete type has its methods under their names. */
TZrUInt32 emit_load_announced_member(SZrCompilerState *cs, const SZrTypeMemberInfo *member) {
    const TZrUInt32 slot = emit_load_global_identifier(cs, announced_member_type_name(cs, member));
    SZrString *name = compiler_runtime_method_name(cs, member);
    const TZrUInt32 memberId = slot != ZR_PARSER_SLOT_NONE ? compiler_get_or_add_member_entry(cs, name)
                                                           : ZR_PARSER_MEMBER_ID_NONE;

    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), (TZrUInt16)slot, (TZrUInt16)slot,
                                              (TZrUInt16)memberId));
    return slot;
}

static TZrUInt32 compiler_emit_import_module_expression_with_helper(SZrCompilerState *cs,
                                                                    SZrString *moduleName,
                                                                    FZrNativeFunction nativeFunction,
                                                                    SZrFileRange location) {
    SZrClosureNative *importClosure;
    SZrTypeValue importCallable;
    TZrUInt32 functionSlot;
    TZrUInt32 argumentSlot;

    if (cs == ZR_NULL || moduleName == ZR_NULL || nativeFunction == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    importClosure = ZrCore_ClosureNative_New(cs->state, 0);
    if (importClosure == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "failed to create internal import callable", location);
        return ZR_PARSER_SLOT_NONE;
    }
    importClosure->nativeFunction = nativeFunction;
    ZrCore_RawObject_MarkAsPermanent(cs->state, ZR_CAST_RAW_OBJECT_AS_SUPER(importClosure));

    ZrCore_Value_InitAsRawObject(cs->state, &importCallable, ZR_CAST_RAW_OBJECT_AS_SUPER(importClosure));
    importCallable.isNative = ZR_TRUE;

    functionSlot = allocate_stack_slot(cs);
    emit_constant_to_slot(cs, functionSlot, &importCallable);

    argumentSlot = allocate_stack_slot(cs);
    emit_string_constant_to_slot(cs, argumentSlot, moduleName);

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
                                          (TZrUInt16)functionSlot,
                                          (TZrUInt16)functionSlot,
                                          1));
    ZrParser_Compiler_TrimStackToSlot(cs, functionSlot);
    cs->lastExpressionSlot = functionSlot;
    return functionSlot;
}

ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitImportModuleExpression(SZrCompilerState *cs,
                                                                     SZrString *moduleName,
                                                                     SZrFileRange location) {
    return compiler_emit_import_module_expression_with_helper(cs,
                                                             moduleName,
                                                             ZrCore_Module_ImportNativeEntry,
                                                             location);
}

SZrString *compiler_imported_type_export_name(SZrCompilerState *cs, const SZrTypePrototypeInfo *info) {
    const TZrChar *name;
    const TZrChar *moduleName;
    TZrSize moduleNameLength;

    if (info == ZR_NULL || !info->isImportedNative || info->importModuleName == ZR_NULL || info->name == ZR_NULL) {
        return ZR_NULL;
    }
    /* The second class of the same name is registered as "module.Name". */
    name = ZrCore_String_GetNativeString(info->name);
    moduleName = ZrCore_String_GetNativeString(info->importModuleName);
    moduleNameLength = strlen(moduleName);
    return strncmp(name, moduleName, moduleNameLength) == 0 && name[moduleNameLength] == '.'
                   ? ZrCore_String_CreateFromNative(cs->state, name + moduleNameLength + 1u)
                   : info->name;
}

TZrUInt32 emit_load_base_prototype(SZrCompilerState *cs, SZrString *typeName, SZrFileRange location) {
    const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);
    SZrString *exportName = compiler_imported_type_export_name(cs, info);
    const TZrChar *arguments = exportName != ZR_NULL
                                       ? strchr(ZrCore_String_GetNativeString(exportName), '<')
                                       : ZR_NULL;
    TZrUInt32 slot;
    TZrUInt32 memberId;

    if (exportName == ZR_NULL) {
        return emit_load_global_identifier(cs, typeName);
    }
    if (arguments != ZR_NULL) {
        /* The module exports the definition, which has the methods of every instance. */
        const TZrChar *text = ZrCore_String_GetNativeString(exportName);

        exportName = ZrCore_String_Create(cs->state, (TZrNativeString)text, (TZrSize)(arguments - text));
        if (exportName == ZR_NULL) {
            return ZR_PARSER_SLOT_NONE;
        }
    }

    slot = ZrParser_Compiler_EmitImportModuleExpression(cs, info->importModuleName, location);
    memberId = slot != ZR_PARSER_SLOT_NONE ? compiler_get_or_add_member_entry(cs, exportName)
                                           : ZR_PARSER_MEMBER_ID_NONE;
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }
    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                          (TZrUInt16)slot,
                                          (TZrUInt16)slot,
                                          (TZrUInt16)memberId));
    cs->lastExpressionSlot = slot;
    return slot;
}

TZrBool compiler_member_is_imported_struct_method(const SZrTypeMemberInfo *member) {
    return (TZrBool)(member != ZR_NULL && !member->isStatic && !member->isMetaMethod &&
                     member->memberType == ZR_AST_STRUCT_METHOD && member->compiledFunction == ZR_NULL &&
                     member->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE);
}

/* A struct in the frame is not an object, so its method cannot be looked up on it. The type has the method.
 * The slots after the method take the receiver and the arguments, so nothing else may have used them. */
TZrUInt32 emit_load_imported_struct_method(SZrCompilerState *cs,
                                           SZrString *structName,
                                           const SZrTypeMemberInfo *member,
                                           SZrFileRange location) {
    const TZrUInt32 typeSlot = emit_load_base_prototype(cs, structName, location);
    SZrString *name = compiler_runtime_method_name(cs, member);
    const TZrUInt32 memberId = typeSlot != ZR_PARSER_SLOT_NONE ? compiler_get_or_add_member_entry(cs, name)
                                                               : ZR_PARSER_MEMBER_ID_NONE;
    TZrUInt32 methodSlot;

    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }
    compiler_advance_stack_to_fresh_slot(cs);
    methodSlot = allocate_stack_slot(cs);
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), (TZrUInt16)methodSlot,
                                              (TZrUInt16)typeSlot, (TZrUInt16)memberId));
    return cs->hasError ? ZR_PARSER_SLOT_NONE : methodSlot;
}

ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitImportGuardModuleExpression(SZrCompilerState *cs,
                                                                          SZrString *moduleName,
                                                                          SZrFileRange location) {
    return compiler_emit_import_module_expression_with_helper(cs,
                                                             moduleName,
                                                             ZrCore_Module_ImportGuardNativeEntry,
                                                             location);
}

ZR_PARSER_API TZrUInt32 ZrParser_Compiler_EmitTypeQueryExpression(SZrCompilerState *cs,
                                                                  SZrAstNode *operand,
                                                                  SZrFileRange location) {
    TZrUInt32 argumentSlot;
    TZrUInt32 resultSlot;

    if (cs == ZR_NULL || operand == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    argumentSlot = allocate_stack_slot(cs);
    if (compile_scalar_argument_into_slot(cs, operand, argumentSlot) == ZR_PARSER_SLOT_NONE || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    resultSlot = allocate_fresh_stack_slot_after(cs, argumentSlot);
    if (resultSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(TYPEOF),
                                          (TZrUInt16)resultSlot,
                                          (TZrUInt16)argumentSlot,
                                          0));
    ZrParser_Compiler_TrimStackToSlot(cs, resultSlot);
    cs->lastExpressionSlot = resultSlot;
    ZR_UNUSED_PARAMETER(location);
    return resultSlot;
}

