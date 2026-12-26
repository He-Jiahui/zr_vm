/* 将原生描述符映射为编译器可持久化的调用身份，并在运行时链接回当前 provider。 */

#include "native_binding_internal.h"
#include "zr_vm_library/native_binding_call_binding.h"

#include "zr_vm_core/hash.h"
#include "zr_vm_core/metadata_token.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_common/zr_ast_constants.h"

#include <string.h>

#ifndef ZR_MEMBER_PARAMETER_COUNT_UNKNOWN
/* 与 parser 的未知形参数哨兵一致，保留变长描述符的身份语义。 */
#define ZR_MEMBER_PARAMETER_COUNT_UNKNOWN ((TZrUInt32)-1)
#endif

/* 签名域与模块契约 hash 域隔离，避免不同用途的相同字节串被误认为同一身份。 */
static const TZrByte CZrNativeCallBindingSignaturePrefix[] = {
        'z', 'r', '.', 'm', 'd', '.', 'n', 'a', 't', 'i', 'v', 'e',
        '.', 's', 'i', 'g', '.', 'v', '1', '\0'
};

/* 描述符允许可选文本为空；签名编码将空指针按空串处理。 */
static TZrSize native_cb_string_length(const TZrChar *value) {
    return value != ZR_NULL ? strlen(value) : 0u;
}

/* 为完整签名预留空间时拒绝尺寸溢出，失败最终表现为不可链接的零 hash。 */
static TZrBool native_cb_size_add(TZrSize *size, TZrSize increment) {
    if (size == ZR_NULL || increment > ZR_MAX_SIZE - *size) {
        return ZR_FALSE;
    }
    *size += increment;
    return ZR_TRUE;
}

