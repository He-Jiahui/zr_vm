#include "parser_internal.h"

/* 将堆分配的 SZrType 内容移交给 AST；失败时连同内部子树一起销毁。 */
static SZrAstNode *create_type_node_from_type_info(SZrParserState *ps, SZrType *type, SZrFileRange location) {
    SZrAstNode *typeNode;

    if (ps == ZR_NULL || type == ZR_NULL) {
        return ZR_NULL;
    }

    typeNode = create_ast_node(ps, ZR_AST_TYPE, location);
    if (typeNode == ZR_NULL) {
        free_type_info(ps->state, type);
        ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
        return ZR_NULL;
    }

    typeNode->data.type = *type;
    ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
    return typeNode;
}

/* where 子句中的小写所有权词是约束标记，不按普通类型名解析。 */
static TZrBool current_identifier_is_specific_owner_constraint(SZrParserState *ps,
                                                               EZrOwnershipQualifier *qualifier) {
    if (qualifier != ZR_NULL) {
        *qualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    }

    if (ps == ZR_NULL || ps->lexer->t.token != ZR_TK_IDENTIFIER) {
        return ZR_FALSE;
    }

    if (current_identifier_equals(ps, "unique")) {
        if (qualifier != ZR_NULL) {
            *qualifier = ZR_OWNERSHIP_QUALIFIER_UNIQUE;
        }
        return ZR_TRUE;
    }

    if (current_identifier_equals(ps, "shared")) {
        if (qualifier != ZR_NULL) {
            *qualifier = ZR_OWNERSHIP_QUALIFIER_SHARED;
        }
        return ZR_TRUE;
    }

    if (current_identifier_equals(ps, "weak")) {
        if (qualifier != ZR_NULL) {
            *qualifier = ZR_OWNERSHIP_QUALIFIER_WEAK;
        }
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* SZrType 随后由类型 AST 或声明节点接管，初始状态必须可递归释放。 */
static SZrType *allocate_empty_type_info(SZrParserState *ps) {
    SZrType *type;

    if (ps == ZR_NULL || ps->lexer == ZR_NULL ||
        ps->lexer->ownership == ZR_NULL) {
        return ZR_NULL;
    }
    type = (SZrType *)ZrParser_Ownership_Allocate(
            ps->lexer->ownership,
            sizeof(SZrType),
            ZR_MEMORY_NATIVE_TYPE_ARRAY,
            ZR_FALSE);
    if (type == ZR_NULL) {
        ps->hasFatalError = ZR_TRUE;
        report_error(ps, "Type metadata allocation budget exceeded");
        return ZR_NULL;
    }

    type->dimensions = 0;
    type->name = ZR_NULL;
    type->subType = ZR_NULL;
    type->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    type->referenceAccess = ZR_REFERENCE_ACCESS_NONE;
    type->parameterForm = ZR_PARAMETER_SOURCE_VALUE;
    type->isScopedReference = ZR_FALSE;
    type->isReadonlyView = ZR_FALSE;
    type->nullableAnnotation = ZR_FALSE;
    type->isDecoratorPseudoType = ZR_FALSE;
    type->isImplicitBuiltinType = ZR_FALSE;
    type->arrayFixedSize = 0;
    type->arrayMinSize = 0;
    type->arrayMaxSize = 0;
    type->hasArraySizeConstraint = ZR_FALSE;
    type->arraySizeExpression = ZR_NULL;
    return type;
}

/* 仅将内建包装器 Unique/Shared/Weak 标记为所有权类型。 */
static TZrBool try_get_ownership_generic_qualifier(SZrString *name, EZrOwnershipQualifier *qualifier) {
    if (qualifier == ZR_NULL) {
        return ZR_FALSE;
    }

    *qualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    if (name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (zr_string_equals_literal(name, "Unique")) {
        *qualifier = ZR_OWNERSHIP_QUALIFIER_UNIQUE;
        return ZR_TRUE;
    }
    if (zr_string_equals_literal(name, "Shared")) {
        *qualifier = ZR_OWNERSHIP_QUALIFIER_SHARED;
        return ZR_TRUE;
    }
    if (zr_string_equals_literal(name, "Weak")) {
        *qualifier = ZR_OWNERSHIP_QUALIFIER_WEAK;
        return ZR_TRUE;
    }
    return ZR_FALSE;
}

static TZrBool type_identifier_is_implicit_builtin(SZrString *name) {
    if (name == ZR_NULL) {
        return ZR_FALSE;
    }

    return zr_string_equals_literal(name, "Module");
}

static TZrBool type_generic_is_gc_bridge_builtin(SZrString *name) {
    return name != ZR_NULL &&
           (zr_string_equals_literal(name, "Gc") ||
            zr_string_equals_literal(name, "GcBox"));
}

/* TODO: 本地仅由未被调用的 wrap_type_in_task_identifier 使用；
 * 核对显式 Task 返回类型迁移后是否仍需要这条内建载体构造路径。 */
static SZrAstNode *create_task_wrapper_identifier(SZrParserState *ps,
                                                  const TZrChar *name,
                                                  SZrFileRange location) {
    SZrString *value;

    if (ps == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    value = ZrParser_Lexer_CreateString(ps->lexer, name, strlen(name));
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    return create_identifier_node_with_location(ps, value, location);
}

/* 将新标识符挂入类型描述；当前无直接调用，移除前需核对旧 Task 类型兼容入口。 */
static SZrType *wrap_type_in_task_identifier(SZrParserState *ps,
                                             const TZrChar *wrapperName,
                                             SZrFileRange location) {
    SZrType *wrappedType;
    SZrAstNode *nameNode;

    if (ps == ZR_NULL || wrapperName == ZR_NULL) {
        return ZR_NULL;
    }

    nameNode = create_task_wrapper_identifier(ps, wrapperName, location);
    if (nameNode == ZR_NULL) {
        return ZR_NULL;
    }

    wrappedType = allocate_empty_type_info(ps);
    if (wrappedType == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, nameNode);
        return ZR_NULL;
    }

    wrappedType->name = nameNode;
    wrappedType->isImplicitBuiltinType = ZR_TRUE;
    return wrappedType;
}

static TZrBool token_can_start_type_expression(EZrToken token) {
    return token == ZR_TK_IDENTIFIER || token == ZR_TK_TEST || token == ZR_TK_LBRACKET ||
           token == ZR_TK_LPAREN || token == ZR_TK_PERCENT || token == ZR_TK_FN;
}

static TZrBool current_identifier_is(SZrParserState *ps, const TZrChar *value) {
    return ps != ZR_NULL && ps->lexer->t.token == ZR_TK_IDENTIFIER &&
           current_identifier_equals(ps, value);
}

/* 仅在后继 token 可组成类型前缀时把上下文词 scoped 当作引用契约。 */
static TZrBool current_starts_scoped_ref_contract(SZrParserState *ps) {
    EZrToken nextToken;

    if (!current_identifier_is(ps, "scoped")) {
        return ZR_FALSE;
    }
    nextToken = peek_token(ps);
    return nextToken == ZR_TK_REF || token_can_start_type_expression(nextToken);
}

/* 函数类型参数同时允许 name:type 与匿名类型，游标回退用于消除标识符歧义。 */
static SZrAstNode *parse_function_type_parameter(SZrParserState *ps, TZrBool noGeneric) {
    SZrFileRange startLoc;
    EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
    EZrParameterSourcePassingForm sourceForm = ZR_PARAMETER_SOURCE_VALUE;
    SZrFileRange passingFormLocation;
    TZrBool isVariadic = ZR_FALSE;
    TZrBool isConst = ZR_FALSE;
    SZrAstNode *nameNode = ZR_NULL;
    SZrType *typeInfo = ZR_NULL;
    SZrAstNode *defaultValue = ZR_NULL;
    SZrParserCursor cursor;
    SZrAstNode *node;

    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    startLoc = get_current_location(ps);

    if (ps->lexer->t.token == ZR_TK_PARAMS) {
        isVariadic = ZR_TRUE;
        ZrParser_Lexer_Next(ps->lexer);
    }

    if (ps->lexer->t.token == ZR_TK_PERCENT) {
        report_removed_percent_syntax(ps);
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_CONST) {
        isConst = ZR_TRUE;
        ZrParser_Lexer_Next(ps->lexer);
    }

    memset(&passingFormLocation, 0, sizeof(passingFormLocation));

    if (ps->lexer->t.token == ZR_TK_IDENTIFIER && peek_token(ps) == ZR_TK_COLON) {
        nameNode = parse_identifier(ps);
        if (nameNode == ZR_NULL || !consume_token(ps, ZR_TK_COLON)) {
            ZrParser_Ast_Free(ps->state, nameNode);
            return ZR_NULL;
        }
    } else if (ps->lexer->t.token == ZR_TK_IDENTIFIER && !noGeneric) {
        save_parser_cursor(ps, &cursor);
        nameNode = parse_identifier(ps);
        if (nameNode != ZR_NULL && consume_token(ps, ZR_TK_COLON)) {
            /* name:type */
        } else {
            if (nameNode != ZR_NULL) {
                ZrParser_Ast_Free(ps->state, nameNode);
                nameNode = ZR_NULL;
            }
            restore_parser_cursor(ps, &cursor);
        }
    }

    if (ps->lexer->t.token == ZR_TK_IN || ps->lexer->t.token == ZR_TK_OUT ||
        ps->lexer->t.token == ZR_TK_REF || current_starts_scoped_ref_contract(ps)) {
        if (!parse_parameter_source_passing_form(
                    ps, &sourceForm, &passingMode, &passingFormLocation)) {
            if (nameNode != ZR_NULL) {
                ZrParser_Ast_Free(ps->state, nameNode);
            }
            return ZR_NULL;
        }
    }

    typeInfo = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
    if (typeInfo == ZR_NULL) {
        if (nameNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, nameNode);
        }
        return ZR_NULL;
    }

    if (!isVariadic && consume_token(ps, ZR_TK_EQUALS)) {
        defaultValue = parse_expression(ps);
    }

    node = create_ast_node(ps, ZR_AST_PARAMETER, startLoc);
    if (node == ZR_NULL) {
        if (nameNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, nameNode);
        }
        free_owned_type(ps->state, typeInfo);
        if (defaultValue != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, defaultValue);
        }
        return ZR_NULL;
    }

    node->data.parameter.name = nameNode != ZR_NULL ? &nameNode->data.identifier : ZR_NULL;
    node->data.parameter.nameLocation = nameNode != ZR_NULL ? nameNode->location : startLoc;
    node->data.parameter.typeInfo = typeInfo;
    node->data.parameter.defaultValue = defaultValue;
    node->data.parameter.isConst = isConst;
    node->data.parameter.decorators = ZR_NULL;
    node->data.parameter.passingMode = passingMode;
    node->data.parameter.sourcePassingForm = sourceForm;
    if (typeInfo != ZR_NULL) {
        typeInfo->parameterForm = sourceForm;
    }
    node->data.parameter.passingFormLocation = passingFormLocation;
    node->data.parameter.genericKind = ZR_GENERIC_PARAMETER_TYPE;
    node->data.parameter.variance = ZR_GENERIC_VARIANCE_NONE;
    node->data.parameter.genericTypeConstraints = ZR_NULL;
    node->data.parameter.genericRequiresClass = ZR_FALSE;
    node->data.parameter.genericRequiresStruct = ZR_FALSE;
    node->data.parameter.genericRequiresNew = ZR_FALSE;
    node->data.parameter.genericRequiresOwner = ZR_FALSE;
    node->data.parameter.genericRequiredOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    return node;
}

