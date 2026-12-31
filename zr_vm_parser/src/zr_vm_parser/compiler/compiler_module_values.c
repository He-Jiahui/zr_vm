#include "compiler/compiler_module_values.h"

#include <stdio.h>

#include "compiler/compiler_destructured_import.h"
#include "compiler/compiler_function_overload.h"
#include "compiler/compiler_import_type_alias.h"
#include "compiler/compiler_internal.h"
#include "zr_vm_core/string.h"

typedef enum EZrModuleVariableKind {
    ZR_MODULE_VARIABLE_NONE,
    ZR_MODULE_VARIABLE_FUNCTION,
    ZR_MODULE_VARIABLE_VALUE,
    ZR_MODULE_VARIABLE_MUTABLE
} EZrModuleVariableKind;

typedef struct SZrModuleValueUse {
    SZrString *typeName;
    SZrString *variableName;
    SZrSyntaxContext syntaxContext;
    SZrString *memberName;
    TZrBool isFunction;
    TZrBool isStored;
} SZrModuleValueUse;

static TZrBool is_name(const SZrIdentifier *identifier, SZrString *name, SZrSyntaxContext syntaxContext) {
    return (TZrBool)(identifier != ZR_NULL && identifier->name != ZR_NULL &&
                     ZrCore_String_Equal(identifier->name, name) &&
                     compiler_binding_contexts_equal(identifier->syntaxContext, syntaxContext,
                                                     ZR_SYNTAX_NAMESPACE_LOCAL));
}

