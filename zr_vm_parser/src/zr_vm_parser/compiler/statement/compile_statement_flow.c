//
// Created by Auto on 2025/01/XX.
//

#include "zr_vm_parser/compiler.h"
#include "type_inference/type_inference_nominal_prototype.h"
#include "zr_vm_library/native_registry.h"
#include "compiler/compiler_destructured_import.h"
#include "compiler/compiler_internal.h"
#include "compiler/statement/compile_statement_internal.h"
#include "compiler/statement/compile_statement_union_switch_validation.h"
#include "compiler/expression/compile_expression_internal.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

TZrBool try_context_find_innermost_finally(const SZrCompilerState *cs, SZrCompilerTryContext *outContext) {
    if (cs == ZR_NULL || outContext == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = cs->tryContextStack.length; index > 0; index--) {
        SZrCompilerTryContext *context =
                (SZrCompilerTryContext *)ZrCore_Array_Get((SZrArray *)&cs->tryContextStack, index - 1);
        if (context != ZR_NULL && context->function != cs->currentFunction) {
            /* A closure in a try block runs on its own: leaving it does not leave the try statement. */
            return ZR_FALSE;
        }
        if (context != ZR_NULL && context->finallyLabelId != ZR_PARSER_LABEL_ID_NONE) {
            *outContext = *context;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

TZrUInt32 bind_existing_stack_slot_as_local_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        TZrUInt32 stackSlot,
        TZrUInt32 activateOffset) {
    SZrFunctionLocalVariable localVar;

    if (cs == ZR_NULL || cs->hasError || name == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (cs->stackSlotCount == 0 || stackSlot >= cs->stackSlotCount) {
        return ZR_PARSER_SLOT_NONE;
    }

    localVar.name = name;
    localVar.stackSlot = stackSlot;
    localVar.offsetActivate = (TZrMemoryOffset)activateOffset;
    localVar.offsetDead = 0;
    localVar.scopeDepth = 0;
    localVar.escapeFlags = ZR_GARBAGE_COLLECT_ESCAPE_KIND_NONE;

    if (cs->scopeStack.length > 0) {
        SZrScope *scope = (SZrScope *)ZrCore_Array_Get(&cs->scopeStack, cs->scopeStack.length - 1);
        if (scope != ZR_NULL) {
            localVar.scopeDepth = scope->depth;
        }
    }

    ZrCore_Array_Push(cs->state, &cs->localVars, &localVar);
    {
        SZrCompilerBindingIdentity identity = {0};
        identity.syntaxContext = ZrParser_SyntaxContext_IsValid(syntaxContext)
                ? syntaxContext
                : ZrParser_SyntaxContext_Root();
        ZrCore_Array_Push(
                cs->state, &cs->localBindingIdentities, &identity);
    }
    cs->localVarCount = cs->localVars.length;

    return stackSlot;
}

TZrUInt32 bind_existing_stack_slot_as_local_var(SZrCompilerState *cs,
                                                SZrString *name,
                                                TZrUInt32 stackSlot,
                                                TZrUInt32 activateOffset) {
    return bind_existing_stack_slot_as_local_var_with_context(
            cs, name, ZrParser_SyntaxContext_Root(), stackSlot, activateOffset);
}

void emit_jump_to_label(SZrCompilerState *cs, TZrSize labelId) {
    TZrInstruction jumpInst;
    TZrSize jumpIndex;

    jumpInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
    jumpIndex = cs->instructionCount;
    emit_instruction(cs, jumpInst);
    add_pending_jump(cs, jumpIndex, labelId);
}


static TZrBool switch_case_can_use_subject_union_type(SZrAstNode *caseValue) {
    return caseValue != ZR_NULL &&
           (caseValue->type == ZR_AST_IDENTIFIER_LITERAL ||
            caseValue->type == ZR_AST_PRIMARY_EXPRESSION);
}

static TZrBool compile_switch_union_variant_case_compare(SZrCompilerState *cs,
                                                         SZrAstNode *caseValue,
                                                         SZrString *switchUnionTypeName,
                                                         TZrUInt32 exprSlot,
                                                         TZrUInt32 *outCompareSlot,
                                                         SZrAstNodeArray **outBindings,
                                                         SZrAstNode **outVariant) {
    SZrString *variantName = ZR_NULL;
    SZrAstNodeArray *bindings = ZR_NULL;
    SZrAstNode *variant = ZR_NULL;
    SZrString *tagMemberName;
    TZrUInt32 tagMemberId;
    TZrUInt32 tagSlot;
    TZrUInt32 variantSlot;
    TZrUInt32 compareSlot;
    EZrInstructionCode compareOpcode;

    if (outCompareSlot != ZR_NULL) {
        *outCompareSlot = ZR_PARSER_SLOT_NONE;
    }
    if (outBindings != ZR_NULL) {
        *outBindings = ZR_NULL;
    }
    if (outVariant != ZR_NULL) {
        *outVariant = ZR_NULL;
    }
    if (cs == ZR_NULL || caseValue == ZR_NULL || outCompareSlot == ZR_NULL || outBindings == ZR_NULL ||
        cs->hasError) {
        return ZR_FALSE;
    }

    if (switchUnionTypeName != ZR_NULL && switch_case_can_use_subject_union_type(caseValue)) {
        if (!try_resolve_union_variant_pattern_for_type(cs,
                                                        caseValue,
                                                        switchUnionTypeName,
                                                        &variantName,
                                                        &bindings,
                                                        &variant)) {
            return ZR_FALSE;
        }
    } else if (!try_resolve_union_variant_pattern_expression(cs, caseValue, &variantName, &bindings, &variant)) {
        return ZR_FALSE;
    }
    if (cs->hasError || variantName == ZR_NULL) {
        return ZR_TRUE;
    }

    tagMemberName = ZrCore_String_CreateFromNative(cs->state, "__zr_unionVariant");
    if (tagMemberName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to allocate union variant tag member name", caseValue->location);
        return ZR_TRUE;
    }

    tagMemberId = compiler_get_or_add_member_entry(cs, tagMemberName);
    if (tagMemberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to register union variant tag member", caseValue->location);
        return ZR_TRUE;
    }

    tagSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                          (TZrUInt16)tagSlot,
                                          (TZrUInt16)exprSlot,
                                          (TZrUInt16)tagMemberId));

    variantSlot = emit_string_constant(cs, variantName);
    if (variantSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to emit union variant tag constant", caseValue->location);
        return ZR_TRUE;
    }

    compareOpcode = compiler_select_binary_equality_opcode(ZR_FALSE,
                                                           ZR_TRUE,
                                                           ZR_VALUE_TYPE_STRING,
                                                           ZR_VALUE_TYPE_STRING);
    compareSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_2(compareOpcode,
                                          (TZrUInt16)compareSlot,
                                          (TZrUInt16)tagSlot,
                                          (TZrUInt16)variantSlot));

    *outCompareSlot = compareSlot;
    *outBindings = bindings;
    if (outVariant != ZR_NULL) {
        *outVariant = variant;
    }
    return ZR_TRUE;
}

