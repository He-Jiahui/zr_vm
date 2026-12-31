#include "compiler/compiler_destructured_import.h"
#include "compiler/compiler_internal.h"
#include "compiler/expression/compile_expression_internal.h"

/**
 * @brief 对 return 表达式做尽力类型推断，为候选合并提供类型证据。
 * @note 探测失败会恢复它临时产生的编译错误状态；无法推断的候选由调用方转为未知类型。
 */
static TZrBool compiler_try_infer_expression_type_soft(
        SZrCompilerState *cs,
        SZrAstNode *expr,
        SZrInferredType *result) {
    TZrBool savedHasError;
    TZrBool savedHadRecoverableError;
    TZrBool savedHasFatalError;
    TZrBool savedHasCompileTimeError;
    SZrFileRange savedErrorLocation;
    const TZrChar *savedErrorMessage;

    if (cs == ZR_NULL || expr == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    savedHasError = cs->hasError;
    savedHadRecoverableError = cs->hadRecoverableError;
    savedHasFatalError = cs->hasFatalError;
    savedHasCompileTimeError = cs->hasCompileTimeError;
    savedErrorLocation = cs->errorLocation;
    savedErrorMessage = cs->errorMessage;

    cs->hasError = ZR_FALSE;
    cs->hadRecoverableError = ZR_FALSE;
    cs->hasFatalError = ZR_FALSE;

    // TODO: 成功路径直接返回且不恢复进入时暂存的错误状态；确认调用点都以干净状态进入，或恢复原状态。
    // Callable-value 注册入口目前未检查 hasError。
    if (ZrParser_ExpressionType_Infer(cs, expr, result)) {
        return ZR_TRUE;
    }

    cs->hasError = savedHasError;
    cs->hadRecoverableError = savedHadRecoverableError;
    cs->hasFatalError = savedHasFatalError;
    cs->hasCompileTimeError = savedHasCompileTimeError;
    cs->errorLocation = savedErrorLocation;
    cs->errorMessage = savedErrorMessage;
    return ZR_FALSE;
}

static TZrBool compiler_callable_return_type_is_exact(
        const SZrInferredType *type) {
    return type != ZR_NULL &&
           !(type->baseType == ZR_VALUE_TYPE_OBJECT &&
             type->typeName == ZR_NULL &&
             (!type->elementTypes.isValid || type->elementTypes.length == 0U));
}

/** @brief 为返回类型诊断优先定位具名 callable 的声明名，否则回退到节点范围或冲突表达式。 */
static SZrFileRange compiler_callable_diagnostic_range(
        const SZrCompilerState *cs,
        SZrFileRange fallback) {
    const SZrAstNode *node = cs != ZR_NULL ? cs->currentFunctionNode : ZR_NULL;

    if (node == ZR_NULL) {
        return fallback;
    }
    switch (node->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            return node->data.functionDeclaration.nameLocation;
        case ZR_AST_CLASS_METHOD:
            return node->data.classMethod.nameLocation;
        default:
            return node->location;
    }
}

/**
 * @brief 将无法合并的返回候选发布为结构化诊断，并保留首个与冲突位置。
 * @note 构建失败时清理部分诊断并退回普通编译错误；成功发布后诊断由 compiler state 持有。
 */
static void compiler_report_return_type_not_provable(
        SZrCompilerState *cs,
        SZrFileRange firstReturnRange,
        SZrFileRange conflictingReturnRange) {
    SZrStructuredDiagnostic diagnostic;
    SZrFileRange location;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->hasError) {
        return;
    }

    location = compiler_callable_diagnostic_range(cs, conflictingReturnRange);
    ZrParser_StructuredDiagnostic_Init(&diagnostic);
    if (!ZrParser_DiagnosticBuilder_Build(
                cs->state,
                &diagnostic,
                ZR_STRUCTURED_DIAGNOSTIC_ERROR,
                location,
                "return_type_not_provable",
                "return type not provable",
                "The callable has no declared return type and its return expressions do not establish one exact common type.",
                "Add an explicit return type or make every return expression use a compatible exact type.") ||
        !ZrParser_StructuredDiagnostic_SetNoFixReason(
                &diagnostic,
                ZR_DIAGNOSTIC_NO_FIX_REASON_REQUIRES_USER_DECISION) ||
        !ZrParser_StructuredDiagnostic_AddRelatedInformation(
                cs->state,
                &diagnostic,
                firstReturnRange,
                "First inferred return type originates here") ||
        !ZrParser_StructuredDiagnostic_AddRelatedInformation(
                cs->state,
                &diagnostic,
                conflictingReturnRange,
                "Conflicting or imprecise return type originates here")) {
        ZrParser_StructuredDiagnostic_Free(cs->state, &diagnostic);
        ZrParser_Compiler_Error(cs, "return type not provable", location);
        return;
    }

    ZrParser_Compiler_StructuredError(cs, &diagnostic);
}

