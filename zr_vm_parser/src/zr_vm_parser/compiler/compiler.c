#include "compiler/compiler_script_entry.h"
//
// Created by Auto on 2025/01/XX.
//

#include "compiler/compiler_internal.h"
#include "compiler/compiler_call_binding.h"
#include "compiler/compiler_type_prototype_lookup.h"
#include "compiler/compile_time/compile_time_executor_internal.h"
#include "compiler/declaration/compiler_attribute_binding.h"
#include "compiler/declaration/compiler_generic_import.h"
#include "compiler/declaration/compiler_union_import.h"
#include "compiler/compiler_top_level_duplicate.h"
#include "compiler/compiler_module_values.h"
#include "compiler/compiler_type_order.h"
#include "compiler/semantic/compiler_source_retention_internal.h"
#include "zr_vm_parser/semantic_calls.h"
#include "zr_vm_parser/strict_no_gc.h"
#include "semantic/semantic_scope_facts.h"
#include "type_inference/type_inference_import_reuse.h"

static TZrBool compiler_check_callable_annotations(const SZrAstNode *node, void *context) {
    SZrCompilerState *cs = context;
    SZrAstNodeArray *params = ZR_NULL;
    const SZrParameter *rest = ZR_NULL;
    switch (node->type) {
        case ZR_AST_FUNCTION_DECLARATION: params = node->data.functionDeclaration.params; rest = node->data.functionDeclaration.args; break;
        case ZR_AST_EXTERN_FUNCTION_DECLARATION: params = node->data.externFunctionDeclaration.params; rest = node->data.externFunctionDeclaration.args; break;
        case ZR_AST_EXTERN_DELEGATE_DECLARATION: params = node->data.externDelegateDeclaration.params; rest = node->data.externDelegateDeclaration.args; break;
        case ZR_AST_INTERFACE_METHOD_SIGNATURE: params = node->data.interfaceMethodSignature.params; rest = node->data.interfaceMethodSignature.args; break;
        case ZR_AST_INTERFACE_META_SIGNATURE: params = node->data.interfaceMetaSignature.params; rest = node->data.interfaceMetaSignature.args; break;
        case ZR_AST_STRUCT_METHOD: params = node->data.structMethod.params; rest = node->data.structMethod.args; break;
        case ZR_AST_STRUCT_META_FUNCTION: params = node->data.structMetaFunction.params; rest = node->data.structMetaFunction.args; break;
        case ZR_AST_CLASS_METHOD: params = node->data.classMethod.params; rest = node->data.classMethod.args; break;
        case ZR_AST_CLASS_META_FUNCTION: params = node->data.classMetaFunction.params; rest = node->data.classMetaFunction.args; break;
        case ZR_AST_LAMBDA_EXPRESSION: params = node->data.lambdaExpression.params; rest = node->data.lambdaExpression.args; break;
        case ZR_AST_FUNCTION_TYPE: params = node->data.functionType.params; rest = node->data.functionType.args; break;
        default: return ZR_TRUE;
    }
    const SZrAstNode *at = ZR_NULL;
    for (TZrSize i = 0; params && i < params->count; ++i) {
        const SZrAstNode *param = params->nodes[i];
        if (param && param->type == ZR_AST_PARAMETER && !param->data.parameter.typeInfo) { at = param; break; }
    }
    if (!at && rest && !rest->typeInfo) at = node;
    if (!at) return ZR_TRUE;
    compiler_typing_error(cs, at, "strict_parameter_type", "A parameter requires an explicit type.",
                          "Annotate the parameter; use object for a dynamic value.");
    return ZR_FALSE;
}

TZrBool compiler_check_strict_parameters(SZrCompilerState *cs, SZrAstNode *root) {
    if (!cs->state->global->strictProjectTyping) return ZR_TRUE;
    if (ZrParser_Ast_Visit(root, compiler_check_callable_annotations, cs)) return ZR_TRUE;
    if (!cs->hasError) ZrParser_Compiler_Error(cs, "Could not traverse callable declarations", root->location);
    return ZR_FALSE;
}

/* Children finish quickening before their owner. A source graph is published
 * only when every final instruction array satisfies the VM contract. */
static TZrBool compiler_instruction_graph_verified(const SZrFunction *function) {
    if (!function->instructionsVerified) return ZR_FALSE;
    for (TZrUInt32 i = 0u; i < function->childFunctionLength; ++i)
        if (!compiler_instruction_graph_verified(&function->childFunctionList[i])) return ZR_FALSE;
    return ZR_TRUE;
}

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "compiler/module_init_analysis.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_core/function_aot_ir.h"

static TZrBool zr_parser_compile_trace_enabled(void);
static void zr_parser_compile_trace(const TZrChar *format, ...);
static void zr_parser_source_compile_capture_error(TZrPtr userData,
                                                   const SZrFileRange *location,
                                                   const TZrChar *message,
                                                   EZrToken token);

typedef struct SZrSourceCompileErrorCapture {
    TZrBool hadError;
    SZrSourceCompileDiagnostic *diagnostic;
} SZrSourceCompileErrorCapture;

static void zr_parser_source_report_failure(SZrSourceCompileDiagnostic *diagnostic,
        EZrSourceCompileStage stage, EZrSourceCompileResult result) {
    if (diagnostic != ZR_NULL && diagnostic->result == ZR_SOURCE_RESULT_OK) {
        diagnostic->stage = stage;
        diagnostic->result = result;
    }
}

static void zr_parser_source_compile_discard_cache(
        SZrState *state,
        SZrParserSourceComptimeCache *cache) {
    if (state == ZR_NULL || cache == ZR_NULL || cache->outputSnapshot == ZR_NULL) {
        return;
    }
    ZrParser_ComptimeCache_FreeSnapshot(
            state, cache->outputSnapshot, cache->outputSnapshotSize);
    cache->outputSnapshot = ZR_NULL;
    cache->outputSnapshotSize = 0U;
}

// 初始化编译器状态

static void compiler_accumulate_protocol_mask_from_type_names(SZrCompilerState *cs,
                                                              const SZrArray *typeNames,
                                                              TZrUInt64 *protocolMask) {
    if (cs == ZR_NULL || typeNames == ZR_NULL || protocolMask == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < typeNames->length; index++) {
        SZrString **typeNamePtr = (SZrString **)ZrCore_Array_Get((SZrArray *)typeNames, index);
        SZrTypePrototypeInfo *prototype;

        if (typeNamePtr == ZR_NULL || *typeNamePtr == ZR_NULL) {
            continue;
        }

        ensure_generic_instance_type_prototype(cs, *typeNamePtr);
        prototype = find_compiler_type_prototype_inference(cs, *typeNamePtr);
        if (prototype != ZR_NULL) {
            *protocolMask |= prototype->protocolMask;
        }
    }
}

static TZrUInt64 compiler_protocol_mask_from_prototype_info(SZrCompilerState *cs, SZrTypePrototypeInfo *info) {
    TZrUInt64 protocolMask = 0;

    if (cs == ZR_NULL || info == ZR_NULL) {
        return 0;
    }

    protocolMask = info->protocolMask;
    compiler_accumulate_protocol_mask_from_type_names(cs, &info->inherits, &protocolMask);
    compiler_accumulate_protocol_mask_from_type_names(cs, &info->implements, &protocolMask);
    return protocolMask;
}

static TZrUInt32 compiler_member_contract_role_from_member_info(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL) {
        return ZR_MEMBER_CONTRACT_ROLE_NONE;
    }

    return memberInfo->contractRole;
}

