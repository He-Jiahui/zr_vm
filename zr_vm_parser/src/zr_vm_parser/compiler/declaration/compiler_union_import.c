#include "compiler/declaration/compiler_union_import.h"

#include "compiler/compiler_internal.h"
#include "compiler/compiler_type_prototype_lookup.h"
#include "compiler/expression/compile_expression_internal.h"
#include "zr_vm_parser/parser.h"

/* Counts the text when buffer is null. */
typedef struct SZrUnionImportText {
    TZrChar *buffer;
    TZrSize length;
} SZrUnionImportText;

static TZrBool union_import_append(SZrUnionImportText *text, const TZrChar *part) {
    TZrSize length = part != ZR_NULL ? strlen(part) : 0U;

    if (length == 0U) {
        return ZR_FALSE;
    }
    if (text->buffer != ZR_NULL) {
        memcpy(text->buffer + text->length, part, length);
    }
    text->length += length;
    return ZR_TRUE;
}

static TZrBool union_import_append_name(SZrUnionImportText *text, const SZrString *name) {
    return (TZrBool)(name != ZR_NULL && union_import_append(text, ZrCore_String_GetNativeString((SZrString *)name)));
}

static TZrBool union_import_append_type(SZrCompilerState *cs, SZrUnionImportText *text, SZrType *type) {
    EZrOwnershipQualifier ownership = ZR_OWNERSHIP_QUALIFIER_NONE;
    const SZrType *ownedType = ZR_NULL;

    if (type == ZR_NULL || type->hasArraySizeConstraint || type->isReadonlyView ||
        type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return ZR_FALSE;
    }
    if (ZrParser_AstType_TryUnwrapOwnershipGeneric(type, &ownership, &ownedType)) {
        if (!union_import_append_name(text, type->name->data.genericType.name->name) ||
            !union_import_append(text, "<") || !union_import_append_type(cs, text, (SZrType *)ownedType) ||
            !union_import_append(text, ">")) {
            return ZR_FALSE;
        }
    } else {
        SZrString *name = extract_type_name_string(cs, type);

        if (name == ZR_NULL) {
            /* A function type has no name in the syntax tree. */
            SZrInferredType inferredType;

            ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
            if (!type->nullableAnnotation && ZrParser_AstTypeToInferredType_Convert(cs, type, &inferredType) &&
                inferredType.baseType == ZR_VALUE_TYPE_CLOSURE) {
                name = inferredType.typeName;
            }
            ZrParser_InferredType_Free(cs->state, &inferredType);
        }
        if (!union_import_append_name(text, name)) {
            return ZR_FALSE;
        }
    }
    return (TZrBool)(!type->nullableAnnotation || union_import_append(text, "?"));
}

static TZrBool union_import_append_variant(SZrCompilerState *cs, SZrUnionImportText *text,
                                           const SZrUnionVariant *variant) {
    const TZrBool isStruct = (TZrBool)(variant->kind == ZR_UNION_VARIANT_STRUCT);

    if (variant->name == ZR_NULL || (variant->isDefaultUsingVariant && !union_import_append(text, "@")) ||
        !union_import_append_name(text, variant->name->name)) {
        return ZR_FALSE;
    }
    if (variant->kind != ZR_UNION_VARIANT_UNIT) {
        if (!union_import_append(text, isStruct ? " { " : "(")) {
            return ZR_FALSE;
        }
        for (TZrSize index = 0U; variant->fields != ZR_NULL && index < variant->fields->count; index++) {
            const SZrAstNode *field = variant->fields->nodes[index];

            if (field == ZR_NULL || field->type != ZR_AST_PARAMETER || field->data.parameter.name == ZR_NULL ||
                (index > 0U && !union_import_append(text, ", ")) ||
                !union_import_append_name(text, field->data.parameter.name->name) ||
                !union_import_append(text, ": ") ||
                !union_import_append_type(cs, text, field->data.parameter.typeInfo)) {
                return ZR_FALSE;
            }
        }
        if (!union_import_append(text, isStruct ? " }" : ")")) {
            return ZR_FALSE;
        }
    }
    return union_import_append(text, "; ");
}

/* The constraints of the parameters were checked in the module that declares the union, and the importer finds them in
 * the metadata of the type. */
