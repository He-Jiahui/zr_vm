//
// Created by Auto on 2025/01/XX.
//

#include "compiler_internal.h"
#include "compiler/expression/compile_expression_internal.h"
#include "compiler_type_value_alias.h"

void compiler_register_scope_cleanup_slot(
        SZrCompilerState *cs,
        TZrUInt32 slot,
        EZrOwnershipBuiltinKind ownershipBuiltinKind,
        TZrUInt32 sourceSlot) {
    SZrScope *scope;
    SZrScopeCleanupRegistration registration;

    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    scope = cs->scopeStack.length > 0
                    ? (SZrScope *)ZrCore_Array_Get(
                              &cs->scopeStack, cs->scopeStack.length - 1)
                    : ZR_NULL;
    if (scope == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0u; index < scope->cleanupRegistrations.length; index++) {
        const SZrScopeCleanupRegistration *existing =
                (const SZrScopeCleanupRegistration *)ZrCore_Array_Get(
                        &scope->cleanupRegistrations, index);

        if (existing != ZR_NULL &&
            existing->slot == slot &&
            existing->sourceSlot == sourceSlot &&
            existing->ownershipBuiltinKind == ownershipBuiltinKind) {
            return;
        }
    }

    if (ownershipBuiltinKind == ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
        (ownershipBuiltinKind == ZR_OWNERSHIP_BUILTIN_KIND_DROP &&
         sourceSlot == slot)) {
        emit_instruction(cs,
                         create_instruction_0(
                                 ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED),
                                 (TZrUInt16)slot));
    }

    registration.slot = slot;
    registration.sourceSlot = sourceSlot;
    registration.ownershipBuiltinKind = ownershipBuiltinKind;
    ZrCore_Array_Push(cs->state, &scope->cleanupRegistrations, &registration);
    scope->cleanupRegistrationCount++;
}

static TZrBool find_function_in_loop(const SZrAstNode *node, void *context) {
    ZR_UNUSED_PARAMETER(context);
    return (TZrBool)(node->type != ZR_AST_LAMBDA_EXPRESSION && node->type != ZR_AST_FUNCTION_DECLARATION);
}

TZrUInt32 compiler_reserve_loop_round_slot(SZrCompilerState *cs, SZrAstNode *body) {
    static const TZrChar roundName[] = "__zr_loopRound";
    SZrString *name;

    if (cs->hasError || body == ZR_NULL || ZrParser_Ast_Visit(body, find_function_in_loop, ZR_NULL)) {
        return ZR_PARSER_SLOT_NONE;
    }
    name = ZrCore_String_Create(cs->state, roundName, sizeof(roundName) - 1u);
    compiler_advance_stack_to_fresh_slot(cs);
    return allocate_local_var(cs, name);
}

TZrBool compiler_begin_loop_round(SZrCompilerState *cs, TZrUInt32 roundSlot) {
    if (cs->hasError || roundSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    enter_scope(cs);
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)roundSlot,
                                              (TZrInt32)compiler_get_cached_null_constant_index(cs)));
    compiler_register_scope_cleanup_slot(cs, roundSlot, ZR_OWNERSHIP_BUILTIN_KIND_NONE, ZR_PARSER_SLOT_NONE);
    return ZR_TRUE;
}

