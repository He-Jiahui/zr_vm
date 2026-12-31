//
// Created by Auto on 2025/01/XX.
//

#include "compiler/compiler_destructured_import.h"
#include "compiler/expression/compile_expression_internal.h"
#include "compiler/compiler_function_overload.h"
#include "zr_vm_parser/diagnostic_render.h"
#include "type_inference/type_inference_internal.h"

static TZrBool primary_expression_starts_with_member_call(const SZrPrimaryExpression *primary);
static TZrBool primary_expression_resolve_direct_ownership_receiver(
        SZrCompilerState *cs,
        const SZrPrimaryExpression *primary,
        TZrUInt32 *outReceiverSlot,
        SZrString **outRootTypeName,
        TZrBool *outRootIsTypeReference,
        EZrOwnershipQualifier *outRootOwnershipQualifier);
static TZrBool primary_expression_returns_inline_type(SZrCompilerState *cs, SZrAstNode *node);
static TZrUInt32 compile_inline_receiver_property_into_slot(SZrCompilerState *cs,
                                                            SZrAstNode *property,
                                                            TZrUInt32 targetSlot);
static TZrBool primary_expression_prefers_top_level_direct_known_vm_member_call_layout(SZrCompilerState *cs,
                                                                                      const SZrPrimaryExpression *primary);

SZrAstNode *find_function_declaration(SZrCompilerState *cs, SZrString *funcName) {
    if (cs == ZR_NULL || cs->scriptAst == ZR_NULL || funcName == ZR_NULL) {
        return ZR_NULL;
    }
    
    if (cs->scriptAst->type != ZR_AST_SCRIPT) {
        return ZR_NULL;
    }
    
    SZrScript *script = &cs->scriptAst->data.script;
    if (script->statements == ZR_NULL) {
        return ZR_NULL;
    }
    
    // 遍历顶层语句，查找函数声明
    for (TZrSize i = 0; i < script->statements->count; i++) {
        SZrAstNode *stmt = script->statements->nodes[i];
        if (stmt != ZR_NULL && stmt->type == ZR_AST_FUNCTION_DECLARATION) {
            SZrFunctionDeclaration *funcDecl = &stmt->data.functionDeclaration;
            if (funcDecl->name != ZR_NULL && funcDecl->name->name != ZR_NULL) {
                if (ZrCore_String_Equal(funcDecl->name->name, funcName)) {
                    return stmt;
                }
            }
        }
    }
    
    return ZR_NULL;
}

