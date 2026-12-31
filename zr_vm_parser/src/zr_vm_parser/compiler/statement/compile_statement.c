//
// Created by Auto on 2025/01/XX.
//

#include "zr_vm_parser/compiler.h"
#include "compiler/compiler_internal.h"
#include "compiler/declaration/compiler_attribute_binding.h"
#include "compiler/compiler_source_callable_identity.h"
#include "compiler/compiler_typed_call_binding.h"
#include "compiler/compiler_type_value_alias.h"
#include "compiler/compiler_destructured_import.h"
#include "compiler/compiler_import_type_alias.h"
#include "compiler/expression/compile_expression_internal.h"
#include "compiler/compile_time/compile_time_binding_metadata.h"
#include "compiler/compile_time/compile_time_executor_internal.h"
#include "compiler/compile_time/compile_time_import.h"
#include "compiler/statement/compile_statement_internal.h"
#include "compiler/tool/compile_tool_execution_scope.h"
#include "compiler/compiler_using_plugin_guard_escape.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/project_imports.h"
#include "zr_vm_parser/type_inference.h"
#include "zr_vm_parser/semantic_source_metadata.h"

#include "zr_vm_core/function.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_common/zr_instruction_conf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TZrBool compile_statement_trace_enabled(void);
static void compile_statement_trace(const TZrChar *format, ...);

void emit_type_conversion(SZrCompilerState *cs,
                          TZrUInt32 destSlot,
                          TZrUInt32 srcSlot,
                          EZrInstructionCode conversionOpcode);
TZrBool conversion_keeps_null(const SZrInferredType *valueType, const SZrInferredType *targetType);
void emit_value_conversion(SZrCompilerState *cs, TZrUInt32 destSlot, TZrUInt32 srcSlot,
                           EZrInstructionCode conversionOpcode, TZrBool keepsNull);
TZrUInt32 compile_expression_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot);
TZrBool try_resolve_union_variant_pattern_for_type(SZrCompilerState *cs,
                                                   SZrAstNode *node,
                                                   SZrString *typeName,
                                                   SZrString **outVariantName,
                                                   SZrAstNodeArray **outBindings,
                                                   SZrAstNode **outVariant);
TZrBool try_resolve_union_variant_pattern_with_type_annotation(SZrCompilerState *cs,
                                                               SZrAstNode *pattern,
                                                               SZrType *variantTypeInfo,
                                                               SZrString *resourceTypeName,
                                                               SZrString **outVariantName,
                                                               SZrAstNodeArray **outBindings,
                                                               SZrAstNode **outVariant);
TZrBool try_resolve_union_variant_pattern_annotation(SZrCompilerState *cs,
                                                     SZrAstNode *pattern,
                                                     SZrType *variantTypeInfo,
                                                     SZrString **outUnionTypeName,
                                                     SZrString **outVariantName,
                                                     SZrAstNodeArray **outBindings,
                                                     SZrAstNode **outVariant);
void register_union_variant_payload_binding_type(SZrCompilerState *cs,
                                                 SZrAstNode *variant,
                                                 SZrString *resourceTypeName,
                                                 TZrSize payloadIndex,
                                                 SZrString *bindingName,
                                                 TZrBool moveBinding);
TZrBool union_variant_payload_binding_defaults_to_borrow(SZrAstNode *variant,
                                                         TZrSize payloadIndex,
                                                         TZrBool moveBinding);
TZrUInt32 emit_string_constant(SZrCompilerState *cs, SZrString *value);
EZrInstructionCode compiler_select_binary_equality_opcode(TZrBool isNotEqual,
                                                          TZrBool hasTypeInfo,
                                                          EZrValueType leftType,
                                                          EZrValueType rightType);

ZR_PARSER_API void ZrParser_Statement_Compile(SZrCompilerState *cs, SZrAstNode *node);
static void compile_using_statement(SZrCompilerState *cs, SZrAstNode *node);
static TZrBool ownership_qualifier_is_borrow_escape(EZrOwnershipQualifier qualifier);
static TZrBool validate_exported_variable_ownership_escape(SZrCompilerState *cs,
                                                           const SZrVariableDeclaration *decl,
                                                           const SZrInferredType *resolvedType,
                                                           SZrFileRange location);
static TZrNativeString compile_statement_get_native_string(SZrString *value);
void emit_constant_to_slot_local(SZrCompilerState *cs,
                                 TZrUInt32 slot,
                                 const SZrTypeValue *value,
                                 SZrFileRange location);
SZrAstNode *find_type_declaration(SZrCompilerState *cs, SZrString *typeName);
SZrTypePrototypeInfo *find_compiler_type_prototype(SZrCompilerState *cs, SZrString *typeName);
SZrTypeMemberInfo *find_compiler_type_member(SZrCompilerState *cs,
                                             SZrString *typeName,
                                             SZrString *memberName);

static TZrBool compile_statement_type_has_inline_byte_layout(SZrCompilerState *cs,
                                                             const SZrInferredType *type) {
    SZrTypePrototypeInfo *prototype;

    if (cs == ZR_NULL || type == ZR_NULL || type->typeName == ZR_NULL || type->isNullable) {
        return ZR_FALSE;
    }

    prototype = find_compiler_type_prototype(cs, type->typeName);
    return (TZrBool)(prototype != ZR_NULL &&
                     (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ||
                      prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION) &&
                     prototype->layoutByteSize > 0u &&
                     prototype->layoutByteAlign > 0u);
}

