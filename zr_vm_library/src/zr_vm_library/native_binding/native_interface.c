//
// JSON interface descriptions built from native descriptors.
//

#include "zr_vm_library/native_interface.h"
#include "zr_vm_library/file.h"
#include "zr_vm_common/zr_meta_conf.h"

#include "cJSON/cJSON.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define ZR_NATIVE_INTERFACE_OWNER "zr_vm:native"
#define ZR_NATIVE_INTERFACE_UNKNOWN_TYPE "any"
#define ZR_NATIVE_INTERFACE_TEMPORARY_ATTEMPTS 128U
#define ZR_NATIVE_INTERFACE_REPLACE_ATTEMPTS 20U
#define ZR_NATIVE_INTERFACE_REPLACE_DELAY_MS 10U

/* Every helper returns false on allocation failure or invalid input. The caller then drops the whole document. */
static TZrBool native_interface_add_text(cJSON *object, const TZrChar *key, const TZrChar *text) {
    return cJSON_AddStringToObject(object, key, text) != ZR_NULL;
}

static TZrBool native_interface_add_optional_text(cJSON *object, const TZrChar *key, const TZrChar *text) {
    return text == ZR_NULL || text[0] == '\0' || native_interface_add_text(object, key, text);
}

static TZrBool native_interface_add_flag(cJSON *object, const TZrChar *key, TZrBool value) {
    return !value || cJSON_AddTrueToObject(object, key) != ZR_NULL;
}

static TZrBool native_interface_add_type(cJSON *object, const TZrChar *key, const TZrChar *typeName) {
    cJSON *type = cJSON_AddObjectToObject(object, key);

    return type != ZR_NULL &&
           native_interface_add_text(type,
                                     "type_name",
                                     typeName != ZR_NULL && typeName[0] != '\0' ? typeName
                                                                                : ZR_NATIVE_INTERFACE_UNKNOWN_TYPE);
}

static cJSON *native_interface_add_row(cJSON *array) {
    cJSON *row = array != ZR_NULL ? cJSON_CreateObject() : ZR_NULL;

    if (row != ZR_NULL && !cJSON_AddItemToArray(array, row)) {
        cJSON_Delete(row);
        return ZR_NULL;
    }
    return row;
}

static cJSON *native_interface_add_named_row(cJSON *array, const TZrChar *name) {
    cJSON *row = name != ZR_NULL && name[0] != '\0' ? native_interface_add_row(array) : ZR_NULL;

    return row != ZR_NULL && native_interface_add_text(row, "name", name) ? row : ZR_NULL;
}