static void compile_switch_union_variant_payload_bindings(SZrCompilerState *cs,
                                                          TZrUInt32 exprSlot,
                                                          SZrAstNodeArray *bindings,
                                                          SZrAstNode *variant,
                                                          SZrString *resourceTypeName,
                                                          SZrFileRange location) {
    if (cs == ZR_NULL || bindings == ZR_NULL || cs->hasError) {
        return;
    }

    for (TZrSize index = 0; index < bindings->count; index++) {
        SZrAstNode *bindingNode = bindings->nodes[index];
        TZrChar memberNameBuffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
        TZrInt32 written;
        SZrString *memberName;
        TZrUInt32 memberId;
        TZrUInt32 localSlot;
        TZrUInt32 valueSlot;
        TZrUInt32 bindingValueSlot;
        TZrBool moveBinding;
        TZrBool payloadDefaultsToBorrow;
        TZrBool needsBorrow;

        if (bindingNode == ZR_NULL || bindingNode->type != ZR_AST_IDENTIFIER_LITERAL ||
            bindingNode->data.identifier.name == ZR_NULL) {
            ZrParser_Compiler_Error(cs,
                                    "Union switch pattern binding must be an identifier",
                                    bindingNode != ZR_NULL ? bindingNode->location : location);
            return;
        }

        written = snprintf(memberNameBuffer,
                           sizeof(memberNameBuffer),
                           "__zr_unionPayload%u",
                           (unsigned)index);
        if (written <= 0 || (TZrSize)written >= sizeof(memberNameBuffer)) {
            ZrParser_Compiler_Error(cs, "Union payload member name is too long", location);
            return;
        }

        memberName = ZrCore_String_Create(cs->state, memberNameBuffer, (TZrSize)written);
        if (memberName == ZR_NULL) {
            ZrParser_Compiler_Error(cs, "Failed to allocate union payload member name", location);
            return;
        }

        memberId = compiler_get_or_add_member_entry(cs, memberName);
        if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to register union payload member", location);
            return;
        }

        localSlot = allocate_local_var_with_context(
                cs,
                bindingNode->data.identifier.name,
                bindingNode->data.identifier.syntaxContext);
        valueSlot = allocate_stack_slot(cs);
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                              (TZrUInt16)valueSlot,
                                              (TZrUInt16)exprSlot,
                                              (TZrUInt16)memberId));
        bindingValueSlot = valueSlot;
        moveBinding = bindingNode->data.identifier.isMoveBinding;
        payloadDefaultsToBorrow = union_variant_payload_binding_defaults_to_borrow(variant, index, ZR_FALSE);
        needsBorrow = union_variant_payload_binding_defaults_to_borrow(variant, index, moveBinding);
        if (needsBorrow) {
            TZrUInt32 borrowSlot = allocate_stack_slot(cs);

            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED),
                                                  (TZrUInt16)borrowSlot,
                                                  (TZrUInt16)valueSlot,
                                                  0));
            bindingValueSlot = borrowSlot;
        }
        if (moveBinding && payloadDefaultsToBorrow) {
            if (!emit_member_slot_set_null(cs, exprSlot, memberId, location)) {
                return;
            }
        }
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)localSlot,
                                              (TZrInt32)bindingValueSlot));
        register_union_variant_payload_binding_type(cs,
                                                    variant,
                                                    resourceTypeName,
                                                    index,
                                                    bindingNode->data.identifier.name,
                                                    moveBinding);
        ZrParser_Compiler_TrimStackBy(cs, needsBorrow ? 2u : 1u);
        compiler_share_captured_binding(cs, &bindingNode->data.identifier, bindingNode->location);
    }
}

static void preserve_switch_subject_slot(SZrCompilerState *cs, TZrUInt32 stackSlot) {
    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE) {
        return;
    }

    if (cs->stackSlotCount <= (TZrSize)stackSlot) {
        cs->stackSlotCount = (TZrSize)stackSlot + 1u;
    }
    if (cs->maxStackSlotCount < cs->stackSlotCount) {
        cs->maxStackSlotCount = cs->stackSlotCount;
    }
}