/**
 * @brief 合并 callable 的 return 候选；只保留精确公共类型，未知候选降级，冲突精确类型触发诊断。
 * @note firstReturnRange 记录首个候选来源，供后续冲突诊断提供相关位置。
 */
static void compiler_merge_callable_return_type(
        SZrCompilerState *cs,
        const SZrInferredType *candidateType,
        SZrFileRange candidateRange,
        TZrBool *hasReturnType,
        SZrInferredType *accumulatedType,
        SZrFileRange *firstReturnRange) {
    SZrInferredType mergedType;

    if (cs == ZR_NULL || candidateType == ZR_NULL || hasReturnType == ZR_NULL ||
        accumulatedType == ZR_NULL || firstReturnRange == ZR_NULL) {
        return;
    }

    if (!*hasReturnType) {
        ZrParser_InferredType_Copy(cs->state, accumulatedType, candidateType);
        *hasReturnType = ZR_TRUE;
        *firstReturnRange = candidateRange;
        return;
    }

    if (!compiler_callable_return_type_is_exact(accumulatedType) ||
        !compiler_callable_return_type_is_exact(candidateType)) {
        if (compiler_callable_return_type_is_exact(accumulatedType)) {
            ZrParser_InferredType_Free(cs->state, accumulatedType);
            ZrParser_InferredType_Init(
                    cs->state, accumulatedType, ZR_VALUE_TYPE_OBJECT);
        }
        return;
    }

    if (ZrParser_InferredType_Equal(accumulatedType, candidateType)) {
        return;
    }

    ZrParser_InferredType_Init(cs->state, &mergedType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_InferredType_GetCommonType(
                cs->state, &mergedType, accumulatedType, candidateType) &&
        compiler_callable_return_type_is_exact(&mergedType)) {
        ZrParser_InferredType_Free(cs->state, accumulatedType);
        ZrParser_InferredType_Copy(cs->state, accumulatedType, &mergedType);
    } else {
        compiler_report_return_type_not_provable(
                cs, *firstReturnRange, candidateRange);
    }
    ZrParser_InferredType_Free(cs->state, &mergedType);
}