TZrBool compiler_current_scope_has_cleanup_for_source(
        SZrCompilerState *cs,
        TZrUInt32 sourceSlot) {
    SZrScope *scope;

    if (cs == ZR_NULL || cs->scopeStack.length == 0u) {
        return ZR_FALSE;
    }
    scope = (SZrScope *)ZrCore_Array_Get(
            &cs->scopeStack, cs->scopeStack.length - 1u);
    if (scope == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < scope->cleanupRegistrations.length; index++) {
        const SZrScopeCleanupRegistration *registration =
                (const SZrScopeCleanupRegistration *)ZrCore_Array_Get(
                        &scope->cleanupRegistrations, index);
        if (registration != ZR_NULL &&
            (registration->ownershipBuiltinKind == ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
             registration->ownershipBuiltinKind == ZR_OWNERSHIP_BUILTIN_KIND_DROP) &&
            (registration->slot == sourceSlot ||
             registration->sourceSlot == sourceSlot)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

TZrBool compiler_register_scope_close_proxy(
        SZrCompilerState *cs,
        TZrUInt32 proxySlot,
        TZrUInt32 sourceSlot) {
    SZrScope *scope;
    SZrScopeCleanupRegistration registration;
    TZrUInt32 nullConstantIndex;

    if (cs == ZR_NULL || cs->hasError ||
        cs->scopeStack.length == 0u ||
        sourceSlot == ZR_PARSER_SLOT_NONE ||
        proxySlot == ZR_PARSER_SLOT_NONE ||
        sourceSlot >= proxySlot ||
        proxySlot > UINT16_MAX) {
        return ZR_FALSE;
    }
    scope = (SZrScope *)ZrCore_Array_Get(
            &cs->scopeStack, cs->scopeStack.length - 1u);
    if (scope == ZR_NULL) {
        return ZR_FALSE;
    }
    nullConstantIndex = compiler_get_cached_null_constant_index(cs);
    if (cs->hasError || nullConstantIndex == ZR_PARSER_INDEX_NONE) {
        return ZR_FALSE;
    }

    /* The runtime proxy requires a high, empty VALUE slot; it does not copy source. */
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                          (TZrUInt16)proxySlot,
                                          (TZrInt32)nullConstantIndex));
    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(MARK_CLOSE_PROXY),
                                          (TZrUInt16)proxySlot,
                                          (TZrUInt16)sourceSlot,
                                          0u));
    if (cs->hasError) {
        return ZR_FALSE;
    }

    /* One proxy marker is popped by the ordinary NONE cleanup's CLOSE_SCOPE(1). */
    registration.slot = proxySlot;
    registration.sourceSlot = sourceSlot;
    registration.ownershipBuiltinKind = ZR_OWNERSHIP_BUILTIN_KIND_NONE;
    ZrCore_Array_Push(cs->state, &scope->cleanupRegistrations, &registration);
    scope->cleanupRegistrationCount++;
    return !cs->hasError;
}

void compiler_register_owner_cleanup_slot(
        SZrCompilerState *cs,
        TZrUInt32 slot,
        EZrOwnershipQualifier ownershipQualifier) {
    if (ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_UNIQUE &&
        ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_SHARED &&
        ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_WEAK) {
        return;
    }

    compiler_register_scope_cleanup_slot(cs,
                                         slot,
                                         ZR_OWNERSHIP_BUILTIN_KIND_DROP,
                                         slot);
}

void compiler_register_typed_owner_cleanup_slot(
        SZrCompilerState *cs,
        TZrUInt32 slot,
        const SZrType *typeInfo) {
    EZrOwnershipQualifier ownershipQualifier;
    const SZrType *innerType = ZR_NULL;

    if (typeInfo == ZR_NULL) {
        return;
    }

    ownershipQualifier = typeInfo->ownershipQualifier;
    if (ZrParser_AstType_TryUnwrapOwnershipGeneric(
                typeInfo, &ownershipQualifier, &innerType)) {
        ZR_UNUSED_PARAMETER(innerType);
    }
    compiler_register_owner_cleanup_slot(cs, slot, ownershipQualifier);
}

TZrBool compiler_inferred_type_requires_scope_cleanup(
        SZrCompilerState *cs,
        const SZrInferredType *typeInfo) {
    SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || typeInfo == ZR_NULL) {
        return ZR_FALSE;
    }
    if (typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
        typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED ||
        typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_WEAK) {
        return ZR_TRUE;
    }
    if (typeInfo->typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype(cs, typeInfo->typeName);
    for (TZrSize index = 0u;
         prototype != ZR_NULL && index < prototype->members.length;
         index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get(
                        &prototype->members, index);

        if (member != ZR_NULL &&
            ((member->isMetaMethod && member->metaType == ZR_META_CLOSE) ||
             member->contractRole == ZR_MEMBER_CONTRACT_ROLE_POOL_RELEASE)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

void compiler_register_inferred_close_cleanup_slot(
        SZrCompilerState *cs,
        TZrUInt32 slot,
        const SZrInferredType *typeInfo) {
    if (cs == ZR_NULL || typeInfo == ZR_NULL || typeInfo->typeName == ZR_NULL ||
        typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
        typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED ||
        typeInfo->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_WEAK) {
        return;
    }

    if (compiler_inferred_type_requires_scope_cleanup(cs, typeInfo) &&
        !compiler_find_inline_type_layout_for_inferred(cs, typeInfo, ZR_NULL, ZR_NULL, ZR_NULL)) {
        compiler_register_scope_cleanup_slot(
                cs,
                slot,
                ZR_OWNERSHIP_BUILTIN_KIND_NONE,
                ZR_PARSER_SLOT_NONE);
    }
}

static void emit_scope_cleanup_registration(SZrCompilerState *cs,
                                            const SZrScopeCleanupRegistration *registration) {
    if (cs == ZR_NULL || registration == ZR_NULL || cs->hasError) {
        return;
    }

    switch (registration->ownershipBuiltinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_DROP),
                                                   (TZrUInt16)registration->slot,
                                                   (TZrUInt16)registration->slot,
                                                   0));
            if (registration->sourceSlot == registration->slot) {
                emit_instruction(cs,
                                 create_instruction_0(
                                         ZR_INSTRUCTION_ENUM(CLOSE_SCOPE), 1u));
            }
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN:
            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_RETURN_LOAN),
                                                  (TZrUInt16)registration->sourceSlot,
                                                  (TZrUInt16)registration->slot,
                                                  0));
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        default:
            emit_instruction(cs,
                             create_instruction_0(ZR_INSTRUCTION_ENUM(CLOSE_SCOPE), 1u));
            break;
    }
}