/* A union is matched in the slot of its variable, except that a reference to it must be loaded first. */
static TZrBool compile_switch_expression_slot(SZrCompilerState *cs,
                                              SZrAstNode *expr,
                                              SZrString *unionTypeName,
                                              TZrUInt32 *outSlot) {
    const TZrBool preferLocalSlot = (TZrBool)(unionTypeName != ZR_NULL);
    TZrUInt32 localSlot;

    if (outSlot != ZR_NULL) {
        *outSlot = ZR_PARSER_SLOT_NONE;
    }
    if (cs == ZR_NULL || expr == ZR_NULL || outSlot == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (preferLocalSlot && expr->type == ZR_AST_IDENTIFIER_LITERAL && expr->data.identifier.name != ZR_NULL) {
        localSlot = find_local_var_with_context(
                cs, expr->data.identifier.name, expr->data.identifier.syntaxContext);
        if (localSlot != ZR_PARSER_SLOT_NONE &&
            (!compiler_stack_slot_is_reference_parameter(cs, localSlot) ||
             compiler_union_owns_payload(cs, unionTypeName))) {
            *outSlot = localSlot;
            cs->lastExpressionSlot = localSlot;
            return ZR_TRUE;
        }
    }

    if (preferLocalSlot) {
        TZrUInt32 targetSlot = (TZrUInt32)cs->stackSlotCount;
        TZrUInt32 compiledSlot = compile_expression_into_slot(cs, expr, targetSlot);

        if (cs->hasError || compiledSlot == ZR_PARSER_SLOT_NONE) {
            return ZR_FALSE;
        }

        preserve_switch_subject_slot(cs, compiledSlot);
        *outSlot = compiledSlot;
        return ZR_TRUE;
    }

    ZrParser_Expression_Compile(cs, expr);
    if (cs->hasError || cs->lastExpressionSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    *outSlot = cs->lastExpressionSlot;
    return ZR_TRUE;
}

// 编译 switch 语句
void compile_switch_statement(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    // switch 语句和 switch 表达式使用相同的 AST 节点类型
    if (node->type != ZR_AST_SWITCH_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected switch statement", node->location);
        return;
    }
    
    SZrSwitchExpression *switchExpr = &node->data.switchExpression;
    SZrAstNode *switchUnionDeclaration = ZR_NULL;
    SZrString *switchUnionTypeName = ZR_NULL;
    SZrInferredType switchInferredType;

    switchExpr->isUnionExhaustive = ZR_FALSE;
    ZrParser_InferredType_Init(cs->state, &switchInferredType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, switchExpr->expr, &switchInferredType) &&
        switchInferredType.typeName != ZR_NULL) {
        switchUnionDeclaration = try_find_union_declaration_for_type_name(cs, switchInferredType.typeName);
        if (switchUnionDeclaration != ZR_NULL) {
            switchUnionTypeName = switchInferredType.typeName;
        }
    }
    if (cs->hasError) {
        ZrParser_InferredType_Free(cs->state, &switchInferredType);
        return;
    }
    
    // 编译 switch 表达式
    TZrUInt32 exprSlot;
    if (!compile_switch_expression_slot(cs, switchExpr->expr, switchUnionTypeName, &exprSlot)) {
        ZrParser_Compiler_Error(cs, "Switch expression did not produce a value", switchExpr->expr->location);
        ZrParser_InferredType_Free(cs->state, &switchInferredType);
        return;
    }
    if (cs->hasError || exprSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Switch expression did not produce a value", switchExpr->expr->location);
        ZrParser_InferredType_Free(cs->state, &switchInferredType);
        return;
    }
    EZrValueType switchExprType = ZR_VALUE_TYPE_OBJECT;
    TZrBool hasSwitchExprType = compiler_try_infer_expression_base_type(cs, switchExpr->expr, &switchExprType);
    if (switchUnionDeclaration != ZR_NULL) {
        compile_switch_validate_union_duplicate_cases(cs,
                                                      switchExpr,
                                                      switchUnionDeclaration,
                                                      switchUnionTypeName);
        if (cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &switchInferredType);
            return;
        }
        switchExpr->isUnionExhaustive = compile_switch_validate_union_exhaustiveness(
                cs,
                switchExpr,
                switchUnionDeclaration,
                switchUnionTypeName,
                node->location);
        if (cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &switchInferredType);
            return;
        }
    }
    
    // 创建结束标签
    TZrSize endLabelId = create_label(cs);
    
    // 编译所有 case
    if (switchExpr->cases != ZR_NULL) {
        for (TZrSize i = 0; i < switchExpr->cases->count; i++) {
            SZrAstNode *caseNode = switchExpr->cases->nodes[i];
            if (caseNode != ZR_NULL && caseNode->type == ZR_AST_SWITCH_CASE) {
                SZrSwitchCase *switchCase = &caseNode->data.switchCase;
                TZrUInt32 compareSlot = ZR_PARSER_SLOT_NONE;
                SZrAstNodeArray *unionPatternBindings = ZR_NULL;
                SZrAstNode *unionPatternVariant = ZR_NULL;
                
                if (!compile_switch_union_variant_case_compare(cs,
                                                               switchCase->value,
                                                               switchUnionTypeName,
                                                               exprSlot,
                                                               &compareSlot,
                                                               &unionPatternBindings,
                                                               &unionPatternVariant)) {
                    // 编译 case 值
                    ZrParser_Expression_Compile(cs, switchCase->value);
                    TZrUInt32 caseValueSlot = cs->lastExpressionSlot;
                    if (cs->hasError || caseValueSlot == ZR_PARSER_SLOT_NONE) {
                        ZrParser_Compiler_Error(cs,
                                                "Switch case expression did not produce a value",
                                                switchCase->value->location);
                        ZrParser_InferredType_Free(cs->state, &switchInferredType);
                        return;
                    }

                    // 比较表达式和 case 值
                    EZrValueType caseValueType = ZR_VALUE_TYPE_OBJECT;
                    TZrBool hasCaseValueType = compiler_try_infer_expression_base_type(cs,
                                                                                       switchCase->value,
                                                                                       &caseValueType);
                    EZrInstructionCode compareOpcode = compiler_select_binary_equality_opcode(
                            ZR_FALSE,
                            (TZrBool)(hasSwitchExprType && hasCaseValueType),
                            switchExprType,
                            caseValueType);
                    compareSlot = allocate_stack_slot(cs);
                    emit_instruction(cs,
                                     create_instruction_2(compareOpcode,
                                                          (TZrUInt16)compareSlot,
                                                          (TZrUInt16)exprSlot,
                                                          (TZrUInt16)caseValueSlot));
                }
                if (cs->hasError || compareSlot == ZR_PARSER_SLOT_NONE) {
                    ZrParser_InferredType_Free(cs->state, &switchInferredType);
                    return;
                }
                
                // 创建下一个 case 标签
                TZrSize nextCaseLabelId = create_label(cs);
                
                // JUMP_IF false -> next case
                TZrInstruction jumpIfInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF), (TZrUInt16)compareSlot, 0);
                TZrSize jumpIfIndex = cs->instructionCount;
                emit_instruction(cs, jumpIfInst);
                add_pending_jump(cs, jumpIfIndex, nextCaseLabelId);

                /* The names of the pattern are visible in this case only. */
                SZrCompilerCallableTypeScope caseTypeScope = {0};
                if (!compiler_callable_type_scope_begin(cs, &caseTypeScope)) {
                    ZrParser_Compiler_Error(cs, "Failed to isolate switch case types", switchCase->value->location);
                    ZrParser_InferredType_Free(cs->state, &switchInferredType);
                    return;
                }
                enter_scope(cs);
                compile_switch_union_variant_payload_bindings(cs,
                                                              exprSlot,
                                                              unionPatternBindings,
                                                              unionPatternVariant,
                                                              switchUnionTypeName,
                                                              switchCase->value->location);
                // 编译 case 块
                if (!cs->hasError && switchCase->block != ZR_NULL) {
                    ZrParser_Statement_Compile(cs, switchCase->block);
                }
                exit_scope(cs);
                if (!compiler_callable_type_scope_end(cs, &caseTypeScope)) {
                    ZrParser_Compiler_Error(cs, "Failed to restore switch case types", switchCase->value->location);
                }
                if (cs->hasError) {
                    ZrParser_InferredType_Free(cs->state, &switchInferredType);
                    return;
                }
                
                // JUMP -> end
                TZrInstruction jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
                TZrSize jumpEndIndex = cs->instructionCount;
                emit_instruction(cs, jumpEndInst);
                add_pending_jump(cs, jumpEndIndex, endLabelId);
                
                // 解析下一个 case 标签
                resolve_label(cs, nextCaseLabelId);
            }
        }
    }
    
    // 编译 default case
    if (switchExpr->defaultCase != ZR_NULL) {
        SZrSwitchDefault *defaultCase = &switchExpr->defaultCase->data.switchDefault;
        if (defaultCase->block != ZR_NULL) {
            ZrParser_Statement_Compile(cs, defaultCase->block);
        }
    }
    
    // 解析结束标签
    resolve_label(cs, endLabelId);
    ZrParser_InferredType_Free(cs->state, &switchInferredType);
}

