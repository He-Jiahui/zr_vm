#include "compiler_type_order.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/parser.h"

typedef enum EZrTypeOrderState { ZR_TYPE_ORDER_WAITING, ZR_TYPE_ORDER_VISITED, ZR_TYPE_ORDER_DONE } EZrTypeOrderState;

typedef struct SZrTypeOrderType {
    SZrString *name;
    SZrAstNode *node;
    TZrSize index;
    EZrTypeOrderState state;
} SZrTypeOrderType;

typedef struct SZrTypeOrderValue {
    SZrString *name;
    TZrSize index;
} SZrTypeOrderValue;

typedef struct SZrTypeOrderNames {
    SZrCompilerState *cs;
    SZrTypeOrder *order;
    const SZrAstNode *memberName; /* the name after a dot is not a use of a type or variable */
    TZrSize statementIndex;
    TZrSize typeIndex;
    SZrArray *uses; /* indices of types; null while looking for values */
    TZrBool failed;
} SZrTypeOrderNames;

static SZrTypeOrderType *type_order_type_at(SZrTypeOrder *order, TZrSize index) {
    return (SZrTypeOrderType *)ZrCore_Array_Get(&order->types, index);
}

static SZrString *type_order_declared_type(const SZrAstNode *node) {
    const SZrIdentifier *name = ZR_NULL;

    switch (node->type) {
        case ZR_AST_CLASS_DECLARATION:
            name = node->data.classDeclaration.name;
            break;
        case ZR_AST_STRUCT_DECLARATION:
            name = node->data.structDeclaration.name;
            break;
        case ZR_AST_UNION_DECLARATION:
            name = node->data.unionDeclaration.name;
            break;
        case ZR_AST_ENUM_DECLARATION:
            name = node->data.enumDeclaration.name;
            break;
        default:
            break;
    }
    return name != ZR_NULL ? name->name : ZR_NULL;
}

static SZrString *type_order_used_name(SZrTypeOrderNames *names, const SZrAstNode *node) {
    if (node->type == ZR_AST_MEMBER_EXPRESSION && !node->data.memberExpression.computed) {
        names->memberName = node->data.memberExpression.property;
    }
    if (node == names->memberName) {
        return ZR_NULL;
    }
    if (node->type == ZR_AST_IDENTIFIER_LITERAL) {
        return node->data.identifier.name;
    }
    return node->type == ZR_AST_GENERIC_TYPE && node->data.genericType.name != ZR_NULL
                   ? node->data.genericType.name->name
                   : ZR_NULL;
}

static TZrBool type_order_add_value(const SZrAstNode *node, void *context) {
    SZrTypeOrderNames *names = (SZrTypeOrderNames *)context;

    if (node->type == ZR_AST_IDENTIFIER_LITERAL && node->data.identifier.name != ZR_NULL) {
        SZrTypeOrderValue value = {node->data.identifier.name, names->statementIndex};
        names->failed = (TZrBool)!ZrCore_Array_TryPush(names->cs->state, &names->order->values, &value);
    }
    return (TZrBool)!names->failed;
}

static TZrBool type_order_add_statement(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNode *node, TZrSize index) {
    SZrString *typeName = type_order_declared_type(node);

    if (typeName != ZR_NULL) {
        SZrTypeOrderType type = {typeName, node, index, ZR_TYPE_ORDER_WAITING};
        order->waitingCount++;
        return ZrCore_Array_TryPush(cs->state, &order->types, &type);
    }
    if (node->type == ZR_AST_FUNCTION_DECLARATION && node->data.functionDeclaration.name != ZR_NULL &&
        node->data.functionDeclaration.name->name != ZR_NULL) {
        SZrTypeOrderValue value = {node->data.functionDeclaration.name->name, index};
        return ZrCore_Array_TryPush(cs->state, &order->values, &value);
    }
    if (node->type == ZR_AST_VARIABLE_DECLARATION && node->data.variableDeclaration.pattern != ZR_NULL) {
        SZrTypeOrderNames names = {.cs = cs, .order = order, .statementIndex = index};
        (void)ZrParser_Ast_Visit(node->data.variableDeclaration.pattern, type_order_add_value, &names);
        return (TZrBool)!names.failed;
    }
    return ZR_TRUE;
}