/* 参数节点在成功时由数组接管。 */
static SZrAstNodeArray *parse_function_type_parameter_list(SZrParserState *ps, TZrBool noGeneric) {
    SZrAstNodeArray *params;

    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    params = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (params == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_RPAREN) {
        return params;
    }

    while (ZR_TRUE) {
        SZrAstNode *param = parse_function_type_parameter(ps, noGeneric);
        if (param == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }

        if (!parser_ast_array_add(ps, params, param)) {
            ZrParser_Ast_Free(ps->state, param);
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
        if (!consume_token(ps, ZR_TK_COMMA)) {
            break;
        }
        if (ps->lexer->t.token == ZR_TK_RPAREN) {
            break;
        }
    }

    return params;
}

/* fn(...) -> T 最终包装为 SZrType，签名子节点先由函数类型 AST 接管。 */
static SZrType *parse_function_type(
        SZrParserState *ps,
        TZrBool noGeneric,
        SZrFileRange startLoc) {
    SZrGenericDeclaration *generic = ZR_NULL;
    SZrAstNodeArray *params = ZR_NULL;
    SZrParameter *args = ZR_NULL;
    SZrAstNode *argsNode = ZR_NULL;
    SZrType *returnType = ZR_NULL;
    SZrAstNode *functionTypeNode = ZR_NULL;
    SZrType *type = ZR_NULL;
    SZrFileRange fullLoc;
    SZrFileRange arrowLoc;

    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    if (!noGeneric && ps->lexer->t.token == ZR_TK_LESS_THAN) {
        generic = parse_generic_declaration(ps, ZR_FALSE);
        if (generic == ZR_NULL) {
            return ZR_NULL;
        }
        if (!parse_optional_where_clauses(ps, generic)) {
            free_generic_declaration(ps->state, generic);
            return ZR_NULL;
        }
    }

    expect_token(ps, ZR_TK_LPAREN);
    if (!consume_token(ps, ZR_TK_LPAREN)) {
        free_generic_declaration(ps->state, generic);
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_PARAMS) {
        params = parser_ast_array_new(ps, 0);
        if (params == ZR_NULL) {
            free_generic_declaration(ps->state, generic);
            return ZR_NULL;
        }
        argsNode = parse_function_type_parameter(ps, noGeneric);
        if (argsNode == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            free_generic_declaration(ps->state, generic);
            return ZR_NULL;
        }
        args = &argsNode->data.parameter;
    } else {
        params = parse_function_type_parameter_list(ps, noGeneric);
        if (params == ZR_NULL) {
            free_generic_declaration(ps->state, generic);
            return ZR_NULL;
        }
        if (consume_token(ps, ZR_TK_COMMA) && ps->lexer->t.token == ZR_TK_PARAMS) {
            argsNode = parse_function_type_parameter(ps, noGeneric);
            if (argsNode == ZR_NULL) {
                /* TODO: 前面的参数列表会消费逗号后的 params；需用签名测试确认
                 * 此分支是否可达，以及变参是否被错误收进普通参数数组。 */
                free_ast_node_array_with_elements(ps->state, params);
                free_generic_declaration(ps->state, generic);
                return ZR_NULL;
            }
            args = &argsNode->data.parameter;
        }
    }

    expect_token(ps, ZR_TK_RPAREN);
    if (!consume_token(ps, ZR_TK_RPAREN)) {
        if (argsNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, argsNode);
        }
        if (params != ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
        }
        free_generic_declaration(ps->state, generic);
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_FAT_ARROW) {
        report_removed_legacy_syntax(ps,
                                     "function type fat arrow",
                                     "Write callable types as `fn(...) -> ReturnType`.");
        if (argsNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, argsNode);
        }
        free_ast_node_array_with_elements(ps->state, params);
        free_generic_declaration(ps->state, generic);
        return ZR_NULL;
    }
    if (ps->lexer->t.token != ZR_TK_THIN_ARROW) {
        report_error(ps, "Expected '->' after function type parameter list");
        if (argsNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, argsNode);
        }
        if (params != ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
        }
        free_generic_declaration(ps->state, generic);
        return ZR_NULL;
    }
    arrowLoc = get_current_token_location(ps);
    ZrParser_Lexer_Next(ps->lexer);

    returnType = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
    if (returnType == ZR_NULL) {
        if (argsNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, argsNode);
        }
        if (params != ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
        }
        free_generic_declaration(ps->state, generic);
        return ZR_NULL;
    }

    if (!ZrParser_MergeLocations(ps, startLoc, get_current_location(ps), &fullLoc) ||
        (functionTypeNode = create_ast_node(ps, ZR_AST_FUNCTION_TYPE, fullLoc)) == ZR_NULL) {
        if (argsNode != ZR_NULL) {
            ZrParser_Ast_Free(ps->state, argsNode);
        }
        if (params != ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
        }
        free_generic_declaration(ps->state, generic);
        free_owned_type(ps->state, returnType);
        return ZR_NULL;
    }

    functionTypeNode->data.functionType.generic = generic;
    functionTypeNode->data.functionType.params = params;
    functionTypeNode->data.functionType.args = args;
    functionTypeNode->data.functionType.returnType = returnType;
    functionTypeNode->data.functionType.arrowLocation = arrowLoc;

    type = allocate_empty_type_info(ps);
    if (type == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, functionTypeNode);
        return ZR_NULL;
    }

    type->name = functionTypeNode;
    return type;
}