static TZrBool compile_statement_refill_io_chunk(SZrIo *io) {
    SZrState *state;
    TZrSize readSize = 0;
    TZrBytePtr buffer;

    if (io == ZR_NULL || io->read == ZR_NULL || io->state == ZR_NULL) {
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

static TZrBytePtr compile_statement_read_all_from_io(SZrState *state, SZrIo *io, TZrSize *outSize) {
    SZrGlobalState *global;
    TZrSize capacity;
    TZrSize totalSize;
    TZrBytePtr buffer;

    if (state == ZR_NULL || io == ZR_NULL || outSize == ZR_NULL || state->global == ZR_NULL) {
        return ZR_NULL;
    }

    global = state->global;
    capacity = (io->remained > 0) ? io->remained : ZR_VM_READ_ALL_IO_FALLBACK_CAPACITY;
    buffer = (TZrBytePtr)ZrCore_Memory_RawMallocWithType(global, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }

    totalSize = 0;
    while (io->remained > 0 || compile_statement_refill_io_chunk(io)) {
        if (totalSize + io->remained + 1 > capacity) {
            TZrSize newCapacity = capacity;
            TZrBytePtr newBuffer;

            while (totalSize + io->remained + 1 > newCapacity) {
                newCapacity *= 2;
            }

            newBuffer = (TZrBytePtr)ZrCore_Memory_RawMallocWithType(global,
                                                                    newCapacity + 1,
                                                                    ZR_MEMORY_NATIVE_TYPE_GLOBAL);
            if (newBuffer == ZR_NULL) {
                ZrCore_Memory_RawFreeWithType(global, buffer, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
                return ZR_NULL;
            }

            if (totalSize > 0) {
                ZrCore_Memory_RawCopy(newBuffer, buffer, totalSize);
            }

            ZrCore_Memory_RawFreeWithType(global, buffer, capacity + 1, ZR_MEMORY_NATIVE_TYPE_GLOBAL);
            buffer = newBuffer;
            capacity = newCapacity;
        }

        ZrCore_Memory_RawCopy(buffer + totalSize, io->pointer, io->remained);
        totalSize += io->remained;
        io->pointer += io->remained;
        io->remained = 0;
    }

    buffer[totalSize] = '\0';
    *outSize = totalSize;
    return buffer;
}

static TZrNativeString compile_statement_get_native_string(SZrString *value) {
    if (value == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZrCore_String_GetNativeStringShort(value);
    }

    return (TZrNativeString)ZrCore_String_GetNativeString(value);
}

static SZrImportedCompileTimeModule *compile_statement_find_imported_compile_time_module(SZrCompilerState *cs,
                                                                                         SZrString *moduleName) {
    if (cs == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < cs->importedCompileTimeModules.length; index++) {
        SZrImportedCompileTimeModule **modulePtr =
                (SZrImportedCompileTimeModule **)ZrCore_Array_Get(&cs->importedCompileTimeModules, index);
        if (modulePtr != ZR_NULL && *modulePtr != ZR_NULL && (*modulePtr)->moduleName != ZR_NULL &&
            ZrCore_String_Equal((*modulePtr)->moduleName, moduleName)) {
            return *modulePtr;
        }
    }

    return ZR_NULL;
}

static SZrImportedCompileTimeModule *compile_statement_find_imported_compile_time_module_alias(
        SZrCompilerState *cs,
        SZrString *aliasName) {
    if (cs == ZR_NULL || aliasName == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = cs->importedCompileTimeModuleAliases.length;
         index > 0;
         index--) {
        SZrImportedCompileTimeModuleAlias *alias =
                (SZrImportedCompileTimeModuleAlias *)ZrCore_Array_Get(
                        &cs->importedCompileTimeModuleAliases,
                        index - 1U);
        if (alias != ZR_NULL && alias->aliasName != ZR_NULL && alias->module != ZR_NULL &&
            ZrCore_String_Equal(alias->aliasName, aliasName)) {
            return alias->module;
        }
    }

    return ZR_NULL;
}

typedef struct SZrImportedCompileTimeVariableBindingContext {
    SZrCompilerState *cs;
    SZrImportedCompileTimeModule *module;
    SZrCompileTimeBindingSourceVariable *variables;
    TZrSize variableCount;
} SZrImportedCompileTimeVariableBindingContext;

static void compile_statement_typed_type_ref_init_unknown(SZrFunctionTypedTypeRef *typeRef) {
    if (typeRef == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(typeRef, 0, sizeof(*typeRef));
    typeRef->baseType = ZR_VALUE_TYPE_OBJECT;
    typeRef->elementBaseType = ZR_VALUE_TYPE_OBJECT;
}

static SZrFunctionCompileTimeVariableInfo *compile_statement_find_imported_compile_time_variable(
        const SZrImportedCompileTimeModule *module,
        SZrString *name) {
    if (module == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < module->compileTimeVariables.length; index++) {
        SZrFunctionCompileTimeVariableInfo **infoPtr =
                (SZrFunctionCompileTimeVariableInfo **)ZrCore_Array_Get((SZrArray *)&module->compileTimeVariables, index);
        if (infoPtr != ZR_NULL && *infoPtr != ZR_NULL && (*infoPtr)->name != ZR_NULL &&
            ZrCore_String_Equal((*infoPtr)->name, name)) {
            return *infoPtr;
        }
    }

    return ZR_NULL;
}

static void compile_statement_free_imported_compile_time_variables(SZrState *state, SZrImportedCompileTimeModule *module) {
    if (state == ZR_NULL || module == ZR_NULL || !module->compileTimeVariables.isValid ||
        module->compileTimeVariables.head == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < module->compileTimeVariables.length; index++) {
        SZrFunctionCompileTimeVariableInfo **infoPtr =
                (SZrFunctionCompileTimeVariableInfo **)ZrCore_Array_Get(&module->compileTimeVariables, index);
        if (infoPtr == ZR_NULL || *infoPtr == ZR_NULL) {
            continue;
        }
        if ((*infoPtr)->pathBindings != ZR_NULL && (*infoPtr)->pathBindingCount > 0) {
            ZrCore_Memory_RawFreeWithType(state->global,
                                          (*infoPtr)->pathBindings,
                                          sizeof(SZrFunctionCompileTimePathBinding) * (*infoPtr)->pathBindingCount,
                                          ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        }
        ZrCore_Memory_RawFreeWithType(state->global,
                                      *infoPtr,
                                      sizeof(SZrFunctionCompileTimeVariableInfo),
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    ZrCore_Array_Free(state, &module->compileTimeVariables);
}

static void compile_statement_free_imported_compile_time_functions(
        SZrState *state,
        SZrImportedCompileTimeModule *module) {
    if (state == ZR_NULL || module == ZR_NULL ||
        !module->compileTimeFunctions.isValid ||
        module->compileTimeFunctions.head == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0U;
         index < module->compileTimeFunctions.length;
         index++) {
        SZrCompileTimeFunction **functionPointer =
                (SZrCompileTimeFunction **)ZrCore_Array_Get(
                        &module->compileTimeFunctions, index);
        SZrCompileTimeFunction *function;

        if (functionPointer == ZR_NULL || *functionPointer == ZR_NULL) {
            continue;
        }
        function = *functionPointer;
        ZrParser_InferredType_Free(state, &function->returnType);
        if (function->paramTypes.isValid &&
            function->paramTypes.head != ZR_NULL) {
            for (TZrSize parameterIndex = 0U;
                 parameterIndex < function->paramTypes.length;
                 parameterIndex++) {
                SZrInferredType *parameterType =
                        (SZrInferredType *)ZrCore_Array_Get(
                                &function->paramTypes, parameterIndex);
                if (parameterType != ZR_NULL) {
                    ZrParser_InferredType_Free(state, parameterType);
                }
            }
            ZrCore_Array_Free(state, &function->paramTypes);
        }
        if (function->paramNames.isValid &&
            function->paramNames.head != ZR_NULL) {
            ZrCore_Array_Free(state, &function->paramNames);
        }
        if (function->paramHasDefaultValues.isValid &&
            function->paramHasDefaultValues.head != ZR_NULL) {
            ZrCore_Array_Free(state, &function->paramHasDefaultValues);
        }
        if (function->paramDefaultValues.isValid &&
            function->paramDefaultValues.head != ZR_NULL) {
            ZrCore_Array_Free(state, &function->paramDefaultValues);
        }
        ZrCore_Memory_RawFreeWithType(
                state->global,
                function,
                sizeof(*function),
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    ZrCore_Array_Free(state, &module->compileTimeFunctions);
}

static SZrCompileTimeBindingSourceVariable *compile_statement_find_imported_binding_source_variable(
        TZrPtr userData,
        SZrString *name) {
    SZrImportedCompileTimeVariableBindingContext *context =
            (SZrImportedCompileTimeVariableBindingContext *)userData;

    if (context == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < context->variableCount; index++) {
        if (context->variables[index].name != ZR_NULL &&
            ZrCore_String_Equal(context->variables[index].name, name)) {
            return &context->variables[index];
        }
    }

    return ZR_NULL;
}

static SZrCompileTimeFunction *compile_statement_find_imported_compile_time_function(
        const SZrImportedCompileTimeModule *module,
        SZrString *name) {
    if (module == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < module->compileTimeFunctions.length; index++) {
        SZrCompileTimeFunction **funcPtr =
                (SZrCompileTimeFunction **)ZrCore_Array_Get((SZrArray *)&module->compileTimeFunctions, index);
        if (funcPtr != ZR_NULL && *funcPtr != ZR_NULL && (*funcPtr)->name != ZR_NULL &&
            ZrCore_String_Equal((*funcPtr)->name, name)) {
            return *funcPtr;
        }
    }

    return ZR_NULL;
}

static SZrCompileTimeFunction *
compile_statement_find_exported_compile_time_function(
        const SZrImportedCompileTimeModule *module,
        SZrString *name) {
    SZrCompileTimeFunction *function =
            compile_statement_find_imported_compile_time_function(
                    module, name);
    return function != ZR_NULL && function->isExported
                   ? function
                   : ZR_NULL;
}

static SZrCompileTimeFunction *compile_statement_find_imported_compile_time_function_callback(
        TZrPtr userData,
        SZrString *name) {
    SZrImportedCompileTimeVariableBindingContext *context =
            (SZrImportedCompileTimeVariableBindingContext *)userData;
    return context != ZR_NULL ? compile_statement_find_imported_compile_time_function(context->module, name) : ZR_NULL;
}

static SZrCompileTimeFunction *compile_statement_create_imported_compile_time_function(SZrCompilerState *cs,
                                                                                       SZrAstNode *node,
                                                                                       SZrFileRange location) {
    SZrFunctionDeclaration *funcDecl;
    SZrCompileTimeFunction *func;

    if (cs == ZR_NULL || node == ZR_NULL || node->type != ZR_AST_FUNCTION_DECLARATION ||
        node->data.functionDeclaration.name == ZR_NULL ||
        node->data.functionDeclaration.name->name == ZR_NULL) {
        return ZR_NULL;
    }

    funcDecl = &node->data.functionDeclaration;
    func = (SZrCompileTimeFunction *)ZrCore_Memory_RawMallocWithType(cs->state->global,
                                                                     sizeof(SZrCompileTimeFunction),
                                                                     ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (func == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Memory_RawSet(func, 0, sizeof(*func));
    ZrCore_Array_Init(cs->state,
                      &func->paramTypes,
                      sizeof(SZrInferredType),
                      funcDecl->params != ZR_NULL ? funcDecl->params->count : 0);
    ZrCore_Array_Init(cs->state,
                      &func->paramNames,
                      sizeof(SZrString *),
                      funcDecl->params != ZR_NULL ? funcDecl->params->count : 0);
    ZrCore_Array_Init(cs->state,
                      &func->paramHasDefaultValues,
                      sizeof(TZrBool),
                      funcDecl->params != ZR_NULL ? funcDecl->params->count : 0);
    ZrCore_Array_Init(cs->state,
                      &func->paramDefaultValues,
                      sizeof(SZrTypeValue),
                      funcDecl->params != ZR_NULL ? funcDecl->params->count : 0);
    ZrParser_InferredType_Init(cs->state, &func->returnType, ZR_VALUE_TYPE_OBJECT);

    func->name = funcDecl->name->name;
    func->declaration = node;
    func->isExported =
            (funcDecl->accessModifier == ZR_ACCESS_PUBLIC ||
             funcDecl->accessModifier == ZR_ACCESS_PROTECTED)
                    ? ZR_TRUE
                    : ZR_FALSE;
    func->location = location;

    if (funcDecl->returnType != ZR_NULL &&
        !ZrParser_AstTypeToInferredType_Convert(cs, funcDecl->returnType, &func->returnType)) {
        ZrParser_InferredType_Free(cs->state, &func->returnType);
        ZrParser_InferredType_Init(cs->state, &func->returnType, ZR_VALUE_TYPE_OBJECT);
    }

    if (funcDecl->params != ZR_NULL) {
        for (TZrSize i = 0; i < funcDecl->params->count; i++) {
            SZrAstNode *paramNode = funcDecl->params->nodes[i];
            SZrInferredType paramType;

            if (paramNode == ZR_NULL || paramNode->type != ZR_AST_PARAMETER) {
                continue;
            }

            if (paramNode->data.parameter.typeInfo != ZR_NULL &&
                !ZrParser_AstTypeToInferredType_Convert(cs, paramNode->data.parameter.typeInfo, &paramType)) {
                ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            } else if (paramNode->data.parameter.typeInfo == ZR_NULL) {
                ZrParser_InferredType_Init(cs->state, &paramType, ZR_VALUE_TYPE_OBJECT);
            }

            ZrCore_Array_Push(cs->state, &func->paramTypes, &paramType);
            {
                SZrString *paramName = paramNode->data.parameter.name != ZR_NULL
                                               ? paramNode->data.parameter.name->name
                                               : ZR_NULL;
                TZrBool hasDefaultValue = ZR_FALSE;
                SZrTypeValue defaultValue;

                ZrCore_Value_ResetAsNull(&defaultValue);
                ZrCore_Array_Push(cs->state, &func->paramNames, &paramName);
                ZrCore_Array_Push(cs->state, &func->paramHasDefaultValues, &hasDefaultValue);
                ZrCore_Array_Push(cs->state, &func->paramDefaultValues, &defaultValue);
            }
        }
    }

    return func;
}

static SZrFunctionCompileTimeVariableInfo *compile_statement_create_imported_compile_time_variable_info(
        SZrCompilerState *cs,
        SZrAstNode *node,
        SZrFileRange location) {
    SZrFunctionCompileTimeVariableInfo *info;
    SZrVariableDeclaration *decl;

    if (cs == ZR_NULL || node == ZR_NULL || node->type != ZR_AST_VARIABLE_DECLARATION ||
        node->data.variableDeclaration.pattern == ZR_NULL ||
        node->data.variableDeclaration.pattern->type != ZR_AST_IDENTIFIER_LITERAL ||
        node->data.variableDeclaration.pattern->data.identifier.name == ZR_NULL) {
        return ZR_NULL;
    }

    info = (SZrFunctionCompileTimeVariableInfo *)ZrCore_Memory_RawMallocWithType(
            cs->state->global,
            sizeof(SZrFunctionCompileTimeVariableInfo),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Memory_RawSet(info, 0, sizeof(*info));
    decl = &node->data.variableDeclaration;
    info->name = decl->pattern->data.identifier.name;
    info->lineInSourceStart = location.start.line > 0 ? (TZrUInt32)location.start.line : 0;
    info->lineInSourceEnd = location.end.line > 0 ? (TZrUInt32)location.end.line : 0;
    compile_statement_typed_type_ref_init_unknown(&info->type);
    return info;
}

static void compile_statement_io_typed_type_ref_to_inferred(SZrCompilerState *cs,
                                                            const SZrIoFunctionTypedTypeRef *typeRef,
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

static SZrFunctionCompileTimeVariableInfo *compile_statement_create_imported_compile_time_variable_projection(
        SZrCompilerState *cs,
        const SZrIoFunctionCompileTimeVariableInfo *sourceInfo) {
    SZrFunctionCompileTimeVariableInfo *info;

    if (cs == ZR_NULL || sourceInfo == ZR_NULL || sourceInfo->name == ZR_NULL) {
        return ZR_NULL;
    }

    info = (SZrFunctionCompileTimeVariableInfo *)ZrCore_Memory_RawMallocWithType(
            cs->state->global,
            sizeof(SZrFunctionCompileTimeVariableInfo),
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if (info == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Memory_RawSet(info, 0, sizeof(*info));
    info->name = sourceInfo->name;
    info->lineInSourceStart = sourceInfo->lineInSourceStart;
    info->lineInSourceEnd = sourceInfo->lineInSourceEnd;
    compile_statement_typed_type_ref_init_unknown(&info->type);
    info->type.baseType = sourceInfo->type.baseType;
    info->type.isNullable = sourceInfo->type.isNullable;
    info->type.ownershipQualifier = sourceInfo->type.ownershipQualifier;
    info->type.isArray = sourceInfo->type.isArray;
    info->type.typeName = sourceInfo->type.typeName;
    info->type.elementBaseType = sourceInfo->type.elementBaseType;
    info->type.elementTypeName = sourceInfo->type.elementTypeName;

    if (sourceInfo->pathBindingsLength > 0) {
        info->pathBindings = (SZrFunctionCompileTimePathBinding *)ZrCore_Memory_RawMallocWithType(
                cs->state->global,
                sizeof(SZrFunctionCompileTimePathBinding) * sourceInfo->pathBindingsLength,
                ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        if (info->pathBindings == ZR_NULL) {
            ZrCore_Memory_RawFreeWithType(cs->state->global,
                                          info,
                                          sizeof(SZrFunctionCompileTimeVariableInfo),
                                          ZR_MEMORY_NATIVE_TYPE_FUNCTION);
            return ZR_NULL;
        }
        ZrCore_Memory_RawSet(info->pathBindings,
                             0,
                             sizeof(SZrFunctionCompileTimePathBinding) * sourceInfo->pathBindingsLength);
        for (TZrSize index = 0; index < sourceInfo->pathBindingsLength; index++) {
            info->pathBindings[index].path = sourceInfo->pathBindings[index].path;
            info->pathBindings[index].targetKind = sourceInfo->pathBindings[index].targetKind;
            info->pathBindings[index].targetName = sourceInfo->pathBindings[index].targetName;
        }
        info->pathBindingCount = (TZrUInt32)sourceInfo->pathBindingsLength;
    }

    return info;
}

static TZrBool compile_statement_io_constant_to_value(SZrState *state,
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

static SZrCompileTimeFunction *compile_statement_create_imported_compile_time_function_projection(
        SZrCompilerState *cs,
        SZrString *moduleName,
        const SZrIoFunctionCompileTimeFunctionInfo *info,
        SZrFileRange location) {
    SZrCompileTimeFunction *func;

    if (cs == ZR_NULL || moduleName == ZR_NULL || info == ZR_NULL || info->name == ZR_NULL) {
        return ZR_NULL;
    }

    func = (SZrCompileTimeFunction *)ZrCore_Memory_RawMallocWithType(cs->state->global,
                                                                     sizeof(SZrCompileTimeFunction),
                                                                     ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (func == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Memory_RawSet(func, 0, sizeof(*func));
    ZrCore_Array_Init(cs->state, &func->paramTypes, sizeof(SZrInferredType), info->parameterCount);
    ZrCore_Array_Init(cs->state, &func->paramNames, sizeof(SZrString *), info->parameterCount);
    ZrCore_Array_Init(cs->state, &func->paramHasDefaultValues, sizeof(TZrBool), info->parameterCount);
    ZrCore_Array_Init(cs->state, &func->paramDefaultValues, sizeof(SZrTypeValue), info->parameterCount);
    ZrParser_InferredType_Init(cs->state, &func->returnType, ZR_VALUE_TYPE_OBJECT);

    func->name = info->name;
    func->location = location;
    func->runtimeProjectionModuleName = moduleName;
    func->runtimeProjectionExportName = info->name;
    func->isRuntimeProjection = ZR_TRUE;
    func->isExported = ZR_TRUE;

    compile_statement_io_typed_type_ref_to_inferred(cs, &info->returnType, &func->returnType);
    for (TZrSize index = 0; index < info->parameterCount; index++) {
        SZrInferredType paramType;
        SZrString *paramName = info->parameters != ZR_NULL ? info->parameters[index].name : ZR_NULL;
        TZrBool hasDefaultValue =
                (info->parameters != ZR_NULL && info->parameters[index].hasDefaultValue) ? ZR_TRUE : ZR_FALSE;
        SZrTypeValue defaultValue;

        compile_statement_io_typed_type_ref_to_inferred(cs,
                                                        info->parameters != ZR_NULL ? &info->parameters[index].type
                                                                                    : ZR_NULL,
                                                        &paramType);
        ZrCore_Value_ResetAsNull(&defaultValue);
        if (hasDefaultValue &&
            !compile_statement_io_constant_to_value(cs->state, &info->parameters[index].defaultValue, &defaultValue)) {
            ZrCore_Array_Free(cs->state, &func->paramTypes);
            ZrCore_Array_Free(cs->state, &func->paramNames);
            ZrCore_Array_Free(cs->state, &func->paramHasDefaultValues);
            ZrCore_Array_Free(cs->state, &func->paramDefaultValues);
            ZrCore_Memory_RawFreeWithType(cs->state->global,
                                          func,
                                          sizeof(SZrCompileTimeFunction),
                                          ZR_MEMORY_NATIVE_TYPE_ARRAY);
            return ZR_NULL;
        }
        ZrCore_Array_Push(cs->state, &func->paramTypes, &paramType);
        ZrCore_Array_Push(cs->state, &func->paramNames, &paramName);
        ZrCore_Array_Push(cs->state, &func->paramHasDefaultValues, &hasDefaultValue);
        ZrCore_Array_Push(cs->state, &func->paramDefaultValues, &defaultValue);
    }

    return func;
}

static TZrBool compile_statement_register_imported_compile_time_function_alias(
        SZrCompilerState *cs,
        SZrString *aliasName,
        const SZrCompileTimeFunction *sourceFunc,
        SZrFileRange location) {
    SZrCompileTimeFunction *func;

    if (cs == ZR_NULL || aliasName == ZR_NULL || sourceFunc == ZR_NULL) {
        return ZR_FALSE;
    }

    if (sourceFunc->declaration != ZR_NULL) {
        return register_compile_time_function_alias(cs, aliasName, sourceFunc->declaration, location);
    }

    func = find_compile_time_function(cs, aliasName);
    if (func == ZR_NULL) {
        func = (SZrCompileTimeFunction *)ZrCore_Memory_RawMallocWithType(cs->state->global,
                                                                         sizeof(SZrCompileTimeFunction),
                                                                         ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (func == ZR_NULL) {
            return ZR_FALSE;
        }

        ZrCore_Memory_RawSet(func, 0, sizeof(*func));
        ZrCore_Array_Init(cs->state, &func->paramTypes, sizeof(SZrInferredType), sourceFunc->paramTypes.length);
        ZrCore_Array_Init(cs->state, &func->paramNames, sizeof(SZrString *), sourceFunc->paramNames.length);
        ZrCore_Array_Init(cs->state,
                          &func->paramHasDefaultValues,
                          sizeof(TZrBool),
                          sourceFunc->paramHasDefaultValues.length);
        ZrCore_Array_Init(cs->state,
                          &func->paramDefaultValues,
                          sizeof(SZrTypeValue),
                          sourceFunc->paramDefaultValues.length);
        ZrParser_InferredType_Init(cs->state, &func->returnType, ZR_VALUE_TYPE_OBJECT);
        ZrCore_Array_Push(cs->state, &cs->compileTimeFunctions, &func);
    } else {
        for (TZrSize index = 0; index < func->paramTypes.length; index++) {
            SZrInferredType *paramType = (SZrInferredType *)ZrCore_Array_Get(&func->paramTypes, index);
            if (paramType != ZR_NULL) {
                ZrParser_InferredType_Free(cs->state, paramType);
            }
        }
        func->paramTypes.length = 0;
        func->paramNames.length = 0;
        func->paramHasDefaultValues.length = 0;
        func->paramDefaultValues.length = 0;
        ZrParser_InferredType_Free(cs->state, &func->returnType);
        ZrParser_InferredType_Init(cs->state, &func->returnType, ZR_VALUE_TYPE_OBJECT);
    }

    func->name = aliasName;
    func->declaration = ZR_NULL;
    func->location = location;
    func->runtimeProjectionModuleName = sourceFunc->runtimeProjectionModuleName;
    func->runtimeProjectionExportName = sourceFunc->runtimeProjectionExportName;
    func->isRuntimeProjection = sourceFunc->isRuntimeProjection;
    func->isDeclarationTransform = sourceFunc->isDeclarationTransform;
    func->isExported = sourceFunc->isExported;
    func->ownerModule = sourceFunc->ownerModule;
    ZrParser_InferredType_Copy(cs->state, &func->returnType, &sourceFunc->returnType);

    for (TZrSize index = 0; index < sourceFunc->paramTypes.length; index++) {
        SZrInferredType *sourceType = (SZrInferredType *)ZrCore_Array_Get((SZrArray *)&sourceFunc->paramTypes, index);
        SZrString **sourceNamePtr = (SZrString **)ZrCore_Array_Get((SZrArray *)&sourceFunc->paramNames, index);
        TZrBool *sourceHasDefaultPtr =
                (TZrBool *)ZrCore_Array_Get((SZrArray *)&sourceFunc->paramHasDefaultValues, index);
        SZrTypeValue *sourceDefaultValue =
                (SZrTypeValue *)ZrCore_Array_Get((SZrArray *)&sourceFunc->paramDefaultValues, index);
        SZrInferredType copiedType;
        SZrString *copiedName = sourceNamePtr != ZR_NULL ? *sourceNamePtr : ZR_NULL;
        TZrBool copiedHasDefault = sourceHasDefaultPtr != ZR_NULL ? *sourceHasDefaultPtr : ZR_FALSE;
        SZrTypeValue copiedDefaultValue;

        ZrParser_InferredType_Init(cs->state, &copiedType, ZR_VALUE_TYPE_OBJECT);
        if (sourceType != ZR_NULL) {
            ZrParser_InferredType_Free(cs->state, &copiedType);
            ZrParser_InferredType_Copy(cs->state, &copiedType, sourceType);
        }
        ZrCore_Value_ResetAsNull(&copiedDefaultValue);
        if (sourceDefaultValue != ZR_NULL) {
            ZrCore_Value_Copy(cs->state, &copiedDefaultValue, sourceDefaultValue);
        }
        ZrCore_Array_Push(cs->state, &func->paramTypes, &copiedType);
        ZrCore_Array_Push(cs->state, &func->paramNames, &copiedName);
        ZrCore_Array_Push(cs->state, &func->paramHasDefaultValues, &copiedHasDefault);
        ZrCore_Array_Push(cs->state, &func->paramDefaultValues, &copiedDefaultValue);
    }

    if (cs->compileTimeTypeEnv != ZR_NULL) {
        ZrParser_TypeEnvironment_RegisterFunction(cs->state,
                                                  cs->compileTimeTypeEnv,
                                                  func->name,
                                                  &func->returnType,
                                                  &func->paramTypes);
    }

    return ZR_TRUE;
}

static TZrBool compile_statement_collect_imported_compile_time_declarations(SZrCompilerState *cs,
                                                                            SZrImportedCompileTimeModule *module,
                                                                            SZrAstNode *scriptAst) {
    SZrScript *script;
    SZrArray bindingSources;
    SZrImportedCompileTimeVariableBindingContext bindingContext;
    SZrCompileTimeBindingResolver resolver;

    if (cs == ZR_NULL || module == ZR_NULL || scriptAst == ZR_NULL || scriptAst->type != ZR_AST_SCRIPT) {
        return ZR_FALSE;
    }

    ZrCore_Array_Init(cs->state,
                      &bindingSources,
                      sizeof(SZrCompileTimeBindingSourceVariable),
                      ZR_PARSER_INITIAL_CAPACITY_TINY);
    script = &scriptAst->data.script;
    if (script->statements == ZR_NULL) {
        ZrCore_Array_Free(cs->state, &bindingSources);
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < script->statements->count; index++) {
        SZrAstNode *statement = script->statements->nodes[index];
        SZrAstNode *declaration;

        if (statement == ZR_NULL || statement->type != ZR_AST_COMPILE_TIME_DECLARATION) {
            continue;
        }

        declaration = statement->data.compileTimeDeclaration.declaration;
        if (declaration == ZR_NULL) {
            continue;
        }

        if (declaration->type == ZR_AST_FUNCTION_DECLARATION) {
            SZrCompileTimeFunction *functionInfo =
                    compile_statement_create_imported_compile_time_function(cs, declaration, statement->location);
            if (functionInfo == ZR_NULL) {
                ZrCore_Array_Free(cs->state, &bindingSources);
                return ZR_FALSE;
            }
            if (!ZrParser_Metadata_FunctionHasRole(
                        cs,
                        declaration,
                        ZR_PARSER_ATTRIBUTE_ROLE_DECLARATION_TRANSFORM,
                        &functionInfo->isDeclarationTransform)) {
                ZrCore_Array_Free(cs->state, &bindingSources);
                return ZR_FALSE;
            }
            functionInfo->ownerModule = module;
            ZrCore_Array_Push(cs->state, &module->compileTimeFunctions, &functionInfo);
        } else if (declaration->type == ZR_AST_VARIABLE_DECLARATION) {
            SZrFunctionCompileTimeVariableInfo *variableInfo =
                    compile_statement_create_imported_compile_time_variable_info(cs, declaration, statement->location);
            SZrCompileTimeBindingSourceVariable sourceVariable;

            if (variableInfo == ZR_NULL) {
                ZrCore_Array_Free(cs->state, &bindingSources);
                return ZR_FALSE;
            }
            ZrCore_Array_Push(cs->state, &module->compileTimeVariables, &variableInfo);
            ZrCore_Memory_RawSet(&sourceVariable, 0, sizeof(sourceVariable));
            sourceVariable.name = variableInfo->name;
            sourceVariable.value = declaration->data.variableDeclaration.value;
            sourceVariable.info = variableInfo;
            ZrCore_Array_Push(cs->state, &bindingSources, &sourceVariable);
        }
    }

    bindingContext.cs = cs;
    bindingContext.module = module;
    bindingContext.variables = (SZrCompileTimeBindingSourceVariable *)bindingSources.head;
    bindingContext.variableCount = bindingSources.length;
    resolver.state = cs->state;
    resolver.userData = &bindingContext;
    resolver.findVariable = compile_statement_find_imported_binding_source_variable;
    resolver.findFunction = compile_statement_find_imported_compile_time_function_callback;
    if (bindingSources.length > 0 && !ZrParser_CompileTimeBinding_ResolveAll(
            &resolver,
            (SZrCompileTimeBindingSourceVariable *)bindingSources.head,
            bindingSources.length)) {
        ZrCore_Array_Free(cs->state, &bindingSources);
        return ZR_FALSE;
    }

    ZrCore_Array_Free(cs->state, &bindingSources);
    return ZR_TRUE;
}

static TZrBool compile_statement_collect_imported_compile_time_declarations_from_binary(
        SZrCompilerState *cs,
        SZrImportedCompileTimeModule *module,
        const SZrIoFunction *entryFunction) {
    if (cs == ZR_NULL || module == ZR_NULL || entryFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < entryFunction->compileTimeVariableInfosLength; index++) {
        const SZrIoFunctionCompileTimeVariableInfo *info = &entryFunction->compileTimeVariableInfos[index];
        SZrFunctionCompileTimeVariableInfo *variableInfo =
                compile_statement_create_imported_compile_time_variable_projection(cs, info);
        if (variableInfo == ZR_NULL) {
            return ZR_FALSE;
        }

        ZrCore_Array_Push(cs->state, &module->compileTimeVariables, &variableInfo);
    }

    for (TZrSize index = 0; index < entryFunction->compileTimeFunctionInfosLength; index++) {
        const SZrIoFunctionCompileTimeFunctionInfo *info = &entryFunction->compileTimeFunctionInfos[index];
        SZrFileRange location = {{0, 0, info->lineInSourceStart}, {0, 0, info->lineInSourceEnd}, ZR_NULL};
        SZrCompileTimeFunction *functionInfo =
                compile_statement_create_imported_compile_time_function_projection(cs, module->moduleName, info, location);
        if (functionInfo == ZR_NULL) {
            return ZR_FALSE;
        }

        functionInfo->ownerModule = module;

        ZrCore_Array_Push(cs->state, &module->compileTimeFunctions, &functionInfo);
    }

    return ZR_TRUE;
}

SZrImportedCompileTimeModule *ZrParser_CompileTimeImport_LoadSourceModule(
        SZrCompilerState *cs,
        SZrString *moduleName,
        const TZrByte *sourceBytes,
        TZrSize sourceByteCount,
        TZrBool canonicalizeImports) {
    SZrImportedCompileTimeModule *module;
    SZrAstNode *scriptAst;
    SZrCompileToolExecutionScope executionScope;
    SZrCompilerState importedCompiler;
    TZrBool buildFactsPrepared;
    TZrChar importError[ZR_PARSER_ERROR_BUFFER_LENGTH] = {0};
    SZrFileRange importErrorLocation =
            {{0, 0, 0}, {0, 0, 0}, ZR_NULL};

    if (cs == ZR_NULL || cs->state == ZR_NULL ||
        cs->state->global == ZR_NULL || moduleName == ZR_NULL ||
        sourceBytes == ZR_NULL || sourceByteCount == 0U) {
        return ZR_NULL;
    }
    module = compile_statement_find_imported_compile_time_module(
            cs, moduleName);
    if (module != ZR_NULL) {
        return module;
    }

    scriptAst = ZrParser_Parse(
            cs->state,
            (const TZrChar *)sourceBytes,
            sourceByteCount,
            moduleName);
    buildFactsPrepared = ZR_FALSE;
    if (scriptAst != ZR_NULL) {
        ZrParser_CompilerState_Init(&importedCompiler, cs->state);
        importedCompiler.compileToolProviderParent = cs;
        buildFactsPrepared =
                ZrParser_CompileTime_PrepareBuildFactsInCompilerState(
                        &importedCompiler, scriptAst);
        if (!buildFactsPrepared && importedCompiler.errorMessage != ZR_NULL) {
            ZrParser_Compiler_Error(
                    cs,
                    importedCompiler.errorMessage,
                    importedCompiler.errorLocation);
        }
        ZrParser_CompilerState_Free(&importedCompiler);
    }
    if (scriptAst == ZR_NULL || !buildFactsPrepared) {
        if (scriptAst != ZR_NULL) {
            ZrParser_Ast_Free(cs->state, scriptAst);
        }
        return ZR_NULL;
    }
    if (canonicalizeImports &&
        !ZrParser_ProjectImports_CanonicalizeAst(
                cs->state,
                scriptAst,
                moduleName,
                ZR_NULL,
                importError,
                sizeof(importError),
                &importErrorLocation)) {
        ZrParser_Compiler_Error(
                cs,
                importError[0] != '\0'
                        ? importError
                        : "failed to canonicalize imported module imports",
                importErrorLocation);
        ZrParser_Ast_Free(cs->state, scriptAst);
        return ZR_NULL;
    }

    module = (SZrImportedCompileTimeModule *)ZrCore_Memory_RawMallocWithType(
            cs->state->global,
            sizeof(*module),
            ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (module == ZR_NULL) {
        ZrParser_Ast_Free(cs->state, scriptAst);
        return ZR_NULL;
    }
    ZrCore_Memory_RawSet(module, 0, sizeof(*module));
    module->moduleName = moduleName;
    module->scriptAst = scriptAst;
    ZrCore_Array_Init(
            cs->state,
            &module->compileTimeVariables,
            sizeof(SZrFunctionCompileTimeVariableInfo *),
            ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(
            cs->state,
            &module->compileTimeFunctions,
            sizeof(SZrCompileTimeFunction *),
            ZR_PARSER_INITIAL_CAPACITY_TINY);

    if (!ZrParser_CompileToolExecutionScope_EnterAst(
                cs, scriptAst, module, &executionScope) ||
        !compile_statement_collect_imported_compile_time_declarations(
                cs, module, scriptAst)) {
        ZrParser_CompileToolExecutionScope_Leave(cs, &executionScope);
        compile_statement_free_imported_compile_time_variables(
                cs->state, module);
        compile_statement_free_imported_compile_time_functions(
                cs->state, module);
        ZrParser_Ast_Free(cs->state, scriptAst);
        ZrCore_Memory_RawFreeWithType(
                cs->state->global,
                module,
                sizeof(*module),
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
        return ZR_NULL;
    }
    ZrParser_CompileToolExecutionScope_Leave(cs, &executionScope);
    ZrCore_Array_Push(
            cs->state, &cs->importedCompileTimeModules, &module);
    return module;
}

void ZrParser_CompileTimeImport_RestoreModules(
        SZrCompilerState *cs,
        TZrSize mark) {
    if (cs == ZR_NULL || cs->state == ZR_NULL ||
        !cs->importedCompileTimeModules.isValid ||
        mark > cs->importedCompileTimeModules.length) {
        return;
    }
    while (cs->importedCompileTimeModules.length > mark) {
        TZrSize index = cs->importedCompileTimeModules.length - 1U;
        SZrImportedCompileTimeModule **modulePtr =
                (SZrImportedCompileTimeModule **)ZrCore_Array_Get(
                        &cs->importedCompileTimeModules,
                        index);

        if (modulePtr != ZR_NULL && *modulePtr != ZR_NULL) {
            SZrImportedCompileTimeModule *module = *modulePtr;

            compile_statement_free_imported_compile_time_variables(
                    cs->state, module);
            compile_statement_free_imported_compile_time_functions(
                    cs->state, module);
            if (module->scriptAst != ZR_NULL) {
                ZrParser_Ast_Free(cs->state, module->scriptAst);
            }
            ZrCore_Memory_RawFreeWithType(
                    cs->state->global,
                    module,
                    sizeof(*module),
                    ZR_MEMORY_NATIVE_TYPE_ARRAY);
        }
        cs->importedCompileTimeModules.length = index;
    }
}

TZrBool ZrParser_CompileTimeImport_RegisterModuleAlias(
        SZrCompilerState *cs,
        SZrString *aliasName,
        SZrImportedCompileTimeModule *module,
        SZrFileRange location,
        TZrBool exposeUnqualifiedFunctions) {
    SZrImportedCompileTimeModuleAlias alias;

    if (cs == ZR_NULL || aliasName == ZR_NULL || module == ZR_NULL) {
        return ZR_FALSE;
    }
    alias.aliasName = aliasName;
    alias.module = module;
    ZrCore_Array_Push(
            cs->state, &cs->importedCompileTimeModuleAliases, &alias);
    if (!exposeUnqualifiedFunctions) {
        return ZR_TRUE;
    }
    for (TZrSize index = 0U;
         index < module->compileTimeFunctions.length;
         index++) {
        SZrCompileTimeFunction **function =
                (SZrCompileTimeFunction **)ZrCore_Array_Get(
                        &module->compileTimeFunctions, index);
        if (function != ZR_NULL && *function != ZR_NULL &&
            (*function)->name != ZR_NULL && (*function)->isExported &&
            !compile_statement_register_imported_compile_time_function_alias(
                    cs,
                    (*function)->name,
                    *function,
                    location)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static SZrImportedCompileTimeModule *compile_statement_load_imported_compile_time_module(
        SZrCompilerState *cs,
        SZrString *moduleName) {
    SZrGlobalState *global;
    SZrIo io;
    TZrBytePtr sourceBuffer = ZR_NULL;
    TZrSize sourceSize = 0;
    SZrImportedCompileTimeModule *module = ZR_NULL;
    TZrNativeString moduleNameText;

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->state->global == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_NULL;
    }

    module = compile_statement_find_imported_compile_time_module(cs, moduleName);
    if (module != ZR_NULL) {
        return module;
    }

    global = cs->state->global;
    if (global->sourceLoader == ZR_NULL) {
        return ZR_NULL;
    }

    moduleNameText = compile_statement_get_native_string(moduleName);
    if (moduleNameText == ZR_NULL || !global->sourceLoader(cs->state, moduleNameText, ZR_NULL, &io)) {
        return ZR_NULL;
    }

    if (io.isBinary) {
        SZrIoSource *source;

        source = ZrCore_Io_ReadSourceNew(&io);
        if (io.close != ZR_NULL) {
            io.close(cs->state, io.customData);
        }

        if (source == ZR_NULL ||
            source->modulesLength == 0 ||
            source->modules == ZR_NULL ||
            source->modules[0].entryFunction == ZR_NULL) {
            ZrCore_Io_ReadSourceFree(global, source);
            return ZR_NULL;
        }

        module = (SZrImportedCompileTimeModule *)ZrCore_Memory_RawMallocWithType(global,
                                                                                  sizeof(SZrImportedCompileTimeModule),
                                                                                  ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (module == ZR_NULL) {
            ZrCore_Io_ReadSourceFree(global, source);
            return ZR_NULL;
        }

        ZrCore_Memory_RawSet(module, 0, sizeof(*module));
        module->moduleName = moduleName;
        ZrCore_Array_Init(cs->state,
                          &module->compileTimeVariables,
                          sizeof(SZrFunctionCompileTimeVariableInfo *),
                          source->modules[0].entryFunction->compileTimeVariableInfosLength);
        ZrCore_Array_Init(cs->state,
                          &module->compileTimeFunctions,
                          sizeof(SZrCompileTimeFunction *),
                          source->modules[0].entryFunction->compileTimeFunctionInfosLength);
        if (!compile_statement_collect_imported_compile_time_declarations_from_binary(cs,
                                                                                      module,
                                                                                      source->modules[0].entryFunction)) {
            ZrCore_Io_ReadSourceFree(global, source);
            compile_statement_free_imported_compile_time_variables(cs->state, module);
            compile_statement_free_imported_compile_time_functions(
                    cs->state, module);
            ZrCore_Memory_RawFreeWithType(global,
                                          module,
                                          sizeof(SZrImportedCompileTimeModule),
                                          ZR_MEMORY_NATIVE_TYPE_ARRAY);
            return ZR_NULL;
        }

        ZrCore_Io_ReadSourceFree(global, source);
        ZrCore_Array_Push(cs->state, &cs->importedCompileTimeModules, &module);
        return module;
    }

    sourceBuffer = compile_statement_read_all_from_io(cs->state, &io, &sourceSize);
    if (io.close != ZR_NULL) {
        io.close(cs->state, io.customData);
    }
    if (sourceBuffer == ZR_NULL || sourceSize == 0) {
        if (sourceBuffer != ZR_NULL) {
            ZrCore_Memory_RawFreeWithType(global,
                                          sourceBuffer,
                                          sourceSize + 1,
                                          ZR_MEMORY_NATIVE_TYPE_GLOBAL);
        }
        return ZR_NULL;
    }

    module = ZrParser_CompileTimeImport_LoadSourceModule(
            cs, moduleName, sourceBuffer, sourceSize, ZR_TRUE);
    ZrCore_Memory_RawFreeWithType(global,
                                  sourceBuffer,
                                  sourceSize + 1,
                                  ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    return module;
}

SZrCompileTimeFunction *resolve_imported_compile_time_function(
        SZrCompilerState *cs,
        SZrString *moduleName,
        SZrString *functionName) {
    SZrImportedCompileTimeModule *module;

    if (cs == ZR_NULL || moduleName == ZR_NULL || functionName == ZR_NULL) {
        return ZR_NULL;
    }
    module = compile_statement_load_imported_compile_time_module(cs, moduleName);
    return compile_statement_find_imported_compile_time_function(module, functionName);
}

static TZrBool compile_statement_try_register_imported_compile_time_module_alias(SZrCompilerState *cs,
                                                                                 SZrAstNode *node) {
    SZrVariableDeclaration *decl;
    SZrString *aliasName;
    SZrString *moduleName;
    SZrImportedCompileTimeModule *module;
    SZrImportedCompileTimeModuleAlias alias;
    TZrBool updated = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || !cs->isScriptLevel || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return ZR_TRUE;
    }

    decl = &node->data.variableDeclaration;
    if (decl->pattern == ZR_NULL || decl->pattern->type != ZR_AST_IDENTIFIER_LITERAL || decl->value == ZR_NULL ||
        decl->value->type != ZR_AST_IMPORT_EXPRESSION ||
        decl->value->data.importExpression.modulePath == ZR_NULL ||
        decl->value->data.importExpression.modulePath->type != ZR_AST_STRING_LITERAL ||
        decl->value->data.importExpression.modulePath->data.stringLiteral.value == ZR_NULL) {
        return ZR_TRUE;
    }

    aliasName = decl->pattern->data.identifier.name;
    moduleName = decl->value->data.importExpression.modulePath->data.stringLiteral.value;
    if (aliasName == ZR_NULL || moduleName == ZR_NULL) {
        return ZR_TRUE;
    }

    module = compile_statement_load_imported_compile_time_module(cs, moduleName);
    if (module == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrSize index = 0; index < cs->importedCompileTimeModuleAliases.length; index++) {
        SZrImportedCompileTimeModuleAlias *existing =
                (SZrImportedCompileTimeModuleAlias *)ZrCore_Array_Get(&cs->importedCompileTimeModuleAliases, index);
        if (existing != ZR_NULL && existing->aliasName != ZR_NULL &&
            ZrCore_String_Equal(existing->aliasName, aliasName)) {
            existing->module = module;
            updated = ZR_TRUE;
            break;
        }
    }

    if (!updated) {
        alias.aliasName = aliasName;
        alias.module = module;
        ZrCore_Array_Push(cs->state, &cs->importedCompileTimeModuleAliases, &alias);
    }

    for (TZrSize index = 0; index < module->compileTimeFunctions.length; index++) {
        SZrCompileTimeFunction **funcPtr =
                (SZrCompileTimeFunction **)ZrCore_Array_Get(&module->compileTimeFunctions, index);
        if (funcPtr == ZR_NULL || *funcPtr == ZR_NULL ||
            (*funcPtr)->name == ZR_NULL || !(*funcPtr)->isExported) {
            continue;
        }
        if (!compile_statement_register_imported_compile_time_function_alias(cs,
                                                                             (*funcPtr)->name,
                                                                             *funcPtr,
                                                                             node->location)) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrBool compile_statement_try_register_imported_compile_time_member_alias(SZrCompilerState *cs,
                                                                                 SZrAstNode *node) {
    SZrVariableDeclaration *decl;
    SZrPrimaryExpression *primary;
    SZrString *aliasName;
    SZrString *moduleAliasName;
    SZrString *memberName = ZR_NULL;
    SZrString *relativePath = ZR_NULL;
    SZrImportedCompileTimeModule *module;
    SZrCompileTimeFunction *functionInfo;
    SZrFunctionCompileTimeVariableInfo *variableInfo;
    const SZrFunctionCompileTimePathBinding *bindingInfo = ZR_NULL;
    TZrSize memberCount;

    if (cs == ZR_NULL || node == ZR_NULL || !cs->isScriptLevel || node->type != ZR_AST_VARIABLE_DECLARATION) {
        return ZR_TRUE;
    }

    decl = &node->data.variableDeclaration;
    if (decl->pattern == ZR_NULL || decl->pattern->type != ZR_AST_IDENTIFIER_LITERAL || decl->value == ZR_NULL ||
        decl->value->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_TRUE;
    }

    primary = &decl->value->data.primaryExpression;
    if (primary->property == ZR_NULL || primary->property->type != ZR_AST_IDENTIFIER_LITERAL ||
        primary->property->data.identifier.name == ZR_NULL || primary->members == ZR_NULL || primary->members->count == 0) {
        return ZR_TRUE;
    }

    memberCount = primary->members->count;
    if (!ZrParser_CompileTimeBinding_BuildStaticMemberPath(cs->state, primary->members, 0, 1, &memberName)) {
        return ZR_TRUE;
    }

    aliasName = decl->pattern->data.identifier.name;
    moduleAliasName = primary->property->data.identifier.name;
    if (aliasName == ZR_NULL || moduleAliasName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_TRUE;
    }

    module = compile_statement_find_imported_compile_time_module_alias(cs, moduleAliasName);
    if (module == ZR_NULL) {
        return ZR_TRUE;
    }

    functionInfo = compile_statement_find_exported_compile_time_function(
            module, memberName);
    if (functionInfo != ZR_NULL) {
        return compile_statement_register_imported_compile_time_function_alias(cs,
                                                                              aliasName,
                                                                              functionInfo,
                                                                              node->location);
    }

    variableInfo = compile_statement_find_imported_compile_time_variable(module, memberName);
    if (variableInfo == ZR_NULL) {
        return ZR_TRUE;
    }

    if (!ZrParser_CompileTimeBinding_BuildStaticMemberPath(cs->state,
                                                           primary->members,
                                                           1,
                                                           memberCount,
                                                           &relativePath)) {
        return ZR_TRUE;
    }

    bindingInfo = ZrParser_CompileTimeBinding_FindPath(variableInfo, relativePath);
    if (bindingInfo == ZR_NULL || bindingInfo->targetName == ZR_NULL) {
        return ZR_TRUE;
    }

    if (bindingInfo->targetKind == ZR_COMPILE_TIME_BINDING_TARGET_FUNCTION) {
        functionInfo = compile_statement_find_exported_compile_time_function(
                module, bindingInfo->targetName);
        return functionInfo != ZR_NULL
                       ? compile_statement_register_imported_compile_time_function_alias(cs,
                                                                                         aliasName,
                                                                                         functionInfo,
                                                                                         node->location)
                       : ZR_TRUE;
    }

    return ZR_TRUE;
}

static TZrBool resolve_fixed_array_size(const SZrInferredType *type, TZrSize *fixedSize) {
    if (type == ZR_NULL || fixedSize == ZR_NULL ||
        type->baseType != ZR_VALUE_TYPE_ARRAY || !type->hasArraySizeConstraint) {
        return ZR_FALSE;
    }

    if (type->arrayFixedSize > 0) {
        *fixedSize = type->arrayFixedSize;
        return ZR_TRUE;
    }

    if (type->arrayMinSize > 0 && type->arrayMinSize == type->arrayMaxSize) {
        *fixedSize = type->arrayMinSize;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool compile_statement_node_keeps_variable(const SZrAstNode *node, void *context) {
    const SZrString *name = (const SZrString *)context;
    const SZrAstNode *target = ZR_NULL;

    if (node->type == ZR_AST_ASSIGNMENT_EXPRESSION) {
        target = node->data.assignmentExpression.left;
    } else {
        const SZrAstNode *argument;
        TZrSize index = 0u;

        while ((argument = ZrParser_Ast_NextReferenceArgument(node, &index)) != ZR_NULL) {
            if (argument->type == ZR_AST_IDENTIFIER_LITERAL && argument->data.identifier.name != ZR_NULL &&
                ZrCore_String_Equal(argument->data.identifier.name, (SZrString *)name)) {
                return ZR_FALSE;
            }
        }
    }
    return (TZrBool)(target == ZR_NULL || target->type != ZR_AST_IDENTIFIER_LITERAL ||
                     target->data.identifier.name == ZR_NULL ||
                     !ZrCore_String_Equal(target->data.identifier.name, (SZrString *)name));
}

/* Whether a variable of this name keeps the value of its declaration in the whole current function. A packed array
 * and an array literal have the same type, so a variable that gets a new value can hold either of them. */
static TZrBool compile_statement_variable_keeps_value(SZrCompilerState *cs, SZrString *name) {
    SZrAstNode *root = cs->currentFunctionNode != ZR_NULL ? cs->currentFunctionNode : cs->scriptAst;

    return ZrParser_Ast_Visit(root, compile_statement_node_keeps_variable, name);
}

/* Whether a declaration of this type without a value creates a packed struct array. */
static TZrBool compile_statement_packs_struct_elements(SZrCompilerState *cs, const SZrInferredType *type) {
    TZrSize fixedSize;

    return (TZrBool)(resolve_fixed_array_size(type, &fixedSize) && type->elementTypes.length == 1u &&
                     compiler_find_inline_type_layout_for_inferred(
                             cs,
                             (const SZrInferredType *)ZrCore_Array_Get((SZrArray *)&type->elementTypes, 0u),
                             ZR_NULL,
                             ZR_NULL,
                             ZR_NULL));
}

static void compile_default_fixed_array_initialization(SZrCompilerState *cs,
                                                       TZrUInt32 arraySlot,
                                                       TZrSize fixedSize,
                                                       const SZrInferredType *arrayType,
                                                       SZrFileRange location) {
    SZrTypeValue nullValue;
    TZrUInt32 nullConstantIndex;

    if (cs == ZR_NULL || cs->hasError) {
        return;
    }

    if (arrayType != ZR_NULL && arrayType->baseType == ZR_VALUE_TYPE_ARRAY &&
        arrayType->elementTypes.length == 1u) {
        const SZrInferredType *elementType =
                (const SZrInferredType *)ZrCore_Array_Get(
                        (SZrArray *)&arrayType->elementTypes, 0u);
        TZrUInt32 elementLayoutId;

        if (elementType != ZR_NULL &&
            compiler_find_inline_type_layout_for_inferred(
                    cs, elementType, &elementLayoutId, ZR_NULL, ZR_NULL)) {
            if (fixedSize > UINT16_MAX || elementLayoutId > UINT16_MAX) {
                ZrParser_Compiler_Error(
                        cs,
                        "Inline struct array size or layout identity exceeds the current VM limit",
                        location);
                return;
            }
            emit_instruction(
                    cs,
                    create_instruction_2(
                            ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY),
                            (TZrUInt16)arraySlot,
                            (TZrUInt16)elementLayoutId,
                            (TZrUInt16)fixedSize));
            return;
        }
    }

    if (fixedSize > INT32_MAX) {
        ZrParser_Compiler_Error(cs, "Array size exceeds the VM length limit", location);
        return;
    }
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(CREATE_ARRAY),
                                          (TZrUInt16)arraySlot, (TZrInt32)fixedSize));

    ZrCore_Value_ResetAsNull(&nullValue);
    nullConstantIndex = add_constant(cs, &nullValue);

    for (TZrSize i = 0; i < fixedSize; i++) {
        SZrTypeValue indexValue;
        TZrUInt32 valueSlot = allocate_stack_slot(cs);
        TZrUInt32 indexSlot;

        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                              (TZrUInt16)valueSlot,
                                              (TZrInt32)nullConstantIndex));

        ZrCore_Value_InitAsInt(cs->state, &indexValue, (TZrInt64)i);
        indexSlot = allocate_stack_slot(cs);
        emit_constant_to_slot_local(cs, indexSlot, &indexValue, location);

        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(SET_BY_INDEX),
                                              (TZrUInt16)valueSlot,
                                              (TZrUInt16)arraySlot,
                                              (TZrUInt16)indexSlot));
        ZrParser_Compiler_TrimStackBy(cs, 2);
    }

}

static TZrBool note_using_resource_slot_type_hint(SZrCompilerState *cs,
                                                  SZrAstNode *resource,
                                                  TZrUInt32 targetSlot) {
    SZrInferredType resourceType;
    TZrBool ok = ZR_TRUE;

    if (cs == ZR_NULL || resource == ZR_NULL || targetSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_SemanticMetadata_InferUsingResourceType(cs, resource, &resourceType)) {
        ok = compiler_register_stack_slot_type_hint(cs, targetSlot, &resourceType);
    } else if (cs->hasError) {
        ok = ZR_FALSE;
    }
    ZrParser_InferredType_Free(cs->state, &resourceType);
    return ok;
}

static SZrString *create_hidden_using_local_name(SZrCompilerState *cs) {
    TZrChar buffer[ZR_PARSER_GENERATED_NAME_BUFFER_LENGTH];
    int length;

    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return ZR_NULL;
    }

    length = snprintf(buffer,
                      sizeof(buffer),
                      "__zr_using_%u_%u",
                      (unsigned)cs->scopeStack.length,
                      (unsigned)cs->localVars.length);
    if (length < 0) {
        return ZR_NULL;
    }

    if ((size_t)length >= sizeof(buffer)) {
        length = (int)sizeof(buffer) - 1;
        buffer[length] = '\0';
    }

    return ZrCore_String_Create(cs->state, buffer, (TZrSize)length);
}

static TZrBool compile_using_resource_slot(SZrCompilerState *cs,
                                           SZrAstNode *resource,
                                           const SZrInferredType *resourceType,
                                           TZrUInt32 *slot) {
    TZrUInt32 targetSlot;
    TZrUInt32 valueSlot;
    SZrString *hiddenName;
    TZrUInt32 existingLocalSlot;

    if (slot == ZR_NULL || cs == ZR_NULL || resource == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (resource->type == ZR_AST_IDENTIFIER_LITERAL && resource->data.identifier.name != ZR_NULL) {
        existingLocalSlot = find_local_var_with_context(
                cs,
                resource->data.identifier.name,
                resource->data.identifier.syntaxContext);
        if (existingLocalSlot != ZR_PARSER_SLOT_NONE) {
            *slot = existingLocalSlot;
            return ZR_TRUE;
        }
    }

    hiddenName = create_hidden_using_local_name(cs);
    if (hiddenName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to create using resource slot", resource->location);
        return ZR_FALSE;
    }

    targetSlot = allocate_local_var(cs, hiddenName);
    if (resourceType != ZR_NULL) {
        ZrParser_TypeEnvironment_RegisterVariable(cs->state, cs->typeEnv, hiddenName, resourceType);
        if (!compiler_register_stack_slot_type_hint(cs, targetSlot, resourceType)) {
            return ZR_FALSE;
        }
    }
    ZrParser_Expression_Compile(cs, resource);
    if (cs->hasError || cs->stackSlotCount == 0) {
        return ZR_FALSE;
    }

    valueSlot = cs->lastExpressionSlot;
    if (valueSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Using resource expression did not produce a value", resource->location);
        return ZR_FALSE;
    }
    if (!note_using_resource_slot_type_hint(cs, resource, targetSlot)) {
        ZrParser_Compiler_Error(cs, "Failed to record using resource slot type", resource->location);
        return ZR_FALSE;
    }
    if (valueSlot != targetSlot) {
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)targetSlot,
                                              (TZrInt32)valueSlot));
    }

    ZrParser_Compiler_TrimStackToSlot(cs, targetSlot);
    *slot = targetSlot;
    return ZR_TRUE;
}

static TZrBool register_plugin_guard_scoped_owner_cleanup(SZrCompilerState *cs,
                                                          TZrUInt32 resourceSlot,
                                                          SZrFileRange location) {
    SZrString *hiddenName;
    TZrUInt32 ownerSlot;

    if (cs == ZR_NULL || cs->hasError || resourceSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }

    hiddenName = create_hidden_using_local_name(cs);
    if (hiddenName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to create plugin guard scoped owner", location);
        return ZR_FALSE;
    }

    ownerSlot = allocate_local_var(cs, hiddenName);
    if (ownerSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to allocate plugin guard scoped owner", location);
        return ZR_FALSE;
    }

    if (!emit_module_plain_share_helper_call(cs, resourceSlot, ownerSlot, location)) {
        return ZR_FALSE;
    }

    compiler_register_scope_cleanup_slot(cs,
                                         ownerSlot,
                                         ZR_OWNERSHIP_BUILTIN_KIND_DROP,
                                         ZR_PARSER_SLOT_NONE);
    return !cs->hasError;
}

static TZrBool compile_using_union_pattern_compare(SZrCompilerState *cs,
                                                   SZrUsingStatement *stmt,
                                                   TZrUInt32 resourceSlot,
                                                   SZrString *resourceTypeName,
                                                   TZrUInt32 *outCompareSlot,
                                                   SZrAstNodeArray **outBindings,
                                                   SZrAstNode **outVariant) {
    SZrString *variantName = ZR_NULL;
    SZrAstNodeArray *bindings = ZR_NULL;
    SZrAstNode *variant = ZR_NULL;
    SZrString *tagMemberName;
    TZrUInt32 tagMemberId;
    TZrUInt32 tagSlot;
    TZrUInt32 variantSlot;
    TZrUInt32 compareSlot;
    EZrInstructionCode compareOpcode;

    if (outCompareSlot != ZR_NULL) {
        *outCompareSlot = ZR_PARSER_SLOT_NONE;
    }
    if (outBindings != ZR_NULL) {
        *outBindings = ZR_NULL;
    }
    if (outVariant != ZR_NULL) {
        *outVariant = ZR_NULL;
    }
    if (cs == ZR_NULL || stmt == ZR_NULL || stmt->pattern == ZR_NULL ||
        resourceTypeName == ZR_NULL || outCompareSlot == ZR_NULL ||
        outBindings == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (stmt->guardTypeInfo != ZR_NULL) {
        if (!try_resolve_union_variant_pattern_with_type_annotation(cs,
                                                                    stmt->pattern,
                                                                    stmt->guardTypeInfo,
                                                                    resourceTypeName,
                                                                    &variantName,
                                                                    &bindings,
                                                                    &variant)) {
            ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
            return ZR_FALSE;
        }
    } else if (!try_resolve_union_variant_pattern_for_type(cs,
                                                           stmt->pattern,
                                                           resourceTypeName,
                                                           &variantName,
                                                           &bindings,
                                                           &variant)) {
        ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
        return ZR_FALSE;
    }
    if (cs->hasError || variantName == ZR_NULL) {
        return ZR_TRUE;
    }

    tagMemberName = ZrCore_String_CreateFromNative(cs->state, "__zr_unionVariant");
    if (tagMemberName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to allocate union variant tag member name", stmt->pattern->location);
        return ZR_TRUE;
    }

    tagMemberId = compiler_get_or_add_member_entry(cs, tagMemberName);
    if (tagMemberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to register union variant tag member", stmt->pattern->location);
        return ZR_TRUE;
    }

    tagSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                          (TZrUInt16)tagSlot,
                                          (TZrUInt16)resourceSlot,
                                          (TZrUInt16)tagMemberId));

    variantSlot = emit_string_constant(cs, variantName);
    if (variantSlot == ZR_PARSER_SLOT_NONE || cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to emit union variant tag constant", stmt->pattern->location);
        return ZR_TRUE;
    }

    compareOpcode = compiler_select_binary_equality_opcode(ZR_FALSE,
                                                           ZR_TRUE,
                                                           ZR_VALUE_TYPE_STRING,
                                                           ZR_VALUE_TYPE_STRING);
    compareSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_2(compareOpcode,
                                          (TZrUInt16)compareSlot,
                                          (TZrUInt16)tagSlot,
                                          (TZrUInt16)variantSlot));

    *outCompareSlot = compareSlot;
    *outBindings = bindings;
    if (outVariant != ZR_NULL) {
        *outVariant = variant;
    }
    return ZR_TRUE;
}

static TZrBool using_pattern_is_legacy_union_variant_binder(SZrAstNode *pattern) {
    return pattern != ZR_NULL &&
           (pattern->type == ZR_AST_IDENTIFIER_LITERAL ||
            pattern->type == ZR_AST_PRIMARY_EXPRESSION);
}

static void compile_using_union_pattern_bindings(SZrCompilerState *cs,
                                                 TZrUInt32 resourceSlot,
                                                 SZrAstNodeArray *bindings,
                                                 SZrAstNode *variant,
                                                 SZrString *resourceTypeName,
                                                 SZrFileRange location) {
    if (cs == ZR_NULL || bindings == ZR_NULL || cs->hasError) {
        return;
    }

    for (TZrSize index = 0; index < bindings->count; index++) {
        SZrAstNode *bindingNode = bindings->nodes[index];
        TZrChar memberNameBuffer[ZR_PARSER_DECLARATION_BUFFER_LENGTH];
        TZrInt32 written;
        SZrString *memberName;
        TZrUInt32 memberId;
        TZrUInt32 localSlot;
        TZrUInt32 valueSlot;
        TZrUInt32 bindingValueSlot;
        TZrBool moveBinding;
        TZrBool payloadDefaultsToBorrow;
        TZrBool needsBorrow;

        if (bindingNode == ZR_NULL || bindingNode->type != ZR_AST_IDENTIFIER_LITERAL ||
            bindingNode->data.identifier.name == ZR_NULL) {
            ZrParser_Compiler_Error(cs,
                                    "Union using pattern binding must be an identifier",
                                    bindingNode != ZR_NULL ? bindingNode->location : location);
            return;
        }

        written = snprintf(memberNameBuffer,
                           sizeof(memberNameBuffer),
                           "__zr_unionPayload%u",
                           (unsigned)index);
        if (written <= 0 || (TZrSize)written >= sizeof(memberNameBuffer)) {
            ZrParser_Compiler_Error(cs, "Union payload member name is too long", location);
            return;
        }

        memberName = ZrCore_String_Create(cs->state, memberNameBuffer, (TZrSize)written);
        if (memberName == ZR_NULL) {
            ZrParser_Compiler_Error(cs, "Failed to allocate union payload member name", location);
            return;
        }

        memberId = compiler_get_or_add_member_entry(cs, memberName);
        if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
            ZrParser_Compiler_Error(cs, "Failed to register union payload member", location);
            return;
        }

        localSlot = allocate_local_var_with_context(
                cs,
                bindingNode->data.identifier.name,
                bindingNode->data.identifier.syntaxContext);
        valueSlot = allocate_stack_slot(cs);
        emit_instruction(cs,
                         create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                              (TZrUInt16)valueSlot,
                                              (TZrUInt16)resourceSlot,
                                              (TZrUInt16)memberId));
        bindingValueSlot = valueSlot;
        moveBinding = bindingNode->data.identifier.isMoveBinding;
        payloadDefaultsToBorrow = union_variant_payload_binding_defaults_to_borrow(variant, index, ZR_FALSE);
        needsBorrow = union_variant_payload_binding_defaults_to_borrow(variant, index, moveBinding);
        if (needsBorrow) {
            TZrUInt32 borrowSlot = allocate_stack_slot(cs);

            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED),
                                                  (TZrUInt16)borrowSlot,
                                                  (TZrUInt16)valueSlot,
                                                  0));
            bindingValueSlot = borrowSlot;
        }
        if (moveBinding && payloadDefaultsToBorrow) {
            if (!emit_member_slot_set_null(cs, resourceSlot, memberId, location)) {
                return;
            }
        }
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)localSlot,
                                              (TZrInt32)bindingValueSlot));
        register_union_variant_payload_binding_type(cs,
                                                    variant,
                                                    resourceTypeName,
                                                    index,
                                                    bindingNode->data.identifier.name,
                                                    moveBinding);
        ZrParser_Compiler_TrimStackBy(cs, needsBorrow ? 2u : 1u);
    }
}

static void compile_using_plugin_guard_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrUsingStatement *stmt;
    SZrString *bindingName;
    TZrUInt32 resourceSlot;
    TZrUInt32 valueSlot;
    TZrUInt32 localSlot;
    TZrUInt32 activateOffset;
    SZrInferredType resourceType;
    SZrString *moduleName = ZR_NULL;
    SZrAstNode *modulePathNode;
    TZrSize elseLabelId;
    TZrSize endLabelId = ZR_PARSER_LABEL_ID_NONE;
    TZrInstruction jumpIfInst;
    TZrSize jumpIfIndex;
    TZrInstruction jumpEndInst;
    TZrSize jumpEndIndex;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    stmt = &node->data.usingStatement;
    if (stmt->resource == ZR_NULL || stmt->resource->type != ZR_AST_IMPORT_EXPRESSION ||
        stmt->pattern == ZR_NULL || stmt->pattern->type != ZR_AST_IDENTIFIER_LITERAL ||
        stmt->pattern->data.identifier.name == ZR_NULL || stmt->body == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "Using import guard requires `using (let name = import(...)) { ... }`",
                                node->location);
        return;
    }

    bindingName = stmt->pattern->data.identifier.name;
    if (!ZrParser_Compiler_ValidateUsingPluginGuardEscape(cs, stmt)) {
        return;
    }

    enter_scope(cs);

    modulePathNode = stmt->resource->data.importExpression.modulePath;
    if (modulePathNode == ZR_NULL || modulePathNode->type != ZR_AST_STRING_LITERAL ||
        modulePathNode->data.stringLiteral.value == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Using import guard requires a normalized string module path", node->location);
        exit_scope(cs);
        return;
    }

    valueSlot = ZrParser_Compiler_EmitImportGuardModuleExpression(cs,
                                                                  modulePathNode->data.stringLiteral.value,
                                                                  stmt->resource->location);
    if (cs->hasError || valueSlot == ZR_PARSER_SLOT_NONE) {
        exit_scope(cs);
        return;
    }
    resourceSlot = valueSlot;
    ZrParser_Compiler_TrimStackToSlot(cs, resourceSlot);

    activateOffset = (TZrUInt32)cs->instructionCount;
    localSlot = bind_existing_stack_slot_as_local_var_with_context(
            cs,
            bindingName,
            stmt->pattern->data.identifier.syntaxContext,
            resourceSlot,
            activateOffset);
    if (localSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to bind using import guard variable", stmt->pattern->location);
        exit_scope(cs);
        return;
    }

    moduleName = modulePathNode->data.stringLiteral.value;
    if (cs->typeEnv != ZR_NULL) {
        if (moduleName != ZR_NULL) {
            ZrParser_InferredType_InitFull(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, moduleName);
        } else {
            ZrParser_InferredType_Init(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT);
        }
        ZrParser_TypeEnvironment_RegisterVariable(cs->state, cs->typeEnv, bindingName, &resourceType);
        ZrParser_InferredType_Free(cs->state, &resourceType);
    }

    elseLabelId = create_label(cs);
    endLabelId = create_label(cs);
    jumpIfInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF), (TZrUInt16)resourceSlot, 0);
    jumpIfIndex = cs->instructionCount;
    emit_instruction(cs, jumpIfInst);
    add_pending_jump(cs, jumpIfIndex, elseLabelId);

    if (!register_plugin_guard_scoped_owner_cleanup(cs, resourceSlot, stmt->resource->location)) {
        exit_scope(cs);
        return;
    }

    ZrParser_Statement_Compile(cs, stmt->body);
    exit_scope(cs);
    if (cs->hasError) {
        return;
    }

    jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
    jumpEndIndex = cs->instructionCount;
    emit_instruction(cs, jumpEndInst);
    add_pending_jump(cs, jumpEndIndex, endLabelId);

    resolve_label(cs, elseLabelId);
    if (stmt->elseBody != ZR_NULL) {
        ZrParser_Statement_Compile(cs, stmt->elseBody);
        if (cs->hasError) {
            return;
        }
    }
    resolve_label(cs, endLabelId);
}

static TZrBool compile_using_import_variant_guard_binding(SZrCompilerState *cs,
                                                          SZrAstNodeArray *bindings,
                                                          SZrAstNode *variant,
                                                          TZrUInt32 resourceSlot,
                                                          SZrString *moduleName,
                                                          SZrFileRange location) {
    SZrAstNode *bindingNode;
    TZrUInt32 localSlot;

    if (cs == ZR_NULL || bindings == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (bindings->count != 1u) {
        ZrParser_Compiler_Error(cs,
                                "Using import variant guard requires exactly one payload binding",
                                location);
        return ZR_FALSE;
    }

    bindingNode = bindings->nodes[0];
    if (bindingNode == ZR_NULL || bindingNode->type != ZR_AST_IDENTIFIER_LITERAL ||
        bindingNode->data.identifier.name == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "Union using pattern binding must be an identifier",
                                bindingNode != ZR_NULL ? bindingNode->location : location);
        return ZR_FALSE;
    }

    localSlot = allocate_local_var_with_context(
            cs,
            bindingNode->data.identifier.name,
            bindingNode->data.identifier.syntaxContext);
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                          (TZrUInt16)localSlot,
                                          (TZrInt32)resourceSlot));
    if (cs->typeEnv != ZR_NULL && moduleName != ZR_NULL) {
        SZrInferredType resourceType;

        ZrParser_InferredType_InitFull(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, moduleName);
        ZrParser_TypeEnvironment_RegisterVariable(cs->state,
                                                  cs->typeEnv,
                                                  bindingNode->data.identifier.name,
                                                  &resourceType);
        ZrParser_InferredType_Free(cs->state, &resourceType);
    } else {
        register_union_variant_payload_binding_type(cs,
                                                    variant,
                                                    ZR_NULL,
                                                    0u,
                                                    bindingNode->data.identifier.name,
                                                    ZR_FALSE);
    }
    return !cs->hasError;
}

static TZrBool using_import_guard_annotation_is_plugin_load_available(SZrCompilerState *cs,
                                                                      SZrType *typeInfo) {
    SZrString *typeName;
    const TZrChar *typeNameText;

    typeName = extract_type_name_string(cs, typeInfo);
    if (typeName == ZR_NULL) {
        return ZR_FALSE;
    }

    typeNameText = ZrCore_String_GetNativeString(typeName);
    return typeNameText != ZR_NULL && strcmp(typeNameText, "PluginLoad.Available") == 0;
}

static TZrBool try_resolve_builtin_plugin_load_available_import_guard(SZrCompilerState *cs,
                                                                      SZrAstNode *pattern,
                                                                      SZrType *guardTypeInfo,
                                                                      SZrAstNodeArray **outBindings,
                                                                      TZrBool *outHandled) {
    if (outHandled != ZR_NULL) {
        *outHandled = ZR_FALSE;
    }
    if (cs == ZR_NULL || pattern == ZR_NULL || guardTypeInfo == ZR_NULL ||
        outBindings == ZR_NULL || outHandled == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!using_import_guard_annotation_is_plugin_load_available(cs, guardTypeInfo)) {
        return ZR_TRUE;
    }

    *outHandled = ZR_TRUE;
    if (pattern->type != ZR_AST_DESTRUCTURING_ARRAY) {
        ZrParser_Compiler_Error(cs,
                                "PluginLoad.Available import guard requires tuple destructuring",
                                pattern->location);
        return ZR_FALSE;
    }

    *outBindings = pattern->data.destructuringArray.keys;
    return *outBindings != ZR_NULL;
}

static void compile_using_import_variant_guard_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrUsingStatement *stmt;
    SZrAstNode *modulePathNode;
    SZrString *dynamicModuleTypeName = ZR_NULL;
    SZrString *unionTypeName = ZR_NULL;
    SZrString *variantName = ZR_NULL;
    SZrAstNodeArray *bindings = ZR_NULL;
    SZrAstNode *variant = ZR_NULL;
    TZrUInt32 resourceSlot;
    TZrSize elseLabelId;
    TZrSize endLabelId;
    TZrInstruction jumpIfInst;
    TZrSize jumpIfIndex;
    TZrInstruction jumpEndInst;
    TZrSize jumpEndIndex;
    TZrBool isBuiltinPluginLoadAvailableGuard = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    stmt = &node->data.usingStatement;
    if (stmt->resource == ZR_NULL ||
        stmt->resource->type != ZR_AST_IMPORT_EXPRESSION ||
        stmt->pattern == ZR_NULL ||
        stmt->body == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "Using import variant guard requires an import pattern",
                                node->location);
        return;
    }

    if (stmt->guardTypeInfo != ZR_NULL) {
        if (!try_resolve_builtin_plugin_load_available_import_guard(cs,
                                                                    stmt->pattern,
                                                                    stmt->guardTypeInfo,
                                                                    &bindings,
                                                                    &isBuiltinPluginLoadAvailableGuard)) {
            if (!cs->hasError) {
                ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
            }
            return;
        }
        if (!isBuiltinPluginLoadAvailableGuard &&
            !try_resolve_union_variant_pattern_annotation(cs,
                                                          stmt->pattern,
                                                          stmt->guardTypeInfo,
                                                          &unionTypeName,
                                                          &variantName,
                                                          &bindings,
                                                          &variant)) {
            ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
            return;
        }
    } else {
        dynamicModuleTypeName = ZrCore_String_Create(cs->state, "DynamicModule", strlen("DynamicModule"));
        if (dynamicModuleTypeName == ZR_NULL ||
            !try_resolve_union_variant_pattern_for_type(cs,
                                                        stmt->pattern,
                                                        dynamicModuleTypeName,
                                                        &variantName,
                                                        &bindings,
                                                        &variant)) {
            ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
            return;
        }
    }
    if (cs->hasError) {
        return;
    }
    if ((!isBuiltinPluginLoadAvailableGuard && variant == ZR_NULL) || bindings == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Unable to resolve using union pattern", stmt->pattern->location);
        return;
    }
    if (!isBuiltinPluginLoadAvailableGuard && !variant->data.unionVariant.isDefaultUsingVariant) {
        ZrParser_Compiler_Error(cs,
                                "Using import variant guard requires the annotated variant to be marked with '@'",
                                stmt->guardTypeInfo != ZR_NULL ? node->location : stmt->pattern->location);
        return;
    }
    ZR_UNUSED_PARAMETER(unionTypeName);
    ZR_UNUSED_PARAMETER(variantName);

    modulePathNode = stmt->resource->data.importExpression.modulePath;
    if (modulePathNode == ZR_NULL ||
        modulePathNode->type != ZR_AST_STRING_LITERAL ||
        modulePathNode->data.stringLiteral.value == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Using import guard requires a normalized string module path", node->location);
        return;
    }

    if (!ZrParser_Compiler_ValidateUsingPluginGuardEscapeBindings(cs,
                                                                  stmt,
                                                                  bindings,
                                                                  modulePathNode->data.stringLiteral.value)) {
        return;
    }

    resourceSlot = ZrParser_Compiler_EmitImportGuardModuleExpression(cs,
                                                                     modulePathNode->data.stringLiteral.value,
                                                                     stmt->resource->location);
    if (cs->hasError || resourceSlot == ZR_PARSER_SLOT_NONE) {
        return;
    }
    ZrParser_Compiler_TrimStackToSlot(cs, resourceSlot);

    elseLabelId = create_label(cs);
    endLabelId = create_label(cs);
    jumpIfInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF), (TZrUInt16)resourceSlot, 0);
    jumpIfIndex = cs->instructionCount;
    emit_instruction(cs, jumpIfInst);
    add_pending_jump(cs, jumpIfIndex, elseLabelId);

    enter_scope(cs);
    if (!register_plugin_guard_scoped_owner_cleanup(cs, resourceSlot, stmt->resource->location)) {
        exit_scope(cs);
        return;
    }
    if (!compile_using_import_variant_guard_binding(cs,
                                                    bindings,
                                                    variant,
                                                    resourceSlot,
                                                    modulePathNode->data.stringLiteral.value,
                                                    stmt->pattern->location)) {
        exit_scope(cs);
        return;
    }
    ZrParser_Statement_Compile(cs, stmt->body);
    if (cs->hasError) {
        exit_scope(cs);
        return;
    }
    exit_scope(cs);

    jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
    jumpEndIndex = cs->instructionCount;
    emit_instruction(cs, jumpEndInst);
    add_pending_jump(cs, jumpEndIndex, endLabelId);

    resolve_label(cs, elseLabelId);
    if (stmt->elseBody != ZR_NULL) {
        ZrParser_Statement_Compile(cs, stmt->elseBody);
        if (cs->hasError) {
            return;
        }
    }
    resolve_label(cs, endLabelId);
}