// 根据函数参数列表解析调用参数。
// 对已知签名的调用，统一处理命名参数重排和缺失默认值回填。
ZR_PARSER_API SZrAstNodeArray *ZrParser_Compiler_MatchNamedArguments(SZrCompilerState *cs,
                                                                     SZrFunctionCall *call,
                                                                     SZrAstNodeArray *paramList) {
    if (call == ZR_NULL) {
        return ZR_NULL;
    }
    if (cs == ZR_NULL || paramList == ZR_NULL) {
        return call->args;
    }
    const TZrSize argumentCount = call->args != ZR_NULL ? call->args->count : 0u;
    
    // 创建参数映射表：参数名 -> 参数索引
    TZrSize paramCount = paramList->count;
    if (paramCount == 0u && argumentCount == 0u) {
        return call->args;
    }
    SZrString **paramNames = ZrCore_Memory_RawMallocWithType(cs->state->global, 
                                                       sizeof(SZrString*) * paramCount, 
                                                       ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (paramNames == ZR_NULL) {
        return call->args;  // 内存分配失败，返回原数组
    }
    
    // 提取参数名
    for (TZrSize i = 0; i < paramCount; i++) {
        SZrAstNode *paramNode = paramList->nodes[i];
        if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
            SZrParameter *param = &paramNode->data.parameter;
            if (param->name != ZR_NULL) {
                paramNames[i] = param->name->name;
            } else {
                paramNames[i] = ZR_NULL;
            }
        } else {
            paramNames[i] = ZR_NULL;
        }
    }
    
    // 创建重新排列的参数数组
    SZrAstNodeArray *reorderedArgs = ZrParser_AstNodeArray_New(cs->state, paramCount);
    if (reorderedArgs == ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
        return call->args;
    }
    
    // 初始化数组，所有位置设为 ZR_NULL（表示未提供）
    // 注意：不能使用 ZrParser_AstNodeArray_Add 因为当 node 为 ZR_NULL 时会直接返回
    // 所以直接设置数组元素并手动更新 count
    for (TZrSize i = 0; i < paramCount; i++) {
        reorderedArgs->nodes[i] = ZR_NULL;
    }
    reorderedArgs->count = paramCount;  // 手动设置 count
    
    // 标记哪些参数已被提供
    TZrBool *provided = ZrCore_Memory_RawMallocWithType(cs->state->global, 
                                                sizeof(TZrBool) * paramCount, 
                                                ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (provided == ZR_NULL) {
        ZrParser_AstNodeArray_Free(cs->state, reorderedArgs);
        ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
        return call->args;
    }
    for (TZrSize i = 0; i < paramCount; i++) {
        provided[i] = ZR_FALSE;
    }
    
    // 处理位置参数（在命名参数之前）
    TZrSize positionalCount = 0;
    for (TZrSize i = 0; i < argumentCount; i++) {
        SZrString **namePtr = call->argNames != ZR_NULL
                ? (SZrString **)ZrCore_Array_Get(call->argNames, i) : ZR_NULL;
        if (namePtr == ZR_NULL || *namePtr == ZR_NULL) {
            // 位置参数
            if (positionalCount < paramCount) {
                reorderedArgs->nodes[positionalCount] = call->args->nodes[i];
                provided[positionalCount] = ZR_TRUE;
                positionalCount++;
            } else {
                // 位置参数过多
                ZrParser_Compiler_Error(cs, "Too many positional arguments", call->args->nodes[i]->location);
                ZrCore_Memory_RawFreeWithType(cs->state->global, provided, sizeof(TZrBool) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                ZrParser_AstNodeArray_Free(cs->state, reorderedArgs);
                return call->args;
            }
        } else {
            // 遇到命名参数，停止处理位置参数
            break;
        }
    }
    
    // 处理命名参数
    for (TZrSize i = 0; call->argNames != ZR_NULL && i < argumentCount; i++) {
        SZrString **namePtr = (SZrString**)ZrCore_Array_Get(call->argNames, i);
        if (namePtr != ZR_NULL && *namePtr != ZR_NULL) {
            // 命名参数
            SZrString *argName = *namePtr;
            TZrBool found = ZR_FALSE;
            
            // 查找参数名对应的位置
            for (TZrSize j = 0; j < paramCount; j++) {
                if (paramNames[j] != ZR_NULL) {
                    if (ZrCore_String_Equal(argName, paramNames[j])) {
                        if (provided[j]) {
                            // 参数重复
                            ZrParser_Compiler_Error(cs, "Duplicate argument name", call->args->nodes[i]->location);
                            ZrCore_Memory_RawFreeWithType(cs->state->global, provided, sizeof(TZrBool) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                            ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                            ZrParser_AstNodeArray_Free(cs->state, reorderedArgs);
                            return call->args;
                        }
                        reorderedArgs->nodes[j] = call->args->nodes[i];
                        provided[j] = ZR_TRUE;
                        found = ZR_TRUE;
                        break;
                    }
                }
            }
            
            if (!found) {
                // 未找到匹配的参数名
                TZrNativeString nameStr = ZrCore_String_GetNativeString(argName);
                TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                snprintf(errorMsg, sizeof(errorMsg), "Unknown argument name: %s", nameStr ? nameStr : "<null>");
                ZrParser_Compiler_Error(cs, errorMsg, call->args->nodes[i]->location);
                ZrCore_Memory_RawFreeWithType(cs->state->global, provided, sizeof(TZrBool) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
                ZrParser_AstNodeArray_Free(cs->state, reorderedArgs);
                return call->args;
            }
        }
    }
    
    // 回填缺失参数的默认值；命名参数留下的空洞不能直接交给运行时，
    // 否则运行时只会把尾部参数补 null，无法区分“省略且有默认值”和“显式传 null”。
    for (TZrSize i = 0; i < paramCount; i++) {
        if (provided[i]) {
            continue;
        }

        SZrAstNode *paramNode = paramList->nodes[i];
        if (paramNode != ZR_NULL && paramNode->type == ZR_AST_PARAMETER) {
            SZrParameter *param = &paramNode->data.parameter;
            if (param->defaultValue != ZR_NULL) {
                reorderedArgs->nodes[i] = param->defaultValue;
                provided[i] = ZR_TRUE;
            }
        }
    }
    
    ZrCore_Memory_RawFreeWithType(cs->state->global, provided, sizeof(TZrBool) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    ZrCore_Memory_RawFreeWithType(cs->state->global, paramNames, sizeof(SZrString*) * paramCount, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    
    return reorderedArgs;
}

// 编译函数调用表达式
void compile_function_call(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_FUNCTION_CALL) {
        ZrParser_Compiler_Error(cs, "Expected function call", node->location);
        return;
    }
    
    // 函数调用在 primary expression 中处理
    // 这里只处理参数列表
    SZrAstNodeArray *args = node->data.functionCall.args;
    if (args != ZR_NULL) {
        // 编译所有参数表达式（从右到左压栈，或从左到右，取决于调用约定）
        for (TZrSize i = 0; i < args->count; i++) {
            SZrAstNode *arg = args->nodes[i];
            if (arg != ZR_NULL) {
                ZrParser_Expression_Compile(cs, arg);
            }
        }
    }
    
    // 注意：实际的函数调用指令（FUNCTION_CALL）应该在 primary expression 中生成
    // 因为需要先编译 callee（被调用表达式）
}

// 编译成员访问表达式
void compile_member_expression(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_MEMBER_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected member expression", node->location);
        return;
    }
    
    // 成员访问在 primary expression 中处理
    // 这里只处理属性访问
    // 注意：实际的 GET_MEMBER/SET_MEMBER 或 GET_BY_INDEX/SET_BY_INDEX 指令应该在 primary expression 中生成
    // 因为需要先编译对象表达式
}

SZrAstNodeArray *compiler_match_member_arguments(SZrCompilerState *cs,
                                                 SZrFunctionCall *call,
                                                 SZrAstNodeArray *paramList,
                                                 TZrBool takesRemaining,
                                                 SZrFileRange location) {
    SZrAstNodeArray *arguments;

    if (takesRemaining && call != ZR_NULL && !call->hasNamedArgs && call->args != ZR_NULL && paramList != ZR_NULL &&
        call->args->count >= paramList->count) {
        return call->args;
    }
    arguments = ZrParser_Compiler_MatchNamedArguments(cs, call, paramList);
    if (cs == ZR_NULL || call == ZR_NULL || paramList == ZR_NULL || cs->hasError || arguments == call->args) {
        return arguments;
    }
    for (TZrSize index = 0U; index < arguments->count && index < paramList->count && !cs->hasError; index++) {
        const SZrAstNode *parameterNode = paramList->nodes[index];
        const SZrParameter *parameter;
        SZrTypeValue value;

        ZrCore_Value_ResetAsNull(&value);
        if (parameterNode == ZR_NULL || parameterNode->type != ZR_AST_PARAMETER) {
            continue;
        }
        parameter = &parameterNode->data.parameter;
        if (arguments->nodes[index] == ZR_NULL) {
            TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

            snprintf(message,
                     sizeof(message),
                     "Missing argument for parameter '%s'",
                     parameter->name != ZR_NULL ? ZrCore_String_GetNativeString(parameter->name->name) : "?");
            ZrParser_Compiler_Error(cs, message, location);
        } else if (arguments->nodes[index] == parameter->defaultValue &&
                   !ZrParser_Compiler_EvaluateCompileTimeExpression(cs, parameter->defaultValue, &value) &&
                   !cs->hasError) {
            /* The caller compiles the default value, so it must not depend on the caller's names. */
            ZrParser_Compiler_Error(
                    cs, "Default argument must be compile-time constant", parameter->defaultValue->location);
        }
    }
    return arguments;
}

SZrAstNodeArray *match_named_arguments(SZrCompilerState *cs,
                                       SZrFunctionCall *call,
                                       SZrAstNodeArray *paramList) {
    return ZrParser_Compiler_MatchNamedArguments(cs, call, paramList);
}

void compile_import_expression(SZrCompilerState *cs, SZrAstNode *node) {
    SZrImportExpression *importExpr;
    SZrAstNode *modulePathNode;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_IMPORT_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected import expression", node->location);
        return;
    }

    importExpr = &node->data.importExpression;
    modulePathNode = importExpr->modulePath;
    if (modulePathNode == ZR_NULL || modulePathNode->type != ZR_AST_STRING_LITERAL ||
        modulePathNode->data.stringLiteral.value == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Import expression requires a normalized string module path", node->location);
        return;
    }

    if (ZrParser_Compiler_EmitImportModuleExpression(cs, modulePathNode->data.stringLiteral.value, node->location) ==
        ZR_PARSER_SLOT_NONE &&
        !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to compile import expression", node->location);
    }
}

TZrBool compiler_build_type_identity_value(
        SZrCompilerState *cs,
        SZrType *typeOperand,
        SZrFileRange location,
        SZrTypeValue *outValue) {
    SZrInferredType operandType;
    SZrString *canonicalTypeName;
    SZrReflectionTypeIdentity identity;
    SZrObject *typeIdObject;

    if (cs == ZR_NULL || typeOperand == ZR_NULL || outValue == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(outValue);

    ZrParser_InferredType_Init(cs->state, &operandType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_AstTypeToInferredType_Convert(cs, typeOperand, &operandType)) {
        ZrParser_InferredType_Free(cs->state, &operandType);
        ZrParser_Compiler_Error(cs, "typeid requires a resolvable TypeRef", location);
        return ZR_FALSE;
    }

    canonicalTypeName = get_type_name_from_inferred_type(cs, &operandType);
    if (canonicalTypeName == ZR_NULL) {
        ZrParser_InferredType_Free(cs->state, &operandType);
        ZrParser_Compiler_Error(cs, "typeid failed to format canonical TypeRef", location);
        return ZR_FALSE;
    }

    memset(&identity, 0, sizeof(identity));
    if (cs->semanticContext != ZR_NULL) {
        identity.canonicalTypeId = ZrParser_CanonicalType_FromInferred(
                cs->semanticContext, &operandType);
    }
    identity.category = ZrParser_ReflectionTypeCategory_FromInferred(cs, &operandType);
    typeIdObject = ZrCore_Reflection_BuildTypeIdObject(
            cs->state, canonicalTypeName, &identity);
    ZrParser_InferredType_Free(cs->state, &operandType);
    if (typeIdObject == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "typeid failed to materialize canonical identity", location);
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(
            cs->state, outValue, ZR_CAST_RAW_OBJECT_AS_SUPER(typeIdObject));
    outValue->type = ZR_VALUE_TYPE_OBJECT;
    return ZR_TRUE;
}

static TZrUInt32 compile_type_identity_expression(
        SZrCompilerState *cs,
        SZrType *typeOperand,
        SZrFileRange location) {
    SZrTypeValue typeIdValue;
    TZrUInt32 slot;

    if (!compiler_build_type_identity_value(cs, typeOperand, location, &typeIdValue)) {
        return ZR_PARSER_SLOT_NONE;
    }

    slot = allocate_stack_slot(cs);
    emit_constant_to_slot(cs, slot, &typeIdValue);
    cs->lastExpressionSlot = slot;
    return slot;
}

void compile_type_query_expression(SZrCompilerState *cs, SZrAstNode *node) {
    SZrTypeQueryExpression *typeQueryExpr;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_TYPE_QUERY_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected type query expression", node->location);
        return;
    }

    typeQueryExpr = &node->data.typeQueryExpression;
    if (typeQueryExpr->kind == ZR_TYPE_QUERY_CANONICAL_IDENTITY) {
        if (typeQueryExpr->typeOperand == ZR_NULL) {
            ZrParser_Compiler_Error(cs, "typeid requires a TypeRef operand", node->location);
            return;
        }
        if (compile_type_identity_expression(
                    cs, typeQueryExpr->typeOperand, node->location) == ZR_PARSER_SLOT_NONE &&
            !cs->hasError) {
            ZrParser_Compiler_Error(cs, "Failed to compile typeid expression", node->location);
        }
        return;
    }

    if (typeQueryExpr->operand == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "typeof requires an expression operand", node->location);
        return;
    }

    if (ZrParser_Compiler_EmitTypeQueryExpression(cs, typeQueryExpr->operand, node->location) == ZR_PARSER_SLOT_NONE &&
        !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to compile type query expression", node->location);
    }
}

static SZrString *compile_type_literal_mode_name(SZrCompilerState *cs, EZrParameterPassingMode passingMode) {
    const TZrChar *modeName = "value";

    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return ZR_NULL;
    }

    switch (passingMode) {
        case ZR_PARAMETER_PASSING_MODE_IN:
            modeName = "in";
            break;
        case ZR_PARAMETER_PASSING_MODE_OUT:
            modeName = "out";
            break;
        case ZR_PARAMETER_PASSING_MODE_REF:
            modeName = "ref";
            break;
        case ZR_PARAMETER_PASSING_MODE_VALUE:
        default:
            modeName = "value";
            break;
    }

    return ZrCore_String_CreateFromNative(cs->state, (TZrNativeString)modeName);
}

static SZrString *compile_type_literal_resolve_type_name(SZrCompilerState *cs,
                                                         SZrType *typeInfo,
                                                         const TZrChar *fallbackName) {
    SZrInferredType inferredType;
    TZrChar typeNameBuffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    SZrString *typeName = ZR_NULL;

    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return ZR_NULL;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (typeInfo != ZR_NULL && ZrParser_AstTypeToInferredType_Convert(cs, typeInfo, &inferredType)) {
        const TZrChar *displayName =
                ZrParser_TypeNameString_Get(cs->state, &inferredType, typeNameBuffer, sizeof(typeNameBuffer));
        if (displayName != ZR_NULL && displayName[0] != '\0') {
            typeName = ZrCore_String_CreateFromNative(cs->state, (TZrNativeString)displayName);
        }
        if (typeName == ZR_NULL) {
            typeName = get_type_name_from_inferred_type(cs, &inferredType);
        }
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);

    if (typeName != ZR_NULL) {
        return typeName;
    }

    return ZrCore_String_CreateFromNative(cs->state,
                                          (TZrNativeString)(fallbackName != ZR_NULL ? fallbackName : "any"));
}

static TZrBool compile_type_literal_collect_callable_metadata(SZrCompilerState *cs,
                                                              SZrType *typeInfo,
                                                              SZrFunctionType *functionType,
                                                              SZrString **outCallableName,
                                                              SZrString **outReturnTypeName,
                                                              SZrArray *parameterNames,
                                                              SZrArray *parameterTypeNames,
                                                              SZrArray *parameterModeNames,
                                                              SZrArray *genericParameterNames,
                                                              TZrBool *outIsVariadic) {
    TZrSize parameterCapacity = 0;
    SZrInferredType callableType;

    if (cs == ZR_NULL || typeInfo == ZR_NULL || functionType == ZR_NULL || outCallableName == ZR_NULL ||
        outReturnTypeName == ZR_NULL || parameterNames == ZR_NULL || parameterTypeNames == ZR_NULL ||
        parameterModeNames == ZR_NULL || genericParameterNames == ZR_NULL || outIsVariadic == ZR_NULL) {
        return ZR_FALSE;
    }

    *outCallableName = ZR_NULL;
    *outReturnTypeName = ZR_NULL;
    *outIsVariadic = ZR_FALSE;

    parameterCapacity = (functionType->params != ZR_NULL ? functionType->params->count : 0) +
                        (functionType->args != ZR_NULL ? 1 : 0);
    ZrCore_Array_Init(cs->state,
                      parameterNames,
                      sizeof(SZrString *),
                      parameterCapacity > 0 ? parameterCapacity : 1);
    ZrCore_Array_Init(cs->state,
                      parameterTypeNames,
                      sizeof(SZrString *),
                      parameterCapacity > 0 ? parameterCapacity : 1);
    ZrCore_Array_Init(cs->state,
                      parameterModeNames,
                      sizeof(SZrString *),
                      parameterCapacity > 0 ? parameterCapacity : 1);
    ZrCore_Array_Init(cs->state,
                      genericParameterNames,
                      sizeof(SZrString *),
                      functionType->generic != ZR_NULL && functionType->generic->params != ZR_NULL &&
                                      functionType->generic->params->count > 0
                              ? functionType->generic->params->count
                              : 1);

    ZrParser_InferredType_Init(cs->state, &callableType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_AstTypeToInferredType_Convert(cs, typeInfo, &callableType)) {
        ZrParser_InferredType_Free(cs->state, &callableType);
        return ZR_FALSE;
    }

    *outCallableName = get_type_name_from_inferred_type(cs, &callableType);
    ZrParser_InferredType_Free(cs->state, &callableType);
    *outReturnTypeName = compile_type_literal_resolve_type_name(cs, functionType->returnType, "void");
    *outIsVariadic = functionType->args != ZR_NULL ? ZR_TRUE : ZR_FALSE;

    if (*outCallableName == ZR_NULL || *outReturnTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (functionType->generic != ZR_NULL && functionType->generic->params != ZR_NULL) {
        for (TZrSize genericIndex = 0; genericIndex < functionType->generic->params->count; genericIndex++) {
            SZrAstNode *genericNode = functionType->generic->params->nodes[genericIndex];
            SZrString *genericName = ZR_NULL;

            if (genericNode != ZR_NULL && genericNode->type == ZR_AST_PARAMETER &&
                genericNode->data.parameter.name != ZR_NULL) {
                genericName = genericNode->data.parameter.name->name;
            }
            if (genericName != ZR_NULL) {
                ZrCore_Array_Push(cs->state, genericParameterNames, &genericName);
            }
        }
    }

    if (functionType->params != ZR_NULL) {
        for (TZrSize paramIndex = 0; paramIndex < functionType->params->count; paramIndex++) {
            SZrAstNode *paramNode = functionType->params->nodes[paramIndex];
            SZrString *parameterName = ZR_NULL;
            SZrString *parameterTypeName = ZR_NULL;
            SZrString *parameterModeName = ZR_NULL;

            if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
                continue;
            }

            if (paramNode->data.parameter.name != ZR_NULL) {
                parameterName = paramNode->data.parameter.name->name;
            }
            parameterTypeName =
                    compile_type_literal_resolve_type_name(cs, paramNode->data.parameter.typeInfo, "any");
            parameterModeName =
                    compile_type_literal_mode_name(cs, paramNode->data.parameter.passingMode);
            ZrCore_Array_Push(cs->state, parameterNames, &parameterName);
            ZrCore_Array_Push(cs->state, parameterTypeNames, &parameterTypeName);
            ZrCore_Array_Push(cs->state, parameterModeNames, &parameterModeName);
        }
    }

    if (functionType->args != ZR_NULL) {
        SZrString *parameterName = ZR_NULL;
        SZrString *parameterTypeName =
                compile_type_literal_resolve_type_name(cs, functionType->args->typeInfo, "any");
        SZrString *parameterModeName =
                compile_type_literal_mode_name(cs, functionType->args->passingMode);

        if (functionType->args->name != ZR_NULL) {
            parameterName = functionType->args->name->name;
        }

        ZrCore_Array_Push(cs->state, parameterNames, &parameterName);
        ZrCore_Array_Push(cs->state, parameterTypeNames, &parameterTypeName);
        ZrCore_Array_Push(cs->state, parameterModeNames, &parameterModeName);
    }

    return ZR_TRUE;
}

void compile_type_literal_expression(SZrCompilerState *cs, SZrAstNode *node) {
    SZrTypeValue literalValue;
    SZrObject *reflectionObject = ZR_NULL;
    TZrUInt32 slot;
    SZrType *typeInfo;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_TYPE_LITERAL_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected type literal expression", node->location);
        return;
    }

    typeInfo = node->data.typeLiteralExpression.typeInfo;
    if (typeInfo == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Type literal expression requires type info", node->location);
        return;
    }

    if (typeInfo->name != ZR_NULL && typeInfo->name->type == ZR_AST_FUNCTION_TYPE) {
        SZrString *callableName = ZR_NULL;
        SZrString *returnTypeName = ZR_NULL;
        SZrArray parameterNames;
        SZrArray parameterTypeNames;
        SZrArray parameterModeNames;
        SZrArray genericParameterNames;
        TZrBool isVariadic = ZR_FALSE;

        ZrCore_Array_Construct(&parameterNames);
        ZrCore_Array_Construct(&parameterTypeNames);
        ZrCore_Array_Construct(&parameterModeNames);
        ZrCore_Array_Construct(&genericParameterNames);

        if (!compile_type_literal_collect_callable_metadata(cs,
                                                            typeInfo,
                                                            &typeInfo->name->data.functionType,
                                                            &callableName,
                                                            &returnTypeName,
                                                            &parameterNames,
                                                            &parameterTypeNames,
                                                            &parameterModeNames,
                                                            &genericParameterNames,
                                                            &isVariadic)) {
            if (parameterNames.isValid) {
                ZrCore_Array_Free(cs->state, &parameterNames);
            }
            if (parameterTypeNames.isValid) {
                ZrCore_Array_Free(cs->state, &parameterTypeNames);
            }
            if (parameterModeNames.isValid) {
                ZrCore_Array_Free(cs->state, &parameterModeNames);
            }
            if (genericParameterNames.isValid) {
                ZrCore_Array_Free(cs->state, &genericParameterNames);
            }
            ZrParser_Compiler_Error(cs, "Failed to resolve callable type literal metadata", node->location);
            return;
        }

        reflectionObject = ZrCore_Reflection_BuildCallableTypeLiteralObject(
                cs->state,
                callableName,
                returnTypeName,
                (SZrString *const *)parameterNames.head,
                (SZrString *const *)parameterTypeNames.head,
                (SZrString *const *)parameterModeNames.head,
                (TZrUInt32)parameterNames.length,
                (SZrString *const *)genericParameterNames.head,
                (TZrUInt32)genericParameterNames.length,
                isVariadic);

        if (parameterNames.isValid) {
            ZrCore_Array_Free(cs->state, &parameterNames);
        }
        if (parameterTypeNames.isValid) {
            ZrCore_Array_Free(cs->state, &parameterTypeNames);
        }
        if (parameterModeNames.isValid) {
            ZrCore_Array_Free(cs->state, &parameterModeNames);
        }
        if (genericParameterNames.isValid) {
            ZrCore_Array_Free(cs->state, &genericParameterNames);
        }
    } else {
        SZrInferredType inferredType;
        SZrString *typeName = ZR_NULL;

        ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_AstTypeToInferredType_Convert(cs, typeInfo, &inferredType)) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            ZrParser_Compiler_Error(cs, "Failed to resolve type literal metadata", node->location);
            return;
        }
        typeName = get_type_name_from_inferred_type(cs, &inferredType);
        reflectionObject = ZrCore_Reflection_BuildTypeLiteralObject(cs->state, typeName);
        ZrParser_InferredType_Free(cs->state, &inferredType);
    }

    if (reflectionObject == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to materialize type literal reflection object", node->location);
        return;
    }

    slot = allocate_stack_slot(cs);
    ZrCore_Value_InitAsRawObject(cs->state, &literalValue, ZR_CAST_RAW_OBJECT_AS_SUPER(reflectionObject));
    literalValue.type = ZR_VALUE_TYPE_OBJECT;
    emit_constant_to_slot(cs, slot, &literalValue);
}