static TZrBool union_import_append_type_parameters(SZrUnionImportText *text, const SZrGenericDeclaration *generic) {
    if (generic == ZR_NULL || generic->params == ZR_NULL || generic->params->count == 0U) {
        return ZR_TRUE;
    }
    for (TZrSize index = 0U; index < generic->params->count; index++) {
        const SZrAstNode *parameter = generic->params->nodes[index];

        if (parameter == ZR_NULL || parameter->type != ZR_AST_PARAMETER || parameter->data.parameter.name == ZR_NULL ||
            parameter->data.parameter.genericKind != ZR_GENERIC_PARAMETER_TYPE ||
            !union_import_append(text, index == 0U ? "<" : ", ") ||
            !union_import_append_name(text, parameter->data.parameter.name->name)) {
            return ZR_FALSE;
        }
    }
    return union_import_append(text, ">");
}

static TZrBool union_import_append_declaration(SZrCompilerState *cs, SZrUnionImportText *text,
                                               const SZrUnionDeclaration *declaration) {
    if (!union_import_append(text, "union ") || !union_import_append_name(text, declaration->name->name) ||
        !union_import_append_type_parameters(text, declaration->generic) || !union_import_append(text, " { ")) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < declaration->variants->count; index++) {
        const SZrAstNode *variant = declaration->variants->nodes[index];

        if (variant == ZR_NULL || variant->type != ZR_AST_UNION_VARIANT ||
            !union_import_append_variant(cs, text, &variant->data.unionVariant)) {
            return ZR_FALSE;
        }
    }
    return union_import_append(text, "}");
}

