#include "compiler/compiler_function_overload.h"

#include "type_inference/type_inference_internal.h"

static TZrBool function_names_match(const SZrAstNode *left, const SZrAstNode *right) {
    const SZrIdentifier *leftName;
    const SZrIdentifier *rightName;

    if (left == ZR_NULL || left->type != ZR_AST_FUNCTION_DECLARATION || right == ZR_NULL ||
        right->type != ZR_AST_FUNCTION_DECLARATION) {
        return ZR_FALSE;
    }
    leftName = left->data.functionDeclaration.name;
    rightName = right->data.functionDeclaration.name;
    return (TZrBool)(leftName != ZR_NULL && rightName != ZR_NULL && leftName->name != ZR_NULL &&
                     rightName->name != ZR_NULL && ZrCore_String_Equal(leftName->name, rightName->name) &&
                     ZrParser_SyntaxContext_Equal(leftName->syntaxContext, rightName->syntaxContext));
}

void compiler_number_function_overloads(SZrAstNodeArray *statements) {
    for (TZrSize index = 0u; statements != ZR_NULL && index < statements->count; index++) {
        SZrAstNode *statement = statements->nodes[index];
        TZrSize earlier = index;

        if (statement == ZR_NULL || statement->type != ZR_AST_FUNCTION_DECLARATION) {
            continue;
        }
        while (earlier > 0u && !function_names_match(statements->nodes[earlier - 1u], statement)) {
            earlier--;
        }
        statement->data.functionDeclaration.overloadIndex =
                earlier > 0u ? statements->nodes[earlier - 1u]->data.functionDeclaration.overloadIndex + 1u : 0u;
    }
}

static const SZrFunctionTypeInfo *find_function_type(const SZrTypeEnvironment *env, const SZrAstNode *declaration) {
    for (TZrSize index = env->functionReturnTypes.length; index > 0u; index--) {
        SZrFunctionTypeInfo *const *info =
                (SZrFunctionTypeInfo *const *)ZrCore_Array_Get((SZrArray *)&env->functionReturnTypes, index - 1u);

        if ((*info)->declarationNode == declaration) {
            return *info;
        }
    }
    return ZR_NULL;
}

static TZrBool function_parameters_are_equal(const SZrFunctionTypeInfo *left, const SZrFunctionTypeInfo *right) {
    if (left->paramTypes.length != right->paramTypes.length ||
        left->parameterPassingModes.length != right->parameterPassingModes.length ||
        left->genericParameters.length != 0u || right->genericParameters.length != 0u ||
        (left->declarationNode->data.functionDeclaration.args != ZR_NULL) !=
                (right->declarationNode->data.functionDeclaration.args != ZR_NULL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < left->paramTypes.length; index++) {
        if (!ZrParser_InferredType_Equal(
                    (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&left->paramTypes, index),
                    (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&right->paramTypes, index))) {
            return ZR_FALSE;
        }
    }
    for (TZrSize index = 0u; index < left->parameterPassingModes.length; index++) {
        if (*(const EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)&left->parameterPassingModes, index) !=
            *(const EZrParameterPassingMode *)ZrCore_Array_Get((SZrArray *)&right->parameterPassingModes, index)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

void compiler_check_function_overload(SZrCompilerState *cs, const SZrAstNodeArray *statements, SZrAstNode *function) {
    const SZrFunctionTypeInfo *type;

    if (function->data.functionDeclaration.overloadIndex == 0u || cs->typeEnv == ZR_NULL ||
        (type = find_function_type(cs->typeEnv, function)) == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0u; index < statements->count && statements->nodes[index] != function; index++) {
        const SZrFunctionTypeInfo *earlier = function_names_match(statements->nodes[index], function)
                                                     ? find_function_type(cs->typeEnv, statements->nodes[index])
                                                     : ZR_NULL;

        if (earlier != ZR_NULL && function_parameters_are_equal(earlier, type)) {
            TZrChar message[ZR_RUNTIME_ERROR_BUFFER_LENGTH];

            snprintf(message, sizeof(message), "Function '%s' is already declared with the same parameters",
                     ZrCore_String_GetNativeString(function->data.functionDeclaration.name->name));
            ZrParser_Compiler_Error(cs, message, function->data.functionDeclaration.nameLocation);
            return;
        }
    }
}

SZrString *compiler_function_overload_name(SZrState *state, SZrString *name, TZrUInt32 index) {
    TZrChar suffix[ZR_RUNTIME_MEMBER_NAME_BUFFER_LENGTH];

    if (index == 0u) {
        return name;
    }
    snprintf(suffix, sizeof(suffix), "#%u", (unsigned)index);
    return ZrCore_String_ConcatStringAndNative(state, name, suffix, strlen(suffix), ZR_TRUE);
}

SZrString *compiler_function_variable_name(SZrState *state, const SZrFunctionDeclaration *declaration) {
    return compiler_function_overload_name(state, declaration->name->name, declaration->overloadIndex);
}

SZrString *compiler_function_source_name(SZrState *state, SZrString *variableName) {
    const TZrChar *text = ZrCore_String_GetNativeString(variableName);
    const TZrChar *suffix = strchr(text, '#');

    return suffix != ZR_NULL ? ZrCore_String_Create(state, text, (TZrSize)(suffix - text)) : variableName;
}

TZrBool compiler_load_called_overload(SZrCompilerState *cs, const SZrPrimaryExpression *call) {
    SZrResolvedCallSignature signature;
    SZrFunctionTypeInfo *function = ZR_NULL;
    SZrAstNode *callNode = call->members != ZR_NULL && call->members->count > 0u ? call->members->nodes[0] : ZR_NULL;
    SZrString *name;
    SZrString *variableName = ZR_NULL;

    if (callNode == ZR_NULL || callNode->type != ZR_AST_FUNCTION_CALL ||
        call->property->type != ZR_AST_IDENTIFIER_LITERAL || call->property->data.identifier.name == ZR_NULL ||
        cs->typeEnv == ZR_NULL) {
        return ZR_FALSE;
    }
    name = compiler_function_overload_name(cs->state, call->property->data.identifier.name, 1u);
    if (find_local_var_with_context(cs, name, call->property->data.identifier.syntaxContext) == ZR_PARSER_SLOT_NONE &&
        find_closure_var_with_context(cs, name, call->property->data.identifier.syntaxContext) ==
                ZR_PARSER_INDEX_NONE) {
        return ZR_FALSE;
    }
    memset(&signature, 0, sizeof(signature));
    if (resolve_best_function_overload_with_context(cs, cs->typeEnv, call->property->data.identifier.name,
                                                    call->property->data.identifier.syntaxContext,
                                                    &callNode->data.functionCall, callNode->location, &function,
                                                    &signature) &&
        function->declarationNode != ZR_NULL && function->declarationNode->type == ZR_AST_FUNCTION_DECLARATION &&
        function->declarationNode->data.functionDeclaration.overloadIndex > 0u) {
        variableName = compiler_function_variable_name(cs->state, &function->declarationNode->data.functionDeclaration);
    }
    free_resolved_call_signature(cs->state, &signature);
    if (variableName == ZR_NULL || cs->hasError) {
        return cs->hasError;
    }
    compile_identifier_variable(cs, call->property, variableName);
    return ZR_TRUE;
}