// 编译 break/continue 语句
void compile_break_continue_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrCompilerTryContext finallyContext;
    TZrBool hasFinallyContext = ZR_FALSE;
    SZrBreakContinueStatement *stmt;
    SZrLoopLabel *loopLabel;
    TZrSize targetLabelId;
    TZrUInt32 semanticTargetBlockId;
    TZrBool hasOwnershipCleanupContext;
    TZrBool hasSemanticFinallyLoopTransfer = ZR_FALSE;
    SZrCompilerExit exit = {0};

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_BREAK_CONTINUE_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected break/continue statement", node->location);
        return;
    }

    stmt = &node->data.breakContinueStatement;
    if (cs->loopLabelStack.length == 0) {
        ZrParser_Compiler_Error(cs,
                                stmt->isBreak ? "break statement not inside a loop"
                                              : "continue statement not inside a loop",
                                node->location);
        return;
    }

    loopLabel = (SZrLoopLabel *)ZrCore_Array_Get(&cs->loopLabelStack, cs->loopLabelStack.length - 1);
    if (loopLabel == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Invalid loop label stack", node->location);
        return;
    }
    if (loopLabel->function != cs->currentFunction) {
        ZrParser_Compiler_Error(cs,
                                stmt->isBreak ? "break statement cannot leave the function inside the loop"
                                              : "continue statement cannot leave the function inside the loop",
                                node->location);
        return;
    }

    targetLabelId = stmt->isBreak ? loopLabel->breakLabelId : loopLabel->continueLabelId;
    semanticTargetBlockId = stmt->isBreak
            ? loopLabel->semanticBreakBlockId
            : loopLabel->semanticContinueBlockId;
    hasFinallyContext = try_context_find_innermost_finally(cs, &finallyContext);
    if (hasFinallyContext && loopLabel->targetScopeStackDepth > finallyContext.scopeStackDepth) {
        hasFinallyContext = ZR_FALSE;
    }

    if (stmt->expr != ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                stmt->isBreak ? "break statement does not support return value"
                                              : "continue statement does not support return value",
                                node->location);
        return;
    }

    /* A handler to remove is a cleanup as well. */
    hasOwnershipCleanupContext =
            (TZrBool)(compiler_has_scope_ownership_cleanups_above_depth(
                              cs, loopLabel->targetScopeStackDepth) ||
                      (!hasFinallyContext && compiler_exit_leaves_try(cs, loopLabel->targetScopeStackDepth)));
    hasSemanticFinallyLoopTransfer = (TZrBool)(
            hasFinallyContext &&
            !hasOwnershipCleanupContext &&
            (stmt->isBreak
                     ? compiler_semantic_cfg_break_through_finally_is_active(
                               cs, semanticTargetBlockId)
                     : compiler_semantic_cfg_continue_through_finally_is_active(
                               cs, semanticTargetBlockId)));
    if (semanticTargetBlockId == ZR_PARSER_CFG_INVALID_BLOCK_ID) {
        if (cs->preSemanticIrCfgActive &&
            !compiler_semantic_cfg_abandon(cs)) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to abandon unmodeled loop exit CFG",
                    node->location);
            return;
        }
        cs->preSemanticIrCfgStartupBlocked = ZR_TRUE;
    }
    if (semanticTargetBlockId != ZR_PARSER_CFG_INVALID_BLOCK_ID &&
        cs->preSemanticIrCfgActive) {
        if (hasSemanticFinallyLoopTransfer) {
            TZrBool redirected = stmt->isBreak
                    ? compiler_semantic_cfg_redirect_break_through_finally(
                              cs, semanticTargetBlockId, node->location)
                    : compiler_semantic_cfg_redirect_continue_through_finally(
                              cs, semanticTargetBlockId, node->location);

            if (!redirected) {
                ZrParser_Compiler_Error(
                        cs,
                        stmt->isBreak
                                ? "Failed to route semantic break through finally"
                                : "Failed to route semantic continue through finally",
                        node->location);
                return;
            }
        } else if (hasFinallyContext || hasOwnershipCleanupContext) {
            if (!compiler_semantic_cfg_abandon(cs)) {
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to abandon unsupported loop cleanup CFG",
                        node->location);
                return;
            }
            cs->preSemanticIrCfgStartupBlocked = ZR_TRUE;
        } else if (!compiler_semantic_cfg_jump_abrupt(
                           cs, semanticTargetBlockId, node->location)) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to record semantic break/continue edge",
                    node->location);
            return;
        }
    }

    exit.kind = stmt->isBreak ? ZR_COMPILER_EXIT_BREAK : ZR_COMPILER_EXIT_CONTINUE;
    exit.targetScopeStackDepth = loopLabel->targetScopeStackDepth;
    exit.targetLabelId = targetLabelId;
    exit.location = node->location;
    compiler_emit_exit(cs, &exit);
}