TZrBool compiler_has_scope_cleanups_between(SZrCompilerState *cs, TZrSize targetScopeStackDepth,
                                            TZrSize scopeStackDepth) {
    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (scopeStackDepth > cs->scopeStack.length) {
        scopeStackDepth = cs->scopeStack.length;
    }

    for (TZrSize scopeIndex = targetScopeStackDepth; scopeIndex < scopeStackDepth; scopeIndex++) {
        SZrScope *scope = (SZrScope *)ZrCore_Array_Get(&cs->scopeStack, scopeIndex);
        if (scope == ZR_NULL || !scope->cleanupRegistrations.isValid) {
            continue;
        }

        for (TZrSize registrationIndex = 0;
             registrationIndex < scope->cleanupRegistrations.length;
             registrationIndex++) {
            const SZrScopeCleanupRegistration *registration =
                    (const SZrScopeCleanupRegistration *)ZrCore_Array_Get(&scope->cleanupRegistrations,
                                                                          registrationIndex);
            if (registration != ZR_NULL) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

TZrBool compiler_has_scope_ownership_cleanups_above_depth(SZrCompilerState *cs,
                                                          TZrSize targetScopeStackDepth) {
    return (TZrBool)(cs != ZR_NULL &&
                     compiler_has_scope_cleanups_between(cs, targetScopeStackDepth, cs->scopeStack.length));
}

/* A nested function runs on its own: leaving it does not leave the scopes around its declaration. */
TZrSize current_function_scope_depth(const SZrCompilerState *cs) {
    TZrSize depth = cs->scopeStack.length;

    while (depth > 0u && ((const SZrScope *)ZrCore_Array_Get((SZrArray *)&cs->scopeStack, depth - 1u))->function ==
                                 cs->currentFunction) {
        depth--;
    }
    return depth;
}

TZrBool compiler_has_active_scope_ownership_cleanups(SZrCompilerState *cs) {
    return (TZrBool)(cs != ZR_NULL &&
                     compiler_has_scope_ownership_cleanups_above_depth(cs, current_function_scope_depth(cs)));
}

void compiler_emit_scope_cleanups_between(SZrCompilerState *cs, TZrSize targetScopeStackDepth,
                                          TZrSize scopeStackDepth) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    if (scopeStackDepth > cs->scopeStack.length) {
        scopeStackDepth = cs->scopeStack.length;
    }

    for (TZrSize scopeIndex = scopeStackDepth; scopeIndex > targetScopeStackDepth; scopeIndex--) {
        SZrScope *scope = (SZrScope *)ZrCore_Array_Get(&cs->scopeStack, scopeIndex - 1);
        if (scope == ZR_NULL || !scope->cleanupRegistrations.isValid) {
            continue;
        }

        for (TZrSize registrationIndex = scope->cleanupRegistrations.length;
             registrationIndex > 0;
             registrationIndex--) {
            const SZrScopeCleanupRegistration *registration =
                    (const SZrScopeCleanupRegistration *)ZrCore_Array_Get(&scope->cleanupRegistrations,
                                                                          registrationIndex - 1);
            if (registration == ZR_NULL) {
                continue;
            }

            emit_scope_cleanup_registration(cs, registration);
            if (cs->hasError) {
                return;
            }
        }
    }
}

void compiler_emit_active_scope_ownership_cleanups(SZrCompilerState *cs) {
    if (cs != ZR_NULL) {
        compiler_emit_scope_cleanups_between(cs, current_function_scope_depth(cs), cs->scopeStack.length);
    }
}

void enter_scope(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    SZrScope scope;
    scope.startVarIndex = cs->localVarCount;
    scope.cleanupRegistrationCount = 0;
    scope.typeValueAliasStartIndex = cs->typeValueAliases.length;
    scope.preserveTypeValueAliases = (TZrBool)(cs->scopeStack.length == 0U &&
                                             cs->currentFunctionNode == ZR_NULL);
    ZrCore_Array_Init(cs->state,
                      &scope.cleanupRegistrations,
                      sizeof(SZrScopeCleanupRegistration),
                      ZR_PARSER_INITIAL_CAPACITY_SMALL);
    scope.depth = (TZrUInt32)cs->scopeStack.length;
    // 如果当前编译器有父编译器，则新作用域的父编译器就是当前编译器
    // 否则，如果当前编译器是顶层编译器，其父编译器为NULL
    scope.parentCompiler = cs->currentFunction != ZR_NULL ? cs : ZR_NULL;
    scope.function = cs->currentFunction;

    ZrCore_Array_Push(cs->state, &cs->scopeStack, &scope);
}

// 退出作用域
void exit_scope(SZrCompilerState *cs) {
    if (cs == ZR_NULL) {
        return;
    }

    if (cs->scopeStack.length == 0) {
        return;
    }

    SZrScope *scope = (SZrScope *) ZrCore_Array_Pop(&cs->scopeStack);
    if (scope != ZR_NULL) {
        if (scope->cleanupRegistrations.isValid && scope->cleanupRegistrations.length > 0) {
            TZrSize index = scope->cleanupRegistrations.length;
            while (index > 0) {
                const SZrScopeCleanupRegistration *registration;

                index--;
                registration = (const SZrScopeCleanupRegistration *)ZrCore_Array_Get(&scope->cleanupRegistrations, index);
                emit_scope_cleanup_registration(cs, registration);
                if (cs->hasError) {
                    break;
                }
            }
        }

        // 标记作用域内变量的结束位置
        TZrMemoryOffset endOffset = (TZrMemoryOffset) cs->instructionCount;
        // 内层作用域的变量也在 startVarIndex 之后，它们已有自己的结束位置
        for (TZrSize i = scope->startVarIndex; i < cs->localVars.length; i++) {
            SZrFunctionLocalVariable *var = (SZrFunctionLocalVariable *) ZrCore_Array_Get(&cs->localVars, i);
            if (var != ZR_NULL && var->offsetDead == 0) {
                var->offsetDead = endOffset;
            }
        }

        ZrCore_Array_Free(cs->state, &scope->cleanupRegistrations);
        if (!scope->preserveTypeValueAliases) {
            compiler_truncate_type_value_aliases(cs, scope->typeValueAliasStartIndex);
        }
    }
}

// 进入类型作用域（推入新环境）
void enter_type_scope(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }
    
    // 创建新的类型环境
    SZrTypeEnvironment *newEnv = ZrParser_TypeEnvironment_New(cs->state);
    if (newEnv == ZR_NULL) {
        return;
    }
    
    // 设置父环境为当前环境
    newEnv->parent = cs->typeEnv;
    newEnv->semanticContext = (cs->typeEnv != ZR_NULL)
                                  ? cs->typeEnv->semanticContext
                                  : cs->semanticContext;
    
    // 将当前环境推入栈
    if (cs->typeEnv != ZR_NULL) {
        ZrCore_Array_Push(cs->state, &cs->typeEnvStack, &cs->typeEnv);
    }
    
    // 设置新环境为当前环境
    cs->typeEnv = newEnv;
}

// 退出类型作用域（弹出环境）
void exit_type_scope(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (cs->typeEnvStack.length == 0) {
        // 如果栈为空，说明这是最外层环境，只需要释放当前环境
        if (cs->typeEnv != ZR_NULL) {
            ZrParser_TypeEnvironment_Free(cs->state, cs->typeEnv);
            cs->typeEnv = ZR_NULL;
        }
        return;
    }
    
    // 释放当前环境
    if (cs->typeEnv != ZR_NULL) {
        ZrParser_TypeEnvironment_Free(cs->state, cs->typeEnv);
    }
    
    // 从栈中弹出父环境
    SZrTypeEnvironment **parentEnvPtr = (SZrTypeEnvironment **)ZrCore_Array_Pop(&cs->typeEnvStack);
    if (parentEnvPtr != ZR_NULL) {
        cs->typeEnv = *parentEnvPtr;
    } else {
        cs->typeEnv = ZR_NULL;
    }
}

/* Callable parameters and locals must not be published in the enclosing type
 * environment. Unlike the legacy foreach scope, this scope has an explicit
 * owner and can be restored even after compilation sets hasError. */
TZrBool compiler_callable_type_scope_begin(
        SZrCompilerState *cs, SZrCompilerCallableTypeScope *scope) {
    SZrTypeEnvironment *child;

    if (cs == ZR_NULL || scope == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    scope->parent = cs->typeEnv;
    scope->child = ZR_NULL;
    scope->stackDepth = cs->typeEnvStack.length;
    child = ZrParser_TypeEnvironment_New(cs->state);
    if (child == ZR_NULL) {
        return ZR_FALSE;
    }

    child->parent = scope->parent;
    child->semanticContext = scope->parent != ZR_NULL
                                     ? scope->parent->semanticContext
                                     : cs->semanticContext;
    scope->child = child;
    cs->typeEnv = child;
    return ZR_TRUE;
}

TZrBool compiler_callable_type_scope_end(
        SZrCompilerState *cs, SZrCompilerCallableTypeScope *scope) {
    SZrTypeEnvironment *current;

    if (cs == ZR_NULL || scope == ZR_NULL || scope->child == ZR_NULL ||
        cs->typeEnvStack.length < scope->stackDepth) {
        return ZR_FALSE;
    }

    /* A failed foreach body may leave its child scope on the stack because
     * exit_type_scope skips cleanup when hasError is set. Validate the whole
     * parent chain before freeing any environment. */
    current = cs->typeEnv;
    for (TZrSize index = cs->typeEnvStack.length;
         index > scope->stackDepth; index--) {
        SZrTypeEnvironment **parentPtr =
                (SZrTypeEnvironment **)ZrCore_Array_Get(
                        &cs->typeEnvStack, index - 1U);
        if (current == ZR_NULL || current == scope->child ||
            parentPtr == ZR_NULL || *parentPtr != current->parent) {
            return ZR_FALSE;
        }
        current = *parentPtr;
    }
    if (current != scope->child || scope->child->parent != scope->parent) {
        return ZR_FALSE;
    }

    while (cs->typeEnvStack.length > scope->stackDepth) {
        SZrTypeEnvironment *nested = cs->typeEnv;
        SZrTypeEnvironment **parentPtr =
                (SZrTypeEnvironment **)ZrCore_Array_Pop(&cs->typeEnvStack);
        cs->typeEnv = *parentPtr;
        ZrParser_TypeEnvironment_Free(cs->state, nested);
    }
    cs->typeEnv = scope->parent;
    ZrParser_TypeEnvironment_Free(cs->state, scope->child);
    scope->child = ZR_NULL;
    return ZR_TRUE;
}

// 创建标签
TZrSize create_label(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->hasError) {
        return ZR_PARSER_LABEL_ID_NONE;
    }

    SZrLabel label;
    label.instructionIndex = cs->instructionCount;
    label.isResolved = ZR_FALSE;

    ZrCore_Array_Push(cs->state, &cs->labels, &label);
    return cs->labels.length - 1;
}

static void compiler_store_relative_jump_offset(
        TZrInstruction *instruction,
        TZrInt32 offset) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return;
    }
    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode == ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE) ||
        opcode == ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST) ||
        opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NULL)) {
        instruction->instruction.operand.operand1[1] =
                (TZrUInt16)(TZrInt16)offset;
        return;
    }
    instruction->instruction.operand.operand2[0] = offset;
}

