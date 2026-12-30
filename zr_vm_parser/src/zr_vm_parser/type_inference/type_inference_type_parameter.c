#include "type_inference/type_inference_internal.h"

#include "compiler/compiler_internal.h"
#include "compiler/compiler_type_declaration.h"

/* The type constraints of a parameter, such as Animal and I in "where T: Animal, I". */
static TZrBool type_parameter_constraint_names(SZrCompilerState *cs, SZrAstNode *parameterNode, SZrArray *outNames) {
    SZrAstNodeArray parameters;
    SZrGenericDeclaration declaration;
    SZrArray infos;
    SZrTypeGenericParameterInfo *info;

    memset(&parameters, 0, sizeof(parameters));
    parameters.nodes = &parameterNode;
    parameters.count = 1u;
    parameters.capacity = 1u;
    declaration.params = &parameters;
    ZrCore_Array_Construct(&infos);
    compiler_collect_generic_parameter_info(cs, &infos, &declaration);
    if (infos.length == 0u) {
        return ZR_FALSE;
    }
    info = (SZrTypeGenericParameterInfo *)ZrCore_Array_Get(&infos, 0u);
    *outNames = info->constraintTypeNames;
    ZrCore_Array_Free(cs->state, &infos);
    return ZR_TRUE;
}

/* "T: Animal, I". The colon keeps it apart from the names of declared types. */
static SZrString *type_parameter_prototype_name(SZrCompilerState *cs, SZrString *parameterName,
                                                const SZrArray *constraintNames) {
    TZrChar buffer[ZR_PARSER_TEXT_BUFFER_LENGTH];
    TZrInt32 written = snprintf(buffer, sizeof(buffer), "%s:", ZrCore_String_GetNativeString(parameterName));
    TZrSize length = 0u;

    for (TZrSize index = 0u; written >= 0 && (TZrSize)written < sizeof(buffer) - length; index++) {
        length += (TZrSize)written;
        if (index == constraintNames->length) {
            return ZrCore_String_Create(cs->state, buffer, length);
        }
        written = snprintf(buffer + length, sizeof(buffer) - length, "%s %s", index == 0u ? "" : ",",
                           ZrCore_String_GetNativeString(
                                   *(SZrString **)ZrCore_Array_Get((SZrArray *)constraintNames, index)));
    }
    return ZR_NULL;
}

static SZrTypePrototypeInfo *type_parameter_find_prototype(SZrCompilerState *cs, const SZrAstNode *parameterNode) {
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *info = (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);

        if (info->typeParameterNode == parameterNode) {
            return info;
        }
    }
    return ZR_NULL;
}

