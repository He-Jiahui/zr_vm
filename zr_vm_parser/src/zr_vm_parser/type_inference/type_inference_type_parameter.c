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
    TZrSize length = 0u;

    for (TZrSize index = 0u; index <= constraintNames->length; index++) {
        SZrString *part = index == 0u ? parameterName
                                      : *(SZrString **)ZrCore_Array_Get((SZrArray *)constraintNames, index - 1u);
        const TZrInt32 written = snprintf(buffer + length, sizeof(buffer) - length, "%s%s",
                                          index == 0u ? "" : (index == 1u ? ": " : ", "),
                                          ZrCore_String_GetNativeString(part));

        if (written < 0 || (TZrSize)written >= sizeof(buffer) - length) {
            return ZR_NULL;
        }
        length += (TZrSize)written;
    }
    return ZrCore_String_Create(cs->state, buffer, length);
}

static SZrTypePrototypeInfo *type_parameter_find_prototype(SZrCompilerState *cs, SZrString *name) {
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *info = (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);

        if (info->isTypeParameter && ZrCore_String_Equal(info->name, name)) {
            return info;
        }
    }
    return ZR_NULL;
}

/* A constraint such as I<T> looks up T again, so the type is registered before its constraints are resolved. Until
 * then, and when no constraint names a class or an interface, it has no base types. */
static void type_parameter_register_prototype(SZrCompilerState *cs, SZrString *name, const SZrArray *constraintNames) {
    SZrTypePrototypeInfo created;

    memset(&created, 0, sizeof(created));
    created.name = name;
    created.type = ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE;
    created.accessModifier = ZR_ACCESS_PRIVATE;
    created.isTypeParameter = ZR_TRUE;
    ZrCore_Value_ResetAsNull(&created.decoratorMetadataValue);
    ZrCore_Array_Init(cs->state, &created.inherits, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(cs->state, &created.implements, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(cs->state, &created.genericParameters, sizeof(SZrTypeGenericParameterInfo),
                      ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &created.decorators, sizeof(SZrTypeDecoratorInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &created.members, sizeof(SZrTypeMemberInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &created);

    for (TZrSize index = 0u; index < constraintNames->length; index++) {
        SZrString *constraintName = *(SZrString **)ZrCore_Array_Get((SZrArray *)constraintNames, index);
        const SZrTypePrototypeInfo *constraint = find_compiler_type_prototype_inference(cs, constraintName);
        const EZrObjectPrototypeType type =
                constraint != ZR_NULL ? constraint->type : ZR_OBJECT_PROTOTYPE_TYPE_INVALID;
        SZrTypePrototypeInfo *info = type_parameter_find_prototype(cs, name);

        if (type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
            info->type = ZR_OBJECT_PROTOTYPE_TYPE_CLASS;
            info->extendsTypeName = constraintName;
            ZrCore_Array_Push(cs->state, &info->inherits, &constraintName);
        } else if (type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
            ZrCore_Array_Push(cs->state, &info->implements, &constraintName);
        }
    }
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
    SZrTypePrototypeInfo *info = ZR_NULL;
    SZrArray constraintNames;
    SZrString *name;

    if (parameterNode == ZR_NULL || parameterNode->data.parameter.genericTypeConstraints == ZR_NULL ||
        parameterNode->data.parameter.genericTypeConstraints->count == 0u ||
        !type_parameter_constraint_names(cs, parameterNode, &constraintNames)) {
        return ZR_NULL;
    }
    name = constraintNames.length > 0u ? type_parameter_prototype_name(cs, typeName, &constraintNames) : ZR_NULL;
    if (name != ZR_NULL) {
        info = type_parameter_find_prototype(cs, name);
        if (info == ZR_NULL) {
            type_parameter_register_prototype(cs, name, &constraintNames);
            info = type_parameter_find_prototype(cs, name);
        }
        if (info != ZR_NULL && info->inherits.length + info->implements.length == 0u) {
            info = ZR_NULL;
        }
    }
    ZrCore_Array_Free(cs->state, &constraintNames);
    return info;
}
