//
// Compile-time import metadata loading for native/source/binary modules.
//

#include "compiler_internal.h"
#include "module_init_analysis.h"
#include "type_inference_internal.h"
#include "compiler/declaration/compiler_generic_import.h"
#include "compiler/declaration/compiler_union_import.h"
#include "type_inference_import_call_binding.h"
#include "type_inference_import_reuse.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/hash.h"
#include "zr_vm_core/io.h"
#include "zr_vm_library/native_registry.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static TZrBool import_metadata_trace_enabled(void);
static void import_metadata_trace(const TZrChar *format, ...);

static void io_typed_type_ref_to_inferred(SZrCompilerState *cs,
                                          const SZrIoFunctionTypedTypeRef *typeRef,
                                          SZrInferredType *result);

static TZrBool import_io_constant_to_value(SZrState *state,
                                           const SZrIoFunctionConstantVariable *source,
                                           SZrTypeValue *result) {
    if (state == ZR_NULL || source == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(result);
    switch (source->type) {
        case ZR_VALUE_TYPE_NULL:
            return ZR_TRUE;

        case ZR_VALUE_TYPE_BOOL:
            result->type = ZR_VALUE_TYPE_BOOL;
            result->value.nativeObject.nativeBool = source->value.nativeObject.nativeBool;
            result->isGarbageCollectable = ZR_FALSE;
            result->isNative = ZR_TRUE;
            return ZR_TRUE;

        case ZR_VALUE_TYPE_INT8:
        case ZR_VALUE_TYPE_INT16:
        case ZR_VALUE_TYPE_INT32:
        case ZR_VALUE_TYPE_INT64:
            result->type = source->type;
            result->value.nativeObject.nativeInt64 = source->value.nativeObject.nativeInt64;
            result->isGarbageCollectable = ZR_FALSE;
            result->isNative = ZR_TRUE;
            return ZR_TRUE;

        case ZR_VALUE_TYPE_UINT8:
        case ZR_VALUE_TYPE_UINT16:
        case ZR_VALUE_TYPE_UINT32:
        case ZR_VALUE_TYPE_UINT64:
            result->type = source->type;
            result->value.nativeObject.nativeUInt64 = source->value.nativeObject.nativeUInt64;
            result->isGarbageCollectable = ZR_FALSE;
            result->isNative = ZR_TRUE;
            return ZR_TRUE;

        case ZR_VALUE_TYPE_FLOAT:
        case ZR_VALUE_TYPE_DOUBLE:
            result->type = source->type;
            result->value.nativeObject.nativeDouble = source->value.nativeObject.nativeDouble;
            result->isGarbageCollectable = ZR_FALSE;
            result->isNative = ZR_TRUE;
            return ZR_TRUE;

        case ZR_VALUE_TYPE_STRING:
        case ZR_VALUE_TYPE_OBJECT:
        case ZR_VALUE_TYPE_ARRAY:
            if (source->value.object == ZR_NULL) {
                return ZR_FALSE;
            }
            ZrCore_Value_InitAsRawObject(state, result, source->value.object);
            result->type = source->type;
            return ZR_TRUE;

        default:
            return ZR_FALSE;
    }
}

static TZrBool refill_import_io(SZrIo *io) {
    SZrState *state;
    TZrSize readSize = 0;
    TZrBytePtr buffer;

    if (io == ZR_NULL || io->state == ZR_NULL || io->read == ZR_NULL) {
        return ZR_FALSE;
    }

    state = io->state;
    ZR_THREAD_UNLOCK(state);
    buffer = io->read(state, io->customData, &readSize);
    ZR_THREAD_LOCK(state);
    if (buffer == ZR_NULL || readSize == 0) {
        return ZR_FALSE;
    }

    io->pointer = buffer;
    io->remained = readSize;
    return ZR_TRUE;
}

static TZrBytePtr read_all_import_bytes(SZrState *state, SZrIo *io, TZrSize *outSize) {
    SZrGlobalState *global;
    TZrSize capacity;
    TZrSize totalSize = 0;
    TZrBytePtr buffer;

    if (state == ZR_NULL || io == ZR_NULL || outSize == ZR_NULL || state->global == ZR_NULL) {
        return ZR_NULL;
    }

    global = state->global;
    capacity = io->remained > 0 ? io->remained : ZR_VM_READ_ALL_IO_FALLBACK_CAPACITY;
    buffer = (TZrBytePtr)ZrCore_Memory_RawMallocWithType(global, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }

    while (io->remained > 0 || refill_import_io(io)) {
        TZrSize chunkSize = io->remained;
        if (totalSize + chunkSize + 1 > capacity) {
            TZrSize newCapacity = capacity;
            TZrBytePtr resizedBuffer;

            while (totalSize + chunkSize + 1 > newCapacity) {
                newCapacity *= 2;
            }

            resizedBuffer = (TZrBytePtr)ZrCore_Memory_RawMallocWithType(global,
                                                                        newCapacity + 1,
                                                                        ZR_MEMORY_NATIVE_TYPE_GLOBAL);
            if (resizedBuffer == ZR_NULL) {
                ZrCore_Memory_RawFreeWithType(global, buffer, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
                return ZR_NULL;
            }

            if (totalSize > 0) {
                ZrCore_Memory_RawCopy(resizedBuffer, buffer, totalSize);
            }
            ZrCore_Memory_RawFreeWithType(global, buffer, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
            buffer = resizedBuffer;
            capacity = newCapacity;
        }

        ZrCore_Memory_RawCopy(buffer + totalSize, io->pointer, chunkSize);
        totalSize += chunkSize;
        io->pointer += chunkSize;
        io->remained = 0;
    }

    buffer[totalSize] = '\0';
    *outSize = totalSize;
    return buffer;
}

TZrBool import_metadata_hash_source(SZrState *state, TZrNativeString name, TZrUInt64 *outHash, TZrSize *outLength) {
    SZrGlobalState *global = state->global;
    TZrBytePtr buffer = ZR_NULL;
    TZrSize length = 0u;
    SZrIo io;

    ZrCore_Io_Init(state, &io, ZR_NULL, ZR_NULL, ZR_NULL);
    if (global->sourceLoader == ZR_NULL || !global->sourceLoader(state, name, ZR_NULL, &io)) {
        return ZR_FALSE;
    }
    if (!io.isBinary) {
        buffer = read_all_import_bytes(state, &io, &length);
    }
    if (io.close != ZR_NULL) {
        io.close(state, io.customData);
    }
    if (buffer == ZR_NULL) {
        return ZR_FALSE;
    }
    *outHash = ZrCore_Hash_CreateStable64(buffer, length);
    *outLength = length;
    ZrCore_Memory_RawFreeWithType(global, buffer, length + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    return length > 0u;
}

static void import_type_prototype_init(SZrState *state,
                                       SZrTypePrototypeInfo *info,
                                       SZrString *name,
                                       EZrObjectPrototypeType type) {
    if (state == ZR_NULL || info == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(info, 0, sizeof(*info));
    info->name = name;
    info->type = type;
    info->accessModifier = ZR_ACCESS_PUBLIC;
    info->isImportedNative = ZR_TRUE;
    info->isNativeRuntime = ZR_FALSE;
    info->protocolMask = 0;
    info->layoutByteSize = 0;
    info->layoutByteAlign = 0;
    info->allowValueConstruction = type != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE &&
                                   type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE;
    info->allowBoxedConstruction = info->allowValueConstruction;
    info->hasDecoratorMetadata = ZR_FALSE;
    ZrCore_Value_ResetAsNull(&info->decoratorMetadataValue);
    ZrCore_Array_Init(state, &info->inherits, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(state, &info->implements, sizeof(SZrString *), ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(state,
                      &info->genericParameters,
                      sizeof(SZrTypeGenericParameterInfo),
                      ZR_PARSER_INITIAL_CAPACITY_PAIR);
    ZrCore_Array_Init(state, &info->decorators, sizeof(SZrTypeDecoratorInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(state, &info->members, sizeof(SZrTypeMemberInfo), ZR_PARSER_INITIAL_CAPACITY_TINY);
}

static SZrString *import_metadata_default_builtin_root_name(SZrState *state, EZrObjectPrototypeType type) {
    if (state == ZR_NULL) {
        return ZR_NULL;
    }

    if (type == ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
        return ZrCore_String_Create(state, "zr.builtin.Module", strlen("zr.builtin.Module"));
    }
    if (type == ZR_OBJECT_PROTOTYPE_TYPE_CLASS) {
        return ZrCore_String_Create(state, "zr.builtin.Object", strlen("zr.builtin.Object"));
    }

    return ZR_NULL;
}

static void import_metadata_apply_default_builtin_root(SZrState *state,
                                                       SZrTypePrototypeInfo *info,
                                                       EZrObjectPrototypeType type) {
    SZrString *defaultRootName;

    if (state == ZR_NULL || info == ZR_NULL || info->extendsTypeName != ZR_NULL) {
        return;
    }

    defaultRootName = import_metadata_default_builtin_root_name(state, type);
    if (defaultRootName == ZR_NULL) {
        return;
    }

    info->extendsTypeName = defaultRootName;
    ZrCore_Array_Push(state, &info->inherits, &defaultRootName);
}

static TZrBool import_prototype_has_member(SZrTypePrototypeInfo *info, SZrString *memberName) {
    if (info == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < info->members.length; index++) {
        SZrTypeMemberInfo *existing = (SZrTypeMemberInfo *)ZrCore_Array_Get(&info->members, index);
        if (existing != ZR_NULL && existing->name != ZR_NULL && ZrCore_String_Equal(existing->name, memberName)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool import_compile_info_stack_contains(SZrGlobalState *global, SZrString *moduleName) {
    if (global == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < global->importCompileInfoStack.length; index++) {
        SZrString **entryPtr = (SZrString **)ZrCore_Array_Get(&global->importCompileInfoStack, index);
        if (entryPtr != ZR_NULL && *entryPtr != ZR_NULL && ZrCore_String_Equal(*entryPtr, moduleName)) {
            import_reuse_note_cycle(global, index);
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrNativeString import_metadata_string_text(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }

    return ZrCore_String_GetNativeString(value);
}

static void report_import_compile_info_failure(SZrCompilerState *cs, SZrString *moduleName) {
    const SZrParserModuleInitSummary *summary;
    SZrFileRange location;
    TZrChar detail[ZR_PARSER_DETAIL_BUFFER_LENGTH];
    TZrNativeString moduleNameText;

    if (cs == ZR_NULL || moduleName == ZR_NULL || cs->hasError) {
        return;
    }

    ZrCore_Memory_RawSet(&location, 0, sizeof(location));
    summary = ZrParser_ModuleInitAnalysis_FindSummary(cs->state->global, moduleName);
    if (summary != ZR_NULL && summary->state == ZR_PARSER_MODULE_INIT_SUMMARY_FAILED) {
        if (summary->errorMessage[0] != '\0') {
            ZrParser_Compiler_Error(cs, summary->errorMessage, summary->errorLocation);
        } else {
            moduleNameText = import_metadata_string_text(moduleName);
            snprintf(detail,
                     sizeof(detail),
                     "failed to load import metadata for module '%s' (init failed without message)",
                     moduleNameText != ZR_NULL ? moduleNameText : "<module>");
            ZrParser_Compiler_Error(cs, detail, location);
        }
        return;
    }

    if (cs->currentAst != ZR_NULL) {
        location = cs->currentAst->location;
    }
    moduleNameText = import_metadata_string_text(moduleName);
    snprintf(detail,
             sizeof(detail),
             "failed to load import metadata for module '%s'",
             moduleNameText != ZR_NULL ? moduleNameText : "<module>");
    ZrParser_Compiler_Error(cs, detail, location);
}

static SZrTypePrototypeInfo *find_registered_type_prototype_inference_exact_only(SZrCompilerState *cs,
                                                                                  SZrString *typeName) {
    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < cs->typePrototypes.length; index++) {
        SZrTypePrototypeInfo *info = (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
        if (info != ZR_NULL && info->name != ZR_NULL && ZrCore_String_Equal(info->name, typeName)) {
            return info;
        }
    }

    if (cs->currentTypePrototypeInfo != ZR_NULL &&
        cs->currentTypePrototypeInfo->name != ZR_NULL &&
        ZrCore_String_Equal(cs->currentTypePrototypeInfo->name, typeName)) {
        return cs->currentTypePrototypeInfo;
    }

    return ZR_NULL;
}

static void register_imported_type_name(SZrCompilerState *cs, SZrString *typeName) {
    (void)cs;
    (void)typeName;
}

static void function_typed_type_ref_to_inferred(SZrCompilerState *cs,
                                                const SZrFunctionTypedTypeRef *typeRef,
                                                SZrInferredType *result) {
    if (cs == ZR_NULL || result == ZR_NULL) {
        return;
    }

    if (typeRef == ZR_NULL) {
        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_OBJECT);
        return;
    }

    if (typeRef->isArray) {
        SZrInferredType elementType;

        ZrParser_InferredType_Init(cs->state, result, ZR_VALUE_TYPE_ARRAY);
        result->protocolMask = ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE);
        result->ownershipQualifier = typeRef->ownershipQualifier;
        result->isNullable = typeRef->isNullable;
        ZrCore_Array_Init(cs->state, &result->elementTypes, sizeof(SZrInferredType), 1);
        ZrParser_InferredType_InitFull(cs->state,
                                       &elementType,
                                       typeRef->elementBaseType,
                                       ZR_FALSE,
                                       typeRef->elementTypeName);
        ZrCore_Array_Push(cs->state, &result->elementTypes, &elementType);
        return;
    }

    if (typeRef->typeName != ZR_NULL) {
        ZrParser_InferredType_InitFull(cs->state,
                                       result,
                                       typeRef->baseType,
                                       typeRef->isNullable,
                                       typeRef->typeName);
    } else {
        ZrParser_InferredType_Init(cs->state, result, typeRef->baseType);
        result->isNullable = typeRef->isNullable;
    }
    result->ownershipQualifier = typeRef->ownershipQualifier;
}

static SZrString *primitive_type_name(SZrCompilerState *cs, EZrValueType baseType) {
    const TZrChar *name = "object";

    if (cs == ZR_NULL) {
        return ZR_NULL;
    }

    switch (baseType) {
        case ZR_VALUE_TYPE_NULL:
            name = "null";
            break;
        case ZR_VALUE_TYPE_BOOL:
            name = "bool";
            break;
        case ZR_VALUE_TYPE_INT8:
            name = "i8";
            break;
        case ZR_VALUE_TYPE_INT16:
            name = "i16";
            break;
        case ZR_VALUE_TYPE_INT32:
            name = "i32";
            break;
        case ZR_VALUE_TYPE_INT64:
            name = "int";
            break;
        case ZR_VALUE_TYPE_UINT8:
            name = "u8";
            break;
        case ZR_VALUE_TYPE_UINT16:
            name = "u16";
            break;
        case ZR_VALUE_TYPE_UINT32:
            name = "u32";
            break;
        case ZR_VALUE_TYPE_UINT64:
            name = "uint";
            break;
        case ZR_VALUE_TYPE_FLOAT:
        case ZR_VALUE_TYPE_DOUBLE:
            name = "float";
            break;
        case ZR_VALUE_TYPE_STRING:
            name = "string";
            break;
        case ZR_VALUE_TYPE_CLOSURE:
        case ZR_VALUE_TYPE_FUNCTION:
            name = "function";
            break;
        case ZR_VALUE_TYPE_ARRAY:
            name = "array";
            break;
        default:
            break;
    }

    return ZrCore_String_CreateFromNative(cs->state, (TZrNativeString)name);
}

static const SZrFunction *import_runtime_callable_metadata_by_child_index(
        const SZrFunction *moduleFunction,
        TZrUInt32 callableChildIndex) {
    if (moduleFunction == ZR_NULL ||
        callableChildIndex == ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE ||
        callableChildIndex >= moduleFunction->childFunctionLength ||
        moduleFunction->childFunctionList == ZR_NULL) {
        return ZR_NULL;
    }

    return &moduleFunction->childFunctionList[callableChildIndex];
}

static const SZrIoFunction *import_io_callable_metadata_by_child_index(
        const SZrIoFunction *moduleFunction,
        TZrUInt32 callableChildIndex) {
    if (moduleFunction == ZR_NULL ||
        callableChildIndex == ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE ||
        callableChildIndex >= moduleFunction->closuresLength ||
        moduleFunction->closures == ZR_NULL) {
        return ZR_NULL;
    }

    return moduleFunction->closures[callableChildIndex].subFunction;
}

static EZrParameterSourcePassingForm import_parameter_source_form(TZrUInt32 roleFlags) {
    switch (roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK) {
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_IN:
            return ZR_PARAMETER_SOURCE_IN;
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_REF:
            return ZR_PARAMETER_SOURCE_REF;
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_REF_READONLY:
            return ZR_PARAMETER_SOURCE_REF_READONLY;
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_SCOPED_REF:
            return ZR_PARAMETER_SOURCE_SCOPED_REF;
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_SCOPED_REF_READONLY:
            return ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY;
        case ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_OUT:
            return ZR_PARAMETER_SOURCE_OUT;
        default:
            return ZR_PARAMETER_SOURCE_VALUE;
    }
}

static void import_append_parameter_passing(SZrCompilerState *cs,
                                            SZrTypeMemberInfo *memberInfo,
                                            EZrParameterSourcePassingForm form) {
    const EZrParameterPassingMode mode = form == ZR_PARAMETER_SOURCE_VALUE ? ZR_PARAMETER_PASSING_MODE_VALUE
                                         : form == ZR_PARAMETER_SOURCE_IN  ? ZR_PARAMETER_PASSING_MODE_IN
                                         : form == ZR_PARAMETER_SOURCE_OUT ? ZR_PARAMETER_PASSING_MODE_OUT
                                                                           : ZR_PARAMETER_PASSING_MODE_REF;
    const TZrSize index = memberInfo->parameterPassingModes.length;

    if (index < memberInfo->parameterTypes.length) {
        ((SZrInferredType *)ZrCore_Array_Get(&memberInfo->parameterTypes, index))->parameterForm = form;
    }
    ZrCore_Array_Push(cs->state, &memberInfo->parameterPassingModes, (TZrPtr)&mode);
    ZrCore_Array_Push(cs->state, &memberInfo->parameterSourceForms, &form);
}

/* The way a parameter is passed is stored with the locals of the function. Slot 0 is `this` in a method. */
static void import_copy_runtime_parameter_passing(SZrCompilerState *cs,
                                                  SZrTypeMemberInfo *memberInfo,
                                                  const SZrFunction *function) {
    const TZrUInt32 receiverCount = memberInfo->isStatic ? 0u : 1u;

    ZrCore_Array_Init(cs->state, &memberInfo->parameterPassingModes, sizeof(EZrParameterPassingMode),
                      function->parameterMetadataCount);
    ZrCore_Array_Init(cs->state, &memberInfo->parameterSourceForms, sizeof(EZrParameterSourcePassingForm),
                      function->parameterMetadataCount);
    for (TZrUInt32 index = 0u; index < function->parameterMetadataCount; index++) {
        EZrParameterSourcePassingForm form = ZR_PARAMETER_SOURCE_VALUE;

        for (TZrUInt32 local = 0u; function->typedLocalBindings != ZR_NULL && local < function->typedLocalBindingLength;
             local++) {
            const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[local];

            if (binding->stackSlot == index + receiverCount &&
                (binding->roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK) != 0u) {
                form = import_parameter_source_form(binding->roleFlags);
                break;
            }
        }
        import_append_parameter_passing(cs, memberInfo, form);
    }
}

static void import_copy_io_parameter_passing(SZrCompilerState *cs,
                                             SZrTypeMemberInfo *memberInfo,
                                             const SZrIoFunction *function) {
    const TZrUInt32 receiverCount = memberInfo->isStatic ? 0u : 1u;

    ZrCore_Array_Init(cs->state, &memberInfo->parameterPassingModes, sizeof(EZrParameterPassingMode),
                      function->parameterMetadataLength);
    ZrCore_Array_Init(cs->state, &memberInfo->parameterSourceForms, sizeof(EZrParameterSourcePassingForm),
                      function->parameterMetadataLength);
    for (TZrSize index = 0u; index < function->parameterMetadataLength; index++) {
        EZrParameterSourcePassingForm form = ZR_PARAMETER_SOURCE_VALUE;

        for (TZrSize local = 0u; function->typedLocalBindings != ZR_NULL && local < function->typedLocalBindingsLength;
             local++) {
            const SZrIoFunctionTypedLocalBinding *binding = &function->typedLocalBindings[local];

            if (binding->stackSlot == index + receiverCount &&
                (binding->roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK) != 0u) {
                form = import_parameter_source_form(binding->roleFlags);
                break;
            }
        }
        import_append_parameter_passing(cs, memberInfo, form);
    }
}

static void import_copy_runtime_parameter_metadata(SZrCompilerState *cs,
                                                   SZrTypeMemberInfo *memberInfo,
                                                   const SZrFunction *function) {
    TZrBool preserveParameterTypes;

    if (cs == ZR_NULL || memberInfo == ZR_NULL || function == ZR_NULL || function->parameterMetadata == ZR_NULL ||
        function->parameterMetadataCount == 0) {
        return;
    }

    preserveParameterTypes = memberInfo->parameterTypes.length > 0;
    if (!preserveParameterTypes) {
        ZrCore_Array_Init(cs->state,
                          &memberInfo->parameterTypes,
                          sizeof(SZrInferredType),
                          function->parameterMetadataCount);
    }
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterNames,
                      sizeof(SZrString *),
                      function->parameterMetadataCount);
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterHasDefaultValues,
                      sizeof(TZrBool),
                      function->parameterMetadataCount);
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterDefaultValues,
                      sizeof(SZrTypeValue),
                      function->parameterMetadataCount);
    for (TZrUInt32 index = 0; index < function->parameterMetadataCount; index++) {
        SZrString *name = function->parameterMetadata[index].name;
        TZrBool hasDefaultValue = function->parameterMetadata[index].hasDefaultValue;
        SZrTypeValue defaultValue;
        ZrCore_Value_ResetAsNull(&defaultValue);
        if (hasDefaultValue) {
            defaultValue = function->parameterMetadata[index].defaultValue;
        }
        if (!preserveParameterTypes) {
            SZrInferredType parameterType;
            ZrParser_InferredType_Init(cs->state, &parameterType, ZR_VALUE_TYPE_OBJECT);
            function_typed_type_ref_to_inferred(cs, &function->parameterMetadata[index].type, &parameterType);
            ZrCore_Array_Push(cs->state, &memberInfo->parameterTypes, &parameterType);
        }
        ZrCore_Array_Push(cs->state, &memberInfo->parameterNames, &name);
        ZrCore_Array_Push(cs->state, &memberInfo->parameterHasDefaultValues, &hasDefaultValue);
        ZrCore_Array_Push(cs->state, &memberInfo->parameterDefaultValues, &defaultValue);
    }
    import_copy_runtime_parameter_passing(cs, memberInfo, function);
}

static void import_copy_io_parameter_metadata(SZrCompilerState *cs,
                                              SZrTypeMemberInfo *memberInfo,
                                              const SZrIoFunction *function) {
    TZrBool preserveParameterTypes;

    if (cs == ZR_NULL || memberInfo == ZR_NULL || function == ZR_NULL || function->parameterMetadata == ZR_NULL ||
        function->parameterMetadataLength == 0) {
        return;
    }

    preserveParameterTypes = memberInfo->parameterTypes.length > 0;
    if (!preserveParameterTypes) {
        ZrCore_Array_Init(cs->state,
                          &memberInfo->parameterTypes,
                          sizeof(SZrInferredType),
                          function->parameterMetadataLength);
    }
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterNames,
                      sizeof(SZrString *),
                      function->parameterMetadataLength);
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterHasDefaultValues,
                      sizeof(TZrBool),
                      function->parameterMetadataLength);
    ZrCore_Array_Init(cs->state,
                      &memberInfo->parameterDefaultValues,
                      sizeof(SZrTypeValue),
                      function->parameterMetadataLength);
    for (TZrSize index = 0; index < function->parameterMetadataLength; index++) {
        SZrString *name = function->parameterMetadata[index].name;
        TZrBool hasDefaultValue = function->parameterMetadata[index].hasDefaultValue ? ZR_TRUE : ZR_FALSE;
        SZrTypeValue defaultValue;
        ZrCore_Value_ResetAsNull(&defaultValue);
        if (hasDefaultValue &&
            !import_io_constant_to_value(cs->state, &function->parameterMetadata[index].defaultValue, &defaultValue)) {
            return;
        }
        if (!preserveParameterTypes) {
            SZrInferredType parameterType;
            ZrParser_InferredType_Init(cs->state, &parameterType, ZR_VALUE_TYPE_OBJECT);
            io_typed_type_ref_to_inferred(cs, &function->parameterMetadata[index].type, &parameterType);
            ZrCore_Array_Push(cs->state, &memberInfo->parameterTypes, &parameterType);
        }
        ZrCore_Array_Push(cs->state, &memberInfo->parameterNames, &name);
        ZrCore_Array_Push(cs->state, &memberInfo->parameterHasDefaultValues, &hasDefaultValue);
        ZrCore_Array_Push(cs->state, &memberInfo->parameterDefaultValues, &defaultValue);
    }
    import_copy_io_parameter_passing(cs, memberInfo, function);
}

static TZrBool import_copy_runtime_typed_export_generic_parameters(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo,
        const SZrFunctionTypedExportSymbol *symbol) {
    if (cs == ZR_NULL || cs->state == ZR_NULL || memberInfo == ZR_NULL || symbol == ZR_NULL) {
        return ZR_FALSE;
    }
    if (symbol->genericParameterCount == 0U) {
        return ZR_TRUE;
    }
    if (symbol->genericParameters == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0U; index < symbol->genericParameterCount; index++) {
        const SZrFunctionTypedGenericParameter *source = &symbol->genericParameters[index];
        if (source->name == ZR_NULL ||
            (source->constraintTypeCount > 0U && source->constraintTypeNames == ZR_NULL)) {
            return ZR_FALSE;
        }
    }

    ZrCore_Array_Init(cs->state,
                      &memberInfo->genericParameters,
                      sizeof(SZrTypeGenericParameterInfo),
                      symbol->genericParameterCount);
    for (TZrUInt32 index = 0U; index < symbol->genericParameterCount; index++) {
        const SZrFunctionTypedGenericParameter *source = &symbol->genericParameters[index];
        SZrTypeGenericParameterInfo destination;

        ZrCore_Memory_RawSet(&destination, 0, sizeof(destination));
        destination.name = source->name;
        destination.genericKind = (EZrGenericParameterKind)source->genericKind;
        destination.variance = (EZrGenericVariance)source->variance;
        destination.requiresClass = source->requiresClass ? ZR_TRUE : ZR_FALSE;
        destination.requiresStruct = source->requiresStruct ? ZR_TRUE : ZR_FALSE;
        destination.requiresNew = source->requiresNew ? ZR_TRUE : ZR_FALSE;
        destination.requiresOwner = source->requiresOwner ? ZR_TRUE : ZR_FALSE;
        destination.requiredOwnershipQualifier =
                (EZrOwnershipQualifier)source->requiredOwnershipQualifier;
        ZrCore_Array_Construct(&destination.constraintTypeNames);
        if (source->constraintTypeCount > 0U) {
            ZrCore_Array_Init(cs->state,
                              &destination.constraintTypeNames,
                              sizeof(SZrString *),
                              source->constraintTypeCount);
            for (TZrUInt32 constraintIndex = 0U;
                 constraintIndex < source->constraintTypeCount;
                 constraintIndex++) {
                SZrString *constraintTypeName = source->constraintTypeNames[constraintIndex];
                if (constraintTypeName == ZR_NULL) {
                    return ZR_FALSE;
                }
                ZrCore_Array_Push(cs->state,
                                  &destination.constraintTypeNames,
                                  &constraintTypeName);
            }
        }
        ZrCore_Array_Push(cs->state, &memberInfo->genericParameters, &destination);
    }

    return ZR_TRUE;
}

static TZrBool import_copy_io_typed_export_generic_parameters(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *memberInfo,
        const SZrIoFunctionTypedExportSymbol *symbol) {
    if (cs == ZR_NULL || cs->state == ZR_NULL || memberInfo == ZR_NULL || symbol == ZR_NULL) {
        return ZR_FALSE;
    }
    if (symbol->genericParameterCount == 0U) {
        return ZR_TRUE;
    }
    if (symbol->genericParameters == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0U; index < symbol->genericParameterCount; index++) {
        const SZrIoFunctionTypedGenericParameter *source = &symbol->genericParameters[index];
        if (source->name == ZR_NULL ||
            (source->constraintTypeCount > 0U && source->constraintTypeNames == ZR_NULL)) {
            return ZR_FALSE;
        }
    }

    ZrCore_Array_Init(cs->state,
                      &memberInfo->genericParameters,
                      sizeof(SZrTypeGenericParameterInfo),
                      symbol->genericParameterCount);
    for (TZrSize index = 0U; index < symbol->genericParameterCount; index++) {
        const SZrIoFunctionTypedGenericParameter *source = &symbol->genericParameters[index];
        SZrTypeGenericParameterInfo destination;

        ZrCore_Memory_RawSet(&destination, 0, sizeof(destination));
        destination.name = source->name;
        destination.genericKind = (EZrGenericParameterKind)source->genericKind;
        destination.variance = (EZrGenericVariance)source->variance;
        destination.requiresClass = source->requiresClass ? ZR_TRUE : ZR_FALSE;
        destination.requiresStruct = source->requiresStruct ? ZR_TRUE : ZR_FALSE;
        destination.requiresNew = source->requiresNew ? ZR_TRUE : ZR_FALSE;
        destination.requiresOwner = source->requiresOwner ? ZR_TRUE : ZR_FALSE;
        destination.requiredOwnershipQualifier =
                (EZrOwnershipQualifier)source->requiredOwnershipQualifier;
        ZrCore_Array_Construct(&destination.constraintTypeNames);
        if (source->constraintTypeCount > 0U) {
            ZrCore_Array_Init(cs->state,
                              &destination.constraintTypeNames,
                              sizeof(SZrString *),
                              source->constraintTypeCount);
            for (TZrUInt32 constraintIndex = 0U;
                 constraintIndex < source->constraintTypeCount;
                 constraintIndex++) {
                SZrString *constraintTypeName = source->constraintTypeNames[constraintIndex];
                if (constraintTypeName == ZR_NULL) {
                    return ZR_FALSE;
                }
                ZrCore_Array_Push(cs->state,
                                  &destination.constraintTypeNames,
                                  &constraintTypeName);
            }
        }
        ZrCore_Array_Push(cs->state, &memberInfo->genericParameters, &destination);
    }

    return ZR_TRUE;
}

static const SZrFunction *resolve_runtime_member_metadata_function(SZrState *state,
                                                                   const SZrFunction *ownerFunction,
                                                                   const SZrCompiledMemberInfo *compiledMember,
                                                                   const SZrTypeMemberInfo *memberInfo) {
    const SZrFunction *metadataFunction = ZR_NULL;

    if (state == ZR_NULL || ownerFunction == ZR_NULL || compiledMember == ZR_NULL) {
        return ZR_NULL;
    }
    /* The index is zero for other members, which is a valid constant. */
    if (compiledMember->memberType != ZR_AST_CLASS_METHOD && compiledMember->memberType != ZR_AST_STRUCT_METHOD &&
        compiledMember->memberType != ZR_AST_CLASS_META_FUNCTION &&
        compiledMember->memberType != ZR_AST_STRUCT_META_FUNCTION) {
        return ZR_NULL;
    }

    if (compiledMember->functionConstantIndex < ownerFunction->constantValueLength) {
        metadataFunction = ZrCore_Closure_GetMetadataFunctionFromValue(state,
                                                                       &ownerFunction->constantValueList[compiledMember->functionConstantIndex]);
    }

    return metadataFunction;
}

static SZrString *typed_type_ref_to_type_name(SZrCompilerState *cs, const SZrFunctionTypedTypeRef *typeRef) {
    TZrNativeString elementName;
    TZrSize elementLength;
    TZrSize totalLength;
    TZrChar *buffer;
    SZrString *result;
    SZrString *elementType;

    if (cs == ZR_NULL || typeRef == ZR_NULL) {
        return ZR_NULL;
    }

    if (!typeRef->isArray) {
        return typeRef->typeName != ZR_NULL ? typeRef->typeName : primitive_type_name(cs, typeRef->baseType);
    }

    if (typeRef->elementTypeName != ZR_NULL) {
        elementType = typeRef->elementTypeName;
    } else {
        elementType = primitive_type_name(cs, typeRef->elementBaseType);
    }
    if (elementType == ZR_NULL) {
        return ZR_NULL;
    }

    elementName = ZrCore_String_GetNativeString(elementType);
    if (elementName == ZR_NULL) {
        return ZR_NULL;
    }

    elementLength = strlen(elementName);
    totalLength = elementLength + 2;
    buffer = (TZrChar *)ZrCore_Memory_RawMalloc(cs->state->global, totalLength + 1);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }

    memcpy(buffer, elementName, elementLength);
    buffer[elementLength] = '[';
    buffer[elementLength + 1] = ']';
    buffer[elementLength + 2] = '\0';
    result = ZrCore_String_Create(cs->state, buffer, totalLength);
    ZrCore_Memory_RawFree(cs->state->global, buffer, totalLength + 1);
    return result;
}

static void io_typed_type_ref_to_inferred(SZrCompilerState *cs,
                                          const SZrIoFunctionTypedTypeRef *typeRef,
                                          SZrInferredType *result) {
    SZrFunctionTypedTypeRef bridge;

    if (result == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(&bridge, 0, sizeof(bridge));
    if (typeRef != ZR_NULL) {
        bridge.baseType = typeRef->baseType;
        bridge.isNullable = typeRef->isNullable;
        bridge.ownershipQualifier = typeRef->ownershipQualifier;
        bridge.isArray = typeRef->isArray;
        bridge.typeName = typeRef->typeName;
        bridge.elementBaseType = typeRef->elementBaseType;
        bridge.elementTypeName = typeRef->elementTypeName;
    }
    function_typed_type_ref_to_inferred(cs, &bridge, result);
}

static SZrString *io_typed_type_ref_to_type_name(SZrCompilerState *cs, const SZrIoFunctionTypedTypeRef *typeRef) {
    SZrFunctionTypedTypeRef bridge;

    ZrCore_Memory_RawSet(&bridge, 0, sizeof(bridge));
    if (typeRef != ZR_NULL) {
        bridge.baseType = typeRef->baseType;
        bridge.isNullable = typeRef->isNullable;
        bridge.ownershipQualifier = typeRef->ownershipQualifier;
        bridge.isArray = typeRef->isArray;
        bridge.typeName = typeRef->typeName;
        bridge.elementBaseType = typeRef->elementBaseType;
        bridge.elementTypeName = typeRef->elementTypeName;
    }
    return typed_type_ref_to_type_name(cs, &bridge);
}

static void import_add_field_member_with_metadata(SZrState *state,
                                                  SZrTypePrototypeInfo *info,
                                                  SZrString *memberName,
                                                  SZrString *fieldTypeName,
                                                  TZrBool isStatic,
                                                  EZrModuleExportKind exportKind,
                                                  EZrModuleExportReadiness readiness,
                                                  TZrMetadataToken metadataToken,
                                                  TZrMetadataToken signatureToken,
                                                  TZrUInt32 signatureBlobOffset,
                                                  TZrUInt32 signatureBlobLength,
                                                  TZrUInt64 signatureHash) {
    SZrTypeMemberInfo memberInfo;

    if (state == ZR_NULL || info == ZR_NULL || memberName == ZR_NULL || import_prototype_has_member(info, memberName)) {
        return;
    }

    ZrCore_Memory_RawSet(&memberInfo, 0, sizeof(memberInfo));
    memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    ZrCore_Array_Construct(&memberInfo.parameterTypes);
    ZrCore_Array_Construct(&memberInfo.parameterNames);
    ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
    ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
    ZrCore_Array_Construct(&memberInfo.genericParameters);
    ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
    ZrCore_Array_Construct(&memberInfo.decorators);
    ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
    memberInfo.memberType = info->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ? ZR_AST_STRUCT_FIELD : ZR_AST_CLASS_FIELD;
    memberInfo.name = memberName;
    memberInfo.accessModifier = ZR_ACCESS_PUBLIC;
    memberInfo.isStatic = isStatic;
    memberInfo.fieldTypeName = fieldTypeName;
    memberInfo.ownerTypeName = info->name;
    memberInfo.baseDefinitionOwnerTypeName = info->name;
    memberInfo.baseDefinitionName = memberName;
    memberInfo.moduleExportKind = exportKind;
    memberInfo.moduleExportReadiness = readiness;
    memberInfo.metadataToken = metadataToken;
    memberInfo.signatureToken = signatureToken;
    memberInfo.signatureBlobOffset = signatureBlobOffset;
    memberInfo.signatureBlobLength = signatureBlobLength;
    memberInfo.signatureHash = signatureHash;
    ZrCore_Array_Push(state, &info->members, &memberInfo);
}

static void import_add_field_member(SZrState *state,
                                    SZrTypePrototypeInfo *info,
                                    SZrString *memberName,
                                    SZrString *fieldTypeName,
                                    TZrBool isStatic,
                                    EZrModuleExportKind exportKind,
                                    EZrModuleExportReadiness readiness) {
    import_add_field_member_with_metadata(state,
                                          info,
                                          memberName,
                                          fieldTypeName,
                                          isStatic,
                                          exportKind,
                                          readiness,
                                          0,
                                          0,
                                          0,
                                          0,
                                          0);
}

/* The name of a type does not say that it is nullable, and a primitive type has no prototype to find by name. */
static TZrBool return_type_name_is_incomplete(EZrValueType baseType, TZrBool isNullable, TZrBool isArray) {
    return (TZrBool)(!isArray && (isNullable || ZR_VALUE_IS_TYPE_NULL(baseType) || ZR_VALUE_IS_TYPE_BOOL(baseType) ||
                                  ZR_VALUE_IS_TYPE_NUMBER(baseType) || ZR_VALUE_IS_TYPE_STRING(baseType)));
}

/* A variadic function stores the remaining arguments in the variable after its parameters. */
static void import_set_rest_parameter(SZrTypeMemberInfo *memberInfo, const SZrInferredType *type) {
    memberInfo->hasRestParameter = ZR_TRUE;
    memberInfo->restParameterType = *type; /* Takes over the nested types. */
}

static void import_runtime_rest_parameter(SZrCompilerState *cs, SZrTypeMemberInfo *memberInfo,
                                          const SZrFunction *function) {
    SZrInferredType type;

    if (function == ZR_NULL || !function->hasVariableArguments) {
        return;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    for (TZrUInt32 index = 0u; index < function->typedLocalBindingLength; index++) {
        const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[index];

        if (binding->stackSlot == function->parameterCount) {
            function_typed_type_ref_to_inferred(cs, &binding->type, &type);
            break;
        }
    }
    import_set_rest_parameter(memberInfo, &type);
}

static void import_io_rest_parameter(SZrCompilerState *cs, SZrTypeMemberInfo *memberInfo,
                                     const SZrIoFunction *function) {
    SZrInferredType type;

    if (function == ZR_NULL || function->hasVarArgs == 0u) {
        return;
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    for (TZrSize index = 0u; index < function->typedLocalBindingsLength; index++) {
        const SZrIoFunctionTypedLocalBinding *binding = &function->typedLocalBindings[index];

        if (binding->stackSlot == function->parametersLength) {
            io_typed_type_ref_to_inferred(cs, &binding->type, &type);
            break;
        }
    }
    import_set_rest_parameter(memberInfo, &type);
}

static void import_add_function_member_from_symbol(SZrCompilerState *cs,
                                                   SZrTypePrototypeInfo *modulePrototype,
                                                   const SZrFunctionTypedExportSymbol *symbol,
                                                   const SZrFunction *moduleFunction) {
    SZrTypeMemberInfo memberInfo;
    const SZrFunction *metadataFunction;

    if (cs == ZR_NULL || modulePrototype == ZR_NULL || symbol == ZR_NULL || symbol->name == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(&memberInfo, 0, sizeof(memberInfo));
    memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    ZrCore_Array_Construct(&memberInfo.parameterTypes);
    ZrCore_Array_Construct(&memberInfo.parameterNames);
    ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
    ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
    ZrCore_Array_Construct(&memberInfo.genericParameters);
    ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
    ZrCore_Array_Construct(&memberInfo.decorators);
    ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
    memberInfo.memberType = ZR_AST_CLASS_METHOD;
    memberInfo.name = symbol->name;
    memberInfo.accessModifier = ZR_ACCESS_PUBLIC;
    memberInfo.isStatic = ZR_TRUE;
    memberInfo.parameterCount = symbol->parameterCount;
    memberInfo.returnTypeName = typed_type_ref_to_type_name(cs, &symbol->valueType);
    if (return_type_name_is_incomplete(symbol->valueType.baseType, symbol->valueType.isNullable, symbol->valueType.isArray)) {
        function_typed_type_ref_to_inferred(cs, &symbol->valueType,
                &memberInfo.structuredReturnType);
        memberInfo.hasStructuredReturnType = ZR_TRUE;
    }
    memberInfo.ownerTypeName = modulePrototype->name;
    memberInfo.baseDefinitionOwnerTypeName = modulePrototype->name;
    memberInfo.baseDefinitionName = symbol->name;
    memberInfo.moduleExportKind = (EZrModuleExportKind)symbol->exportKind;
    memberInfo.moduleExportReadiness = (EZrModuleExportReadiness)symbol->readiness;
    memberInfo.metadataToken = symbol->metadataToken;
    memberInfo.signatureToken = symbol->signatureToken;
    memberInfo.signatureBlobOffset = symbol->signatureBlobOffset;
    memberInfo.signatureBlobLength = symbol->signatureBlobLength;
    memberInfo.signatureHash = symbol->signatureHash;
    memberInfo.declarationRange.start.line = (TZrInt32)symbol->lineInSourceStart;
    memberInfo.declarationRange.start.column = (TZrInt32)symbol->columnInSourceStart;
    memberInfo.declarationRange.end.line = (TZrInt32)symbol->lineInSourceEnd;
    memberInfo.declarationRange.end.column = (TZrInt32)symbol->columnInSourceEnd;
    memberInfo.hasDeclarationRange =
            symbol->lineInSourceEnd > symbol->lineInSourceStart ||
            (symbol->lineInSourceEnd == symbol->lineInSourceStart &&
             symbol->columnInSourceEnd > symbol->columnInSourceStart);
    if (symbol->parameterCount > 0 && symbol->parameterTypes != ZR_NULL) {
        ZrCore_Array_Init(cs->state, &memberInfo.parameterTypes, sizeof(SZrInferredType), symbol->parameterCount);
        for (TZrUInt32 paramIndex = 0; paramIndex < symbol->parameterCount; paramIndex++) {
            SZrInferredType paramType;

            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            function_typed_type_ref_to_inferred(cs, &symbol->parameterTypes[paramIndex], &paramType);
            ZrCore_Array_Push(cs->state, &memberInfo.parameterTypes, &paramType);
        }
    }

    import_copy_runtime_typed_export_generic_parameters(cs, &memberInfo, symbol);
    metadataFunction = import_runtime_callable_metadata_by_child_index(
            moduleFunction, symbol->callableChildIndex);
    import_copy_runtime_parameter_metadata(cs, &memberInfo, metadataFunction);
    import_runtime_rest_parameter(cs, &memberInfo, metadataFunction);

    import_call_binding_export(&memberInfo, moduleFunction->moduleSignatureHash);

    ZrCore_Array_Push(cs->state, &modulePrototype->members, &memberInfo);
}

static void import_add_function_member_from_io_symbol(SZrCompilerState *cs,
                                                      SZrTypePrototypeInfo *modulePrototype,
                                                      const SZrIoFunctionTypedExportSymbol *symbol,
                                                      const SZrIoFunction *moduleFunction) {
    SZrTypeMemberInfo memberInfo;
    const SZrIoFunction *metadataFunction;

    if (cs == ZR_NULL || modulePrototype == ZR_NULL || symbol == ZR_NULL || symbol->name == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(&memberInfo, 0, sizeof(memberInfo));
    memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    ZrCore_Array_Construct(&memberInfo.parameterTypes);
    ZrCore_Array_Construct(&memberInfo.parameterNames);
    ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
    ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
    ZrCore_Array_Construct(&memberInfo.genericParameters);
    ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
    ZrCore_Array_Construct(&memberInfo.decorators);
    ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
    memberInfo.memberType = ZR_AST_CLASS_METHOD;
    memberInfo.name = symbol->name;
    memberInfo.accessModifier = ZR_ACCESS_PUBLIC;
    memberInfo.isStatic = ZR_TRUE;
    memberInfo.parameterCount = (TZrUInt32)symbol->parameterCount;
    memberInfo.returnTypeName = io_typed_type_ref_to_type_name(cs, &symbol->valueType);
    if (return_type_name_is_incomplete(symbol->valueType.baseType, symbol->valueType.isNullable, symbol->valueType.isArray)) {
        io_typed_type_ref_to_inferred(cs, &symbol->valueType,
                &memberInfo.structuredReturnType);
        memberInfo.hasStructuredReturnType = ZR_TRUE;
    }
    memberInfo.ownerTypeName = modulePrototype->name;
    memberInfo.baseDefinitionOwnerTypeName = modulePrototype->name;
    memberInfo.baseDefinitionName = symbol->name;
    memberInfo.moduleExportKind = (EZrModuleExportKind)symbol->exportKind;
    memberInfo.moduleExportReadiness = (EZrModuleExportReadiness)symbol->readiness;
    memberInfo.metadataToken = symbol->metadataToken;
    memberInfo.signatureToken = symbol->signatureToken;
    memberInfo.signatureBlobOffset = symbol->signatureBlobOffset;
    memberInfo.signatureBlobLength = symbol->signatureBlobLength;
    memberInfo.signatureHash = symbol->signatureHash;
    memberInfo.declarationRange.start.line = (TZrInt32)symbol->lineInSourceStart;
    memberInfo.declarationRange.start.column = (TZrInt32)symbol->columnInSourceStart;
    memberInfo.declarationRange.end.line = (TZrInt32)symbol->lineInSourceEnd;
    memberInfo.declarationRange.end.column = (TZrInt32)symbol->columnInSourceEnd;
    memberInfo.hasDeclarationRange =
            symbol->lineInSourceEnd > symbol->lineInSourceStart ||
            (symbol->lineInSourceEnd == symbol->lineInSourceStart &&
             symbol->columnInSourceEnd > symbol->columnInSourceStart);
    if (symbol->parameterCount > 0 && symbol->parameterTypes != ZR_NULL) {
        ZrCore_Array_Init(cs->state, &memberInfo.parameterTypes, sizeof(SZrInferredType), symbol->parameterCount);
        for (TZrSize paramIndex = 0; paramIndex < symbol->parameterCount; paramIndex++) {
            SZrInferredType paramType;

            ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            io_typed_type_ref_to_inferred(cs, &symbol->parameterTypes[paramIndex], &paramType);
            ZrCore_Array_Push(cs->state, &memberInfo.parameterTypes, &paramType);
        }
    }

    import_copy_io_typed_export_generic_parameters(cs, &memberInfo, symbol);
    metadataFunction = import_io_callable_metadata_by_child_index(
            moduleFunction, symbol->callableChildIndex);
    import_copy_io_parameter_metadata(cs, &memberInfo, metadataFunction);
    import_io_rest_parameter(cs, &memberInfo, metadataFunction);

    import_call_binding_export(&memberInfo, moduleFunction->moduleSignatureHash);

    ZrCore_Array_Push(cs->state, &modulePrototype->members, &memberInfo);
}

static SZrString *function_constant_string(SZrState *state, const SZrFunction *function, TZrUInt32 index) {
    const SZrTypeValue *constant;

    if (state == ZR_NULL || function == ZR_NULL || function->constantValueList == ZR_NULL ||
        index >= function->constantValueLength) {
        return ZR_NULL;
    }

    constant = &function->constantValueList[index];
    if (constant->type != ZR_VALUE_TYPE_STRING || constant->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    return ZR_CAST_STRING(state, constant->value.object);
}

/* The rows of the members use index zero for a name that is not present (see compiler.c). */
static SZrString *member_row_string(SZrState *state, const SZrFunction *function, TZrUInt32 index) {
    return index != 0u ? function_constant_string(state, function, index) : ZR_NULL;
}

static TZrBool import_append_decorator_names_from_constant_array(SZrState *state,
                                                                 SZrArray *decorators,
                                                                 const SZrTypeValue *decoratorArrayValue) {
    SZrObject *decoratorArray;

    if (state == ZR_NULL || decorators == ZR_NULL || decoratorArrayValue == ZR_NULL ||
        decoratorArrayValue->type != ZR_VALUE_TYPE_ARRAY || decoratorArrayValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    decoratorArray = ZR_CAST_OBJECT(state, decoratorArrayValue->value.object);
    if (decoratorArray == ZR_NULL || decoratorArray->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY) {
        return ZR_FALSE;
    }
    if (!ZrCore_Object_SuperArrayMaterializeGeneric(state, decoratorArray)) {
        return ZR_FALSE;
    }

    if (!decorators->isValid || decorators->elementSize == 0) {
        ZrCore_Array_Init(state,
                          decorators,
                          sizeof(SZrTypeDecoratorInfo),
                          ZrCore_Object_SuperArrayLength(decoratorArray) > 0
                              ? ZrCore_Object_SuperArrayLength(decoratorArray)
                              : ZR_PARSER_INITIAL_CAPACITY_TINY);
    }

    for (TZrSize decoratorIndex = 0;
         decoratorIndex < ZrCore_Object_SuperArrayLength(decoratorArray);
         decoratorIndex++) {
        SZrTypeValue key;
        const SZrTypeValue *decoratorNameValue;
        SZrTypeDecoratorInfo decoratorInfo;

        ZrCore_Value_InitAsInt(state, &key, (TZrInt64)decoratorIndex);
        decoratorNameValue = ZrCore_Object_GetValue(state, decoratorArray, &key);
        if (decoratorNameValue == ZR_NULL || decoratorNameValue->type != ZR_VALUE_TYPE_STRING ||
            decoratorNameValue->value.object == ZR_NULL) {
            continue;
        }

        ZrCore_Memory_RawSet(&decoratorInfo, 0, sizeof(decoratorInfo));
        decoratorInfo.name = ZR_CAST_STRING(state, decoratorNameValue->value.object);
        ZrCore_Array_Push(state, decorators, &decoratorInfo);
    }

    return ZR_TRUE;
}

static TZrBool import_append_member_decorator_names_from_function_constant(SZrState *state,
                                                                           SZrArray *decorators,
                                                                           const SZrFunction *function,
                                                                           TZrUInt32 constantIndex) {
    const SZrTypeValue *constantValue;

    if (state == ZR_NULL || decorators == ZR_NULL || function == ZR_NULL || function->constantValueList == ZR_NULL ||
        constantIndex >= function->constantValueLength) {
        return ZR_FALSE;
    }

    constantValue = &function->constantValueList[constantIndex];
    return import_append_decorator_names_from_constant_array(state, decorators, constantValue);
}

static TZrTypeId import_property_accessor_callable_type_id(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *accessor) {
    SZrInferredType returnType;
    TZrTypeId callableTypeId;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        accessor == ZR_NULL ||
        accessor->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE ||
        (accessor->parameterCount != ZR_MEMBER_PARAMETER_COUNT_UNKNOWN &&
         accessor->parameterTypes.length != accessor->parameterCount)) {
        return ZR_SEMANTIC_ID_INVALID;
    }
    if (accessor->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_GET) {
        if (accessor->hasStructuredReturnType) {
            ZrParser_InferredType_Copy(
                    cs->state,
                    &returnType,
                    &accessor->structuredReturnType);
        } else {
            if (accessor->returnTypeName == ZR_NULL ||
                !inferred_type_from_type_name(
                        cs,
                        accessor->returnTypeName,
                        &returnType)) {
                return ZR_SEMANTIC_ID_INVALID;
            }
        }
    } else {
        ZrParser_InferredType_Init(
                cs->state,
                &returnType,
                ZR_VALUE_TYPE_NULL);
    }
    callableTypeId = ZrParser_CanonicalType_FromFunctionSignature(
            cs->semanticContext,
            &accessor->parameterTypes,
            &accessor->parameterPassingModes,
            &returnType,
            accessor->receiverEffect,
            ZR_CANONICAL_CALLABLE_EFFECT_NONE);
    ZrParser_InferredType_Free(cs->state, &returnType);
    return callableTypeId;
}

static TZrBool import_property_parameter_name_and_type_match(
        SZrCompilerState *cs,
        const SZrTypeMemberInfo *accessor,
        TZrTypeId propertyTypeId,
        SZrString **outName) {
    SZrString **namePtr;
    SZrInferredType *type;
    TZrTypeId typeId;
    TZrSize parameterIndex;

    if (outName != ZR_NULL) {
        *outName = ZR_NULL;
    }
    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        accessor == ZR_NULL || outName == ZR_NULL ||
        accessor->parameterTypes.length == 0U ||
        accessor->parameterNames.length != accessor->parameterTypes.length) {
        return ZR_FALSE;
    }
    parameterIndex = accessor->parameterTypes.length - 1U;
    namePtr = (SZrString **)ZrCore_Array_Get(
            (SZrArray *)&accessor->parameterNames,
            parameterIndex);
    type = (SZrInferredType *)ZrCore_Array_Get(
            (SZrArray *)&accessor->parameterTypes,
            parameterIndex);
    if (namePtr == ZR_NULL || *namePtr == ZR_NULL || type == ZR_NULL) {
        return ZR_FALSE;
    }
    typeId = ZrParser_CanonicalType_FromInferred(cs->semanticContext, type);
    if (typeId == ZR_SEMANTIC_ID_INVALID || typeId != propertyTypeId) {
        return ZR_FALSE;
    }
    *outName = *namePtr;
    return ZR_TRUE;
}

/* The value parameter of a setter is implicit in the source, so the compiled function does not describe it.
 * Its type is the type of the property. */
static void import_describe_property_value_parameter(
        SZrCompilerState *cs,
        SZrTypeMemberInfo *accessor,
        const SZrInferredType *propertyType) {
    SZrInferredType valueType;
    SZrString *valueName;

    if (accessor == ZR_NULL || accessor->parameterCount != 1U ||
        accessor->parameterTypes.length != 0U || accessor->parameterNames.length != 0U) {
        return;
    }
    valueName = ZrCore_String_CreateFromNative(cs->state, "value");
    if (valueName == ZR_NULL) {
        return;
    }
    ZrParser_InferredType_Copy(cs->state, &valueType, propertyType);
    ZrCore_Array_Init(cs->state, &accessor->parameterTypes, sizeof(SZrInferredType), 1U);
    ZrCore_Array_Push(cs->state, &accessor->parameterTypes, &valueType);
    ZrCore_Array_Init(cs->state, &accessor->parameterNames, sizeof(SZrString *), 1U);
    ZrCore_Array_Push(cs->state, &accessor->parameterNames, &valueName);
}

static TZrBool import_publish_one_property_contract(
        SZrCompilerState *cs,
        SZrTypePrototypeInfo *prototype,
        SZrTypeMemberInfo *visible) {
    SZrTypeMemberInfo *getter = ZR_NULL;
    SZrTypeMemberInfo *setter = ZR_NULL;
    SZrTypeMemberInfo *initializer = ZR_NULL;
    SZrInferredType propertyType;
    SZrSemanticPropertyContract contract;
    SZrString *setterValueName = ZR_NULL;
    SZrString *initializerValueName = ZR_NULL;
    SZrFileRange unavailableRange;
    TZrTypeId propertyTypeId;
    EZrReferenceAccess referenceAccess;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        prototype == ZR_NULL || visible == ZR_NULL ||
        visible->memberType != ZR_AST_PROPERTY_DECLARATION ||
        visible->accessorRole != ZR_PROPERTY_ACCESSOR_ROLE_NONE ||
        visible->propertyIdentity == UINT32_MAX || visible->name == ZR_NULL ||
        visible->fieldTypeName == ZR_NULL) {
        return ZR_FALSE;
    }
    referenceAccess = visible->hasStructuredReturnType
                              ? visible->structuredReturnType.referenceAccess
                              : (EZrReferenceAccess)visible->metaType;
    if (referenceAccess > ZR_REFERENCE_ACCESS_READONLY) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U; index < prototype->members.length; index++) {
        SZrTypeMemberInfo *member = (SZrTypeMemberInfo *)ZrCore_Array_Get(
                &prototype->members,
                index);

        if (member == ZR_NULL || member == visible ||
            member->propertyIdentity != visible->propertyIdentity) {
            continue;
        }
        switch (member->accessorRole) {
            case ZR_PROPERTY_ACCESSOR_ROLE_GET:
                if (getter != ZR_NULL) {
                    return ZR_FALSE;
                }
                getter = member;
                break;
            case ZR_PROPERTY_ACCESSOR_ROLE_SET:
                if (setter != ZR_NULL) {
                    return ZR_FALSE;
                }
                setter = member;
                break;
            case ZR_PROPERTY_ACCESSOR_ROLE_INIT:
                if (initializer != ZR_NULL) {
                    return ZR_FALSE;
                }
                initializer = member;
                break;
            default:
                break;
        }
    }
    if (getter == ZR_NULL && setter == ZR_NULL && initializer == ZR_NULL) {
        return ZR_FALSE;
    }
    if (visible->hasStructuredReturnType) {
        ZrParser_InferredType_Copy(
                cs->state, &propertyType, &visible->structuredReturnType);
    } else {
        if (!inferred_type_from_type_name(
                    cs, visible->fieldTypeName, &propertyType)) {
            return ZR_FALSE;
        }
        propertyType.referenceAccess = referenceAccess;
    }
    propertyTypeId = ZrParser_CanonicalType_FromInferred(
            cs->semanticContext,
            &propertyType);
    import_describe_property_value_parameter(cs, setter, &propertyType);
    import_describe_property_value_parameter(cs, initializer, &propertyType);
    if (!visible->hasStructuredReturnType && referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        /* The compiler reads or changes the value through this reference. */
        ZrParser_InferredType_Copy(cs->state, &visible->structuredReturnType, &propertyType);
        visible->hasStructuredReturnType = ZR_TRUE;
    }
    ZrParser_InferredType_Free(cs->state, &propertyType);
    if (propertyTypeId == ZR_SEMANTIC_ID_INVALID ||
        (setter != ZR_NULL &&
         !import_property_parameter_name_and_type_match(
                 cs,
                 setter,
                 propertyTypeId,
                 &setterValueName)) ||
        (initializer != ZR_NULL &&
         !import_property_parameter_name_and_type_match(
                 cs,
                 initializer,
                 propertyTypeId,
                 &initializerValueName))) {
        return ZR_FALSE;
    }

    ZrCore_Memory_RawSet(&contract, 0, sizeof(contract));
    ZrCore_Memory_RawSet(&unavailableRange, 0, sizeof(unavailableRange));
    contract.propertyTypeId = propertyTypeId;
    contract.getterCallableTypeId = getter != ZR_NULL
                                            ? import_property_accessor_callable_type_id(
                                                      cs,
                                                      getter)
                                            : ZR_SEMANTIC_ID_INVALID;
    contract.setterCallableTypeId = setter != ZR_NULL
                                            ? import_property_accessor_callable_type_id(
                                                      cs,
                                                      setter)
                                            : ZR_SEMANTIC_ID_INVALID;
    contract.initializerCallableTypeId =
            initializer != ZR_NULL
                    ? import_property_accessor_callable_type_id(cs, initializer)
                    : ZR_SEMANTIC_ID_INVALID;
    if ((getter != ZR_NULL &&
         contract.getterCallableTypeId == ZR_SEMANTIC_ID_INVALID) ||
        (setter != ZR_NULL &&
         contract.setterCallableTypeId == ZR_SEMANTIC_ID_INVALID) ||
        (initializer != ZR_NULL &&
         contract.initializerCallableTypeId == ZR_SEMANTIC_ID_INVALID)) {
        return ZR_FALSE;
    }

    contract.propertySymbolId = ZrParser_Semantic_RegisterSymbol(
            cs->semanticContext,
            visible->name,
            ZR_SEMANTIC_SYMBOL_KIND_PROPERTY,
            propertyTypeId,
            ZR_SEMANTIC_ID_INVALID,
            ZR_NULL,
            unavailableRange);
    contract.getterSymbolId = getter != ZR_NULL
                                      ? ZrParser_Semantic_RegisterSymbol(
                                                cs->semanticContext,
                                                getter->name,
                                                ZR_SEMANTIC_SYMBOL_KIND_FUNCTION,
                                                contract.getterCallableTypeId,
                                                ZR_SEMANTIC_ID_INVALID,
                                                ZR_NULL,
                                                unavailableRange)
                                      : ZR_SEMANTIC_ID_INVALID;
    contract.setterSymbolId = setter != ZR_NULL
                                      ? ZrParser_Semantic_RegisterSymbol(
                                                cs->semanticContext,
                                                setter->name,
                                                ZR_SEMANTIC_SYMBOL_KIND_FUNCTION,
                                                contract.setterCallableTypeId,
                                                ZR_SEMANTIC_ID_INVALID,
                                                ZR_NULL,
                                                unavailableRange)
                                      : ZR_SEMANTIC_ID_INVALID;
    contract.initializerSymbolId =
            initializer != ZR_NULL
                    ? ZrParser_Semantic_RegisterSymbol(
                              cs->semanticContext,
                              initializer->name,
                              ZR_SEMANTIC_SYMBOL_KIND_FUNCTION,
                              contract.initializerCallableTypeId,
                              ZR_SEMANTIC_ID_INVALID,
                              ZR_NULL,
                              unavailableRange)
                    : ZR_SEMANTIC_ID_INVALID;
    contract.setterValueSymbolId =
            setter != ZR_NULL
                    ? ZrParser_Semantic_RegisterSymbol(
                              cs->semanticContext,
                              setterValueName,
                              ZR_SEMANTIC_SYMBOL_KIND_PARAMETER,
                              propertyTypeId,
                              ZR_SEMANTIC_ID_INVALID,
                              ZR_NULL,
                              unavailableRange)
                    : ZR_SEMANTIC_ID_INVALID;
    contract.initializerValueSymbolId =
            initializer != ZR_NULL
                    ? ZrParser_Semantic_RegisterSymbol(
                              cs->semanticContext,
                              initializerValueName,
                              ZR_SEMANTIC_SYMBOL_KIND_PARAMETER,
                              propertyTypeId,
                              ZR_SEMANTIC_ID_INVALID,
                              ZR_NULL,
                              unavailableRange)
                    : ZR_SEMANTIC_ID_INVALID;
    if (contract.propertySymbolId == ZR_SEMANTIC_ID_INVALID ||
        (getter != ZR_NULL &&
         contract.getterSymbolId == ZR_SEMANTIC_ID_INVALID) ||
        (setter != ZR_NULL &&
         (contract.setterSymbolId == ZR_SEMANTIC_ID_INVALID ||
          contract.setterValueSymbolId == ZR_SEMANTIC_ID_INVALID)) ||
        (initializer != ZR_NULL &&
         (contract.initializerSymbolId == ZR_SEMANTIC_ID_INVALID ||
          contract.initializerValueSymbolId == ZR_SEMANTIC_ID_INVALID))) {
        return ZR_FALSE;
    }

    contract.access = visible->accessModifier;
    contract.getterAccess = getter != ZR_NULL
                                    ? getter->accessModifier
                                    : visible->accessModifier;
    contract.setterAccess = setter != ZR_NULL
                                    ? setter->accessModifier
                                    : visible->accessModifier;
    contract.initializerAccess = initializer != ZR_NULL
                                         ? initializer->accessModifier
                                         : visible->accessModifier;
    contract.modifierFlags = visible->modifierFlags;
    contract.referenceAccess = referenceAccess;
    contract.exportsWritableRef =
            visible->exportsWritableRef || visible->isMetaMethod;
    contract.isStatic = visible->isStatic;
    contract.receiverEffect = visible->isStatic
                                      ? ZR_CANONICAL_RECEIVER_NONE
                                      : (contract.referenceAccess ==
                                                         ZR_REFERENCE_ACCESS_WRITABLE
                                                 ? ZR_CANONICAL_RECEIVER_MUTABLE
                                                 : ZR_CANONICAL_RECEIVER_READONLY);
    contract.declarationRange = unavailableRange;
    contract.selectionRange = unavailableRange;
    if (!ZrParser_Semantic_PublishPropertyContract(
                cs->semanticContext,
                &contract)) {
        return ZR_FALSE;
    }

    visible->symbolId = contract.propertySymbolId;
    visible->propertySymbolId = contract.propertySymbolId;
    visible->propertyValueTypeId = propertyTypeId;
    visible->getterAccessorSymbolId = contract.getterSymbolId;
    visible->setterAccessorSymbolId = contract.setterSymbolId;
    visible->initAccessorSymbolId = contract.initializerSymbolId;
    visible->receiverEffect = contract.receiverEffect;
    visible->exportsWritableRef = contract.exportsWritableRef;
    visible->isMetaMethod = ZR_FALSE;
    if (getter != ZR_NULL) {
        getter->symbolId = contract.getterSymbolId;
        getter->propertySymbolId = contract.propertySymbolId;
        getter->propertyValueTypeId = propertyTypeId;
    }
    if (setter != ZR_NULL) {
        setter->symbolId = contract.setterSymbolId;
        setter->propertySymbolId = contract.propertySymbolId;
        setter->propertyValueTypeId = propertyTypeId;
    }
    if (initializer != ZR_NULL) {
        initializer->symbolId = contract.initializerSymbolId;
        initializer->propertySymbolId = contract.propertySymbolId;
        initializer->propertyValueTypeId = propertyTypeId;
    }
    return ZR_TRUE;
}

void type_inference_publish_property_contracts(
        SZrCompilerState *cs,
        SZrTypePrototypeInfo *prototype) {
    if (cs == ZR_NULL || prototype == ZR_NULL) {
        return;
    }
    for (TZrSize index = 0U; index < prototype->members.length; index++) {
        SZrTypeMemberInfo *member = (SZrTypeMemberInfo *)ZrCore_Array_Get(
                &prototype->members,
                index);
        if (member != ZR_NULL &&
            member->memberType == ZR_AST_PROPERTY_DECLARATION &&
            member->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_NONE) {
            (void)import_publish_one_property_contract(
                    cs,
                    prototype,
                    member);
        }
    }
}

/* Keep the export spelling on the module. A second provider must not reuse
 * the first provider's prototype, even if it is still an empty stub. */
static SZrString *import_prototype_key(SZrCompilerState *cs, SZrString *moduleName, SZrString *name,
                                       EZrObjectPrototypeType type) {
    SZrTypePrototypeInfo *existing;
    SZrString *prefix;
    if (type != ZR_OBJECT_PROTOTYPE_TYPE_CLASS || moduleName == ZR_NULL || name == ZR_NULL) return name;
    existing = find_registered_type_prototype_inference_exact_only(cs, name);
    if (existing == ZR_NULL || existing->importModuleName == ZR_NULL ||
        ZrCore_String_Equal(existing->importModuleName, moduleName)) return name;
    prefix = ZrCore_String_ConcatStringAndNative(cs->state, moduleName, ".", 1u, ZR_TRUE);
    return prefix != ZR_NULL ? ZrCore_String_ConcatPair(cs->state, prefix, name) : ZR_NULL;
}

static TZrBool register_runtime_prototypes(
        SZrCompilerState *cs,
        const SZrFunction *function,
        SZrString *moduleName,
        SZrTypePrototypeInfo *modulePrototype) {
    const TZrByte *currentPos;
    TZrSize remainingDataSize;
    TZrUInt32 prototypeCount;

    if (cs == ZR_NULL || function == ZR_NULL) {
        return ZR_FALSE;
    }
    if (function->prototypeData == ZR_NULL ||
        function->prototypeDataLength <= sizeof(TZrUInt32) ||
        function->prototypeCount == 0) {
        return ZR_TRUE;
    }

    prototypeCount = function->prototypeCount;
    currentPos = function->prototypeData + sizeof(TZrUInt32);
    remainingDataSize = function->prototypeDataLength - sizeof(TZrUInt32);
    for (TZrUInt32 index = 0; index < prototypeCount; index++) {
        const SZrCompiledPrototypeInfo *protoInfo;
        TZrSize currentPrototypeSize;
        TZrUInt32 inheritsCount;
        TZrUInt32 membersCount;
        TZrUInt32 decoratorsCount;
        SZrString *prototypeName;
        SZrTypePrototypeInfo *existingPrototype;
        SZrTypePrototypeInfo typePrototype;
        TZrBool mergeImportedPlaceholder;

        if (remainingDataSize < sizeof(SZrCompiledPrototypeInfo)) {
            return ZR_FALSE;
        }

        protoInfo = (const SZrCompiledPrototypeInfo *)currentPos;
        inheritsCount = protoInfo->inheritsCount;
        membersCount = protoInfo->membersCount;
        decoratorsCount = protoInfo->decoratorsCount;
        currentPrototypeSize = sizeof(SZrCompiledPrototypeInfo) +
                               inheritsCount * sizeof(TZrUInt32) +
                               decoratorsCount * sizeof(TZrUInt32) +
                               membersCount * sizeof(SZrCompiledMemberInfo);
        if (remainingDataSize < currentPrototypeSize) {
            return ZR_FALSE;
        }

        SZrString *exportName = function_constant_string(cs->state, function, protoInfo->nameStringIndex);
        prototypeName = import_prototype_key(cs, moduleName, exportName, (EZrObjectPrototypeType)protoInfo->type);
        if (exportName != ZR_NULL && prototypeName == ZR_NULL) return ZR_FALSE;
        existingPrototype = prototypeName != ZR_NULL
                                    ? find_registered_type_prototype_inference_exact_only(
                                              cs,
                                              prototypeName)
                                    : ZR_NULL;
        mergeImportedPlaceholder =
                existingPrototype != ZR_NULL &&
                existingPrototype->isImportedNative &&
                existingPrototype->members.length == 0U;
        if ((protoInfo->modifierFlags &
             ZR_TYPE_MODIFIER_FLAG_IMPORTED_LAYOUT_ONLY) == 0u &&
            prototypeName != ZR_NULL &&
            !compiler_generic_import_builds_instance(cs, moduleName, exportName) &&
            (existingPrototype == ZR_NULL || mergeImportedPlaceholder)) {
            const TZrUInt32 *prototypeDecoratorIndices =
                    (const TZrUInt32 *)(currentPos + sizeof(SZrCompiledPrototypeInfo) +
                                        inheritsCount * sizeof(TZrUInt32));
            if (mergeImportedPlaceholder) {
                typePrototype = *existingPrototype;
                typePrototype.name = prototypeName;
                typePrototype.type = (EZrObjectPrototypeType)protoInfo->type;
                typePrototype.extendsTypeName = ZR_NULL;
                typePrototype.inherits.length = 0U;
                typePrototype.implements.length = 0U;
                typePrototype.genericParameters.length = 0U;
                typePrototype.decorators.length = 0U;
                typePrototype.members.length = 0U;
                typePrototype.hasDecoratorMetadata = ZR_FALSE;
                ZrCore_Value_ResetAsNull(
                        &typePrototype.decoratorMetadataValue);
            } else {
                import_type_prototype_init(
                        cs->state,
                        &typePrototype,
                        prototypeName,
                        (EZrObjectPrototypeType)protoInfo->type);
            }
            typePrototype.accessModifier = (EZrAccessModifier)protoInfo->accessModifier;
            if (moduleName != ZR_NULL) typePrototype.importModuleName = moduleName;
            typePrototype.protocolMask = protoInfo->protocolMask;
            typePrototype.modifierFlags = protoInfo->modifierFlags;
            typePrototype.nextVirtualSlotIndex = protoInfo->nextVirtualSlotIndex;
            typePrototype.nextPropertyIdentity = protoInfo->nextPropertyIdentity;
            typePrototype.layoutByteSize = protoInfo->layoutByteSize;
            typePrototype.layoutByteAlign = protoInfo->layoutByteAlign;
            if (protoInfo->hasDecoratorMetadata &&
                protoInfo->decoratorMetadataConstantIndex < function->constantValueLength) {
                typePrototype.decoratorMetadataValue = function->constantValueList[protoInfo->decoratorMetadataConstantIndex];
                typePrototype.hasDecoratorMetadata = ZR_TRUE;
                if (!compiler_generic_import_parameters(cs, &typePrototype)) {
                    return ZR_FALSE;
                }
            }

            if (inheritsCount > 0) {
                const TZrUInt32 *inheritIndices =
                        (const TZrUInt32 *)(currentPos + sizeof(SZrCompiledPrototypeInfo));
                for (TZrUInt32 inheritIndex = 0; inheritIndex < inheritsCount; inheritIndex++) {
                    SZrString *inheritTypeName =
                            function_constant_string(cs->state, function, inheritIndices[inheritIndex]);
                    if (inheritTypeName != ZR_NULL) {
                        ZrCore_Array_Push(cs->state, &typePrototype.inherits, &inheritTypeName);
                        if (typePrototype.extendsTypeName == ZR_NULL) {
                            typePrototype.extendsTypeName = inheritTypeName;
                        }
                    }
                }
            }
            import_metadata_apply_default_builtin_root(cs->state,
                                                       &typePrototype,
                                                       (EZrObjectPrototypeType)protoInfo->type);

            if (decoratorsCount > 0) {
                for (TZrUInt32 decoratorIndex = 0; decoratorIndex < decoratorsCount; decoratorIndex++) {
                    SZrTypeDecoratorInfo decoratorInfo;
                    SZrString *decoratorName =
                            function_constant_string(cs->state, function, prototypeDecoratorIndices[decoratorIndex]);

                    if (decoratorName == ZR_NULL) {
                        continue;
                    }

                    ZrCore_Memory_RawSet(&decoratorInfo, 0, sizeof(decoratorInfo));
                    decoratorInfo.name = decoratorName;
                    ZrCore_Array_Push(cs->state, &typePrototype.decorators, &decoratorInfo);
                }
            }

            if (membersCount > 0) {
                const SZrCompiledMemberInfo *memberInfos = (const SZrCompiledMemberInfo *)(currentPos +
                                                                                           sizeof(SZrCompiledPrototypeInfo) +
                                                                                           inheritsCount * sizeof(TZrUInt32) +
                                                                                           decoratorsCount * sizeof(TZrUInt32));
                for (TZrUInt32 memberIndex = 0; memberIndex < membersCount; memberIndex++) {
                    const SZrCompiledMemberInfo *compiledMember = &memberInfos[memberIndex];
                    SZrTypeMemberInfo memberInfo;
                    TZrBool memberHasReceiver;

                    ZrCore_Memory_RawSet(&memberInfo, 0, sizeof(memberInfo));
                    memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
                    ZrCore_Array_Construct(&memberInfo.parameterTypes);
                    ZrCore_Array_Construct(&memberInfo.parameterNames);
                    ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
                    ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
                    ZrCore_Array_Construct(&memberInfo.genericParameters);
                    ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
                    ZrCore_Array_Construct(&memberInfo.decorators);
                    ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
                    memberInfo.propertySymbolId = ZR_SEMANTIC_ID_INVALID;
                    memberInfo.propertyValueTypeId = ZR_SEMANTIC_ID_INVALID;
                    memberInfo.getterAccessorSymbolId = ZR_SEMANTIC_ID_INVALID;
                    memberInfo.setterAccessorSymbolId = ZR_SEMANTIC_ID_INVALID;
                    memberInfo.initAccessorSymbolId = ZR_SEMANTIC_ID_INVALID;
                    memberInfo.memberType = (EZrAstNodeType)compiledMember->memberType;
                    memberInfo.name = member_row_string(cs->state, function, compiledMember->nameStringIndex);
                    memberInfo.accessModifier = (EZrAccessModifier)compiledMember->accessModifier;
                    memberInfo.isStatic = compiledMember->isStatic ? ZR_TRUE : ZR_FALSE;
                    memberInfo.isConst = compiledMember->isConst ? ZR_TRUE : ZR_FALSE;
                    memberInfo.fieldTypeName =
                            member_row_string(cs->state, function, compiledMember->fieldTypeNameStringIndex);
                    memberInfo.fieldOffset = compiledMember->fieldOffset;
                    memberInfo.fieldSize = compiledMember->fieldSize;
                    memberInfo.isMetaMethod = compiledMember->isMetaMethod ? ZR_TRUE : ZR_FALSE;
                    memberInfo.metaType = (EZrMetaType)compiledMember->metaType;
                    memberHasReceiver =
                            (TZrBool)(memberInfo.isMetaMethod ||
                                     memberInfo.memberType == ZR_AST_CLASS_METHOD ||
                                     memberInfo.memberType == ZR_AST_STRUCT_METHOD ||
                                     memberInfo.memberType ==
                                             ZR_AST_INTERFACE_METHOD_SIGNATURE);
                    memberInfo.receiverEffect =
                            !memberHasReceiver || memberInfo.isStatic ||
                                    (memberInfo.isMetaMethod &&
                                     memberInfo.metaType == ZR_META_CONSTRUCTOR)
                                    ? ZR_CANONICAL_RECEIVER_NONE
                                    : (memberInfo.isConst
                                               ? ZR_CANONICAL_RECEIVER_READONLY
                                               : ZR_CANONICAL_RECEIVER_MUTABLE);
                    memberInfo.functionConstantIndex = compiledMember->functionConstantIndex;
                    memberInfo.parameterCount = compiledMember->parameterCount;
                    memberInfo.returnTypeName = member_row_string(cs->state,
                                                                         function,
                                                                         compiledMember->returnTypeNameStringIndex);
                    memberInfo.reservedRemovedUsingManaged = ZR_FALSE;
                    memberInfo.ownershipQualifier = (EZrOwnershipQualifier)compiledMember->ownershipQualifier;
                    memberInfo.callsClose = compiledMember->callsClose ? ZR_TRUE : ZR_FALSE;
                    memberInfo.callsDestructor = compiledMember->callsDestructor ? ZR_TRUE : ZR_FALSE;
                    memberInfo.declarationOrder = compiledMember->declarationOrder;
                    memberInfo.contractRole = compiledMember->contractRole;
                    memberInfo.modifierFlags = compiledMember->modifierFlags;
                    memberInfo.ownerTypeName = member_row_string(
                            cs->state,
                            function,
                            compiledMember->ownerTypeNameStringIndex);
                    memberInfo.baseDefinitionOwnerTypeName =
                            member_row_string(
                                    cs->state,
                                    function,
                                    compiledMember->baseDefinitionOwnerTypeNameStringIndex);
                    if (prototypeName != exportName) {
                        if (memberInfo.ownerTypeName != ZR_NULL && ZrCore_String_Equal(memberInfo.ownerTypeName, exportName))
                            memberInfo.ownerTypeName = prototypeName;
                        if (memberInfo.baseDefinitionOwnerTypeName != ZR_NULL &&
                            ZrCore_String_Equal(memberInfo.baseDefinitionOwnerTypeName, exportName))
                            memberInfo.baseDefinitionOwnerTypeName = prototypeName;
                    }
                    memberInfo.baseDefinitionName = member_row_string(
                            cs->state,
                            function,
                            compiledMember->baseDefinitionNameStringIndex);
                    memberInfo.virtualSlotIndex = compiledMember->virtualSlotIndex;
                    memberInfo.interfaceContractSlot =
                            compiledMember->interfaceContractSlot;
                    memberInfo.propertyIdentity = compiledMember->propertyIdentity;
                    memberInfo.accessorRole =
                            (EZrPropertyAccessorRole)compiledMember->accessorRole;
                    if (compiledMember->hasDecoratorMetadata &&
                        compiledMember->decoratorMetadataConstantIndex < function->constantValueLength) {
                        memberInfo.decoratorMetadataValue =
                                function->constantValueList[compiledMember->decoratorMetadataConstantIndex];
                        memberInfo.hasDecoratorMetadata = ZR_TRUE;
                    }
                    if (compiledMember->hasDecoratorNames) {
                        import_append_member_decorator_names_from_function_constant(cs->state,
                                                                                   &memberInfo.decorators,
                                                                                   function,
                                                                                   compiledMember->decoratorNamesConstantIndex);
                    }
                    {
                        const SZrFunction *metadataFunction =
                                resolve_runtime_member_metadata_function(cs->state,
                                                                         function,
                                                                         compiledMember,
                                                                         &memberInfo);
                        if (metadataFunction != ZR_NULL) {
                            import_copy_runtime_parameter_metadata(cs, &memberInfo, metadataFunction);
                        }
                    }
                    import_call_binding_method(&memberInfo, function);
                    ZrCore_Array_Push(cs->state, &typePrototype.members, &memberInfo);
                }
            }

            type_inference_publish_property_contracts(cs, &typePrototype);
            if (moduleName != ZR_NULL && (!compiler_struct_register_imported_definition(cs, &typePrototype) ||
                                          !compiler_union_register_imported_declaration(cs, &typePrototype))) {
                return ZR_FALSE;
            }

            register_imported_type_name(cs, prototypeName);
            if (modulePrototype != ZR_NULL && typePrototype.type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE) {
                import_add_field_member(cs->state, modulePrototype, exportName, prototypeName, ZR_TRUE,
                                        ZR_MODULE_EXPORT_KIND_TYPE, ZR_MODULE_EXPORT_READY_DECLARATION);
            }
            if (mergeImportedPlaceholder) {
                *existingPrototype = typePrototype;
            } else {
                ZrCore_Array_Push(
                        cs->state,
                        &cs->typePrototypes,
                        &typePrototype);
            }
        }

        currentPos += currentPrototypeSize;
        remainingDataSize -= currentPrototypeSize;
    }

    return ZR_TRUE;
}

TZrBool ZrParser_TypeInference_RegisterRuntimePrototypes(SZrCompilerState *cs, const SZrFunction *function) {
    return register_runtime_prototypes(cs, function, ZR_NULL, ZR_NULL);
}

static TZrBool register_runtime_import_metadata(SZrCompilerState *cs,
                                                SZrString *moduleName,
                                                const SZrFunction *function) {
    SZrTypePrototypeInfo modulePrototype;

    if (cs == ZR_NULL || moduleName == ZR_NULL || function == ZR_NULL) {
        return ZR_FALSE;
    }

    import_type_prototype_init(cs->state, &modulePrototype, moduleName, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    modulePrototype.importModuleName = moduleName;
    import_metadata_apply_default_builtin_root(cs->state, &modulePrototype, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    import_metadata_apply_default_builtin_root(cs->state, &modulePrototype, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    if (!register_runtime_prototypes(cs, function, moduleName, &modulePrototype)) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0; index < function->typedExportedSymbolLength; index++) {
        const SZrFunctionTypedExportSymbol *symbol = &function->typedExportedSymbols[index];

        if (symbol->name == ZR_NULL) {
            continue;
        }

        if (symbol->symbolKind == ZR_FUNCTION_TYPED_SYMBOL_FUNCTION) {
            import_add_function_member_from_symbol(cs, &modulePrototype, symbol, function);
        } else {
            import_add_field_member_with_metadata(cs->state,
                                                  &modulePrototype,
                                                  symbol->name,
                                                  typed_type_ref_to_type_name(cs, &symbol->valueType),
                                                  ZR_TRUE,
                                                  (EZrModuleExportKind)symbol->exportKind,
                                                  (EZrModuleExportReadiness)symbol->readiness,
                                                  symbol->metadataToken,
                                                  symbol->signatureToken,
                                                  symbol->signatureBlobOffset,
                                                  symbol->signatureBlobLength,
                                                  symbol->signatureHash);
        }
    }

    register_imported_type_name(cs, moduleName);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &modulePrototype);
    return ZR_TRUE;
}

static void import_metadata_update_summary_module_signature_hash(SZrCompilerState *cs,
                                                                 SZrString *moduleName,
                                                                 const SZrFunction *function) {
    SZrParserModuleInitSummary *summary;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->state->global == ZR_NULL ||
        moduleName == ZR_NULL || function == ZR_NULL || function->moduleSignatureHash == 0u) {
        return;
    }

    summary = (SZrParserModuleInitSummary *)ZrParser_ModuleInitAnalysis_FindSummary(cs->state->global, moduleName);
    if (summary != ZR_NULL) {
        summary->moduleSignatureHash = function->moduleSignatureHash;
    }
}

static void register_import_type_prototype_stub(SZrCompilerState *cs,
                                                SZrTypePrototypeInfo *modulePrototype,
                                                SZrString *moduleName,
                                                SZrString *exportName,
                                                EZrObjectPrototypeType type) {
    SZrTypePrototypeInfo typePrototype;
    SZrString *typeName;

    if (cs == ZR_NULL || modulePrototype == ZR_NULL || moduleName == ZR_NULL || exportName == ZR_NULL) return;
    typeName = import_prototype_key(cs, moduleName, exportName, type);
    if (typeName == ZR_NULL || find_registered_type_prototype_inference_exact_only(cs, typeName) != ZR_NULL) {
        return;
    }

    import_type_prototype_init(cs->state, &typePrototype, typeName, type);
    typePrototype.importModuleName = moduleName;
    import_metadata_apply_default_builtin_root(cs->state, &typePrototype, type);
    register_imported_type_name(cs, typeName);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &typePrototype);
    import_add_field_member(cs->state,
                            modulePrototype,
                            exportName,
                            typeName,
                            ZR_TRUE,
                            ZR_MODULE_EXPORT_KIND_TYPE,
                            ZR_MODULE_EXPORT_READY_DECLARATION);
}

static TZrBool register_binary_import_metadata(SZrCompilerState *cs,
                                               SZrString *moduleName,
                                               const SZrIoFunction *function) {
    SZrTypePrototypeInfo modulePrototype;

    if (cs == ZR_NULL || moduleName == ZR_NULL || function == ZR_NULL) {
        return ZR_FALSE;
    }

    import_type_prototype_init(cs->state, &modulePrototype, moduleName, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    modulePrototype.importModuleName = moduleName;
    import_metadata_apply_default_builtin_root(cs->state, &modulePrototype, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    for (TZrSize index = 0; index < function->typedExportedSymbolsLength; index++) {
        const SZrIoFunctionTypedExportSymbol *symbol = &function->typedExportedSymbols[index];

        if (symbol->name == ZR_NULL) {
            continue;
        }

        if (symbol->symbolKind == ZR_FUNCTION_TYPED_SYMBOL_FUNCTION) {
            import_add_function_member_from_io_symbol(cs, &modulePrototype, symbol, function);
        } else {
            import_add_field_member_with_metadata(cs->state,
                                                  &modulePrototype,
                                                  symbol->name,
                                                  io_typed_type_ref_to_type_name(cs, &symbol->valueType),
                                                  ZR_TRUE,
                                                  (EZrModuleExportKind)symbol->exportKind,
                                                  (EZrModuleExportReadiness)symbol->readiness,
                                                  symbol->metadataToken,
                                                  symbol->signatureToken,
                                                  symbol->signatureBlobOffset,
                                                  symbol->signatureBlobLength,
                                                  symbol->signatureHash);
        }
    }

    if (function->classes != ZR_NULL) {
        for (TZrSize index = 0; index < function->classesLength; index++) {
            register_import_type_prototype_stub(cs, &modulePrototype, moduleName,
                                                function->classes[index].name, ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        }
    }
    if (function->structs != ZR_NULL) {
        for (TZrSize index = 0; index < function->structsLength; index++) {
            register_import_type_prototype_stub(cs, &modulePrototype, moduleName,
                                                function->structs[index].name, ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
        }
    }

    register_imported_type_name(cs, moduleName);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &modulePrototype);
    return ZR_TRUE;
}

static TZrBool register_summary_import_metadata(SZrCompilerState *cs,
                                                SZrString *moduleName,
                                                const SZrParserModuleInitSummary *summary) {
    SZrTypePrototypeInfo modulePrototype;
    TZrSize index;

    if (cs == ZR_NULL || moduleName == ZR_NULL || summary == ZR_NULL) {
        return ZR_FALSE;
    }

    import_type_prototype_init(cs->state, &modulePrototype, moduleName, ZR_OBJECT_PROTOTYPE_TYPE_MODULE);
    for (index = 0; index < summary->exports.length; ++index) {
        const SZrModuleInitExportInfo *exportInfo =
                (const SZrModuleInitExportInfo *)ZrCore_Array_Get((SZrArray *)&summary->exports, index);

        if (exportInfo == ZR_NULL || exportInfo->name == ZR_NULL) {
            continue;
        }

        if (exportInfo->symbolKind == ZR_FUNCTION_TYPED_SYMBOL_FUNCTION) {
            SZrTypeMemberInfo memberInfo;
            ZrCore_Memory_RawSet(&memberInfo, 0, sizeof(memberInfo));
            memberInfo.minArgumentCount = ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
            ZrCore_Array_Construct(&memberInfo.parameterTypes);
            ZrCore_Array_Construct(&memberInfo.parameterNames);
            ZrCore_Array_Construct(&memberInfo.parameterHasDefaultValues);
            ZrCore_Array_Construct(&memberInfo.parameterDefaultValues);
            ZrCore_Array_Construct(&memberInfo.genericParameters);
            ZrCore_Array_Construct(&memberInfo.parameterPassingModes);
            ZrCore_Array_Construct(&memberInfo.decorators);
            ZrCore_Value_ResetAsNull(&memberInfo.decoratorMetadataValue);
            memberInfo.memberType = ZR_AST_CLASS_METHOD;
            memberInfo.name = exportInfo->name;
            memberInfo.accessModifier = (EZrAccessModifier)exportInfo->accessModifier;
            memberInfo.isStatic = ZR_TRUE;
            memberInfo.parameterCount = exportInfo->parameterCount;
            memberInfo.returnTypeName = typed_type_ref_to_type_name(cs, &exportInfo->valueType);
            if (return_type_name_is_incomplete(exportInfo->valueType.baseType, exportInfo->valueType.isNullable, exportInfo->valueType.isArray)) {
                function_typed_type_ref_to_inferred(cs, &exportInfo->valueType,
                        &memberInfo.structuredReturnType);
                memberInfo.hasStructuredReturnType = ZR_TRUE;
            }
            memberInfo.ownerTypeName = modulePrototype.name;
            memberInfo.baseDefinitionOwnerTypeName = modulePrototype.name;
            memberInfo.baseDefinitionName = exportInfo->name;
            memberInfo.moduleExportKind = (EZrModuleExportKind)exportInfo->exportKind;
            memberInfo.moduleExportReadiness = (EZrModuleExportReadiness)exportInfo->readiness;
            memberInfo.metadataToken = exportInfo->metadataToken;
            memberInfo.signatureToken = exportInfo->signatureToken;
            memberInfo.signatureHash = exportInfo->signatureHash;
            memberInfo.declarationRange.start.line =
                    (TZrInt32)exportInfo->lineInSourceStart;
            memberInfo.declarationRange.start.column =
                    (TZrInt32)exportInfo->columnInSourceStart;
            memberInfo.declarationRange.end.line =
                    (TZrInt32)exportInfo->lineInSourceEnd;
            memberInfo.declarationRange.end.column =
                    (TZrInt32)exportInfo->columnInSourceEnd;
            memberInfo.hasDeclarationRange =
                    exportInfo->lineInSourceEnd > exportInfo->lineInSourceStart ||
                    (exportInfo->lineInSourceEnd == exportInfo->lineInSourceStart &&
                     exportInfo->columnInSourceEnd > exportInfo->columnInSourceStart);
            if (exportInfo->parameterCount > 0 && exportInfo->parameterTypes != ZR_NULL) {
                ZrCore_Array_Init(cs->state,
                                  &memberInfo.parameterTypes,
                                  sizeof(SZrInferredType),
                                  exportInfo->parameterCount);
                for (TZrUInt32 paramIndex = 0; paramIndex < exportInfo->parameterCount; ++paramIndex) {
                    SZrInferredType paramType;
                    ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
                    function_typed_type_ref_to_inferred(cs, &exportInfo->parameterTypes[paramIndex], &paramType);
                    ZrCore_Array_Push(cs->state, &memberInfo.parameterTypes, &paramType);
                }
            }
            ZrCore_Array_Push(cs->state, &modulePrototype.members, &memberInfo);
        } else if (exportInfo->exportKind == ZR_MODULE_EXPORT_KIND_TYPE) {
            register_import_type_prototype_stub(cs, &modulePrototype, moduleName, exportInfo->name,
                                                (EZrObjectPrototypeType)exportInfo->prototypeType);
        } else {
            import_add_field_member_with_metadata(cs->state,
                                                  &modulePrototype,
                                                  exportInfo->name,
                                                  typed_type_ref_to_type_name(cs, &exportInfo->valueType),
                                                  ZR_TRUE,
                                                  (EZrModuleExportKind)exportInfo->exportKind,
                                                  (EZrModuleExportReadiness)exportInfo->readiness,
                                                  exportInfo->metadataToken,
                                                  exportInfo->signatureToken,
                                                  0,
                                                  0,
                                                  exportInfo->signatureHash);
        }
    }

    register_imported_type_name(cs, moduleName);
    ZrCore_Array_Push(cs->state, &cs->typePrototypes, &modulePrototype);
    return ZR_TRUE;
}

TZrBool ensure_import_module_compile_info(SZrCompilerState *cs, SZrString *moduleName) {
    SZrGlobalState *global;
    TZrNativeString moduleNameText;
    TZrSize moduleNameLength;
    SZrIo io;
    TZrBool loaderSuccess;
    TZrBool pushedImportStack = ZR_FALSE;
    TZrBool result = ZR_FALSE;
    SZrImportReuseScope reuseScope;
    const SZrFunction *reusedFunction;
    SZrFunction *finishedFunction = ZR_NULL;
    TZrUInt64 sourceHash = 0u;
    TZrSize sourceLength = 0u;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->state->global == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    import_metadata_trace("ensure import compile info enter module=%p", (void *)moduleName);

    if (find_registered_type_prototype_inference_exact_only(cs, moduleName) != ZR_NULL) {
        import_metadata_trace("ensure import compile info hit registered prototype");
        return ZR_TRUE;
    }

    if (ensure_native_module_compile_info(cs, moduleName)) {
        const SZrParserModuleInitSummary *summary =
                ZrParser_ModuleInitAnalysis_FindSummary(cs->state->global, moduleName);
        if (find_registered_type_prototype_inference_exact_only(cs, moduleName) != ZR_NULL ||
                !import_compile_info_stack_contains(cs->state->global, moduleName) ||
                summary == ZR_NULL || !summary->hasPrescan || summary->isBinary ||
                ZrLibrary_NativeRegistry_FindModule(cs->state->global,
                        import_metadata_string_text(moduleName)) != ZR_NULL) {
            import_metadata_trace("ensure import compile info satisfied by native module");
            return ZR_TRUE;
        }
    }

    if (import_compile_info_stack_contains(cs->state->global, moduleName)) {
        const SZrParserModuleInitSummary *summary;
        if (!ZrParser_ModuleInitAnalysis_EnsureSummary(cs, moduleName)) {
            import_metadata_trace("ensure import compile info cyclic summary ensure failed");
            report_import_compile_info_failure(cs, moduleName);
            return ZR_FALSE;
        }
        summary = ZrParser_ModuleInitAnalysis_FindSummary(cs->state->global, moduleName);
        if (summary == ZR_NULL) {
            import_metadata_trace("ensure import compile info cyclic summary missing");
            report_import_compile_info_failure(cs, moduleName);
            return ZR_FALSE;
        }
        result = register_summary_import_metadata(cs, moduleName, summary);
        import_metadata_trace("ensure import compile info cyclic summary register result=%d", (int)result);
        if (!result) {
            report_import_compile_info_failure(cs, moduleName);
        }
        return result;
    }

    import_reuse_note_dependency(cs->state, moduleName);
    reusedFunction = import_reuse_find(cs->state, moduleName);
    if (reusedFunction != ZR_NULL) {
        result = register_runtime_import_metadata(cs, moduleName, reusedFunction);
        import_metadata_trace("ensure import compile info reuse result=%d", (int)result);
        if (!result) {
            report_import_compile_info_failure(cs, moduleName);
        }
        return result;
    }

    ZrCore_Array_Push(cs->state, &cs->state->global->importCompileInfoStack, &moduleName);
    pushedImportStack = ZR_TRUE;
    reuseScope = import_reuse_enter(cs->state->global);

    global = cs->state->global;
    if (global->sourceLoader == ZR_NULL) {
        goto cleanup;
    }

    moduleNameText = import_metadata_string_text(moduleName);
    if (moduleNameText == ZR_NULL) {
        import_metadata_trace("ensure import compile info module text missing");
        goto cleanup;
    }
    import_metadata_trace("ensure import compile info module='%s'", moduleNameText);
    moduleNameLength = strlen(moduleNameText);
    ZrCore_Io_Init(cs->state, &io, ZR_NULL, ZR_NULL, ZR_NULL);
    loaderSuccess = global->sourceLoader(cs->state, moduleNameText, ZR_NULL, &io);
    import_metadata_trace("ensure import compile info sourceLoader result=%d isBinary=%d",
                          (int)loaderSuccess,
                          (int)io.isBinary);
    if (!loaderSuccess) {
        goto cleanup;
    }

    if (io.isBinary) {
        SZrIoSource *source = ZR_NULL;

        if (!ZrParser_ModuleInitAnalysis_TryLoadBinaryMetadataSourceFromIo(cs->state, &io, &source)) {
            if (io.close != ZR_NULL) {
                io.close(cs->state, io.customData);
            }
            goto cleanup;
        }

        if (io.close != ZR_NULL) {
            io.close(cs->state, io.customData);
        }

        if (source != ZR_NULL &&
            source->modulesLength > 0 &&
            source->modules != ZR_NULL &&
            source->modules[0].entryFunction != ZR_NULL) {
            const SZrIoFunction *entryFunction =
                    source->modules[0].entryFunction;
            result = register_binary_import_metadata(
                    cs,
                    moduleName,
                    entryFunction);
            if (result && entryFunction->prototypeData != ZR_NULL &&
                entryFunction->prototypeDataLength > sizeof(TZrUInt32) &&
                entryFunction->prototypesLength > 0U) {
                SZrFunction *runtimeFunction =
                        ZrCore_Io_LoadEntryFunctionToRuntime(
                                cs->state,
                                source);
                if (runtimeFunction == ZR_NULL) {
                    result = ZR_FALSE;
                } else {
                    result = register_runtime_prototypes(cs, runtimeFunction, moduleName, ZR_NULL);
                    /* Registered prototype metadata can still reference an embedded method. */
                    ZrCore_Function_ReleaseHostRoot(cs->state, runtimeFunction);
                }
            }
            import_metadata_trace("ensure import compile info register binary result=%d", (int)result);
        }

        if (source != ZR_NULL) {
            ZrParser_ModuleInitAnalysis_FreeBinaryMetadataSource(cs->state->global, source);
        }

        goto cleanup;
    }

    if (global->compileSource != ZR_NULL) {
        TZrSize sourceSize = 0;
        TZrBytePtr sourceBuffer = read_all_import_bytes(cs->state, &io, &sourceSize);
        SZrFunction *compiledFunction = ZR_NULL;

        if (io.close != ZR_NULL) {
            io.close(cs->state, io.customData);
        }

        if (sourceBuffer == ZR_NULL || sourceSize == 0) {
            import_metadata_trace("ensure import compile info read source failed size=%llu",
                                  (unsigned long long)sourceSize);
            if (sourceBuffer != ZR_NULL) {
                ZrCore_Memory_RawFreeWithType(global,
                                              sourceBuffer,
                                              sourceSize + 1,
                                              ZR_MEMORY_NATIVE_TYPE_GLOBAL);
            }
            goto cleanup;
        }

        import_metadata_trace("ensure import compile info compileSource start module='%s' size=%llu",
                              moduleNameText,
                              (unsigned long long)sourceSize);
        sourceHash = ZrCore_Hash_CreateStable64(sourceBuffer, sourceSize);
        sourceLength = sourceSize;
        compiledFunction = global->compileSource(cs->state,
                                                 (const TZrChar *)sourceBuffer,
                                                 sourceSize,
                                                 ZrCore_String_Create(cs->state, moduleNameText, moduleNameLength));
        ZrCore_Memory_RawFreeWithType(global,
                                      sourceBuffer,
                                      sourceSize + 1,
                                      ZR_MEMORY_NATIVE_TYPE_GLOBAL);
        if (compiledFunction == ZR_NULL) {
            import_metadata_trace("ensure import compile info compileSource returned null");
            goto cleanup;
        }

        result = register_runtime_import_metadata(cs, moduleName, compiledFunction);
        import_metadata_update_summary_module_signature_hash(cs, moduleName, compiledFunction);
        import_metadata_trace("ensure import compile info register runtime result=%d func=%p",
                              (int)result,
                              (void *)compiledFunction);
        finishedFunction = compiledFunction;
        goto cleanup;
    }

    if (io.close != ZR_NULL) {
        io.close(cs->state, io.customData);
    }

cleanup:
    /* Registered prototype metadata can still reference an embedded method. */
    if (!import_reuse_leave(cs->state,
                            &reuseScope,
                            moduleName,
                            result ? finishedFunction : ZR_NULL,
                            sourceHash,
                            sourceLength)) {
        ZrCore_Function_ReleaseHostRoot(cs->state, finishedFunction);
    }
    if (pushedImportStack && cs->state->global != ZR_NULL && cs->state->global->importCompileInfoStack.length > 0) {
        cs->state->global->importCompileInfoStack.length--;
    }
    if (!result) {
        report_import_compile_info_failure(cs, moduleName);
    }
    import_metadata_trace("ensure import compile info exit result=%d", (int)result);
    return result;
}

static TZrBool import_metadata_trace_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        const TZrChar *flag = getenv("ZR_VM_TRACE_PROJECT_STARTUP");
        enabled = (flag != ZR_NULL && flag[0] != '\0') ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static void import_metadata_trace(const TZrChar *format, ...) {
    va_list arguments;

    if (!import_metadata_trace_enabled() || format == ZR_NULL) {
        return;
    }

    va_start(arguments, format);
    fprintf(stderr, "[zr-import-meta] ");
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(arguments);
}