static void compiler_callable_type_ref_init_unknown(
        SZrFunctionTypedTypeRef *typeRef) {
    if (typeRef == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(typeRef, 0, sizeof(*typeRef));
    typeRef->baseType = ZR_VALUE_TYPE_OBJECT;
    typeRef->elementBaseType = ZR_VALUE_TYPE_OBJECT;
}

/**
 * @brief 将完整推断类型投影到 callable 元数据的有限摘要字段。
 * @note 数组元数据只记录首个元素的基础类型与名称；GC 管理的名称引用不由该浅层摘要释放。
 */
static void compiler_callable_type_ref_from_inferred(
        SZrFunctionTypedTypeRef *dest,
        const SZrInferredType *src) {
    compiler_typed_type_ref_from_inferred(dest, src);
}

/**
 * @brief 把 callable 体内解构绑定登记到临时类型环境，避免后续 return 表达式误用外层同名变量。
 * @note 对象简写模式绑定 key；计算 key 与普通属性值不是绑定位置。
 */
static void compiler_register_function_like_pattern_bindings(
        SZrCompilerState *cs,
        SZrAstNode *pattern) {
    SZrAstNodeArray *entries = ZR_NULL;

    if (cs == ZR_NULL || cs->typeEnv == ZR_NULL || pattern == ZR_NULL) {
        return;
    }
    if (pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrInferredType unknownType;

        if (pattern->data.identifier.name == ZR_NULL) {
            return;
        }
        ZrParser_InferredType_Init(cs->state, &unknownType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_TypeEnvironment_RegisterVariableEx(
                cs->state,
                cs->typeEnv,
                pattern->data.identifier.name,
                &unknownType,
                pattern,
                pattern->location);
        ZrParser_InferredType_Free(cs->state, &unknownType);
        return;
    }
    if (pattern->type == ZR_AST_KEY_VALUE_PAIR) {
        if (!pattern->data.keyValuePair.keyIsComputed) {
            compiler_register_function_like_pattern_bindings(
                    cs, pattern->data.keyValuePair.key);
        }
        return;
    }
    if (pattern->type == ZR_AST_DESTRUCTURING_OBJECT) {
        entries = pattern->data.destructuringObject.keys;
    } else if (pattern->type == ZR_AST_DESTRUCTURING_ARRAY) {
        entries = pattern->data.destructuringArray.keys;
    }
    if (entries == ZR_NULL || entries->nodes == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0U; index < entries->count; index++) {
        compiler_register_function_like_pattern_bindings(
                cs, entries->nodes[index]);
    }
}

/** @brief 按显式类型、可推断 initializer、未知类型的顺序登记局部名，供后续 return 表达式解析。 */
static void compiler_register_function_like_local_variable_type(
        SZrCompilerState *cs,
        SZrAstNode *node) {
    SZrVariableDeclaration *declaration;
    SZrInferredType bindingType;
    TZrBool hasBindingType = ZR_FALSE;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL ||
        node == ZR_NULL || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return;
    }

    declaration = &node->data.variableDeclaration;
    if (declaration->pattern == ZR_NULL) {
        return;
    }
    if (compiler_is_destructuring_pattern(declaration->pattern) && declaration->value != ZR_NULL &&
        !compiler_destructures_module(cs, declaration)) {
        (void)compiler_declare_destructured_values(
                cs, compiler_register_function_like_local_variable_type, declaration);
        return;
    }
    if (declaration->pattern->type != ZR_AST_IDENTIFIER_LITERAL ||
        declaration->pattern->data.identifier.name == ZR_NULL) {
        compiler_register_function_like_pattern_bindings(
                cs, declaration->pattern);
        return;
    }

    ZrParser_InferredType_Init(cs->state, &bindingType, ZR_VALUE_TYPE_OBJECT);
    if (declaration->typeInfo != ZR_NULL) {
        hasBindingType = ZrParser_AstTypeToInferredType_Convert(
                cs, declaration->typeInfo, &bindingType);
    } else if (declaration->value != ZR_NULL) {
        hasBindingType = ZrParser_ExpressionType_Infer(
                cs, declaration->value, &bindingType);
    }

    if (cs->hasError) {
        ZrParser_InferredType_Free(cs->state, &bindingType);
        return;
    }

    if (!hasBindingType) {
        ZrParser_InferredType_Free(cs->state, &bindingType);
        ZrParser_InferredType_Init(cs->state, &bindingType, ZR_VALUE_TYPE_OBJECT);
    }

    ZrParser_TypeEnvironment_RegisterVariableEx(
            cs->state,
            cs->typeEnv,
            declaration->pattern->data.identifier.name,
            &bindingType,
            node,
            declaration->pattern->location);
    ZrParser_InferredType_Free(cs->state, &bindingType);
    /* A call of a lambda in this variable has the result type of the lambda, as in the code of the function. */
    if (declaration->typeInfo == ZR_NULL && declaration->value != ZR_NULL) {
        ZrParser_Compiler_RegisterCallableValueBindingWithContext(
                cs, declaration->pattern->data.identifier.name, declaration->value,
                declaration->pattern->data.identifier.syntaxContext);
    }
}

/* Return inference runs outside normal function code generation, so it must
 * provide the same parameter bindings that the real function compiler uses.
 * Keep this environment temporary: inferred metadata must never publish the
 * callable's parameters into the caller's variable table. */
static TZrBool compiler_register_callable_parameter_types(
        SZrCompilerState *cs,
        const SZrAstNode *declaration) {
    const SZrAstNodeArray *params = ZR_NULL;

    if (cs == ZR_NULL || cs->state == ZR_NULL || declaration == ZR_NULL ||
        cs->typeEnv == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (declaration->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            params = declaration->data.functionDeclaration.params;
            break;
        case ZR_AST_CLASS_METHOD:
            params = declaration->data.classMethod.params;
            break;
        case ZR_AST_CLASS_META_FUNCTION:
            params = declaration->data.classMetaFunction.params;
            break;
        case ZR_AST_LAMBDA_EXPRESSION:
            params = declaration->data.lambdaExpression.params;
            break;
        default:
            return ZR_FALSE;
    }

    if (params == ZR_NULL || params->nodes == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrSize index = 0U; index < params->count; index++) {
        SZrAstNode *parameterNode = params->nodes[index];
        SZrParameter *parameter;
        SZrInferredType parameterType;
        SZrSyntaxContext syntaxContext;

        if (parameterNode == ZR_NULL ||
            parameterNode->type != ZR_AST_PARAMETER ||
            parameterNode->data.parameter.name == ZR_NULL ||
            parameterNode->data.parameter.name->name == ZR_NULL) {
            continue;
        }

        parameter = &parameterNode->data.parameter;
        syntaxContext = parameter->name->syntaxContext;
        ZrParser_InferredType_Init(cs->state, &parameterType, ZR_VALUE_TYPE_OBJECT);
        if (parameter->typeInfo != ZR_NULL &&
            !ZrParser_AstTypeToInferredType_Convert(
                    cs, parameter->typeInfo, &parameterType)) {
            ZrParser_InferredType_Free(cs->state, &parameterType);
            return ZR_FALSE;
        }
        if (!ZrParser_TypeEnvironment_RegisterVariableExWithContext(
                    cs->state,
                    cs->typeEnv,
                    parameter->name->name,
                    &parameterType,
                    parameterNode,
                    parameterNode->location,
                    syntaxContext)) {
            ZrParser_InferredType_Free(cs->state, &parameterType);
            return ZR_FALSE;
        }
        ZrParser_InferredType_Free(cs->state, &parameterType);
    }
    return !cs->hasError;
}

static void compiler_collect_function_like_return_type(
        SZrCompilerState *cs,
        SZrAstNode *node,
        TZrBool *hasReturnType,
        SZrInferredType *accumulatedType,
        SZrFileRange *firstReturnRange);

/**
 * @brief 把 union switch case 的 payload 绑定登记到当前（case 专属）类型环境，供 case 体内的 return 表达式解析。
 * @note 复用 compile_switch_statement 的模式解析与 payload 类型登记入口，使推断看到的绑定与实际编译一致，
 *       而不会误用外层同名变量。解析以探测方式进行：case 不是模式或模式本身有错时恢复错误状态并保持静默，
 *       诊断仍由真正的 switch 编译发布。
 */
static void compiler_register_switch_case_pattern_bindings(
        SZrCompilerState *cs,
        SZrAstNode *caseValue,
        SZrString *switchUnionTypeName) {
    SZrString *variantName = ZR_NULL;
    SZrAstNodeArray *bindings = ZR_NULL;
    SZrAstNodeArray *borrowedBindings = ZR_NULL;
    SZrAstNode *variant = ZR_NULL;
    TZrBool resolved;
    TZrBool savedHadRecoverableError;
    TZrBool savedHasFatalError;
    TZrBool savedHasCompileTimeError;
    TZrBool savedSuppressErrorOutput;
    SZrFileRange savedErrorLocation;
    const TZrChar *savedErrorMessage;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->typeEnv == ZR_NULL ||
        caseValue == ZR_NULL || cs->hasError) {
        return;
    }

    savedHadRecoverableError = cs->hadRecoverableError;
    savedHasFatalError = cs->hasFatalError;
    savedHasCompileTimeError = cs->hasCompileTimeError;
    savedSuppressErrorOutput = cs->suppressErrorOutput;
    savedErrorLocation = cs->errorLocation;
    savedErrorMessage = cs->errorMessage;
    cs->suppressErrorOutput = ZR_TRUE;

    if (switchUnionTypeName != ZR_NULL &&
        (caseValue->type == ZR_AST_IDENTIFIER_LITERAL ||
         caseValue->type == ZR_AST_PRIMARY_EXPRESSION)) {
        resolved = try_resolve_union_variant_pattern_for_type(
                cs, caseValue, switchUnionTypeName, &variantName, &bindings, &variant);
    } else {
        resolved = try_resolve_union_variant_pattern_expression(
                cs, caseValue, &variantName, &bindings, &variant);
    }

    if (resolved && !cs->hasError && variantName != ZR_NULL && variant != ZR_NULL &&
        bindings != ZR_NULL && bindings->nodes != ZR_NULL) {
        for (TZrSize index = 0U; index < bindings->count && !cs->hasError; index++) {
            SZrAstNode *bindingNode = bindings->nodes[index];
            SZrInferredType unknownType;

            if (bindingNode == ZR_NULL ||
                bindingNode->type != ZR_AST_IDENTIFIER_LITERAL ||
                bindingNode->data.identifier.name == ZR_NULL) {
                continue;
            }
            /* 先以未知类型遮蔽外层同名变量；字段类型可转换时再细化为声明类型。 */
            ZrParser_InferredType_Init(cs->state, &unknownType, ZR_VALUE_TYPE_OBJECT);
            ZrParser_TypeEnvironment_RegisterVariable(
                    cs->state, cs->typeEnv, bindingNode->data.identifier.name, &unknownType);
            ZrParser_InferredType_Free(cs->state, &unknownType);
            register_union_variant_payload_binding_type(
                    cs,
                    variant,
                    switchUnionTypeName,
                    index,
                    bindingNode->data.identifier.name,
                    bindingNode->data.identifier.isMoveBinding);
        }
    }

    /* 调用形 payload 的绑定数组借用自 AST；对象形 payload 的绑定数组由解析器新建，须在此释放。 */
    if (caseValue->type == ZR_AST_PRIMARY_EXPRESSION &&
        caseValue->data.primaryExpression.members != ZR_NULL &&
        caseValue->data.primaryExpression.members->nodes != ZR_NULL &&
        caseValue->data.primaryExpression.members->count > 0U) {
        SZrAstNodeArray *members = caseValue->data.primaryExpression.members;
        SZrAstNode *payload = members->nodes[members->count - 1U];

        if (payload != ZR_NULL && payload->type == ZR_AST_FUNCTION_CALL) {
            borrowedBindings = payload->data.functionCall.args;
        }
    }
    if (bindings != ZR_NULL && bindings != borrowedBindings) {
        ZrParser_AstNodeArray_Free(cs->state, bindings);
    }

    cs->suppressErrorOutput = savedSuppressErrorOutput;
    if (cs->hasError) {
        ZrParser_Compiler_ClearStructuredError(cs);
        cs->hasError = ZR_FALSE;
        cs->hadRecoverableError = savedHadRecoverableError;
        cs->hasFatalError = savedHasFatalError;
        cs->hasCompileTimeError = savedHasCompileTimeError;
        cs->errorLocation = savedErrorLocation;
        cs->errorMessage = savedErrorMessage;
    }
}

/**
 * @brief 在 case 专属的临时类型环境中登记模式绑定，再收集该 case 块的 return 类型候选。
 * @note 临时环境不关联 semantic context：绑定只为推断提供类型，不发布符号或声明事实；递归返回后恢复并释放。
 */
static void compiler_collect_switch_case_return_type(
        SZrCompilerState *cs,
        SZrAstNode *caseNode,
        SZrString *switchUnionTypeName,
        TZrBool *hasReturnType,
        SZrInferredType *accumulatedType,
        SZrFileRange *firstReturnRange) {
    SZrTypeEnvironment *savedEnv = cs->typeEnv;
    SZrTypeEnvironment *caseEnv;

    if (caseNode->data.switchCase.block == ZR_NULL) {
        return;
    }
    caseEnv = ZrParser_TypeEnvironment_New(cs->state);
    if (caseEnv == ZR_NULL) {
        /* 与块级环境分配失败相同：不在缺少模式绑定的环境里扫描该 case，避免发布误用外层变量的类型。 */
        return;
    }
    caseEnv->parent = savedEnv;
    caseEnv->semanticContext = ZR_NULL;
    cs->typeEnv = caseEnv;

    compiler_register_switch_case_pattern_bindings(
            cs, caseNode->data.switchCase.value, switchUnionTypeName);
    compiler_collect_function_like_return_type(
            cs,
            caseNode->data.switchCase.block,
            hasReturnType,
            accumulatedType,
            firstReturnRange);

    cs->typeEnv = savedEnv;
    ZrParser_TypeEnvironment_Free(cs->state, caseEnv);
}

/**
 * @brief 遍历 callable 体内受支持的控制结构并按词法块收集 return 类型候选。
 * @note 嵌套 callable 不属于当前 callable 的返回集合；块级临时环境在递归返回后恢复并释放。
 */
static void compiler_collect_function_like_return_type(
        SZrCompilerState *cs,
        SZrAstNode *node,
        TZrBool *hasReturnType,
        SZrInferredType *accumulatedType,
        SZrFileRange *firstReturnRange) {
    if (cs == ZR_NULL || node == ZR_NULL || hasReturnType == ZR_NULL ||
        accumulatedType == ZR_NULL || firstReturnRange == ZR_NULL) {
        return;
    }

    switch (node->type) {
        case ZR_AST_BLOCK: {
            SZrBlock *block = &node->data.block;
            SZrTypeEnvironment *savedEnv = cs->typeEnv;
            SZrTypeEnvironment *blockEnv;
            if (block->body == ZR_NULL) {
                return;
            }
            blockEnv = ZrParser_TypeEnvironment_New(cs->state);
            if (blockEnv == ZR_NULL) {
                // TODO: 环境分配失败目前不设置 compiler error，builder 会把未扫描的 body 当作默认 Null。
                // 明确 OOM 查询契约并补失败路径验证。
                return;
            }
            blockEnv->parent = savedEnv;
            blockEnv->semanticContext = cs->semanticContext;
            cs->typeEnv = blockEnv;

            for (TZrSize index = 0U; index < block->body->count; index++) {
                compiler_collect_function_like_return_type(
                        cs,
                        block->body->nodes[index],
                        hasReturnType,
                        accumulatedType,
                        firstReturnRange);
                if (cs->hasError) {
                    break;
                }
            }
            cs->typeEnv = savedEnv;
            ZrParser_TypeEnvironment_Free(cs->state, blockEnv);
            return;
        }

        case ZR_AST_RETURN_STATEMENT: {
            SZrReturnStatement *returnStatement = &node->data.returnStatement;
            SZrInferredType candidateType;

            ZrParser_InferredType_Init(
                    cs->state, &candidateType, ZR_VALUE_TYPE_NULL);
            if (returnStatement->expr != ZR_NULL &&
                !compiler_try_infer_expression_type_soft(
                        cs, returnStatement->expr, &candidateType)) {
                ZrParser_InferredType_Free(cs->state, &candidateType);
                ZrParser_InferredType_Init(
                        cs->state, &candidateType, ZR_VALUE_TYPE_OBJECT);
            }

            compiler_merge_callable_return_type(
                    cs,
                    &candidateType,
                    returnStatement->expr != ZR_NULL
                            ? returnStatement->expr->location
                            : node->location,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            ZrParser_InferredType_Free(cs->state, &candidateType);
            return;
        }

        case ZR_AST_VARIABLE_DECLARATION:
            compiler_register_function_like_local_variable_type(cs, node);
            return;

        case ZR_AST_IF_EXPRESSION: {
            SZrIfExpression *ifExpression = &node->data.ifExpression;
            compiler_collect_function_like_return_type(
                    cs,
                    ifExpression->thenExpr,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            if (cs->hasError) {
                return;
            }
            compiler_collect_function_like_return_type(
                    cs,
                    ifExpression->elseExpr,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            return;
        }

        case ZR_AST_WHILE_LOOP:
            compiler_collect_function_like_return_type(
                    cs,
                    node->data.whileLoop.block,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            return;

        case ZR_AST_FOR_LOOP:
            compiler_collect_function_like_return_type(
                    cs,
                    node->data.forLoop.block,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            return;

        case ZR_AST_FOREACH_LOOP:
            compiler_collect_function_like_return_type(
                    cs,
                    node->data.foreachLoop.block,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            return;

        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT: {
            SZrTryCatchFinallyStatement *tryStatement =
                    &node->data.tryCatchFinallyStatement;
            compiler_collect_function_like_return_type(
                    cs,
                    tryStatement->block,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            if (cs->hasError) {
                return;
            }

            if (tryStatement->catchClauses != ZR_NULL) {
                for (TZrSize index = 0U;
                     index < tryStatement->catchClauses->count;
                     index++) {
                    SZrAstNode *catchNode =
                            tryStatement->catchClauses->nodes[index];
                    if (catchNode == ZR_NULL ||
                        catchNode->type != ZR_AST_CATCH_CLAUSE) {
                        continue;
                    }

                    compiler_collect_function_like_return_type(
                            cs,
                            catchNode->data.catchClause.block,
                            hasReturnType,
                            accumulatedType,
                            firstReturnRange);
                    if (cs->hasError) {
                        return;
                    }
                }
            }

            compiler_collect_function_like_return_type(
                    cs,
                    tryStatement->finallyBlock,
                    hasReturnType,
                    accumulatedType,
                    firstReturnRange);
            return;
        }

        case ZR_AST_FUNCTION_DECLARATION:
        case ZR_AST_LAMBDA_EXPRESSION:
        case ZR_AST_CLASS_DECLARATION:
        case ZR_AST_STRUCT_DECLARATION:
        case ZR_AST_INTERFACE_DECLARATION:
            return;

        case ZR_AST_SWITCH_EXPRESSION: {
            SZrSwitchExpression *switchExpression = &node->data.switchExpression;

            if (switchExpression->cases != ZR_NULL && switchExpression->cases->nodes != ZR_NULL &&
                switchExpression->cases->count > 0U) {
                SZrInferredType subjectType;
                SZrString *switchUnionTypeName = ZR_NULL;

                /* 与 compile_switch_statement 相同：subject 是 union 时，裸变体名的 case 才按模式解析。 */
                ZrParser_InferredType_Init(cs->state, &subjectType, ZR_VALUE_TYPE_OBJECT);
                if (switchExpression->expr != ZR_NULL && !cs->hasError) {
                    if (!compiler_try_infer_expression_type_soft(
                                cs, switchExpression->expr, &subjectType)) {
                        ZrParser_InferredType_Free(cs->state, &subjectType);
                        ZrParser_InferredType_Init(
                                cs->state, &subjectType, ZR_VALUE_TYPE_OBJECT);
                    } else if (subjectType.typeName != ZR_NULL &&
                               try_find_union_declaration_for_type_name(
                                       cs, subjectType.typeName) != ZR_NULL) {
                        switchUnionTypeName = subjectType.typeName;
                    }
                }

                for (TZrSize index = 0U; index < switchExpression->cases->count; index++) {
                    SZrAstNode *caseNode = switchExpression->cases->nodes[index];
                    if (caseNode == ZR_NULL || caseNode->type != ZR_AST_SWITCH_CASE) {
                        continue;
                    }
                    compiler_collect_switch_case_return_type(
                            cs,
                            caseNode,
                            switchUnionTypeName,
                            hasReturnType,
                            accumulatedType,
                            firstReturnRange);
                    if (cs->hasError) {
                        ZrParser_InferredType_Free(cs->state, &subjectType);
                        return;
                    }
                }
                ZrParser_InferredType_Free(cs->state, &subjectType);
            }
            if (switchExpression->defaultCase != ZR_NULL &&
                switchExpression->defaultCase->type == ZR_AST_SWITCH_DEFAULT) {
                compiler_collect_function_like_return_type(
                        cs,
                        switchExpression->defaultCase->data.switchDefault.block,
                        hasReturnType,
                        accumulatedType,
                        firstReturnRange);
            }
            return;
        }

        default:
            return;
    }
}

/**
 * @brief 优先转换声明返回类型，否则收集 body 返回候选并生成 callable 元数据及可选完整推断结果。
 * @note 有效 outType/outHasType 会先重置；临时类型由本函数释放，outInferredType 只在成功建成时写入。
 */
TZrBool compiler_build_callable_return_type_metadata_with_inferred(
        SZrCompilerState *cs,
        SZrType *declaredReturnType,
        SZrAstNode *bodyNode,
        SZrFunctionTypedTypeRef *outType,
        TZrBool *outHasType,
        SZrInferredType *outInferredType) {
    SZrInferredType inferredType;
    TZrBool hasReturnType = ZR_FALSE;
    SZrFileRange firstReturnRange;

    if (outType == ZR_NULL || outHasType == ZR_NULL) {
        return ZR_FALSE;
    }

    *outHasType = ZR_FALSE;
    compiler_callable_type_ref_init_unknown(outType);
    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return ZR_FALSE;
    }

    if (declaredReturnType != ZR_NULL) {
        ZrParser_InferredType_Init(
                cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_AstTypeToInferredType_Convert(
                    cs, declaredReturnType, &inferredType)) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            return ZR_FALSE;
        }
        compiler_callable_type_ref_from_inferred(outType, &inferredType);
        if (outInferredType != ZR_NULL) {
            ZrParser_InferredType_Copy(
                    cs->state, outInferredType, &inferredType);
        }
        ZrParser_InferredType_Free(cs->state, &inferredType);
        *outHasType = ZR_TRUE;
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(
            cs->state, &inferredType, ZR_VALUE_TYPE_NULL);
    ZrCore_Memory_RawSet(&firstReturnRange, 0, sizeof(firstReturnRange));
    if (bodyNode != ZR_NULL) {
        compiler_collect_function_like_return_type(
                cs,
                bodyNode,
                &hasReturnType,
                &inferredType,
                &firstReturnRange);
        if (cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &inferredType);
            // BUG: structured-error 路径返回 true 却不写 outInferredType；如顶层 let alias = bad; 先于含冲突 return 的
            // function bad 声明，别名注册可先分析后方 body，随后在无候选分支释放未初始化的输出。
            return cs->hasStructuredError;
        }
    }

    if (!hasReturnType) {
        // 没有收集到显式 return 时以 Null 表示隐式返回；collector 必须先覆盖 body 的可返回分支。
        ZrParser_InferredType_Free(cs->state, &inferredType);
        ZrParser_InferredType_Init(
                cs->state, &inferredType, ZR_VALUE_TYPE_NULL);
        hasReturnType = ZR_TRUE;
    }

    compiler_callable_type_ref_from_inferred(outType, &inferredType);
    if (outInferredType != ZR_NULL) {
        ZrParser_InferredType_Copy(cs->state, outInferredType, &inferredType);
    }
    *outHasType = hasReturnType;
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return ZR_TRUE;
}

TZrBool compiler_build_callable_return_type_metadata(
        SZrCompilerState *cs,
        SZrType *declaredReturnType,
        SZrAstNode *bodyNode,
        SZrFunctionTypedTypeRef *outType,
        TZrBool *outHasType) {
    return compiler_build_callable_return_type_metadata_with_inferred(
            cs,
            declaredReturnType,
            bodyNode,
            outType,
            outHasType,
            ZR_NULL);
}

/**
 * @brief 查询 callable 的精确返回类型，并仅在成功后替换调用方结果。
 * @pre result 已由 ZrParser_InferredType_Init 初始化。
 * @return 得到精确类型且编译状态无错误时返回 true；失败时结果保持不变。
 * TODO: 将 result 初始化前提同步到公开 compiler.h 声明；仓内唯一直接调用方先初始化，成功路径会先释放该结果。
 */
TZrBool ZrParser_Compiler_InferCallableReturnType(
        SZrCompilerState *cs,
        const SZrAstNode *declaration,
        SZrInferredType *result) {
    SZrFunctionTypedTypeRef metadata;
    SZrInferredType inferredType;
    SZrAstNode *savedCurrentFunctionNode;
    SZrType *declaredReturnType = ZR_NULL;
    SZrAstNode *body = ZR_NULL;
    TZrBool hasType = ZR_FALSE;
    TZrBool built;
    SZrCompilerCallableTypeScope callableTypeScope;

    if (cs == ZR_NULL || cs->state == ZR_NULL || declaration == ZR_NULL ||
        result == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    switch (declaration->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            declaredReturnType =
                    declaration->data.functionDeclaration.returnType;
            body = declaration->data.functionDeclaration.body;
            break;
        case ZR_AST_CLASS_METHOD:
            declaredReturnType = declaration->data.classMethod.returnType;
            body = declaration->data.classMethod.body;
            break;
        case ZR_AST_CLASS_META_FUNCTION:
            declaredReturnType = declaration->data.classMetaFunction.returnType;
            body = declaration->data.classMetaFunction.body;
            break;
        case ZR_AST_LAMBDA_EXPRESSION:
            declaredReturnType = declaration->data.lambdaExpression.returnType;
            body = declaration->data.lambdaExpression.block;
            break;
        default:
            return ZR_FALSE;
    }

    savedCurrentFunctionNode = cs->currentFunctionNode;
    cs->currentFunctionNode = (SZrAstNode *)declaration;
    if (!compiler_callable_type_scope_begin(cs, &callableTypeScope)) {
        cs->currentFunctionNode = savedCurrentFunctionNode;
        return ZR_FALSE;
    }
    if (!compiler_register_callable_parameter_types(cs, declaration)) {
        (void)compiler_callable_type_scope_end(cs, &callableTypeScope);
        cs->currentFunctionNode = savedCurrentFunctionNode;
        return ZR_FALSE;
    }
    ZrParser_InferredType_Init(
            cs->state, &inferredType, ZR_VALUE_TYPE_NULL);
    built = compiler_build_callable_return_type_metadata_with_inferred(
            cs,
            declaredReturnType,
            body,
            &metadata,
            &hasType,
            &inferredType);
    if (!compiler_callable_type_scope_end(cs, &callableTypeScope)) {
        built = ZR_FALSE;
    }
    cs->currentFunctionNode = savedCurrentFunctionNode;

    if (!built || cs->hasError || !hasType ||
        !compiler_callable_return_type_is_exact(&inferredType)) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_FALSE;
    }

    ZrParser_InferredType_Free(cs->state, result);
    ZrParser_InferredType_Copy(cs->state, result, &inferredType);
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return ZR_TRUE;
}
