#include "compiler/declaration/compiler_enum_value.h"

#include <stdio.h>
#include <string.h>

#include "compiler/compiler_internal.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/string.h"

typedef struct SZrEnumScope {
    SZrCompilerState *cs;
    const SZrEnumDeclaration *declaration;
    SZrObject *members;
} SZrEnumScope;

static const SZrTypeValue *find_member(const SZrEnumScope *scope, SZrString *name) {
    SZrTypeValue key;

    if (name == ZR_NULL) {
        return ZR_NULL;
    }
    ZrCore_Value_InitAsRawObject(scope->cs->state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    key.type = ZR_VALUE_TYPE_STRING;
    return ZrCore_Object_GetValue(scope->cs->state, scope->members, &key);
}

/* `Name` or `Enum.Name` */
static const SZrTypeValue *find_used_member(const SZrEnumScope *scope, const SZrAstNode *node) {
    const SZrPrimaryExpression *primary = &node->data.primaryExpression;
    const SZrAstNode *member;

    if (node->type == ZR_AST_IDENTIFIER_LITERAL) {
        return find_member(scope, node->data.identifier.name);
    }
    if (node->type != ZR_AST_PRIMARY_EXPRESSION || primary->property == ZR_NULL ||
        primary->property->type != ZR_AST_IDENTIFIER_LITERAL || primary->members == ZR_NULL ||
        primary->members->count != 1u || primary->property->data.identifier.name == ZR_NULL ||
        !ZrCore_String_Equal(primary->property->data.identifier.name, scope->declaration->name->name)) {
        return ZR_NULL;
    }
    member = primary->members->nodes[0];
    return member != ZR_NULL && member->type == ZR_AST_MEMBER_EXPRESSION && !member->data.memberExpression.computed &&
                           member->data.memberExpression.property != ZR_NULL &&
                           member->data.memberExpression.property->type == ZR_AST_IDENTIFIER_LITERAL
                   ? find_member(scope, member->data.memberExpression.property->data.identifier.name)
                   : ZR_NULL;
}

static TZrBool uses_no_member(const SZrAstNode *node, void *context) {
    return (TZrBool)(find_used_member((const SZrEnumScope *)context, node) == ZR_NULL);
}

static TZrBool combine_integers(const TZrChar *op, TZrInt64 left, TZrInt64 right, TZrInt64 *outValue) {
    const TZrUInt64 a = (TZrUInt64)left;
    const TZrUInt64 b = (TZrUInt64)right;

    if (strcmp(op, "+") == 0) {
        *outValue = (TZrInt64)(a + b);
    } else if (strcmp(op, "-") == 0) {
        *outValue = (TZrInt64)(a - b);
    } else if (strcmp(op, "*") == 0) {
        *outValue = (TZrInt64)(a * b);
    } else if (strcmp(op, "|") == 0) {
        *outValue = (TZrInt64)(a | b);
    } else if (strcmp(op, "&") == 0) {
        *outValue = (TZrInt64)(a & b);
    } else if (strcmp(op, "^") == 0) {
        *outValue = (TZrInt64)(a ^ b);
    } else if (strcmp(op, "<<") == 0 && b < 64u) {
        *outValue = (TZrInt64)(a << b);
    } else if (strcmp(op, ">>") == 0 && b < 64u) {
        *outValue = left < 0 ? (TZrInt64) ~(~a >> b) : (TZrInt64)(a >> b);
    } else if (strcmp(op, "/") == 0 && right != 0 && right != -1) {
        *outValue = left / right;
    } else if (strcmp(op, "%") == 0 && right != 0 && right != -1) {
        *outValue = left % right;
    } else {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool evaluate(const SZrEnumScope *scope, SZrAstNode *node, SZrTypeValue *outValue) {
    SZrState *state = scope->cs->state;
    const SZrTypeValue *member = find_used_member(scope, node);
    SZrTypeValue left;
    SZrTypeValue right;
    TZrInt64 result;

    if (member != ZR_NULL) {
        *outValue = *member;
        return ZR_TRUE;
    }
    if (node->type == ZR_AST_UNARY_EXPRESSION && node->data.unaryExpression.op.op != ZR_NULL &&
        node->data.unaryExpression.argument != ZR_NULL) {
        const TZrBool isNegation = (TZrBool)(strcmp(node->data.unaryExpression.op.op, "-") == 0);

        if ((isNegation || strcmp(node->data.unaryExpression.op.op, "~") == 0) &&
            evaluate(scope, node->data.unaryExpression.argument, &left)) {
            if (ZR_VALUE_IS_TYPE_INT(left.type)) {
                const TZrUInt64 bits = left.value.nativeObject.nativeUInt64;
                ZrCore_Value_InitAsInt(state, outValue, (TZrInt64)(isNegation ? 0u - bits : ~bits));
                return ZR_TRUE;
            }
            if (isNegation && ZR_VALUE_IS_TYPE_FLOAT(left.type)) {
                ZrCore_Value_InitAsFloat(state, outValue, -left.value.nativeObject.nativeDouble);
                return ZR_TRUE;
            }
        }
        return ZR_FALSE;
    }
    if (node->type == ZR_AST_BINARY_EXPRESSION && node->data.binaryExpression.op.op != ZR_NULL) {
        if (!evaluate(scope, node->data.binaryExpression.left, &left) ||
            !evaluate(scope, node->data.binaryExpression.right, &right)) {
            return ZR_FALSE;
        }
        if (ZR_VALUE_IS_TYPE_INT(left.type) && ZR_VALUE_IS_TYPE_INT(right.type) &&
            combine_integers(node->data.binaryExpression.op.op, left.value.nativeObject.nativeInt64,
                             right.value.nativeObject.nativeInt64, &result)) {
            ZrCore_Value_InitAsInt(state, outValue, result);
            return ZR_TRUE;
        }
        if (ZR_VALUE_IS_TYPE_STRING(left.type) && ZR_VALUE_IS_TYPE_STRING(right.type) &&
            strcmp(node->data.binaryExpression.op.op, "+") == 0) {
            SZrString *joined = ZrCore_String_ConcatPair(state, ZR_CAST_STRING(state, left.value.object),
                                                         ZR_CAST_STRING(state, right.value.object));

            if (joined == ZR_NULL) {
                return ZR_FALSE;
            }
            ZrCore_Value_InitAsRawObject(state, outValue, ZR_CAST_RAW_OBJECT_AS_SUPER(joined));
            outValue->type = ZR_VALUE_TYPE_STRING;
            return ZR_TRUE;
        }
        if (!ZrParser_Ast_Visit(node, uses_no_member, (void *)scope)) {
            return ZR_FALSE;
        }
    }
    if (node->type == ZR_AST_CHAR_LITERAL) {
        ZrCore_Value_InitAsInt(state, outValue, (TZrInt64)node->data.charLiteral.value);
        return ZR_TRUE;
    }
    ZrCore_Value_ResetAsNull(outValue);
    return ZrParser_Compiler_EvaluateCompileTimeExpression(scope->cs, node, outValue);
}

/* The bits and sign of an integer type; 0 bits for other types. */
static TZrUInt32 integer_bits(const TZrChar *typeName, TZrBool *outSigned) {
    static const struct {
        const TZrChar *name;
        TZrUInt32 bits;
        TZrBool isSigned;
    } types[] = {{"int", 64u, ZR_TRUE},  {"uint", 64u, ZR_FALSE}, {"i64", 64u, ZR_TRUE}, {"u64", 64u, ZR_FALSE},
                 {"i32", 32u, ZR_TRUE},  {"u32", 32u, ZR_FALSE},  {"i16", 16u, ZR_TRUE}, {"u16", 16u, ZR_FALSE},
                 {"i8", 8u, ZR_TRUE},    {"u8", 8u, ZR_FALSE}};

    for (TZrSize index = 0u; index < ZR_ARRAY_COUNT(types); index++) {
        if (strcmp(typeName, types[index].name) == 0) {
            *outSigned = types[index].isSigned;
            return types[index].bits;
        }
    }
    return 0u;
}

static TZrBool convert(SZrState *state, const TZrChar *typeName, SZrTypeValue *value) {
    TZrBool isSigned = ZR_FALSE;
    const TZrUInt32 bits = integer_bits(typeName, &isSigned);

    if (bits != 0u) {
        const TZrInt64 number = value->value.nativeObject.nativeInt64;

        if (!ZR_VALUE_IS_TYPE_INT(value->type)) {
            return ZR_FALSE;
        }
        return (TZrBool)(bits == 64u || (isSigned ? number >= -((TZrInt64)1 << (bits - 1u)) &&
                                                            number < ((TZrInt64)1 << (bits - 1u))
                                                  : number >= 0 && number < ((TZrInt64)1 << bits)));
    }
    if (strcmp(typeName, "float") == 0 || strcmp(typeName, "f64") == 0) {
        if (ZR_VALUE_IS_TYPE_INT(value->type)) {
            ZrCore_Value_InitAsFloat(state, value, (TZrFloat64)value->value.nativeObject.nativeInt64);
        }
        return (TZrBool)ZR_VALUE_IS_TYPE_FLOAT(value->type);
    }
    if (strcmp(typeName, "string") == 0) {
        return (TZrBool)ZR_VALUE_IS_TYPE_STRING(value->type);
    }
    return (TZrBool)(strcmp(typeName, "bool") != 0 || ZR_VALUE_IS_TYPE_BOOL(value->type));
}

TZrBool compiler_enum_check_member_name(SZrCompilerState *cs, SZrObject *earlierMembers, const SZrAstNode *member) {
    const SZrEnumScope scope = {.cs = cs, .members = earlierMembers};
    SZrString *name = member->data.enumMember.name->name;
    TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

    if (find_member(&scope, name) == ZR_NULL) {
        return ZR_TRUE;
    }
    snprintf(message, sizeof(message), "The enum already has a member '%s'", ZrCore_String_GetNativeString(name));
    ZrParser_Compiler_Error(cs, message, member->location);
    return ZR_FALSE;
}

TZrBool compiler_enum_evaluate_member(SZrCompilerState *cs, const SZrEnumDeclaration *enumDeclaration,
                                      SZrObject *earlierMembers, SZrString *valueTypeName, SZrAstNode *expression,
                                      SZrTypeValue *outValue) {
    const SZrEnumScope scope = {.cs = cs, .declaration = enumDeclaration, .members = earlierMembers};
    const TZrChar *typeName = ZrCore_String_GetNativeString(valueTypeName);
    TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

    if (!evaluate(&scope, expression, outValue)) {
        if (!cs->hasError) {
            ZrParser_Compiler_Error(cs, "The value of an enum member must be a constant expression",
                                    expression->location);
        }
        return ZR_FALSE;
    }
    if (!convert(cs->state, typeName, outValue)) {
        snprintf(message, sizeof(message), "The value of this enum member must be of type '%s'", typeName);
        ZrParser_Compiler_Error(cs, message, expression->location);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}