static TZrBool pattern_declares(const SZrAstNode *pattern, SZrString *name, SZrSyntaxContext syntaxContext) {
    const SZrAstNodeArray *keys;

    if (pattern == ZR_NULL) {
        return ZR_FALSE;
    }
    if (pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
        return is_name(&pattern->data.identifier, name, syntaxContext);
    }
    if (pattern->type == ZR_AST_DESTRUCTURING_ARRAY) {
        keys = pattern->data.destructuringArray.keys;
        for (TZrSize index = 0u; keys != ZR_NULL && index < keys->count; index++) {
            if (pattern_declares(keys->nodes[index], name, syntaxContext)) {
                return ZR_TRUE;
            }
        }
        return ZR_FALSE;
    }
    keys = pattern->type == ZR_AST_DESTRUCTURING_OBJECT ? pattern->data.destructuringObject.keys : ZR_NULL;
    for (TZrSize index = 0u; keys != ZR_NULL && index < keys->count; index++) {
        const SZrIdentifier *variable;
        SZrString *memberName;
        SZrFileRange location;

        if (compiler_destructuring_entry(keys->nodes[index], &variable, &memberName, &location) &&
            is_name(variable, name, syntaxContext)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static const SZrTypeBinding *find_binding(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext) {
    return cs->typeEnv != ZR_NULL
                   ? ZrParser_TypeEnvironment_FindVariableBindingWithContext(cs->typeEnv, name, syntaxContext)
                   : ZR_NULL;
}

static EZrModuleVariableKind statement_declares(SZrCompilerState *cs, const SZrAstNode *statement, SZrString *name,
                                                SZrSyntaxContext syntaxContext) {
    if (statement->type == ZR_AST_FUNCTION_DECLARATION && statement->data.functionDeclaration.name != ZR_NULL &&
        statement->data.functionDeclaration.name->name != ZR_NULL) {
        const SZrIdentifier function = {
                .name = compiler_function_variable_name(cs->state, &statement->data.functionDeclaration),
                .syntaxContext = statement->data.functionDeclaration.name->syntaxContext};
        return is_name(&function, name, syntaxContext) ? ZR_MODULE_VARIABLE_FUNCTION : ZR_MODULE_VARIABLE_NONE;
    }
    /* As in functions, a variable that is declared further down has no type yet and cannot be used. */
    if (statement->type == ZR_AST_VARIABLE_DECLARATION &&
        pattern_declares(statement->data.variableDeclaration.pattern, name, syntaxContext) &&
        find_binding(cs, name, syntaxContext) != ZR_NULL) {
        return statement->data.variableDeclaration.isConst ? ZR_MODULE_VARIABLE_VALUE : ZR_MODULE_VARIABLE_MUTABLE;
    }
    return ZR_MODULE_VARIABLE_NONE;
}

/* The variable that the name means in the type being compiled. */
static EZrModuleVariableKind find_module_variable(SZrCompilerState *cs, SZrString *name,
                                                  SZrSyntaxContext syntaxContext) {
    const SZrAstNodeArray *statements =
            cs->scriptAst != ZR_NULL && cs->scriptAst->type == ZR_AST_SCRIPT ? cs->scriptAst->data.script.statements
                                                                           : ZR_NULL;
    EZrModuleVariableKind kind = ZR_MODULE_VARIABLE_NONE;
    TZrBool isTypeOfModule = ZR_FALSE;

    if (name == ZR_NULL || cs->currentTypeNode == ZR_NULL || cs->currentTypeName == ZR_NULL ||
        cs->currentFunctionNode == ZR_NULL) {
        return ZR_MODULE_VARIABLE_NONE;
    }
    for (TZrSize index = 0u; statements != ZR_NULL && index < statements->count; index++) {
        const SZrAstNode *statement = statements->nodes[index];

        if (statement == ZR_NULL) {
            continue;
        }
        isTypeOfModule |= (TZrBool)(statement == cs->currentTypeNode);
        if (kind == ZR_MODULE_VARIABLE_NONE) {
            kind = statement_declares(cs, statement, name, syntaxContext);
        }
    }
    if (!isTypeOfModule) {
        return ZR_MODULE_VARIABLE_NONE;
    }
    return kind == ZR_MODULE_VARIABLE_NONE && compiler_is_destructured_module_variable(cs, name)
                   ? ZR_MODULE_VARIABLE_VALUE
                   : kind;
}

TZrBool compiler_is_module_value(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext) {
    const EZrModuleVariableKind kind = find_module_variable(cs, name, syntaxContext);

    return (TZrBool)(kind == ZR_MODULE_VARIABLE_FUNCTION || kind == ZR_MODULE_VARIABLE_VALUE);
}

/* A static member shares the value itself. Structs are copied, and an owner has only one place. */
static TZrBool value_can_be_shared(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext) {
    const SZrTypeBinding *binding = find_binding(cs, name, syntaxContext);

    return (TZrBool)(binding == ZR_NULL ||
                     (binding->type.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
                      binding->type.referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                      !compiler_find_inline_type_layout_for_inferred(cs, &binding->type, ZR_NULL, ZR_NULL, ZR_NULL)));
}

static SZrString *use_module_value(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext,
                                   TZrBool isFunction) {
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    SZrModuleValueUse use = {.typeName = cs->currentTypeName,
                             .variableName = name,
                             .syntaxContext = syntaxContext,
                             .isFunction = isFunction};
    TZrInt32 length;

    for (TZrSize index = 0u; index < cs->moduleValueUses.length; index++) {
        const SZrModuleValueUse *known = ZrCore_Array_Get(&cs->moduleValueUses, index);

        if (ZrCore_String_Equal(known->typeName, use.typeName) && ZrCore_String_Equal(known->variableName, name) &&
            compiler_binding_contexts_equal(known->syntaxContext, syntaxContext, ZR_SYNTAX_NAMESPACE_LOCAL)) {
            return known->memberName;
        }
    }
    /* A name that source code cannot spell. It has the type in it because a subclass inherits static members. */
    length = snprintf(buffer, sizeof(buffer), "%s:%s (%u)", ZrCore_String_GetNativeString(use.typeName),
                      ZrCore_String_GetNativeString(name), (unsigned)cs->moduleValueUses.length);
    if (length <= 0 || (TZrSize)length >= sizeof(buffer)) {
        return ZR_NULL;
    }
    use.memberName = ZrCore_String_Create(cs->state, buffer, (TZrSize)length);
    ZrCore_Array_Push(cs->state, &cs->moduleValueUses, &use);
    return use.memberName;
}

TZrBool compiler_load_module_value(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext,
                                   SZrFileRange location) {
    const EZrModuleVariableKind kind = find_module_variable(cs, name, syntaxContext);
    SZrString *memberName;
    TZrUInt32 slot;
    TZrUInt32 memberId;

    if (kind == ZR_MODULE_VARIABLE_NONE) {
        return ZR_FALSE;
    }
    if (kind == ZR_MODULE_VARIABLE_MUTABLE || !value_can_be_shared(cs, name, syntaxContext)) {
        TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

        snprintf(message, sizeof(message),
                 kind == ZR_MODULE_VARIABLE_MUTABLE
                         ? "Constructors, properties, operators and struct methods cannot use the module variable '%s' "
                           "because it can change; declare it with 'let' or make it a static field"
                         : "Constructors, properties, operators and struct methods cannot use the module variable '%s' "
                           "because it holds a struct, a reference or an owner; make it a static field",
                 ZrCore_String_GetNativeString(name));
        ZrParser_Compiler_Error(cs, message, location);
        return ZR_TRUE;
    }
    memberName = use_module_value(cs, name, syntaxContext, (TZrBool)(kind == ZR_MODULE_VARIABLE_FUNCTION));
    slot = memberName != ZR_NULL ? emit_load_global_identifier(cs, cs->currentTypeName) : ZR_PARSER_SLOT_NONE;
    memberId = slot != ZR_PARSER_SLOT_NONE ? compiler_get_or_add_member_entry(cs, memberName)
                                           : ZR_PARSER_MEMBER_ID_NONE;
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        if (!cs->hasError) {
            ZrParser_Compiler_Error(cs, "Failed to load a value of the module", location);
        }
        return ZR_TRUE;
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), (TZrUInt16)slot, (TZrUInt16)slot,
                                              (TZrUInt16)memberId));
    cs->lastExpressionSlot = slot;
    return ZR_TRUE;
}

