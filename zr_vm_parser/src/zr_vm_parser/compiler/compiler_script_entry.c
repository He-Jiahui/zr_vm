#include "compiler/compiler_script_entry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zr_vm_core/string.h"

/* Walk statement control flow only. A return in a lambda, nested function or
 * method belongs to that callable, not to the module initializer. */
static int has_return(const SZrAstNode *n);
static int any_return(const SZrAstNodeArray *a) {
    if (a)
        for (size_t i = 0; i < a->count; i++)
            if (has_return(a->nodes[i]))
                return 1;
    return 0;
}
static int has_return(const SZrAstNode *n) {
    if (!n)
        return 0;
    switch (n->type) {
        case ZR_AST_RETURN_STATEMENT:
            return 1;
        case ZR_AST_BLOCK:
            return any_return(n->data.block.body);
        case ZR_AST_EXPRESSION_STATEMENT:
            return has_return(n->data.expressionStatement.expr);
        case ZR_AST_IF_EXPRESSION:
            return has_return(n->data.ifExpression.thenExpr) || has_return(n->data.ifExpression.elseExpr);
        case ZR_AST_SWITCH_EXPRESSION:
            return any_return(n->data.switchExpression.cases) || has_return(n->data.switchExpression.defaultCase);
        case ZR_AST_SWITCH_CASE:
            return has_return(n->data.switchCase.block);
        case ZR_AST_SWITCH_DEFAULT:
            return has_return(n->data.switchDefault.block);
        case ZR_AST_WHILE_LOOP:
            return has_return(n->data.whileLoop.block);
        case ZR_AST_FOR_LOOP:
            return has_return(n->data.forLoop.block);
        case ZR_AST_FOREACH_LOOP:
            return has_return(n->data.foreachLoop.block);
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            return has_return(n->data.tryCatchFinallyStatement.block) ||
                   any_return(n->data.tryCatchFinallyStatement.catchClauses) ||
                   has_return(n->data.tryCatchFinallyStatement.finallyBlock);
        case ZR_AST_CATCH_CLAUSE:
            return has_return(n->data.catchClause.block);
        case ZR_AST_USING_STATEMENT:
            return has_return(n->data.usingStatement.body) || has_return(n->data.usingStatement.elseBody);
        default:
            return 0;
    }
}

typedef struct Names {
    int print, println;
} Names;
static TZrBool referenced(const SZrAstNode *n, void *arg) {
    Names *names = arg;
    if (n->type == ZR_AST_IDENTIFIER_LITERAL && n->data.identifier.name) {
        const char *name = ZrCore_String_GetNativeString(n->data.identifier.name);
        if (!strcmp(name, "print"))
            names->print = 1;
        if (!strcmp(name, "println"))
            names->println = 1;
    }
    return ZR_TRUE;
}
/* Adopt one parsed statement, preserving source ranges of the user's tree. */
static int insert(SZrState *state, SZrAstNodeArray *list, size_t at, const char *text, SZrString *name) {
    SZrAstNode *tmp = ZrParser_Parse(state, text, strlen(text), name);
    if (!tmp)
        return 0;
    SZrAstNodeArray *other = tmp->type == ZR_AST_SCRIPT ? tmp->data.script.statements : NULL;
    int ok = other && other->count == 1 && ZrParser_AstNodeArray_TryAddBudget(state, list, other->nodes[0], NULL);
    if (ok) {
        SZrAstNode *added = other->nodes[0];
        other->count = 0;
        memmove(list->nodes + at + 1, list->nodes + at, (list->count - at - 1) * sizeof(*list->nodes));
        list->nodes[at] = added;
    }
    ZrParser_Ast_Free(state, tmp);
    return ok;
}
TZrBool compiler_script_entry_prepare(SZrState *state, SZrAstNode *script, SZrString *sourceName,
                                      SZrString *moduleKey) {
    if (!script || script->type != ZR_AST_SCRIPT || !script->data.script.statements)
        return ZR_TRUE;
    SZrAstNodeArray *list = script->data.script.statements;
    Names uses = {0};
    int main = 0;
    if (!ZrParser_Ast_Visit(script, referenced, &uses))
        return ZR_FALSE;
    for (size_t i = 0; i < list->count; i++) {
        SZrAstNode *n = list->nodes[i];
        SZrString *decl = NULL;
        if (n->type == ZR_AST_FUNCTION_DECLARATION && n->data.functionDeclaration.name) {
            decl = n->data.functionDeclaration.name->name;
            if (decl && !strcmp(ZrCore_String_GetNativeString(decl), "main"))
                main = 1;
        } else if (n->type == ZR_AST_VARIABLE_DECLARATION && n->data.variableDeclaration.pattern &&
                   n->data.variableDeclaration.pattern->type == ZR_AST_IDENTIFIER_LITERAL)
            decl = n->data.variableDeclaration.pattern->data.identifier.name;
        if (decl) {
            const char *name = ZrCore_String_GetNativeString(decl);
            if (!strcmp(name, "print"))
                uses.print = 0;
            if (!strcmp(name, "println"))
                uses.println = 0;
        }
    }
    size_t at = list->count && list->nodes[0]->type == ZR_AST_MODULE_DECLARATION ? 1 : 0;
    /* Direct import(...).method(...) projections are evaluated at compile time.
     * Keep each runtime provider in a local binding, as in user-written code. */
    if (uses.print &&
        !insert(state, list, at, "fn print(value: object) { let console = import(\"zr.system.console\"); console.print(value); }", sourceName))
        return ZR_FALSE;
    if (uses.println &&
        !insert(state, list, at, "fn println(value: object) { let console = import(\"zr.system.console\"); console.printLine(value); }",
                sourceName))
        return ZR_FALSE;
    if ((!main && !uses.print && !uses.println) || any_return(list) || !moduleKey)
        return ZR_TRUE;
    const char *key = ZrCore_String_GetNativeString(moduleKey);
    size_t len = strlen(key);
    if (len > (SIZE_MAX - 200) / 4)
        return ZR_FALSE;
    char *source = malloc(4 * len + 200);
    if (!source)
        return ZR_FALSE;
    char *dst = source;
    /* A leading '{' in a module is parsed as an object literal. Give the
     * private provider binding a statement block without entering user scope. */
    const char *prefix = "if (true) { let process = import(\"zr.system.process\"); if (process._isScriptEntry(\"";
    memcpy(dst, prefix, strlen(prefix));
    dst += strlen(prefix);
    for (size_t i = 0; i < len; i++) {
        /* Module keys are data. A numeric escape preserves even a literal '$',
         * quote, or line break without introducing syntax into the guard. */
        static const char hex[] = "0123456789abcdef";
        unsigned char byte = (unsigned char)key[i];
        *dst++ = '\\'; *dst++ = 'x';
        *dst++ = hex[byte >> 4]; *dst++ = hex[byte & 15];
    }
    strcpy(dst, main ? "\")) { process._mainResult(main()); } }"
                     : "\")) { process._mainResult(0); } }");
    int ok = insert(state, list, list->count, source, sourceName);
    free(source);
    return ok;
}