/* 与 parser 的长度前缀字符串编码保持同一输入边界。 */
static TZrBool native_cb_size_string(TZrSize *size, const TZrChar *value) {
    TZrSize length = native_cb_string_length(value);
    if (length > (TZrSize)UINT32_MAX ||
        !native_cb_size_add(size, sizeof(TZrUInt32)) ||
        !native_cb_size_add(size, length)) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* 签名格式采用固定小端字节序，不能随宿主 ABI 改变。 */
static void native_cb_write_u32(TZrByte *buffer, TZrSize *offset, TZrUInt32 value) {
    buffer[(*offset)++] = (TZrByte)(value & 0xffu);
    buffer[(*offset)++] = (TZrByte)((value >> 8u) & 0xffu);
    buffer[(*offset)++] = (TZrByte)((value >> 16u) & 0xffu);
    buffer[(*offset)++] = (TZrByte)((value >> 24u) & 0xffu);
}

/* 与 native_module_info_member_signature_hash 的字符串字段顺序保持一致。 */
static void native_cb_write_string(TZrByte *buffer, TZrSize *offset, const TZrChar *value) {
    TZrSize length = native_cb_string_length(value);
    native_cb_write_u32(buffer, offset, (TZrUInt32)length);
    if (length != 0u) {
        memcpy(buffer + *offset, value, length);
        *offset += length;
    }
}

/* 为 registry 与 parser 构造同一 member signature；参数名属于模块契约而非此签名。 */
static TZrUInt64 native_cb_signature_hash(const TZrChar *ownerName,
                                          const TZrChar *memberName,
                                          const TZrChar *returnTypeName,
                                          TZrUInt32 memberType,
                                          TZrUInt32 parameterCount,
                                          TZrUInt32 minArgumentCount,
                                          const ZrLibParameterDescriptor *parameters,
                                          TZrSize parameterLength) {
    TZrSize size = 0u;
    TZrSize offset = 0u;
    TZrByte *buffer;
    TZrUInt64 hash;

    if (memberName == ZR_NULL) {
        return 0u;
    }
    if (!native_cb_size_add(&size, 2u * sizeof(TZrUInt32)) ||
        !native_cb_size_string(&size, ownerName) ||
        !native_cb_size_string(&size, memberName) ||
        !native_cb_size_string(&size, returnTypeName) ||
        /* The native signature writer always includes the arity fields,
         * including the unknown-arity sentinel, before parameter types. */
        !native_cb_size_add(&size, 3u * sizeof(TZrUInt32))) {
        return 0u;
    }
    if (parameterLength != 0u && parameters == ZR_NULL) {
        return 0u;
    }
    for (TZrSize index = 0u; index < parameterLength; ++index) {
        if (!native_cb_size_string(&size, parameters[index].typeName)) {
            return 0u;
        }
    }
    buffer = (TZrByte *)malloc(size);
    if (buffer == ZR_NULL) {
        return 0u;
    }
    native_cb_write_u32(buffer, &offset, (TZrUInt32)ZR_METADATA_SIGNATURE_NODE_METHOD_SIG);
    native_cb_write_u32(buffer, &offset, memberType);
    native_cb_write_string(buffer, &offset, ownerName);
    native_cb_write_string(buffer, &offset, memberName);
    native_cb_write_string(buffer, &offset, returnTypeName);
    native_cb_write_u32(buffer, &offset, parameterCount);
    native_cb_write_u32(buffer, &offset, minArgumentCount);
    native_cb_write_u32(buffer, &offset, (TZrUInt32)parameterLength);
    for (TZrSize index = 0u; index < parameterLength; ++index) {
        native_cb_write_string(buffer, &offset,
                                parameters != ZR_NULL ? parameters[index].typeName : ZR_NULL);
    }
    hash = ZrCore_Hash_CreateStable64WithPrefix(CZrNativeCallBindingSignaturePrefix,
                                                sizeof(CZrNativeCallBindingSignaturePrefix),
                                                buffer, offset);
    free(buffer);
    return hash;
}

/* 缺少参数描述时，只有固定 arity 才能给 method 签名一个确定形参数。 */
static TZrUInt32 native_cb_method_parameter_count(const ZrLibMethodDescriptor *descriptor) {
    if (descriptor == ZR_NULL) {
        return ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    }
    if (descriptor->parameters != ZR_NULL ||
        (descriptor->minArgumentCount == 0u && descriptor->maxArgumentCount == 0u)) {
        return (TZrUInt32)descriptor->parameterCount;
    }
    return descriptor->minArgumentCount == descriptor->maxArgumentCount
                   ? descriptor->minArgumentCount
                   : ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
}

/* 模块函数也遵循 parser 的未知 arity 哨兵，避免范围形参伪装为固定数量。 */
static TZrUInt32 native_cb_function_parameter_count(const ZrLibFunctionDescriptor *descriptor) {
    if (descriptor == ZR_NULL) {
        return ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    }
    if (descriptor->parameters != ZR_NULL ||
        (descriptor->minArgumentCount == 0u && descriptor->maxArgumentCount == 0u)) {
        return (TZrUInt32)descriptor->parameterCount;
    }
    return descriptor->minArgumentCount == descriptor->maxArgumentCount
                   ? descriptor->minArgumentCount
                   : ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
}

/* meta method 的身份使用同一形参数规则，供构造器和运算符调用契约复用。 */
static TZrUInt32 native_cb_meta_parameter_count(const ZrLibMetaMethodDescriptor *descriptor) {
    if (descriptor == ZR_NULL) return ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
    if (descriptor->parameters != ZR_NULL ||
        (descriptor->minArgumentCount == 0u && descriptor->maxArgumentCount == 0u))
        return (TZrUInt32)descriptor->parameterCount;
    return descriptor->minArgumentCount == descriptor->maxArgumentCount
                   ? descriptor->minArgumentCount : ZR_MEMBER_PARAMETER_COUNT_UNKNOWN;
}

/* RID 是持久化 token 的有限空间；超界时整个描述符身份不可发布。 */
static TZrBool native_cb_advance_rid(TZrUInt32 *rid, TZrSize count) {
    if (count > (TZrSize)ZR_METADATA_TOKEN_RID_MASK ||
        *rid > ZR_METADATA_TOKEN_RID_MASK - count) return ZR_FALSE;
    *rid += (TZrUInt32)count;
    return ZR_TRUE;
}

/* 重放 parser 的成员顺序以分配稳定 token；descriptor 必须指向 module 内的原始元素。 */
static void native_cb_assign_identity(const ZrLibModuleDescriptor *module,
                                      const ZrLibTypeDescriptor *type,
                                      EZrLibResolvedBindingKind kind,
                                      const void *descriptor,
                                      TZrMetadataToken *metadataToken,
                                      TZrMetadataToken *signatureToken,
                                      TZrUInt64 *signatureHash) {
    TZrUInt32 memberRid = 1u;
    TZrUInt32 signatureRid = 1u;
    if (module == ZR_NULL || descriptor == ZR_NULL || metadataToken == ZR_NULL ||
        signatureToken == ZR_NULL || signatureHash == ZR_NULL) {
        return;
    }
    *metadataToken = 0u;
    *signatureToken = 0u;
    *signatureHash = 0u;
    if ((module->functionCount != 0u && module->functions == ZR_NULL) ||
        (module->typeCount != 0u && module->types == ZR_NULL) ||
        module->functionCount > ZR_METADATA_TOKEN_RID_MASK ||
        module->typeCount > ZR_METADATA_TOKEN_RID_MASK) return;

    /* Module-level functions precede constants, links and type members. */
    for (TZrSize index = 0u; index < module->functionCount; ++index) {
        const ZrLibFunctionDescriptor *candidate = &module->functions[index];
        if (candidate->name == ZR_NULL) continue;
        if (kind == ZR_LIB_RESOLVED_BINDING_FUNCTION && candidate == descriptor) {
            TZrUInt32 parameterCount = native_cb_function_parameter_count(candidate);
            *metadataToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_MEMBER_DEF, memberRid);
            *signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE, signatureRid);
            *signatureHash = native_cb_signature_hash(module->moduleName,
                                                      candidate->name,
                                                      candidate->returnTypeName,
                                                      ZR_AST_CONSTANT_CLASS_METHOD,
                                                      parameterCount,
                                                      candidate->minArgumentCount,
                                                      candidate->parameters,
                                                      candidate->parameters != ZR_NULL ? candidate->parameterCount : 0u);
            return;
        }
        if (!native_cb_advance_rid(&memberRid, 1u) ||
            !native_cb_advance_rid(&signatureRid, 1u)) return;
    }
    if ((module->constantCount != 0u && module->constants == ZR_NULL) ||
        (module->moduleLinkCount != 0u && module->moduleLinks == ZR_NULL) ||
        module->constantCount > ZR_METADATA_TOKEN_RID_MASK ||
        module->moduleLinkCount > ZR_METADATA_TOKEN_RID_MASK) return;
    for (TZrSize index = 0u; index < module->constantCount; ++index) {
        if (module->constants[index].name != ZR_NULL &&
            (!native_cb_advance_rid(&memberRid, 1u) ||
             !native_cb_advance_rid(&signatureRid, 1u))) return;
    }
    for (TZrSize index = 0u; index < module->moduleLinkCount; ++index) {
        if (module->moduleLinks[index].name != ZR_NULL && module->moduleLinks[index].moduleName != ZR_NULL &&
            (!native_cb_advance_rid(&memberRid, 1u) ||
             !native_cb_advance_rid(&signatureRid, 1u))) return;
    }

    for (TZrSize typeIndex = 0u; typeIndex < module->typeCount; ++typeIndex) {
        const ZrLibTypeDescriptor *typeDescriptor = &module->types[typeIndex];
        if (typeDescriptor->name == ZR_NULL) continue;
        if ((typeDescriptor->methodCount != 0u && typeDescriptor->methods == ZR_NULL) ||
            typeDescriptor->methodCount > ZR_METADATA_TOKEN_RID_MASK) return;
        TZrUInt32 memberType = typeDescriptor->prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT
                                        ? ZR_AST_CONSTANT_STRUCT_METHOD
                                        : ZR_AST_CONSTANT_CLASS_METHOD;
        if (!native_cb_advance_rid(&memberRid, 1u) ||
            !native_cb_advance_rid(&signatureRid, 1u)) return;
        for (TZrSize methodIndex = 0u; methodIndex < typeDescriptor->methodCount; ++methodIndex) {
            const ZrLibMethodDescriptor *candidate = &typeDescriptor->methods[methodIndex];
            if (candidate->name == ZR_NULL) continue;
            if (kind == ZR_LIB_RESOLVED_BINDING_METHOD && candidate == descriptor && type == typeDescriptor) {
                TZrUInt32 parameterCount = native_cb_method_parameter_count(candidate);
                *metadataToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_MEMBER_DEF, memberRid);
                *signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE, signatureRid);
                *signatureHash = native_cb_signature_hash(typeDescriptor->name,
                                                          candidate->name,
                                                          candidate->returnTypeName,
                                                          memberType,
                                                          parameterCount,
                                                          candidate->minArgumentCount,
                                                          candidate->parameters,
                                                          candidate->parameters != ZR_NULL ? candidate->parameterCount : 0u);
                return;
            }
            if (!native_cb_advance_rid(&memberRid, 1u) ||
                !native_cb_advance_rid(&signatureRid, 1u)) return;
        }
    }

    /* Preserve existing module/function/method RIDs; meta identities append
     * after the complete imported member sequence. */
    for (TZrSize typeIndex = 0u; typeIndex < module->typeCount; ++typeIndex) {
        const ZrLibTypeDescriptor *typeDescriptor = &module->types[typeIndex];
        if (typeDescriptor->name == ZR_NULL) continue;
        if ((typeDescriptor->metaMethodCount != 0u && typeDescriptor->metaMethods == ZR_NULL) ||
            typeDescriptor->metaMethodCount > ZR_METADATA_TOKEN_RID_MASK) return;
        for (TZrSize metaIndex = 0u; metaIndex < typeDescriptor->metaMethodCount; ++metaIndex) {
            const ZrLibMetaMethodDescriptor *candidate = &typeDescriptor->metaMethods[metaIndex];
            const TZrChar *name;
            if (candidate->metaType >= ZR_META_ENUM_MAX) continue;
            name = candidate->metaType == ZR_META_CONSTRUCTOR ? "__constructor" : CZrMetaName[candidate->metaType];
            if (name == ZR_NULL) continue;
            if (kind == ZR_LIB_RESOLVED_BINDING_META_METHOD && candidate == descriptor && type == typeDescriptor) {
                *metadataToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_MEMBER_DEF, memberRid);
                *signatureToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_SIGNATURE, signatureRid);
                *signatureHash = native_cb_signature_hash(typeDescriptor->name, name,
                        candidate->returnTypeName,
                        typeDescriptor->prototypeType == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT
                                ? ZR_AST_CONSTANT_STRUCT_META_FUNCTION : ZR_AST_CONSTANT_CLASS_META_FUNCTION,
                        native_cb_meta_parameter_count(candidate), candidate->minArgumentCount,
                        candidate->parameters, candidate->parameters != ZR_NULL ? candidate->parameterCount : 0u);
                return;
            }
            if (!native_cb_advance_rid(&memberRid, 1u) ||
                !native_cb_advance_rid(&signatureRid, 1u)) return;
        }
    }
}