static TZrBool compiler_add_decorator_name_array_constant(SZrCompilerState *cs,
                                                          const SZrArray *decorators,
                                                          TZrUInt32 *outConstantIndex) {
    SZrObject *decoratorArray;
    SZrTypeValue arrayValue;

    if (outConstantIndex != ZR_NULL) {
        *outConstantIndex = 0;
    }

    if (cs == ZR_NULL || decorators == ZR_NULL || outConstantIndex == ZR_NULL || decorators->length == 0) {
        return ZR_TRUE;
    }

    decoratorArray = ZrCore_Object_NewCustomized(cs->state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    if (decoratorArray == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCore_Object_Init(cs->state, decoratorArray);

    for (TZrSize index = 0; index < decorators->length; index++) {
        SZrTypeDecoratorInfo *decoratorInfo = (SZrTypeDecoratorInfo *)ZrCore_Array_Get((SZrArray *)decorators, index);
        SZrTypeValue keyValue;
        SZrTypeValue entryValue;

        if (decoratorInfo == ZR_NULL || decoratorInfo->name == ZR_NULL) {
            continue;
        }

        ZrCore_Value_InitAsInt(cs->state, &keyValue, (TZrInt64)index);
        ZrCore_Value_InitAsRawObject(cs->state,
                                     &entryValue,
                                     ZR_CAST_RAW_OBJECT_AS_SUPER(decoratorInfo->name));
        entryValue.type = ZR_VALUE_TYPE_STRING;
        ZrCore_Object_SetValue(cs->state, decoratorArray, &keyValue, &entryValue);
    }

    ZrCore_Value_InitAsRawObject(cs->state, &arrayValue, ZR_CAST_RAW_OBJECT_AS_SUPER(decoratorArray));
    arrayValue.type = ZR_VALUE_TYPE_ARRAY;
    *outConstantIndex = add_constant(cs, &arrayValue);
    return ZR_TRUE;
}

static TZrUInt32 compiler_resolve_serialized_member_function_constant_index(SZrCompilerState *cs,
                                                                            const SZrTypeMemberInfo *memberInfo) {
    SZrTypeValue functionValue;
    SZrTypeValue *existingValue;

    if (cs == ZR_NULL || memberInfo == ZR_NULL || memberInfo->compiledFunction == ZR_NULL) {
        return memberInfo != ZR_NULL ? memberInfo->functionConstantIndex : 0;
    }

    /*
     * Member functions are already registered in the enclosing compiler state's
     * constant pool when the member is compiled. Reusing that canonical index
     * keeps prototype serialization deterministic across toolchains instead of
     * depending on a second add_constant() pass to rediscover the same object.
     */
    if (memberInfo->functionConstantIndex < cs->constants.length) {
        existingValue = (SZrTypeValue *)ZrCore_Array_Get(&cs->constants, memberInfo->functionConstantIndex);
        if (existingValue != ZR_NULL &&
            (existingValue->type == ZR_VALUE_TYPE_FUNCTION || existingValue->type == ZR_VALUE_TYPE_CLOSURE)) {
            return memberInfo->functionConstantIndex;
        }
    }

    ZrCore_Value_InitAsRawObject(cs->state,
                                 &functionValue,
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(memberInfo->compiledFunction));
    return add_constant(cs, &functionValue);
}

static TZrUInt32 compiler_add_serialized_string_constant(SZrCompilerState *cs, SZrString *value) {
    SZrTypeValue stringValue;
    TZrUInt32 index;

    if (cs == ZR_NULL || value == ZR_NULL) {
        return 0;
    }

    ZrCore_Value_InitAsRawObject(cs->state, &stringValue, ZR_CAST_RAW_OBJECT_AS_SUPER(value));
    stringValue.type = ZR_VALUE_TYPE_STRING;

    /* Serialized prototype fields reserve index zero for "not present". */
    for (TZrSize constantIndex = 1u; constantIndex < cs->constants.length; constantIndex++) {
        SZrTypeValue *existingValue =
                (SZrTypeValue *)ZrCore_Array_Get(&cs->constants, constantIndex);
        if (existingValue != ZR_NULL &&
            ZrCore_Value_Equal(cs->state, existingValue, &stringValue)) {
            return (TZrUInt32)constantIndex;
        }
    }

    index = add_constant(cs, &stringValue);
    if (index != 0u) {
        return index;
    }

    ZrCore_Array_Push(cs->state, &cs->constants, &stringValue);
    cs->constantCount = cs->constants.length;
    return (TZrUInt32)(cs->constants.length - 1u);
}

static void compiler_log_failure_summary(SZrCompilerState *cs) {
    const TZrChar *reason = "Unknown error";

    if (cs != ZR_NULL && cs->errorMessage != ZR_NULL) {
        reason = cs->errorMessage;
    }

    ZrCore_Log_Diagnosticf(cs != ZR_NULL ? cs->state : ZR_NULL,
                           ZR_LOG_LEVEL_ERROR,
                           ZR_OUTPUT_CHANNEL_STDERR,
                           "\n=== Compilation Summary ===\n"
                           "Status: FAILED\n"
                           "Reason: %s\n",
                           reason);
}

/* Whether this module can lay out the field of an imported struct as the other module does. */
static TZrBool compiler_imported_struct_field_has_layout(SZrCompilerState *cs,
                                                         const SZrTypePrototypeInfo *owner,
                                                         const SZrTypeMemberInfo *field) {
    const TZrChar *typeName =
            field->fieldTypeName != ZR_NULL ? ZrCore_String_GetNativeString(field->fieldTypeName) : ZR_NULL;
    EZrValueType primitive;

    if (field->fieldSize == 0u || field->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE ||
        (field->modifierFlags & ZR_COMPILED_MEMBER_MODIFIER_REF_FIELD) != 0u) {
        return ZR_FALSE;
    }
    if ((field->modifierFlags & ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD) != 0u) {
        return ZR_TRUE;
    }
    if (typeName == ZR_NULL) {
        return ZR_FALSE;
    }
    if (inferred_type_try_map_primitive_name((TZrNativeString)typeName, strlen(typeName), &primitive)) {
        return (TZrBool)(ZR_VALUE_IS_TYPE_NUMBER(primitive) || primitive == ZR_VALUE_TYPE_BOOL ||
                         field->fieldSize == sizeof(SZrTypeValue));
    }
    /* The runtime finds the layout of a nested struct by its name. A struct of another module with the same name
     * is registered as "module.Name" and does not match here. */
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *info =
                (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);

        if (info != owner && info->name != ZR_NULL && info->importModuleName != ZR_NULL &&
            owner->importModuleName != ZR_NULL && ZrCore_String_Equal(info->name, field->fieldTypeName) &&
            ZrCore_String_Equal(info->importModuleName, owner->importModuleName)) {
            return (TZrBool)(info->layoutByteSize == field->fieldSize &&
                             compiler_type_prototype_serializes_to_runtime(cs, info));
        }
    }
    return ZR_FALSE;
}

TZrBool compiler_type_prototype_serializes_to_runtime(SZrCompilerState *cs, const SZrTypePrototypeInfo *info) {
    const TZrUInt64 contiguousViewProtocols =
            ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_MUTABLE) |
            ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_CONTIGUOUS_VIEW_READONLY);

    if (info != ZR_NULL && info->buildState == ZR_TYPE_BUILD_OPEN) {
        return ZR_TRUE;
    }
    if (info == ZR_NULL || info->name == ZR_NULL || info->typeParameterNode != ZR_NULL) {
        return ZR_FALSE;
    }
    if (!info->isImportedNative) {
        return ZR_TRUE;
    }
    if ((info->type != ZR_OBJECT_PROTOTYPE_TYPE_STRUCT && info->type != ZR_OBJECT_PROTOTYPE_TYPE_UNION) ||
        info->layoutByteSize == 0u || info->layoutByteAlign == 0u) {
        return ZR_FALSE;
    }
    if ((info->protocolMask & contiguousViewProtocols) != 0u) {
        return ZR_TRUE;
    }
    if (info->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION) {
        /* Every payload is a scalar or a value slot, so the layout does not depend on other types. */
        return (TZrBool)(compiler_union_find_registered_import(cs, info->name) != ZR_NULL);
    }
    if (info->genericParameters.length != 0u ||
        !info->allowValueConstruction || (info->modifierFlags & ZR_DECLARATION_MODIFIER_REF_LIKE) != 0u) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < info->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);

        if (member->memberType == ZR_AST_STRUCT_FIELD && !member->isStatic &&
            !compiler_imported_struct_field_has_layout(cs, info, member)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* The runtime links a class before its module has run its imports, and knows neither `var {Base} = import("m")` nor
 * the name of the import variable. "m.Base" makes it load the module. */
static SZrString *compiler_runtime_inherited_type_name(SZrCompilerState *cs, SZrString *typeName) {
    const SZrTypePrototypeInfo *info = find_compiler_type_prototype(cs, typeName);
    SZrString *exportName = compiler_imported_type_export_name(cs, info);
    SZrString *qualifiedName;

    if (exportName == ZR_NULL ||
        (info->isNativeRuntime && strchr(ZrCore_String_GetNativeString(exportName), '<') != ZR_NULL)) {
        return typeName;
    }
    qualifiedName = compile_expression_build_qualified_module_member_type_name(cs, info->importModuleName, exportName);
    return qualifiedName != ZR_NULL ? qualifiedName : typeName;
}

/* Looking up a base type such as I<int> can register it, which moves the list of types. Do that for every type
 * before the types are written. The new types can have base types of their own. */
static void compiler_register_inherited_types(SZrCompilerState *cs) {
    for (TZrSize index = 0u; index < cs->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *info = (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
        const TZrSize inheritCount = info != ZR_NULL ? info->inherits.length : 0u;
        const TZrSize nameCount = info != ZR_NULL ? inheritCount + info->implements.length : 0u;
        for (TZrSize row = 0u; row < nameCount; row++) {
            SZrString **typeName = (SZrString **)(row < inheritCount
                    ? ZrCore_Array_Get((SZrArray *)&info->inherits, row)
                    : ZrCore_Array_Get((SZrArray *)&info->implements, row - inheritCount));
            if (typeName != ZR_NULL && *typeName != ZR_NULL) {
                (void)compiler_runtime_inherited_type_name(cs, *typeName);
                info = (const SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
            }
        }
    }
}

TZrBool serialize_prototype_info_to_binary(SZrCompilerState *cs, SZrTypePrototypeInfo *info, 
                                                 TZrByte **outData, TZrSize *outSize) {
    if (cs == ZR_NULL || info == ZR_NULL || info->name == ZR_NULL || outData == ZR_NULL || outSize == ZR_NULL) {
        return ZR_FALSE;
    }
    
    // 注意：为了保持格式兼容，我们仍然使用字符串索引
    // 但这些索引现在指向 prototype 数据内部的字符串表，而不是常量池
    // TODO: 为了简化实现，我们暂时仍然使用常量池索引，但后续会改为内部字符串表
    
    TZrBool hasMetadata;
    TZrUInt32 metadataConstantIndex;
    if (!compiler_type_export_metadata(cs, info, &hasMetadata, &metadataConstantIndex)) {
        return ZR_FALSE;
    }

    // 1. 使用C原生结构收集数据，避免创建VM对象
    // 先将所有字符串添加到常量池，获取索引（临时方案，后续改为内部字符串表）
    TZrUInt32 nameStringIndex = compiler_add_serialized_string_constant(cs, info->name);
    
    // 2. 添加继承类型名称字符串到常量池
    TZrUInt32 *inheritStringIndices = ZR_NULL;
    TZrUInt32 *decoratorNameIndices = ZR_NULL;
    TZrUInt32 inheritsCount = (TZrUInt32)info->inherits.length;
    TZrUInt32 decoratorsCount = (TZrUInt32)info->decorators.length;
    if (inheritsCount > 0) {
        inheritStringIndices = (TZrUInt32 *)ZrCore_Memory_RawMalloc(cs->state->global, inheritsCount * sizeof(TZrUInt32));
        if (inheritStringIndices == ZR_NULL) {
            return ZR_FALSE;
        }
        
        for (TZrSize i = 0; i < info->inherits.length; i++) {
            SZrString **inheritTypeNamePtr = (SZrString **)ZrCore_Array_Get(&info->inherits, i);
            if (inheritTypeNamePtr != ZR_NULL && *inheritTypeNamePtr != ZR_NULL) {
                SZrTypeValue inheritValue;
                ZrCore_Value_InitAsRawObject(
                        cs->state,
                        &inheritValue,
                        ZR_CAST_RAW_OBJECT_AS_SUPER(compiler_runtime_inherited_type_name(cs, *inheritTypeNamePtr)));
                inheritValue.type = ZR_VALUE_TYPE_STRING;
                inheritStringIndices[i] = add_constant(cs, &inheritValue);
            } else {
                inheritStringIndices[i] = 0;
            }
        }
    }

    if (decoratorsCount > 0) {
        decoratorNameIndices =
                (TZrUInt32 *)ZrCore_Memory_RawMalloc(cs->state->global, decoratorsCount * sizeof(TZrUInt32));
        if (decoratorNameIndices == ZR_NULL) {
            if (inheritStringIndices != ZR_NULL) {
                ZrCore_Memory_RawFree(cs->state->global, inheritStringIndices, inheritsCount * sizeof(TZrUInt32));
            }
            return ZR_FALSE;
        }

        for (TZrSize i = 0; i < info->decorators.length; i++) {
            SZrTypeDecoratorInfo *decoratorInfo =
                    (SZrTypeDecoratorInfo *)ZrCore_Array_Get(&info->decorators, i);
            if (decoratorInfo != ZR_NULL && decoratorInfo->name != ZR_NULL) {
                SZrTypeValue decoratorNameValue;
                ZrCore_Value_InitAsRawObject(cs->state,
                                            &decoratorNameValue,
                                            ZR_CAST_RAW_OBJECT_AS_SUPER(decoratorInfo->name));
                decoratorNameValue.type = ZR_VALUE_TYPE_STRING;
                decoratorNameIndices[i] = add_constant(cs, &decoratorNameValue);
            } else {
                decoratorNameIndices[i] = 0;
            }
        }
    }
    
    // 3. 计算序列化数据大小（使用C原生结构）
    TZrUInt32 membersCount = (TZrUInt32)info->members.length;
    TZrSize serializedSize = sizeof(SZrCompiledPrototypeInfo) + 
                             (inheritsCount > 0 ? inheritsCount * sizeof(TZrUInt32) : 0) +
                             (decoratorsCount > 0 ? decoratorsCount * sizeof(TZrUInt32) : 0) +
                             membersCount * sizeof(SZrCompiledMemberInfo);
    
    // 4. 分配序列化数据缓冲区（C原生内存，非VM对象）
    TZrByte *serializedData = (TZrByte *)ZrCore_Memory_RawMalloc(cs->state->global, serializedSize);
    if (serializedData == ZR_NULL) {
        if (inheritStringIndices != ZR_NULL) {
            ZrCore_Memory_RawFree(cs->state->global, inheritStringIndices, inheritsCount * sizeof(TZrUInt32));
        }
        if (decoratorNameIndices != ZR_NULL) {
            ZrCore_Memory_RawFree(cs->state->global, decoratorNameIndices, decoratorsCount * sizeof(TZrUInt32));
        }
        return ZR_FALSE;
    }
    
    // 5. 填充序列化数据（使用C原生结构，避免指针，所有数据直接嵌入）
    SZrCompiledPrototypeInfo *protoInfo = (SZrCompiledPrototypeInfo *)serializedData;
    ZrCore_Memory_RawSet(protoInfo, 0, sizeof(*protoInfo));
    protoInfo->nameStringIndex = nameStringIndex;
    protoInfo->type = (TZrUInt32)info->type;
    protoInfo->accessModifier = (TZrUInt32)info->accessModifier;
    protoInfo->inheritsCount = inheritsCount;
    protoInfo->membersCount = membersCount;
    protoInfo->protocolMask = compiler_protocol_mask_from_prototype_info(cs, info);
    protoInfo->hasDecoratorMetadata = hasMetadata;
    protoInfo->decoratorMetadataConstantIndex = metadataConstantIndex;
    protoInfo->decoratorsCount = decoratorsCount;
    protoInfo->modifierFlags =
            info->modifierFlags |
            (info->isImportedNative
                     ? ZR_TYPE_MODIFIER_FLAG_IMPORTED_LAYOUT_ONLY
                     : 0u);
    protoInfo->nextVirtualSlotIndex = info->nextVirtualSlotIndex;
    protoInfo->nextPropertyIdentity = info->nextPropertyIdentity;
    protoInfo->layoutByteSize = info->layoutByteSize;
    protoInfo->layoutByteAlign = info->layoutByteAlign;
    
    // 复制继承类型索引数组到序列化数据中（紧跟在结构体后面）
    TZrUInt32 *embeddedInheritIndices = (TZrUInt32 *)(serializedData + sizeof(SZrCompiledPrototypeInfo));
    if (inheritsCount > 0 && inheritStringIndices != ZR_NULL) {
        memcpy(embeddedInheritIndices, inheritStringIndices, inheritsCount * sizeof(TZrUInt32));
        ZrCore_Memory_RawFree(cs->state->global, inheritStringIndices, inheritsCount * sizeof(TZrUInt32));
    }

    TZrUInt32 *embeddedDecoratorIndices = embeddedInheritIndices + inheritsCount;
    if (decoratorsCount > 0 && decoratorNameIndices != ZR_NULL) {
        memcpy(embeddedDecoratorIndices, decoratorNameIndices, decoratorsCount * sizeof(TZrUInt32));
        ZrCore_Memory_RawFree(cs->state->global, decoratorNameIndices, decoratorsCount * sizeof(TZrUInt32));
    }

    // 序列化成员信息（紧跟在继承数组后面）
    SZrCompiledMemberInfo *members = (SZrCompiledMemberInfo *)(serializedData + 
                                                                 sizeof(SZrCompiledPrototypeInfo) +
                                                                 inheritsCount * sizeof(TZrUInt32) +
                                                                 decoratorsCount * sizeof(TZrUInt32));
    for (TZrSize i = 0; i < info->members.length; i++) {
        SZrTypeMemberInfo *memberInfo = (SZrTypeMemberInfo *)ZrCore_Array_Get(&info->members, i);
        if (memberInfo == ZR_NULL) {
            continue;
        }
        
        SZrCompiledMemberInfo *compiledMember = &members[i];
        ZrCore_Memory_RawSet(compiledMember, 0, sizeof(*compiledMember));
        compiledMember->memberType = (TZrUInt32)memberInfo->memberType;
        compiledMember->accessModifier = (TZrUInt32)memberInfo->accessModifier;
        compiledMember->isStatic = memberInfo->isStatic ? ZR_TRUE : ZR_FALSE;
        compiledMember->isConst =
                memberInfo->isConst ||
                        memberInfo->receiverEffect ==
                                ZR_CANONICAL_RECEIVER_READONLY
                        ? ZR_TRUE
                        : ZR_FALSE;
        compiledMember->reservedRemovedUsingManaged = 0u;
        compiledMember->ownershipQualifier = (TZrUInt32)memberInfo->ownershipQualifier;
        compiledMember->callsClose = memberInfo->callsClose ? ZR_TRUE : ZR_FALSE;
        compiledMember->callsDestructor = memberInfo->callsDestructor ? ZR_TRUE : ZR_FALSE;
        compiledMember->declarationOrder = memberInfo->declarationOrder;
        compiledMember->contractRole = compiler_member_contract_role_from_member_info(memberInfo);
        if (!compiler_member_export_metadata(cs, info, memberInfo, &hasMetadata,
                                             &compiledMember->decoratorMetadataConstantIndex)) {
            ZrCore_Memory_RawFree(cs->state->global, serializedData, serializedSize);
            return ZR_FALSE;
        }
        compiledMember->hasDecoratorMetadata = hasMetadata ? ZR_TRUE : ZR_FALSE;
        compiledMember->hasDecoratorNames = memberInfo->decorators.length > 0 ? ZR_TRUE : ZR_FALSE;
        compiledMember->decoratorNamesConstantIndex = 0;
        compiledMember->modifierFlags = memberInfo->modifierFlags;
        compiledMember->ownerTypeNameStringIndex =
                compiler_add_serialized_string_constant(cs, memberInfo->ownerTypeName);
        compiledMember->baseDefinitionOwnerTypeNameStringIndex =
                compiler_add_serialized_string_constant(cs, memberInfo->baseDefinitionOwnerTypeName);
        compiledMember->baseDefinitionNameStringIndex =
                compiler_add_serialized_string_constant(cs, memberInfo->baseDefinitionName);
        compiledMember->virtualSlotIndex = memberInfo->virtualSlotIndex;
        compiledMember->interfaceContractSlot = memberInfo->interfaceContractSlot;
        compiledMember->propertyIdentity = memberInfo->propertyIdentity;
        compiledMember->accessorRole = memberInfo->accessorRole;
        if (compiledMember->hasDecoratorNames &&
            !compiler_add_decorator_name_array_constant(cs,
                                                        &memberInfo->decorators,
                                                        &compiledMember->decoratorNamesConstantIndex)) {
            ZrCore_Memory_RawFree(cs->state->global, serializedData, serializedSize);
            return ZR_FALSE;
        }

        // 添加成员名称字符串到常量池（临时方案）
        compiledMember->nameStringIndex = compiler_add_serialized_string_constant(cs, memberInfo->name);
        
        // 字段特定信息
        if (memberInfo->memberType == ZR_AST_STRUCT_FIELD || memberInfo->memberType == ZR_AST_CLASS_FIELD) {
            compiledMember->fieldTypeNameStringIndex =
                    compiler_add_serialized_string_constant(cs, memberInfo->fieldTypeName);
            compiledMember->fieldOffset = memberInfo->fieldOffset;
            compiledMember->fieldSize = memberInfo->fieldSize;
            // 方法字段清零
            compiledMember->isMetaMethod = ZR_FALSE;
            compiledMember->metaType = 0;
            compiledMember->functionConstantIndex = 0;
            compiledMember->parameterCount = 0;
            compiledMember->returnTypeNameStringIndex = 0;
        }

        if (memberInfo->memberType == ZR_AST_UNION_VARIANT) {
            compiledMember->fieldTypeNameStringIndex =
                    compiler_add_serialized_string_constant(cs, memberInfo->fieldTypeName);
            compiledMember->fieldOffset = memberInfo->fieldOffset;
            compiledMember->fieldSize = memberInfo->fieldSize;
            compiledMember->parameterCount = memberInfo->parameterCount;
            compiledMember->returnTypeNameStringIndex =
                    compiler_add_serialized_string_constant(cs, memberInfo->returnTypeName);
        }

        if (memberInfo->memberType == ZR_AST_PROPERTY_DECLARATION) {
            compiledMember->fieldTypeNameStringIndex =
                    compiler_add_serialized_string_constant(cs, memberInfo->fieldTypeName);
            compiledMember->parameterCount = memberInfo->propertyValueTypeId;
            compiledMember->metaType =
                    memberInfo->fieldType != ZR_NULL
                            ? (TZrUInt32)memberInfo->fieldType->referenceAccess
                            : (TZrUInt32)ZR_REFERENCE_ACCESS_NONE;
            compiledMember->isMetaMethod =
                    memberInfo->exportsWritableRef ? ZR_TRUE : ZR_FALSE;
        }
        
        // 方法特定信息
        if (memberInfo->memberType == ZR_AST_STRUCT_METHOD || 
            memberInfo->memberType == ZR_AST_STRUCT_META_FUNCTION ||
            memberInfo->memberType == ZR_AST_CLASS_METHOD ||
            memberInfo->memberType == ZR_AST_CLASS_META_FUNCTION) {
            compiledMember->isMetaMethod = memberInfo->isMetaMethod ? ZR_TRUE : ZR_FALSE;
            compiledMember->metaType = (TZrUInt32)memberInfo->metaType;
            if (memberInfo->compiledFunction != ZR_NULL) {
                compiledMember->functionConstantIndex =
                        compiler_resolve_serialized_member_function_constant_index(cs, memberInfo);
            } else {
                compiledMember->functionConstantIndex = memberInfo->functionConstantIndex;
            }
            compiledMember->parameterCount = memberInfo->parameterCount;
            // 处理返回类型名称
            compiledMember->returnTypeNameStringIndex =
                    compiler_add_serialized_string_constant(cs, memberInfo->returnTypeName);
            // 字段字段清零
            compiledMember->fieldTypeNameStringIndex = 0;
            compiledMember->fieldOffset = 0;
            compiledMember->fieldSize = 0;
        } else if (memberInfo->memberType != ZR_AST_UNION_VARIANT) {
            // 非方法成员，返回类型字段清零
            compiledMember->returnTypeNameStringIndex = 0;
        }
    }
    
    // 6. 返回序列化数据（不存储到常量池）
    *outData = serializedData;
    *outSize = serializedSize;
    
    return ZR_TRUE;
}

static void compiler_compile_top_level_statement(SZrCompilerState *cs, SZrAstNode *statement) {
    if (cs == ZR_NULL || statement == ZR_NULL || cs->hasError) {
        return;
    }

    if (compiler_is_compile_tool_import_declaration(cs->state, statement)) {
        return;
    }

    if (statement->type == ZR_AST_COMPILE_TIME_DECLARATION) {
        SZrCompileTimeDeclaration *declaration = &statement->data.compileTimeDeclaration;
        if (declaration->isConditionalPruning && declaration->selectedBranch != ZR_NULL) {
            SZrAstNode *selectedBranch = declaration->selectedBranch;
            if (selectedBranch->type == ZR_AST_BLOCK && selectedBranch->data.block.body != ZR_NULL) {
                for (TZrSize index = 0; index < selectedBranch->data.block.body->count; index++) {
                    compiler_compile_top_level_statement(cs, selectedBranch->data.block.body->nodes[index]);
                    if (cs->hasError) {
                        return;
                    }
                }
            } else {
                compiler_compile_top_level_statement(cs, selectedBranch);
            }
            return;
        }
        return;
    }

    if (compiler_report_duplicate_top_level_type(cs, statement)) {
        return;
    }

    switch (statement->type) {
        case ZR_AST_FUNCTION_DECLARATION:
            compile_function_declaration(cs, statement);
            break;
        case ZR_AST_VARIABLE_DECLARATION:
        case ZR_AST_EXPRESSION_STATEMENT:
        case ZR_AST_USING_STATEMENT:
        case ZR_AST_BLOCK:
        case ZR_AST_RETURN_STATEMENT:
        case ZR_AST_THROW_STATEMENT:
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
        case ZR_AST_IF_EXPRESSION:
        case ZR_AST_SWITCH_EXPRESSION:
        case ZR_AST_WHILE_LOOP:
        case ZR_AST_FOR_LOOP:
        case ZR_AST_FOREACH_LOOP:
            ZrParser_Statement_Compile(cs, statement);
            break;
        case ZR_AST_STRUCT_DECLARATION:
            compile_struct_declaration(cs, statement);
            break;
        case ZR_AST_EXTERN_BLOCK:
            compile_extern_block_declaration(cs, statement);
            break;
        case ZR_AST_CLASS_DECLARATION:
            compile_class_declaration(cs, statement);
            break;
        case ZR_AST_INTERFACE_DECLARATION:
            for (TZrSize index = 0;
                 index < cs->signatureCompiledInterfaceNodes.length;
                 index++) {
                SZrAstNode **compiledNode =
                        (SZrAstNode **)ZrCore_Array_Get(
                                &cs->signatureCompiledInterfaceNodes, index);
                if (compiledNode != ZR_NULL && *compiledNode == statement) {
                    compiler_finalize_interface_decorators(cs, statement);
                    return;
                }
            }
            compile_interface_declaration(cs, statement);
            break;
        case ZR_AST_ENUM_DECLARATION:
            compile_enum_declaration(cs, statement);
            break;
        case ZR_AST_UNION_DECLARATION:
            compile_union_declaration(cs, statement);
            break;
        default:
            if (cs->suppressErrorOutput) { break; }
            ZrCore_Log_Diagnosticf(cs->state,
                                   ZR_LOG_LEVEL_WARNING,
                                   ZR_OUTPUT_CHANNEL_STDERR,
                                   "    Skipping statement type %d (not implemented yet)\n",
                                   statement->type);
            break;
    }
}

static void compiler_compile_interface_signatures(
        SZrCompilerState *cs,
        SZrAstNodeArray *statements) {
    if (cs == ZR_NULL || statements == ZR_NULL || cs->hasError) {
        return;
    }
    for (TZrSize index = 0; index < statements->count; index++) {
        SZrAstNode *statement = statements->nodes[index];

        if (statement == ZR_NULL) {
            continue;
        }
        if (statement->type == ZR_AST_COMPILE_TIME_DECLARATION &&
            statement->data.compileTimeDeclaration.isConditionalPruning &&
            statement->data.compileTimeDeclaration.selectedBranch != ZR_NULL) {
            SZrAstNode *selected =
                    statement->data.compileTimeDeclaration.selectedBranch;
            if (selected->type == ZR_AST_BLOCK) {
                compiler_compile_interface_signatures(
                        cs, selected->data.block.body);
            } else {
                SZrAstNode *selectedNodes[] = {selected};
                SZrAstNodeArray selectedArray = {
                        .nodes = selectedNodes,
                        .count = 1U,
                        .capacity = 1U,
                };
                compiler_compile_interface_signatures(cs, &selectedArray);
            }
            if (cs->hasError) {
                return;
            }
            continue;
        }
        if (statement->type != ZR_AST_INTERFACE_DECLARATION) {
            continue;
        }
        if (compiler_report_duplicate_top_level_type(cs, statement)) {
            return;
        }
        compile_interface_declaration(cs, statement);
        if (cs->hasError) {
            return;
        }
        ZrCore_Array_Push(
                cs->state,
                &cs->signatureCompiledInterfaceNodes,
                &statement);
    }
}

static void compiler_predeclare_attribute_schemas(
        SZrCompilerState *cs,
        SZrAstNodeArray *statements) {
    if (cs == ZR_NULL || statements == ZR_NULL || cs->hasError) {
        return;
    }
    for (TZrSize index = 0U; index < statements->count; index++) {
        SZrAstNode *statement = statements->nodes[index];

        if (statement == ZR_NULL) {
            continue;
        }
        if (statement->type == ZR_AST_COMPILE_TIME_DECLARATION &&
            statement->data.compileTimeDeclaration.isConditionalPruning &&
            statement->data.compileTimeDeclaration.selectedBranch != ZR_NULL) {
            SZrAstNode *selected =
                    statement->data.compileTimeDeclaration.selectedBranch;
            if (selected->type == ZR_AST_BLOCK) {
                compiler_predeclare_attribute_schemas(
                        cs, selected->data.block.body);
            } else {
                SZrAstNode *selectedNodes[] = {selected};
                SZrAstNodeArray selectedArray = {
                        .nodes = selectedNodes,
                        .count = 1U,
                        .capacity = 1U,
                };
                compiler_predeclare_attribute_schemas(cs, &selectedArray);
            }
            if (cs->hasError) {
                return;
            }
            continue;
        }
        if (statement->type == ZR_AST_STRUCT_DECLARATION &&
            !ZrParser_Metadata_RegisterAttributeSchema(cs, statement)) {
            return;
        }
    }
}

typedef enum EZrScriptCompileMode {
    ZR_SCRIPT_NORMAL,
    ZR_SCRIPT_TEST,
    ZR_SCRIPT_IMPORT_METADATA
} EZrScriptCompileMode;

/* Returns false when the compilation cannot go on. */
static TZrBool compile_script_step(SZrCompilerState *cs, const SZrTypeOrderStep *step, TZrSize index,
                                   EZrScriptCompileMode mode) {
    SZrAstNode *statement = step->node;
    const TZrBool isClass = (TZrBool)(statement->type == ZR_AST_CLASS_DECLARATION);

    zr_parser_compile_trace("compile_script stmt[%llu] type=%d", (unsigned long long)index, (int)statement->type);
    if (step->stage == ZR_TYPE_ORDER_STAGE_ALL) {
        compiler_compile_top_level_statement(cs, statement);
    } else if (step->stage == ZR_TYPE_ORDER_STAGE_BODIES) {
        (isClass ? compile_class_bodies : compile_struct_bodies)(cs, statement);
    } else if (!compiler_report_duplicate_top_level_type(cs, statement)) {
        (isClass ? compile_class_signature : compile_struct_signature)(cs, statement);
    }
    if (!cs->hasError) {
        compiler_store_module_values(cs);
    }

    // A failed metadata probe cannot publish a function. Recovering later
    // statements would retry the same failed imports for each use site.
    if (cs->hasError && mode == ZR_SCRIPT_IMPORT_METADATA) {
        return ZR_FALSE;
    }
    if (cs->hasCompileTimeError) {
        cs->hasError = ZR_TRUE;
        return ZR_FALSE;
    }

    // 即使有错误，也继续编译后续语句（除非是致命错误）
    // 这样可以尽可能多地编译成功的语句
    if (cs->hasError && !cs->hasFatalError) {
        ZrCore_Log_Diagnosticf(cs->state,
                               ZR_LOG_LEVEL_WARNING,
                               ZR_OUTPUT_CHANNEL_STDERR,
                               "    Compilation error at statement %zu, resetting error and continuing...\n",
                               index);
        // 清除当前语句的阻塞状态，保留总体失败标记以继续收集后续错误
        cs->hasError = ZR_FALSE;
    } else if (cs->hasFatalError) {
        ZrCore_Log_Diagnosticf(cs->state,
                               ZR_LOG_LEVEL_ERROR,
                               ZR_OUTPUT_CHANNEL_STDERR,
                               "  Fatal error encountered, stopping compilation\n");
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool compile_script_statements_in_order(SZrCompilerState *cs, SZrTypeOrder *order, SZrArray *steps,
                                                  EZrScriptCompileMode mode) {
    for (TZrSize index = 0; index < order->statements->count; index++) {
        SZrAstNode *statement = order->statements->nodes[index];

        if (statement == ZR_NULL) {
            continue;
        }
        if (!compiler_type_order_collect(cs, order, index, steps)) {
            ZrParser_Compiler_Error(cs, "Failed to order type declarations", statement->location);
            return ZR_FALSE;
        }
        for (TZrSize position = 0; position < steps->length; position++) {
            if (!compile_script_step(cs, ZrCore_Array_Get(steps, position), index, mode)) {
                return ZR_FALSE;
            }
        }
    }
    return ZR_TRUE;
}

static TZrBool compile_script_statements(SZrCompilerState *cs, SZrAstNodeArray *statements,
                                         EZrScriptCompileMode mode) {
    SZrTypeOrder order;
    SZrArray steps;
    TZrBool success = ZR_FALSE;

    ZrCore_Array_Init(cs->state, &steps, sizeof(SZrTypeOrderStep), ZR_PARSER_INITIAL_CAPACITY_TINY);
    if (compiler_type_order_init(cs, &order, statements)) {
        compiler_type_order_check_struct_sizes(cs, &order);
        if (cs->hasError && !cs->hasFatalError) {
            cs->hasError = ZR_FALSE; /* reported; the statements can have more errors */
        }
        success = compile_script_statements_in_order(cs, &order, &steps, mode);
    } else {
        ZrParser_Compiler_Error(cs, "Failed to order type declarations", statements->nodes[0]->location);
    }
    compiler_type_order_free(cs, &order);
    ZrCore_Array_Free(cs->state, &steps);
    return success;
}

static void compile_script_mode(SZrCompilerState *cs, SZrAstNode *node, EZrScriptCompileMode mode) {
    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    if (node->type != ZR_AST_SCRIPT) {
        ZrParser_Compiler_Error(cs, "Expected script node", node->location);
        return;
    }

    SZrScript *script = &node->data.script;

    if (cs->semanticContext != ZR_NULL) {
        const TZrUInt64 externalProviderGeneration =
                cs->semanticContext->externalProviderGeneration;
        const FZrSemanticVirtualDeclarationUriResolver virtualDeclarationUriResolver =
                cs->semanticContext->virtualDeclarationUriResolver;
        const TZrPtr virtualDeclarationUriResolverUserData =
                cs->semanticContext->virtualDeclarationUriResolverUserData;
        ZrParser_SemanticContext_Reset(cs->semanticContext);
        cs->semanticContext->externalProviderGeneration =
                externalProviderGeneration;
        ZrParser_SemanticRelations_SetVirtualDeclarationUriResolver(
                cs->semanticContext,
                virtualDeclarationUriResolver,
                virtualDeclarationUriResolverUserData);
        compiler_semantic_ir_reset(cs);
        if (cs->hirModule != ZR_NULL) {
            ZrParser_HirModule_Free(cs->state, cs->hirModule);
            cs->hirModule = ZR_NULL;
        }
        cs->hirModule = ZrParser_HirModule_New(cs->state, cs->semanticContext, node);
    }

    // 设置脚本级别标志（用于区分脚本级变量和函数内变量）
    cs->isScriptLevel = ZR_TRUE;
    
    // 保存脚本 AST 引用（用于类型查找）
    cs->scriptAst = node;

    // 1. 编译模块声明（如果有）
    if (script->moduleName != ZR_NULL) {
        // 处理模块声明（注册模块到全局模块表）
        // 注意：模块注册在运行时进行，编译器只需要记录模块名称
        // 模块名称可以通过entry function的常量池或元数据存储
        // 运行时加载模块时会创建模块对象并注册到全局模块注册表
        // TODO: 这里暂时不生成特殊指令，模块注册在模块加载时自动进行
    }

    // 2. 首先收集并执行所有编译期声明
    if (script->statements != ZR_NULL) {
        enter_scope(cs);

        cs->compilePhase = ZR_PARSER_COMPILE_PHASE_SIGNATURE;
        ZrParser_Compiler_PredeclareExternBindings(cs, script->statements);
        if (cs->hasError) {
            return;
        }

        ZrParser_Compiler_PredeclareFunctionBindings(cs, script->statements);
        if (cs->hasError) {
            return;
        }
        compiler_predeclare_attribute_schemas(cs, script->statements);
        if (cs->hasError) {
            return;
        }
        compiler_compile_interface_signatures(cs, script->statements);
        if (cs->hasError) {
            return;
        }
        if (!compiler_validate_task_effects(cs, node)) {
            return;
        }

        cs->compilePhase = ZR_PARSER_COMPILE_PHASE_EXPANSION;
        // 第二遍：编译运行时代码
        if (!compile_script_statements(cs, script->statements, mode)) {
            return;
        }
        if (cs->hadRecoverableError) {
            cs->hasError = ZR_TRUE;
            return;
        }
        cs->compilePhase = ZR_PARSER_COMPILE_PHASE_LAYOUT;
        if (!cs->hasError && !compiler_build_script_typed_metadata(cs)) {
            ZrParser_Compiler_Error(cs, "Failed to build typed metadata for compiled script", node->location);
            return;
        }
        cs->compilePhase = ZR_PARSER_COMPILE_PHASE_LATE_CHECK;
        if (!ZrParser_CompileTime_ExecuteLateChecksInCompilerState(cs, node)) {
            cs->hasError = ZR_TRUE;
            return;
        }
        if (!cs->hasError) {
            (void)ZrParser_Compiler_PublishSemanticQueryDiagnostics(cs);
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_SemanticRelations_PublishReferenceDefinitions(cs->semanticContext)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish semantic declaration definition relations", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_SemanticRelations_PublishPropertyContracts(cs->semanticContext)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish semantic property accessor relations", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_Semantic_BuildSourceScopeFacts(cs->semanticContext, node)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish source semantic scope facts", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_SemanticRelations_PublishAliasTargets(cs->semanticContext)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish semantic alias target relations", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !compiler_publish_source_constructor_relations(cs)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish source semantic constructor relations", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_SemanticCalls_Publish(cs->semanticContext)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish semantic call edges", node->location);
            return;
        }
        if (!cs->hasError && cs->semanticContext != ZR_NULL &&
            !ZrParser_SemanticRelations_PublishImportOrigins(cs->semanticContext)) {
            ZrParser_Compiler_Error(
                    cs, "Failed to publish semantic import origin relations", node->location);
            return;
        }

        exit_scope(cs);
    }

    // 3. 在返回前添加导出收集代码（如果有导出的变量）
    // 导出收集在运行时进行（在内部模块导入 helper 执行完 __entry 后）
    // 这里只需要确保导出信息被正确记录到函数中
    // 导出的变量信息已存储在 cs->pubVariables 和 cs->proVariables 中
    // 这些信息将在编译完成后复制到函数的 exportedVariables 字段中
    
    // 4. 如果没有显式返回，添加隐式返回
    if (!cs->hasError) {
        // 使用 instructions.length 而不是 instructionCount，确保同步
        if (cs->instructions.length == 0) {
            // 如果没有任何指令，添加隐式返回 null
            TZrUInt32 resultSlot = allocate_stack_slot(cs);
            SZrTypeValue nullValue;
            ZrCore_Value_ResetAsNull(&nullValue);
            TZrUInt32 constantIndex = add_constant(cs, &nullValue);
            TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16) resultSlot,
                                                       (TZrInt32) constantIndex);
            emit_instruction(cs, inst);

            TZrInstruction returnInst =
                    create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16) resultSlot, 0);
            emit_instruction(cs, returnInst);
        } else {
            // 检查最后一条指令是否是 RETURN
            if (cs->instructions.length > 0) {
                // 使用 length 而不是 instructionCount，因为 length 是数组的实际长度
                TZrInstruction *lastInst =
                        (TZrInstruction *) ZrCore_Array_Get(&cs->instructions, cs->instructions.length - 1);
                if (lastInst != ZR_NULL) {
                    EZrInstructionCode lastOpcode = (EZrInstructionCode) lastInst->instruction.operationCode;
                    if (lastOpcode != ZR_INSTRUCTION_ENUM(FUNCTION_RETURN)) {
                        compiler_store_struct_exports(cs, node->location);
                        // 添加隐式返回 null
                        TZrUInt32 resultSlot = allocate_stack_slot(cs);
                        SZrTypeValue nullValue;
                        ZrCore_Value_ResetAsNull(&nullValue);
                        TZrUInt32 constantIndex = add_constant(cs, &nullValue);
                        TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                                                   (TZrUInt16) resultSlot, (TZrInt32) constantIndex);
                        emit_instruction(cs, inst);

                        TZrInstruction returnInst =
                                create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16) resultSlot, 0);
                        emit_instruction(cs, returnInst);
                    }
                }
            } else {
                // 如果没有任何指令，添加隐式返回 null
                TZrUInt32 resultSlot = allocate_stack_slot(cs);
                SZrTypeValue nullValue;
                ZrCore_Value_ResetAsNull(&nullValue);
                TZrUInt32 constantIndex = add_constant(cs, &nullValue);
                TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16) resultSlot,
                                                           (TZrInt32) constantIndex);
                emit_instruction(cs, inst);

                TZrInstruction returnInst =
                        create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1, (TZrUInt16) resultSlot, 0);
                emit_instruction(cs, returnInst);
            }
        }
    }
    
    // 5. 将 prototype 信息序列化为二进制数据并存储到 function->prototypeData
    // 运行时创建逻辑将在内部模块导入 helper 中实现（在创建模块后）
    // 使用紧凑二进制格式存储，不再使用常量池
    
    compiler_register_inherited_types(cs);
    if (cs->typePrototypes.length > 0) {
        const TZrSize typeCount = cs->typePrototypes.length;
        // 计算所有 prototype 数据的总大小
        TZrSize totalPrototypeDataSize = 0;
        TZrSize serializablePrototypeCount = 0;
        TZrByte **prototypeDataArray = (TZrByte **)ZrCore_Memory_RawMalloc(cs->state->global, typeCount * sizeof(TZrByte *));
        TZrSize *prototypeDataSizes = (TZrSize *)ZrCore_Memory_RawMalloc(cs->state->global, typeCount * sizeof(TZrSize));
        
        if (prototypeDataArray == ZR_NULL || prototypeDataSizes == ZR_NULL) {
            if (prototypeDataArray != ZR_NULL) {
                ZrCore_Memory_RawFree(cs->state->global, prototypeDataArray, typeCount * sizeof(TZrByte *));
            }
            if (prototypeDataSizes != ZR_NULL) {
                ZrCore_Memory_RawFree(cs->state->global, prototypeDataSizes, typeCount * sizeof(TZrSize));
            }
        } else {
            // 序列化每个 prototype 信息
            for (TZrSize i = 0; i < typeCount; i++) {
                SZrTypePrototypeInfo *info = (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, i);
                if (!compiler_type_prototype_serializes_to_runtime(cs, info)) {
                    prototypeDataArray[i] = ZR_NULL;
                    prototypeDataSizes[i] = 0;
                    continue;
                }
                
                // 序列化prototype信息为二进制数据（不存储到常量池）
                TZrByte *prototypeData = ZR_NULL;
                TZrSize prototypeDataSize = 0;
                if (serialize_prototype_info_to_binary(cs, info, &prototypeData, &prototypeDataSize)) {
                    prototypeDataArray[i] = prototypeData;
                    prototypeDataSizes[i] = prototypeDataSize;
                    totalPrototypeDataSize += prototypeDataSize;
                    serializablePrototypeCount++;
                } else {
                    prototypeDataArray[i] = ZR_NULL;
                    prototypeDataSizes[i] = 0;
                }
            }
            
            // 将所有 prototype 数据合并到一个连续的缓冲区中
            if (totalPrototypeDataSize > 0) {
                // 在数据前添加一个头部：prototype 数量（TZrUInt32）
                TZrSize finalDataSize = sizeof(TZrUInt32) + totalPrototypeDataSize;
                TZrByte *finalPrototypeData = (TZrByte *)ZrCore_Memory_RawMalloc(cs->state->global, finalDataSize);
                if (finalPrototypeData != ZR_NULL) {
                    // 写入 prototype 数量
                    TZrUInt32 *prototypeCountPtr = (TZrUInt32 *)finalPrototypeData;
                    *prototypeCountPtr = (TZrUInt32)serializablePrototypeCount;
                    
                    // 复制每个 prototype 的数据
                    TZrByte *currentPos = finalPrototypeData + sizeof(TZrUInt32);
                    for (TZrSize i = 0; i < typeCount; i++) {
                        if (prototypeDataArray[i] != ZR_NULL && prototypeDataSizes[i] > 0) {
                            memcpy(currentPos, prototypeDataArray[i], prototypeDataSizes[i]);
                            currentPos += prototypeDataSizes[i];
                            // 释放单个 prototype 数据
                            ZrCore_Memory_RawFree(cs->state->global, prototypeDataArray[i], prototypeDataSizes[i]);
                        }
                    }
                    
                    // 存储到 function
                    cs->currentFunction->prototypeData = finalPrototypeData;
                    cs->currentFunction->prototypeDataLength = (TZrUInt32)finalDataSize;
                    cs->currentFunction->prototypeCount = (TZrUInt32)serializablePrototypeCount;
                }
            } else {
                cs->currentFunction->prototypeData = ZR_NULL;
                cs->currentFunction->prototypeDataLength = 0;
                cs->currentFunction->prototypeCount = 0;
            }
            
            // 释放临时数组
            ZrCore_Memory_RawFree(cs->state->global, prototypeDataArray, typeCount * sizeof(TZrByte *));
            ZrCore_Memory_RawFree(cs->state->global, prototypeDataSizes, typeCount * sizeof(TZrSize));
        }
    } else {
        cs->currentFunction->prototypeData = ZR_NULL;
        cs->currentFunction->prototypeDataLength = 0;
        cs->currentFunction->prototypeCount = 0;
    }
    
    if (!cs->hasError) {
        TZrBool preSemanticIrIsValid =
                ZrParser_Compiler_ValidatePreSemanticIr(cs);
        if (!preSemanticIrIsValid && !cs->hasError) {
            ZrParser_Compiler_Error(
                    cs,
                    "Pre-execution Semantic IR validation failed",
                    node->location);
        }
    }

    // 重置脚本级别标志
    cs->isScriptLevel = ZR_FALSE;
}