static TZrBool token_can_start_type_argument(EZrToken token) {
    return token_can_start_type_expression(token);
}

static TZrBool is_generic_argument_terminator(EZrToken token) {
    return token == ZR_TK_COMMA || token == ZR_TK_GREATER_THAN || token == ZR_TK_RIGHT_SHIFT;
}

/* 元组类型元素由数组持有；解析失败时保持已收集元素供上层诊断恢复。 */
static SZrAstNodeArray *parse_type_list(SZrParserState *ps) {
    SZrAstNodeArray *types = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (types == ZR_NULL) {
        return ZR_NULL;
    }

    {
        SZrType *first = parse_type(ps);
        if (first != ZR_NULL) {
            SZrAstNode *firstNode = create_type_node_from_type_info(ps, first, get_current_location(ps));
            if (firstNode != ZR_NULL) {
                if (!parser_ast_array_add(ps, types, firstNode)) {
                    ZrParser_Ast_Free(ps->state, firstNode);
                    free_ast_node_array_with_elements(ps->state, types);
                    return ZR_NULL;
                }
            }
        }
    }

    while (consume_token(ps, ZR_TK_COMMA)) {
        SZrType *type = parse_type(ps);
        if (type != ZR_NULL) {
            SZrAstNode *typeNode = create_type_node_from_type_info(ps, type, get_current_location(ps));
            if (typeNode != ZR_NULL) {
                if (!parser_ast_array_add(ps, types, typeNode)) {
                    ZrParser_Ast_Free(ps->state, typeNode);
                    free_ast_node_array_with_elements(ps->state, types);
                    return ZR_NULL;
                }
            }
        } else {
            break;
        }
    }

    return types;
}

/* 先试类型实参；只有落在分隔符处才确认，否则回退并按加法表达式解析常量实参。 */
static SZrAstNode *parse_generic_argument_node(SZrParserState *ps) {
    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    if (token_can_start_type_argument(ps->lexer->t.token)) {
        SZrParserCursor cursor;
        SZrType *type;

        save_parser_cursor(ps, &cursor);
        type = parse_type(ps);
        if (type != ZR_NULL && is_generic_argument_terminator(ps->lexer->t.token)) {
            return create_type_node_from_type_info(ps, type, get_current_location(ps));
        }

        if (type != ZR_NULL) {
            free_type_info(ps->state, type);
            ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
        }
        restore_parser_cursor(ps, &cursor);
    }

    if (ps->lexer->hasSourceEvidenceError) {
        return ZR_NULL;
    }
    return parse_additive_expression(ps);
}

/* 同时解析嵌套泛型的 >> 拆分和源范围，结果数组由调用者接管。 */
static SZrAstNodeArray *parse_generic_argument_list_with_closing_range(
        SZrParserState *ps,
        SZrFileRange *outClosingRange) {
    SZrAstNodeArray *params;
    SZrFileRange closingRange;
    TZrBool hasClosingRange = ZR_FALSE;

    expect_token(ps, ZR_TK_LESS_THAN);
    ZrParser_Lexer_Next(ps->lexer);

    params = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (params == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_GREATER_THAN) {
        report_error(ps, "Generic argument list cannot be empty");
        free_ast_node_array_with_elements(ps->state, params);
        return ZR_NULL;
    }

    {
        SZrAstNode *first = parse_generic_argument_node(ps);
        if (first == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
        if (!parser_ast_array_add(ps, params, first)) {
            ZrParser_Ast_Free(ps->state, first);
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }

    while (consume_token(ps, ZR_TK_COMMA)) {
        SZrAstNode *param;
        if (ps->lexer->t.token == ZR_TK_GREATER_THAN) {
            break;
        }

        param = parse_generic_argument_node(ps);
        if (param == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
        if (!parser_ast_array_add(ps, params, param)) {
            ZrParser_Ast_Free(ps->state, param);
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }

    if (ps->lexer->t.token == ZR_TK_GREATER_THAN ||
        ps->lexer->t.token == ZR_TK_RIGHT_SHIFT) {
        if (ps->lexer->t.token == ZR_TK_RIGHT_SHIFT) {
            if (!ZrParser_SourceProjection_FirstPunctPieceLocation(ps, &closingRange)) {
                free_ast_node_array_with_elements(ps->state, params);
                return ZR_NULL;
            }
        } else {
            closingRange = get_current_token_location(ps);
            if (ps->lexer->hasSourceEvidenceError) {
                free_ast_node_array_with_elements(ps->state, params);
                return ZR_NULL;
            }
        }
        hasClosingRange = ZR_TRUE;
    }

    if (!consume_type_closing_angle(ps)) {
        expect_token(ps, ZR_TK_GREATER_THAN);
        if (!consume_token(ps, ZR_TK_GREATER_THAN)) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }
    if (outClosingRange != ZR_NULL && hasClosingRange) {
        *outClosingRange = closingRange;
    }

    return params;
}

SZrAstNodeArray *parse_generic_argument_list(SZrParserState *ps) {
    return parse_generic_argument_list_with_closing_range(ps, ZR_NULL);
}

/* Assemble generic ranges and the node after recursive argument parsing returns. */
static SZrAstNode *finish_generic_type_node(SZrParserState *ps,
                                           SZrAstNode *nameNode,
                                           SZrAstNodeArray *params,
                                           const SZrFileRange *startLoc,
                                           const SZrFileRange *closingLoc) {
    SZrFileRange endLoc = get_current_location(ps);
    SZrFileRange genericLoc;
    SZrFileRange wholeRange;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, *startLoc, endLoc, &genericLoc) ||
        !ZrParser_MergeLocations(ps, nameNode->location, *closingLoc, &wholeRange) ||
        (node = create_ast_node(ps, ZR_AST_GENERIC_TYPE, genericLoc)) == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, nameNode);
        free_ast_node_array_with_elements(ps->state, params);
        return ZR_NULL;
    }

    node->data.genericType.name = &nameNode->data.identifier;
    node->data.genericType.params = params;
    node->data.genericType.wholeRange = wholeRange;
    return node;
}

/* 泛型名称及实参数组移交给类型 AST；失败时递归释放未交接的子节点。 */
SZrAstNode *parse_generic_type(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    SZrFileRange closingLoc;
    SZrAstNode *nameNode = parse_identifier(ps);
    if (nameNode == ZR_NULL) {
        return ZR_NULL;
    }

    SZrAstNodeArray *params = parse_generic_argument_list_with_closing_range(
            ps, &closingLoc);
    if (params == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, nameNode);
        return ZR_NULL;
    }

    return finish_generic_type_node(ps, nameNode, params, &startLoc, &closingLoc);
}

// 解析元组类型，元素数组在返回后由类型 AST 持有。