// 编译 OUT 语句（用于生成器表达式）
void compile_out_statement(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_OUT_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected out statement", node->location);
        return;
    }
    
    SZrOutStatement *stmt = &node->data.outStatement;
    
    // 编译表达式
    if (stmt->expr != ZR_NULL) {
        ZrParser_Expression_Compile(cs, stmt->expr);
        TZrUInt32 valueSlot = cs->lastExpressionSlot;
        if (cs->hasError || valueSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Out expression did not produce a value", stmt->expr->location);
            return;
        }
        
        // 生成生成器输出指令（用于生成器）
        // 注意：生成器机制需要运行时支持，这里先实现基本框架
        // 生成器函数会在运行时通过特殊的调用约定来处理 yield/out
        // 目前先使用 RETURN 指令返回值，后续可以扩展为专门的生成器指令
        // 生成器函数应该标记为可暂停的函数类型
        TZrInstruction returnInst = create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16)valueSlot, 0);
        emit_instruction(cs, returnInst);
        
        // 释放值栈槽（YIELD 会处理值的传递）
        ZrParser_Compiler_TrimStackBy(cs, 1);
    } else {
        ZrParser_Compiler_Error(cs, "Out statement requires an expression", node->location);
    }
}

// 编译 throw 语句
static TZrBool strict_exception_type(SZrCompilerState *cs, const SZrInferredType *type) {
    if (!type->typeName || type->isNullable) return ZR_FALSE;
    SZrString *canonical = ZrCore_String_CreateFromNative(cs->state, "zr.system.exception.Error");
    if (canonical && ZrParser_InferredType_SatisfiesNamedConstraint(cs, type, canonical)) return ZR_TRUE;
    SZrTypePrototypeInfo *proto = type_inference_find_nominal_prototype(cs, type);
    for (unsigned i = 0; proto && i < ZR_PARSER_RECURSIVE_MEMBER_LOOKUP_MAX_DEPTH; ++i) {
        if (proto->importModuleName && !strcmp(ZrCore_String_GetNativeString(proto->importModuleName), "zr.system.exception")) {
            const ZrLibModuleDescriptor *module = ZrLibrary_NativeRegistry_FindModule(cs->state->global, "zr.system.exception");
            const char *name = proto->name ? ZrCore_String_GetNativeString(proto->name) : NULL;
            if (name && strrchr(name, '.')) name = strrchr(name, '.') + 1;
            for (TZrSize j = 0; module && name && j < module->typeCount; ++j) {
                const ZrLibTypeDescriptor *desc = NULL;
                for (TZrSize k = 0; k < module->typeCount; ++k)
                    if (!strcmp(name, module->types[k].name)) { desc = &module->types[k]; break; }
                if (!desc) return ZR_FALSE;
                if (!strcmp(desc->name, "Error")) return ZR_TRUE;
                name = desc->extendsTypeName;
            }
            return ZR_FALSE;
        }
        proto = proto->extendsTypeName ? find_compiler_type_prototype(cs, proto->extendsTypeName) : NULL;
    }
    return ZR_FALSE;
}

