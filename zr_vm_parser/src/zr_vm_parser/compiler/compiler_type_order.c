#include "compiler_type_order.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/parser.h"

#include <stdio.h>

typedef enum EZrTypeOrderSizeState {
    ZR_TYPE_ORDER_SIZE_UNKNOWN,
    ZR_TYPE_ORDER_SIZE_OPEN,
    ZR_TYPE_ORDER_SIZE_CHECKED
} EZrTypeOrderSizeState;

typedef struct SZrTypeOrderType {
    SZrString *name;
    SZrAstNode *node;
    TZrSize index;
    TZrBool isCompiled;
    EZrTypeOrderSizeState sizeState;
    /* For one walk: types with the same group number at the end use each other. */
    TZrSize visitNumber;
    TZrSize groupNumber;
    TZrBool inOpenGroup;
    TZrBool isFixed; /* must stay in its place */
    TZrBool isPlaced; /* has its place in the group */
} SZrTypeOrderType;

typedef struct SZrTypeOrderValue {
    SZrString *name;
    TZrSize index;
    TZrBool isFunction;
} SZrTypeOrderValue;

typedef struct SZrTypeOrderNames {
    SZrCompilerState *cs;
    SZrTypeOrder *order;
    const SZrAstNode *memberName; /* the name after a dot is not a use of a type or variable */
    TZrSize statementIndex;
    TZrSize typeIndex;
    TZrBool ignoresFunctions;
    SZrArray *uses; /* indices of types; null while looking for values */
    TZrBool failed;
} SZrTypeOrderNames;

typedef struct SZrTypeOrderWalk {
    SZrCompilerState *cs;
    SZrTypeOrder *order;
    TZrSize statementIndex;
    SZrArray open;  /* indices of the types whose group is not known yet */
    SZrArray group; /* indices of the types in the group that is being closed, in the order of their signatures */
    SZrArray *outSteps;
} SZrTypeOrderWalk;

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
        SZrTypeOrderValue value = {.name = node->data.identifier.name, .index = names->statementIndex};
        names->failed = (TZrBool)!ZrCore_Array_TryPush(names->cs->state, &names->order->values, &value);
    }
    return (TZrBool)!names->failed;
}

static TZrBool type_order_add_statement(SZrCompilerState *cs, SZrTypeOrder *order, SZrAstNode *node, TZrSize index) {
    SZrString *typeName = type_order_declared_type(node);

    if (typeName != ZR_NULL) {
        SZrTypeOrderType type = {.name = typeName, .node = node, .index = index};
        order->waitingCount++;
        return ZrCore_Array_TryPush(cs->state, &order->types, &type);
    }
    if (node->type == ZR_AST_FUNCTION_DECLARATION && node->data.functionDeclaration.name != ZR_NULL &&
        node->data.functionDeclaration.name->name != ZR_NULL) {
        SZrTypeOrderValue value = {
                .name = node->data.functionDeclaration.name->name, .index = index, .isFunction = ZR_TRUE};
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
        if (!type->isCompiled && ZrCore_String_Equal(type->name, name)) {
            names->failed = (TZrBool)!ZrCore_Array_TryPush(names->cs->state, names->uses, &index);
            break;
        }
    }
    return (TZrBool)!names->failed;
}

/* Ends the visit at an expression that the declaration of the type evaluates. */
static TZrBool type_order_find_no_evaluation(const SZrAstNode *node, void *context) {
    ZR_UNUSED_PARAMETER(context);
    return (TZrBool)!(node->type == ZR_AST_DECORATOR_EXPRESSION || node->type == ZR_AST_ENUM_DECLARATION ||
                      (node->type == ZR_AST_CLASS_FIELD && node->data.classField.isStatic) ||
                      (node->type == ZR_AST_STRUCT_FIELD && node->data.structField.isStatic));
}