SZrAstNode *parse_tuple_type(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    expect_token(ps, ZR_TK_LBRACKET);
    ZrParser_Lexer_Next(ps->lexer);

    SZrAstNodeArray *elements = parse_type_list(ps);
    if (elements == ZR_NULL) {
        return ZR_NULL;
    }

    expect_token(ps, ZR_TK_RBRACKET);
    ZrParser_Lexer_Next(ps->lexer);

    SZrFileRange endLoc = get_current_location(ps);
    SZrFileRange tupleLoc;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, startLoc, endLoc, &tupleLoc) ||
        (node = create_ast_node(ps, ZR_AST_TUPLE_TYPE, tupleLoc)) == ZR_NULL) {
        /* BUG: 元组节点分配失败时只释放容器，已解析的类型元素泄漏。 */
        free_ast_node_array_with_elements(ps->state, elements);
        return ZR_NULL;
    }

    node->data.tupleType.elements = elements;
    return node;
}

/* 类型前缀与后缀在同一描述中组合；调用方接管返回的 SZrType。 */
/* The member type of `module.Name[]` was parsed with the brackets. They apply to the whole type. */
static void take_array_suffix_of_member_type(SZrType *type) {
    SZrType *member = type->subType;

    if (member == ZR_NULL || member->dimensions == 0) {
        return;
    }
    type->dimensions = member->dimensions;
    type->hasArraySizeConstraint = member->hasArraySizeConstraint;
    type->arrayFixedSize = member->arrayFixedSize;
    type->arrayMinSize = member->arrayMinSize;
    type->arrayMaxSize = member->arrayMaxSize;
    type->arraySizeExpression = member->arraySizeExpression;
    member->dimensions = 0;
    member->hasArraySizeConstraint = ZR_FALSE;
    member->arrayFixedSize = 0;
    member->arrayMinSize = 0;
    member->arrayMaxSize = 0;
    member->arraySizeExpression = ZR_NULL;
}

static SZrType *parse_type_internal(SZrParserState *ps, TZrBool noGeneric) {
    SZrType *type;
    EZrOwnershipQualifier ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;

    if (ps == ZR_NULL || ps->lexer->hasSourceEvidenceError) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_REF ||
        current_starts_scoped_ref_contract(ps)) {
        TZrBool scoped = ZR_FALSE;
        EZrReferenceAccess access = ZR_REFERENCE_ACCESS_WRITABLE;

        if (current_identifier_is(ps, "scoped")) {
            scoped = ZR_TRUE;
            ZrParser_Lexer_Next(ps->lexer);
            if (ps->lexer->t.token != ZR_TK_REF) {
                report_error(ps, "'scoped' must modify a ref or ref readonly type");
                return ZR_NULL;
            }
        }
        ZrParser_Lexer_Next(ps->lexer);
        if (current_identifier_is(ps, "readonly")) {
            access = ZR_REFERENCE_ACCESS_READONLY;
            ZrParser_Lexer_Next(ps->lexer);
        }
        if (ps->lexer->t.token == ZR_TK_REF || current_identifier_is(ps, "scoped")) {
            report_error(ps, "Nested 'ref ref T' types are invalid; reborrow the expression instead");
            return ZR_NULL;
        }
        type = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
        if (type == ZR_NULL) {
            report_error(ps, "Expected target type after 'ref'");
            return ZR_NULL;
        }
        if (type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
            report_error(ps, "Nested reference types are invalid");
            free_owned_type(ps->state, type);
            return ZR_NULL;
        }
        type->referenceAccess = access;
        type->isScopedReference = scoped;
        return type;
    }

    if (current_identifier_is(ps, "readonly")) {
        if (peek_token(ps) == ZR_TK_REF) {
            report_error(ps, "'readonly' must follow 'ref' in a parameter contract");
            return ZR_NULL;
        }
        ZrParser_Lexer_Next(ps->lexer);
        type = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
        if (type == ZR_NULL) {
            report_error(ps, "Expected type after 'readonly'");
            return ZR_NULL;
        }
        if (type->isReadonlyView) {
            report_error(ps, "Duplicate 'readonly' capability view");
            free_owned_type(ps->state, type);
            return ZR_NULL;
        }
        if (type->name != ZR_NULL && type->name->type == ZR_AST_FUNCTION_TYPE) {
            report_error(ps, "'readonly' capability view requires an object or value type");
            free_owned_type(ps->state, type);
            return ZR_NULL;
        }
        type->isReadonlyView = ZR_TRUE;
        return type;
    }

    if (ps->lexer->t.token == ZR_TK_PERCENT) {
        if (!report_removed_percent_syntax(ps)) {
            report_error(ps, "Unexpected '%' at the start of a type annotation");
        }
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_FN) {
        SZrFileRange startLoc = get_current_token_location(ps);
        ZrParser_Lexer_Next(ps->lexer);
        return parse_function_type(ps, noGeneric, startLoc);
    }

    if (ps->lexer->t.token == ZR_TK_LPAREN) {
        ZrParser_Lexer_Next(ps->lexer);
        type = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
        if (type == ZR_NULL) {
            return ZR_NULL;
        }
        expect_token(ps, ZR_TK_RPAREN);
        if (!consume_token(ps, ZR_TK_RPAREN)) {
            free_owned_type(ps->state, type);
            return ZR_NULL;
        }
    } else {
        type = allocate_empty_type_info(ps);
        if (type == ZR_NULL) {
            return ZR_NULL;
        }

        if (ps->lexer->t.token == ZR_TK_IDENTIFIER &&
            (zr_string_equals_literal(ps->lexer->t.seminfo.stringValue, "Borrow") ||
             zr_string_equals_literal(ps->lexer->t.seminfo.stringValue, "Loan")) &&
            peek_token(ps) == ZR_TK_LESS_THAN) {
            report_removed_legacy_syntax(
                    ps,
                    "Borrow<T>/Loan<T> ownership type",
                    "Use `ref readonly T` for a shared reference or `ref T` for a writable reference.");
            ZrCore_Memory_RawFreeWithType(ps->state->global,
                                          type,
                                          sizeof(SZrType),
                                          ZR_MEMORY_NATIVE_TYPE_ARRAY);
            return ZR_NULL;
        }

        if (ps->lexer->t.token == ZR_TK_IDENTIFIER &&
            try_get_ownership_qualifier(ps->lexer->t.seminfo.stringValue, &ownershipQualifier) &&
            peek_token(ps) == ZR_TK_LESS_THAN) {
            report_error(ps, "Legacy lowercase ownership generic syntax is removed; use 'Unique<T>', 'Shared<T>' or 'Weak<T>'");
            ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
            return ZR_NULL;
        }

        if (ps->lexer->t.token == ZR_TK_LBRACKET) {
            SZrAstNode *tupleNode = parse_tuple_type(ps);
            if (tupleNode != ZR_NULL) {
                type->name = tupleNode;
            } else {
                ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
                return ZR_NULL;
            }
        } else if (ps->lexer->t.token == ZR_TK_IDENTIFIER) {
            EZrToken lookahead = peek_token(ps);
            if (!noGeneric && lookahead == ZR_TK_LESS_THAN) {
                SZrAstNode *genericNode = parse_generic_type(ps);
                if (genericNode != ZR_NULL) {
                    type->name = genericNode;
                    if (genericNode->data.genericType.name != ZR_NULL &&
                        try_get_ownership_generic_qualifier(genericNode->data.genericType.name->name,
                                                            &ownershipQualifier)) {
                        type->ownershipQualifier = ownershipQualifier;
                        type->isImplicitBuiltinType = ZR_TRUE;
                    } else if (genericNode->data.genericType.name != ZR_NULL &&
                               type_generic_is_gc_bridge_builtin(
                                       genericNode->data.genericType.name->name)) {
                        type->isImplicitBuiltinType = ZR_TRUE;
                    }
                } else {
                    ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
                    return ZR_NULL;
                }
            } else {
                SZrAstNode *idNode = parse_identifier(ps);
                if (idNode != ZR_NULL) {
                    type->name = idNode;
                    if (type_identifier_is_implicit_builtin(idNode->data.identifier.name)) {
                        type->isImplicitBuiltinType = ZR_TRUE;
                    }
                } else {
                    ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
                    return ZR_NULL;
                }
            }
        } else {
            report_error(ps, "Expected type name");
            ZrCore_Memory_RawFreeWithType(ps->state->global, type, sizeof(SZrType), ZR_MEMORY_NATIVE_TYPE_ARRAY);
            return ZR_NULL;
        }
    }

    /* TODO: 点号后 parse_type 失败会留下空 subType 并返回当前类型；
     * 需核对 hasError 在各声明消费者中是否总能阻止部分类型进入后续阶段。 */
    if (consume_token(ps, ZR_TK_DOT)) {
        type->subType = noGeneric ? parse_type_no_generic(ps) : parse_type(ps);
        take_array_suffix_of_member_type(type);
    }

    while (consume_token(ps, ZR_TK_LBRACKET)) {
        if (consume_token(ps, ZR_TK_RBRACKET)) {
            type->dimensions++;
        } else {
            if (!parse_array_size_constraint(ps, type)) {
                free_owned_type(ps->state, type);
                return ZR_NULL;
            }
            if (!consume_token(ps, ZR_TK_RBRACKET)) {
                report_error(ps, "Expected ] after array size constraint");
                free_owned_type(ps->state, type);
                return ZR_NULL;
            }
            type->dimensions++;
        }
    }

    if (ps->lexer->hasSourceEvidenceError) {
        free_owned_type(ps->state, type);
        return ZR_NULL;
    }
    return type;
}