static TZrUInt32 normalize_known_result_to_slot(SZrCompilerState *cs,
                                                TZrUInt32 resultSlot,
                                                TZrUInt32 targetSlot,
                                                SZrFileRange sourceRange) {
    if (cs == ZR_NULL || cs->hasError || resultSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (resultSlot != targetSlot) {
        if (!compiler_semantic_ir_transfer_expression_result(
                    cs, resultSlot, targetSlot, sourceRange)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to transfer primary expression value in pre-execution Semantic IR",
                    sourceRange);
            return ZR_PARSER_SLOT_NONE;
        }
        TZrInstruction copyInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                       (TZrUInt16)targetSlot,
                                                       (TZrInt32)resultSlot);
        emit_instruction(cs, copyInst);
    }

    collapse_stack_to_slot(cs, targetSlot);
    return targetSlot;
}

static TZrBool primary_expression_has_call(const SZrPrimaryExpression *primary) {
    for (TZrSize index = 0u; primary->members != ZR_NULL && index < primary->members->count; index++) {
        const SZrAstNode *member = primary->members->nodes[index];

        if (member != ZR_NULL && member->type == ZR_AST_FUNCTION_CALL) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrUInt32 compile_primary_expression_result_slot(SZrCompilerState *cs,
                                                        SZrAstNode *node,
                                                        TZrBool allowTopLevelDirectMemberCallLayout,
                                                        TZrUInt32 preferredDirectMemberCallResultSlot) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }
    
    if (node->type != ZR_AST_PRIMARY_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected primary expression", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (try_emit_compile_time_function_call(cs, node)) {
        if (cs->lastExpressionSlot != ZR_PARSER_SLOT_NONE) {
            return cs->lastExpressionSlot;
        }
        return cs->stackSlotCount > 0 ? ZR_COMPILE_SLOT_U32(cs->stackSlotCount - 1) : ZR_PARSER_SLOT_NONE;
    }

    node = compiler_destructured_function_call(cs, node);
    SZrPrimaryExpression *primary = &node->data.primaryExpression;
    if (cs->state->global->strictProjectTyping && !cs->suppressErrorOutput && cs->typeEnv && primary->property &&
        primary->property->type == ZR_AST_IDENTIFIER_LITERAL && primary->members && primary->members->count) {
        const SZrAstNode *part = primary->members->nodes[0];
        const SZrIdentifier *id = &primary->property->data.identifier;
        const SZrTypeBinding *bound = ZrParser_TypeEnvironment_FindVariableBindingWithContext(cs->typeEnv, id->name, id->syntaxContext);
        if (bound && bound->type.isNullable && part && part->type == ZR_AST_MEMBER_EXPRESSION &&
            part->data.memberExpression.accessMode == ZR_POSTFIX_ACCESS_DIRECT) {
            const SZrFileRange *at = &part->location;
            ZrParser_Diagnostic_Render(cs->state, ZR_LOG_LEVEL_WARNING,
                    at->source ? ZrCore_String_GetNativeString(at->source) : NULL, at->start.line, at->start.column,
                    "nullable_receiver", "Receiver may be null. Use optional access or a non-null binding.", NULL, 0, NULL);
        }
    }
    TZrUInt32 unionVariantSlot = ZR_PARSER_SLOT_NONE;

    if (try_compile_union_variant_constructor_expression(cs, node, &unionVariantSlot)) {
        return unionVariantSlot;
    }
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (primary_expression_has_call(primary)) {
        compiler_step_over_nullable_struct_slots(cs);
    }
    if (allowTopLevelDirectMemberCallLayout &&
        !cs->isInTailCallContext &&
        primary_expression_prefers_top_level_direct_known_vm_member_call_layout(cs, primary)) {
        return compile_primary_expression_into_slot(cs, node, (TZrUInt32)cs->stackSlotCount);
    }

    TZrUInt32 currentSlot = ZR_PARSER_SLOT_NONE;
    SZrString *rootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    EZrOwnershipQualifier rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    TZrSize memberStartIndex = 0;
    TZrBool rootUsesSuperLookup = ZR_FALSE;
    TZrUInt32 superReceiverSlot = ZR_PARSER_SLOT_NONE;
    TZrBool rootResolvedFromDirectOwnershipReceiver = ZR_FALSE;

    // 1. 编译基础属性（标识符或表达式）
    if (primary->property != ZR_NULL) {
        if (compiler_is_super_identifier_node(primary->property)) {
            if (primary->members == ZR_NULL || primary->members->count == 0) {
                ZrParser_Compiler_Error(cs, "super must be followed by a member access", node->location);
                return ZR_PARSER_SLOT_NONE;
            }
            if (!compiler_resolve_super_member_context(cs,
                                                       primary->property->location,
                                                       &rootTypeName,
                                                       &superReceiverSlot,
                                                       &rootOwnershipQualifier)) {
                return ZR_PARSER_SLOT_NONE;
            }
            currentSlot = emit_load_base_prototype(cs, rootTypeName, primary->property->location);
            if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
                ZrParser_Compiler_Error(cs, "Failed to resolve direct base prototype for super.member", node->location);
                return ZR_PARSER_SLOT_NONE;
            }
            rootIsTypeReference = ZR_FALSE;
            rootUsesSuperLookup = ZR_TRUE;
        } else {
            rootResolvedFromDirectOwnershipReceiver =
                    primary_expression_resolve_direct_ownership_receiver(cs,
                                                                         primary,
                                                                         &currentSlot,
                                                                         &rootTypeName,
                                                                         &rootIsTypeReference,
                                                                         &rootOwnershipQualifier);
            if (cs->hasError) {
                return ZR_PARSER_SLOT_NONE;
            }
            if (!rootResolvedFromDirectOwnershipReceiver) {
                TZrBool hasInlineRoot = ZR_FALSE;
                TZrBool startsWithComputedMember =
                        primary->members != ZR_NULL &&
                        primary->members->count > 0u &&
                        primary->members->nodes[0] != ZR_NULL &&
                        primary->members->nodes[0]->type == ZR_AST_MEMBER_EXPRESSION &&
                        primary->members->nodes[0]->data.memberExpression.computed;
                if (startsWithComputedMember) {
                    SZrInferredType propertyType;
                    ZrParser_InferredType_Init(cs->state, &propertyType, ZR_VALUE_TYPE_OBJECT);
                    if (ZrParser_ExpressionType_Infer(cs, primary->property, &propertyType)) {
                        hasInlineRoot = compiler_find_inline_type_layout_for_inferred(
                                cs, &propertyType, ZR_NULL, ZR_NULL, ZR_NULL);
                    }
                    ZrParser_InferredType_Free(cs->state, &propertyType);
                    if (cs->hasError) {
                        return ZR_PARSER_SLOT_NONE;
                    }
                }
                if (hasInlineRoot) {
                    currentSlot = allocate_fresh_stack_slot_after(cs, cs->lastExpressionSlot);
                    if (currentSlot == ZR_PARSER_SLOT_NONE ||
                        compile_inline_receiver_property_into_slot(
                                cs, primary->property, currentSlot) == ZR_PARSER_SLOT_NONE ||
                        cs->hasError) {
                        return ZR_PARSER_SLOT_NONE;
                    }
                } else {
                    if (!compiler_load_called_overload(cs, primary)) {
                        compile_expression_non_tail(cs, primary->property);
                    }
                    if (cs->hasError) {
                        return ZR_PARSER_SLOT_NONE;
                    }
                }
            }
        }
    } else {
        ZrParser_Compiler_Error(cs, "Primary expression property is null", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (!rootUsesSuperLookup) {
        if (!rootResolvedFromDirectOwnershipReceiver) {
            currentSlot = cs->lastExpressionSlot;
            if (currentSlot == ZR_PARSER_SLOT_NONE) {
                ZrParser_Compiler_Error(cs, "Failed to compile primary expression root", node->location);
                return ZR_PARSER_SLOT_NONE;
            }
            resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference);
            rootOwnershipQualifier = infer_expression_ownership_qualifier_local(cs, primary->property);
            if (cs->hasError) {
                return ZR_PARSER_SLOT_NONE;
            }
        }
    }
    compile_primary_member_chain(cs, node, primary->property, primary->members, memberStartIndex, &currentSlot,
                                 &rootTypeName, &rootIsTypeReference, &rootOwnershipQualifier,
                                 rootUsesSuperLookup, superReceiverSlot, preferredDirectMemberCallResultSlot);
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    cs->lastExpressionSlot = currentSlot;
    return currentSlot;
}