void compile_throw_statement(SZrCompilerState *cs, SZrAstNode *node) {
    TZrBool hasSemanticFinallyThrow;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_THROW_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected throw statement", node->location);
        return;
    }
    
    SZrThrowStatement *stmt = &node->data.throwStatement;
    hasSemanticFinallyThrow =
            compiler_semantic_cfg_throw_through_finally_is_active(cs);
    
    // 编译异常表达式
    if (stmt->expr != ZR_NULL) {
        if (cs->state->global->strictProjectTyping) {
            SZrInferredType type;
            ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
            TZrBool accepted = ZrParser_ExpressionType_Infer(cs, stmt->expr, &type) && strict_exception_type(cs, &type);
            ZrParser_InferredType_Free(cs->state, &type);
            if (!accepted) {
                compiler_typing_error(cs, stmt->expr, "strict_throw_type", "Thrown value must derive from Error.",
                                      "Construct an exception from zr.system.exception or throw a typed Error value.");
                return;
            }
        }
        ZrParser_Expression_Compile(cs, stmt->expr);
        TZrUInt32 exceptionSlot = cs->lastExpressionSlot;
        if (cs->hasError || exceptionSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Throw expression did not produce a value", stmt->expr->location);
            return;
        }
        if (!(hasSemanticFinallyThrow
                      ? compiler_semantic_cfg_redirect_throw_through_finally(
                                cs, exceptionSlot, node->location)
                      : compiler_semantic_cfg_terminate_throw(
                                cs, exceptionSlot, node->location))) {
            ZrParser_Compiler_Error(
                    cs,
                    hasSemanticFinallyThrow
                            ? "Failed to route semantic throw through finally"
                            : "Failed to terminate semantic CFG for throw",
                    node->location);
            return;
        }
        
        // 生成 THROW 指令
        TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(THROW), (TZrUInt16)exceptionSlot, 0);
        emit_instruction(cs, inst);
    }
}

// 主编译语句函数

static TZrBool compile_destructuring_infer_source_type(SZrCompilerState *cs,
                                                       SZrAstNode *value,
                                                       SZrInferredType *outSourceType) {
    if (cs == ZR_NULL || value == ZR_NULL || outSourceType == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, outSourceType, ZR_VALUE_TYPE_OBJECT);
    return ZrParser_ExpressionType_Infer(cs, value, outSourceType);
}

static TZrBool compile_destructuring_register_binding_type(SZrCompilerState *cs,
                                                           SZrString *bindingName,
                                                           SZrString *fieldTypeName,
                                                           EZrOwnershipQualifier ownershipQualifier,
                                                           TZrUInt32 stackSlot,
                                                           SZrAstNode *declarationNode,
                                                           SZrFileRange declarationRange) {
    SZrInferredType bindingType;
    TZrBool registered = ZR_FALSE;

    if (cs == ZR_NULL || cs->typeEnv == ZR_NULL || bindingName == ZR_NULL || fieldTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &bindingType, ZR_VALUE_TYPE_OBJECT);
    if (inferred_type_from_type_name(cs, fieldTypeName, &bindingType)) {
        bindingType.ownershipQualifier = ownershipQualifier;
        registered = compile_statement_register_semantic_local(cs,
                                                                bindingName,
                                                                (declarationNode != ZR_NULL &&
                                                                 declarationNode->type == ZR_AST_IDENTIFIER_LITERAL)
                                                                        ? declarationNode->data.identifier.syntaxContext
                                                                        : ZrParser_SyntaxContext_Root(),
                                                                &bindingType,
                                                                stackSlot,
                                                                declarationNode,
                                                                declarationRange,
                                                                ZR_TRUE);
    }
    ZrParser_InferredType_Free(cs->state, &bindingType);
    return registered;
}