// 解析类型

static void parse_nullable_suffix(SZrParserState *ps, SZrType *type) {
    if (!type || ps->lexer->t.token != ZR_TK_QUESTIONMARK) return;
    /* A question followed by an expression belongs to the conditional operator. */
    switch (peek_token(ps)) {
        case ZR_TK_COMMA: case ZR_TK_GREATER_THAN: case ZR_TK_RIGHT_SHIFT:
        case ZR_TK_RPAREN: case ZR_TK_RBRACKET: case ZR_TK_SEMICOLON:
        case ZR_TK_EOS: case ZR_TK_EQUALS: case ZR_TK_LBRACE: case ZR_TK_RBRACE:
        case ZR_TK_FAT_ARROW: case ZR_TK_IN:
            consume_token(ps, ZR_TK_QUESTIONMARK);
            type->nullableAnnotation = ZR_TRUE;
            break;
        default: break;
    }
}

SZrType *parse_type(SZrParserState *ps) {
    SZrType *type;
    if (!parser_enter_recursion(ps)) return ZR_NULL;
    type = parse_type_internal(ps, ZR_FALSE);
    parse_nullable_suffix(ps, type);
    --ps->recursionDepth;
    return type;
}

// 解析类型（不解析泛型类型，用于 intermediate 声明的返回类型）

SZrType *parse_type_no_generic(SZrParserState *ps) {
    SZrType *type;
    if (!parser_enter_recursion(ps)) return ZR_NULL;
    type = parse_type_internal(ps, ZR_TRUE);
    parse_nullable_suffix(ps, type);
    --ps->recursionDepth;
    return type;
}

// 解析数组大小约束；先尝试字面量/范围，不匹配时完整恢复词法游标再交给表达式解析。
// 支持语法：
//   [N]      - 固定大小
//   [M..N]   - 范围约束
//   [N..]    - 最小大小

TZrBool parse_array_size_constraint(SZrParserState *ps, SZrType *type) {
    SZrParserCursor savedCursor;

    if (ps == ZR_NULL || type == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(&savedCursor, 0, sizeof(savedCursor));
    save_parser_cursor(ps, &savedCursor);

    if (ps->lexer->t.token == ZR_TK_INTEGER) {
        TZrInt64 firstValue = ps->lexer->t.seminfo.intValue;
        if (firstValue < 0) {
            report_error(ps, "Array size must be non-negative");
            return ZR_FALSE;
        }

        ZrParser_Lexer_Next(ps->lexer);

        if (ps->lexer->t.token == ZR_TK_RBRACKET) {
            type->arrayFixedSize = (TZrSize) firstValue;
            type->arrayMinSize = (TZrSize) firstValue;
            type->arrayMaxSize = (TZrSize) firstValue;
            type->hasArraySizeConstraint = ZR_TRUE;
            type->arraySizeExpression = ZR_NULL;
            return ZR_TRUE;
        }

        if (consume_token(ps, ZR_TK_DOT_DOT)) {
            type->arrayMinSize = (TZrSize) firstValue;
            type->arrayMaxSize = 0;
            type->hasArraySizeConstraint = ZR_TRUE;
            type->arraySizeExpression = ZR_NULL;

            if (ps->lexer->t.token == ZR_TK_INTEGER) {
                TZrInt64 secondValue = ps->lexer->t.seminfo.intValue;
                if (secondValue < 0 || secondValue < firstValue) {
                    report_error(ps, "Invalid array size range: max must be >= min");
                    return ZR_FALSE;
                }
                type->arrayMaxSize = (TZrSize) secondValue;
                ZrParser_Lexer_Next(ps->lexer);
            }
            return ZR_TRUE;
        }
    }

    restore_parser_cursor(ps, &savedCursor);

    type->arrayFixedSize = 0;
    type->arrayMinSize = 0;
    type->arrayMaxSize = 0;
    type->arraySizeExpression = parse_expression(ps);
    if (type->arraySizeExpression == ZR_NULL) {
        report_error(ps, "Expected array size constraint expression");
        return ZR_FALSE;
    }
    type->hasArraySizeConstraint = ZR_TRUE;
    return ZR_TRUE;
}

// 解析泛型声明

/* 泛型参数的名称嵌于参数 AST；const 参数另持有其整数类型描述。 */
static SZrAstNode *parse_generic_parameter(SZrParserState *ps, TZrBool allowVariance) {
    SZrAstNode *nameNode = ZR_NULL;
    SZrAstNode *node;
    SZrFileRange startLoc = get_current_location(ps);
    EZrGenericVariance variance = ZR_GENERIC_VARIANCE_NONE;
    EZrGenericParameterKind kind = ZR_GENERIC_PARAMETER_TYPE;
    SZrType *typeInfo = ZR_NULL;

    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token == ZR_TK_IN || ps->lexer->t.token == ZR_TK_OUT) {
        variance = ps->lexer->t.token == ZR_TK_IN ? ZR_GENERIC_VARIANCE_IN : ZR_GENERIC_VARIANCE_OUT;
        if (!allowVariance) {
            report_error(ps, "Variance is only allowed on interface generic parameters");
        }
        ZrParser_Lexer_Next(ps->lexer);
    }

    if (ps->lexer->t.token == ZR_TK_CONST) {
        kind = ZR_GENERIC_PARAMETER_CONST_INT;
        ZrParser_Lexer_Next(ps->lexer);
    }

    nameNode = parse_identifier(ps);
    if (nameNode == ZR_NULL) {
        return ZR_NULL;
    }

    if (kind == ZR_GENERIC_PARAMETER_CONST_INT) {
        expect_token(ps, ZR_TK_COLON);
        if (!consume_token(ps, ZR_TK_COLON)) {
            ZrParser_Ast_Free(ps->state, nameNode);
            return ZR_NULL;
        }
        typeInfo = parse_type_no_generic(ps);
        if (typeInfo == ZR_NULL) {
            ZrParser_Ast_Free(ps->state, nameNode);
            return ZR_NULL;
        }
    }

    node = create_ast_node(ps, ZR_AST_PARAMETER, startLoc);
    if (node == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, nameNode);
        free_owned_type(ps->state, typeInfo);
        return ZR_NULL;
    }

    node->data.parameter.name = &nameNode->data.identifier;
    node->data.parameter.nameLocation = nameNode->location;
    node->data.parameter.typeInfo = typeInfo;
    node->data.parameter.defaultValue = ZR_NULL;
    node->data.parameter.isConst = ZR_FALSE;
    node->data.parameter.decorators = ZR_NULL;
    node->data.parameter.passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
    node->data.parameter.genericKind = kind;
    node->data.parameter.variance = variance;
    node->data.parameter.genericTypeConstraints = ZR_NULL;
    node->data.parameter.genericRequiresClass = ZR_FALSE;
    node->data.parameter.genericRequiresStruct = ZR_FALSE;
    node->data.parameter.genericRequiresNew = ZR_FALSE;
    node->data.parameter.genericRequiresOwner = ZR_FALSE;
    node->data.parameter.genericRequiredOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    return node;
}

