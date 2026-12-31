//
// Created by Auto on 2025/01/XX.
//

#include "compiler/compiler_module_values.h"
#include "compiler/expression/compile_expression_internal.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_parser/semantic_source_metadata.h"

static TZrBool compile_identifier_note_result_slot_type(SZrCompilerState *cs,
                                                        SZrAstNode *node,
                                                        TZrUInt32 destinationSlot) {
    SZrInferredType inferredType;
    SZrString *typeName = ZR_NULL;
    TZrBool isTypeReference = ZR_FALSE;
    TZrBool success;

    if (cs == ZR_NULL || node == ZR_NULL || destinationSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_TRUE;
    }
    /* A variable that holds a type, as in `let { P } = import("lib")`, is not a value of that type. */
    resolve_expression_root_type(cs, node, &typeName, &isTypeReference);
    if (isTypeReference) {
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    success = ZrParser_ExpressionType_Infer(cs, node, &inferredType);
    if (success) {
        success = compiler_register_stack_slot_type_hint(cs, destinationSlot, &inferredType);
    } else {
        success = ZR_TRUE;
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return success;
}

static const TZrChar *compile_identifier_builtin_explicit_source(const TZrChar *identifierText) {
    if (identifierText == ZR_NULL) {
        return ZR_NULL;
    }

    if (strcmp(identifierText, "Iterable") == 0) {
        return "zr.iteration.Iterable";
    }
    if (strcmp(identifierText, "Enumerator") == 0) {
        return "zr.iteration.Enumerator";
    }
    if (strcmp(identifierText, "Iterator") == 0) {
        return "zr.iteration.Iterator";
    }
    if (strcmp(identifierText, "IArrayLike") == 0 || strcmp(identifierText, "ArrayLike") == 0) {
        return "zr.builtin.IArrayLike";
    }
    if (strcmp(identifierText, "IEquatable") == 0 || strcmp(identifierText, "Equatable") == 0) {
        return "zr.builtin.IEquatable";
    }
    if (strcmp(identifierText, "IHashable") == 0 || strcmp(identifierText, "Hashable") == 0) {
        return "zr.builtin.IHashable";
    }
    if (strcmp(identifierText, "IComparable") == 0 || strcmp(identifierText, "Comparable") == 0) {
        return "zr.builtin.IComparable";
    }
    if (strcmp(identifierText, "IComparer") == 0) {
        return "zr.builtin.IComparer";
    }
    if (strcmp(identifierText, "zr.system.reflect.Type") == 0 ||
        strcmp(identifierText, "zr.system.reflect.CallableType") == 0 ||
        strcmp(identifierText, "TypeInfo") == 0) {
        return "zr.builtin.TypeInfo";
    }
    if (strcmp(identifierText, "Object") == 0) {
        return "zr.builtin.Object";
    }
    if (strcmp(identifierText, "Module") == 0) {
        return "zr.builtin.Module";
    }
    if (strcmp(identifierText, "Integer") == 0) {
        return "zr.builtin.Integer";
    }
    if (strcmp(identifierText, "Float") == 0) {
        return "zr.builtin.Float";
    }
    if (strcmp(identifierText, "Double") == 0) {
        return "zr.builtin.Double";
    }
    if (strcmp(identifierText, "String") == 0) {
        return "zr.builtin.String";
    }
    if (strcmp(identifierText, "Bool") == 0) {
        return "zr.builtin.Bool";
    }
    if (strcmp(identifierText, "Byte") == 0) {
        return "zr.builtin.Byte";
    }
    if (strcmp(identifierText, "Char") == 0) {
        return "zr.builtin.Char";
    }
    if (strcmp(identifierText, "UInt64") == 0) {
        return "zr.builtin.UInt64";
    }

    return ZR_NULL;
}

static TZrNativeString compile_identifier_name_text(SZrString *name) {
    if (name == ZR_NULL) {
        return ZR_NULL;
    }

    if (name->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(name);
    }

    return ZrCore_String_GetNativeString(name);
}

static SZrString *compile_identifier_build_module_member_source(SZrCompilerState *cs,
                                                                SZrString *moduleName,
                                                                SZrString *memberName) {
    TZrNativeString moduleText;
    TZrNativeString memberText;
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrInt32 written;

    if (cs == ZR_NULL || moduleName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    moduleText = compile_identifier_name_text(moduleName);
    memberText = compile_identifier_name_text(memberName);
    if (moduleText == ZR_NULL || memberText == ZR_NULL) {
        return ZR_NULL;
    }

    written = snprintf(buffer, sizeof(buffer), "%s.%s", moduleText, memberText);
    if (written <= 0 || (TZrSize)written >= sizeof(buffer)) {
        return ZR_NULL;
    }

    return ZrCore_String_Create(cs->state, buffer, (TZrSize)written);
}

static SZrString *compile_identifier_find_hidden_explicit_source(SZrCompilerState *cs, SZrString *name) {
    const TZrChar *builtinSource;

    if (cs == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    builtinSource = compile_identifier_builtin_explicit_source(compile_identifier_name_text(name));
    if (builtinSource != ZR_NULL) {
        return ZrCore_String_Create(cs->state, (TZrNativeString)builtinSource, strlen(builtinSource));
    }

    for (TZrSize index = 0; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *prototype =
                (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
        if (prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
            continue;
        }

        for (TZrSize memberIndex = 0; memberIndex < prototype->members.length; memberIndex++) {
            SZrTypeMemberInfo *memberInfo =
                    (SZrTypeMemberInfo *)ZrCore_Array_Get(&prototype->members, memberIndex);
            if (memberInfo == ZR_NULL || memberInfo->name == ZR_NULL ||
                !ZrCore_String_Equal(memberInfo->name, name)) {
                continue;
            }

            return compile_identifier_build_module_member_source(cs, prototype->name, memberInfo->name);
        }
    }

    return ZR_NULL;
}

static void compile_identifier_report_hidden_name(SZrCompilerState *cs,
                                                  SZrString *name,
                                                  SZrString *explicitSource,
                                                  SZrFileRange location) {
    TZrNativeString nameText;
    TZrNativeString sourceText;
    TZrChar errorBuffer[ZR_PARSER_ERROR_BUFFER_LENGTH];

    if (cs == ZR_NULL || name == ZR_NULL || explicitSource == ZR_NULL) {
        return;
    }

    nameText = compile_identifier_name_text(name);
    sourceText = compile_identifier_name_text(explicitSource);
    if (nameText == ZR_NULL || sourceText == ZR_NULL) {
        return;
    }

    snprintf(errorBuffer,
             sizeof(errorBuffer),
             "Identifier '%s' is not implicitly visible; use '%s' via explicit import or module qualifier",
             nameText,
             sourceText);
    ZrParser_Compiler_Error(cs, errorBuffer, location);
}

/* A single insertion, deletion, substitution or adjacent transposition. Avoid
 * ambiguous guesses and quadratic allocation in error recovery. */
TZrBool compiler_names_one_edit_apart(const char *a, const char *b) {
    size_t an=strlen(a), bn=strlen(b);
    if (an<2 || bn<2 || an>128 || bn>128 || an>bn+1 || bn>an+1) return ZR_FALSE;
    while (*a && *a==*b) {++a; ++b;}
    if (an!=bn) return an>bn ? !strcmp(a+1,b) : !strcmp(a,b+1);
    if (!*a) return ZR_FALSE;
    return !strcmp(a+1,b+1) || (a[1] && a[0]==b[1] && a[1]==b[0] && !strcmp(a+2,b+2));
}

static void compile_identifier_report_unresolved_name(SZrCompilerState *cs,
                                                      SZrString *name,
                                                      SZrFileRange location) {
    TZrNativeString nameText;
    TZrChar errorBuffer[ZR_PARSER_ERROR_BUFFER_LENGTH];

    if (cs == ZR_NULL || name == ZR_NULL) {
        return;
    }

    nameText = compile_identifier_name_text(name);
    if (nameText == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Identifier not found in current scope", location);
        return;
    }

    const char *candidate = NULL;
    for (TZrSize i=cs->localVars.length;i>0;--i) {
        const SZrFunctionLocalVariable *var=ZrCore_Array_Get(&cs->localVars,i-1);
        if (!var || !var->name) continue;
        const char *other=compile_identifier_name_text(var->name);
        if (!other || !compiler_names_one_edit_apart(nameText,other)) continue;
        if (candidate && strcmp(candidate,other)) { candidate=NULL; break; }
        candidate=other;
    }
    if (candidate) {
        snprintf(errorBuffer,sizeof(errorBuffer),"Identifier '%s' not found in current scope\nhelp: did you mean '%s'?",nameText,candidate);
        ZrParser_Compiler_Error(cs,errorBuffer,location); return;
    }
    snprintf(errorBuffer,
             sizeof(errorBuffer),
             "Identifier '%s' not found in current scope; only 'zr' is implicitly global",
             nameText);
    ZrParser_Compiler_Error(cs, errorBuffer, location);
}

static TZrUInt32 compile_template_segment_into_string_slot(SZrCompilerState *cs,
                                                         SZrAstNode *segmentNode,
                                                         TZrUInt32 targetSlot) {
    SZrInferredType inferredType;
    TZrBool hasInferredType = ZR_FALSE;

    if (cs == ZR_NULL || segmentNode == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (segmentNode->type == ZR_AST_STRING_LITERAL) {
        SZrString *value = segmentNode->data.stringLiteral.value;
        if (value == ZR_NULL) {
            value = ZrCore_String_Create(cs->state, "", 0);
            if (value == ZR_NULL) {
                ZrParser_Compiler_Error(cs,
                                "Failed to allocate empty template string segment",
                                segmentNode->location);
                return ZR_PARSER_SLOT_NONE;
            }
        }

        if (emit_string_constant(cs, value) == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_top_result_to_slot(cs, targetSlot);
    }

    if (segmentNode->type != ZR_AST_INTERPOLATED_SEGMENT) {
        ZrParser_Compiler_Error(cs, "Unexpected template string segment", segmentNode->location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (segmentNode->data.interpolatedSegment.expression == ZR_NULL) {
        SZrString *emptyString = ZrCore_String_Create(cs->state, "", 0);
        if (emptyString == ZR_NULL || emit_string_constant(cs, emptyString) == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to allocate empty template string segment", segmentNode->location);
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_top_result_to_slot(cs, targetSlot);
    }

    if (compile_expression_into_slot(cs,
                                     segmentNode->data.interpolatedSegment.expression,
                                     targetSlot) == ZR_PARSER_SLOT_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    hasInferredType = ZrParser_ExpressionType_Infer(cs,
                                            segmentNode->data.interpolatedSegment.expression,
                                            &inferredType);
    if (!hasInferredType || inferredType.baseType != ZR_VALUE_TYPE_STRING) {
        emit_type_conversion(cs, targetSlot, targetSlot, ZR_INSTRUCTION_ENUM(TO_STRING));
    }
    if (hasInferredType) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
    }

    collapse_stack_to_slot(cs, targetSlot);
    return targetSlot;
}

void compile_template_string_literal(SZrCompilerState *cs, SZrAstNode *node) {
    SZrAstNodeArray *segments;
    TZrUInt32 resultSlot;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_TEMPLATE_STRING_LITERAL) {
        ZrParser_Compiler_Error(cs, "Expected template string literal", node->location);
        return;
    }

    segments = node->data.templateStringLiteral.segments;
    if (segments == ZR_NULL || segments->count == 0) {
        SZrString *emptyString = ZrCore_String_Create(cs->state, "", 0);
        if (emptyString == ZR_NULL || emit_string_constant(cs, emptyString) == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to allocate empty template string", node->location);
        }
        return;
    }

    ZrParser_SemanticMetadata_RecordTemplateSegments(cs->semanticContext, node);

    resultSlot = allocate_stack_slot(cs);
    if (compile_template_segment_into_string_slot(cs, segments->nodes[0], resultSlot) == ZR_PARSER_SLOT_NONE) {
        return;
    }

    for (TZrSize i = 1; i < segments->count; i++) {
        TZrUInt32 nextSlot = allocate_stack_slot(cs);
        TZrInstruction addInst;

        if (compile_template_segment_into_string_slot(cs, segments->nodes[i], nextSlot) == ZR_PARSER_SLOT_NONE) {
            return;
        }

        addInst = create_instruction_2(ZR_INSTRUCTION_ENUM(ADD_STRING),
                                       (TZrUInt16)resultSlot,
                                       (TZrUInt16)resultSlot,
                                       (TZrUInt16)nextSlot);
        emit_instruction(cs, addInst);
        collapse_stack_to_slot(cs, resultSlot);
    }
}

// 编译字面量
void compile_literal(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    SZrTypeValue constantValue;
    ZrCore_Value_ResetAsNull(&constantValue);
    TZrUInt32 constantIndex;
    TZrUInt32 destSlot = allocate_stack_slot(cs);
    TZrBool hasConstant = ZR_TRUE;
    
    switch (node->type) {
        case ZR_AST_BOOLEAN_LITERAL: {
            TZrBool value = node->data.booleanLiteral.value;
            ZrCore_Value_InitAsInt(cs->state, &constantValue, value ? 1 : 0);
            constantValue.type = ZR_VALUE_TYPE_BOOL;
            break;
        }
        
        case ZR_AST_INTEGER_LITERAL: {
            TZrInt64 value = node->data.integerLiteral.value;
            ZrCore_Value_InitAsInt(cs->state, &constantValue, value);
            break;
        }
        
        case ZR_AST_FLOAT_LITERAL: {
            TZrDouble value = node->data.floatLiteral.value;
            ZrCore_Value_InitAsFloat(cs->state, &constantValue, value);
            break;
        }
        
        case ZR_AST_STRING_LITERAL: {
            SZrString *value = node->data.stringLiteral.value;
            if (value != ZR_NULL) {
                ZrCore_Value_InitAsRawObject(cs->state, &constantValue, ZR_CAST_RAW_OBJECT_AS_SUPER(value));
                constantValue.type = ZR_VALUE_TYPE_STRING;
            } else {
                hasConstant = ZR_FALSE;
            }
            break;
        }
        
        case ZR_AST_CHAR_LITERAL: {
            TZrChar value = node->data.charLiteral.value;
            ZrCore_Value_InitAsInt(cs->state, &constantValue, (TZrInt64)value);
            constantValue.type = ZR_VALUE_TYPE_INT8;
            break;
        }
        
        case ZR_AST_NULL_LITERAL: {
            ZrCore_Value_ResetAsNull(&constantValue);
            break;
        }
        
        default:
            ZrParser_Compiler_Error(cs, "Unexpected literal type", node->location);
            break;
    }
    if (!cs->hasError && hasConstant) {
        constantIndex = add_constant(cs, &constantValue);
        if (!compiler_semantic_ir_lower_literal(
                    cs, destSlot, constantIndex, constantValue.type,
                    node->location)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to lower literal to pre-execution Semantic IR",
                    node->location);
            return;
        }
    }
    if (!cs->hasError) {
        cs->lastExpressionSlot = destSlot;
    }
}

static TZrBool identifier_is_struct_reference(SZrCompilerState *cs, const SZrAstNode *node, TZrUInt32 slot) {
    const SZrTypeBinding *binding;

    if (!compiler_stack_slot_is_reference_parameter(cs, slot)) {
        return ZR_FALSE;
    }
    binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(
            cs->typeEnv, node->data.identifier.name, node->data.identifier.syntaxContext);
    return (TZrBool)(binding != ZR_NULL && compiler_find_inline_type_layout_for_inferred(
                                                  cs, &binding->type, ZR_NULL, ZR_NULL, ZR_NULL));
}

// 编译标识符
void compile_identifier(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_IDENTIFIER_LITERAL) {
        ZrParser_Compiler_Error(cs, "Expected identifier", node->location);
        return;
    }
    compile_identifier_variable(cs, node, node->data.identifier.name);
}

/* An overloaded function has a variable with another name than the identifier. */
void compile_identifier_variable(SZrCompilerState *cs, SZrAstNode *node, SZrString *name) {
    if (name == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Identifier name is null", node->location);
        return;
    }
    
    ZR_UNUSED_PARAMETER(ZrCore_String_GetNativeString(name));
    
    // 重要：先查找局部变量（包括闭包变量）
    // 如果存在同名的局部变量，它会覆盖全局的 zr 对象
    // 这是作用域规则：局部变量优先于全局对象
    TZrUInt32 localVarIndex = find_local_var_with_context(
            cs, name, node->data.identifier.syntaxContext);
    if (localVarIndex != ZR_PARSER_SLOT_NONE) {
        // 找到局部变量：使用 GET_STACK
        // 即使这个变量名是 "zr"，也使用局部变量而不是全局 zr 对象
        TZrUInt32 destSlot;

        if (identifier_is_struct_reference(cs, node, localVarIndex)) {
            /* A slot has one layout for the whole function, and an earlier value can have used the next slot. */
            compiler_advance_stack_to_fresh_slot(cs);
        } else if (compiler_stack_slot_has_direct_inline_frame_storage(cs, localVarIndex)) {
            compiler_advance_stack_to_struct_slot(cs);
        }
        destSlot = allocate_stack_slot(cs);
        if (!compiler_semantic_ir_lower_load(
                    cs, localVarIndex, destSlot, node->location)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to lower load through pre-execution Semantic IR", node->location);
            return;
        }
        if (name == node->data.identifier.name && !compile_identifier_note_result_slot_type(cs, node, destSlot)) {
            ZrParser_Compiler_Error(cs, "Failed to record identifier result slot type", node->location);
        }
        cs->lastExpressionSlot = destSlot;
        return;
    }
    
    // 查找闭包变量（在局部变量之后，但在全局对象之前）
    TZrUInt32 closureVarIndex = find_closure_var_with_context(
            cs, name, node->data.identifier.syntaxContext);
    if (closureVarIndex != ZR_PARSER_INDEX_NONE) {
        // 闭包变量：根据 inStack 标志选择使用 GET_CLOSURE 还是 GETUPVAL
        // 即使这个变量名是 "zr"，也使用闭包变量而不是全局 zr 对象
        TZrUInt32 destSlot = allocate_stack_slot(cs);
        
        // 获取闭包变量信息以检查 inStack 标志
        SZrFunctionClosureVariable *closureVar = (SZrFunctionClosureVariable *)ZrCore_Array_Get(&cs->closureVars, closureVarIndex);
        if (closureVar != ZR_NULL && closureVar->inStack) {
            // 变量在栈上，使用 GETUPVAL
            // GETUPVAL 格式: operandExtra = destSlot, operand1[0] = closureVarIndex, operand1[1] = 0
            TZrInstruction inst = create_instruction_2(ZR_INSTRUCTION_ENUM(GETUPVAL), (TZrUInt16)destSlot, (TZrUInt16)closureVarIndex, 0);
            emit_instruction(cs, inst);
        } else {
            // 变量不在栈上，使用 GET_CLOSURE
            // GET_CLOSURE 格式: operandExtra = destSlot, operand1[0] = closureVarIndex, operand1[1] = 0
            TZrInstruction inst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_CLOSURE), (TZrUInt16)destSlot, (TZrUInt16)closureVarIndex, 0);
            emit_instruction(cs, inst);
        }
        cs->lastExpressionSlot = destSlot;
        return;
    }

    {
        SZrTypeValue compileTimeValue;
        if (ZrParser_Compiler_TryGetCompileTimeValue(cs, name, &compileTimeValue)) {
            TZrUInt32 destSlot = allocate_stack_slot(cs);
            emit_constant_to_slot_local(cs, destSlot, &compileTimeValue, node->location);
            cs->lastExpressionSlot = destSlot;
            return;
        }
    }
    
    // 只有在没有找到局部变量和闭包变量的情况下，才检查是否是全局关键字 "zr"
    // 这样可以确保局部变量能够覆盖全局的 zr 对象
    TZrNativeString varNameStr;
    TZrSize nameLen;
    if (name->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        varNameStr = ZrCore_String_GetNativeStringShort(name);
        nameLen = name->shortStringLength;
    } else {
        varNameStr = ZrCore_String_GetNativeString(name);
        nameLen = name->longStringLength;
    }
    
    // 检查是否是 "zr" 全局对象
    // 注意：只有在没有局部变量覆盖的情况下才会到达这里
    if (nameLen == 2 && varNameStr[0] == 'z' && varNameStr[1] == 'r') {
        // 使用 GET_GLOBAL 指令获取全局 zr 对象
        TZrUInt32 destSlot = allocate_stack_slot(cs);
        // GET_GLOBAL 格式: operandExtra = destSlot, operand1[0] = 0, operand1[1] = 0
        TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_GLOBAL), (TZrUInt16)destSlot, 0);
        emit_instruction(cs, inst);
        cs->lastExpressionSlot = destSlot;
        return;
    }
    
    // 尝试作为父函数的子函数访问（使用 GET_SUB_FUNCTION）
    // 在编译时查找子函数索引，而不是使用名称常量
    // GET_SUB_FUNCTION 通过索引直接访问 childFunctionList，这是编译时确定的静态索引
    TZrUInt32 childFunctionIndex = find_child_function_index_with_context(
            cs, name, node->data.identifier.syntaxContext);
    if (childFunctionIndex != ZR_PARSER_INDEX_NONE) {
        // 找到子函数索引，生成 GET_SUB_FUNCTION 指令
        // GET_SUB_FUNCTION 格式: operandExtra = destSlot, operand1[0] = childFunctionIndex, operand1[1] = 0
        TZrUInt32 destSlot = allocate_stack_slot(cs);
        TZrInstruction getSubFuncInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION), (TZrUInt16)destSlot, (TZrUInt16)childFunctionIndex, 0);
        emit_instruction(cs, getSubFuncInst);
        cs->lastExpressionSlot = destSlot;
        return;
    }

    if (compiler_load_module_value(cs, name, node->data.identifier.syntaxContext, node->location)) {
        return;
    }

    if (type_name_is_explicitly_available_in_context_inference(cs, name) &&
        (find_compiler_type_prototype(cs, name) != ZR_NULL || find_type_declaration(cs, name) != ZR_NULL)) {
        if (emit_load_global_identifier(cs, name) == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to load explicit type binding", node->location);
        }
        return;
    }

    {
        SZrString *explicitSource = compile_identifier_find_hidden_explicit_source(cs, name);
        if (explicitSource != ZR_NULL) {
            compile_identifier_report_hidden_name(cs, name, explicitSource, node->location);
            return;
        }
    }

    compile_identifier_report_unresolved_name(cs, name, node->location);
}

// 编译一元表达式

/* Reading a member of a struct can leave the struct in the slot after the array. A plain value must not be moved into
 * that struct storage, so it is stored from the slot where it was computed. */
static TZrUInt32 compile_array_element(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot,
                                       EZrValueType elementType) {
    EZrInstructionCode conversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    SZrInferredType type;
    TZrBool isPlainValue;
    TZrBool keepsNull;

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    isPlainValue = (TZrBool)(ZrParser_ExpressionType_Infer(cs, node, &type) &&
                             type.referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                             type.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                             (ZR_VALUE_IS_TYPE_NUMBER(type.baseType) || type.baseType == ZR_VALUE_TYPE_BOOL ||
                              type.baseType == ZR_VALUE_TYPE_STRING));
    if (isPlainValue && ZR_VALUE_IS_TYPE_NUMBER(type.baseType) &&
        ZR_VALUE_IS_TYPE_NUMBER(elementType)) {
        SZrInferredType target;

        ZrParser_InferredType_Init(cs->state, &target, elementType);
        conversionOpcode = ZrParser_InferredType_GetConversionOpcode(&type, &target);
        ZrParser_InferredType_Free(cs->state, &target);
    }
    keepsNull = type.isNullable;
    ZrParser_InferredType_Free(cs->state, &type);
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }
    if (!isPlainValue) {
        return compile_expression_into_slot(cs, node, targetSlot);
    }
    compile_expression_non_tail(cs, node);
    if (!cs->hasError && conversionOpcode != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        /* The element can be a variable, which keeps its value. */
        const TZrUInt32 sourceSlot = cs->lastExpressionSlot;
        const TZrUInt32 convertedSlot = allocate_stack_slot(cs);

        emit_value_conversion(cs, convertedSlot, sourceSlot, conversionOpcode, keepsNull);
        return cs->hasError ? ZR_PARSER_SLOT_NONE : convertedSlot;
    }
    return cs->hasError ? ZR_PARSER_SLOT_NONE : cs->lastExpressionSlot;
}

