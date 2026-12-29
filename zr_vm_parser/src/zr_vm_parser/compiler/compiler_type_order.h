#ifndef ZR_VM_PARSER_COMPILER_TYPE_ORDER_H
#define ZR_VM_PARSER_COMPILER_TYPE_ORDER_H

#include "compiler_internal.h"

/* The statements of a script are compiled in source order, but a class, struct, union or enum can be used above its
 * declaration. Such a type is compiled right before the first statement that uses it, after the types that it uses
 * itself. A type stays in its place when it, or a type that it uses, needs a variable or function that is declared in
 * between: its static fields would be initialized too early. */
typedef struct SZrTypeOrder {
    SZrAstNodeArray *statements;
    SZrArray types;  /* SZrTypeOrderType, in source order */
    SZrArray values; /* SZrTypeOrderValue, in source order */
    TZrSize waitingCount;
    TZrSize firstLaterType; /* types before this one belong to statements that were already entered */
} SZrTypeOrder;

TZrBool compiler_type_order_init(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNodeArray *statements);

void compiler_type_order_free(SZrCompilerState *cs, SZrTypeOrder *order);

/* Appends the declarations (SZrAstNode *) to compile before the statement, in this order. The caller must compile
 * them; they do not come up again. */
TZrBool compiler_type_order_collect(SZrCompilerState *cs, SZrTypeOrder *order, TZrSize statementIndex, SZrArray *outNodes);

/* Call for each statement in order. Returns whether the statement is still to be compiled in its place. */
TZrBool compiler_type_order_enter(SZrTypeOrder *order, TZrSize statementIndex);

#endif