static TZrUInt64 native_cb_module_hash(SZrNativeContractHashCache *cache, const ZrLibModuleDescriptor *module) {
    if (cache == ZR_NULL) return ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(module);
    if (cache->module != module) {
        cache->moduleHash = ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(module);
        cache->module = module;
    }
    return cache->moduleHash;
}

static TZrUInt64 native_cb_type_hash(SZrNativeContractHashCache *cache, const ZrLibTypeDescriptor *type) {
    if (cache == ZR_NULL) return native_registry_call_binding_type_hash(type);
    if (cache->type != type) {
        cache->typeHash = native_registry_call_binding_type_hash(type);
        cache->type = type;
    }
    return cache->typeHash;
}

/* closure 注册时缓存标量身份，后续解析无需依赖导出名。 */
TZrBool native_registry_assign_call_binding_identity(const ZrLibModuleDescriptor *moduleDescriptor,
        const ZrLibTypeDescriptor *typeDescriptor,
        EZrLibResolvedBindingKind bindingKind,
        const void *descriptor,
        SZrNativeContractHashCache *cache,
        ZrLibBindingEntry *entry) {
    if (entry == ZR_NULL) return ZR_FALSE;
    entry->metadataToken = 0u;
    entry->signatureToken = 0u;
    entry->signatureHash = 0u;
    entry->moduleSignatureHash = native_cb_module_hash(cache, moduleDescriptor);
    native_cb_assign_identity(moduleDescriptor, typeDescriptor, bindingKind, descriptor,
                              &entry->metadataToken, &entry->signatureToken, &entry->signatureHash);
    /* BUG: native_binding_make_callable_value 忽略此 false；签名分配失败时仍发布零身份 closure，
     * 使直接调用可用而编译后 call binding 无法链接。 */
    return entry->metadataToken != 0u && entry->signatureToken != 0u &&
           entry->signatureHash != 0u && entry->moduleSignatureHash != 0u;
}