/* Ends the visit at a value that is declared between the statement and the type. */
static TZrBool type_order_find_no_value(const SZrAstNode *node, void *context) {
    SZrTypeOrderNames *names = (SZrTypeOrderNames *)context;
    SZrString *name = type_order_used_name(names, node);

    for (TZrSize index = 0u; name != ZR_NULL && index < names->order->values.length; index++) {
        const SZrTypeOrderValue *value =
                (const SZrTypeOrderValue *)ZrCore_Array_Get(&names->order->values, index);
        if (value->index >= names->statementIndex && value->index < names->typeIndex &&
            !(value->isFunction && names->ignoresFunctions) &&
            ZrCore_String_Equal(value->name, name)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool type_order_visit(SZrTypeOrderWalk *walk, TZrSize typeIndex);

/* Visits the types that the node uses. The using type is null for other statements. */
static TZrBool type_order_visit_uses(SZrTypeOrderWalk *walk, SZrAstNode *node, SZrTypeOrderType *user) {
    SZrTypeOrderNames names = {.cs = walk->cs, .order = walk->order, .statementIndex = walk->statementIndex};
    SZrArray uses;
    TZrBool success;

    if (!ZrCore_Array_TryInit(walk->cs->state, &uses, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY)) {
        return ZR_FALSE;
    }
    names.uses = &uses;
    (void)ZrParser_Ast_Visit(node, type_order_find_use, &names);
    success = (TZrBool)!names.failed;
    for (TZrSize position = 0u; success && position < uses.length; position++) {
        const TZrSize usedIndex = *(const TZrSize *)ZrCore_Array_Get(&uses, position);
        SZrTypeOrderType *used = type_order_type_at(walk->order, usedIndex);

        if (used->visitNumber == 0u) {
            success = type_order_visit(walk, usedIndex);
        }
        if (user != ZR_NULL) {
            if (used->inOpenGroup) {
                user->groupNumber =
                        used->groupNumber < user->groupNumber ? used->groupNumber : user->groupNumber;
            } else {
                user->isFixed = (TZrBool)(user->isFixed || used->isFixed);
            }
        }
    }
    ZrCore_Array_Free(walk->cs->state, &uses);
    return success;
}

/* Whether a field of this type holds the value itself. A nullable struct is stored as an object. */
static TZrBool type_order_is_stored_value(const SZrType *type) {
    return (TZrBool)(type->name != ZR_NULL && type->subType == ZR_NULL && type->dimensions == 0 &&
                     !type->nullableAnnotation && type->referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                     type->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE);
}

static TZrBool type_order_add_step(SZrCompilerState *cs, SZrArray *steps, SZrAstNode *node, EZrTypeOrderStage stage) {
    SZrTypeOrderStep step = {node, stage};
    return ZrCore_Array_TryPush(cs->state, steps, &step);
}

static TZrBool type_order_place(SZrTypeOrderWalk *walk, TZrSize typeIndex);

/* Places the types of the group that the node names. */
static TZrBool type_order_place_uses(SZrTypeOrderWalk *walk, SZrAstNode *node) {
    SZrTypeOrderNames names = {.cs = walk->cs, .order = walk->order, .statementIndex = walk->statementIndex};
    SZrArray uses;
    TZrBool success;

    if (node == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!ZrCore_Array_TryInit(walk->cs->state, &uses, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY)) {
        return ZR_FALSE;
    }
    names.uses = &uses;
    (void)ZrParser_Ast_Visit(node, type_order_find_use, &names);
    success = (TZrBool)!names.failed;
    for (TZrSize position = 0u; success && position < uses.length; position++) {
        success = type_order_place(walk, *(const TZrSize *)ZrCore_Array_Get(&uses, position));
    }
    ZrCore_Array_Free(walk->cs->state, &uses);
    return success;
}

/* Adds the type to the group order, after the types that its own signature needs: its base types, the structs that it
 * stores, and the types of the values that give its fields their types. */
static TZrBool type_order_place(SZrTypeOrderWalk *walk, TZrSize typeIndex) {
    SZrTypeOrderType *type = type_order_type_at(walk->order, typeIndex);
    const TZrBool isClass = (TZrBool)(type->node->type == ZR_AST_CLASS_DECLARATION);
    const SZrAstNodeArray *inherits = ZR_NULL;
    const SZrAstNodeArray *members = ZR_NULL;

    if (!type->inOpenGroup || type->isPlaced) {
        return ZR_TRUE;
    }
    type->isPlaced = ZR_TRUE;
    if (isClass) {
        inherits = type->node->data.classDeclaration.inherits;
        members = type->node->data.classDeclaration.members;
    } else if (type->node->type == ZR_AST_STRUCT_DECLARATION) {
        inherits = type->node->data.structDeclaration.inherits;
        members = type->node->data.structDeclaration.members;
    }
    for (TZrSize index = 0u; inherits != ZR_NULL && index < inherits->count; index++) {
        if (!type_order_place_uses(walk, inherits->nodes[index])) {
            return ZR_FALSE;
        }
    }
    for (TZrSize index = 0u; members != ZR_NULL && index < members->count; index++) {
        const SZrAstNode *member = members->nodes[index];
        const SZrType *fieldType;
        SZrAstNode *init;

        if (member == ZR_NULL || (member->type != ZR_AST_CLASS_FIELD && member->type != ZR_AST_STRUCT_FIELD)) {
            continue;
        }
        fieldType = isClass ? member->data.classField.typeInfo : member->data.structField.typeInfo;
        init = isClass ? member->data.classField.init : member->data.structField.init;
        if (!type_order_place_uses(walk, fieldType == ZR_NULL                    ? init
                                         : type_order_is_stored_value(fieldType) ? fieldType->name
                                                                                 : ZR_NULL)) {
            return ZR_FALSE;
        }
    }
    return ZrCore_Array_TryPush(walk->cs->state, &walk->group, &typeIndex);
}

/* A union does not need the types of its payloads, so the unions of a group come first. */
static TZrBool type_order_place_group(SZrTypeOrderWalk *walk, const TZrSize *members, TZrSize count) {
    walk->group.length = 0u;
    for (TZrUInt32 round = 0u; round < 2u; round++) {
        /* The members in source order. */
        for (TZrSize position = 0u; position < count; position++) {
            TZrSize next = ZR_MAX_SIZE;
            for (TZrSize candidate = 0u; candidate < count; candidate++) {
                const SZrTypeOrderType *type = type_order_type_at(walk->order, members[candidate]);
                if (!type->isPlaced && members[candidate] < next &&
                    (round == 1u || type->node->type == ZR_AST_UNION_DECLARATION)) {
                    next = members[candidate];
                }
            }
            if (next == ZR_MAX_SIZE) {
                break;
            }
            if (!type_order_place(walk, next)) {
                return ZR_FALSE;
            }
        }
    }
    return ZR_TRUE;
}

static TZrBool type_order_has_signature(const SZrAstNode *node) {
    return (TZrBool)(node->type == ZR_AST_CLASS_DECLARATION || node->type == ZR_AST_STRUCT_DECLARATION);
}

/* The types from groupStart on use each other. */
static TZrBool type_order_close_group(SZrTypeOrderWalk *walk, TZrSize groupStart) {
    const TZrSize *members = (const TZrSize *)walk->open.head + groupStart;
    const TZrSize count = walk->open.length - groupStart;
    TZrBool isFixed = ZR_FALSE;
    TZrBool success = type_order_place_group(walk, members, count);
    TZrBool isAlone;

    for (TZrSize position = 0u; position < count; position++) {
        SZrTypeOrderType *type = type_order_type_at(walk->order, members[position]);

        type->inOpenGroup = ZR_FALSE;
        type->isPlaced = ZR_FALSE;
        isFixed = (TZrBool)(isFixed || type->isFixed);
    }
    for (TZrSize position = 0u; position < count; position++) {
        type_order_type_at(walk->order, members[position])->isFixed = isFixed;
    }
    walk->open.length = groupStart;
    /* In a group that has to stay in its place, only the type of this statement is compiled now. */
    isAlone = (TZrBool)(isFixed || count == 1u);
    for (TZrUInt32 round = 0u; round < 2u; round++) {
        for (TZrSize position = 0u; success && position < walk->group.length; position++) {
            SZrTypeOrderType *type =
                    type_order_type_at(walk->order, *(const TZrSize *)ZrCore_Array_Get(&walk->group, position));
            const TZrBool isSplit = (TZrBool)(!isAlone && type_order_has_signature(type->node));

            if ((isFixed && type->index != walk->statementIndex) || (round == 1u && !isSplit)) {
                continue;
            }
            if (round == 0u) {
                type->isCompiled = ZR_TRUE;
                walk->order->waitingCount--;
            }
            success = type_order_add_step(walk->cs, walk->outSteps, type->node,
                                          !isSplit      ? ZR_TYPE_ORDER_STAGE_ALL
                                          : round == 0u ? ZR_TYPE_ORDER_STAGE_SIGNATURE
                                                        : ZR_TYPE_ORDER_STAGE_BODIES);
        }
    }
    return success;
}

/* Tarjan's algorithm: it finds the groups of types that use each other, each after the groups that it uses. */
static TZrBool type_order_visit(SZrTypeOrderWalk *walk, TZrSize typeIndex) {
    SZrTypeOrderType *type = type_order_type_at(walk->order, typeIndex);
    SZrTypeOrderNames values = {.cs = walk->cs,
                                .order = walk->order,
                                .statementIndex = walk->statementIndex,
                                .typeIndex = type->index};
    const TZrSize openLength = walk->open.length;

    /* Members can use functions that are declared after their type. */
    values.ignoresFunctions = ZrParser_Ast_Visit(type->node, type_order_find_no_evaluation, ZR_NULL);
    type->visitNumber = type->groupNumber = ++walk->order->visitCount;
    type->inOpenGroup = ZR_TRUE;
    type->isFixed = (TZrBool)(type->index != walk->statementIndex &&
                              !ZrParser_Ast_Visit(type->node, type_order_find_no_value, &values));
    return ZrCore_Array_TryPush(walk->cs->state, &walk->open, &typeIndex) &&
           type_order_visit_uses(walk, type->node, type) &&
           (type->groupNumber != type->visitNumber || type_order_close_group(walk, openLength));
}

TZrBool compiler_type_order_collect(SZrCompilerState *cs, SZrTypeOrder *order, TZrSize statementIndex,
                                    SZrArray *outSteps) {
    SZrAstNode *statement = order->statements->nodes[statementIndex];
    const TZrSize typeIndex = order->firstLaterType;
    SZrTypeOrderWalk walk = {.cs = cs, .order = order, .statementIndex = statementIndex, .outSteps = outSteps};
    const TZrBool isType = (TZrBool)(typeIndex < order->types.length &&
                                     type_order_type_at(order, typeIndex)->index == statementIndex);
    TZrBool success;

    outSteps->length = 0u;
    if (isType && type_order_type_at(order, typeIndex)->isCompiled) {
        order->firstLaterType++;
        return ZR_TRUE;
    }
    if (order->waitingCount == 0u) {
        return type_order_add_step(cs, outSteps, statement, ZR_TYPE_ORDER_STAGE_ALL);
    }
    ZrCore_Array_Construct(&walk.group);
    if (!ZrCore_Array_TryInit(cs->state, &walk.open, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY)) {
        return ZR_FALSE;
    }
    success = ZrCore_Array_TryInit(cs->state, &walk.group, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (success && isType) {
        success = type_order_visit(&walk, typeIndex);
    } else if (success) {
        success = (TZrBool)(type_order_visit_uses(&walk, statement, ZR_NULL) &&
                            type_order_add_step(cs, outSteps, statement, ZR_TYPE_ORDER_STAGE_ALL));
    }
    if (walk.group.isValid) {
        ZrCore_Array_Free(cs->state, &walk.group);
    }
    ZrCore_Array_Free(cs->state, &walk.open);
    for (TZrSize index = typeIndex; index < order->types.length; index++) {
        type_order_type_at(order, index)->visitNumber = 0u;
    }
    order->visitCount = 0u;
    order->firstLaterType += isType ? 1u : 0u;
    return success;
}

/* The struct that is stored inside a struct with this field. */
static SZrTypeOrderType *type_order_stored_struct(SZrTypeOrder *order, const SZrAstNode *field) {
    const SZrType *type = field != ZR_NULL && field->type == ZR_AST_STRUCT_FIELD && !field->data.structField.isStatic
                                  ? field->data.structField.typeInfo
                                  : ZR_NULL;

    if (type == ZR_NULL || !type_order_is_stored_value(type) || type->name->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_NULL;
    }
    for (TZrSize index = 0u; index < order->types.length; index++) {
        SZrTypeOrderType *candidate = type_order_type_at(order, index);
        if (ZrCore_String_Equal(candidate->name, type->name->data.identifier.name)) {
            return candidate->node->type == ZR_AST_STRUCT_DECLARATION ? candidate : ZR_NULL;
        }
    }
    return ZR_NULL;
}

static void type_order_check_struct_size(SZrCompilerState *cs, SZrTypeOrder *order, SZrTypeOrderType *type) {
    const SZrAstNodeArray *members = type->node->data.structDeclaration.members;

    type->sizeState = ZR_TYPE_ORDER_SIZE_OPEN;
    for (TZrSize index = 0u; members != ZR_NULL && index < members->count; index++) {
        SZrTypeOrderType *stored = type_order_stored_struct(order, members->nodes[index]);

        if (stored == ZR_NULL) {
            continue;
        }
        if (stored->sizeState == ZR_TYPE_ORDER_SIZE_UNKNOWN) {
            type_order_check_struct_size(cs, order, stored);
        } else if (stored->sizeState == ZR_TYPE_ORDER_SIZE_OPEN) {
            TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

            snprintf(message, sizeof(message),
                     "Struct '%s' contains itself through this field. Use '%s?' or an array to store it separately",
                     ZrCore_String_GetNativeString(stored->name), ZrCore_String_GetNativeString(stored->name));
            ZrParser_Compiler_Error(cs, message, members->nodes[index]->location);
        }
    }
    type->sizeState = ZR_TYPE_ORDER_SIZE_CHECKED;
}

void compiler_type_order_check_struct_sizes(SZrCompilerState *cs, SZrTypeOrder *order) {
    for (TZrSize index = 0u; index < order->types.length; index++) {
        SZrTypeOrderType *type = type_order_type_at(order, index);
        if (type->node->type == ZR_AST_STRUCT_DECLARATION && type->sizeState == ZR_TYPE_ORDER_SIZE_UNKNOWN) {
            type_order_check_struct_size(cs, order, type);
        }
    }
}