// 解析标签
void resolve_label(SZrCompilerState *cs, TZrSize labelId) {
    if (cs == ZR_NULL || cs->hasError || labelId >= cs->labels.length) {
        return;
    }

    SZrLabel *label = (SZrLabel *) ZrCore_Array_Get(&cs->labels, labelId);
    if (label != ZR_NULL) {
        label->instructionIndex = cs->instructionCount;
        label->isResolved = ZR_TRUE;

        // 填充所有指向该标签的跳转指令的偏移量
        for (TZrSize i = 0; i < cs->pendingJumps.length; i++) {
            SZrPendingJump *pendingJump = (SZrPendingJump *) ZrCore_Array_Get(&cs->pendingJumps, i);
            if (pendingJump != ZR_NULL && pendingJump->labelId == labelId &&
                pendingJump->instructionIndex < cs->instructions.length) {
                TZrInstruction *jumpInst =
                        (TZrInstruction *) ZrCore_Array_Get(&cs->instructions, pendingJump->instructionIndex);
                if (jumpInst != ZR_NULL) {
                    // 计算相对偏移：目标指令索引 - (当前指令索引 + 1)
                    // 因为 ZR_INSTRUCTION_FETCH 已经将 PC 指向下一条指令，所以需要 -1
                    TZrInt32 offset = (TZrInt32) label->instructionIndex - (TZrInt32) pendingJump->instructionIndex - 1;
                    compiler_store_relative_jump_offset(jumpInst, offset);
                }
            }
        }

        for (TZrSize i = 0; i < cs->pendingAbsolutePatches.length; i++) {
            SZrPendingAbsolutePatch *pendingPatch =
                    (SZrPendingAbsolutePatch *)ZrCore_Array_Get(&cs->pendingAbsolutePatches, i);
            if (pendingPatch != ZR_NULL && pendingPatch->labelId == labelId &&
                pendingPatch->instructionIndex < cs->instructions.length) {
                TZrInstruction *inst =
                        (TZrInstruction *)ZrCore_Array_Get(&cs->instructions, pendingPatch->instructionIndex);
                if (inst != ZR_NULL) {
                    inst->instruction.operand.operand2[0] = (TZrInt32)label->instructionIndex;
                }
            }
        }
    }
}

