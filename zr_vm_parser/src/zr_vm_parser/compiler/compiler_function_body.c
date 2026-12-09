#include "compiler_function_body.h"

/* Compile a callable with ordinary lexical captures. Its VM activation owns all
 * temporaries, cleanup handlers and the instruction pointer across a pending poll. */
void compiler_compile_async_body(SZrCompilerState *cs, SZrAstNode *body) {
    SZrAstNode poll = {0};
    poll.type = ZR_AST_LAMBDA_EXPRESSION;
    poll.location = body->location;
    poll.data.lambdaExpression.block = body;
    ZrParser_Expression_Compile(cs, &poll);
    if (!cs->hasError) {
        TZrUInt32 dest = allocate_stack_slot(cs);
        emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(ASYNC_START), dest, cs->lastExpressionSlot, 0));
        emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, dest, 0));
    }
}

void compiler_compile_function_body(SZrCompilerState *cs, SZrAstNode *node) {
    SZrFunctionDeclaration *funcDecl = &node->data.functionDeclaration;
    TZrBool functionContainsYield = compiler_iterator_function_contains_yield(
            funcDecl->body);

    // 2. 编译函数体
    if (funcDecl->body != ZR_NULL) {
        if (funcDecl->isAsync) compiler_compile_async_body(cs, funcDecl->body);
        else ZrParser_Statement_Compile(cs, funcDecl->body);
        if (!cs->hasError) {
            compiler_validate_out_parameter_definite_assignment(cs,
                                                                funcDecl->params,
                                                                funcDecl->body,
                                                                node->location);
        }
    }

    if (!cs->hasError && functionContainsYield &&
        !compiler_semantic_ir_record_iterator_complete(cs, node->location)) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to record iterator completion semantic fact",
                node->location);
    }
}