// 编译主表达式（属性访问链和函数调用链）
void compile_primary_expression(SZrCompilerState *cs, SZrAstNode *node) {
    (void)compile_primary_expression_result_slot(cs, node, ZR_TRUE, ZR_PARSER_SLOT_NONE);
}

static TZrBool primary_expression_starts_with_member_call(const SZrPrimaryExpression *primary) {
    return primary != ZR_NULL &&
           primary->members != ZR_NULL &&
           primary->members->count >= 2 &&
           primary->members->nodes[0] != ZR_NULL &&
           primary->members->nodes[0]->type == ZR_AST_MEMBER_EXPRESSION &&
           primary->members->nodes[1] != ZR_NULL &&
           primary->members->nodes[1]->type == ZR_AST_FUNCTION_CALL;
}

static TZrBool primary_expression_resolve_direct_ownership_receiver(
        SZrCompilerState *cs,
        const SZrPrimaryExpression *primary,
        TZrUInt32 *outReceiverSlot,
        SZrString **outRootTypeName,
        TZrBool *outRootIsTypeReference,
        EZrOwnershipQualifier *outRootOwnershipQualifier) {
    TZrUInt32 receiverSlot;
    SZrString *rootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    EZrOwnershipQualifier rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;

    if (outReceiverSlot != ZR_NULL) {
        *outReceiverSlot = ZR_PARSER_SLOT_NONE;
    }
    if (outRootTypeName != ZR_NULL) {
        *outRootTypeName = ZR_NULL;
    }
    if (outRootIsTypeReference != ZR_NULL) {
        *outRootIsTypeReference = ZR_FALSE;
    }
    if (outRootOwnershipQualifier != ZR_NULL) {
        *outRootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    }

    if (cs == ZR_NULL || primary == ZR_NULL || primary->property == ZR_NULL || cs->hasError ||
        !primary_expression_starts_with_member_call(primary) ||
        compiler_is_super_identifier_node(primary->property) ||
        primary->property->type != ZR_AST_IDENTIFIER_LITERAL ||
        primary->property->data.identifier.name == ZR_NULL) {
        return ZR_FALSE;
    }

    receiverSlot = find_local_var_with_context(
            cs,
            primary->property->data.identifier.name,
            primary->property->data.identifier.syntaxContext);
    if (receiverSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference);
    rootOwnershipQualifier = infer_expression_ownership_qualifier_local(cs, primary->property);
    if (cs->hasError ||
        rootIsTypeReference ||
        rootOwnershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE) {
        return ZR_FALSE;
    }

    if (outReceiverSlot != ZR_NULL) {
        *outReceiverSlot = receiverSlot;
    }
    if (outRootTypeName != ZR_NULL) {
        *outRootTypeName = rootTypeName;
    }
    if (outRootIsTypeReference != ZR_NULL) {
        *outRootIsTypeReference = rootIsTypeReference;
    }
    if (outRootOwnershipQualifier != ZR_NULL) {
        *outRootOwnershipQualifier = rootOwnershipQualifier;
    }
    return ZR_TRUE;
}