static void compile_using_pattern_guard_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrUsingStatement *stmt;
    SZrInferredType resourceType;
    TZrBool hasResourceType;
    TZrUInt32 resourceSlot = ZR_PARSER_SLOT_NONE;
    TZrUInt32 compareSlot = ZR_PARSER_SLOT_NONE;
    SZrAstNodeArray *bindings = ZR_NULL;
    SZrAstNode *patternVariant = ZR_NULL;
    TZrSize elseLabelId;
    TZrSize endLabelId;
    TZrInstruction jumpIfInst;
    TZrSize jumpIfIndex;
    TZrInstruction jumpEndInst;
    TZrSize jumpEndIndex;
    TZrBool hasBlockBody;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    stmt = &node->data.usingStatement;
    if (stmt->resource == ZR_NULL ||
        stmt->pattern == ZR_NULL ||
        (stmt->isBlockScoped && stmt->body == ZR_NULL)) {
        ZrParser_Compiler_Error(cs, "Using pattern guard is incomplete", node->location);
        return;
    }
    if (!stmt->isBlockScoped && stmt->elseBody != ZR_NULL) {
        ZrParser_Compiler_Error(cs, "using else requires a block-scoped using guard", node->location);
        return;
    }
    hasBlockBody = (TZrBool)(stmt->body != ZR_NULL);

    if (stmt->resource->type == ZR_AST_IMPORT_EXPRESSION &&
        (stmt->guardTypeInfo != ZR_NULL ||
         stmt->pattern->type == ZR_AST_DESTRUCTURING_ARRAY ||
         stmt->pattern->type == ZR_AST_OBJECT_LITERAL)) {
        compile_using_import_variant_guard_statement(cs, node);
        return;
    }

    if (stmt->guardTypeInfo == ZR_NULL &&
        using_pattern_is_legacy_union_variant_binder(stmt->pattern)) {
        ZrParser_Compiler_Error(
                cs,
                "Union using guard requires destructuring with a variant annotation; use `using (var [x]: Union.Variant = value)` or a default '@' variant with `[x]`/`{field}`",
                stmt->pattern->location);
        return;
    }

    ZrParser_InferredType_Init(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT);
    hasResourceType = ZrParser_SemanticMetadata_InferUsingResourceType(cs, stmt->resource, &resourceType);
    if (cs->hasError || !hasResourceType || resourceType.typeName == ZR_NULL) {
        ZrParser_InferredType_Free(cs->state, &resourceType);
        ZrParser_Compiler_Error(cs, "Using pattern guard requires a named union resource", stmt->resource->location);
        return;
    }

    if (!compile_using_resource_slot(cs, stmt->resource, &resourceType, &resourceSlot)) {
        ZrParser_InferredType_Free(cs->state, &resourceType);
        return;
    }

    if (!compile_using_union_pattern_compare(cs,
                                             stmt,
                                             resourceSlot,
                                             resourceType.typeName,
                                             &compareSlot,
                                             &bindings,
                                             &patternVariant)) {
        ZrParser_InferredType_Free(cs->state, &resourceType);
        return;
    }
    if (cs->hasError || compareSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_InferredType_Free(cs->state, &resourceType);
        return;
    }

    elseLabelId = create_label(cs);
    if (hasBlockBody) {
        endLabelId = create_label(cs);
    }
    jumpIfInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP_IF), (TZrUInt16)compareSlot, 0);
    jumpIfIndex = cs->instructionCount;
    emit_instruction(cs, jumpIfInst);
    add_pending_jump(cs, jumpIfIndex, elseLabelId);

    if (hasBlockBody) {
        enter_scope(cs);
    }
    compile_using_union_pattern_bindings(cs,
                                         resourceSlot,
                                         bindings,
                                         patternVariant,
                                         resourceType.typeName,
                                         stmt->pattern != ZR_NULL ? stmt->pattern->location : node->location);
    ZrParser_InferredType_Free(cs->state, &resourceType);
    if (cs->hasError) {
        if (hasBlockBody) {
            exit_scope(cs);
        }
        return;
    }
    if (!hasBlockBody) {
        resolve_label(cs, elseLabelId);
        return;
    }

    ZrParser_Statement_Compile(cs, stmt->body);
    if (cs->hasError) {
        exit_scope(cs);
        return;
    }
    exit_scope(cs);

    jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);
    jumpEndIndex = cs->instructionCount;
    emit_instruction(cs, jumpEndInst);
    add_pending_jump(cs, jumpEndIndex, endLabelId);

    resolve_label(cs, elseLabelId);
    if (stmt->elseBody != ZR_NULL) {
        ZrParser_Statement_Compile(cs, stmt->elseBody);
        if (cs->hasError) {
            return;
        }
    }
    resolve_label(cs, endLabelId);
}

