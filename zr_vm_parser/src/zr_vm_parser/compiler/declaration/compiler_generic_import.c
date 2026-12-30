#include "compiler/declaration/compiler_generic_import.h"

#include "compiler/compiler_internal.h"
#include "compiler/compiler_type_prototype_lookup.h"

#define GENERIC_IMPORT_NAME "name"
#define GENERIC_IMPORT_KIND "kind"
#define GENERIC_IMPORT_VARIANCE "variance"
#define GENERIC_IMPORT_REQUIRES "requires"
#define GENERIC_IMPORT_OWNERSHIP "ownership"
#define GENERIC_IMPORT_CONSTRAINTS "constraints"

enum {
    GENERIC_IMPORT_REQUIRES_CLASS = 1,
    GENERIC_IMPORT_REQUIRES_STRUCT = 2,
    GENERIC_IMPORT_REQUIRES_NEW = 4,
    GENERIC_IMPORT_REQUIRES_OWNER = 8
};

/* A generic union does not have the flag. */
static TZrBool generic_import_is_definition(const SZrTypePrototypeInfo *info) {
    return (TZrBool)((info->modifierFlags & ZR_TYPE_MODIFIER_FLAG_OPEN_GENERIC) != 0u ||
                     info->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION);
}

static TZrBool generic_import_set_object(SZrCompilerState *cs, SZrObject *object, const TZrChar *fieldName,
                                         SZrObject *child, EZrValueType type) {
    SZrTypeValue value;

    ZrCore_Value_InitAsRawObject(cs->state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(child));
    value.type = type;
    return extern_compiler_set_object_field(cs, object, fieldName, &value);
}

static TZrBool generic_import_write_constraints(SZrCompilerState *cs, SZrObject *object,
                                                const SZrTypeGenericParameterInfo *parameter) {
    ZrExternCompilerTempRoot root = {0};
    SZrObject *names;
    TZrBool success;

    if (parameter->constraintTypeNames.length == 0u) {
        return ZR_TRUE;
    }
    if (!extern_compiler_temp_root_begin(cs, &root)) {
        return ZR_FALSE;
    }
    names = extern_compiler_new_array_constant(cs);
    success = (TZrBool)(names != ZR_NULL && extern_compiler_temp_root_set_object(&root, names, ZR_VALUE_TYPE_ARRAY) &&
                        generic_import_set_object(cs, object, GENERIC_IMPORT_CONSTRAINTS, names, ZR_VALUE_TYPE_ARRAY));
    for (TZrSize index = 0u; success && index < parameter->constraintTypeNames.length; index++) {
        SZrString **name =
                (SZrString **)ZrCore_Array_Get((SZrArray *)&parameter->constraintTypeNames, index);

        if (name != ZR_NULL && *name != ZR_NULL) {
            SZrTypeValue value;

            ZrCore_Value_InitAsRawObject(cs->state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(*name));
            value.type = ZR_VALUE_TYPE_STRING;
            success = extern_compiler_push_array_value(cs, names, &value);
        }
    }
    extern_compiler_temp_root_end(&root);
    return success;
}