/* 供 parser 和公开 API 从描述符生成可落盘契约；type 必须是 module 内的所属类型。 */
TZrBool ZrLibrary_NativeCallBinding_GetDescriptorContract(
        const ZrLibModuleDescriptor *module,
        const ZrLibTypeDescriptor *type,
        EZrNativeCallBindingDescriptorKind kind,
        const void *descriptor,
        SZrCallBindingContract *outContract) {
    return ZrLibrary_NativeCallBinding_GetDescriptorContractCached(module, type, kind, descriptor, ZR_NULL,
                                                                   outContract);
}

TZrBool ZrLibrary_NativeCallBinding_GetDescriptorContractCached(
        const ZrLibModuleDescriptor *module,
        const ZrLibTypeDescriptor *type,
        EZrNativeCallBindingDescriptorKind kind,
        const void *descriptor,
        SZrNativeContractHashCache *cache,
        SZrCallBindingContract *outContract) {
    EZrLibResolvedBindingKind resolvedKind;
    TZrMetadataToken metadataToken = 0u;
    TZrMetadataToken signatureToken = 0u;
    TZrUInt64 signatureHash = 0u;
    TZrUInt64 moduleHash;

    if (outContract != ZR_NULL) {
        memset(outContract, 0, sizeof(*outContract));
    }
    if (module == ZR_NULL || descriptor == ZR_NULL || outContract == ZR_NULL ||
        module->moduleName == ZR_NULL) {
        return ZR_FALSE;
    }
    switch (kind) {
        case ZR_NATIVE_CALL_BINDING_FUNCTION:
            resolvedKind = ZR_LIB_RESOLVED_BINDING_FUNCTION;
            break;
        case ZR_NATIVE_CALL_BINDING_METHOD:
            resolvedKind = ZR_LIB_RESOLVED_BINDING_METHOD;
            break;
        case ZR_NATIVE_CALL_BINDING_META_METHOD:
            resolvedKind = ZR_LIB_RESOLVED_BINDING_META_METHOD;
            break;
        default:
            return ZR_FALSE;
    }
    native_cb_assign_identity(module, type, resolvedKind, descriptor,
                              &metadataToken, &signatureToken, &signatureHash);
    moduleHash = native_cb_module_hash(cache, module);
    if (metadataToken == 0u || signatureToken == 0u || signatureHash == 0u || moduleHash == 0u) {
        return ZR_FALSE;
    }
    outContract->bindingKind = ZR_CALL_BINDING_DIRECT;
    outContract->targetMetadataToken = metadataToken;
    outContract->signatureToken = signatureToken;
    outContract->signatureHash = signatureHash;
    outContract->moduleSignatureHash = moduleHash;
    outContract->ownerTypeToken = 0u;
    outContract->layoutVersion = 0u;
    outContract->layoutHash = 0u;
    outContract->dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
    outContract->operation = kind == ZR_NATIVE_CALL_BINDING_META_METHOD
                                     ? ZR_CALL_BINDING_OPERATION_META
                                     : ZR_CALL_BINDING_OPERATION_CALL;
    if (kind == ZR_NATIVE_CALL_BINDING_METHOD &&
        ((const ZrLibMethodDescriptor *)descriptor)->propertyName != ZR_NULL &&
        ((const ZrLibMethodDescriptor *)descriptor)->propertyReferenceAccess != ZR_LIB_REFERENCE_ACCESS_NONE)
        outContract->operation = ZR_CALL_BINDING_OPERATION_GET;
    if (type != ZR_NULL) {
        for (TZrSize index = 0u; index < module->typeCount; ++index) {
            if (&module->types[index] != type) continue;
            if (index >= ZR_METADATA_TOKEN_RID_MASK) return ZR_FALSE;
            outContract->ownerTypeToken = ZR_METADATA_TOKEN_MAKE(ZR_METADATA_TABLE_TYPE_DEF, index + 1u);
            outContract->layoutVersion = ZR_CALL_BINDING_SCHEMA_VERSION;
            outContract->layoutHash = native_cb_type_hash(cache, type);
            if (outContract->layoutHash == 0u) return ZR_FALSE;
            break;
        }
    }
    return ZR_TRUE;
}