// 编译变量声明
TZrBool compile_statement_register_semantic_local(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        const SZrInferredType *resolvedType,
        TZrUInt32 stackSlot,
        SZrAstNode *declarationNode,
        SZrFileRange sourceRange,
        TZrBool initialized) {
    SZrInferredType defaultType;
    const SZrInferredType *type = resolvedType;
    TZrBool defaultTypeInitialized = ZR_FALSE;
    TZrBool success;

    if (type == ZR_NULL) {
        ZrParser_InferredType_Init(cs->state, &defaultType, ZR_VALUE_TYPE_OBJECT);
        type = &defaultType;
        defaultTypeInitialized = ZR_TRUE;
    }
    success = (TZrBool)(cs->typeEnv != ZR_NULL &&
                        ZrParser_TypeEnvironment_RegisterVariableExWithContext(
                                cs->state,
                                cs->typeEnv,
                                name,
                                type,
                                declarationNode,
                                sourceRange,
                                syntaxContext) &&
                        compiler_refine_member_callable_variable_binding(
                                cs, name, syntaxContext, declarationNode, type) &&
                        compiler_semantic_ir_register_local(
                                cs, name, syntaxContext, stackSlot, sourceRange, initialized));
    if (defaultTypeInitialized) {
        ZrParser_InferredType_Free(cs->state, &defaultType);
    }
    if (!success) {
        ZrParser_Compiler_Error(
                cs, "Failed to register variable in pre-execution Semantic IR", sourceRange);
    }
    return success;
}