static TZrBool generic_import_write_parameter(SZrCompilerState *cs, SZrObject *parameters,
                                              const SZrTypeGenericParameterInfo *parameter) {
    ZrExternCompilerTempRoot root = {0};
    TZrInt64 requirements = 0;
    SZrObject *object;
    TZrBool success;

    if (parameter == ZR_NULL || parameter->name == ZR_NULL || !extern_compiler_temp_root_begin(cs, &root)) {
        return ZR_FALSE;
    }
    requirements |= parameter->requiresClass ? GENERIC_IMPORT_REQUIRES_CLASS : 0;
    requirements |= parameter->requiresStruct ? GENERIC_IMPORT_REQUIRES_STRUCT : 0;
    requirements |= parameter->requiresNew ? GENERIC_IMPORT_REQUIRES_NEW : 0;
    requirements |= parameter->requiresOwner ? GENERIC_IMPORT_REQUIRES_OWNER : 0;
    object = extern_compiler_new_object_constant(cs);
    success = (TZrBool)(
            object != ZR_NULL && extern_compiler_temp_root_set_object(&root, object, ZR_VALUE_TYPE_OBJECT) &&
            extern_compiler_descriptor_set_string_object_field(cs, object, GENERIC_IMPORT_NAME, parameter->name) &&
            extern_compiler_descriptor_set_int_field(cs, object, GENERIC_IMPORT_KIND, parameter->genericKind) &&
            extern_compiler_descriptor_set_int_field(cs, object, GENERIC_IMPORT_VARIANCE, parameter->variance) &&
            extern_compiler_descriptor_set_int_field(cs, object, GENERIC_IMPORT_REQUIRES, requirements) &&
            extern_compiler_descriptor_set_int_field(cs, object, GENERIC_IMPORT_OWNERSHIP,
                                                     parameter->requiredOwnershipQualifier) &&
            generic_import_write_constraints(cs, object, parameter));
    if (success) {
        SZrTypeValue value;

        ZrCore_Value_InitAsRawObject(cs->state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
        value.type = ZR_VALUE_TYPE_OBJECT;
        success = extern_compiler_push_array_value(cs, parameters, &value);
    }
    extern_compiler_temp_root_end(&root);
    return success;
}

static TZrBool generic_import_write_parameters(SZrCompilerState *cs, SZrObject *metadata,
                                               const SZrArray *genericParameters) {
    ZrExternCompilerTempRoot root = {0};
    SZrObject *parameters;
    TZrBool success;

    if (!extern_compiler_temp_root_begin(cs, &root)) {
        return ZR_FALSE;
    }
    parameters = extern_compiler_new_array_constant(cs);
    success = (TZrBool)(parameters != ZR_NULL &&
                        extern_compiler_temp_root_set_object(&root, parameters, ZR_VALUE_TYPE_ARRAY) &&
                        generic_import_set_object(cs, metadata, ZR_TYPE_METADATA_GENERIC_PARAMETERS_FIELD, parameters,
                                                  ZR_VALUE_TYPE_ARRAY));
    for (TZrSize index = 0u; success && index < genericParameters->length; index++) {
        success = generic_import_write_parameter(
                cs, parameters,
                (const SZrTypeGenericParameterInfo *)ZrCore_Array_Get((SZrArray *)genericParameters, index));
    }
    extern_compiler_temp_root_end(&root);
    return success;
}

/* Adds the metadata object to the constants, with the type parameters when genericParameters is given. */
static TZrBool generic_import_export_metadata(SZrCompilerState *cs, const SZrArray *genericParameters,
                                              SZrTypeValue value, TZrBool *hasMetadata, TZrUInt32 *constantIndex) {
    ZrExternCompilerTempRoot root = {0};
    TZrBool success = ZR_FALSE;

    *constantIndex = 0u;
    if (genericParameters == ZR_NULL ||
        (*hasMetadata && (value.type != ZR_VALUE_TYPE_OBJECT || value.value.object == ZR_NULL))) {
        if (*hasMetadata) {
            *constantIndex = add_constant(cs, &value);
        }
        return ZR_TRUE;
    }

    if (!extern_compiler_temp_root_begin(cs, &root)) {
        return ZR_FALSE;
    }
    if (!*hasMetadata) {
        SZrObject *metadata = extern_compiler_new_object_constant(cs);

        if (metadata == ZR_NULL) {
            extern_compiler_temp_root_end(&root);
            return ZR_FALSE;
        }
        ZrCore_Value_InitAsRawObject(cs->state, &value, ZR_CAST_RAW_OBJECT_AS_SUPER(metadata));
        value.type = ZR_VALUE_TYPE_OBJECT;
    }
    if (extern_compiler_temp_root_set_value(&root, &value) &&
        generic_import_write_parameters(cs, ZR_CAST_OBJECT(cs->state, value.value.object), genericParameters)) {
        *constantIndex = add_constant(cs, &value);
        *hasMetadata = ZR_TRUE;
        success = ZR_TRUE;
    }
    extern_compiler_temp_root_end(&root);
    return success;
}

TZrBool compiler_type_export_metadata(SZrCompilerState *cs, const SZrTypePrototypeInfo *info, TZrBool *hasMetadata,
                                      TZrUInt32 *constantIndex) {
    const TZrBool isExported = (TZrBool)(!info->isImportedNative && info->accessModifier == ZR_ACCESS_PUBLIC &&
                                         info->genericParameters.length != 0u && generic_import_is_definition(info));

    *hasMetadata = info->hasDecoratorMetadata;
    return generic_import_export_metadata(cs, isExported ? &info->genericParameters : ZR_NULL,
                                          info->decoratorMetadataValue, hasMetadata, constantIndex);
}

TZrBool compiler_member_export_metadata(SZrCompilerState *cs, const SZrTypePrototypeInfo *info,
                                        const SZrTypeMemberInfo *member, TZrBool *hasMetadata,
                                        TZrUInt32 *constantIndex) {
    const TZrBool isExported = (TZrBool)(!info->isImportedNative && info->accessModifier == ZR_ACCESS_PUBLIC &&
                                         (member->accessModifier != ZR_ACCESS_PRIVATE ||
                                          info->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) &&
                                         member->genericParameters.length != 0u);

    *hasMetadata = member->hasDecoratorMetadata;
    return generic_import_export_metadata(cs, isExported ? &member->genericParameters : ZR_NULL,
                                          member->decoratorMetadataValue, hasMetadata, constantIndex);
}

static const SZrTypeValue *generic_import_field(SZrCompilerState *cs, SZrObject *object, const TZrChar *fieldName) {
    SZrString *name = ZrCore_String_CreateFromNative(cs->state, (TZrNativeString)fieldName);
    SZrTypeValue key;

    if (name == ZR_NULL) {
        return ZR_NULL;
    }
    ZrCore_Value_InitAsRawObject(cs->state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    key.type = ZR_VALUE_TYPE_STRING;
    return ZrCore_Object_GetValue(cs->state, object, &key);
}

static SZrObject *generic_import_object(SZrCompilerState *cs, const SZrTypeValue *value, EZrValueType type) {
    return value != ZR_NULL && value->type == type && value->value.object != ZR_NULL
                   ? ZR_CAST_OBJECT(cs->state, value->value.object)
                   : ZR_NULL;
}

static SZrString *generic_import_string(SZrCompilerState *cs, const SZrTypeValue *value) {
    return value != ZR_NULL && value->type == ZR_VALUE_TYPE_STRING && value->value.object != ZR_NULL
                   ? ZR_CAST_STRING(cs->state, value->value.object)
                   : ZR_NULL;
}

static TZrInt64 generic_import_int(SZrCompilerState *cs, SZrObject *object, const TZrChar *fieldName) {
    const SZrTypeValue *value = generic_import_field(cs, object, fieldName);

    return value != ZR_NULL && ZR_VALUE_IS_TYPE_SIGNED_INT(value->type) ? value->value.nativeObject.nativeInt64 : 0;
}

static const SZrTypeValue *generic_import_element(SZrCompilerState *cs, SZrObject *array, TZrSize index) {
    SZrTypeValue key;

    ZrCore_Value_InitAsInt(cs->state, &key, (TZrInt64)index);
    return ZrCore_Object_GetValue(cs->state, array, &key);
}

/* Reads the type parameters from a metadata object into an empty list. */
static TZrBool generic_import_read_parameters(SZrCompilerState *cs, const SZrTypeValue *metadataValue,
                                              SZrArray *genericParameters) {
    SZrObject *metadata = generic_import_object(cs, metadataValue, ZR_VALUE_TYPE_OBJECT);
    SZrObject *parameters =
            metadata != ZR_NULL
                    ? generic_import_object(
                              cs, generic_import_field(cs, metadata, ZR_TYPE_METADATA_GENERIC_PARAMETERS_FIELD),
                              ZR_VALUE_TYPE_ARRAY)
                    : ZR_NULL;
    SZrObject *object;

    if (parameters == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!genericParameters->isValid) {
        ZrCore_Array_Init(cs->state, genericParameters, sizeof(SZrTypeGenericParameterInfo),
                          ZR_PARSER_INITIAL_CAPACITY_TINY);
    }
    for (TZrSize index = 0u; (object = generic_import_object(cs, generic_import_element(cs, parameters, index),
                                                             ZR_VALUE_TYPE_OBJECT)) != ZR_NULL;
         index++) {
        const TZrInt64 requirements = generic_import_int(cs, object, GENERIC_IMPORT_REQUIRES);
        SZrObject *constraints = generic_import_object(
                cs, generic_import_field(cs, object, GENERIC_IMPORT_CONSTRAINTS), ZR_VALUE_TYPE_ARRAY);
        SZrTypeGenericParameterInfo parameter;
        SZrString *constraint;

        memset(&parameter, 0, sizeof(parameter));
        parameter.name = generic_import_string(cs, generic_import_field(cs, object, GENERIC_IMPORT_NAME));
        if (parameter.name == ZR_NULL) {
            return ZR_FALSE;
        }
        parameter.genericKind = (EZrGenericParameterKind)generic_import_int(cs, object, GENERIC_IMPORT_KIND);
        parameter.variance = (EZrGenericVariance)generic_import_int(cs, object, GENERIC_IMPORT_VARIANCE);
        parameter.requiresClass = (TZrBool)((requirements & GENERIC_IMPORT_REQUIRES_CLASS) != 0);
        parameter.requiresStruct = (TZrBool)((requirements & GENERIC_IMPORT_REQUIRES_STRUCT) != 0);
        parameter.requiresNew = (TZrBool)((requirements & GENERIC_IMPORT_REQUIRES_NEW) != 0);
        parameter.requiresOwner = (TZrBool)((requirements & GENERIC_IMPORT_REQUIRES_OWNER) != 0);
        parameter.requiredOwnershipQualifier =
                (EZrOwnershipQualifier)generic_import_int(cs, object, GENERIC_IMPORT_OWNERSHIP);
        ZrCore_Array_Init(cs->state, &parameter.constraintTypeNames, sizeof(SZrString *),
                          ZR_PARSER_INITIAL_CAPACITY_TINY);
        for (TZrSize row = 0u; constraints != ZR_NULL &&
                               (constraint = generic_import_string(
                                        cs, generic_import_element(cs, constraints, row))) != ZR_NULL;
             row++) {
            ZrCore_Array_Push(cs->state, &parameter.constraintTypeNames, &constraint);
        }
        ZrCore_Array_Push(cs->state, genericParameters, &parameter);
    }
    return ZR_TRUE;
}

TZrBool compiler_generic_import_parameters(SZrCompilerState *cs, SZrTypePrototypeInfo *info) {
    if (!generic_import_is_definition(info) || !info->hasDecoratorMetadata ||
        info->genericParameters.length != 0u) {
        return ZR_TRUE;
    }
    return generic_import_read_parameters(cs, &info->decoratorMetadataValue, &info->genericParameters);
}

TZrBool compiler_generic_import_member_parameters(SZrCompilerState *cs, SZrTypeMemberInfo *member) {
    if (!member->hasDecoratorMetadata || member->genericParameters.length != 0u) {
        return ZR_TRUE;
    }
    return generic_import_read_parameters(cs, &member->decoratorMetadataValue, &member->genericParameters);
}

TZrBool compiler_generic_import_builds_instance(SZrCompilerState *cs, SZrString *moduleName, SZrString *typeName) {
    const TZrChar *text = typeName != ZR_NULL ? ZrCore_String_GetNativeString(typeName) : ZR_NULL;
    const TZrChar *arguments = text != ZR_NULL ? strchr(text, '<') : ZR_NULL;
    TZrSize length = arguments != ZR_NULL ? (TZrSize)(arguments - text) : 0u;

    if (length == 0u || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *info =
                (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
        const TZrChar *name = info != ZR_NULL && info->name != ZR_NULL && info->genericParameters.length != 0u &&
                                              info->importModuleName != ZR_NULL &&
                                              ZrCore_String_Equal(info->importModuleName, moduleName)
                                      ? ZrCore_String_GetNativeString(info->name)
                                      : ZR_NULL;
        /* A class whose name another module already uses is registered as module.Box. */
        const TZrSize nameLength = name != ZR_NULL ? strlen(name) : 0u;

        if (nameLength >= length && strncmp(name + nameLength - length, text, length) == 0 &&
            (nameLength == length || name[nameLength - length - 1u] == '.')) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}