/* where 子句只借用泛型参数指针，不改变泛型声明的所有权。 */
static SZrParameter *find_generic_parameter_by_name(SZrParserState *ps,
                                                    SZrGenericDeclaration *generic,
                                                    SZrString *name) {
    TZrSize index;

    if (ps == ZR_NULL || generic == ZR_NULL || generic->params == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (index = 0; index < generic->params->count; index++) {
        SZrAstNode *node = generic->params->nodes[index];
        if (node == ZR_NULL || node->type != ZR_AST_PARAMETER || node->data.parameter.name == ZR_NULL) {
            continue;
        }

        if (ZrCore_String_Compare(ps->state, node->data.parameter.name->name, name)) {
            return &node->data.parameter;
        }
    }

    return ZR_NULL;
}

static TZrBool ensure_generic_constraint_array(SZrParserState *ps, SZrParameter *parameter) {
    if (parameter == ZR_NULL) {
        return ZR_FALSE;
    }

    if (parameter->genericTypeConstraints == ZR_NULL) {
        parameter->genericTypeConstraints = parser_ast_array_new(ps, 2);
    }

    return parameter->genericTypeConstraints != ZR_NULL;
}

/* where 可重复出现；约束直接附着在 generic 的参数节点，调用方仍负责释放 generic。 */
TZrBool parse_optional_where_clauses(SZrParserState *ps, SZrGenericDeclaration *generic) {
    while (ps != ZR_NULL && ps->lexer->t.token == ZR_TK_IDENTIFIER && current_identifier_equals(ps, "where")) {
        SZrAstNode *nameNode;
        SZrParameter *parameter;

        ZrParser_Lexer_Next(ps->lexer);
        nameNode = parse_identifier(ps);
        if (nameNode == ZR_NULL) {
            return ZR_FALSE;
        }

        parameter = generic != ZR_NULL ? find_generic_parameter_by_name(ps, generic, nameNode->data.identifier.name)
                                       : ZR_NULL;
        if (parameter == ZR_NULL) {
            /* TODO: 未知参数仅设置 hasError 后继续消耗约束并返回成功；
             * 核对各声明入口是否都会拒绝消费这种带错误的部分 AST。 */
            report_error(ps, "Unknown generic parameter in where clause");
        }

        expect_token(ps, ZR_TK_COLON);
        if (!consume_token(ps, ZR_TK_COLON)) {
            ZrParser_Ast_Free(ps->state, nameNode);
            return ZR_FALSE;
        }

        while (ZR_TRUE) {
            if (ps->lexer->t.token == ZR_TK_CLASS) {
                if (parameter != ZR_NULL) {
                    parameter->genericRequiresClass = ZR_TRUE;
                }
                ZrParser_Lexer_Next(ps->lexer);
            } else if (ps->lexer->t.token == ZR_TK_STRUCT) {
                if (parameter != ZR_NULL) {
                    parameter->genericRequiresStruct = ZR_TRUE;
                }
                ZrParser_Lexer_Next(ps->lexer);
            } else if (ps->lexer->t.token == ZR_TK_NEW) {
                if (parameter != ZR_NULL) {
                    parameter->genericRequiresNew = ZR_TRUE;
                }
                ZrParser_Lexer_Next(ps->lexer);
                expect_token(ps, ZR_TK_LPAREN);
                consume_token(ps, ZR_TK_LPAREN);
                expect_token(ps, ZR_TK_RPAREN);
                consume_token(ps, ZR_TK_RPAREN);
            } else if (ps->lexer->t.token == ZR_TK_IDENTIFIER && current_identifier_equals(ps, "owner")) {
                if (parameter != ZR_NULL) {
                    parameter->genericRequiresOwner = ZR_TRUE;
                }
                ZrParser_Lexer_Next(ps->lexer);
            } else if (ps->lexer->t.token == ZR_TK_IDENTIFIER) {
                EZrOwnershipQualifier requiredQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
                if (current_identifier_is_specific_owner_constraint(ps, &requiredQualifier)) {
                    if (parameter != ZR_NULL) {
                        if (parameter->genericRequiredOwnershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE &&
                            parameter->genericRequiredOwnershipQualifier != requiredQualifier) {
                            report_error(ps, "Conflicting ownership constraints in where clause");
                        }
                        parameter->genericRequiresOwner = ZR_TRUE;
                        parameter->genericRequiredOwnershipQualifier = requiredQualifier;
                    }
                    ZrParser_Lexer_Next(ps->lexer);
                } else {
                    SZrType *constraintType = parse_type(ps);
                    SZrAstNode *constraintNode;

                    if (constraintType == ZR_NULL) {
                        ZrParser_Ast_Free(ps->state, nameNode);
                        return ZR_FALSE;
                    }

                    constraintNode = create_type_node_from_type_info(ps, constraintType, get_current_location(ps));
                    if (constraintNode == ZR_NULL) {
                        ZrParser_Ast_Free(ps->state, nameNode);
                        return ZR_FALSE;
                    }

                    if (parameter != ZR_NULL && ensure_generic_constraint_array(ps, parameter) &&
                        parser_ast_array_add(ps, parameter->genericTypeConstraints, constraintNode)) {
                    } else {
                        ZrParser_Ast_Free(ps->state, constraintNode);
                        if (ps->hasFatalError) {
                            ZrParser_Ast_Free(ps->state, nameNode);
                            return ZR_FALSE;
                        }
                    }
                }
            } else {
                SZrType *constraintType = parse_type(ps);
                SZrAstNode *constraintNode;

                if (constraintType == ZR_NULL) {
                    ZrParser_Ast_Free(ps->state, nameNode);
                    return ZR_FALSE;
                }

                constraintNode = create_type_node_from_type_info(ps, constraintType, get_current_location(ps));
                if (constraintNode == ZR_NULL) {
                    ZrParser_Ast_Free(ps->state, nameNode);
                    return ZR_FALSE;
                }

                if (parameter != ZR_NULL && ensure_generic_constraint_array(ps, parameter) &&
                    parser_ast_array_add(ps, parameter->genericTypeConstraints, constraintNode)) {
                } else {
                    ZrParser_Ast_Free(ps->state, constraintNode);
                    if (ps->hasFatalError) {
                        ZrParser_Ast_Free(ps->state, nameNode);
                        return ZR_FALSE;
                    }
                }
            }

            if (!consume_token(ps, ZR_TK_COMMA)) {
                break;
            }
        }

        ZrParser_Ast_Free(ps->state, nameNode);
    }

    return ZR_TRUE;
}

/* 解析 <T,...> 并建立拥有参数 AST 的泛型声明；允许协变标记仅用于接口。 */
SZrGenericDeclaration *parse_generic_declaration(SZrParserState *ps, TZrBool allowVariance) {
    SZrAstNodeArray *params;
    SZrGenericDeclaration *generic;

    expect_token(ps, ZR_TK_LESS_THAN);
    ZrParser_Lexer_Next(ps->lexer);

    params = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (params == ZR_NULL) {
        return ZR_NULL;
    }

    {
        SZrAstNode *first = parse_generic_parameter(ps, allowVariance);
        if (first == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
        if (!parser_ast_array_add(ps, params, first)) {
            ZrParser_Ast_Free(ps->state, first);
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }

    while (consume_token(ps, ZR_TK_COMMA)) {
        SZrAstNode *param;
        if (ps->lexer->t.token == ZR_TK_GREATER_THAN) {
            break;
        }

        param = parse_generic_parameter(ps, allowVariance);
        if (param == ZR_NULL) {
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
        if (!parser_ast_array_add(ps, params, param)) {
            ZrParser_Ast_Free(ps->state, param);
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }

    if (!consume_type_closing_angle(ps)) {
        expect_token(ps, ZR_TK_GREATER_THAN);
        if (!consume_token(ps, ZR_TK_GREATER_THAN)) {
            /* BUG: 缺少泛型闭合符时只释放数组容器，全部参数 AST 泄漏。 */
            free_ast_node_array_with_elements(ps->state, params);
            return ZR_NULL;
        }
    }

    generic = (SZrGenericDeclaration *)ZrParser_Ownership_Allocate(
            ps->lexer->ownership,
            sizeof(SZrGenericDeclaration),
            ZR_MEMORY_NATIVE_TYPE_ARRAY,
            ZR_FALSE);
    if (generic == ZR_NULL) {
        ps->hasFatalError = ZR_TRUE;
        report_error(ps, "Generic declaration allocation budget exceeded");
        free_ast_node_array_with_elements(ps->state, params);
        return ZR_NULL;
    }

    generic->params = params;
    return generic;
}

// 解析元标识符；名称指针嵌入返回节点，析构契约仍需核对。

SZrAstNode *parse_meta_identifier(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    expect_token(ps, ZR_TK_AT);
    ZrParser_Lexer_Next(ps->lexer);

    SZrAstNode *nameNode = parse_identifier(ps);
    if (nameNode == ZR_NULL) {
        return ZR_NULL;
    }

    SZrFileRange endLoc = get_current_location(ps);
    SZrFileRange metaLoc;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, startLoc, endLoc, &metaLoc) ||
        (node = create_ast_node(ps, ZR_AST_META_IDENTIFIER, metaLoc)) == ZR_NULL) {
        /* TODO: 当前无调用入口；若重新接入此解析器，节点分配失败时
         * nameNode 尚无 AST 所有者，需要补充释放。 */
        ZrParser_Ast_Free(ps->state, nameNode);
        return ZR_NULL;
    }

    node->data.metaIdentifier.name = &nameNode->data.identifier;
    /* TODO: 当前无生产调用；parser_ast_free 的 default 分支未回收此 name 节点，
     * 接入该语法前需补 META_IDENTIFIER 析构及覆盖测试。 */
    return node;
}

// 解析装饰器表达式；表达式节点在成功时交给装饰器 AST。

SZrAstNode *parse_decorator_expression(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_token_location(ps);
    SZrFileRange endLoc;
    expect_token(ps, ZR_TK_SHARP);
    ZrParser_Lexer_Next(ps->lexer);

    SZrAstNode *expr = parse_expression(ps);
    if (expr == ZR_NULL) {
        return ZR_NULL;
    }

    expect_token(ps, ZR_TK_SHARP);
    endLoc = get_current_token_location(ps);
    ZrParser_Lexer_Next(ps->lexer);

    SZrFileRange decoratorLoc;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, startLoc, endLoc, &decoratorLoc) ||
        (node = create_ast_node(ps, ZR_AST_DECORATOR_EXPRESSION, decoratorLoc)) == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, expr);
        return ZR_NULL;
    }

    node->data.decoratorExpression.expr = expr;
    return node;
}

