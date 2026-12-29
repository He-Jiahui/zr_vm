#include "compiler_import_type_alias.h"

#include <stdio.h>

#include "compiler/expression/compile_expression_internal.h"
#include "compiler_type_value_alias.h"
#include "type_inference_internal.h"
#include "zr_vm_core/string.h"

static void register_type_alias(SZrCompilerState *cs,
        const SZrIdentifier *binding, SZrString *qualifiedTypeName) {
    SZrInferredType aliasType;

    ZrParser_InferredType_InitFull(cs->state, &aliasType,
            ZR_VALUE_TYPE_OBJECT, ZR_FALSE, qualifiedTypeName);
    compiler_register_type_value_alias(cs, binding->name, &aliasType,
            binding->syntaxContext);
    ZrParser_InferredType_Free(cs->state, &aliasType);
}

static SZrString *build_qualified_type_name(SZrCompilerState *cs,
        SZrString *moduleName, SZrString *typeName) {
    TZrNativeString moduleNameText = ZrCore_String_GetNativeString(moduleName);
    TZrNativeString typeNameText = ZrCore_String_GetNativeString(typeName);
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    TZrInt32 written;

    if (moduleNameText == ZR_NULL || typeNameText == ZR_NULL) {
        return ZR_NULL;
    }
    written = snprintf(buffer, sizeof(buffer), "%s.%s", moduleNameText, typeNameText);
    if (written <= 0 || (TZrSize)written >= sizeof(buffer)) {
        return ZR_NULL;
    }
    return ZrCore_String_Create(cs->state, buffer, (TZrSize)written);
}

static TZrBool report_duplicate_type_name(SZrCompilerState *cs,
        SZrString *name, SZrFileRange location) {
    TZrNativeString nameText = ZrCore_String_GetNativeString(name);
    TZrChar errorMessage[ZR_PARSER_ERROR_BUFFER_LENGTH];

    if (nameText != ZR_NULL) {
        snprintf(errorMessage, sizeof(errorMessage),
                "Type name '%s' is already declared in this context", nameText);
    } else {
        snprintf(errorMessage, sizeof(errorMessage),
                "Type name is already declared in this context");
    }
    ZrParser_Compiler_Error(cs, errorMessage, location);
    return ZR_FALSE;
}