/* `let { P } = import("lib")`: the variable holds the type P, so it must not get the frame layout of a struct P. */
static void note_destructured_struct_type(SZrCompilerState *cs, SZrString *fieldName, SZrString *fieldTypeName,
                                          TZrUInt32 stackSlot) {
    SZrInferredType type;

    if (fieldTypeName == ZR_NULL || !ZrCore_String_Equal(fieldName, fieldTypeName) ||
        !compiler_type_prototype_is_inline_value(find_compiler_type_prototype(cs, fieldTypeName))) {
        return;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    compiler_note_struct_variable(cs, stackSlot, &type);
    ZrParser_InferredType_Free(cs->state, &type);
}

static TZrBool destructuring_object_entry_names(SZrAstNode *entry,
                                                SZrString **outBindingName,
                                                SZrString **outFieldName,
                                                SZrFileRange *outLocation) {
    if (outBindingName != ZR_NULL) {
        *outBindingName = ZR_NULL;
    }
    if (outFieldName != ZR_NULL) {
        *outFieldName = ZR_NULL;
    }
    if (outLocation != ZR_NULL) {
        memset(outLocation, 0, sizeof(SZrFileRange));
    }
    if (entry == ZR_NULL || outBindingName == ZR_NULL || outFieldName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (entry->type == ZR_AST_IDENTIFIER_LITERAL) {
        if (entry->data.identifier.name == ZR_NULL) {
            return ZR_FALSE;
        }
        *outBindingName = entry->data.identifier.name;
        *outFieldName = entry->data.identifier.name;
        if (outLocation != ZR_NULL) {
            *outLocation = entry->location;
        }
        return ZR_TRUE;
    }

    if (entry->type == ZR_AST_KEY_VALUE_PAIR) {
        SZrKeyValuePair *pair = &entry->data.keyValuePair;
        if (pair->keyIsComputed ||
            pair->key == ZR_NULL ||
            pair->key->type != ZR_AST_IDENTIFIER_LITERAL ||
            pair->key->data.identifier.name == ZR_NULL ||
            pair->value == ZR_NULL ||
            pair->value->type != ZR_AST_IDENTIFIER_LITERAL ||
            pair->value->data.identifier.name == ZR_NULL) {
            return ZR_FALSE;
        }
        *outBindingName = pair->key->data.identifier.name;
        *outFieldName = pair->value->data.identifier.name;
        if (outLocation != ZR_NULL) {
            *outLocation = entry->location;
        }
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

void compile_statement_register_const_pattern_bindings(
        SZrCompilerState *cs,
        SZrAstNode *pattern) {
    SZrAstNodeArray *entries = ZR_NULL;

    if (cs == ZR_NULL || pattern == ZR_NULL) {
        return;
    }
    if (pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *name = pattern->data.identifier.name;
        if (name != ZR_NULL) {
            ZrCore_Array_Push(cs->state, &cs->constLocalVars, &name);
        }
        return;
    }
    if (pattern->type == ZR_AST_DESTRUCTURING_OBJECT) {
        entries = pattern->data.destructuringObject.keys;
    } else if (pattern->type == ZR_AST_DESTRUCTURING_ARRAY) {
        entries = pattern->data.destructuringArray.keys;
    }
    if (entries == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0u; index < entries->count; index++) {
        SZrAstNode *entry = entries->nodes[index];
        SZrString *bindingName = ZR_NULL;
        SZrString *fieldName = ZR_NULL;

        if (entry == ZR_NULL) {
            continue;
        }
        if (pattern->type == ZR_AST_DESTRUCTURING_OBJECT) {
            if (!destructuring_object_entry_names(
                        entry, &bindingName, &fieldName, ZR_NULL)) {
                continue;
            }
            ZR_UNUSED_PARAMETER(fieldName);
        } else if (entry->type == ZR_AST_IDENTIFIER_LITERAL) {
            bindingName = entry->data.identifier.name;
        }
        if (bindingName != ZR_NULL) {
            ZrCore_Array_Push(
                    cs->state, &cs->constLocalVars, &bindingName);
        }
    }
}

void compile_destructuring_object(SZrCompilerState *cs, SZrAstNode *pattern, SZrAstNode *value) {
    SZrInferredType sourceType;
    TZrBool sourceTypeInitialized = ZR_FALSE;
    TZrBool hasTypedSource = ZR_FALSE;

    memset(&sourceType, 0, sizeof(sourceType));

    if (cs == ZR_NULL || pattern == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (pattern->type != ZR_AST_DESTRUCTURING_OBJECT) {
        ZrParser_Compiler_Error(cs, "Expected destructuring object pattern", pattern->location);
        return;
    }
    
    // 1. 编译右侧表达式（例如 import("math")）
    // 如果 value 为 NULL，表示值已经在栈上（例如在 foreach 中）
    TZrUInt32 sourceSlot;
    if (value != ZR_NULL) {
        ZrParser_Expression_Compile(cs, value);
        sourceSlot = cs->lastExpressionSlot;
        if (cs->hasError || sourceSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Destructuring source expression did not produce a value", value->location);
            return;
        }
        hasTypedSource = compile_destructuring_infer_source_type(cs, value, &sourceType);
        sourceTypeInitialized = ZR_TRUE;
        hasTypedSource = (TZrBool)(hasTypedSource && sourceType.typeName != ZR_NULL);
    } else {
        // 值已经在栈上，使用栈顶的值
        if (cs->stackSlotCount == 0) {
            ZrParser_Compiler_Error(cs, "Destructuring assignment requires a value on stack", pattern->location);
            return;
        }
        sourceSlot = (TZrUInt32)(cs->stackSlotCount - 1);  // 使用栈顶的值
    }
    
    // 2. 遍历所有键，为每个键分配局部变量并获取值
    SZrDestructuringObject *destruct = &pattern->data.destructuringObject;
    if (destruct->keys != ZR_NULL) {
        for (TZrSize i = 0; i < destruct->keys->count; i++) {
            SZrAstNode *keyNode = destruct->keys->nodes[i];
            SZrAstNode *bindingNode;
            SZrString *bindingName = ZR_NULL;
            SZrString *fieldName = ZR_NULL;
            SZrFileRange bindingLocation;
            if (!destructuring_object_entry_names(keyNode, &bindingName, &fieldName, &bindingLocation)) {
                continue;  // 跳过无效的键
            }
            
            if (bindingName == ZR_NULL || fieldName == ZR_NULL) {
                continue;
            }
            if (hasTypedSource &&
                compiler_report_missing_native_module_member(
                        cs, sourceType.typeName, fieldName, bindingLocation)) {
                break;
            }
            if (value != ZR_NULL && value->type == ZR_AST_IMPORT_EXPRESSION && hasTypedSource &&
                compiler_module_exports_function(cs, sourceType.typeName, fieldName)) {
                continue; /* compiler_declare_destructured_functions */
            }
            bindingNode = keyNode;
            if (bindingNode != ZR_NULL && bindingNode->type == ZR_AST_KEY_VALUE_PAIR) {
                bindingNode = bindingNode->data.keyValuePair.key;
            }
            if (bindingNode == ZR_NULL) {
                continue;
            }
            
            // 分配局部变量槽位
            TZrUInt32 varIndex = allocate_local_var_with_context(
                    cs,
                    bindingName,
                    (bindingNode->type == ZR_AST_IDENTIFIER_LITERAL)
                            ? bindingNode->data.identifier.syntaxContext
                            : ZrParser_SyntaxContext_Root());
            
            TZrUInt32 memberId = compiler_get_or_add_member_entry(cs, fieldName);
            SZrString *fieldTypeName = ZR_NULL;
            TZrBool isStaticField = ZR_FALSE;
            EZrOwnershipQualifier fieldOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            TZrBool canEmitMemberSlot = hasTypedSource &&
                                        resolve_declared_field_member_access(cs,
                                                                             sourceType.typeName,
                                                                             fieldName,
                                                                             &fieldTypeName,
                                                                             &isStaticField,
                                                                             &fieldOwnershipQualifier);
            TZrUInt32 valueSlot = allocate_stack_slot(cs);
            if (canEmitMemberSlot) {
                if (!emit_member_slot_get(cs, valueSlot, sourceSlot, memberId, bindingLocation)) {
                    break;
                }
            } else {
                TZrInstruction getTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                                                   (TZrUInt16)valueSlot,
                                                                   (TZrUInt16)sourceSlot,
                                                                   (TZrUInt16)memberId);
                emit_instruction(cs, getTableInst);
            }
            
            // 将值存储到局部变量
            TZrInstruction setStackInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)varIndex, (TZrInt32)valueSlot);
            emit_instruction(cs, setStackInst);
            if (canEmitMemberSlot) {
                if (!compile_destructuring_register_binding_type(cs,
                                                                 bindingName,
                                                                 fieldTypeName,
                                                                 fieldOwnershipQualifier,
                                                                 varIndex,
                                                                 bindingNode,
                                                                 bindingNode->location)) {
                    ZrParser_Compiler_Error(
                            cs,
                            "Failed to register destructured variable in pre-execution Semantic IR",
                            bindingNode->location);
                    break;
                }
                note_destructured_struct_type(cs, fieldName, fieldTypeName, varIndex);
            }
            
            ZrParser_Compiler_TrimStackBy(cs, 1);
            if (canEmitMemberSlot && bindingNode->type == ZR_AST_IDENTIFIER_LITERAL) {
                compiler_share_captured_binding(cs, &bindingNode->data.identifier, bindingNode->location);
            }
        }
    }
    
    // 3. 释放源对象栈槽（只有在 value 不为 NULL 时才释放，因为如果是 NULL，值已经在栈上且需要保留）
    if (value != ZR_NULL) {
        ZrParser_Compiler_TrimStackBy(cs, 1);
    }

    if (sourceTypeInitialized) {
        ZrParser_InferredType_Free(cs->state, &sourceType);
    }
}

// 编译解构数组赋值：var [elem1, elem2, ...] = value;
void compile_destructuring_array(SZrCompilerState *cs, SZrAstNode *pattern, SZrAstNode *value) {
    if (cs == ZR_NULL || pattern == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (pattern->type != ZR_AST_DESTRUCTURING_ARRAY) {
        ZrParser_Compiler_Error(cs, "Expected destructuring array pattern", pattern->location);
        return;
    }
    
    // 1. 编译右侧表达式（例如 arr3）
    // 如果 value 为 NULL，表示值已经在栈上（例如在 foreach 中）
    TZrUInt32 sourceSlot;
    if (value != ZR_NULL) {
        ZrParser_Expression_Compile(cs, value);
        sourceSlot = cs->lastExpressionSlot;
        if (cs->hasError || sourceSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Destructuring source expression did not produce a value", value->location);
            return;
        }
    } else {
        // 值已经在栈上，使用栈顶的值
        if (cs->stackSlotCount == 0) {
            ZrParser_Compiler_Error(cs, "Destructuring assignment requires a value on stack", pattern->location);
            return;
        }
        sourceSlot = (TZrUInt32)(cs->stackSlotCount - 1);  // 使用栈顶的值
    }
    
    // 2. 遍历所有索引，为每个元素分配局部变量并获取值
    SZrDestructuringArray *destruct = &pattern->data.destructuringArray;
    if (destruct->keys != ZR_NULL) {
        for (TZrSize i = 0; i < destruct->keys->count; i++) {
            SZrAstNode *elemNode = destruct->keys->nodes[i];
            if (elemNode == ZR_NULL || elemNode->type != ZR_AST_IDENTIFIER_LITERAL) {
                continue;  // 跳过无效的元素
            }
            
            SZrString *elemName = elemNode->data.identifier.name;
            if (elemName == ZR_NULL) {
                continue;
            }
            
            // 分配局部变量槽位
            TZrUInt32 varIndex = allocate_local_var_with_context(
                    cs, elemName, elemNode->data.identifier.syntaxContext);
            
            // 创建索引常量（整数 i）
            SZrTypeValue indexValue;
            ZrCore_Value_InitAsInt(cs->state, &indexValue, (TZrInt64)i);
            TZrUInt32 indexConstantIndex = add_constant(cs, &indexValue);
            
            // 将索引压栈
            TZrUInt32 indexSlot = allocate_stack_slot(cs);
            TZrInstruction getIndexInst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)indexSlot, (TZrInt32)indexConstantIndex);
            emit_instruction(cs, getIndexInst);
            
            // 使用 GET_BY_INDEX 从数组中获取值
            TZrUInt32 valueSlot = allocate_stack_slot(cs);
            TZrInstruction getTableInst = create_instruction_2(ZR_INSTRUCTION_ENUM(GET_BY_INDEX), (TZrUInt16)valueSlot, (TZrUInt16)sourceSlot, (TZrUInt16)indexSlot);
            emit_instruction(cs, getTableInst);
            
            // 将值存储到局部变量
            TZrInstruction setStackInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)varIndex, (TZrInt32)valueSlot);
            emit_instruction(cs, setStackInst);
            
            // 释放临时栈槽（indexSlot 和 valueSlot）
            ZrParser_Compiler_TrimStackBy(cs, 2);
        }
    }
    
    // 3. 释放源数组栈槽（只有在 value 不为 NULL 时才释放，因为如果是 NULL，值已经在栈上且需要保留）
    if (value != ZR_NULL) {
        ZrParser_Compiler_TrimStackBy(cs, 1);
    }
}