static TZrUInt32 compile_variable_mutable_reference_source_slot(
        SZrCompilerState *cs,
        SZrAstNode *initializer,
        const SZrInferredType *initializerType) {
    SZrConstructExpression *construct;

    if (cs == ZR_NULL || initializer == ZR_NULL || initializerType == ZR_NULL ||
        initializerType->referenceAccess != ZR_REFERENCE_ACCESS_WRITABLE ||
        initializerType->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_LOANED) {
        return ZR_PARSER_SLOT_NONE;
    }
    if (initializer->type != ZR_AST_CONSTRUCT_EXPRESSION) {
        return ZR_PARSER_SLOT_NONE;
    }

    construct = &initializer->data.constructExpression;
    if (construct->builtinKind != ZR_OWNERSHIP_BUILTIN_KIND_LOAN ||
        construct->target == ZR_NULL ||
        construct->target->type != ZR_AST_IDENTIFIER_LITERAL ||
        construct->target->data.identifier.name == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }
    return find_local_var_with_context(
            cs,
            construct->target->data.identifier.name,
            construct->target->data.identifier.syntaxContext);
}

static void compile_variable_declaration(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    compile_statement_trace("compile_variable_declaration enter node=%p patternType=%d valueType=%d",
                            (void *)node,
                            node->data.variableDeclaration.pattern != ZR_NULL
                                    ? (int)node->data.variableDeclaration.pattern->type
                                    : -1,
                            node->data.variableDeclaration.value != ZR_NULL
                                    ? (int)node->data.variableDeclaration.value->type
                                    : -1);
    
    if (node->type != ZR_AST_VARIABLE_DECLARATION) {
        ZrParser_Compiler_Error(cs, "Expected variable declaration", node->location);
        return;
    }
    
    SZrVariableDeclaration *decl = &node->data.variableDeclaration;
    
    // 检查 pattern 是否存在
    if (decl->pattern == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Variable declaration pattern is null", node->location);
        return;
    }
    if (!ZrParser_Compiler_ValidateVariableDeclaration(cs, node)) {
        return;
    }
    
    // 处理单个变量声明（标识符 pattern）
    if (decl->pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
        SZrString *varName = decl->pattern->data.identifier.name;
        SZrInferredType resolvedType;
        SZrInferredType initializerType;
        EZrInstructionCode initializerConversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
        TZrBool resolvedTypeInitialized = ZR_FALSE;
        TZrBool initializerTypeInitialized = ZR_FALSE;
        TZrBool hasResolvedType = ZR_FALSE;
        TZrBool hasInlineLocalLayout = ZR_FALSE;
        TZrUInt32 sharedStructSlot = ZR_PARSER_SLOT_NONE;
        if (varName == ZR_NULL) {
            ZrParser_Compiler_Error(cs, "Variable name is null", node->location);
            return;
        }

        compile_statement_trace("var decl identifier name=%p typeInfo=%p value=%p",
                                (void *)varName,
                                (void *)decl->typeInfo,
                                (void *)decl->value);

        if (decl->typeInfo != ZR_NULL) {
            compile_statement_trace("var decl infer from explicit type start");
            ZrParser_InferredType_Init(cs->state, &resolvedType, ZR_VALUE_TYPE_OBJECT);
            resolvedTypeInitialized = ZR_TRUE;
            hasResolvedType = ZrParser_AstTypeToInferredType_Convert(cs, decl->typeInfo, &resolvedType);
            compile_statement_trace("var decl infer from explicit type done success=%d baseType=%d typeName=%p",
                                    (int)hasResolvedType,
                                    resolvedTypeInitialized ? (int)resolvedType.baseType : -1,
                                    resolvedTypeInitialized ? (void *)resolvedType.typeName : ZR_NULL);
        } else if (decl->value != ZR_NULL) {
            compile_statement_trace("var decl infer from initializer start valueType=%d", (int)decl->value->type);
            ZrParser_InferredType_Init(cs->state, &resolvedType, ZR_VALUE_TYPE_OBJECT);
            resolvedTypeInitialized = ZR_TRUE;
            hasResolvedType = ZrParser_ExpressionType_Infer(cs, decl->value, &resolvedType);
            if (hasResolvedType) {
                (void)compiler_expression_consume_auto_loaded_property_reference(
                        decl->value, &resolvedType);
            }
            compile_statement_trace("var decl infer from initializer done success=%d baseType=%d typeName=%p hasError=%d",
                                    (int)hasResolvedType,
                                    resolvedTypeInitialized ? (int)resolvedType.baseType : -1,
                                    resolvedTypeInitialized ? (void *)resolvedType.typeName : ZR_NULL,
                                    (int)cs->hasError);
        }

        if (cs->hasError) {
            if (resolvedTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &resolvedType);
            }
            return;
        }

        hasInlineLocalLayout =
                hasResolvedType &&
                compile_statement_type_has_inline_byte_layout(cs, &resolvedType);

        if (decl->typeInfo != ZR_NULL && decl->value != ZR_NULL && hasResolvedType) {
            compile_statement_trace("var decl compatibility check start");
            ZrParser_InferredType_Init(cs->state, &initializerType, ZR_VALUE_TYPE_OBJECT);
            initializerTypeInitialized = ZR_TRUE;
            if (!ZrParser_ExpressionType_Infer(cs, decl->value, &initializerType)) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }
            if (resolvedType.referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                initializerType.referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
                (void)compiler_expression_consume_auto_loaded_property_reference(
                        decl->value, &initializerType);
            }
            if (
                !ZrParser_AssignmentCompatibility_Check(cs, &resolvedType, &initializerType, decl->value->location)) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }
            initializerConversionOpcode =
                    type_inference_set_target_and_select_conversion(decl->value, &initializerType, &resolvedType);
            compile_statement_trace("var decl compatibility check done baseType=%d typeName=%p",
                                    (int)initializerType.baseType,
                                    (void *)initializerType.typeName);
        }

        if (hasResolvedType) {
            resolvedType.hasPackedStructElements =
                    decl->value == ZR_NULL
                            ? compile_statement_packs_struct_elements(cs, &resolvedType)
                            : (initializerTypeInitialized ? initializerType.hasPackedStructElements
                                                          : resolvedType.hasPackedStructElements);
            resolvedType.hasPackedStructElements =
                    (TZrBool)(resolvedType.hasPackedStructElements &&
                              compile_statement_variable_keeps_value(cs, varName));
        }

        if (hasResolvedType &&
            !validate_exported_variable_ownership_escape(cs,
                                                         decl,
                                                         &resolvedType,
                                                         decl->value != ZR_NULL ? decl->value->location : node->location)) {
            if (initializerTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
            }
            if (resolvedTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &resolvedType);
            }
            return;
        }

        TZrUInt32 varIndex = 0;

        if (decl->isConst && decl->value == ZR_NULL) {
            TZrNativeString varNameText = ZrCore_String_GetNativeStringShort(varName);
            TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];

            if (varNameText != ZR_NULL) {
                snprintf(errorMsg,
                         sizeof(errorMsg),
                         "Const variable '%s' must be initialized at declaration",
                         varNameText);
            } else {
                snprintf(errorMsg, sizeof(errorMsg), "Const variable must be initialized at declaration");
            }
            ZrParser_Compiler_Error(cs, errorMsg, node->location);
            if (initializerTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
            }
            if (resolvedTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &resolvedType);
            }
            return;
        }

        // 如果有初始值，编译初始值表达式
        if (decl->value != ZR_NULL) {
            TZrUInt32 valueConstructFunctionSlot = ZR_PARSER_SLOT_NONE;
            TZrUInt32 reservedVarSlot;
            TZrUInt32 initializerSlot = ZR_PARSER_SLOT_NONE;
            TZrUInt32 activateOffset;
            TZrBool semanticLocalPreRegistered = ZR_FALSE;
            TZrBool constructsInPlace;

            /* A constructor needs inline storage for its receiver. A nullable variable has none, so it takes the value
             * of a temporary struct. */
            constructsInPlace = (TZrBool)(decl->value->type == ZR_AST_STRUCT_INIT_EXPRESSION &&
                                          !(hasResolvedType && resolvedType.isNullable));
            /* Other variables take the next slot, because that releases what a temporary left there. */
            if (hasInlineLocalLayout || (hasResolvedType && compiler_type_is_nullable_struct(cs, &resolvedType))) {
                compiler_advance_stack_to_fresh_slot(cs);
            }

            if (constructsInPlace) {
                valueConstructFunctionSlot = allocate_stack_slot(cs);
                if (valueConstructFunctionSlot == ZR_PARSER_SLOT_NONE) {
                    if (initializerTypeInitialized) {
                        ZrParser_InferredType_Free(cs->state, &initializerType);
                    }
                    if (resolvedTypeInitialized) {
                        ZrParser_InferredType_Free(cs->state, &resolvedType);
                    }
                    return;
                }
            }
            reservedVarSlot = allocate_stack_slot(cs);

            compile_statement_trace("var decl initializer compile start reservedSlot=%u stackCount=%llu",
                                    (unsigned int)reservedVarSlot,
                                    (unsigned long long)cs->stackSlotCount);

            if (reservedVarSlot == ZR_PARSER_SLOT_NONE) {
                if (initializerTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &initializerType);
                }
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }
            if (valueConstructFunctionSlot != ZR_PARSER_SLOT_NONE &&
                reservedVarSlot != valueConstructFunctionSlot + 1U) {
                ZrParser_Compiler_Error(
                        cs,
                        "Struct init destination must follow its constructor call slot",
                        decl->value->location);
                if (initializerTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &initializerType);
                }
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }

            if (constructsInPlace) {
                semanticLocalPreRegistered = compile_statement_register_semantic_local(
                        cs,
                        varName,
                        decl->pattern->data.identifier.syntaxContext,
                        hasResolvedType ? &resolvedType : ZR_NULL,
                        reservedVarSlot,
                        node,
                        decl->pattern->location,
                        ZR_FALSE);
                if (!semanticLocalPreRegistered) {
                    if (initializerTypeInitialized) {
                        ZrParser_InferredType_Free(cs->state, &initializerType);
                    }
                    if (resolvedTypeInitialized) {
                        ZrParser_InferredType_Free(cs->state, &resolvedType);
                    }
                    return;
                }
            }

            /* A local init already owns a callable/receiver window. Keep its
             * final destination place instead of staging it as a nested value. */
            initializerSlot = valueConstructFunctionSlot != ZR_PARSER_SLOT_NONE
                                      ? compile_struct_init_expression_into_slot(cs, decl->value, reservedVarSlot)
                                      : compile_expression_into_slot(cs, decl->value, reservedVarSlot);
            compile_statement_trace("var decl initializer compile done hasError=%d stackCount=%llu initializerSlot=%u",
                                    (int)cs->hasError,
                                    (unsigned long long)cs->stackSlotCount,
                                    (unsigned int)initializerSlot);
            if (cs->hasError || initializerSlot == ZR_PARSER_SLOT_NONE || cs->stackSlotCount == 0) {
                if (initializerTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &initializerType);
                }
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }

            compile_statement_trace("var decl bind initializer slot=%u reserved=%u",
                                    (unsigned int)initializerSlot,
                                    (unsigned int)reservedVarSlot);
            if (!semanticLocalPreRegistered &&
                !compile_statement_register_semantic_local(
                        cs,
                        varName,
                        decl->pattern->data.identifier.syntaxContext,
                        hasResolvedType ? &resolvedType : ZR_NULL,
                        reservedVarSlot,
                        node,
                        decl->pattern->location,
                        ZR_TRUE)) {
                if (initializerTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &initializerType);
                }
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }
            if (initializerConversionOpcode != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
                emit_value_conversion(cs, initializerSlot, initializerSlot, initializerConversionOpcode,
                                      conversion_keeps_null(&initializerType, &resolvedType));
            }
            activateOffset = (TZrUInt32)cs->instructionCount;
            if (initializerSlot != reservedVarSlot) {
                emit_instruction(cs,
                                 create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                      (TZrUInt16)reservedVarSlot,
                                                      (TZrInt32)initializerSlot));
            } else if (hasResolvedType &&
                       compile_statement_type_has_inline_byte_layout(cs, &resolvedType)) {
                emit_instruction(cs,
                                 create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                                      (TZrUInt16)reservedVarSlot,
                                                      (TZrInt32)reservedVarSlot));
            }
            ZrParser_Compiler_TrimStackToSlot(cs, reservedVarSlot);
            varIndex = bind_existing_stack_slot_as_local_var_with_context(
                    cs,
                    varName,
                    decl->pattern->data.identifier.syntaxContext,
                    reservedVarSlot,
                    activateOffset);
            compile_statement_trace("var decl local binding done varIndex=%u", (unsigned int)varIndex);
        } else {
            TZrSize fixedArraySize;
            if (hasInlineLocalLayout) {
                compiler_advance_stack_to_fresh_slot(cs);
            }
            varIndex = allocate_local_var_with_context(
                    cs,
                    varName,
                    (decl->pattern != ZR_NULL &&
                     decl->pattern->type == ZR_AST_IDENTIFIER_LITERAL)
                            ? decl->pattern->data.identifier.syntaxContext
                            : ZrParser_SyntaxContext_Root());
            compile_statement_trace("var decl allocate local no initializer varIndex=%u", (unsigned int)varIndex);

            if (!compile_statement_register_semantic_local(
                        cs,
                        varName,
                        decl->pattern->data.identifier.syntaxContext,
                        hasResolvedType ? &resolvedType : ZR_NULL,
                        varIndex,
                        node,
                        decl->pattern->location,
                        ZR_FALSE)) {
                if (initializerTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &initializerType);
                }
                if (resolvedTypeInitialized) {
                    ZrParser_InferredType_Free(cs->state, &resolvedType);
                }
                return;
            }

            if (hasResolvedType && resolve_fixed_array_size(&resolvedType, &fixedArraySize)) {
                compile_default_fixed_array_initialization(
                        cs,
                        varIndex,
                        fixedArraySize,
                        &resolvedType,
                        node->location);
            } else {
                // 没有初始值，设置为 null
                SZrTypeValue nullValue;
                ZrCore_Value_ResetAsNull(&nullValue);
                emit_constant_to_slot_local(cs, varIndex, &nullValue, node->location);

                TZrInstruction setInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)varIndex, (TZrInt32)varIndex);
                emit_instruction(cs, setInst);
            }

            ZrParser_Compiler_TrimStackToSlot(cs, varIndex);
        }

        if (decl->value != ZR_NULL) {
            ZrParser_Compiler_RegisterCallableValueBindingWithContext(
                    cs, varName, decl->value,
                    decl->pattern->data.identifier.syntaxContext);
            compiler_register_type_value_alias_literal(cs, varName, decl->value,
                    decl->pattern->data.identifier.syntaxContext);
            compile_statement_trace("var decl runtime alias registration done");
        }
        if (!compiler_register_typed_callable_annotation(
                    cs, varName, decl->typeInfo,
                    decl->pattern->data.identifier.syntaxContext)) {
            ZrParser_Compiler_Error(
                    cs, "Cannot register typed callable variable", node->location);
        }

        if (cs->submissionContext != ZR_NULL &&
            cs->currentFunction == cs->submissionEntryFunction) {
            TZrUInt32 captureIndex = ZR_PARSER_INDEX_NONE;

            if (!compiler_submission_append_declared_capture(
                        cs, varName, &captureIndex)) {
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to publish submission declaration capture",
                        node->location);
            } else if (captureIndex != ZR_PARSER_INDEX_NONE) {
                emit_instruction(
                        cs,
                        create_instruction_2(
                                ZR_INSTRUCTION_ENUM(SET_CLOSURE),
                                (TZrUInt16)varIndex,
                                (TZrUInt16)captureIndex,
                                0));
            }
        }

        if (cs->hasError) {
            if (resolvedTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &resolvedType);
            }
            if (initializerTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
            }
            return;
        }

        if (hasResolvedType) {
            compiler_register_owner_cleanup_slot(
                    cs, varIndex, resolvedType.ownershipQualifier);
            compiler_register_inferred_close_cleanup_slot(
                    cs, varIndex, &resolvedType);
        }
        if (initializerTypeInitialized && decl->value != ZR_NULL) {
            TZrUInt32 mutableReferenceSourceSlot =
                    compile_variable_mutable_reference_source_slot(
                            cs, decl->value, &initializerType);
            if (mutableReferenceSourceSlot != ZR_PARSER_SLOT_NONE) {
                compiler_register_scope_cleanup_slot(
                        cs,
                        varIndex,
                        ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN,
                        mutableReferenceSourceSlot);
            }
        }

        if (!compile_statement_try_register_imported_compile_time_module_alias(cs, node) ||
            !compile_statement_try_register_imported_compile_time_member_alias(cs, node)) {
            if (resolvedTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &resolvedType);
            }
            if (initializerTypeInitialized) {
                ZrParser_InferredType_Free(cs->state, &initializerType);
            }
            return;
        }
        compile_statement_trace("var decl compile-time import alias registration done");

        // 如果是 const 变量，记录到 constLocalVars 数组
        if (decl->isConst) {
            ZrCore_Array_Push(cs->state, &cs->constLocalVars, &varName);
        }

        if (hasInlineLocalLayout) {
            compiler_note_struct_variable(cs, varIndex, &resolvedType);
        }
        if (hasInlineLocalLayout || (hasResolvedType && !decl->isConst)) {
            sharedStructSlot = compiler_share_captured_variable(
                    cs, varName, decl->pattern->data.identifier.syntaxContext, varIndex, &resolvedType, node->location);
        }

        // 如果是脚本级变量且可见性为 pub 或 pro，记录到导出列表
        if (cs->isScriptLevel && cs->currentFunctionNode == ZR_NULL && decl->accessModifier != ZR_ACCESS_PRIVATE) {
            SZrExportedVariable exportedVar;
            exportedVar.name = varName;
            exportedVar.stackSlot = varIndex;
            exportedVar.structSlot = ZR_PARSER_SLOT_NONE;
            exportedVar.sharedStructSlot = sharedStructSlot;
            if (hasInlineLocalLayout || sharedStructSlot != ZR_PARSER_SLOT_NONE) {
                exportedVar.structSlot = varIndex;
                exportedVar.stackSlot = compiler_reserve_struct_export_slot(cs);
            }
            exportedVar.accessModifier = decl->accessModifier;
            exportedVar.exportKind = ZR_MODULE_EXPORT_KIND_VALUE;
            exportedVar.readiness = ZR_MODULE_EXPORT_READY_ENTRY;
            exportedVar.callableChildIndex = ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE;

            if (decl->accessModifier == ZR_ACCESS_PUBLIC) {
                ZrCore_Array_Push(cs->state, &cs->pubVariables, &exportedVar);
                ZrCore_Array_Push(cs->state, &cs->proVariables, &exportedVar);
            } else if (decl->accessModifier == ZR_ACCESS_PROTECTED) {
                ZrCore_Array_Push(cs->state, &cs->proVariables, &exportedVar);
            }
        }

        if (resolvedTypeInitialized) {
            ZrParser_InferredType_Free(cs->state, &resolvedType);
        }
        if (initializerTypeInitialized) {
            ZrParser_InferredType_Free(cs->state, &initializerType);
        }
        compile_statement_trace("compile_variable_declaration exit success");
    } else if (decl->pattern->type == ZR_AST_DESTRUCTURING_OBJECT) {
        // 处理解构对象赋值：var {key1, key2, ...} = value;
        if (!compiler_register_imported_destructured_type_aliases(cs, node)) {
            return;
        }
        compile_destructuring_object(cs, decl->pattern, decl->value);
        if (cs->hasError || !compiler_declare_destructured_functions(cs, node)) {
            return;
        }
        if (decl->isConst) {
            compile_statement_register_const_pattern_bindings(cs, decl->pattern);
        }
    } else if (decl->pattern->type == ZR_AST_DESTRUCTURING_ARRAY) {
        // 处理解构数组赋值：var [elem1, elem2, ...] = value;
        compile_destructuring_array(cs, decl->pattern, decl->value);
        if (!cs->hasError && decl->isConst) {
            compile_statement_register_const_pattern_bindings(cs, decl->pattern);
        }
    } else {
        // 未知的 pattern 类型
        ZrParser_Compiler_Error(cs, "Unknown variable declaration pattern type", node->location);
    }
}