static TZrBool register_explicit_type_name(SZrCompilerState *cs,
        const SZrIdentifier *binding, SZrFileRange location) {
    TZrBool isRoot;
    TZrBool publishRootName;
    const SZrScope *scope = cs->scopeStack.length > 0U
            ? ZrCore_Array_Get(&cs->scopeStack, cs->scopeStack.length - 1U)
            : ZR_NULL;

    if (!ZrParser_SyntaxContext_IsValid(binding->syntaxContext)) {
        ZrParser_Compiler_Error(cs,
                "Invalid syntax context for imported type binding", location);
        return ZR_FALSE;
    }
    isRoot = ZrParser_SyntaxContext_Equal(
            ZrParser_SyntaxContext_Normalize(
                    binding->syntaxContext, ZR_SYNTAX_NAMESPACE_LOCAL),
            ZrParser_SyntaxContext_Root());
    publishRootName = (TZrBool)(isRoot &&
            (scope == ZR_NULL || scope->preserveTypeValueAliases));
    if (compiler_find_current_type_value_alias(cs, binding->name,
                binding->syntaxContext) != ZR_NULL ||
        (publishRootName &&
         ((cs->typeEnv != ZR_NULL &&
           ZrParser_TypeEnvironment_LookupType(cs->typeEnv, binding->name)) ||
          find_type_declaration(cs, binding->name) != ZR_NULL))) {
        return report_duplicate_type_name(cs, binding->name, location);
    }

    /* The name-only registry represents outer root bindings; local and marked
     * aliases use the scoped map consumed by annotation inference. */
    if (publishRootName && cs->typeEnv != ZR_NULL &&
        !ZrParser_TypeEnvironment_RegisterType(cs->state, cs->typeEnv, binding->name)) {
        ZrParser_Compiler_Error(cs,
                "Failed to register explicit imported type binding", location);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

TZrBool compiler_destructuring_entry(SZrAstNode *entry,
        const SZrIdentifier **outBinding, SZrString **outFieldName,
        SZrFileRange *outLocation) {
    *outBinding = ZR_NULL;
    *outFieldName = ZR_NULL;
    if (entry == ZR_NULL) {
        return ZR_FALSE;
    }
    if (entry->type == ZR_AST_IDENTIFIER_LITERAL) {
        if (entry->data.identifier.name == ZR_NULL) {
            return ZR_FALSE;
        }
        *outBinding = &entry->data.identifier;
        *outFieldName = entry->data.identifier.name;
        *outLocation = entry->location;
        return ZR_TRUE;
    }
    if (entry->type == ZR_AST_KEY_VALUE_PAIR) {
        SZrKeyValuePair *pair = &entry->data.keyValuePair;

        if (pair->keyIsComputed || pair->key == ZR_NULL ||
            pair->key->type != ZR_AST_IDENTIFIER_LITERAL ||
            pair->key->data.identifier.name == ZR_NULL || pair->value == ZR_NULL ||
            pair->value->type != ZR_AST_IDENTIFIER_LITERAL ||
            pair->value->data.identifier.name == ZR_NULL) {
            return ZR_FALSE;
        }
        *outBinding = &pair->key->data.identifier;
        *outFieldName = pair->value->data.identifier.name;
        *outLocation = entry->location;
        return ZR_TRUE;
    }
    return ZR_FALSE;
}

SZrString *compiler_destructured_import_module(const SZrAstNode *node) {
    const SZrVariableDeclaration *decl;
    const SZrAstNode *path;

    if (node == ZR_NULL || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return ZR_NULL;
    }
    decl = &node->data.variableDeclaration;
    if (decl->pattern == ZR_NULL || decl->pattern->type != ZR_AST_DESTRUCTURING_OBJECT ||
        decl->value == ZR_NULL || decl->value->type != ZR_AST_IMPORT_EXPRESSION) {
        return ZR_NULL;
    }
    path = decl->value->data.importExpression.modulePath;
    return path != ZR_NULL && path->type == ZR_AST_STRING_LITERAL ? path->data.stringLiteral.value : ZR_NULL;
}

TZrBool compiler_register_imported_destructured_type_aliases(
        SZrCompilerState *cs, SZrAstNode *node) {
    SZrString *moduleName = compiler_destructured_import_module(node);
    SZrTypePrototypeInfo *modulePrototype;
    SZrDestructuringObject *destructuring;

    if (cs == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrSize index = 0U; index < cs->declaredTypeImports.length; index++) {
        if (*(SZrAstNode **)ZrCore_Array_Get(&cs->declaredTypeImports, index) == node) {
            return ZR_TRUE;
        }
    }
    if (!ensure_import_module_compile_info(cs, moduleName)) {
        return ZR_TRUE;
    }
    ZrCore_Array_Push(cs->state, &cs->declaredTypeImports, &node);
    modulePrototype = find_compiler_type_prototype(cs, moduleName);
    if (modulePrototype == ZR_NULL || modulePrototype->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
        return ZR_TRUE;
    }
    destructuring = &node->data.variableDeclaration.pattern->data.destructuringObject;
    if (destructuring->keys == ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrSize index = 0U; index < destructuring->keys->count; index++) {
        SZrAstNode *entry = destructuring->keys->nodes[index];
        const SZrIdentifier *binding;
        SZrString *fieldName;
        SZrFileRange bindingLocation;
        SZrTypeMemberInfo *memberInfo;
        const SZrTypePrototypeInfo *typePrototype;
        SZrString *exportedTypeName;
        SZrString *qualifiedTypeName;

        if (!compiler_destructuring_entry(entry, &binding, &fieldName, &bindingLocation)) {
            continue;
        }
        memberInfo = find_compiler_type_member(cs, moduleName, fieldName);
        exportedTypeName = memberInfo != ZR_NULL ? memberInfo->fieldTypeName : ZR_NULL;
        if (exportedTypeName == ZR_NULL) {
            continue;
        }
        if (!ZrCore_String_Equal(exportedTypeName, fieldName)) {
            /* A class with the name of another module's class is registered as `module.Name`. */
            qualifiedTypeName = build_qualified_type_name(cs, moduleName, fieldName);
            if (qualifiedTypeName == ZR_NULL || !ZrCore_String_Equal(exportedTypeName, qualifiedTypeName)) {
                continue;
            }
        }
        typePrototype = find_compiler_type_prototype(cs, exportedTypeName);
        if (typePrototype == ZR_NULL) {
            continue;
        }
        if (!register_explicit_type_name(cs, binding, bindingLocation)) {
            return ZR_FALSE;
        }
        /* `module.Name` gives a type of a script module the name it is registered under.
         * The destructured name must mean the same type. */
        qualifiedTypeName = typePrototype->isNativeRuntime
                                    ? build_qualified_type_name(cs, moduleName, fieldName)
                                    : exportedTypeName;
        if (qualifiedTypeName != ZR_NULL) {
            register_type_alias(cs, binding, qualifiedTypeName);
        }
    }
    return ZR_TRUE;
}

SZrString *compiler_imported_generic_name(
        SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext) {
    const SZrTypeBinding *binding;
    const SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || name == ZR_NULL) {
        return name;
    }
    binding = compiler_find_type_value_alias(cs, name, syntaxContext);
    if (binding == ZR_NULL || binding->type.typeName == ZR_NULL || binding->type.elementTypes.length > 0U ||
        ZrCore_String_Equal(binding->type.typeName, name)) {
        return name;
    }
    prototype = find_compiler_type_prototype(cs, binding->type.typeName);
    return prototype != ZR_NULL && prototype->name != ZR_NULL && prototype->genericParameters.length > 0U
                   ? prototype->name
                   : name;
}