// 解析解构对象模式；键值别名由 key/value 两个标识符节点共同承载。

static SZrAstNode *parse_destructuring_object_entry(SZrParserState *ps) {
    SZrAstNode *bindingNode;
    SZrAstNode *fieldNode;
    SZrAstNode *pairNode;
    SZrFileRange startLoc;

    if (ps == ZR_NULL) {
        return ZR_NULL;
    }

    startLoc = get_current_location(ps);
    bindingNode = parse_identifier(ps);
    if (bindingNode == ZR_NULL) {
        return ZR_NULL;
    }

    if (!consume_token(ps, ZR_TK_COLON)) {
        return bindingNode;
    }

    fieldNode = parse_identifier(ps);
    if (fieldNode == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, bindingNode);
        return ZR_NULL;
    }

    SZrFileRange pairLocation;
    if (!ZrParser_MergeLocations(ps, startLoc, fieldNode->location, &pairLocation) ||
        (pairNode = create_ast_node(ps, ZR_AST_KEY_VALUE_PAIR, pairLocation)) == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, bindingNode);
        ZrParser_Ast_Free(ps->state, fieldNode);
        return ZR_NULL;
    }

    pairNode->data.keyValuePair.key = bindingNode;
    pairNode->data.keyValuePair.value = fieldNode;
    pairNode->data.keyValuePair.keyIsComputed = ZR_FALSE;
    return pairNode;
}

/* 变量声明和循环绑定入口都接收此模式，数组子树由返回 AST 接管。 */
SZrAstNode *parse_destructuring_object(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    expect_token(ps, ZR_TK_LBRACE);
    ZrParser_Lexer_Next(ps->lexer);

    SZrAstNodeArray *keys = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (keys == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token != ZR_TK_RBRACE) {
        SZrAstNode *first = parse_destructuring_object_entry(ps);
        if (first != ZR_NULL) {
            if (!parser_ast_array_add(ps, keys, first)) {
                ZrParser_Ast_Free(ps->state, first);
                free_ast_node_array_with_elements(ps->state, keys);
                return ZR_NULL;
            }
        } else {
            free_ast_node_array_with_elements(ps->state, keys);
            return ZR_NULL;
        }

        while (consume_token(ps, ZR_TK_COMMA)) {
            if (ps->lexer->t.token == ZR_TK_RBRACE) {
                break;
            }
            SZrAstNode *key = parse_destructuring_object_entry(ps);
            if (key != ZR_NULL) {
                if (!parser_ast_array_add(ps, keys, key)) {
                    ZrParser_Ast_Free(ps->state, key);
                    free_ast_node_array_with_elements(ps->state, keys);
                    return ZR_NULL;
                }
            } else {
                free_ast_node_array_with_elements(ps->state, keys);
                return ZR_NULL;
            }
        }
    }

    expect_token(ps, ZR_TK_RBRACE);
    ZrParser_Lexer_Next(ps->lexer);

    SZrFileRange endLoc = get_current_location(ps);
    SZrFileRange destructuringLoc;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, startLoc, endLoc, &destructuringLoc) ||
        (node = create_ast_node(ps, ZR_AST_DESTRUCTURING_OBJECT, destructuringLoc)) == ZR_NULL) {
        free_ast_node_array_with_elements(ps->state, keys);
        return ZR_NULL;
    }

    node->data.destructuringObject.keys = keys;
    return node;
}

// 解析解构数组模式；标识符列表由返回 AST 接管。

SZrAstNode *parse_destructuring_array(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    expect_token(ps, ZR_TK_LBRACKET);
    ZrParser_Lexer_Next(ps->lexer);

    SZrAstNodeArray *keys = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (keys == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token != ZR_TK_RBRACKET) {
        SZrAstNode *first = parse_identifier(ps);
        if (first != ZR_NULL) {
            if (!parser_ast_array_add(ps, keys, first)) {
                ZrParser_Ast_Free(ps->state, first);
                free_ast_node_array_with_elements(ps->state, keys);
                return ZR_NULL;
            }
        }

        while (consume_token(ps, ZR_TK_COMMA)) {
            if (ps->lexer->t.token == ZR_TK_RBRACKET) {
                break;
            }
            SZrAstNode *key = parse_identifier(ps);
            if (key != ZR_NULL) {
                if (!parser_ast_array_add(ps, keys, key)) {
                    ZrParser_Ast_Free(ps->state, key);
                    free_ast_node_array_with_elements(ps->state, keys);
                    return ZR_NULL;
                }
            } else {
                break;
            }
        }
    }

    expect_token(ps, ZR_TK_RBRACKET);
    ZrParser_Lexer_Next(ps->lexer);

    SZrFileRange endLoc = get_current_location(ps);
    SZrFileRange destructuringLoc;

    SZrAstNode *node;
    if (!ZrParser_MergeLocations(ps, startLoc, endLoc, &destructuringLoc) ||
        (node = create_ast_node(ps, ZR_AST_DESTRUCTURING_ARRAY, destructuringLoc)) == ZR_NULL) {
        /* BUG: 节点分配失败只释放数组容器，已解析键名节点泄漏。 */
        free_ast_node_array_with_elements(ps->state, keys);
        return ZR_NULL;
    }

    node->data.destructuringArray.keys = keys;
    return node;
}

