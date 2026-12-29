#ifndef ZR_VM_PARSER_COMPILER_TYPE_ORDER_H
#define ZR_VM_PARSER_COMPILER_TYPE_ORDER_H

#include "compiler_internal.h"

/* The statements of a script are compiled in source order, but a class, struct, union or enum can be used above its
 * declaration. Such a type is compiled right before the first statement that uses it, after the types that it uses
 * itself. Types that use each other keep their source order, except that unions come first: a union does not need the
 * types of its payloads. A type stays in its place when it, or a type that it uses, needs a variable or function that
 * is declared in between: its static fields would be initialized too early. */
typedef struct SZrTypeOrder {
    SZrAstNodeArray *statements;
    SZrArray types;  /* SZrTypeOrderType, in source order */
    SZrArray values; /* SZrTypeOrderValue, in source order */
    TZrSize waitingCount;
    TZrSize firstLaterType; /* types before this one belong to statements that were already reached */
    TZrSize visitCount;
} SZrTypeOrder;

TZrBool compiler_type_order_init(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNodeArray *statements);

void compiler_type_order_free(SZrCompilerState *cs, SZrTypeOrder *order);

/* Call for each statement in order. Replaces outNodes (SZrAstNode *) with what to compile now: the later types that
 * the statement uses and the statement itself, unless it was compiled before. */
TZrBool compiler_type_order_collect(SZrCompilerState *cs, SZrTypeOrder *order, TZrSize statementIndex,
                                    SZrArray *outNodes);

/* Reports structs that contain themselves, directly or through the fields of other structs. */
void compiler_type_order_check_struct_sizes(SZrCompilerState *cs, SZrTypeOrder *order);

#endif
