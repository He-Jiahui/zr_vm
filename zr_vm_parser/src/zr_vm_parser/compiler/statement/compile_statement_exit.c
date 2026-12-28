#include "compiler/statement/compile_statement_internal.h"

/* An exit runs the finally block of a try statement first, then goes on at a label behind that statement. */
static void exit_through_finally(SZrCompilerState *cs, const SZrCompilerExit *exit,
                                 const SZrCompilerTryContext *context, TZrSize labelId) {
    /* The value of a return waits in a slot, so that this step can be a plain jump. */
    const EZrInstructionCode opcode = exit->kind == ZR_COMPILER_EXIT_CONTINUE
                                              ? ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE)
                                              : ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK);
    const TZrSize pendingIndex = cs->instructionCount;

    emit_instruction(cs, create_instruction_1(opcode, 0, 0));
    add_pending_absolute_patch(cs, pendingIndex, labelId);
    emit_jump_to_label(cs, context->finallyLabelId);
}

static void continue_behind_try(SZrCompilerState *cs, const SZrCompilerExit *exit,
                                const SZrCompilerTryContext *context) {
    SZrCompilerTryExit tryExit;

    tryExit.exit = *exit;
    tryExit.function = cs->currentFunction;
    tryExit.handlerIndex = context->handlerIndex;
    tryExit.labelId = create_label(cs);
    if (exit->kind == ZR_COMPILER_EXIT_RETURN && exit->resultSlot != context->returnSlot) {
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)context->returnSlot,
                                                  (TZrInt32)exit->resultSlot));
        tryExit.exit.resultSlot = context->returnSlot;
    }
    ZrCore_Array_Push(cs->state, &cs->tryExits, &tryExit);
    exit_through_finally(cs, exit, context, tryExit.labelId);
}

/* Returns whether the function has a try statement with a finally block around the first contextCount contexts. */
static TZrBool has_outer_finally(SZrCompilerState *cs, TZrSize contextCount) {
    for (TZrSize index = contextCount; index > 0u; index--) {
        const SZrCompilerTryContext *context =
                (const SZrCompilerTryContext *)ZrCore_Array_Get(&cs->tryContextStack, index - 1u);

        if (context->function != cs->currentFunction) {
            break;
        }
        if (context->finallyLabelId != ZR_PARSER_LABEL_ID_NONE) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

void compiler_emit_exit(SZrCompilerState *cs, const SZrCompilerExit *exit) {
    TZrSize scopeDepth = cs->scopeStack.length;

    for (TZrSize index = cs->tryContextStack.length; index > 0u && !cs->hasError; index--) {
        const SZrCompilerTryContext context =
                *(const SZrCompilerTryContext *)ZrCore_Array_Get(&cs->tryContextStack, index - 1u);
        TZrBool hasOuterCleanups;

        if (context.function != cs->currentFunction || context.scopeStackDepth < exit->targetScopeStackDepth) {
            break;
        }
        /* The scopes in the try block end while its handler is active: it handles the errors of their cleanup. */
        compiler_emit_scope_cleanups_between(cs, context.scopeStackDepth, scopeDepth);
        scopeDepth = context.scopeStackDepth;
        hasOuterCleanups = compiler_has_scope_cleanups_between(cs, exit->targetScopeStackDepth, scopeDepth);
        if (context.finallyLabelId == ZR_PARSER_LABEL_ID_NONE) {
            /* The end of the function removes its handlers. */
            if (exit->kind != ZR_COMPILER_EXIT_RETURN || hasOuterCleanups) {
                emit_instruction(cs, create_instruction_0(ZR_INSTRUCTION_ENUM(END_TRY),
                                                          (TZrUInt16)context.handlerIndex));
            }
            continue;
        }
        if (exit->kind == ZR_COMPILER_EXIT_RETURN) {
            TZrSize resumeLabelId;
            TZrSize pendingIndex;

            if (hasOuterCleanups && has_outer_finally(cs, index - 1u)) {
                continue_behind_try(cs, exit, &context);
                return;
            }
            resumeLabelId = create_label(cs);
            pendingIndex = cs->instructionCount;
            emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN),
                                                      (TZrUInt16)exit->resultSlot, 0));
            add_pending_absolute_patch(cs, pendingIndex, resumeLabelId);
            emit_jump_to_label(cs, context.finallyLabelId);
            resolve_label(cs, resumeLabelId);
            /* The runtime went through the outer try statements as well. */
            break;
        }
        if (hasOuterCleanups) {
            continue_behind_try(cs, exit, &context);
        } else {
            exit_through_finally(cs, exit, &context, exit->targetLabelId);
        }
        return;
    }

    compiler_emit_scope_cleanups_between(cs, exit->targetScopeStackDepth, scopeDepth);
    if (cs->hasError) {
        return;
    }
    if (exit->kind != ZR_COMPILER_EXIT_RETURN) {
        emit_jump_to_label(cs, exit->targetLabelId);
        return;
    }
    if (cs->isScriptLevel && cs->currentFunctionNode == ZR_NULL) {
        compiler_store_struct_exports(cs, exit->location);
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), (TZrUInt16)exit->resultCount,
                                              (TZrUInt16)exit->resultSlot, 0));
}

void compiler_emit_exits_behind_try(SZrCompilerState *cs, TZrUInt32 handlerIndex) {
    TZrSize endLabelId = ZR_PARSER_LABEL_ID_NONE;

    for (TZrSize index = 0u; index < cs->tryExits.length && !cs->hasError; index++) {
        SZrCompilerTryExit *entry = (SZrCompilerTryExit *)ZrCore_Array_Get(&cs->tryExits, index);
        /* A copy: an exit that has to pass an outer finally block adds another entry. */
        const SZrCompilerTryExit tryExit = *entry;

        if (tryExit.function != cs->currentFunction || tryExit.handlerIndex != handlerIndex) {
            continue;
        }
        entry->function = ZR_NULL;
        if (endLabelId == ZR_PARSER_LABEL_ID_NONE) {
            endLabelId = create_label(cs);
            emit_jump_to_label(cs, endLabelId);
        }
        resolve_label(cs, tryExit.labelId);
        compiler_emit_exit(cs, &tryExit.exit);
    }
    if (endLabelId != ZR_PARSER_LABEL_ID_NONE) {
        resolve_label(cs, endLabelId);
    }
}

TZrBool compiler_exit_leaves_try(SZrCompilerState *cs, TZrSize targetScopeStackDepth) {
    const SZrCompilerTryContext *context;

    if (cs->tryContextStack.length == 0u) {
        return ZR_FALSE;
    }
    context = (const SZrCompilerTryContext *)ZrCore_Array_Get(&cs->tryContextStack, cs->tryContextStack.length - 1u);
    return (TZrBool)(context->function == cs->currentFunction && context->scopeStackDepth >= targetScopeStackDepth);
}