static TZrBool compile_expression_statement_discards_task(SZrCompilerState *cs, SZrAstNode *expression) {
    SZrInferredType inferredType;
    TZrBool discardsTask = ZR_FALSE;

    if (cs == ZR_NULL || expression == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, expression, &inferredType) && !cs->hasError) {
        discardsTask = inferred_type_implements_protocol_mask(
                cs,
                &inferredType,
                ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_TASK_HANDLE));
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return discardsTask;
}

// 编译表达式语句
static void compile_expression_statement(SZrCompilerState *cs, SZrAstNode *node) {
    TZrSize previousStackCount;
    TZrBool conditionalCallElided = ZR_FALSE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_EXPRESSION_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected expression statement", node->location);
        return;
    }
    
    SZrExpressionStatement *stmt = &node->data.expressionStatement;
    previousStackCount = cs->stackSlotCount;
    if (stmt->expr != ZR_NULL) {
        if (!ZrParser_Metadata_TryElideConditionalCall(
                    cs, stmt->expr, &conditionalCallElided)) {
            return;
        }
        if (conditionalCallElided) {
            return;
        }
        if (compile_expression_statement_discards_task(cs, stmt->expr)) {
            ZrParser_Compiler_Error(cs,
                                    "Task values must be awaited, returned, or stored",
                                    stmt->expr->location);
            return;
        }
        // 编译表达式
        cs->discardedExpression = stmt->expr;
        ZrParser_Expression_Compile(cs, stmt->expr);
        ZrParser_Compiler_TrimStackToCount(cs, previousStackCount);
    }
}

static TZrBool ownership_qualifier_is_borrow_escape(EZrOwnershipQualifier qualifier) {
    return qualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED ||
           qualifier == ZR_OWNERSHIP_QUALIFIER_LOANED;
}