static TZrBool compiler_type_prototype_is_inline_value(const SZrTypePrototypeInfo *prototypeInfo) {
    return (TZrBool)(prototypeInfo != ZR_NULL &&
                     (prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                      prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION));
}

static TZrBool primary_expression_returns_inline_type(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType inferredType;
    SZrTypePrototypeInfo *prototypeInfo;
    TZrBool result = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, node, &inferredType) && inferredType.typeName != ZR_NULL) {
        prototypeInfo = find_compiler_type_prototype(cs, inferredType.typeName);
        result = compiler_type_prototype_is_inline_value(prototypeInfo);
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return result;
}

static TZrBool primary_expression_direct_field_returns_inline_type(SZrCompilerState *cs,
                                                                   const SZrPrimaryExpression *primary) {
    SZrString *rootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    SZrString *fieldTypeName = ZR_NULL;

    if (cs == ZR_NULL || primary == ZR_NULL || primary->property == ZR_NULL ||
        primary->members == ZR_NULL || primary->members->count == 0 || cs->hasError) {
        return ZR_FALSE;
    }

    if (!resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference) ||
        rootTypeName == ZR_NULL || rootIsTypeReference) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < primary->members->count; index++) {
        SZrAstNode *memberNode = primary->members->nodes[index];
        SZrMemberExpression *memberExpr;
        SZrTypeMemberInfo *memberInfo;
        SZrTypePrototypeInfo *prototypeInfo;
        SZrString *memberName;
        EZrOwnershipQualifier ignoredOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
        TZrBool isStaticMember = ZR_FALSE;

        if (memberNode == ZR_NULL) {
            continue;
        }
        if (memberNode->type != ZR_AST_MEMBER_EXPRESSION) {
            return ZR_FALSE;
        }

        memberExpr = &memberNode->data.memberExpression;
        if (memberExpr->computed ||
            memberExpr->property == ZR_NULL ||
            memberExpr->property->type != ZR_AST_IDENTIFIER_LITERAL ||
            rootTypeName == ZR_NULL) {
            return ZR_FALSE;
        }

        memberName = memberExpr->property->data.identifier.name;
        memberInfo = find_compiler_type_member(cs, rootTypeName, memberName);
        if (memberInfo != ZR_NULL &&
            (memberInfo->memberType == ZR_AST_STRUCT_FIELD ||
             memberInfo->memberType == ZR_AST_CLASS_FIELD) &&
            memberInfo->fieldTypeName != ZR_NULL) {
            fieldTypeName = memberInfo->fieldTypeName;
        } else if (!resolve_declared_field_member_access(cs,
                                                         rootTypeName,
                                                         memberName,
                                                         &fieldTypeName,
                                                         &isStaticMember,
                                                         &ignoredOwnershipQualifier) ||
                   isStaticMember ||
                   fieldTypeName == ZR_NULL) {
            return ZR_FALSE;
        }
        if (index + 1u >= primary->members->count) {
            prototypeInfo = find_compiler_type_prototype(cs, fieldTypeName);
            return compiler_type_prototype_is_inline_value(prototypeInfo);
        }

        rootTypeName = fieldTypeName;
        rootIsTypeReference = ZR_FALSE;
    }

    return ZR_FALSE;
}