/* 从当前 registry 恢复契约目标；模块 hash 先触发 materialize，再按 token 与签名确认 closure。 */
EZrCallBindingStatus ZrLibrary_NativeRegistry_ResolveCallBinding(
        SZrState *state,
        const SZrCallBindingContract *contract,
        SZrCallBindingTarget *outTarget,
        SZrCallBindingDiagnostic *diagnostic) {
    ZrLibrary_NativeRegistryState *registry;
    ZrLibBindingEntry *selected = ZR_NULL;
    TZrUInt32 matches = 0u;
    TZrBool moduleFound = ZR_FALSE;
    TZrBool identityFound = ZR_FALSE;
    if (outTarget != ZR_NULL) memset(outTarget, 0, sizeof(*outTarget));
    if (diagnostic != ZR_NULL) memset(diagnostic, 0, sizeof(*diagnostic));
    if (state == ZR_NULL || state->global == ZR_NULL || contract == ZR_NULL || outTarget == ZR_NULL) {
        return ZR_CALL_BINDING_INVALID_ARGUMENT;
    }
    /* 直接返回 CheckContract 的精确状态（DB-3）：结果不随可选 diagnostic 是否提供而变化。 */
    {
        EZrCallBindingStatus contractStatus = ZrCore_CallBinding_CheckContract(contract, diagnostic);
        if (contractStatus != ZR_CALL_BINDING_OK) {
            return contractStatus;
        }
    }
    registry = native_registry_get(state->global);
    if (registry == ZR_NULL || !registry->bindingEntries.isValid) {
        return ZR_CALL_BINDING_TARGET_NOT_FOUND;
    }
    /* A contract carries only the provider hash.  Materialize a matching
     * registered provider before consulting closure entries; this keeps link
     * resolution independent from export/member names. */
    if (registry->moduleRecords.isValid) {
        for (TZrSize index = 0u; index < registry->moduleRecords.length; ++index) {
            const ZrLibRegisteredModuleRecord *record =
                    (const ZrLibRegisteredModuleRecord *)ZrCore_Array_Get(
                            &registry->moduleRecords, index);
            if (record == ZR_NULL || record->descriptor == ZR_NULL ||
                ZrLibrary_NativeRegistry_ComputeModuleSignatureHash(record->descriptor) !=
                        contract->moduleSignatureHash) {
                continue;
            }
            if (moduleFound) {
                if (diagnostic != ZR_NULL) {
                    diagnostic->status = ZR_CALL_BINDING_AMBIGUOUS_TARGET;
                    diagnostic->expected = contract->moduleSignatureHash;
                }
                return ZR_CALL_BINDING_AMBIGUOUS_TARGET;
            }
            moduleFound = ZR_TRUE;
            if (record->materializing || record->moduleName == ZR_NULL ||
                native_registry_resolve_loaded_module(state, registry, record->moduleName) == ZR_NULL) {
                if (diagnostic != ZR_NULL) diagnostic->status = ZR_CALL_BINDING_TARGET_NOT_FOUND;
                return ZR_CALL_BINDING_TARGET_NOT_FOUND;
            }
        }
    }
    for (TZrSize index = 0u; index < registry->bindingEntries.length; ++index) {
        ZrLibBindingEntry *entry = (ZrLibBindingEntry *)ZrCore_Array_Get(&registry->bindingEntries, index);
        if (entry == ZR_NULL || entry->provisional || entry->moduleSignatureHash != contract->moduleSignatureHash) {
            continue;
        }
        moduleFound = ZR_TRUE;
        if (entry->metadataToken != contract->targetMetadataToken ||
            entry->signatureToken != contract->signatureToken) {
            continue;
        }
        identityFound = ZR_TRUE;
        if (entry->signatureHash != contract->signatureHash) continue;
        if (contract->bindingKind == ZR_CALL_BINDING_VIRTUAL ||
            contract->bindingKind == ZR_CALL_BINDING_INTERFACE) {
            /* Native providers materialize fixed descriptors; dispatch slots
             * are validated by the receiver prototype at the call site. */
            if (contract->dispatchSlot == ZR_CALL_BINDING_SLOT_NONE) {
                if (diagnostic != ZR_NULL) diagnostic->status = ZR_CALL_BINDING_INVALID_SLOT;
                return ZR_CALL_BINDING_INVALID_SLOT;
            }
        }
        selected = entry;
        ++matches;
    }
    if (matches == 0u) {
        EZrCallBindingStatus status = identityFound ? ZR_CALL_BINDING_SIGNATURE_MISMATCH
                                                     : (moduleFound ? ZR_CALL_BINDING_TARGET_NOT_FOUND
                                                                    : ZR_CALL_BINDING_MODULE_MISMATCH);
        if (diagnostic != ZR_NULL) {
            diagnostic->status = status;
            diagnostic->expected = contract->signatureHash;
        }
        return status;
    }
    /* BUG: RemoveFromCache 后同一描述符再次导入会追加同身份 entry，旧 entry 未移除；
     * 此处使可重载模块变为 AMBIGUOUS_TARGET，且没有填充 diagnostic.status。 */
    if (matches != 1u) return ZR_CALL_BINDING_AMBIGUOUS_TARGET;
    {
        SZrCallBindingContract actual;
        EZrCallBindingStatus status;
        if (!ZrLibrary_NativeCallBinding_GetDescriptorContract(selected->moduleDescriptor,
                selected->typeDescriptor, (EZrNativeCallBindingDescriptorKind)selected->bindingKind,
                native_binding_entry_descriptor(selected), &actual)) return ZR_CALL_BINDING_MISSING_CONTRACT;
        status = ZrCore_CallBinding_CompareContracts(contract, &actual, diagnostic);
        if (status != ZR_CALL_BINDING_OK) return status;
    }
    outTarget->targetKind = ZR_CALL_BINDING_TARGET_NATIVE;
    outTarget->native.function = selected->closure != ZR_NULL ? selected->closure->nativeFunction : ZR_NULL;
    outTarget->targetGeneration = selected->closure != ZR_NULL ? selected->closure->callBindingGeneration : 0u;
    outTarget->callableObject = selected->closure != ZR_NULL
                                        ? ZR_CAST_RAW_OBJECT_AS_SUPER(selected->closure)
                                        : ZR_NULL;
    if (outTarget->native.function == ZR_NULL || outTarget->callableObject == ZR_NULL) {
        memset(outTarget, 0, sizeof(*outTarget));
        return ZR_CALL_BINDING_TARGET_NOT_FOUND;
    }
    outTarget->dispatchSlotCount = 1u;
    outTarget->ownerLayoutGeneration = selected->ownerPrototype != ZR_NULL
                                               ? selected->ownerPrototype->layoutGeneration
                                               : 0u;
    return ZR_CALL_BINDING_OK;
}