TZrBool compiler_type_order_init(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNodeArray *statements) {
    ZrCore_Memory_RawSet(order, 0, sizeof(*order));
    order->statements = statements;
    if (!ZrCore_Array_TryInit(cs->state, &order->types, sizeof(SZrTypeOrderType), ZR_PARSER_INITIAL_CAPACITY_SMALL) ||
        !ZrCore_Array_TryInit(cs->state, &order->values, sizeof(SZrTypeOrderValue), ZR_PARSER_INITIAL_CAPACITY_SMALL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < statements->count; index++) {
        if (statements->nodes[index] != ZR_NULL &&
            !type_order_add_statement(cs, order, statements->nodes[index], index)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

void compiler_type_order_free(SZrCompilerState *cs, SZrTypeOrder *order) {
    if (order->types.isValid) {
        ZrCore_Array_Free(cs->state, &order->types);
    }
    if (order->values.isValid) {
        ZrCore_Array_Free(cs->state, &order->values);
    }
}

static TZrBool type_order_find_use(const SZrAstNode *node, void *context) {
    SZrTypeOrderNames *names = (SZrTypeOrderNames *)context;
    SZrString *name = type_order_used_name(names, node);

    if (name == ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrSize index = names->order->firstLaterType; index < names->order->types.length; index++) {
        const SZrTypeOrderType *type = type_order_type_at(names->order, index);
        if (type->state == ZR_TYPE_ORDER_WAITING && type->index > names->statementIndex &&
            ZrCore_String_Equal(type->name, name)) {
            names->failed = (TZrBool)!ZrCore_Array_TryPush(names->cs->state, names->uses, &index);
            break;
        }
    }
    return (TZrBool)!names->failed;
}

/* Ends the visit at a value that is declared between the statement and the type. */
static TZrBool type_order_find_no_value(const SZrAstNode *node, void *context) {
    SZrTypeOrderNames *names = (SZrTypeOrderNames *)context;
    SZrString *name = type_order_used_name(names, node);

    for (TZrSize index = 0u; name != ZR_NULL && index < names->order->values.length; index++) {
        const SZrTypeOrderValue *value =
                (const SZrTypeOrderValue *)ZrCore_Array_Get(&names->order->values, index);
        if (value->index >= names->statementIndex && value->index < names->typeIndex &&
            ZrCore_String_Equal(value->name, name)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* Visits the types that the node uses, each after the types that it uses itself. Sets *canMove to false when one of
 * them has to stay in its place. */
static TZrBool type_order_visit(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNode *node, TZrSize statementIndex,
                                SZrArray *outTypes, TZrBool *canMove) {
    SZrTypeOrderNames names = {.cs = cs, .order = order, .statementIndex = statementIndex};
    SZrArray uses;
    TZrBool success = ZR_TRUE;

    if (!ZrCore_Array_TryInit(cs->state, &uses, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY)) {
        return ZR_FALSE;
    }
    names.uses = &uses;
    (void)ZrParser_Ast_Visit(node, type_order_find_use, &names);
    success = (TZrBool)!names.failed;
    for (TZrSize position = 0u; success && *canMove && position < uses.length; position++) {
        const TZrSize index = *(const TZrSize *)ZrCore_Array_Get(&uses, position);
        SZrTypeOrderType *type = type_order_type_at(order, index);
        SZrTypeOrderNames values = {
                .cs = cs, .order = order, .statementIndex = statementIndex, .typeIndex = type->index};

        if (type->state != ZR_TYPE_ORDER_WAITING) {
            continue;
        }
        if (!ZrParser_Ast_Visit(type->node, type_order_find_no_value, &values)) {
            *canMove = ZR_FALSE;
            break;
        }
        type->state = ZR_TYPE_ORDER_VISITED;
        success = type_order_visit(cs, order, type->node, statementIndex, outTypes, canMove) &&
                  ZrCore_Array_TryPush(cs->state, outTypes, &index);
    }
    ZrCore_Array_Free(cs->state, &uses);
    return success;
}

TZrBool compiler_type_order_collect(SZrCompilerState *cs, SZrTypeOrder *order, TZrSize statementIndex,
                                    SZrArray *outNodes) {
    SZrArray found;
    TZrBool canMove = ZR_TRUE;
    TZrBool success;

    if (order->waitingCount == 0u) {
        return ZR_TRUE;
    }
    if (!ZrCore_Array_TryInit(cs->state, &found, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY)) {
        return ZR_FALSE;
    }
    success = type_order_visit(cs, order, order->statements->nodes[statementIndex], statementIndex, &found, &canMove);
    for (TZrSize position = 0u; success && canMove && position < found.length; position++) {
        SZrTypeOrderType *type =
                type_order_type_at(order, *(const TZrSize *)ZrCore_Array_Get(&found, position));

        type->state = ZR_TYPE_ORDER_DONE;
        order->waitingCount--;
        success = ZrCore_Array_TryPush(cs->state, outNodes, &type->node);
    }
    for (TZrSize index = 0u; index < order->types.length; index++) {
        SZrTypeOrderType *type = type_order_type_at(order, index);
        if (type->state == ZR_TYPE_ORDER_VISITED) {
            type->state = ZR_TYPE_ORDER_WAITING;
        }
    }
    ZrCore_Array_Free(cs->state, &found);
    return success;
}

TZrBool compiler_type_order_enter(SZrTypeOrder *order, TZrSize statementIndex) {
    SZrTypeOrderType *type = order->firstLaterType < order->types.length
                                     ? type_order_type_at(order, order->firstLaterType)
                                     : ZR_NULL;

    if (type == ZR_NULL || type->index != statementIndex) {
        return ZR_TRUE;
    }
    order->firstLaterType++;
    if (type->state == ZR_TYPE_ORDER_DONE) {
        return ZR_FALSE;
    }
    type->state = ZR_TYPE_ORDER_DONE;
    order->waitingCount--;
    return ZR_TRUE;
}