static TZrBool inferred_type_contains_borrow_escape_ownership(const SZrInferredType *type) {
    TZrSize index;

    if (type == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ownership_qualifier_is_borrow_escape(type->ownershipQualifier) ||
        type->referenceAccess != ZR_REFERENCE_ACCESS_NONE) {
        return ZR_TRUE;
    }

    for (index = 0; index < type->elementTypes.length; index++) {
        SZrInferredType *elementType =
                (SZrInferredType *)ZrCore_Array_Get((SZrArray *)&type->elementTypes, index);

        if (inferred_type_contains_borrow_escape_ownership(elementType)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool validate_exported_variable_ownership_escape(SZrCompilerState *cs,
                                                           const SZrVariableDeclaration *decl,
                                                           const SZrInferredType *resolvedType,
                                                           SZrFileRange location) {
    if (cs == ZR_NULL || decl == ZR_NULL || resolvedType == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!cs->isScriptLevel || decl->accessModifier == ZR_ACCESS_PRIVATE) {
        return ZR_TRUE;
    }

    if (inferred_type_contains_borrow_escape_ownership(resolvedType)) {
        ZrParser_Compiler_Error(cs,
                                "Borrowed and loaned owners cannot escape through exported globals",
                                location);
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool validate_return_ownership_escape(SZrCompilerState *cs, SZrAstNode *expr) {
    SZrInferredType returnType;
    TZrBool success;

    if (cs == ZR_NULL || expr == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &returnType, ZR_VALUE_TYPE_OBJECT);
    success = ZrParser_ExpressionType_Infer(cs, expr, &returnType);
    if (!success) {
        ZrParser_InferredType_Free(cs->state, &returnType);
        return ZR_FALSE;
    }

    (void)compiler_expression_consume_auto_loaded_property_reference(
            expr, &returnType);
    if (inferred_type_contains_borrow_escape_ownership(&returnType)) {
        ZrParser_InferredType_Free(cs->state, &returnType);
        ZrParser_Compiler_Error(cs,
                                "Borrowed and loaned owners cannot escape through return",
                                expr->location);
        return ZR_FALSE;
    }

    ZrParser_InferredType_Free(cs->state, &returnType);
    return ZR_TRUE;
}

static TZrBool property_reference_type_is_struct(SZrCompilerState *cs, const SZrInferredType *type) {
    const SZrTypePrototypeInfo *prototype = type->typeName != ZR_NULL
                                                    ? find_compiler_type_prototype(cs, type->typeName)
                                                    : ZR_NULL;

    return (TZrBool)(prototype != ZR_NULL && prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
}

/* The last member of a path like `a.b.c` or `a[i]`, and the type of what is before it. */
typedef struct SZrPropertyReferenceStep {
    SZrAstNode *receiver;
    SZrString *receiverTypeName;
    SZrString *memberName;
    SZrTypeMemberInfo *member;
    TZrBool isElement;
    TZrBool receiverIsStruct;
} SZrPropertyReferenceStep;

static TZrBool property_reference_last_step(SZrCompilerState *cs, SZrAstNode *node, SZrPropertyReferenceStep *step) {
    const SZrPrimaryExpression *primary;
    const SZrMemberExpression *last;
    SZrInferredType receiverType;

    memset(step, 0, sizeof(*step));
    if (node->type != ZR_AST_PRIMARY_EXPRESSION ||
        ZrParser_PlaceExpression_Classify(node) == ZR_PARSER_PLACE_EXPRESSION_INVALID) {
        return ZR_FALSE;
    }
    primary = &node->data.primaryExpression;
    if (primary->members == ZR_NULL || primary->members->count == 0u) {
        return ZR_FALSE;
    }
    last = &primary->members->nodes[primary->members->count - 1u]->data.memberExpression;
    step->receiver =
            ZrParser_SemanticContext_CreatePrimaryPrefix(cs->semanticContext, node, primary->members->count - 1u);
    if (step->receiver == ZR_NULL || last->property == ZR_NULL) {
        return ZR_FALSE;
    }
    step->isElement = last->computed;
    ZrParser_InferredType_Init(cs->state, &receiverType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, step->receiver, &receiverType)) {
        step->receiverTypeName = get_type_name_from_inferred_type(cs, &receiverType);
        step->receiverIsStruct = property_reference_type_is_struct(cs, &receiverType);
    }
    ZrParser_InferredType_Free(cs->state, &receiverType);
    if (!step->isElement && step->receiverTypeName != ZR_NULL && last->property->type == ZR_AST_IDENTIFIER_LITERAL) {
        step->memberName = last->property->data.identifier.name;
        step->member = find_compiler_type_member(cs, step->receiverTypeName, step->memberName);
    }
    return (TZrBool)(!cs->hasError && (step->isElement || step->member != ZR_NULL));
}

static TZrBool property_reference_member_returns_reference(const SZrTypeMemberInfo *member) {
    return (TZrBool)(member->memberType == ZR_AST_PROPERTY_DECLARATION && member->hasStructuredReturnType &&
                     member->structuredReturnType.referenceAccess != ZR_REFERENCE_ACCESS_NONE);
}

/* Whether the node ends in an element, a field or a property that is read and written by value. */
static TZrBool property_reference_prefix_is_place(SZrCompilerState *cs, SZrAstNode *node) {
    SZrPropertyReferenceStep step;

    return (TZrBool)(property_reference_last_step(cs, node, &step) &&
                     (step.isElement || step.member->memberType == ZR_AST_STRUCT_FIELD ||
                      step.member->memberType == ZR_AST_CLASS_FIELD ||
                      (step.member->memberType == ZR_AST_PROPERTY_DECLARATION &&
                       !property_reference_member_returns_reference(step.member))));
}

/* A write through `ref a.b.c` also stores every struct on the way, so each of those members must be writable. */
TZrBool compiler_check_reference_argument_is_writable(SZrCompilerState *cs, SZrAstNode *argument) {
    SZrPropertyReferenceStep step;
    SZrAstNode *node = argument;

    while (property_reference_last_step(cs, node, &step) && !step.isElement) {
        TZrChar message[ZR_PARSER_ERROR_BUFFER_LENGTH];

        if (step.member->memberType == ZR_AST_PROPERTY_DECLARATION) {
            if (property_reference_member_returns_reference(step.member)) {
                return ZR_TRUE;
            }
            if (find_hidden_property_accessor_member(
                        cs, step.receiverTypeName, step.memberName, ZR_PROPERTY_ACCESSOR_ROLE_SET) == ZR_NULL) {
                snprintf(message, sizeof(message),
                         "Property '%s' has no setter, so it cannot be changed through a reference",
                         ZrCore_String_GetNativeString(step.memberName));
                ZrParser_Compiler_Error(cs, message, argument->location);
                return ZR_FALSE;
            }
        } else if (find_type_member_is_const(cs, step.receiverTypeName, step.memberName)) {
            snprintf(message, sizeof(message), "Immutable field '%s' cannot be changed through a reference",
                     ZrCore_String_GetNativeString(step.memberName));
            ZrParser_Compiler_Error(cs, message, argument->location);
            return ZR_FALSE;
        }
        if (!step.receiverIsStruct) {
            return ZR_TRUE;
        }
        node = step.receiver;
    }
    return (TZrBool)!cs->hasError;
}

/* A reference to a field of a struct must lead to the struct itself, not to a copy of it. Gives the slot of a
 * reference to the struct, or ZR_PARSER_SLOT_NONE if the struct is in a slot of this frame or has no place. */
static TZrUInt32 compile_property_reference_to_struct(
        SZrCompilerState *cs,
        SZrAstNode *structNode,
        TZrUInt32 directLocalSlot,
        SZrFileRange location) {
    SZrInferredType type;
    TZrBool isStruct;
    TZrBool isReference;

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    isStruct = (TZrBool)(ZrParser_ExpressionType_Infer(cs, structNode, &type) &&
                         property_reference_type_is_struct(cs, &type));
    isReference = (TZrBool)(type.referenceAccess != ZR_REFERENCE_ACCESS_NONE);
    ZrParser_InferredType_Free(cs->state, &type);
    if (!isStruct || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }
    if (directLocalSlot != ZR_PARSER_SLOT_NONE) {
        return compiler_stack_slot_is_reference_parameter(cs, directLocalSlot) ? directLocalSlot
                                                                               : ZR_PARSER_SLOT_NONE;
    }
    if (property_reference_prefix_is_place(cs, structNode)) {
        return compile_property_reference_place(cs, structNode, location);
    }
    if (isReference && structNode->type == ZR_AST_PRIMARY_EXPRESSION) {
        const TZrBool oldPreserve = cs->preservePropertyReferenceResult;

        /* A property that returns a reference. */
        cs->preservePropertyReferenceResult = ZR_TRUE;
        ZrParser_Expression_Compile(cs, structNode);
        cs->preservePropertyReferenceResult = oldPreserve;
        return cs->hasError ? ZR_PARSER_SLOT_NONE : cs->lastExpressionSlot;
    }
    return ZR_PARSER_SLOT_NONE;
}

// 编译返回语句
TZrUInt32 compile_property_reference_place(
        SZrCompilerState *cs,
        SZrAstNode *expression,
        SZrFileRange location) {
    SZrPrimaryExpression *primary;
    SZrAstNode *projectionNode;
    SZrMemberExpression *projection;
    SZrAstNode *prefixNode;
    TZrUInt32 directLocalSlot = ZR_PARSER_SLOT_NONE;
    TZrUInt32 baseSlot;
    TZrUInt32 referenceSlot;
    TZrBool baseIsReference;

    if (cs == ZR_NULL || expression == ZR_NULL ||
        expression->type != ZR_AST_PRIMARY_EXPRESSION ||
        ZrParser_PlaceExpression_Classify(expression) ==
                ZR_PARSER_PLACE_EXPRESSION_INVALID) {
        ZrParser_Compiler_Error(
                cs,
                "ref return expression must be an addressable Place",
                location);
        return ZR_PARSER_SLOT_NONE;
    }
    primary = &expression->data.primaryExpression;
    if (primary->property == ZR_NULL || primary->members == ZR_NULL ||
        primary->members->count == 0U) {
        ZrParser_Compiler_Error(
                cs,
                "ref property getter must return a field, element, or static Place",
                location);
        return ZR_PARSER_SLOT_NONE;
    }
    projectionNode = primary->members->nodes[primary->members->count - 1U];
    if (projectionNode == ZR_NULL ||
        projectionNode->type != ZR_AST_MEMBER_EXPRESSION ||
        projectionNode->data.memberExpression.property == ZR_NULL) {
        ZrParser_Compiler_Error(
                cs, "ref property getter has an invalid Place projection", location);
        return ZR_PARSER_SLOT_NONE;
    }
    projection = &projectionNode->data.memberExpression;
    prefixNode = ZrParser_SemanticContext_CreatePrimaryPrefix(
            cs->semanticContext, expression, primary->members->count - 1U);
    if (prefixNode == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to retain ref property Place receiver", location);
        return ZR_PARSER_SLOT_NONE;
    }
    if (primary->members->count == 1U &&
        primary->property->type == ZR_AST_IDENTIFIER_LITERAL &&
        primary->property->data.identifier.name != ZR_NULL) {
        directLocalSlot = find_local_var_with_context(
                cs,
                primary->property->data.identifier.name,
                primary->property->data.identifier.syntaxContext);
    }
    baseSlot = projection->computed
                       ? ZR_PARSER_SLOT_NONE
                       : compile_property_reference_to_struct(cs, prefixNode, directLocalSlot, location);
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }
    baseIsReference = (TZrBool)(baseSlot != ZR_PARSER_SLOT_NONE);
    if (!baseIsReference) {
        ZrParser_Expression_Compile(cs, prefixNode);
        baseSlot = cs->lastExpressionSlot;
        /* The slot of a `ref` parameter holds a reference, so the value that was read from it is used. */
        if (directLocalSlot != ZR_PARSER_SLOT_NONE &&
            !compiler_stack_slot_is_reference_parameter(cs, directLocalSlot)) {
            baseSlot = directLocalSlot;
        }
    }
    if (cs->hasError || baseSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PARSER_SLOT_NONE;
    }
    referenceSlot = allocate_stack_slot(cs);
    if (referenceSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(
                cs, "Failed to reserve managed property reference", location);
        return ZR_PARSER_SLOT_NONE;
    }

    if (projection->computed) {
        TZrUInt32 keySlot;

        ZrParser_Expression_Compile(cs, projection->property);
        keySlot = cs->lastExpressionSlot;
        if (cs->hasError || keySlot == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(
                cs,
                create_instruction_2(
                        ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_INDEX),
                        (TZrUInt16)referenceSlot,
                        (TZrUInt16)baseSlot,
                        (TZrUInt16)keySlot));
    } else if (projection->property->type == ZR_AST_IDENTIFIER_LITERAL &&
               projection->property->data.identifier.name != ZR_NULL) {
        SZrInferredType baseType;
        SZrString *baseTypeName;
        SZrString *memberName = projection->property->data.identifier.name;
        SZrTypeMemberInfo *memberInfo;
        TZrUInt32 memberEntryIndex;

        ZrParser_InferredType_Init(
                cs->state, &baseType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, prefixNode, &baseType)) {
            ZrParser_InferredType_Free(cs->state, &baseType);
            ZrParser_Compiler_Error(
                    cs,
                    "Unable to resolve ref property Place receiver type",
                    location);
            return ZR_PARSER_SLOT_NONE;
        }
        baseTypeName = get_type_name_from_inferred_type(cs, &baseType);
        memberInfo = baseTypeName != ZR_NULL
                             ? find_compiler_type_member(
                                       cs, baseTypeName, memberName)
                             : ZR_NULL;
        memberEntryIndex = memberInfo != ZR_NULL
                                   ? compiler_get_or_add_member_entry_for_type_member(
                                             cs, memberName, memberInfo,
                                             baseIsReference ? ZR_FUNCTION_MEMBER_ENTRY_FLAG_REFERENCE_RECEIVER : 0U)
                                   : ZR_PARSER_MEMBER_ID_NONE;
        ZrParser_InferredType_Free(cs->state, &baseType);
        if (memberEntryIndex == ZR_PARSER_MEMBER_ID_NONE) {
            ZrParser_Compiler_Error(
                    cs,
                    "ref property getter field Place lacks canonical member identity",
                    location);
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(
                cs,
                create_instruction_2(
                        ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_MEMBER),
                        (TZrUInt16)referenceSlot,
                        (TZrUInt16)baseSlot,
                        (TZrUInt16)memberEntryIndex));
    } else {
        ZrParser_Compiler_Error(
                cs, "ref property getter has an invalid member Place", location);
        return ZR_PARSER_SLOT_NONE;
    }
    return referenceSlot;
}

static SZrType *compile_statement_declared_return_type(const SZrAstNode *callable) {
    switch (callable != ZR_NULL ? callable->type : ZR_AST_SCRIPT) {
        case ZR_AST_FUNCTION_DECLARATION:
            return callable->data.functionDeclaration.isAsync ? ZR_NULL : callable->data.functionDeclaration.returnType;
        case ZR_AST_LAMBDA_EXPRESSION:
            return callable->data.lambdaExpression.isAsync ? ZR_NULL : callable->data.lambdaExpression.returnType;
        case ZR_AST_CLASS_METHOD:
            return callable->data.classMethod.isAsync ? ZR_NULL : callable->data.classMethod.returnType;
        case ZR_AST_STRUCT_METHOD:
            return callable->data.structMethod.isAsync ? ZR_NULL : callable->data.structMethod.returnType;
        case ZR_AST_CLASS_META_FUNCTION:
            return callable->data.classMetaFunction.returnType;
        case ZR_AST_STRUCT_META_FUNCTION:
            return callable->data.structMetaFunction.returnType;
        default:
            return ZR_NULL;
    }
}

/* An integer that is returned as a float becomes a float, as it does when it is assigned or passed.
 * Callers rely on the declared type: compiled code reads the result as a float. */
static EZrInstructionCode compile_return_conversion_opcode(SZrCompilerState *cs, SZrAstNode *expression,
                                                           TZrBool *outKeepsNull) {
    SZrType *declared = compile_statement_declared_return_type(cs->currentFunctionNode);
    EZrInstructionCode opcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    SZrInferredType actualType;
    SZrInferredType declaredType;
    TZrBool hasDeclaredType;
    TZrBool declaresUnion;

    if (declared == ZR_NULL) {
        return opcode;
    }
    ZrParser_InferredType_Init(cs->state, &declaredType, ZR_VALUE_TYPE_OBJECT);
    ZrParser_InferredType_Init(cs->state, &actualType, ZR_VALUE_TYPE_OBJECT);
    hasDeclaredType = ZrParser_AstTypeToInferredType_Convert(cs, declared, &declaredType);
    declaresUnion = (TZrBool)(hasDeclaredType &&
                              try_find_union_declaration_for_type_name(cs, declaredType.typeName) != ZR_NULL);
    if (hasDeclaredType &&
        (ZR_VALUE_IS_TYPE_FLOAT(declaredType.baseType) || declaredType.baseType == ZR_VALUE_TYPE_CLOSURE || type_inference_expression_adapts(expression) ||
         declaresUnion) &&
        ZrParser_ExpressionType_Infer(cs, expression, &actualType)) {
        if (type_inference_conditional_needs_target(&actualType) ||
            (actualType.adaptingExpression != ZR_NULL &&
             (declaresUnion || ZR_VALUE_IS_TYPE_NUMBER(declaredType.baseType) ||
              (declaredType.baseType == ZR_VALUE_TYPE_ARRAY && declaredType.elementTypes.length == 1u)))) {
            if (ZrParser_AssignmentCompatibility_Check(cs, &declaredType, &actualType, expression->location)) {
                type_inference_set_target_type(expression, &declaredType);
            }
        } else if (declaredType.baseType == ZR_VALUE_TYPE_CLOSURE) {
            /* Calls of the returned function use the declared parameter and return types. */
            if (actualType.baseType == ZR_VALUE_TYPE_CLOSURE && actualType.typeName != ZR_NULL &&
                declaredType.typeName != ZR_NULL) {
                (void)ZrParser_AssignmentCompatibility_Check(cs, &declaredType, &actualType, expression->location);
            }
        } else if (ZR_VALUE_IS_TYPE_FLOAT(declaredType.baseType) && ZR_VALUE_IS_TYPE_INT(actualType.baseType) &&
                   (!actualType.isNullable || declaredType.isNullable)) {
            opcode = ZrParser_InferredType_GetConversionOpcode(&actualType, &declaredType);
            *outKeepsNull = conversion_keeps_null(&actualType, &declaredType);
        }
    }
    ZrParser_InferredType_Free(cs->state, &actualType);
    ZrParser_InferredType_Free(cs->state, &declaredType);
    return opcode;
}

static void compile_return_statement(SZrCompilerState *cs, SZrAstNode *node) {
    EZrInstructionCode conversionOpcode = ZR_INSTRUCTION_ENUM(ENUM_MAX);
    TZrBool conversionKeepsNull = ZR_FALSE;
    SZrCompilerTryContext finallyContext;
    TZrBool hasFinallyContext = ZR_FALSE;
    SZrReturnStatement *stmt;
    TZrUInt32 resultSlot = 0;
    TZrUInt32 resultCount = 0;
    TZrBool oldTailCallContext;
    TZrBool hasOwnershipCleanupContext;
    SZrCompilerSemanticIrIsolation semanticIrIsolation;
    TZrBool hasSemanticIrIsolation = ZR_FALSE;
    TZrBool hasSemanticFinallyReturn = ZR_FALSE;
    SZrCompilerExit exit = {0};

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_RETURN_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected return statement", node->location);
        return;
    }

    stmt = &node->data.returnStatement;
    if (compiler_iterator_current_function_contains_yield(cs)) {
        if (stmt->expr != ZR_NULL) {
            ZrParser_Compiler_Error(
                    cs,
                    "Iterator functions cannot return a value; use return; to complete",
                    stmt->expr->location);
        }
        return;
    }
    if (stmt->expr != ZR_NULL && !stmt->isReferenceReturn &&
        !validate_return_ownership_escape(cs, stmt->expr)) {
        return;
    }
    if (stmt->expr != ZR_NULL && !stmt->isReferenceReturn) {
        conversionOpcode = compile_return_conversion_opcode(cs, stmt->expr, &conversionKeepsNull);
        if (cs->hasError) {
            return;
        }
    }

    hasFinallyContext = try_context_find_innermost_finally(cs, &finallyContext);
    hasOwnershipCleanupContext = compiler_has_active_scope_ownership_cleanups(cs);
    hasSemanticFinallyReturn =
            compiler_semantic_cfg_return_through_finally_is_active(cs);

    if (cs->currentFunctionNode == ZR_NULL &&
        (hasFinallyContext || hasOwnershipCleanupContext) &&
        !hasSemanticFinallyReturn) {
        if (cs->preSemanticIrCfgActive &&
            !compiler_semantic_cfg_abandon(cs)) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to abandon unsupported return cleanup CFG",
                    node->location);
            return;
        }
        cs->preSemanticIrCfgStartupBlocked = ZR_TRUE;
    }

    oldTailCallContext = cs->isInTailCallContext;
    /* A tail call would return the callee's result without the conversion. */
    cs->isInTailCallContext = (TZrBool)(!hasFinallyContext && !hasOwnershipCleanupContext &&
                                        conversionOpcode == ZR_INSTRUCTION_ENUM(ENUM_MAX));

    if (stmt->expr != ZR_NULL) {
        TZrSize exprInstBefore = cs->instructions.length;
        TZrSize exprInstAfter;

        if (cs->currentFunctionNode != ZR_NULL && !hasSemanticFinallyReturn) {
            if (!compiler_semantic_ir_isolation_begin(
                        cs, &semanticIrIsolation)) {
                cs->isInTailCallContext = oldTailCallContext;
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to isolate declared callable return Semantic IR",
                        stmt->expr->location);
                return;
            }
            hasSemanticIrIsolation = ZR_TRUE;
        }

        if (stmt->isReferenceReturn &&
            cs->currentFunctionNode != ZR_NULL &&
            cs->currentFunctionNode->type ==
                    ZR_AST_PROPERTY_DECLARATION) {
            resultSlot = compile_property_reference_place(
                    cs, stmt->expr, stmt->referenceLocation);
        } else {
            ZrParser_Expression_Compile(cs, stmt->expr);
            resultSlot = cs->lastExpressionSlot;
        }
        exprInstAfter = cs->instructions.length;
        if (!stmt->isReferenceReturn && exprInstAfter > exprInstBefore) {
            TZrInstruction *lastInst = (TZrInstruction *)ZrCore_Array_Get(&cs->instructions, exprInstAfter - 1);
            if (lastInst != ZR_NULL &&
                (lastInst->instruction.operationCode == ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL) ||
                 lastInst->instruction.operationCode == ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL) ||
                 lastInst->instruction.operationCode == ZR_INSTRUCTION_ENUM(META_TAIL_CALL))) {
                resultSlot = lastInst->instruction.operandExtra;
            } else {
                resultSlot = cs->lastExpressionSlot;
            }
        } else if (!stmt->isReferenceReturn) {
            resultSlot = cs->lastExpressionSlot;
        }
        if (hasSemanticIrIsolation) {
            if (!cs->hasError && !hasFinallyContext && !hasOwnershipCleanupContext) {
                compiler_source_callable_identity_try_publish_return(cs, node, resultSlot);
            }
            compiler_semantic_ir_isolation_end(cs, &semanticIrIsolation);
            hasSemanticIrIsolation = ZR_FALSE;
        }
        if (!cs->hasError && resultSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs, "Return expression did not produce a value", stmt->expr->location);
            return;
        }
        if (!cs->hasError && conversionOpcode != ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
            /* The expression can be a variable that a finally block still reads. */
            const TZrUInt32 convertedSlot = allocate_stack_slot(cs);

            emit_value_conversion(cs, convertedSlot, resultSlot, conversionOpcode, conversionKeepsNull);
            resultSlot = convertedSlot;
        }
        resultCount = 1;
    } else {
        SZrTypeValue nullValue;
        TZrUInt32 constantIndex;

        resultSlot = allocate_stack_slot(cs);
        ZrCore_Value_ResetAsNull(&nullValue);
        constantIndex = add_constant(cs, &nullValue);
        if (cs->currentFunctionNode == ZR_NULL || hasSemanticFinallyReturn) {
            if (!compiler_semantic_ir_lower_literal(
                        cs,
                        resultSlot,
                        constantIndex,
                        ZR_VALUE_TYPE_NULL,
                        node->location)) {
                ZrParser_Compiler_Error(
                        cs,
                        "Failed to lower void return value through pre-execution Semantic IR",
                        node->location);
                return;
            }
        } else {
            emit_instruction(
                    cs,
                    create_instruction_1(
                            ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                            (TZrUInt16)resultSlot,
                            (TZrInt32)constantIndex));
        }
        resultCount = 1;
    }

    cs->isInTailCallContext = oldTailCallContext;

    if (cs->currentFunctionNode == ZR_NULL || hasSemanticFinallyReturn) {
        TZrBool semanticReturnSucceeded = hasSemanticFinallyReturn
                ? compiler_semantic_cfg_redirect_return_through_finally(
                          cs, resultSlot, node->location)
                : compiler_semantic_cfg_terminate_return(
                          cs, resultSlot, node->location);

        if (!semanticReturnSucceeded) {
            ZrParser_Compiler_Error(
                    cs,
                    hasSemanticFinallyReturn
                            ? "Failed to route semantic return through finally"
                            : "Failed to terminate semantic CFG for return",
                    node->location);
            return;
        }
    }

    exit.kind = ZR_COMPILER_EXIT_RETURN;
    exit.targetScopeStackDepth = current_function_scope_depth(cs);
    exit.resultCount = resultCount;
    exit.resultSlot = resultSlot;
    exit.location = node->location;
    compiler_emit_exit(cs, &exit);
}

// 编译块语句
static void compile_block_statement(SZrCompilerState *cs, SZrAstNode *node) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    if (node->type != ZR_AST_BLOCK) {
        ZrParser_Compiler_Error(cs, "Expected block statement", node->location);
        return;
    }
    
    SZrBlock *block = &node->data.block;
    SZrCompilerCallableTypeScope blockTypeScope = {0};

    if (!compiler_callable_type_scope_begin(cs, &blockTypeScope)) {
        ZrParser_Compiler_Error(
                cs, "Failed to isolate block statement types", node->location);
        return;
    }
    
    // 进入新作用域
    enter_scope(cs);

    ZrParser_Compiler_PredeclareFunctionBindings(cs, block->body);
    if (cs->hasError) {
        goto block_cleanup;
    }
    
    // 编译块内所有语句
    if (block->body != ZR_NULL) {
        for (TZrSize i = 0; i < block->body->count; i++) {
            SZrAstNode *stmt = block->body->nodes[i];
            if (stmt != ZR_NULL) {
                ZrParser_Statement_Compile(cs, stmt);
                if (cs->hasError) {
                    break;
                }
            }
        }
    }
    
block_cleanup:
    // 退出作用域
    exit_scope(cs);
    if (!compiler_callable_type_scope_end(cs, &blockTypeScope)) {
        ZrParser_Compiler_Error(
                cs, "Failed to restore block statement types", node->location);
    }
}