// 解析访问修饰符；未出现显式修饰符时保持 private 且不前进游标。

EZrAccessModifier parse_access_modifier(SZrParserState *ps) {
    EZrToken token = ps->lexer->t.token;
    if (token == ZR_TK_PUB) {
        ZrParser_Lexer_Next(ps->lexer);
        return ZR_ACCESS_PUBLIC;
    } else if (token == ZR_TK_PRI) {
        ZrParser_Lexer_Next(ps->lexer);
        return ZR_ACCESS_PRIVATE;
    } else if (token == ZR_TK_PRO) {
        ZrParser_Lexer_Next(ps->lexer);
        return ZR_ACCESS_PROTECTED;
    }
    return ZR_ACCESS_PRIVATE; // 默认 private
}

// 解析参数；名称、类型、默认值与装饰器在成功后统一归参数 AST 所有。

SZrAstNode *parse_parameter(SZrParserState *ps) {
    SZrFileRange startLoc = get_current_location(ps);
    SZrAstNodeArray *decorators = parse_leading_decorators(ps);
    EZrParameterPassingMode passingMode = ZR_PARAMETER_PASSING_MODE_VALUE;
    EZrParameterSourcePassingForm sourceForm = ZR_PARAMETER_SOURCE_VALUE;
    SZrFileRange passingFormLocation;

    memset(&passingFormLocation, 0, sizeof(passingFormLocation));

    // 检查是否是可变参数 (...name: type)
    TZrBool isVariadic = ZR_FALSE;
    if (ps->lexer->t.token == ZR_TK_PARAMS) {
        isVariadic = ZR_TRUE;
        ZrParser_Lexer_Next(ps->lexer);
    }

    if (ps->lexer->t.token == ZR_TK_PERCENT) {
        report_removed_percent_syntax(ps);
        free_ast_node_array_with_elements(ps->state, decorators);
        return ZR_NULL;
    }

    // 解析 const 关键字（可选）
    TZrBool isConst = ZR_FALSE;
    if (ps->lexer->t.token == ZR_TK_CONST) {
        isConst = ZR_TRUE;
        ZrParser_Lexer_Next(ps->lexer);
    }

    SZrAstNode *nameNode = parse_identifier(ps);
    if (nameNode == ZR_NULL) {
        free_ast_node_array_with_elements(ps->state, decorators);
        return ZR_NULL;
    }

    SZrIdentifier *name = &nameNode->data.identifier;

    // 可选类型注解
    SZrType *typeInfo = ZR_NULL;
    if (consume_token(ps, ZR_TK_COLON)) {
        if (ps->lexer->t.token == ZR_TK_IN || ps->lexer->t.token == ZR_TK_OUT ||
            ps->lexer->t.token == ZR_TK_REF || current_starts_scoped_ref_contract(ps)) {
            if (!parse_parameter_source_passing_form(
                        ps, &sourceForm, &passingMode, &passingFormLocation)) {
                ZrParser_Ast_Free(ps->state, nameNode);
                free_ast_node_array_with_elements(ps->state, decorators);
                return ZR_NULL;
            }
        }
        typeInfo = parse_type(ps);
        // 如果类型解析失败，仍然创建参数节点（typeInfo 为 NULL）
        // 这样可以进行错误恢复
    }

    // A rest binding is one by-value, unsized array at the end of the list.
    SZrAstNode *defaultValue = ZR_NULL;
    if (isVariadic) {
        const SZrType *arrayType = typeInfo;
        while (arrayType != ZR_NULL && arrayType->dimensions == 0) {
            arrayType = arrayType->subType;
        }
        if (arrayType == ZR_NULL) {
            report_error(ps, "Variadic parameter must have an array type (T[])");
        } else if (arrayType->hasArraySizeConstraint) {
            report_error(ps, "Variadic parameter requires an unsized array type (T[])");
        }
        if (sourceForm != ZR_PARAMETER_SOURCE_VALUE ||
            (typeInfo != ZR_NULL &&
             (typeInfo->referenceAccess != ZR_REFERENCE_ACCESS_NONE || typeInfo->isScopedReference))) {
            report_error(ps, "Variadic parameter must be passed by value");
        }
        if (consume_token(ps, ZR_TK_EQUALS)) {
            report_error(ps, "Variadic parameter cannot have a default value");
            ZrParser_Ast_Free(ps->state, parse_expression(ps));
        }
        if (ps->lexer->t.token == ZR_TK_COMMA) {
            if (peek_token(ps) == ZR_TK_RPAREN) {
                consume_token(ps, ZR_TK_COMMA);
            } else {
                report_error(ps, "Variadic parameter must be last");
            }
        }
    } else if (consume_token(ps, ZR_TK_EQUALS)) {
        defaultValue = parse_expression(ps);
        if (passingMode == ZR_PARAMETER_PASSING_MODE_OUT) {
            report_error(ps, "out parameter cannot have a default value");
        }
    }

    SZrAstNode *node = create_ast_node(ps, ZR_AST_PARAMETER, startLoc);
    if (node == ZR_NULL) {
        ZrParser_Ast_Free(ps->state, nameNode);
        ZrParser_Ast_Free(ps->state, defaultValue);
        free_owned_type(ps->state, typeInfo);
        free_ast_node_array_with_elements(ps->state, decorators);
        return ZR_NULL;
    }

    node->data.parameter.name = name;
    node->data.parameter.nameLocation = nameNode->location;
    node->data.parameter.typeInfo = typeInfo;
    node->data.parameter.defaultValue = defaultValue;
    node->data.parameter.isConst = isConst;
    node->data.parameter.decorators = decorators;
    node->data.parameter.passingMode = passingMode;
    node->data.parameter.sourcePassingForm = sourceForm;
    if (typeInfo != ZR_NULL) {
        typeInfo->parameterForm = sourceForm;
    }
    node->data.parameter.passingFormLocation = passingFormLocation;
    node->data.parameter.genericKind = ZR_GENERIC_PARAMETER_TYPE;
    node->data.parameter.variance = ZR_GENERIC_VARIANCE_NONE;
    node->data.parameter.genericTypeConstraints = ZR_NULL;
    node->data.parameter.genericRequiresClass = ZR_FALSE;
    node->data.parameter.genericRequiresStruct = ZR_FALSE;
    node->data.parameter.genericRequiresNew = ZR_FALSE;
    node->data.parameter.genericRequiresOwner = ZR_FALSE;
    node->data.parameter.genericRequiredOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    return node;
}

// 解析参数列表；用于函数、方法和 extern 签名，返回数组由调用者接管。

SZrAstNodeArray *parse_parameter_list(SZrParserState *ps) {
    SZrAstNodeArray *params = parser_ast_array_new(ps, ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (params == ZR_NULL) {
        return ZR_NULL;
    }

    if (ps->lexer->t.token != ZR_TK_RPAREN && ps->lexer->t.token != ZR_TK_PARAMS) {
        SZrAstNode *first = parse_parameter(ps);
        if (first != ZR_NULL) {
            if (!parser_ast_array_add(ps, params, first)) {
                ZrParser_Ast_Free(ps->state, first);
                free_ast_node_array_with_elements(ps->state, params);
                return ZR_NULL;
            }
        }
        /* TODO: 首参数失败仍返回空列表；核查 hasError 是否阻止各签名调用方
         * 将失效签名作为无参声明交给后续阶段。 */

        while (ps->lexer->t.token == ZR_TK_COMMA &&
               peek_token(ps) != ZR_TK_PARAMS && consume_token(ps, ZR_TK_COMMA)) {
            if (ps->lexer->t.token == ZR_TK_RPAREN) {
                break;
            }
            SZrAstNode *param = parse_parameter(ps);
            if (param != ZR_NULL) {
                if (!parser_ast_array_add(ps, params, param)) {
                    ZrParser_Ast_Free(ps->state, param);
                    free_ast_node_array_with_elements(ps->state, params);
                    return ZR_NULL;
                }
            } else {
                break;
            }
        }
    }

    return params;
}

// ==================== 声明解析 ====================

// 解析模块声明