static TZrUInt32 compile_inline_receiver_property_into_slot(SZrCompilerState *cs,
                                                            SZrAstNode *property,
                                                            TZrUInt32 targetSlot) {
    SZrInferredType propertyType;
    SZrString *typeName = ZR_NULL;
    TZrBool isTypeReference = ZR_FALSE;
    TZrUInt32 localSlot;

    if (cs == ZR_NULL || property == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (property->type != ZR_AST_IDENTIFIER_LITERAL || property->data.identifier.name == ZR_NULL) {
        return compile_expression_into_slot(cs, property, targetSlot);
    }
    /* A variable that holds a type, as in `let { P } = import("lib")`, is not a value of that type. */
    resolve_expression_root_type(cs, property, &typeName, &isTypeReference);
    if (isTypeReference) {
        return compile_expression_into_slot(cs, property, targetSlot);
    }

    localSlot = find_local_var_with_context(
            cs, property->data.identifier.name, property->data.identifier.syntaxContext);
    if (localSlot == ZR_PARSER_SLOT_NONE) {
        return compile_expression_into_slot(cs, property, targetSlot);
    }

    ZrParser_InferredType_Init(cs->state, &propertyType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, property, &propertyType) ||
        !compiler_register_stack_slot_type_hint(cs, targetSlot, &propertyType)) {
        ZrParser_InferredType_Free(cs->state, &propertyType);
        return compile_expression_into_slot(cs, property, targetSlot);
    }
    ZrParser_InferredType_Free(cs->state, &propertyType);
    compiler_ensure_stack_slot_available(cs, targetSlot);

    if (cs->preSemanticIrInitialized) {
        if (!compiler_semantic_ir_lower_load(
                    cs, localSlot, targetSlot, property->location)) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to load inline receiver through pre-execution Semantic IR",
                    property->location);
            return ZR_PARSER_SLOT_NONE;
        }
    } else {
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(GET_STACK),
                        (TZrUInt16)targetSlot,
                        (TZrInt32)localSlot));
    }
    collapse_stack_to_slot(cs, targetSlot);
    return targetSlot;
}

