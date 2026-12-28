#ifndef ZR_VM_PARSER_COMPILE_STATEMENT_INTERNAL_H
#define ZR_VM_PARSER_COMPILE_STATEMENT_INTERNAL_H

#include "compiler/compiler_internal.h"

void compile_while_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_for_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_foreach_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_switch_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_break_continue_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_out_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_throw_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_try_catch_finally_statement(SZrCompilerState *cs, SZrAstNode *node);
void compile_destructuring_object(SZrCompilerState *cs, SZrAstNode *pattern, SZrAstNode *value);
void compile_destructuring_array(SZrCompilerState *cs, SZrAstNode *pattern, SZrAstNode *value);
void compile_statement_register_const_pattern_bindings(SZrCompilerState *cs,
                                                       SZrAstNode *pattern);
TZrBool compile_statement_register_semantic_local(SZrCompilerState *cs,
                                                   SZrString *name,
                                                   SZrSyntaxContext syntaxContext,
                                                   const SZrInferredType *resolvedType,
                                                   TZrUInt32 stackSlot,
                                                   SZrAstNode *declarationNode,
                                                   SZrFileRange sourceRange,
                                                   TZrBool initialized);
TZrBool try_context_find_innermost_finally(const SZrCompilerState *cs, SZrCompilerTryContext *outContext);
/* Leaves the blocks up to the target of the exit: ends their scopes, removes their handlers and runs their finally blocks,
 * each in its turn from the inside to the outside. */
void compiler_emit_exit(SZrCompilerState *cs, const SZrCompilerExit *exit);
/* The rest of the exits that had to run the finally block of this try statement first. Call it behind the statement. */
void compiler_emit_exits_behind_try(SZrCompilerState *cs, TZrUInt32 handlerIndex);
TZrBool compiler_exit_leaves_try(SZrCompilerState *cs, TZrSize targetScopeStackDepth);
TZrUInt32 bind_existing_stack_slot_as_local_var(SZrCompilerState *cs,
                                                SZrString *name,
                                                TZrUInt32 stackSlot,
                                                TZrUInt32 activateOffset);
TZrUInt32 bind_existing_stack_slot_as_local_var_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        TZrUInt32 stackSlot,
        TZrUInt32 activateOffset);
void emit_jump_to_label(SZrCompilerState *cs, TZrSize labelId);

#endif // ZR_VM_PARSER_COMPILE_STATEMENT_INTERNAL_H