// 添加待解析的跳转（在 compiler.c 中定义，在 ZrParser_Statement_Compile.c 和 ZrParser_Expression_Compile.c 中使用）
void add_pending_jump(SZrCompilerState *cs, TZrSize instructionIndex, TZrSize labelId) {
    SZrLabel *label;

    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    if (labelId < cs->labels.length) {
        label = (SZrLabel *)ZrCore_Array_Get(&cs->labels, labelId);
        if (label != ZR_NULL && label->isResolved && instructionIndex < cs->instructions.length) {
            TZrInstruction *jumpInst =
                    (TZrInstruction *)ZrCore_Array_Get(&cs->instructions, instructionIndex);
            if (jumpInst != ZR_NULL) {
                compiler_store_relative_jump_offset(
                        jumpInst,
                        (TZrInt32)label->instructionIndex -
                                (TZrInt32)instructionIndex - 1);
            }
            return;
        }
    }

    SZrPendingJump pendingJump;
    pendingJump.instructionIndex = instructionIndex;
    pendingJump.labelId = labelId;

    ZrCore_Array_Push(cs->state, &cs->pendingJumps, &pendingJump);
}

void add_pending_absolute_patch(SZrCompilerState *cs, TZrSize instructionIndex, TZrSize labelId) {
    SZrPendingAbsolutePatch pendingPatch;

    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    if (labelId < cs->labels.length && instructionIndex < cs->instructions.length) {
        SZrLabel *label = (SZrLabel *)ZrCore_Array_Get(&cs->labels, labelId);
        if (label != ZR_NULL && label->isResolved) {
            TZrInstruction *instruction =
                    (TZrInstruction *)ZrCore_Array_Get(&cs->instructions, instructionIndex);
            if (instruction != ZR_NULL) {
                instruction->instruction.operand.operand2[0] = (TZrInt32)label->instructionIndex;
            }
            return;
        }
    }

    pendingPatch.instructionIndex = instructionIndex;
    pendingPatch.labelId = labelId;
    ZrCore_Array_Push(cs->state, &cs->pendingAbsolutePatches, &pendingPatch);
}

// 外部变量分析辅助函数（用于闭包捕获）

// TODO: 记录引用的外部变量（简化实现：直接添加到列表）