/* The variables of all functions exist from the start, and get their values at the declarations. */
static TZrUInt32 find_value(SZrCompilerState *cs, const SZrModuleValueUse *use) {
    return use->isFunction && find_child_function_index_with_context(cs, use->variableName, use->syntaxContext) ==
                                      ZR_PARSER_INDEX_NONE
                   ? ZR_PARSER_SLOT_NONE
                   : find_local_var_with_context(cs, use->variableName, use->syntaxContext);
}

void compiler_store_module_values(SZrCompilerState *cs) {
    const TZrSize stackSlotCount = cs->stackSlotCount;
    const TZrUInt32 lastExpressionSlot = cs->lastExpressionSlot;

    if (cs->currentFunctionNode != ZR_NULL) {
        return;
    }
    for (TZrSize index = 0u; index < cs->moduleValueUses.length && !cs->hasError; index++) {
        SZrModuleValueUse *use = ZrCore_Array_Get(&cs->moduleValueUses, index);
        const TZrUInt32 valueSlot = use->isStored ? ZR_PARSER_SLOT_NONE : find_value(cs, use);
        TZrUInt32 typeSlot;
        TZrUInt32 memberId;

        if (valueSlot == ZR_PARSER_SLOT_NONE) {
            continue;
        }
        use->isStored = ZR_TRUE;
        typeSlot = emit_load_global_identifier(cs, use->typeName);
        memberId = typeSlot != ZR_PARSER_SLOT_NONE ? compiler_get_or_add_member_entry(cs, use->memberName)
                                                   : ZR_PARSER_MEMBER_ID_NONE;
        if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
            break;
        }
        emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER), (TZrUInt16)valueSlot,
                                                  (TZrUInt16)typeSlot, (TZrUInt16)memberId));
        ZrParser_Compiler_TrimStackToCount(cs, stackSlotCount);
    }
    cs->lastExpressionSlot = lastExpressionSlot;
}

void compiler_init_module_values(SZrCompilerState *cs) {
    ZrCore_Array_Init(cs->state, &cs->moduleValueUses, sizeof(SZrModuleValueUse), ZR_PARSER_INITIAL_CAPACITY_TINY);
}

void compiler_free_module_values(SZrCompilerState *cs) {
    ZrCore_Array_Free(cs->state, &cs->moduleValueUses);
}