SZrString *compiler_union_build_import_text(SZrCompilerState *cs, const SZrUnionDeclaration *declaration) {
    SZrUnionImportText text = {0};
    SZrString *result = ZR_NULL;
    TZrSize length;

    if (cs == ZR_NULL || declaration == ZR_NULL || declaration->name == ZR_NULL ||
        declaration->variants == ZR_NULL || !union_import_append_declaration(cs, &text, declaration)) {
        return ZR_NULL;
    }
    length = text.length;
    text.length = 0U;
    text.buffer = (TZrChar *)ZrCore_Memory_RawMallocWithType(cs->state->global, length, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (text.buffer != ZR_NULL) {
        if (union_import_append_declaration(cs, &text, declaration)) {
            result = ZrCore_String_Create(cs->state, text.buffer, text.length);
        }
        ZrCore_Memory_RawFreeWithType(cs->state->global, text.buffer, length, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    return result;
}

/* The names were checked in the module that declares the union. */
static void union_import_mark_types_resolved(SZrType *type) {
    const SZrAstNode *name = type != ZR_NULL ? type->name : ZR_NULL;
    const SZrAstNodeArray *parts = ZR_NULL;

    if (name == ZR_NULL) {
        return;
    }
    type->isImplicitBuiltinType = ZR_TRUE;
    if (name->type == ZR_AST_GENERIC_TYPE) {
        parts = name->data.genericType.params;
    } else if (name->type == ZR_AST_TUPLE_TYPE) {
        parts = name->data.tupleType.elements;
    } else if (name->type == ZR_AST_FUNCTION_TYPE) {
        parts = name->data.functionType.params;
        union_import_mark_types_resolved(name->data.functionType.returnType);
    }
    for (TZrSize index = 0U; parts != ZR_NULL && index < parts->count; index++) {
        SZrAstNode *part = parts->nodes[index];

        if (part != ZR_NULL && part->type == ZR_AST_TYPE) {
            union_import_mark_types_resolved(&part->data.type);
        } else if (part != ZR_NULL && part->type == ZR_AST_PARAMETER) {
            union_import_mark_types_resolved(part->data.parameter.typeInfo);
        }
    }
    union_import_mark_types_resolved(type->subType);
}

static void union_import_mark_declaration_resolved(const SZrUnionDeclaration *declaration) {
    for (TZrSize index = 0U; declaration->variants != ZR_NULL && index < declaration->variants->count; index++) {
        const SZrAstNodeArray *fields = declaration->variants->nodes[index]->data.unionVariant.fields;

        for (TZrSize fieldIndex = 0U; fields != ZR_NULL && fieldIndex < fields->count; fieldIndex++) {
            union_import_mark_types_resolved(fields->nodes[fieldIndex]->data.parameter.typeInfo);
        }
    }
}

static SZrAstNode *union_import_script_declaration(const SZrAstNode *script) {
    const SZrAstNodeArray *statements =
            script != ZR_NULL && script->type == ZR_AST_SCRIPT ? script->data.script.statements : ZR_NULL;
    SZrAstNode *declaration = statements != ZR_NULL && statements->count == 1U ? statements->nodes[0] : ZR_NULL;

    return declaration != ZR_NULL && declaration->type == ZR_AST_UNION_DECLARATION &&
                           declaration->data.unionDeclaration.name != ZR_NULL
                   ? declaration
                   : ZR_NULL;
}

/* Opt<int> is an instance of the generic union Opt. */
static TZrBool union_import_declaration_has_name(const SZrUnionDeclaration *declaration, SZrString *typeName) {
    const TZrChar *name = ZrCore_String_GetNativeString(declaration->name->name);
    const TZrChar *text = ZrCore_String_GetNativeString(typeName);
    const TZrSize length = name != ZR_NULL ? strlen(name) : 0U;

    return (TZrBool)(length != 0U && text != ZR_NULL && strncmp(name, text, length) == 0 &&
                     (text[length] == '\0' || (text[length] == '<' && declaration->generic != ZR_NULL)));
}

SZrAstNode *compiler_union_find_registered_import(SZrCompilerState *cs, SZrString *typeName) {
    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }
    for (TZrSize index = 0U; index < cs->importedUnionScripts.length; index++) {
        SZrAstNode **script = (SZrAstNode **)ZrCore_Array_Get(&cs->importedUnionScripts, index);
        SZrAstNode *declaration = script != ZR_NULL ? union_import_script_declaration(*script) : ZR_NULL;

        if (declaration != ZR_NULL && union_import_declaration_has_name(&declaration->data.unionDeclaration, typeName)) {
            return declaration;
        }
    }
    return ZR_NULL;
}

SZrAstNode *compiler_union_find_imported_declaration(SZrCompilerState *cs, SZrString *typeName) {
    SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || typeName == ZR_NULL || cs->importedUnionScripts.length == 0U) {
        return ZR_NULL;
    }
    prototype = find_compiler_type_prototype(cs, typeName);
    return prototype != ZR_NULL && prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION &&
                           prototype->importModuleName != ZR_NULL
                   ? compiler_union_find_registered_import(cs, prototype->name)
                   : ZR_NULL;
}

/* `Opt` of `lib.Opt.None` and of `lib.Opt<int>.None`. */
static SZrString *union_import_member_type_name(const SZrAstNode *property) {
    const SZrAstNode *name = property;

    if (property->type == ZR_AST_TYPE) {
        name = property->data.type.name;
        if (name != ZR_NULL && name->type == ZR_AST_GENERIC_TYPE) {
            return name->data.genericType.name != ZR_NULL ? name->data.genericType.name->name : ZR_NULL;
        }
    }
    return name != ZR_NULL && name->type == ZR_AST_IDENTIFIER_LITERAL ? name->data.identifier.name : ZR_NULL;
}

static SZrAstNode *union_import_find_module_member(SZrCompilerState *cs, const SZrPrimaryExpression *primary) {
    const SZrAstNode *member;
    SZrString *memberName;
    SZrInferredType rootType;
    SZrAstNode *declaration = ZR_NULL;

    if (cs == ZR_NULL || cs->typeEnv == ZR_NULL || cs->importedUnionScripts.length == 0U || primary == ZR_NULL ||
        primary->property == ZR_NULL || primary->property->type != ZR_AST_IDENTIFIER_LITERAL ||
        primary->members == ZR_NULL || primary->members->count < 2U) {
        return ZR_NULL;
    }
    member = primary->members->nodes[0];
    if (member == ZR_NULL || member->type != ZR_AST_MEMBER_EXPRESSION || member->data.memberExpression.computed ||
        member->data.memberExpression.property == ZR_NULL) {
        return ZR_NULL;
    }
    memberName = union_import_member_type_name(member->data.memberExpression.property);
    if (memberName == ZR_NULL) {
        return ZR_NULL;
    }

    ZrParser_InferredType_Init(cs->state, &rootType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_TypeEnvironment_LookupVariable(cs->state, cs->typeEnv, primary->property->data.identifier.name,
                                                &rootType) &&
        rootType.typeName != ZR_NULL) {
        SZrTypePrototypeInfo *module = find_compiler_type_prototype(cs, rootType.typeName);

        if (module != ZR_NULL && module->type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
            for (TZrSize index = 0U; index < module->members.length && declaration == ZR_NULL; index++) {
                const SZrTypeMemberInfo *info = (const SZrTypeMemberInfo *)ZrCore_Array_Get(&module->members, index);

                if (info != ZR_NULL && info->name != ZR_NULL &&
                    ZrCore_String_Equal(info->name, memberName)) {
                    declaration = compiler_union_find_registered_import(cs, info->fieldTypeName);
                }
            }
        }
    }
    ZrParser_InferredType_Free(cs->state, &rootType);
    return declaration;
}

SZrAstNode *compiler_union_find_expression_target(SZrCompilerState *cs, const SZrPrimaryExpression *primary,
                                                  SZrString **typeName, SZrAstNodeArray *members) {
    SZrAstNode *declaration;
    TZrSize first = 0U;

    if (cs == ZR_NULL || primary == ZR_NULL || primary->members == ZR_NULL || primary->members->count == 0U ||
        typeName == ZR_NULL || members == ZR_NULL) {
        return ZR_NULL;
    }
    declaration = try_find_union_declaration_for_type_name(cs, *typeName);
    if (declaration == ZR_NULL) {
        declaration = union_import_find_module_member(cs, primary);
        first = 1U;
    }
    if (declaration == ZR_NULL) {
        return ZR_NULL;
    }
    if (compiler_union_find_registered_import(cs, declaration->data.unionDeclaration.name->name) == declaration) {
        SZrString *requestedName = *typeName;

        if (first != 0U) {
            const SZrAstNode *property = primary->members->nodes[0]->data.memberExpression.property;

            requestedName = property->type == ZR_AST_TYPE
                                    ? extract_type_name_string(cs, (SZrType *)&property->data.type)
                                    : ZR_NULL;
        }
        /* The definition gives the name and the expression gives the type arguments. */
        *typeName = compile_expression_build_canonical_module_member_type_name(
                cs, declaration->data.unionDeclaration.name->name, requestedName);
    }
    *members = *primary->members;
    members->nodes += first;
    members->count -= first;
    return declaration;
}

static SZrString *union_import_text_of_prototype(SZrCompilerState *cs, const SZrTypePrototypeInfo *prototype) {
    for (TZrSize index = 0U; index < prototype->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&prototype->members, index);
        SZrTypeValue key;
        const SZrTypeValue *value;
        SZrString *fieldName;

        if (member == ZR_NULL || !member->hasDecoratorMetadata || member->declarationOrder != 0U ||
            member->decoratorMetadataValue.type != ZR_VALUE_TYPE_OBJECT ||
            member->decoratorMetadataValue.value.object == ZR_NULL) {
            continue;
        }
        fieldName = ZrCore_String_CreateFromNative(cs->state, ZR_PARSER_UNION_IMPORT_TEXT_FIELD);
        if (fieldName == ZR_NULL) {
            return ZR_NULL;
        }
        ZrCore_Value_InitAsRawObject(cs->state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(fieldName));
        key.type = ZR_VALUE_TYPE_STRING;
        value = ZrCore_Object_GetValue(
                cs->state, ZR_CAST_OBJECT(cs->state, member->decoratorMetadataValue.value.object), &key);
        return value != ZR_NULL && value->type == ZR_VALUE_TYPE_STRING && value->value.object != ZR_NULL
                       ? ZR_CAST_STRING(cs->state, value->value.object)
                       : ZR_NULL;
    }
    return ZR_NULL;
}