static void type_parameter_register_prototype(SZrCompilerState *cs, SZrAstNode *parameterNode) {
    SZrTypePrototypeInfo info;
    SZrArray noConstraints;

    ZrCore_Array_Construct(&noConstraints);
    memset(&info, 0, sizeof(info));
    info.name = type_parameter_prototype_name(cs, parameterNode->data.parameter.name->name, &noConstraints);
    if (info.name == ZR_NULL) {
        return;
    }
    info.typeParameterNode = parameterNode;
    info.type = ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE;
    info.accessModifier = ZR_ACCESS_PRIVATE;
    ZrCore_Value_ResetAsNull(&info.decoratorMetadataValue);
    ZrCore_Array_Init(cs->state, &info.inherits, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(cs->state, &info.implements, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(cs->state, &info.genericParameters, sizeof(SZrTypeGenericParameterInfo),
                      ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &info.decorators, sizeof(SZrTypeDecoratorInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &info.members, sizeof(SZrTypeMemberInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &info);
}

/* Functions are announced before "let lib = import(...)" has been compiled. Looking up lib.Animal is an error then. */
static TZrBool type_parameter_constraint_is_readable(SZrCompilerState *cs, SZrString *constraintName) {
    const TZrNativeString text = ZrCore_String_GetNativeString(constraintName);
    const TZrSize rootLength = strcspn(text, ".<");
    SZrInferredType type;
    TZrBool known;

    if (text[rootLength] != '.' || (rootLength == 2u && memcmp(text, "zr", 2u) == 0)) {
        return ZR_TRUE;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    known = (TZrBool)(cs->typeEnv != ZR_NULL &&
                      ZrParser_TypeEnvironment_LookupVariable(
                              cs->state, cs->typeEnv, ZrCore_String_Create(cs->state, text, rootLength), &type));
    ZrParser_InferredType_Free(cs->state, &type);
    return known;
}

static void type_parameter_resolve_constraints(SZrCompilerState *cs, SZrAstNode *parameterNode) {
    SZrArray constraintNames;
    SZrString *name;

    if (!type_parameter_constraint_names(cs, parameterNode, &constraintNames)) {
        return;
    }
    name = type_parameter_prototype_name(cs, parameterNode->data.parameter.name->name, &constraintNames);
    for (TZrSize index = 0u; name != ZR_NULL && index < constraintNames.length; index++) {
        SZrString *constraintName = *(SZrString **)ZrCore_Array_Get(&constraintNames, index);
        const SZrTypePrototypeInfo *constraint =
                type_parameter_constraint_is_readable(cs, constraintName)
                        ? find_compiler_type_prototype_inference(cs, constraintName)
                        : ZR_NULL;
        const EZrObjectPrototypeType type =
                constraint != ZR_NULL ? constraint->type : ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
        /* The lookup can move the list of types. */
        SZrTypePrototypeInfo *info = type_parameter_find_prototype(cs, parameterNode);

        info->name = name;
        if (type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
            info->type = ZR_OBJECT_PROTOTYPE_TYPE_CLASS;
            info->extendsTypeName = constraintName;
        } else if (type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
            ZrCore_Array_Push(cs->state, &info->implements, &constraintName);
        } else {
            continue;
        }
        ZrCore_Array_Push(cs->state, &info->inherits, &constraintName);
    }
    ZrCore_Array_Free(cs->state, &constraintNames);
}

TZrBool type_inference_type_parameter_members_are_known(SZrCompilerState *cs, SZrString *typeName) {
    SZrAstNode *parameterNode = type_inference_generic_parameter_node(cs, typeName);
    TZrBool known = (TZrBool)(parameterNode != ZR_NULL);
    SZrArray constraintNames;

    if (!known || !type_parameter_constraint_names(cs, parameterNode, &constraintNames)) {
        return known;
    }
    for (TZrSize index = 0u; known && index < constraintNames.length; index++) {
        known = (TZrBool)(find_type_declaration(
                                  cs, *(SZrString **)ZrCore_Array_Get(&constraintNames, index)) != ZR_NULL);
    }
    ZrCore_Array_Free(cs->state, &constraintNames);
    return known;
}

SZrTypePrototypeInfo *type_inference_type_parameter_prototype(SZrCompilerState *cs, SZrString *typeName) {
    SZrAstNode *parameterNode = type_inference_generic_parameter_node(cs, typeName);
    const SZrAstNodeArray *constraints =
            parameterNode != ZR_NULL ? parameterNode->data.parameter.genericTypeConstraints : ZR_NULL;
    SZrTypePrototypeInfo *info;

    if (constraints == ZR_NULL || constraints->count == 0u) {
        return ZR_NULL;
    }
    info = type_parameter_find_prototype(cs, parameterNode);
    if (info == ZR_NULL) {
        type_parameter_register_prototype(cs, parameterNode);
        info = type_parameter_find_prototype(cs, parameterNode);
    }
    /* T is looked up again while the constraint I<T> is resolved. */
    if (info == ZR_NULL || info->isDeclarationShell) {
        return ZR_NULL;
    }
    /* A constraint can name a type whose declaration has not been read yet, so this may take several attempts. */
    if (info->inherits.length < constraints->count) {
        info->inherits.length = 0u;
        info->implements.length = 0u;
        info->isDeclarationShell = ZR_TRUE;
        type_parameter_resolve_constraints(cs, parameterNode);
        info = type_parameter_find_prototype(cs, parameterNode);
        info->isDeclarationShell = ZR_FALSE;
    }
    return info->inherits.length > 0u ? info : ZR_NULL;
}
