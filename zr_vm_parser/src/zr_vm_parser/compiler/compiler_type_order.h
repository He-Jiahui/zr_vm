#ifndef ZR_VM_PARSER_COMPILER_TYPE_ORDER_H
#define ZR_VM_PARSER_COMPILER_TYPE_ORDER_H

#include "compiler_internal.h"

/* The statements of a script are compiled in source order, but a class, struct, union or enum can be used above its
 * declaration. Such a type is compiled right before the first statement that uses it, after the types that it uses
 * itself. Of types that use each other, all signatures are compiled before the first body. A type stays in its place
 * when it, or a type that it uses, needs a variable that is declared in between, or needs such a function while it has
 * static fields or decorators: these would be evaluated too early. */
typedef enum EZrTypeOrderStage {
    ZR_TYPE_ORDER_STAGE_ALL,
    ZR_TYPE_ORDER_STAGE_SIGNATURE,
    ZR_TYPE_ORDER_STAGE_BODIES
} EZrTypeOrderStage;

typedef struct SZrTypeOrderStep {
    SZrAstNode *node;
    EZrTypeOrderStage stage; /* always ALL for a node that is not a class or struct */
} SZrTypeOrderStep;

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

/* Call for each statement in order. Replaces outSteps (SZrTypeOrderStep) with what to compile now: the later types that
 * the statement uses and the statement itself, unless it was compiled before. */
TZrBool compiler_type_order_collect(SZrCompilerState *cs, SZrTypeOrder *order, TZrSize statementIndex,
                                    SZrArray *outSteps);

/* Reports structs that contain themselves, directly or through the fields of other structs. */
void compiler_type_order_check_struct_sizes(SZrCompilerState *cs, SZrTypeOrder *order);

#endif