TZrBool compiler_union_register_imported_declaration(SZrCompilerState *cs, const SZrTypePrototypeInfo *prototype) {
    SZrString *text;
    const TZrChar *source;
    SZrAstNode *script;

    if (cs == ZR_NULL || prototype == ZR_NULL || prototype->type != ZR_OBJECT_PROTOTYPE_TYPE_UNION ||
        prototype->name == ZR_NULL || compiler_union_find_registered_import(cs, prototype->name) != ZR_NULL) {
        return ZR_TRUE;
    }
    text = union_import_text_of_prototype(cs, prototype);
    source = text != ZR_NULL ? ZrCore_String_GetNativeString(text) : ZR_NULL;
    if (source == ZR_NULL) {
        return ZR_TRUE;
    }
    script = ZrParser_Parse(cs->state, source, strlen(source), prototype->importModuleName);
    if (union_import_script_declaration(script) == ZR_NULL) {
        if (script != ZR_NULL) {
            ZrParser_Ast_Free(cs->state, script);
        }
        return ZR_FALSE;
    }
    union_import_mark_declaration_resolved(&union_import_script_declaration(script)->data.unionDeclaration);
    ZrCore_Array_Push(cs->state, &cs->importedUnionScripts, &script);
    return ZR_TRUE;
}

void compiler_union_free_imported_declarations(SZrCompilerState *cs) {
    if (cs == ZR_NULL || !cs->importedUnionScripts.isValid || cs->importedUnionScripts.head == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0U; index < cs->importedUnionScripts.length; index++) {
        SZrAstNode **script = (SZrAstNode **)ZrCore_Array_Get(&cs->importedUnionScripts, index);

        if (script != ZR_NULL && *script != ZR_NULL) {
            ZrParser_Ast_Free(cs->state, *script);
        }
    }
    ZrCore_Array_Free(cs->state, &cs->importedUnionScripts);
}