static TZrBool native_interface_add_strings(cJSON *object,
                                            const TZrChar *key,
                                            const TZrChar *const *values,
                                            TZrSize count) {
    cJSON *array;

    if (count == 0U) {
        return ZR_TRUE;
    }
    array = values != ZR_NULL ? cJSON_AddArrayToObject(object, key) : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < count; index++) {
        cJSON *value = values[index] != ZR_NULL ? cJSON_CreateString(values[index]) : ZR_NULL;
        if (value == ZR_NULL || !cJSON_AddItemToArray(array, value)) {
            cJSON_Delete(value);
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static TZrBool native_interface_add_parameters(cJSON *callable,
                                               const ZrLibParameterDescriptor *parameters,
                                               TZrSize count) {
    static const TZrChar *const passingModes[] = {ZR_NULL, "in", "out", "ref"};
    cJSON *array = cJSON_AddArrayToObject(callable, "parameters");

    if (array == ZR_NULL || (count != 0U && parameters == ZR_NULL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < count; index++) {
        const ZrLibParameterDescriptor *parameter = &parameters[index];
        cJSON *row = native_interface_add_named_row(array, parameter->name);

        if (row == ZR_NULL || (TZrUInt32)parameter->passingMode > ZR_LIB_PARAMETER_PASSING_MODE_REF ||
            !native_interface_add_type(row, "type_ref", parameter->typeName) ||
            !native_interface_add_optional_text(row, "passing_mode", passingModes[parameter->passingMode]) ||
            !native_interface_add_optional_text(row, "documentation", parameter->documentation)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool native_interface_add_generics(cJSON *object,
                                             const ZrLibGenericParameterDescriptor *parameters,
                                             TZrSize count) {
    cJSON *array;

    if (count == 0U) {
        return ZR_TRUE;
    }
    array = parameters != ZR_NULL ? cJSON_AddArrayToObject(object, "generic_parameters") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < count; index++) {
        const ZrLibGenericParameterDescriptor *parameter = &parameters[index];
        cJSON *row = native_interface_add_named_row(array, parameter->name);

        if (row == ZR_NULL ||
            !native_interface_add_strings(
                    row, "constraints", parameter->constraintTypeNames, parameter->constraintTypeCount) ||
            !native_interface_add_optional_text(row, "documentation", parameter->documentation)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

/* A callable can declare an arity without parameter rows. The counts keep that distinct from "no arguments". */
static TZrBool native_interface_add_callable(cJSON *row,
                                             TZrUInt16 minArgumentCount,
                                             TZrUInt16 maxArgumentCount,
                                             const TZrChar *returnTypeName,
                                             const TZrChar *documentation,
                                             const ZrLibParameterDescriptor *parameters,
                                             TZrSize parameterCount,
                                             const ZrLibGenericParameterDescriptor *genericParameters,
                                             TZrSize genericParameterCount) {
    return row != ZR_NULL && cJSON_AddNumberToObject(row, "min_argument_count", minArgumentCount) != ZR_NULL &&
           cJSON_AddNumberToObject(row, "max_argument_count", maxArgumentCount) != ZR_NULL &&
           native_interface_add_parameters(row, parameters, parameterCount) &&
           native_interface_add_type(row, "return_type", returnTypeName) &&
           native_interface_add_generics(row, genericParameters, genericParameterCount) &&
           native_interface_add_optional_text(row, "documentation", documentation);
}

/* JSON numbers lose integers beyond 2^53 and cannot hold NaN or infinity. Integers and such floats are strings. */
static TZrBool native_interface_add_value(cJSON *row,
                                          EZrLibConstantKind kind,
                                          TZrInt64 intValue,
                                          TZrFloat64 floatValue,
                                          const TZrChar *stringValue,
                                          TZrBool boolValue) {
    static const TZrChar *const kinds[] = {"null", "bool", "int", "float", "string", "array"};
    TZrChar number[32];

    if ((TZrUInt32)kind > ZR_LIB_CONSTANT_KIND_ARRAY || !native_interface_add_text(row, "value_kind", kinds[kind])) {
        return ZR_FALSE;
    }
    switch (kind) {
        case ZR_LIB_CONSTANT_KIND_BOOL:
            return cJSON_AddBoolToObject(row, "value", boolValue != ZR_FALSE) != ZR_NULL;
        case ZR_LIB_CONSTANT_KIND_INT:
            snprintf(number, sizeof(number), "%lld", (long long)intValue);
            return native_interface_add_text(row, "value", number);
        case ZR_LIB_CONSTANT_KIND_FLOAT:
            if (isfinite(floatValue)) {
                return cJSON_AddNumberToObject(row, "value", floatValue) != ZR_NULL;
            }
            return native_interface_add_text(
                    row, "value", isnan(floatValue) ? "nan" : floatValue > 0 ? "inf" : "-inf");
        case ZR_LIB_CONSTANT_KIND_STRING:
            return stringValue == ZR_NULL || native_interface_add_text(row, "value", stringValue);
        default:
            return ZR_TRUE;
    }
}

static TZrBool native_interface_add_fields(cJSON *type, const ZrLibTypeDescriptor *descriptor) {
    cJSON *array = cJSON_AddArrayToObject(type, "fields");

    if (array == ZR_NULL || (descriptor->fieldCount != 0U && descriptor->fields == ZR_NULL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < descriptor->fieldCount; index++) {
        const ZrLibFieldDescriptor *field = &descriptor->fields[index];
        cJSON *row = native_interface_add_named_row(array, field->name);

        if (row == ZR_NULL || !native_interface_add_type(row, "type_ref", field->typeName) ||
            !native_interface_add_flag(row, "is_readonly", field->isReadonly) ||
            !native_interface_add_flag(row, "is_runtime_only", field->runtimeOnly) ||
            !native_interface_add_optional_text(row, "documentation", field->documentation)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool native_interface_add_methods(cJSON *type, const ZrLibTypeDescriptor *descriptor) {
    static const TZrChar *const referenceAccess[] = {ZR_NULL, "writable", "readonly"};
    cJSON *array;

    if (descriptor->methodCount == 0U) {
        return ZR_TRUE;
    }
    array = descriptor->methods != ZR_NULL ? cJSON_AddArrayToObject(type, "methods") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < descriptor->methodCount; index++) {
        const ZrLibMethodDescriptor *method = &descriptor->methods[index];
        cJSON *row = native_interface_add_named_row(array, method->name);
        TZrBool isReadonlyReceiver =
                !method->isStatic &&
                (method->dispatchFlags & ZR_LIB_NATIVE_DISPATCH_FLAG_READONLY_RECEIVER) != 0U;

        if ((TZrUInt32)method->propertyReferenceAccess > ZR_LIB_REFERENCE_ACCESS_READONLY ||
            !native_interface_add_callable(row,
                                           method->minArgumentCount,
                                           method->maxArgumentCount,
                                           method->returnTypeName,
                                           method->documentation,
                                           method->parameters,
                                           method->parameterCount,
                                           method->genericParameters,
                                           method->genericParameterCount) ||
            !native_interface_add_flag(row, "is_static", method->isStatic) ||
            !native_interface_add_flag(row, "is_readonly_receiver", isReadonlyReceiver) ||
            !native_interface_add_optional_text(row, "property_name", method->propertyName) ||
            !native_interface_add_optional_text(
                    row, "property_reference_access", referenceAccess[method->propertyReferenceAccess]) ||
            !native_interface_add_flag(row, "property_exports_writable_ref", method->propertyExportsWritableRef)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static TZrBool native_interface_add_meta_methods(cJSON *type, const ZrLibTypeDescriptor *descriptor) {
    cJSON *array;

    if (descriptor->metaMethodCount == 0U) {
        return ZR_TRUE;
    }
    array = descriptor->metaMethods != ZR_NULL ? cJSON_AddArrayToObject(type, "meta_methods") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < descriptor->metaMethodCount; index++) {
        const ZrLibMetaMethodDescriptor *method = &descriptor->metaMethods[index];
        cJSON *row = (TZrUInt32)method->metaType < ZR_META_ENUM_MAX
                             ? native_interface_add_named_row(array, CZrMetaName[method->metaType])
                             : ZR_NULL;

        if (!native_interface_add_callable(row,
                                           method->minArgumentCount,
                                           method->maxArgumentCount,
                                           method->returnTypeName,
                                           method->documentation,
                                           method->parameters,
                                           method->parameterCount,
                                           method->genericParameters,
                                           method->genericParameterCount) ||
            !native_interface_add_flag(row,
                                       "is_readonly_receiver",
                                       (method->dispatchFlags & ZR_LIB_NATIVE_DISPATCH_FLAG_READONLY_RECEIVER) !=
                                               0U)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static TZrBool native_interface_add_enum_members(cJSON *type, const ZrLibTypeDescriptor *descriptor) {
    cJSON *array;

    if (descriptor->enumMemberCount == 0U) {
        return ZR_TRUE;
    }
    array = descriptor->enumMembers != ZR_NULL ? cJSON_AddArrayToObject(type, "enum_members") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < descriptor->enumMemberCount; index++) {
        const ZrLibEnumMemberDescriptor *member = &descriptor->enumMembers[index];
        cJSON *row = native_interface_add_named_row(array, member->name);

        if (row == ZR_NULL ||
            !native_interface_add_value(row,
                                        member->kind,
                                        member->intValue,
                                        member->floatValue,
                                        member->stringValue,
                                        member->boolValue) ||
            !native_interface_add_optional_text(row, "documentation", member->documentation)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static const TZrChar *native_interface_prototype_kind(EZrObjectPrototypeType type) {
    switch (type) {
        case ZR_OBJECT_PROTOTYPE_TYPE_MODULE:
            return "module";
        case ZR_OBJECT_PROTOTYPE_TYPE_CLASS:
            return "class";
        case ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE:
            return "interface";
        case ZR_OBJECT_PROTOTYPE_TYPE_STRUCT:
            return "struct";
        case ZR_OBJECT_PROTOTYPE_TYPE_ENUM:
            return "enum";
        case ZR_OBJECT_PROTOTYPE_TYPE_UNION:
            return "union";
        default:
            return "native";
    }
}

static TZrBool native_interface_add_types(cJSON *module, const ZrLibModuleDescriptor *descriptor) {
    cJSON *array = cJSON_AddArrayToObject(module, "types");

    if (array == ZR_NULL || (descriptor->typeCount != 0U && descriptor->types == ZR_NULL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < descriptor->typeCount; index++) {
        const ZrLibTypeDescriptor *type = &descriptor->types[index];
        cJSON *row = native_interface_add_named_row(array, type->name);

        if (row == ZR_NULL ||
            !native_interface_add_text(row, "prototype_kind", native_interface_prototype_kind(type->prototypeType)) ||
            cJSON_AddBoolToObject(row, "allow_value_construction", type->allowValueConstruction != ZR_FALSE) ==
                    ZR_NULL ||
            cJSON_AddBoolToObject(row, "allow_boxed_construction", type->allowBoxedConstruction != ZR_FALSE) ==
                    ZR_NULL ||
            !native_interface_add_optional_text(row, "documentation", type->documentation) ||
            !native_interface_add_optional_text(row, "extends", type->extendsTypeName) ||
            !native_interface_add_strings(
                    row, "implements", type->implementsTypeNames, type->implementsTypeCount) ||
            !native_interface_add_generics(row, type->genericParameters, type->genericParameterCount) ||
            !native_interface_add_optional_text(row, "constructor_signature", type->constructorSignature) ||
            !native_interface_add_fields(row, type) || !native_interface_add_methods(row, type) ||
            !native_interface_add_meta_methods(row, type) ||
            !native_interface_add_optional_text(row, "enum_value_type", type->enumValueTypeName) ||
            !native_interface_add_enum_members(row, type)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool native_interface_add_functions(cJSON *module, const ZrLibModuleDescriptor *descriptor) {
    cJSON *array = cJSON_AddArrayToObject(module, "functions");

    if (array == ZR_NULL || (descriptor->functionCount != 0U && descriptor->functions == ZR_NULL)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < descriptor->functionCount; index++) {
        const ZrLibFunctionDescriptor *function = &descriptor->functions[index];

        if (!native_interface_add_callable(native_interface_add_named_row(array, function->name),
                                           function->minArgumentCount,
                                           function->maxArgumentCount,
                                           function->returnTypeName,
                                           function->documentation,
                                           function->parameters,
                                           function->parameterCount,
                                           function->genericParameters,
                                           function->genericParameterCount)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool native_interface_add_constants(cJSON *module, const ZrLibModuleDescriptor *descriptor) {
    static const TZrChar *const defaultTypes[] = {"null", "bool", "int", "float", "string", "array"};
    cJSON *array;

    if (descriptor->constantCount == 0U) {
        return ZR_TRUE;
    }
    array = descriptor->constants != ZR_NULL ? cJSON_AddArrayToObject(module, "constants") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < descriptor->constantCount; index++) {
        const ZrLibConstantDescriptor *constant = &descriptor->constants[index];
        cJSON *row = native_interface_add_named_row(array, constant->name);

        if (row == ZR_NULL ||
            !native_interface_add_value(row,
                                        constant->kind,
                                        constant->intValue,
                                        constant->floatValue,
                                        constant->stringValue,
                                        constant->boolValue) ||
            !native_interface_add_type(row,
                                       "type_ref",
                                       constant->typeName != ZR_NULL ? constant->typeName
                                                                     : defaultTypes[constant->kind]) ||
            !native_interface_add_optional_text(row, "documentation", constant->documentation)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static TZrBool native_interface_add_links(cJSON *module, const ZrLibModuleDescriptor *descriptor) {
    cJSON *array;

    if (descriptor->moduleLinkCount == 0U) {
        return ZR_TRUE;
    }
    array = descriptor->moduleLinks != ZR_NULL ? cJSON_AddArrayToObject(module, "module_links") : ZR_NULL;
    for (TZrSize index = 0U; array != ZR_NULL && index < descriptor->moduleLinkCount; index++) {
        const ZrLibModuleLinkDescriptor *link = &descriptor->moduleLinks[index];
        cJSON *row = native_interface_add_named_row(array, link->name);

        if (row == ZR_NULL || link->moduleName == ZR_NULL ||
            !native_interface_add_text(row, "module_name", link->moduleName) ||
            !native_interface_add_optional_text(row, "documentation", link->documentation)) {
            return ZR_FALSE;
        }
    }
    return array != ZR_NULL;
}

static TZrBool native_interface_add_module(cJSON *modules, const ZrLibModuleDescriptor *descriptor) {
    cJSON *row = descriptor != ZR_NULL && descriptor->moduleName != ZR_NULL && descriptor->moduleName[0] != '\0'
                         ? native_interface_add_row(modules)
                         : ZR_NULL;
    cJSON *module = row != ZR_NULL && native_interface_add_text(row, "owning_plugin", ZR_NATIVE_INTERFACE_OWNER)
                            ? cJSON_AddObjectToObject(row, "module")
                            : ZR_NULL;

    return module != ZR_NULL && native_interface_add_text(module, "name", descriptor->moduleName) &&
           native_interface_add_text(
                   module, "version", descriptor->moduleVersion != ZR_NULL ? descriptor->moduleVersion : "") &&
           native_interface_add_optional_text(module, "documentation", descriptor->documentation) &&
           native_interface_add_links(module, descriptor) && native_interface_add_constants(module, descriptor) &&
           native_interface_add_functions(module, descriptor) && native_interface_add_types(module, descriptor);
}

static cJSON *native_interface_new_document(cJSON **outModules) {
    cJSON *document = cJSON_CreateObject();

    *outModules = ZR_NULL;
    if (document != ZR_NULL &&
        cJSON_AddNumberToObject(document, "schema_version", ZR_LIBRARY_NATIVE_INTERFACE_SCHEMA_VERSION) != ZR_NULL) {
        *outModules = cJSON_AddArrayToObject(document, "modules");
    }
    return document;
}

static TZrChar *native_interface_finish_document(cJSON *document, TZrBool complete) {
    TZrChar *text = complete ? cJSON_PrintUnformatted(document) : ZR_NULL;

    cJSON_Delete(document);
    if (text != ZR_NULL && strlen(text) > ZR_LIBRARY_NATIVE_INTERFACE_MAX_BYTES) {
        cJSON_free(text);
        return ZR_NULL;
    }
    return text;
}

TZrChar *ZrLibrary_NativeInterface_SerializeModules(const ZrLibModuleDescriptor *const *modules,
                                                    TZrSize moduleCount) {
    cJSON *rows;
    cJSON *document = native_interface_new_document(&rows);
    TZrBool complete = rows != ZR_NULL && (moduleCount == 0U || modules != ZR_NULL);

    for (TZrSize index = 0U; complete && index < moduleCount; index++) {
        complete = native_interface_add_module(rows, modules[index]);
        for (TZrSize other = 0U; complete && other < index; other++) {
            complete = strcmp(modules[index]->moduleName, modules[other]->moduleName) != 0;
        }
    }
    return native_interface_finish_document(document, complete);
}

TZrChar *ZrLibrary_NativeInterface_SerializeRegistry(SZrGlobalState *global) {
    cJSON *rows;
    cJSON *document;
    TZrBool complete;
    TZrSize count;

    if (global == ZR_NULL) {
        return ZR_NULL;
    }
    document = native_interface_new_document(&rows);
    complete = rows != ZR_NULL;
    count = ZrLibrary_NativeRegistry_GetModuleCount(global);
    for (TZrSize index = 0U; complete && index < count; index++) {
        ZrLibRegisteredModuleInfo info;

        complete = ZrLibrary_NativeRegistry_GetModuleInfoAt(global, index, &info);
        if (complete && ZrLibrary_OfficialModuleInventory_Find(info.moduleName) == ZR_NULL) {
            complete = native_interface_add_module(rows, info.descriptor);
        }
    }
    return native_interface_finish_document(document, complete);
}

void ZrLibrary_NativeInterface_FreeText(TZrChar *text) {
    if (text != ZR_NULL) {
        cJSON_free(text);
    }
}

static TZrBool native_interface_replace_file(const TZrChar *temporaryPath, const TZrChar *path) {
#ifdef _WIN32
    /* A reader that has the old file open blocks replacement for a moment. */
    for (TZrUInt32 attempt = 0U; attempt < ZR_NATIVE_INTERFACE_REPLACE_ATTEMPTS; attempt++) {
        DWORD error;

        if (MoveFileExA(temporaryPath, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return ZR_TRUE;
        }
        error = GetLastError();
        if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) {
            return ZR_FALSE;
        }
        Sleep(ZR_NATIVE_INTERFACE_REPLACE_DELAY_MS);
    }
    return ZR_FALSE;
#else
    return rename(temporaryPath, path) == 0;
#endif
}

TZrBool ZrLibrary_NativeInterface_WriteFile(const TZrChar *path, const TZrChar *text) {
    TZrChar normalizedPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar directory[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar temporaryPath[ZR_LIBRARY_MAX_PATH_LENGTH + 32];
    FILE *file = ZR_NULL;
    size_t length;
    TZrBool written;
#ifdef _WIN32
    unsigned processId = (unsigned)GetCurrentProcessId();
#else
    unsigned processId = (unsigned)getpid();
#endif

    if (path == ZR_NULL || path[0] == '\0' || text == ZR_NULL ||
        !ZrLibrary_File_NormalizePath((TZrNativeString)path, normalizedPath, sizeof(normalizedPath)) ||
        !ZrLibrary_File_GetDirectory(normalizedPath, directory) || !ZrLibrary_File_CreateDirectories(directory)) {
        return ZR_FALSE;
    }
    for (unsigned attempt = 0U; file == ZR_NULL && attempt < ZR_NATIVE_INTERFACE_TEMPORARY_ATTEMPTS; attempt++) {
        snprintf(temporaryPath, sizeof(temporaryPath), "%s.%u.%u.tmp", normalizedPath, processId, attempt);
        file = fopen(temporaryPath, "wbx");
        if (file == ZR_NULL && errno != EEXIST) {
            return ZR_FALSE;
        }
    }
    if (file == ZR_NULL) {
        return ZR_FALSE;
    }
    length = strlen(text);
    written = fwrite(text, 1U, length, file) == length;
    /* Close reports delayed write errors, so its result counts too. */
    written = (fclose(file) == 0) && written;
    if (!written || !native_interface_replace_file(temporaryPath, normalizedPath)) {
        remove(temporaryPath);
        return ZR_FALSE;
    }
    return ZR_TRUE;
}