ZR_PARSER_API void compile_script(SZrCompilerState *cs, SZrAstNode *node) {
    compile_script_mode(cs, node, ZR_SCRIPT_NORMAL);
}

/**
 * @brief 将借用的 AST 编译成可交给 VM 使用的函数，并收束本轮临时编译状态。
 * @note 仅由阶段包装入口调用；AST、模块键与 submissionContext 须覆盖本次调用。
 *       成功结果在临时状态释放后仍有效；显式失败返回不交出本轮函数，AST 由调用方管理。
 * TODO: 模块摘要早于 call-binding 和 submission 发布完成；晚期失败是否须撤销摘要，
 *       应从 FinalizeCurrentSourceModule 与 compiler_finalize_call_bindings 核对重试契约。
 */
static SZrFunction *zr_parser_compiler_compile_mode_active(
        SZrState *state,
        SZrAstNode *ast,
        SZrString *currentModuleKey,
        EZrScriptCompileMode mode,
        const SZrParserSubmissionContext *submissionContext,
        SZrParserSubmissionResult *outSubmissionResult,
        EZrSourceRetention retention,
        SZrSourceCompileDiagnostic *diagnostic) {
    if (state == ZR_NULL || ast == ZR_NULL) {
        return ZR_NULL;
    }

    SZrCompilerState cs;
    ZrParser_CompilerState_Init(&cs, state);
    cs.suppressErrorOutput = mode == ZR_SCRIPT_IMPORT_METADATA;
    cs.emitTestManifest = mode == ZR_SCRIPT_TEST;
    cs.preserveSourceLiteralPool = retention != ZR_SOURCE_RETENTION_NONE;
    cs.currentAst = ast;
    cs.currentModuleKey = currentModuleKey;
    cs.submissionContext = submissionContext;
    if (!compiler_submission_seed_context(&cs, submissionContext)) {
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("compiler compile core init ast=%p", (void *)ast);

    if (!ZrParser_CompileTime_PrepareBuildFactsInCompilerState(&cs, ast)) {
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }

    if (!compiler_check_strict_parameters(&cs, ast) || !compiler_validate_ref_struct_rules(&cs, ast)) {
        zr_parser_compile_trace("compiler validate ref struct rules failed ast=%p", (void *)ast);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    if (!compiler_validate_reference_escapes(&cs, ast)) {
        zr_parser_compile_trace("compiler validate reference escapes failed ast=%p", (void *)ast);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    if (!compiler_validate_task_effects(&cs, ast)) {
        zr_parser_compile_trace("compiler validate task effects failed ast=%p", (void *)ast);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("compiler validate task effects ok ast=%p", (void *)ast);

    // 创建新函数
    cs.currentFunction = compiler_new_function(&cs);
    if (cs.currentFunction == ZR_NULL) {
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    cs.submissionEntryFunction = submissionContext != ZR_NULL ? cs.currentFunction : ZR_NULL;
    zr_parser_compile_trace("compiler current function=%p", (void *)cs.currentFunction);

    // 编译脚本
    zr_parser_compile_trace("compile_script start ast=%p", (void *)ast);
    compile_script_mode(&cs, ast, mode);
    zr_parser_compile_trace("compile_script done ast=%p hasError=%d", (void *)ast, (int)cs.hasError);

    if (!cs.hasError && !compiler_test_finalize_manifest(&cs)) {
        cs.hasError = ZR_TRUE;
    }

    if (cs.hasError) {
        // 错误信息已在 ZrParser_Compiler_Error 中输出（包含行列号）
        if (mode != ZR_SCRIPT_IMPORT_METADATA) { compiler_log_failure_summary(&cs); }
        if (cs.currentFunction != ZR_NULL) {
            ZrCore_Function_Free(state, cs.currentFunction);
        }
        if (cs.topLevelFunction != ZR_NULL) {
            ZrCore_Function_Free(state, cs.topLevelFunction);
        }
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }

    // 如果有顶层函数声明，返回它；否则返回脚本函数
    SZrFunction *func = (cs.topLevelFunction != ZR_NULL) ? cs.topLevelFunction : cs.currentFunction;
    zr_parser_compile_trace("optimize instructions func=%p", (void *)func);
    optimize_instructions(&cs);
    if (!compiler_assemble_final_function(&cs,
                                          func,
                                          ast,
                                          func == cs.currentFunction,
                                          cs.topLevelFunction != ZR_NULL)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("assemble final function ok func=%p", (void *)func);

    if (func == cs.currentFunction && cs.closureVars.length > 0u) {
        TZrUInt32 typedClosureBindingCount = 0u;

        if (!compiler_build_typed_closure_bindings(
                    &cs,
                    &func->typedClosureBindings,
                    &typedClosureBindingCount)) {
            ZrCore_Function_Free(state, func);
            ZrParser_CompilerState_Free(&cs);
            return ZR_NULL;
        }
        func->typedClosureBindingLength = typedClosureBindingCount;
    }

    if (!compiler_build_function_semir_metadata(state, func)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("build semir metadata ok func=%p", (void *)func);

    if (!compiler_quicken_execbc_function(state, func) ||
        !compiler_instruction_graph_verified(func)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("quicken execbc ok func=%p", (void *)func);

    if (!ZrParser_ModuleInitAnalysis_FinalizeCurrentSourceModule(&cs, ZR_NULL, func)) {
        zr_parser_compile_trace("finalize current source module failed func=%p", (void *)func);
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    zr_parser_compile_trace("finalize current source module ok func=%p", (void *)func);

    if (!compiler_finalize_call_bindings(&cs, func)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }

    if (retention != ZR_SOURCE_RETENTION_NONE &&
        !compiler_retain_source_scalar_metadata(&cs, func, retention, diagnostic)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }

    if (!compiler_submission_publish_result(&cs, outSubmissionResult)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }

    if (!ZrCore_Function_AcquireHostRoot(state, func)) {
        ZrCore_Function_Free(state, func);
        ZrParser_CompilerState_Free(&cs);
        return ZR_NULL;
    }
    ZrParser_CompilerState_Free(&cs);
    return func;
}

/**
 * @brief 为本次 AST 编译选择 Runtime 或 Test 提供者阶段。
 * @note 阶段保存在传入的 state 中；active 正常返回时，包括返回空指针时，
 *       恢复进入时查询到的阶段。同一 state 的阶段切换须由调用方串行协调。
 * TODO: 非局部异常的阶段恢复责任仍需确认；对象分配可进入 Exception_Throw，
 *       下一步核查 ZrCore_Exception_TryRun 及宿主受保护编译调用的恢复范围。
 */
static SZrFunction *zr_parser_compiler_compile_mode(
        SZrState *state,
        SZrAstNode *ast,
        SZrString *currentModuleKey,
        EZrScriptCompileMode mode,
        const SZrParserSubmissionContext *submissionContext,
        SZrParserSubmissionResult *outSubmissionResult,
        EZrSourceRetention retention,
        SZrSourceCompileDiagnostic *diagnostic) {
    EZrLibrary_ProviderPhase previousPhase;
    SZrFunction *result;

    if (state == ZR_NULL || ast == ZR_NULL) {
        return ZR_NULL;
    }

    import_reuse_begin_compile(state, mode != ZR_SCRIPT_IMPORT_METADATA);
    previousPhase = ZrLibrary_State_GetProviderPhase(state);
    ZrLibrary_State_SetProviderPhase(
            state,
            mode == ZR_SCRIPT_TEST
                    ? ZR_LIBRARY_PROVIDER_PHASE_TEST
                    : ZR_LIBRARY_PROVIDER_PHASE_RUNTIME);
    result = zr_parser_compiler_compile_mode_active(
            state,
            ast,
            currentModuleKey,
            mode,
            submissionContext,
            outSubmissionResult,
            retention,
            diagnostic);
    ZrLibrary_State_SetProviderPhase(state, previousPhase);
    if (result == ZR_NULL) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_COMPILE,
                                         ZR_SOURCE_RESULT_COMPILE_FAILED);
    }
    return result;
}

ZR_PARSER_API SZrFunction *ZrParser_Compiler_CompileWithCurrentModuleKey(
        SZrState *state,
        SZrAstNode *ast,
        SZrString *currentModuleKey) {
    return zr_parser_compiler_compile_mode(
            state, ast, currentModuleKey, ZR_SCRIPT_NORMAL, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

SZrFunction *ZrParser_Compiler_Compile(SZrState *state, SZrAstNode *ast) {
    return ZrParser_Compiler_CompileWithCurrentModuleKey(state, ast, ZR_NULL);
}

SZrFunction *ZrParser_Compiler_CompileTest(SZrState *state, SZrAstNode *ast) {
    return zr_parser_compiler_compile_mode(
            state, ast, ZR_NULL, ZR_SCRIPT_TEST, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

ZR_PARSER_API void ZrParser_Compiler_CompileStructDeclaration(SZrCompilerState *cs, SZrAstNode *node) {
    compile_struct_declaration(cs, node);
}

ZR_PARSER_API void ZrParser_Compiler_CompileClassDeclaration(SZrCompilerState *cs, SZrAstNode *node) {
    compile_class_declaration(cs, node);
}

ZR_PARSER_API void ZrParser_Compiler_CompileInterfaceDeclaration(SZrCompilerState *cs, SZrAstNode *node) {
    compile_interface_declaration(cs, node);
}

// 编译源代码为函数（封装了从解析到编译的全流程）
static struct SZrFunction *zr_parser_source_compile_mode(
        struct SZrState *state,
        const TZrChar *source,
        TZrSize sourceLength,
        struct SZrString *sourceName,
        EZrScriptCompileMode mode,
        SZrParserSourceComptimeCache *comptimeCache,
        const SZrParserSubmissionContext *submissionContext,
        SZrParserSubmissionResult *outSubmissionResult,
        EZrSourceRetention retention,
        SZrSourceCompileDiagnostic *diagnostic) {
    TZrChar importError[ZR_PARSER_ERROR_BUFFER_LENGTH];
    SZrFileRange importErrorLocation;
    SZrString *currentModuleKey = ZR_NULL;
    SZrParserState parserState;
    SZrSourceCompileErrorCapture errorCapture = {ZR_FALSE, diagnostic};
    SZrAstNode *ast;
    SZrFunction *func;

    if (diagnostic != ZR_NULL) memset(diagnostic, 0, sizeof(*diagnostic));
    if ((retention != ZR_SOURCE_RETENTION_NONE &&
         retention != ZR_SOURCE_RETENTION_REQUIRE_SCALAR_AOT &&
         retention != ZR_SOURCE_RETENTION_REQUIRE_SCALAR_EXECIR) ||
        (retention != ZR_SOURCE_RETENTION_NONE &&
         (submissionContext != ZR_NULL || outSubmissionResult != ZR_NULL))) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_OPTIONS,
                                         ZR_SOURCE_RESULT_INVALID_ARGUMENT);
        return ZR_NULL;
    }
    if (comptimeCache != ZR_NULL) {
        comptimeCache->outputSnapshot = ZR_NULL;
        comptimeCache->outputSnapshotSize = 0U;
        comptimeCache->inputSnapshotAccepted = ZR_FALSE;
        comptimeCache->hitCount = 0U;
        comptimeCache->missCount = 0U;
    }
    if (state == ZR_NULL || source == ZR_NULL || sourceLength == 0U) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_OPTIONS,
                                         ZR_SOURCE_RESULT_INVALID_ARGUMENT);
        return ZR_NULL;
    }
    zr_parser_compile_trace("source compile start name='%s' len=%llu",
                            sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>",
                            (unsigned long long)sourceLength);

    ZrParser_State_Init(&parserState, state, source, sourceLength, sourceName);
    parserState.suppressErrorOutput = mode == ZR_SCRIPT_IMPORT_METADATA;
    parserState.errorCallback = zr_parser_source_compile_capture_error;
    parserState.errorUserData = &errorCapture;
    ast = ZrParser_ParseWithState(&parserState);
    if (parserState.hasError || errorCapture.hadError) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_PARSE,
                                         ZR_SOURCE_RESULT_PARSE_FAILED);
        if (ast != ZR_NULL) {
            ZrParser_Ast_Free(state, ast);
        }
        ZrParser_State_Free(&parserState);
        zr_parser_compile_trace("parse reported error name='%s'",
                                sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>");
        return ZR_NULL;
    }
    ZrParser_State_Free(&parserState);
    if (ast == ZR_NULL) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_PARSE,
                                         ZR_SOURCE_RESULT_PARSE_FAILED);
        zr_parser_compile_trace("parse failed name='%s'",
                                sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>");
        return ZR_NULL;
    }
    zr_parser_compile_trace("parse ok name='%s' ast=%p",
                            sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>",
                            (void *)ast);

    if (!ZrParser_CompileTime_PrepareBuildFactsWithCache(
                state,
                ast,
                comptimeCache,
                source,
                sourceLength)) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_COMPILE,
                                         ZR_SOURCE_RESULT_COMPILE_FAILED);
        ZrParser_ModuleInitAnalysis_ClearAstIdentity(state->global, ast);
        ZrParser_Ast_Free(state, ast);
        return ZR_NULL;
    }

    if (!ZrParser_ProjectImports_CanonicalizeAst(state,
                                                 ast,
                                                 sourceName,
                                                 &currentModuleKey,
                                                 importError,
                                                 sizeof(importError),
                                                 &importErrorLocation)) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_COMPILE,
                                         ZR_SOURCE_RESULT_COMPILE_FAILED);
        if (mode != ZR_SCRIPT_IMPORT_METADATA) {
            ZrCore_Log_Diagnosticf(state, ZR_LOG_LEVEL_ERROR, ZR_OUTPUT_CHANNEL_STDERR, "%s\n",
                                   importError[0] != '\0' ? importError : "failed to canonicalize project imports");
        }
        zr_parser_source_compile_discard_cache(state, comptimeCache);
        ZrParser_Ast_Free(state, ast);
        return ZR_NULL;
    }

    if (state->global->scriptPreludeEnabled && !submissionContext && mode != ZR_SCRIPT_TEST &&
        !compiler_script_entry_prepare(state,ast,sourceName,currentModuleKey)) {
        zr_parser_source_report_failure(diagnostic,ZR_SOURCE_STAGE_COMPILE,ZR_SOURCE_RESULT_COMPILE_FAILED);
        zr_parser_source_compile_discard_cache(state,comptimeCache);
        ZrParser_Ast_Free(state,ast);return ZR_NULL;
    }
    if (!ZrParser_ModuleInitAnalysis_PrepareCurrentSourceModule(state, currentModuleKey, ast)) {
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_COMPILE,
                                         ZR_SOURCE_RESULT_COMPILE_FAILED);
        zr_parser_compile_trace("prepare current source module failed name='%s'",
                                sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>");
        zr_parser_source_compile_discard_cache(state, comptimeCache);
        ZrParser_ModuleInitAnalysis_ClearAstIdentity(state->global, ast);
        ZrParser_Ast_Free(state, ast);
        return ZR_NULL;
    }
    zr_parser_compile_trace("prepare current source module ok name='%s'",
                            sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>");
    
    // 编译AST为函数
    func = zr_parser_compiler_compile_mode(
            state,
            ast,
            currentModuleKey,
            mode,
            submissionContext,
            outSubmissionResult,
            retention,
            diagnostic);
    zr_parser_compile_trace("compiler compile finished name='%s' func=%p",
                            sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>",
                            (void *)func);
    
    // 释放AST
    ZrParser_ModuleInitAnalysis_ClearAstIdentity(state->global, ast);
    ZrParser_Ast_Free(state, ast);
    zr_parser_compile_trace("source compile cleanup name='%s'",
                            sourceName != ZR_NULL ? ZrCore_String_GetNativeString(sourceName) : "<null>");

    if (func == ZR_NULL) {
        zr_parser_source_compile_discard_cache(state, comptimeCache);
        zr_parser_source_report_failure(diagnostic, ZR_SOURCE_STAGE_COMPILE,
                                         ZR_SOURCE_RESULT_COMPILE_FAILED);
    } else if (diagnostic != ZR_NULL) {
        memset(diagnostic, 0, sizeof(*diagnostic));
    }
    
    return func;
}

struct SZrFunction *ZrParser_Source_Compile(
        struct SZrState *state,
        const TZrChar *source,
        TZrSize sourceLength,
        struct SZrString *sourceName) {
    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_NORMAL, ZR_NULL, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

struct SZrFunction *ZrParser_Source_CompileImportMetadata(
        struct SZrState *state, const TZrChar *source, TZrSize sourceLength, struct SZrString *sourceName) {
    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_IMPORT_METADATA, ZR_NULL, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

struct SZrFunction *ZrParser_Source_CompileWithOptions(
        struct SZrState *state, const TZrChar *source, TZrSize sourceLength,
        struct SZrString *sourceName, const SZrSourceCompileOptions *options,
        SZrSourceCompileDiagnostic *diagnostic) {
    EZrSourceRetention retention = options != ZR_NULL
            ? options->retention : ZR_SOURCE_RETENTION_NONE;
    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_NORMAL, ZR_NULL, ZR_NULL, ZR_NULL,
            retention, diagnostic);
}

struct SZrFunction *ZrParser_StrictNoGc_CompileScalarIr(
        SZrState *state, const TZrChar *source, TZrSize sourceLength, SZrString *sourceName) {
    SZrSourceCompileDiagnostic diagnostic;
    SZrFunction *function = zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_NORMAL, ZR_NULL, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_REQUIRE_SCALAR_EXECIR, &diagnostic);
    if (!function) {
        zr_parser_compile_trace("StrictNoGC scalar retention refused: stage=%u result=%u execIr=%u source=%u expected=%llu actual=%llu",
                                (unsigned)diagnostic.stage, (unsigned)diagnostic.result, (unsigned)diagnostic.execIr.code,
                                (unsigned)diagnostic.execIr.sourceId,
                                (unsigned long long)diagnostic.execIr.expectedHash,
                                (unsigned long long)diagnostic.execIr.actualHash);
    }
    return function;
}

struct SZrFunction *ZrParser_Source_CompileWithComptimeCache(
        struct SZrState *state,
        const TZrChar *source,
        TZrSize sourceLength,
        struct SZrString *sourceName,
        SZrParserSourceComptimeCache *cache) {
    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_NORMAL, cache, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

struct SZrFunction *ZrParser_Source_CompileTest(
        struct SZrState *state,
        const TZrChar *source,
        TZrSize sourceLength,
        struct SZrString *sourceName) {
    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_TEST, ZR_NULL, ZR_NULL, ZR_NULL,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

struct SZrFunction *ZrParser_Source_CompileSubmission(
        struct SZrState *state,
        const TZrChar *source,
        TZrSize sourceLength,
        struct SZrString *sourceName,
        const SZrParserSubmissionContext *context,
    SZrParserSubmissionResult *outResult) {
    if (outResult != ZR_NULL) {
        ZrCore_Memory_RawSet(outResult, 0, sizeof(*outResult));
    }

    return zr_parser_source_compile_mode(
            state, source, sourceLength, sourceName, ZR_SCRIPT_NORMAL, ZR_NULL, context, outResult,
            ZR_SOURCE_RETENTION_NONE, ZR_NULL);
}

TZrBool ZrParser_CompilerState_SeedSubmissionContext(
        SZrCompilerState *cs,
        const SZrParserSubmissionContext *context) {
    if (cs == ZR_NULL || context == ZR_NULL) {
        return ZR_FALSE;
    }

    cs->submissionContext = context;
    return compiler_submission_seed_context(cs, context);
}

TZrBool ZrParser_IsDefaultSourceCompiler(const struct SZrGlobalState *global) {
    return global != ZR_NULL && global->compileSource == ZrParser_Source_Compile;
}

// 注册 compileSource 函数到 globalState
void ZrParser_ToGlobalState_Register(struct SZrState *state) {
    if (state == ZR_NULL || state->global == ZR_NULL) {
        return;
    }
    
    // 使用 API 设置 compileSource 函数指针，避免直接访问内部结构
    ZrCore_GlobalState_SetCompileSource(state->global, ZrParser_Source_Compile);
}

static void zr_parser_source_compile_capture_error(TZrPtr userData,
                                                   const SZrFileRange *location,
                                                   const TZrChar *message,
                                                   EZrToken token) {
    SZrSourceCompileErrorCapture *capture = (SZrSourceCompileErrorCapture *)userData;

    ZR_UNUSED_PARAMETER(message);
    ZR_UNUSED_PARAMETER(token);

    if (capture != ZR_NULL) {
        SZrSourceCompileDiagnostic *diagnostic = capture->diagnostic;
        capture->hadError = ZR_TRUE;
        if (diagnostic != ZR_NULL && !diagnostic->hasRange && location != ZR_NULL) {
            diagnostic->hasRange = ZR_TRUE;
            diagnostic->startOffset = location->start.offset;
            diagnostic->endOffset = location->end.offset;
            diagnostic->startLine = location->start.line;
            diagnostic->startColumn = location->start.column;
            diagnostic->endLine = location->end.line;
            diagnostic->endColumn = location->end.column;
        }
    }
}

static TZrBool zr_parser_compile_trace_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        const TZrChar *flag = getenv("ZR_VM_TRACE_PROJECT_STARTUP");
        enabled = (flag != ZR_NULL && flag[0] != '\0') ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static void zr_parser_compile_trace(const TZrChar *format, ...) {
    va_list arguments;

    if (!zr_parser_compile_trace_enabled() || format == ZR_NULL) {
        return;
    }

    va_start(arguments, format);
    fprintf(stderr, "[zr-parser-compile] ");
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(arguments);
}