/* Without a target, the elements get the type that they have in common. */
static EZrValueType array_literal_element_type(SZrCompilerState *cs, SZrAstNode *node) {
    EZrValueType elementType = node->data.arrayLiteral.targetElementType;
    SZrInferredType type;

    if (elementType != ZR_VALUE_TYPE_NULL) {
        return elementType;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, node, &type) && type.elementTypes.length == 1u) {
        elementType = ((const SZrInferredType *)ZrCore_Array_Get(&type.elementTypes, 0u))->baseType;
    }
    ZrParser_InferredType_Free(cs->state, &type);
    return elementType;
}

void compile_array_literal(SZrCompilerState *cs, SZrAstNode *node) {
    EZrValueType elementType;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_ARRAY_LITERAL) {
        ZrParser_Compiler_Error(cs, "Expected array literal", node->location);
        return;
    }
    
    SZrArrayLiteral *arrayLiteral = &node->data.arrayLiteral;

    elementType = array_literal_element_type(cs, node);
    if (cs->hasError) {
        return;
    }
    
    // Allocate the literal's length before emitting checked indexed stores.
    TZrUInt32 destSlot = allocate_stack_slot(cs);
    TZrSize length = arrayLiteral->elements != ZR_NULL ? arrayLiteral->elements->count : 0u;
    if (length > INT32_MAX) {
        ZrParser_Compiler_Error(cs, "Array literal exceeds the VM length limit", node->location);
        return;
    }
    TZrInstruction createArrayInst = create_instruction_1(ZR_INSTRUCTION_ENUM(CREATE_ARRAY),
                                                          (TZrUInt16)destSlot, (TZrInt32)length);
    emit_instruction(cs, createArrayInst);
    
    // 2. 编译每个元素并设置到数组中
    if (arrayLiteral->elements != ZR_NULL) {
        for (TZrSize i = 0; i < arrayLiteral->elements->count; i++) {
            SZrAstNode *elemNode = arrayLiteral->elements->nodes[i];
            if (elemNode == ZR_NULL) {
                continue;
            }
            
            TZrUInt32 valueSlot = compile_array_element(cs, elemNode, destSlot + 1u, elementType);
            if (valueSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
                return;
            }
            
            // 创建索引常量
            SZrTypeValue indexValue;
            ZrCore_Value_InitAsInt(cs->state, &indexValue, (TZrInt64)i);
            TZrUInt32 indexConstantIndex = add_constant(cs, &indexValue);
            
            // 将索引压栈
            TZrUInt32 indexSlot = allocate_stack_slot(cs);
            TZrInstruction getIndexInst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)indexSlot, (TZrInt32)indexConstantIndex);
            emit_instruction(cs, getIndexInst);
            
            TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                                               (TZrUInt16)valueSlot,
                                                               (TZrUInt16)destSlot,
                                                               (TZrUInt16)indexSlot);
            emit_instruction(cs, setTableInst);
            
            // 丢弃元素表达式留下的所有临时值，只保留数组对象本身。
            collapse_stack_to_slot(cs, destSlot);
        }
    }
    
    // 3. 数组对象已经在 destSlot，结果留在 destSlot
    collapse_stack_to_slot(cs, destSlot);
}