static TZrBool primary_expression_prefers_top_level_direct_known_vm_member_call_layout(SZrCompilerState *cs,
                                                                                        const SZrPrimaryExpression *primary) {
    SZrAstNode *firstMemberNode;
    SZrMemberExpression *firstMemberExpr;
    SZrString *rootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    SZrTypeMemberInfo *memberInfo;

    if (cs == ZR_NULL || primary == ZR_NULL || primary->property == ZR_NULL ||
        compiler_is_super_identifier_node(primary->property) ||
        !primary_expression_starts_with_member_call(primary)) {
        return ZR_FALSE;
    }

    firstMemberNode = primary->members->nodes[0];
    if (firstMemberNode == ZR_NULL || firstMemberNode->type != ZR_AST_MEMBER_EXPRESSION) {
        return ZR_FALSE;
    }

    firstMemberExpr = &firstMemberNode->data.memberExpression;
    if (firstMemberExpr->computed ||
        firstMemberExpr->property == ZR_NULL ||
        firstMemberExpr->property->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_FALSE;
    }

    resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference);
    if (cs->hasError || rootTypeName == ZR_NULL || rootIsTypeReference) {
        return ZR_FALSE;
    }

    memberInfo = find_compiler_type_member(cs, rootTypeName, firstMemberExpr->property->data.identifier.name);
    return memberInfo != ZR_NULL &&
           !memberInfo->isStatic &&
           memberInfo->compiledFunction != ZR_NULL &&
           memberInfo->compiledFunction->closureValueLength == 0;
}

