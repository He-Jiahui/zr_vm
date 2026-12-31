#include "compiler/compiler_function_overload.h"

#include "compiler/compiler_module_values.h"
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

static void parameter_type(SZrCompilerState *cs, const SZrParameter *parameter, SZrInferredType *type) {
    ZrParser_InferredType_Init(cs->state, type, ZR_VALUE_TYPE_OBJECT);
    if (parameter->typeInfo != ZR_NULL) {
        ZrParser_InferredType_Free(cs->state, type);
        if (!ZrParser_AstTypeToInferredType_Convert(cs, parameter->typeInfo, type)) {
            ZrParser_InferredType_Init(cs->state, type, ZR_VALUE_TYPE_OBJECT);
        }
    }
}

static TZrBool parameters_are_equal(SZrCompilerState *cs, const SZrParameter *left, const SZrParameter *right) {
    SZrInferredType leftType;
    SZrInferredType rightType;
    TZrBool isEqual;

    if (left == ZR_NULL || right == ZR_NULL) {
        return (TZrBool)(left == right);
    }
    if (left->passingMode != right->passingMode) {
        return ZR_FALSE;
    }
    parameter_type(cs, left, &leftType);
    parameter_type(cs, right, &rightType);
    isEqual = ZrParser_InferredType_Equal(&leftType, &rightType);
    ZrParser_InferredType_Free(cs->state, &leftType);
    ZrParser_InferredType_Free(cs->state, &rightType);
    return isEqual;
}

static TZrBool function_parameters_are_equal(SZrCompilerState *cs, const SZrFunctionDeclaration *left,
                                             const SZrFunctionDeclaration *right) {
    const TZrSize count = left->params != ZR_NULL ? left->params->count : 0u;

    if (left->generic != ZR_NULL || right->generic != ZR_NULL ||
        count != (right->params != ZR_NULL ? right->params->count : 0u) ||
        !parameters_are_equal(cs, left->args, right->args)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < count; index++) {
        if (!parameters_are_equal(cs, &left->params->nodes[index]->data.parameter,
                                  &right->params->nodes[index]->data.parameter)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

void compiler_check_function_overload(SZrCompilerState *cs, const SZrAstNodeArray *statements, SZrAstNode *function) {
    const SZrFunctionDeclaration *declaration = &function->data.functionDeclaration;

    for (TZrSize index = 0u; declaration->overloadIndex != 0u && statements->nodes[index] != function; index++) {
        if (function_names_match(statements->nodes[index], function) &&
            function_parameters_are_equal(cs, &statements->nodes[index]->data.functionDeclaration, declaration)) {
            TZrChar message[ZR_RUNTIME_ERROR_BUFFER_LENGTH];

            snprintf(message, sizeof(message), "Function '%s' is already declared with the same parameters",
                     ZrCore_String_GetNativeString(declaration->name->name));
            ZrParser_Compiler_Error(cs, message, declaration->nameLocation);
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

/* A function of an earlier interactive submission has no declaration here, only its captured variable. */
static SZrString *called_function_variable(SZrCompilerState *cs, const SZrFunctionTypeInfo *function) {
    if (function->declarationNode != ZR_NULL) {
        return function->declarationNode->type == ZR_AST_FUNCTION_DECLARATION &&
                               function->declarationNode->data.functionDeclaration.overloadIndex > 0u
                       ? compiler_function_variable_name(cs->state,
                                                         &function->declarationNode->data.functionDeclaration)
                       : ZR_NULL;
    }
    for (TZrSize index = 0u; index < cs->closureVars.length && function->symbolId != ZR_SEMANTIC_ID_INVALID; index++) {
        const SZrFunctionClosureVariable *variable =
                (const SZrFunctionClosureVariable *)ZrCore_Array_Get(&cs->closureVars, index);

        if (variable->symbolId == function->symbolId) {
            return variable->name;
        }
    }
    return ZR_NULL;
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
                ZR_PARSER_INDEX_NONE &&
        !compiler_is_module_value(cs, name, call->property->data.identifier.syntaxContext)) {
        return ZR_FALSE;
    }
    memset(&signature, 0, sizeof(signature));
    if (resolve_best_function_overload_with_context(cs, cs->typeEnv, call->property->data.identifier.name,
                                                    call->property->data.identifier.syntaxContext,
                                                    &callNode->data.functionCall, callNode->location, &function,
                                                    &signature)) {
        variableName = called_function_variable(cs, function);
    }
    free_resolved_call_signature(cs->state, &signature);
    if (variableName == ZR_NULL || cs->hasError) {
        return cs->hasError;
    }
    compile_identifier_variable(cs, call->property, variableName);
    return ZR_TRUE;
}