// 编译对象字面量
void compile_object_literal(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_OBJECT_LITERAL) {
        ZrParser_Compiler_Error(cs, "Expected object literal", node->location);
        return;
    }
    
    SZrObjectLiteral *objectLiteral = &node->data.objectLiteral;
    
    // 1. 创建空对象
    TZrUInt32 destSlot = allocate_stack_slot(cs);
    TZrInstruction createObjectInst = create_instruction_1(
            ZR_INSTRUCTION_ENUM(CREATE_OBJECT),
            (TZrUInt16)destSlot,
            objectLiteral->properties != ZR_NULL ? (TZrInt32)objectLiteral->properties->count : 0);
    emit_instruction(cs, createObjectInst);
    
    // Keys and values still have a pending store, even when the literal is returned.
    if (objectLiteral->properties != ZR_NULL) {
        for (TZrSize i = 0; i < objectLiteral->properties->count; i++) {
            SZrAstNode *kvNode = objectLiteral->properties->nodes[i];
            if (kvNode == ZR_NULL || kvNode->type != ZR_AST_KEY_VALUE_PAIR) {
                continue;
            }
            
            SZrKeyValuePair *kv = &kvNode->data.keyValuePair;
            
            // 编译键
            if (kv->key != ZR_NULL) {
                // 键可能是标识符、字符串字面量或表达式（计算键）
                if (!kv->keyIsComputed && kv->key->type == ZR_AST_IDENTIFIER_LITERAL) {
                    // 标识符键：转换为字符串常量
                    SZrString *keyName = kv->key->data.identifier.name;
                    if (keyName != ZR_NULL) {
                        SZrTypeValue keyValue;
                        ZrCore_Value_InitAsRawObject(cs->state, &keyValue, ZR_CAST_RAW_OBJECT_AS_SUPER(keyName));
                        keyValue.type = ZR_VALUE_TYPE_STRING;
                        TZrUInt32 keyConstantIndex = add_constant(cs, &keyValue);
                        
                        TZrUInt32 keySlot = allocate_stack_slot(cs);
                        TZrInstruction getKeyInst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)keySlot, (TZrInt32)keyConstantIndex);
                        emit_instruction(cs, getKeyInst);
                        
                        // 编译值
                        compile_expression_non_tail(cs, kv->value);
                        TZrUInt32 valueSlot = cs->lastExpressionSlot;
                        if (cs->hasError || valueSlot == ZR_PARSER_SLOT_NONE) {
                            ZrParser_Compiler_Error(cs, "Object literal property did not produce a value", kvNode->location);
                            return;
                        }
                        
                        TZrUInt32 memberId = compiler_get_or_add_member_entry(cs, keyName);
                        TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER),
                                                                           (TZrUInt16)valueSlot,
                                                                           (TZrUInt16)destSlot,
                                                                           (TZrUInt16)memberId);
                        emit_instruction(cs, setTableInst);
                        
                        // 丢弃属性表达式留下的所有临时值，只保留对象本身。
                        collapse_stack_to_slot(cs, destSlot);
                    }
                } else {
                    // 键是表达式（字符串字面量或计算键）
                    compile_expression_non_tail(cs, kv->key);
                    TZrUInt32 keySlot = cs->lastExpressionSlot;
                    if (cs->hasError || keySlot == ZR_PARSER_SLOT_NONE) {
                        ZrParser_Compiler_Error(cs, "Object literal key did not produce a value", kvNode->location);
                        return;
                    }
                    
                    // 编译值
                    compile_expression_non_tail(cs, kv->value);
                    TZrUInt32 valueSlot = cs->lastExpressionSlot;
                    if (cs->hasError || valueSlot == ZR_PARSER_SLOT_NONE) {
                        ZrParser_Compiler_Error(cs, "Object literal property did not produce a value", kvNode->location);
                        return;
                    }
                    
                    TZrInstruction setTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                                                       (TZrUInt16)valueSlot,
                                                                       (TZrUInt16)destSlot,
                                                                       (TZrUInt16)keySlot);
                    emit_instruction(cs, setTableInst);
                    
                    // 丢弃属性表达式留下的所有临时值，只保留对象本身。
                    collapse_stack_to_slot(cs, destSlot);
                }
            }
        }
    }
    
    // 3. 对象已经在 destSlot，结果留在 destSlot
    collapse_stack_to_slot(cs, destSlot);
}

// 编译 Lambda 表达式