static void compile_using_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrUsingStatement *stmt;
    TZrUInt32 resourceSlot = 0;
    TZrUInt32 proxySlot;
    TZrBool resourceIsStruct = ZR_FALSE;
    EZrOwnershipQualifier cleanupOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    EZrOwnershipBuiltinKind cleanupBuiltinKind = ZR_OWNERSHIP_BUILTIN_KIND_NONE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_USING_STATEMENT) {
        ZrParser_Compiler_Error(cs, "Expected using statement", node->location);
        return;
    }

    stmt = &node->data.usingStatement;
    if (stmt->guardKind == ZR_USING_GUARD_PLUGIN) {
        compile_using_plugin_guard_statement(cs, node);
        return;
    }
    if (stmt->guardKind == ZR_USING_GUARD_PATTERN) {
        compile_using_pattern_guard_statement(cs, node);
        return;
    }

    if (stmt->resource != ZR_NULL) {
        SZrInferredType resourceType;
        TZrBool hasResourceType;

        ZrParser_InferredType_Init(cs->state, &resourceType, ZR_VALUE_TYPE_OBJECT);
        hasResourceType = ZrParser_SemanticMetadata_InferUsingResourceType(cs, stmt->resource, &resourceType);
        if (cs->hasError) {
            ZrParser_InferredType_Free(cs->state, &resourceType);
            return;
        }
        if (hasResourceType) {
            cleanupOwnershipQualifier = resourceType.ownershipQualifier;
            cleanupBuiltinKind = ZrParser_SemanticMetadata_UsingCleanupBuiltin(cleanupOwnershipQualifier);
            resourceIsStruct = (TZrBool)(!resourceType.isNullable && compiler_find_inline_type_layout_for_inferred(
                                                                             cs, &resourceType, ZR_NULL, ZR_NULL, ZR_NULL));
        }
        ZrParser_SemanticMetadata_RecordUsingCleanup(
                cs, node, hasResourceType ? &resourceType : ZR_NULL);
        ZrParser_InferredType_Free(cs->state, &resourceType);
    }

    if (stmt->body != ZR_NULL) {
        enter_scope(cs);
    }

    if (stmt->resource != ZR_NULL) {
        if (cleanupBuiltinKind == ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN) {
            ZrParser_Compiler_Error(
                    cs,
                    "using does not accept a mutable ref resource; introduce `var view: ref T = ref owner` inside a lexical block",
                    stmt->resource->location);
            return;
        }
        if (!compile_using_resource_slot(cs, stmt->resource, ZR_NULL, &resourceSlot)) {
            return;
        }
        if (stmt->resource->type == ZR_AST_IDENTIFIER_LITERAL &&
            stmt->resource->data.identifier.name != ZR_NULL &&
            find_local_var_with_context(
                    cs,
                    stmt->resource->data.identifier.name,
                    stmt->resource->data.identifier.syntaxContext) == resourceSlot) {
            if (stmt->body != ZR_NULL ||
                !compiler_current_scope_has_cleanup_for_source(cs, resourceSlot)) {
                SZrString *proxyName = create_hidden_using_local_name(cs);
                if (proxyName == ZR_NULL) {
                    ZrParser_Compiler_Error(cs, "Failed to create using cleanup proxy", node->location);
                    return;
                }
                compiler_advance_stack_to_fresh_slot(cs);
                proxySlot = allocate_local_var(cs, proxyName);
                if (!compiler_register_scope_close_proxy(cs, proxySlot, resourceSlot)) {
                    ZrParser_Compiler_Error(cs, "Failed to register using cleanup proxy", node->location);
                    return;
                }
            }
        } else if (!resourceIsStruct) {
            /* A struct is not a value that a slot can register, and there is nothing to close. */
            compiler_register_scope_cleanup_slot(
                    cs, resourceSlot, cleanupBuiltinKind, ZR_PARSER_SLOT_NONE);
        }
    }

    if (stmt->body != ZR_NULL) {
        ZrParser_Statement_Compile(cs, stmt->body);
        if (cs->hasError) {
            return;
        }
        exit_scope(cs);
    }
}

// 编译 if 语句
static void compile_if_statement(SZrCompilerState *cs, SZrAstNode *node) {
    SZrArray semanticSlotSnapshot;
    TZrBool hasSemanticSlotSnapshot = ZR_FALSE;
    TZrBool previousSemanticCfgStartupSuppressed = ZR_FALSE;
    TZrBool restoreSemanticCfgStartupSuppression = ZR_FALSE;
    TZrBool previousSemanticCfgAbruptIsLocal = ZR_FALSE;
    TZrBool restoreSemanticCfgAbruptMode = ZR_FALSE;

    ZrCore_Array_Construct(&semanticSlotSnapshot);
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }
    
    // if 语句和 if 表达式使用相同的 AST 节点类型
    if (node->type != ZR_AST_IF_EXPRESSION) {
        ZrParser_Compiler_Error(cs, "Expected if statement", node->location);
        return;
    }
    
    SZrIfExpression *ifExpr = &node->data.ifExpression;
    
    // 编译条件表达式
    ZrParser_Expression_Compile(cs, ifExpr->condition);
    TZrUInt32 condSlot = cs->lastExpressionSlot;
    if (condSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to compile if condition", node->location);
        return;
    }

    TZrUInt32 thenBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    TZrUInt32 elseBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    TZrUInt32 joinBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    TZrBool hasSemanticCfg = compiler_semantic_cfg_begin_if(
            cs, condSlot, node, &thenBlock, &elseBlock, &joinBlock);
    if (!hasSemanticCfg && cs->preSemanticIrCfgActive &&
        !cs->preSemanticIrCfgTerminated) {
        ZrParser_Compiler_Error(cs, "If condition lacks a semantic value", node->location);
        return;
    }
    if (!hasSemanticCfg) {
        previousSemanticCfgStartupSuppressed =
                cs->preSemanticIrCfgStartupSuppressed;
        cs->preSemanticIrCfgStartupSuppressed = ZR_TRUE;
        restoreSemanticCfgStartupSuppression = ZR_TRUE;
    }
    if (hasSemanticCfg) {
        hasSemanticSlotSnapshot = compiler_semantic_cfg_capture_slots(
                cs, &semanticSlotSnapshot);
        if (!hasSemanticSlotSnapshot) {
            ZrParser_Compiler_Error(
                    cs, "Failed to snapshot semantic branch values", node->location);
            return;
        }
        previousSemanticCfgAbruptIsLocal =
                cs->preSemanticIrCfgAbruptIsLocal;
        cs->preSemanticIrCfgAbruptIsLocal = ZR_TRUE;
        restoreSemanticCfgAbruptMode = ZR_TRUE;
    }
    
    // 创建 else 标签
    TZrSize elseLabelId = create_label(cs);
    TZrSize endLabelId = create_label(cs);
    
    // JUMP_IF false -> else
    TZrInstruction jumpIfInst = compiler_create_jump_if_false_for_condition(cs, ifExpr->condition, condSlot);
    TZrSize jumpIfIndex = cs->instructionCount;
    emit_instruction(cs, jumpIfInst);
    add_pending_jump(cs, jumpIfIndex, elseLabelId);
    
    // 编译 then 分支
    if (ifExpr->thenExpr != ZR_NULL) {
        ZrParser_Statement_Compile(cs, ifExpr->thenExpr);
    }
    if (cs->hasError) {
        goto cleanup;
    }
    if (hasSemanticCfg && !cs->preSemanticIrCfgActive) {
        hasSemanticCfg = ZR_FALSE;
    }
    if (hasSemanticCfg &&
        cs->preSemanticIrCfgBlock != ZR_PARSER_CFG_INVALID_BLOCK_ID &&
        !compiler_semantic_cfg_jump(cs, joinBlock, node->location)) {
        ZrParser_Compiler_Error(cs, "Failed to record if true branch", node->location);
        goto cleanup;
    }
    
    // JUMP -> end
    TZrInstruction jumpEndInst = create_instruction_1(ZR_INSTRUCTION_ENUM(JUMP), 0, 0);  // 偏移将在后面填充
    TZrSize jumpEndIndex = cs->instructionCount;
    emit_instruction(cs, jumpEndInst);
    add_pending_jump(cs, jumpEndIndex, endLabelId);
    
    // 解析 else 标签
    resolve_label(cs, elseLabelId);
    if (hasSemanticCfg) {
        if (!compiler_semantic_cfg_restore_slots(
                    cs, &semanticSlotSnapshot)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to restore semantic branch values", node->location);
            goto cleanup;
        }
        compiler_semantic_cfg_enter(cs, elseBlock);
    }
    
    // 编译 else 分支
    if (ifExpr->elseExpr != ZR_NULL) {
        ZrParser_Statement_Compile(cs, ifExpr->elseExpr);
    }
    if (cs->hasError) {
        goto cleanup;
    }
    if (hasSemanticCfg && !cs->preSemanticIrCfgActive) {
        hasSemanticCfg = ZR_FALSE;
    }
    if (hasSemanticCfg &&
        cs->preSemanticIrCfgBlock != ZR_PARSER_CFG_INVALID_BLOCK_ID &&
        !compiler_semantic_cfg_jump(cs, joinBlock, node->location)) {
        ZrParser_Compiler_Error(cs, "Failed to record if false branch", node->location);
        goto cleanup;
    }
    
    // 解析 end 标签
    resolve_label(cs, endLabelId);
    if (hasSemanticCfg && joinBlock != ZR_PARSER_CFG_INVALID_BLOCK_ID) {
        if (!compiler_semantic_cfg_restore_slots(
                    cs, &semanticSlotSnapshot)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to restore semantic join values", node->location);
            goto cleanup;
        }
        compiler_semantic_cfg_enter(cs, joinBlock);
    } else if (hasSemanticCfg && !previousSemanticCfgAbruptIsLocal) {
        cs->preSemanticIrCfgTerminated = ZR_TRUE;
    }

cleanup:
    if (restoreSemanticCfgAbruptMode) {
        cs->preSemanticIrCfgAbruptIsLocal =
                previousSemanticCfgAbruptIsLocal;
    }
    if (restoreSemanticCfgStartupSuppression) {
        cs->preSemanticIrCfgStartupSuppressed =
                previousSemanticCfgStartupSuppressed;
    }
    if (hasSemanticSlotSnapshot) {
        compiler_semantic_cfg_free_slots(cs, &semanticSlotSnapshot);
    }
}

// 编译 while 语句
ZR_PARSER_API void ZrParser_Statement_Compile(SZrCompilerState *cs, SZrAstNode *node) {
    SZrAstNode *oldCurrentAst;
    SZrCompilerSemanticIrIsolation semanticIrIsolation;
    TZrBool hasSemanticIrIsolation = ZR_FALSE;
    TZrBool isolateTerminatedSemanticIr;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    oldCurrentAst = cs->currentAst;
    cs->currentAst = node;
    compile_statement_trace("statement compile dispatch node=%p type=%d", (void *)node, (int)node->type);

    isolateTerminatedSemanticIr = cs->preSemanticIrCfgTerminated;
    if (isolateTerminatedSemanticIr ||
        (cs->currentFunctionNode != ZR_NULL &&
         ((node->type == ZR_AST_IF_EXPRESSION &&
           node->data.ifExpression.isStatement &&
           !compiler_semantic_cfg_return_through_finally_is_active(cs) &&
           !compiler_semantic_cfg_throw_through_finally_is_active(cs)) ||
          node->type == ZR_AST_WHILE_LOOP ||
          node->type == ZR_AST_FOR_LOOP ||
          node->type == ZR_AST_FOREACH_LOOP ||
          node->type == ZR_AST_TRY_CATCH_FINALLY_STATEMENT))) {
        if (!compiler_semantic_ir_isolation_begin(
                    cs, &semanticIrIsolation)) {
            ZrParser_Compiler_Error(
                    cs,
                    isolateTerminatedSemanticIr
                            ? "Failed to isolate unreachable statement Semantic IR"
                            : "Failed to isolate declared callable control-flow Semantic IR",
                    node->location);
            cs->currentAst = oldCurrentAst;
            return;
        }
        hasSemanticIrIsolation = ZR_TRUE;
    }
    
    switch (node->type) {
        case ZR_AST_VARIABLE_DECLARATION:
            compile_variable_declaration(cs, node);
            break;
        
        case ZR_AST_EXPRESSION_STATEMENT:
            compile_expression_statement(cs, node);
            break;

        case ZR_AST_USING_STATEMENT:
            compile_using_statement(cs, node);
            break;
        
        case ZR_AST_RETURN_STATEMENT:
            compile_return_statement(cs, node);
            break;
        
        case ZR_AST_BLOCK:
            compile_block_statement(cs, node);
            break;
        
        case ZR_AST_IF_EXPRESSION:
            // 检查是否是语句（isStatement 标志）
            if (node->data.ifExpression.isStatement) {
                compile_if_statement(cs, node);
            } else {
                // 作为表达式处理
                ZrParser_Expression_Compile(cs, node);
            }
            break;
        
        case ZR_AST_WHILE_LOOP:
            // 检查是否是语句
            if (node->data.whileLoop.isStatement) {
                compile_while_statement(cs, node);
            } else {
                // 作为表达式处理（暂不支持）
                ZrParser_Compiler_Error(cs, "While loop as expression is not supported", node->location);
            }
            break;
        
        case ZR_AST_FOR_LOOP:
            compile_for_statement(cs, node);
            break;
        
        case ZR_AST_FOREACH_LOOP:
            compile_foreach_statement(cs, node);
            break;
        
        case ZR_AST_SWITCH_EXPRESSION:
            // 检查是否是语句
            if (node->data.switchExpression.isStatement) {
                compile_switch_statement(cs, node);
            } else {
                // 作为表达式处理
                ZrParser_Expression_Compile(cs, node);
            }
            break;
        
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            compile_break_continue_statement(cs, node);
            break;
        
        case ZR_AST_THROW_STATEMENT:
            compile_throw_statement(cs, node);
            break;
        
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            compile_try_catch_finally_statement(cs, node);
            break;
        
        case ZR_AST_OUT_STATEMENT:
            compile_out_statement(cs, node);
            break;

        case ZR_AST_YIELD_STATEMENT:
            compiler_iterator_compile_yield(cs, node);
            break;
        
        case ZR_AST_FUNCTION_DECLARATION:
            // 函数声明可以作为语句编译（嵌套函数）
            compile_function_declaration(cs, node);
            break;

        case ZR_AST_EXTERN_BLOCK:
            ZrParser_Compiler_CompileExternBlock(cs, node);
            break;

        case ZR_AST_COMPILE_TIME_DECLARATION:
            if (node->data.compileTimeDeclaration.selectedBranch == ZR_NULL &&
                !ZrParser_CompileTimeDeclaration_Execute(cs, node)) {
                break;
            }
            if (node->data.compileTimeDeclaration.isConditionalPruning &&
                node->data.compileTimeDeclaration.selectedBranch != ZR_NULL) {
                ZrParser_Statement_Compile(cs, node->data.compileTimeDeclaration.selectedBranch);
            }
            break;
        
        default:
            // 检查是否是声明类型（不应该作为语句编译）
            if (node->type == ZR_AST_INTERFACE_METHOD_SIGNATURE ||
                node->type == ZR_AST_INTERFACE_FIELD_DECLARATION ||
                node->type == ZR_AST_INTERFACE_PROPERTY_SIGNATURE ||
                node->type == ZR_AST_INTERFACE_META_SIGNATURE ||
                node->type == ZR_AST_STRUCT_FIELD ||
                node->type == ZR_AST_STRUCT_METHOD ||
                node->type == ZR_AST_STRUCT_META_FUNCTION ||
                node->type == ZR_AST_CLASS_FIELD ||
                node->type == ZR_AST_CLASS_METHOD ||
                node->type == ZR_AST_CLASS_PROPERTY ||
                node->type == ZR_AST_PROPERTY_DECLARATION ||
                node->type == ZR_AST_PROPERTY_ACCESSOR ||
                node->type == ZR_AST_CLASS_META_FUNCTION ||
                node->type == ZR_AST_STRUCT_DECLARATION ||
                node->type == ZR_AST_CLASS_DECLARATION ||
                node->type == ZR_AST_INTERFACE_DECLARATION ||
                node->type == ZR_AST_ENUM_DECLARATION ||
                node->type == ZR_AST_UNION_DECLARATION ||
                node->type == ZR_AST_EXTERN_FUNCTION_DECLARATION ||
                node->type == ZR_AST_EXTERN_DELEGATE_DECLARATION ||
                node->type == ZR_AST_ENUM_MEMBER ||
                node->type == ZR_AST_UNION_VARIANT ||
                node->type == ZR_AST_MODULE_DECLARATION ||
                node->type == ZR_AST_SCRIPT) {
                // 这些是声明类型，不应该作为语句编译
                static TZrChar errorMsg[ZR_PARSER_ERROR_BUFFER_LENGTH];
                const TZrChar *typeName = "UNKNOWN";
                switch (node->type) {
                    case ZR_AST_INTERFACE_METHOD_SIGNATURE: typeName = "INTERFACE_METHOD_SIGNATURE"; break;
                    case ZR_AST_INTERFACE_FIELD_DECLARATION: typeName = "INTERFACE_FIELD_DECLARATION"; break;
                    case ZR_AST_INTERFACE_PROPERTY_SIGNATURE: typeName = "INTERFACE_PROPERTY_SIGNATURE"; break;
                    case ZR_AST_INTERFACE_META_SIGNATURE: typeName = "INTERFACE_META_SIGNATURE"; break;
                    case ZR_AST_STRUCT_FIELD: typeName = "STRUCT_FIELD"; break;
                    case ZR_AST_STRUCT_METHOD: typeName = "STRUCT_METHOD"; break;
                    case ZR_AST_STRUCT_META_FUNCTION: typeName = "STRUCT_META_FUNCTION"; break;
                    case ZR_AST_CLASS_FIELD: typeName = "CLASS_FIELD"; break;
                    case ZR_AST_CLASS_METHOD: typeName = "CLASS_METHOD"; break;
                    case ZR_AST_CLASS_PROPERTY: typeName = "CLASS_PROPERTY"; break;
                    case ZR_AST_PROPERTY_DECLARATION: typeName = "PROPERTY_DECLARATION"; break;
                    case ZR_AST_PROPERTY_ACCESSOR: typeName = "PROPERTY_ACCESSOR"; break;
                    case ZR_AST_CLASS_META_FUNCTION: typeName = "CLASS_META_FUNCTION"; break;
                    case ZR_AST_STRUCT_DECLARATION: typeName = "STRUCT_DECLARATION"; break;
                    case ZR_AST_CLASS_DECLARATION: typeName = "CLASS_DECLARATION"; break;
                    case ZR_AST_INTERFACE_DECLARATION: typeName = "INTERFACE_DECLARATION"; break;
                    case ZR_AST_ENUM_DECLARATION: typeName = "ENUM_DECLARATION"; break;
                    case ZR_AST_UNION_DECLARATION: typeName = "UNION_DECLARATION"; break;
                    case ZR_AST_EXTERN_FUNCTION_DECLARATION: typeName = "EXTERN_FUNCTION_DECLARATION"; break;
                    case ZR_AST_EXTERN_DELEGATE_DECLARATION: typeName = "EXTERN_DELEGATE_DECLARATION"; break;
                    case ZR_AST_ENUM_MEMBER: typeName = "ENUM_MEMBER"; break;
                    case ZR_AST_UNION_VARIANT: typeName = "UNION_VARIANT"; break;
                    case ZR_AST_MODULE_DECLARATION: typeName = "MODULE_DECLARATION"; break;
                    case ZR_AST_SCRIPT: typeName = "SCRIPT"; break;
                    default: break;
                }
                snprintf(errorMsg, sizeof(errorMsg), 
                        "Declaration type '%s' (type %d) cannot be used as a statement at line %d:%d", 
                        typeName, node->type, 
                        node->location.start.line, node->location.start.column);
                ZrParser_Compiler_Error(cs, errorMsg, node->location);
                break;
            }
            
            // 其他类型尝试作为表达式编译
            ZrParser_Expression_Compile(cs, node);
            break;
    }

    if (hasSemanticIrIsolation) {
        compiler_semantic_ir_isolation_end(cs, &semanticIrIsolation);
    }
    cs->currentAst = oldCurrentAst;
    compile_statement_trace("statement compile dispatch done node=%p type=%d hasError=%d",
                            (void *)node,
                            (int)node->type,
                            (int)cs->hasError);
}

static TZrBool compile_statement_trace_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        const TZrChar *flag = getenv("ZR_VM_TRACE_PROJECT_STARTUP");
        enabled = (flag != ZR_NULL && flag[0] != '\0') ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static void compile_statement_trace(const TZrChar *format, ...) {
    va_list arguments;

    if (!compile_statement_trace_enabled() || format == ZR_NULL) {
        return;
    }

    va_start(arguments, format);
    fprintf(stderr, "[zr-compile-stmt] ");
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(arguments);
}

// 编译解构对象赋值：var {key1, key2, ...} = value;