/* 挂到 core 的模块解析回调：成功后写入目标和 GC/PIC 守卫；解析失败时失效旧目标。 */
TZrBool native_registry_link_call_binding(SZrState *state, SZrFunction *function,
        TZrUInt32 cacheIndex, SZrCallBindingDiagnostic *diagnostic, TZrPtr userData) {
    ZrLibrary_NativeRegistryState *registry = (ZrLibrary_NativeRegistryState *)userData;
    SZrFunctionCallSiteCacheEntry *cache;
    SZrCallBindingTarget target;
    ZrLibBindingEntry *entry;
    SZrObjectPrototype *owner;
    EZrCallBindingStatus status;
    if (state == ZR_NULL || function == ZR_NULL || cacheIndex >= function->callSiteCacheLength)
        return ZR_FALSE;
    cache = &function->callSiteCaches[cacheIndex];
    status = ZrLibrary_NativeRegistry_ResolveCallBinding(state, &cache->binding.contract, &target, diagnostic);
    if (status == ZR_CALL_BINDING_MODULE_MISMATCH && registry != ZR_NULL) {
        /* A fresh binary process has not executed import yet. Discover only
         * its declared providers, then let the normal hash/token/signature
         * resolver validate and materialize the matching contract. */
        for (TZrUInt32 index = 0u; index < function->staticImportLength; ++index) {
            SZrString *importName = function->staticImports[index];
            const TZrChar *moduleName = importName != ZR_NULL
                    ? ZrCore_String_GetNativeString(importName) : ZR_NULL;
            if (moduleName != ZR_NULL) {
                (void)native_registry_find_descriptor_or_plugin(state, registry, moduleName);
            }
        }
        status = ZrLibrary_NativeRegistry_ResolveCallBinding(state, &cache->binding.contract, &target, diagnostic);
    }
    if (status != ZR_CALL_BINDING_OK) {
        if (status == ZR_CALL_BINDING_MODULE_MISMATCH && registry != ZR_NULL &&
            registry->hostCallBindingModuleResolver != ZR_NULL)
            return registry->hostCallBindingModuleResolver(state, function, cacheIndex, diagnostic,
                    registry->hostCallBindingModuleResolverUserData);
        ZrCore_CallBinding_Invalidate(&cache->binding);
        if (diagnostic != ZR_NULL) {
            diagnostic->status = status;
            diagnostic->targetMetadataToken = cache->binding.contract.targetMetadataToken;
            diagnostic->instructionIndex = cache->instructionIndex;
        }
        return ZR_FALSE;
    }
    entry = native_registry_find_binding(registry, (SZrClosureNative *)target.callableObject);
    owner = entry != ZR_NULL ? entry->ownerPrototype : ZR_NULL;
    if (cache->binding.contract.ownerTypeToken != 0u && owner == ZR_NULL) return ZR_FALSE;
    cache->binding.target = target;
    cache->binding.generation = function->callBindingGeneration;
    if (owner != ZR_NULL) {
        SZrFunctionCallSitePicSlot *guard = &cache->picSlots[0];
        memset(guard, 0, sizeof(*guard));
        guard->cachedOwnerPrototype = owner;
        guard->cachedOwnerShapeId = owner->shapeId;
        guard->cachedOwnerShapeGeneration = owner->shapeGeneration;
        guard->cachedOwnerVersion = owner->super.memberVersion;
        guard->cachedReceiverPrototype = owner;
        guard->cachedReceiverShapeId = owner->shapeId;
        guard->cachedReceiverShapeGeneration = owner->shapeGeneration;
        guard->cachedReceiverVersion = owner->super.memberVersion;
        guard->cachedDescriptorIndex = ZR_CALL_BINDING_SLOT_NONE;
        guard->cachedIsStatic = entry->bindingKind == ZR_LIB_RESOLVED_BINDING_METHOD &&
                                entry->descriptor.methodDescriptor->isStatic;
        for (TZrUInt32 index = 0u; index < owner->memberDescriptorCount; ++index) {
            if (owner->memberDescriptors[index].methodFunction != ZR_NULL &&
                ZR_CAST_RAW_OBJECT_AS_SUPER(owner->memberDescriptors[index].methodFunction) == target.callableObject) {
                guard->cachedDescriptorIndex = index;
                break;
            }
        }
        cache->picSlotCount = 1u;
        ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function), ZR_CAST_RAW_OBJECT_AS_SUPER(owner));
    }
    ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(function), target.callableObject);
    return ZR_TRUE;
}

/* 从 registry 管理的 closure 反查契约；普通 native closure 不具有这类持久身份。 */
TZrBool ZrLibrary_NativeRegistry_GetCallBindingIdentity(
        SZrGlobalState *global,
        struct SZrClosureNative *closure,
        SZrCallBindingContract *outContract) {
    ZrLibrary_NativeRegistryState *registry;
    ZrLibBindingEntry *entry;
    if (outContract != ZR_NULL) {
        memset(outContract, 0, sizeof(*outContract));
    }
    if (global == ZR_NULL || closure == ZR_NULL || outContract == ZR_NULL) {
        return ZR_FALSE;
    }
    registry = native_registry_get(global);
    entry = native_registry_find_binding(registry, closure);
    if (entry == ZR_NULL || entry->metadataToken == 0u || entry->signatureToken == 0u ||
        entry->signatureHash == 0u || entry->moduleSignatureHash == 0u) {
        return ZR_FALSE;
    }
    return ZrLibrary_NativeCallBinding_GetDescriptorContract(entry->moduleDescriptor,
            entry->typeDescriptor, (EZrNativeCallBindingDescriptorKind)entry->bindingKind,
            native_binding_entry_descriptor(entry), outContract);
}