TZrUInt32 compile_primary_expression_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot) {
    SZrPrimaryExpression *primary;
    TZrUInt32 currentSlot;
    SZrString *rootTypeName = ZR_NULL;
    TZrBool rootIsTypeReference = ZR_FALSE;
    EZrOwnershipQualifier rootOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    TZrBool usePreferredDirectMemberCallLayout;
    TZrBool usePreferredInlineCallReturnLayout;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (node->type != ZR_AST_PRIMARY_EXPRESSION) {
        compile_primary_expression(cs, node);
        if (cs->hasError) {
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_top_result_to_slot(cs, targetSlot);
    }

    primary = &node->data.primaryExpression;
    if (try_emit_compile_time_function_call(cs, node)) {
        return normalize_top_result_to_slot(cs, targetSlot);
    }

    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    node = compiler_destructured_function_call(cs, node);
    primary = &node->data.primaryExpression;
    currentSlot = ZR_PARSER_SLOT_NONE;
    if (try_compile_union_variant_constructor_expression(cs, node, &currentSlot)) {
        if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_known_result_to_slot(
                cs, currentSlot, targetSlot, node->location);
    }
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (primary_expression_resolve_direct_ownership_receiver(cs,
                                                             primary,
                                                             &currentSlot,
                                                             &rootTypeName,
                                                             &rootIsTypeReference,
                                                             &rootOwnershipQualifier)) {
        if (targetSlot == (TZrUInt32)cs->stackSlotCount && allocate_stack_slot(cs) != targetSlot) {
            return ZR_PARSER_SLOT_NONE;
        }

        compile_primary_member_chain(cs,
                                     node,
                                     primary->property,
                                     primary->members,
                                     0,
                                     &currentSlot,
                                     &rootTypeName,
                                     &rootIsTypeReference,
                                     &rootOwnershipQualifier,
                                     ZR_FALSE,
                                     ZR_PARSER_SLOT_NONE,
                                     targetSlot);
        if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            return ZR_PARSER_SLOT_NONE;
        }
        if (currentSlot != targetSlot) {
            return normalize_known_result_to_slot(
                    cs, currentSlot, targetSlot, node->location);
        }
        cs->lastExpressionSlot = currentSlot;
        return currentSlot;
    }
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (primary_expression_has_call(primary)) {
        compiler_step_over_nullable_struct_slots(cs);
    }
    usePreferredDirectMemberCallLayout =
            primary->property != ZR_NULL &&
            !compiler_is_super_identifier_node(primary->property) &&
            primary_expression_starts_with_member_call(primary) &&
            targetSlot + 1u >= (TZrUInt32)cs->stackSlotCount;
    usePreferredInlineCallReturnLayout =
            primary->property != ZR_NULL &&
            !compiler_is_super_identifier_node(primary->property) &&
            targetSlot + 1u >= (TZrUInt32)cs->stackSlotCount &&
            (primary_expression_returns_inline_type(cs, node) ||
             primary_expression_direct_field_returns_inline_type(cs, primary));

    if (!usePreferredDirectMemberCallLayout && !usePreferredInlineCallReturnLayout) {
        currentSlot = compile_primary_expression_result_slot(cs, node, ZR_FALSE, ZR_PARSER_SLOT_NONE);
        if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_known_result_to_slot(
                cs, currentSlot, targetSlot, node->location);
    }

    if (targetSlot == (TZrUInt32)cs->stackSlotCount && allocate_stack_slot(cs) != targetSlot) {
        return ZR_PARSER_SLOT_NONE;
    }

    currentSlot = usePreferredInlineCallReturnLayout
                          ? compile_inline_receiver_property_into_slot(cs, primary->property, targetSlot + 1u)
                          : compile_expression_into_slot(cs, primary->property, targetSlot + 1u);
    if (currentSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    resolve_expression_root_type(cs, primary->property, &rootTypeName, &rootIsTypeReference);
    rootOwnershipQualifier = infer_expression_ownership_qualifier_local(cs, primary->property);
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    compile_primary_member_chain(cs,
                                 node,
                                 primary->property,
                                 primary->members,
                                 0,
                                 &currentSlot,
                                 &rootTypeName,
                                 &rootIsTypeReference,
                                 &rootOwnershipQualifier,
                                 ZR_FALSE,
                                 ZR_PARSER_SLOT_NONE,
                                 targetSlot);
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (currentSlot != targetSlot) {
        return normalize_known_result_to_slot(
                cs, currentSlot, targetSlot, node->location);
    }

    cs->lastExpressionSlot = currentSlot;
    return currentSlot;
}

void compile_prototype_reference_expression(SZrCompilerState *cs, SZrAstNode *node) {
    SZrPrototypeReferenceExpression *prototypeExpr;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected prototype reference expression", node->location);
        return;
    }

    prototypeExpr = &node->data.prototypeReferenceExpression;
    if (prototypeExpr->target == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Prototype reference target is null", node->location);
        return;
    }

    if (resolve_construct_target_type_name(cs, prototypeExpr->target, ZR_NULL) == ZR_NULL) {
        if (cs->hasError) {
            return;
        }
        ZrParser_Compiler_Error(cs,
                                "Prototype reference target must resolve to a registered prototype",
                                node->location);
        return;
    }

    compile_expression_non_tail(cs, prototypeExpr->target);
}

static TZrBool finalize_resource_constructed_result(SZrCompilerState *cs,
                                                     TZrUInt32 targetSlot,
                                                     SZrAstNode *constructNode,
                                                     SZrFileRange location) {
    TZrUInt32 sourceSlot;
    TZrUInt32 resultSlot;

    if (cs == ZR_NULL || cs->hasError || cs->lastExpressionSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    sourceSlot = cs->lastExpressionSlot;
    resultSlot = targetSlot != ZR_PARSER_SLOT_NONE ? targetSlot : allocate_stack_slot(cs);
    if (!compiler_semantic_ir_lower_constructed_ownership(
                cs,
                ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE,
                sourceSlot,
                resultSlot,
                constructNode,
                location)) {
        return ZR_FALSE;
    }
    emit_instruction(cs,
                     create_instruction_0(ZR_INSTRUCTION_ENUM(CLOSE_SCOPE), 1u));
    collapse_stack_to_slot(cs, resultSlot);
    return ZR_TRUE;
}

static TZrUInt32 compile_construct_expression_with_target(SZrCompilerState *cs,
                                                          SZrAstNode *node,
                                                          TZrUInt32 targetSlot) {
    SZrConstructExpression *constructExpr;
    EZrObjectPrototypeType prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
    SZrString *typeName;
    const TZrChar *op;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (node->type != ZR_AST_CONSTRUCT_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected construct expression", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    constructExpr = &node->data.constructExpression;
    if (construct_expression_is_ownership_builtin(constructExpr)) {
        if (!compile_ownership_builtin_expression(
                    cs, constructExpr, targetSlot, node->location) &&
            !cs->hasError) {
            ZrParser_Compiler_Error(cs, "Failed to compile ownership builtin expression", node->location);
        }
        return cs->hasError ? ZR_PARSER_SLOT_NONE : cs->lastExpressionSlot;
    }

    typeName = resolve_construct_target_type_name(cs, constructExpr->target, &prototypeType);
    if (typeName == ZR_NULL) {
        if (cs->hasError) {
            return ZR_PARSER_SLOT_NONE;
        }
        ZrParser_Compiler_Error(cs,
                                "Prototype construction target must resolve to a registered prototype",
                                node->location);
        return cs->hasError ? ZR_PARSER_SLOT_NONE : cs->lastExpressionSlot;
    }

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
        ZrParser_Compiler_Error(cs, "Module values cannot be constructed directly", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
        ZrParser_Compiler_Error(cs, "Interface prototypes cannot be constructed", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    op = constructExpr->isNew ? "new" : "$";
    if (emit_shorthand_constructor_instance(
                cs, op, typeName, constructExpr->args, constructExpr->argumentMarkers, node->location) ==
                ZR_PARSER_SLOT_NONE &&
        !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to compile construct expression", node->location);
        return ZR_PARSER_SLOT_NONE;
    }

    if ((constructExpr->builtinKind != ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
         constructExpr->isUsing) &&
        constructExpr->isNew) {
        TZrBool wrapped =
                constructExpr->isResourceSurface &&
                constructExpr->builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE
                        ? finalize_resource_constructed_result(
                                  cs, targetSlot, node, node->location)
                        : wrap_constructed_result_with_ownership_builtin(
                                  cs,
                                  constructExpr,
                                  targetSlot,
                                  node,
                                  node->location);
        if (!wrapped && !cs->hasError) {
            ZrParser_Compiler_Error(cs, "Failed to wrap ownership-aware construction result", node->location);
        }
    }
    return cs->hasError ? ZR_PARSER_SLOT_NONE : cs->lastExpressionSlot;
}

void compile_construct_expression(SZrCompilerState *cs, SZrAstNode *node) {
    (void)compile_construct_expression_with_target(cs, node, ZR_PARSER_SLOT_NONE);
}

TZrUInt32 compile_ownership_construct_expression_into_slot(SZrCompilerState *cs,
                                                            SZrAstNode *node,
                                                            TZrUInt32 targetSlot) {
    return compile_construct_expression_with_target(cs, node, targetSlot);
}

// 编译数组字面量
