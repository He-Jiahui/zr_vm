#include "zr_vm_core/module_call_binding.h"

#include <string.h>

#include "module/module_internal.h"
#include "object/object_internal.h"
#include "call/call_binding_site.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/function_identity.h"

/* 导入原型 blob 的访问器和虚方法标记，须与编译器记录的成员元数据一致。 */
enum {
    MODULE_BINDING_GETTER = 1u,
    MODULE_BINDING_SETTER = 2u,
    MODULE_BINDING_INITIALIZER = 3u,
    MODULE_BINDING_VIRTUAL_MODIFIERS = (1u << 0u) | (1u << 1u) | (1u << 2u)
};

/* metadata runtime 直接提供入口；普通模块从隐藏反射导出取得同一函数图。 */
SZrFunction *ZrCore_CallBinding_GetModuleFunction(SZrState *state, SZrObjectModule *module) {
    SZrTypeValue key;
    SZrString *name;
    if (state == ZR_NULL || module == ZR_NULL) return ZR_NULL;
    if (module->hasMetadataRuntime) return module->metadataRuntime.metadataFunction;
    name = ZrCore_String_CreateFromNative(state, "__zr_reflection_entry_function");
    if (name == ZR_NULL) return ZR_NULL;
    zr_module_init_string_key(state, &key, name);
    return ZrCore_Closure_GetMetadataFunctionFromValue(state,
            ZrCore_Object_GetValue(state, &module->super, &key));
}

/* 导入类型推断从 provider 的 token 和原型成员恢复与运行时重定位相同的契约。 */
static TZrBool constant_contract(const SZrFunction *provider, const SZrMetadataTokenRecord *record,
                                 SZrCallBindingContract *contract) {
    TZrSize offset = sizeof(TZrUInt32);
    memset(contract, 0, sizeof(*contract));
    contract->bindingKind = ZR_CALL_BINDING_DIRECT;
    contract->targetMetadataToken = record->token;
    contract->signatureToken = record->relatedToken;
    contract->signatureHash = record->signatureHash;
    contract->moduleSignatureHash = provider->moduleSignatureHash;
    contract->ownerTypeToken = record->ownerToken;
    contract->layoutVersion = record->layoutVersion;
    contract->layoutHash = record->layoutHash;
    contract->dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
    if (record->ownerToken == 0u) return ZR_TRUE;
    for (TZrUInt32 index = 0u; index < provider->prototypeCount; ++index) {
        SZrCompiledPrototypeInfo info;
        TZrUInt64 bytes;
        const SZrCompiledMemberInfo *members;
        if (offset > provider->prototypeDataLength || provider->prototypeDataLength - offset < sizeof(info))
            return ZR_FALSE;
        memcpy(&info, provider->prototypeData + offset, sizeof(info));
        bytes = sizeof(info) + ((TZrUInt64)info.inheritsCount + info.decoratorsCount) * sizeof(TZrUInt32) +
                (TZrUInt64)info.membersCount * sizeof(*members);
        if (bytes > provider->prototypeDataLength - offset) return ZR_FALSE;
        members = (const SZrCompiledMemberInfo *)(provider->prototypeData + offset + sizeof(info) +
                ((TZrSize)info.inheritsCount + info.decoratorsCount) * sizeof(TZrUInt32));
        for (TZrUInt32 member = 0u; member < info.membersCount; ++member) {
            const SZrCompiledMemberInfo *item = &members[member];
            if ((item->memberType != ZR_AST_CONSTANT_CLASS_METHOD &&
                 item->memberType != ZR_AST_CONSTANT_STRUCT_METHOD &&
                 item->memberType != ZR_AST_CONSTANT_CLASS_META_FUNCTION &&
                 item->memberType != ZR_AST_CONSTANT_STRUCT_META_FUNCTION) ||
                item->functionConstantIndex != record->ownerIndex) continue;
            contract->operation = item->isMetaMethod ? ZR_CALL_BINDING_OPERATION_META :
                    item->accessorRole == MODULE_BINDING_GETTER ? ZR_CALL_BINDING_OPERATION_GET :
                    (item->accessorRole == MODULE_BINDING_SETTER ||
                     item->accessorRole == MODULE_BINDING_INITIALIZER) ? ZR_CALL_BINDING_OPERATION_SET :
                    ZR_CALL_BINDING_OPERATION_CALL;
            if (info.type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
                contract->bindingKind = ZR_CALL_BINDING_INTERFACE;
                contract->dispatchSlot = item->interfaceContractSlot;
            } else if (!item->isStatic && item->virtualSlotIndex != ZR_CALL_BINDING_SLOT_NONE &&
                (item->modifierFlags & MODULE_BINDING_VIRTUAL_MODIFIERS) != 0u) {
                contract->bindingKind = ZR_CALL_BINDING_VIRTUAL;
                contract->dispatchSlot = item->virtualSlotIndex;
            }
            /* TODO: 同一常量索引若对应多个不同角色的成员，此处仅返回首个契约；
             * 当前编译器逐成员创建函数，需检查载入或程序构造的 provider 是否能共享索引。 */
            return ZR_TRUE;
        }
        offset += (TZrSize)bytes;
    }
    return ZR_FALSE;
}

/* 只接受与常量索引唯一对应的 provider 成员定义，避免同名方法被误绑定。 */
TZrBool ZrCore_CallBinding_ModuleConstantContract(const SZrFunction *provider,
        TZrUInt32 constantIndex, SZrCallBindingContract *contract) {
    const SZrMetadataTokenRecord *selected = ZR_NULL;
    if (provider == ZR_NULL || contract == ZR_NULL || constantIndex >= provider->constantValueLength) return ZR_FALSE;
    for (TZrUInt32 index = 0u; index < provider->metadataTokenRecordLength; ++index) {
        const SZrMetadataTokenRecord *record = &provider->metadataTokenRecords[index];
        if (ZR_METADATA_TOKEN_TABLE(record->token) != ZR_METADATA_TABLE_MEMBER_DEF ||
            record->reserved0 != ZR_METADATA_TOKEN_RECORD_CALLABLE_CONSTANT ||
            record->ownerIndex != constantIndex) continue;
        if (selected != ZR_NULL) return ZR_FALSE;
        selected = record;
    }
    if (selected == ZR_NULL) return ZR_FALSE;
    if (!constant_contract(provider, selected, contract)) return ZR_FALSE;
    return ZrCore_CallBinding_CheckContract(contract, ZR_NULL) == ZR_CALL_BINDING_OK;
}

/* 导入一次所需的 provider、consumer 状态和最近失败位置，仅活于函数图遍历期间。 */
typedef struct SZrImportedBindingContext {
    SZrState *state;
    SZrObjectModule *module;
    SZrFunction *provider;
    SZrCallBindingDiagnostic *diagnostic;
    SZrString *importName;
} SZrImportedBindingContext;

/* 导入失败撤销现场目标；保留编译期契约供错误报告和未来重载重新定位。 */
static TZrBool imported_fail(SZrImportedBindingContext *context, SZrFunctionCallSiteCacheEntry *entry,
                            EZrCallBindingStatus status) {
    ZrCore_CallBinding_Invalidate(&entry->binding);
    if (context->diagnostic != ZR_NULL) {
        context->diagnostic->status = status;
        context->diagnostic->targetMetadataToken = entry->binding.contract.targetMetadataToken;
        context->diagnostic->instructionIndex = entry->instructionIndex;
    }
    return ZR_FALSE;
}

/* META_CALL consumes an instance @call, proved by the serialized owning member. */
static EZrCallBindingStatus imported_meta_member(const SZrFunction *provider,
        TZrUInt32 prototypeIndex, TZrUInt32 constantIndex, SZrCompiledMemberInfo *selected) {
    TZrUInt32 count;
    TZrSize offset = sizeof(count);
    TZrBool found = ZR_FALSE;
    if (provider->prototypeData == ZR_NULL || provider->prototypeDataLength < sizeof(count))
        return ZR_CALL_BINDING_INVALID_RELOCATION;
    memcpy(&count, provider->prototypeData, sizeof(count));
    if (count != provider->prototypeCount || prototypeIndex >= count)
        return ZR_CALL_BINDING_INVALID_RELOCATION;
    for (TZrUInt32 index = 0u; index <= prototypeIndex; ++index) {
        SZrCompiledPrototypeInfo info;
        TZrUInt64 prefix, bytes;
        if (offset > provider->prototypeDataLength || provider->prototypeDataLength - offset < sizeof(info))
            return ZR_CALL_BINDING_INVALID_RELOCATION;
        memcpy(&info, provider->prototypeData + offset, sizeof(info));
        prefix = sizeof(info) + ((TZrUInt64)info.inheritsCount + info.decoratorsCount) * sizeof(TZrUInt32);
        bytes = prefix + (TZrUInt64)info.membersCount * sizeof(*selected);
        if (bytes > provider->prototypeDataLength - offset)
            return ZR_CALL_BINDING_INVALID_RELOCATION;
        if (index == prototypeIndex) {
            for (TZrUInt32 row = 0u; row < info.membersCount; ++row) {
                SZrCompiledMemberInfo member;
                memcpy(&member, provider->prototypeData + offset + (TZrSize)prefix +
                        (TZrSize)row * sizeof(member), sizeof(member));
                if (member.functionConstantIndex != constantIndex ||
                    (member.memberType != ZR_AST_CONSTANT_CLASS_METHOD &&
                     member.memberType != ZR_AST_CONSTANT_STRUCT_METHOD &&
                     member.memberType != ZR_AST_CONSTANT_CLASS_META_FUNCTION &&
                     member.memberType != ZR_AST_CONSTANT_STRUCT_META_FUNCTION)) continue;
                if (found) return ZR_CALL_BINDING_AMBIGUOUS_TARGET;
                *selected = member;
                found = ZR_TRUE;
            }
            break;
        }
        offset += (TZrSize)bytes;
    }
    if (!found) return ZR_CALL_BINDING_TARGET_NOT_FOUND;
    if ((selected->memberType != ZR_AST_CONSTANT_CLASS_META_FUNCTION &&
         selected->memberType != ZR_AST_CONSTANT_STRUCT_META_FUNCTION) ||
        selected->isMetaMethod != ZR_TRUE || selected->metaType != ZR_META_CALL ||
        selected->isStatic != ZR_FALSE)
        return ZR_CALL_BINDING_INVALID_RELOCATION;
    return ZR_CALL_BINDING_OK;
}

/* 验证 provider 类型原型的布局和成员描述符，再缓存供运行时接收者检查的原型。 */
static TZrBool imported_owner(SZrImportedBindingContext *context, SZrFunction *consumer,
        SZrFunctionCallSiteCacheEntry *entry, SZrCallBindingCandidate *candidate,
        const SZrMetadataTokenRecord *definition) {
    const SZrMetadataTokenRecord *owner = ZR_NULL;
    SZrObjectPrototype *prototype;
    SZrFunctionCallSitePicSlot *guard = &entry->picSlots[0];
    if (candidate->contract.ownerTypeToken == 0u) return ZR_TRUE;
    for (TZrUInt32 index = 0u; index < context->provider->metadataTokenRecordLength; ++index) {
        const SZrMetadataTokenRecord *record = &context->provider->metadataTokenRecords[index];
        if (record->token != candidate->contract.ownerTypeToken) continue;
        if (owner != ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
        owner = record;
    }
    if (owner == ZR_NULL || ZR_METADATA_TOKEN_TABLE(owner->token) != ZR_METADATA_TABLE_TYPE_DEF ||
        owner->reserved0 != ZR_METADATA_TOKEN_RECORD_CALLABLE_OWNER)
        return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
    if (owner->signatureHash != candidate->contract.layoutHash ||
        ZrCore_CallBinding_PrototypeLayoutHash(context->provider, owner->ownerIndex) != owner->signatureHash ||
        owner->ownerIndex >= context->provider->prototypeInstancesLength ||
        context->provider->prototypeInstances == ZR_NULL ||
        (prototype = context->provider->prototypeInstances[owner->ownerIndex]) == ZR_NULL)
        return imported_fail(context, entry, ZR_CALL_BINDING_LAYOUT_MISMATCH);
    guard->cachedOwnerPrototype = prototype;
    guard->cachedOwnerShapeId = prototype->shapeId;
    guard->cachedOwnerShapeGeneration = prototype->shapeGeneration;
    guard->cachedOwnerVersion = prototype->super.memberVersion;
    guard->cachedReceiverPrototype = prototype;
    guard->cachedReceiverShapeId = prototype->shapeId;
    guard->cachedReceiverShapeGeneration = prototype->shapeGeneration;
    guard->cachedReceiverVersion = prototype->super.memberVersion;
    guard->cachedFunction = candidate->target.vm.function;
    guard->cachedDescriptorIndex = ZR_CALL_BINDING_SLOT_NONE;
    if (entry->binding.contract.operation == ZR_CALL_BINDING_OPERATION_META ||
        candidate->contract.operation == ZR_CALL_BINDING_OPERATION_META) {
        SZrCompiledMemberInfo member;
        const SZrMeta *meta;
        EZrCallBindingStatus status;
        TZrUInt32 matches = 0u;
        if (entry->binding.contract.operation != ZR_CALL_BINDING_OPERATION_META ||
            candidate->contract.operation != ZR_CALL_BINDING_OPERATION_META ||
            entry->binding.contract.bindingKind != ZR_CALL_BINDING_DIRECT ||
            candidate->contract.bindingKind != ZR_CALL_BINDING_DIRECT ||
            entry->binding.contract.dispatchSlot != ZR_CALL_BINDING_SLOT_NONE ||
            candidate->contract.dispatchSlot != ZR_CALL_BINDING_SLOT_NONE ||
            (entry->kind != ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL &&
             entry->kind != ZR_FUNCTION_CALLSITE_CACHE_KIND_META_TAIL_CALL) ||
            definition->reserved0 != ZR_METADATA_TOKEN_RECORD_CALLABLE_CONSTANT)
            return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
        if (candidate->target.vm.function == ZR_NULL ||
            candidate->target.vm.function->super.type != ZR_RAW_OBJECT_TYPE_FUNCTION ||
            candidate->target.vm.function->super.isNative)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
        status = imported_meta_member(context->provider, owner->ownerIndex, definition->ownerIndex, &member);
        if (status != ZR_CALL_BINDING_OK) return imported_fail(context, entry, status);
        meta = prototype->metaTable.metas[member.metaType];
        if (meta == ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
        if (meta->metaType != (EZrMetaType)member.metaType)
            return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
        if (meta->function == ZR_NULL || meta->function->super.type != ZR_RAW_OBJECT_TYPE_FUNCTION ||
            meta->function->super.isNative)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
        if (meta->function != candidate->target.vm.function)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
        for (TZrUInt32 slot = 0u; slot < ZR_META_ENUM_MAX; ++slot) {
            const SZrMeta *item = prototype->metaTable.metas[slot];
            if (item == ZR_NULL || item->function != candidate->target.vm.function) continue;
            if (item->metaType != (EZrMetaType)slot)
                return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
            if (++matches > 1u)
                return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
        }
        guard->cachedIsStatic = (TZrBool)member.isStatic;
    } else {
        for (TZrUInt32 index = 0u; index < prototype->memberDescriptorCount; ++index) {
            const SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[index];
            /* The descriptor of an interface member has no function: the slot identifies it. */
            if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_INTERFACE
                        ? !zr_call_binding_descriptor_matches(consumer, entry, descriptor)
                        : descriptor->methodFunction != candidate->target.vm.function) continue;
            /* TODO: 同一函数体若由多个成员描述符共享，首个身份不匹配就拒绝会错过后续匹配；
             * 当前编译器对调用目标拒绝重复描述符，需检查载入或程序构造的 provider 可达性。 */
            if (!zr_call_binding_descriptor_matches(consumer, entry, descriptor))
                return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
            if (guard->cachedDescriptorIndex != ZR_CALL_BINDING_SLOT_NONE)
                return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
            guard->cachedDescriptorIndex = index;
            guard->cachedIsStatic = descriptor->isStatic;
            if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_VIRTUAL &&
                entry->binding.contract.dispatchSlot != descriptor->virtualSlotIndex)
                return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_SLOT);
        }
        if (guard->cachedDescriptorIndex == ZR_CALL_BINDING_SLOT_NONE)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
    }
    entry->picSlotCount = 1u;
    candidate->target.ownerLayoutGeneration = prototype->layoutGeneration;
    candidate->target.dispatchSlotCount = prototype->nextVirtualSlotIndex;
    ZrCore_RawObject_Barrier(context->state, ZR_CAST_RAW_OBJECT_AS_SUPER(consumer),
            ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    return ZR_TRUE;
}

/* AOT provider 通过函数图定义身份映射到注册表行，不借用名称或旧地址。 */
static TZrBool imported_aot_target(SZrImportedBindingContext *context,
        SZrFunctionCallSiteCacheEntry *entry, SZrCallBindingCandidate *candidate) {
    const SZrAotCodeRegistration *registration = context->module->metadataRuntime.codeRegistration;
    TZrUInt32 selected = UINT32_MAX;
    for (TZrUInt32 index = 0u; index < registration->functionCount; ++index) {
        SZrFunction *function = ZrCore_Function_ResolveGraphFunctionByFlatIndex(
                context->state, context->provider, index);
        if (!ZrCore_Function_HasSameDefinition(candidate->target.vm.function, function)) continue;
        if (selected != UINT32_MAX) return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
        selected = index;
    }
    if (selected == UINT32_MAX || selected >= registration->methodInfoCount ||
        registration->functionPointers == ZR_NULL || registration->methodInfos == ZR_NULL ||
        registration->functionPointers[selected] == ZR_NULL || registration->methodInfos[selected] == ZR_NULL ||
        registration->methodInfos[selected]->functionIndex != selected ||
        registration->methodInfos[selected]->invoker == ZR_NULL)
        return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
    /* A method constant identifies the code, not the initialized captures.
     * Keep the provider's installed closure before overwriting the VM target. */
    if (candidate->contract.ownerTypeToken != 0u &&
        candidate->contract.bindingKind == ZR_CALL_BINDING_DIRECT &&
        candidate->contract.operation == ZR_CALL_BINDING_OPERATION_CALL &&
        candidate->target.vm.function->closureValueLength != 0u) {
        const SZrFunctionCallSitePicSlot *guard = &entry->picSlots[0];
        SZrObjectPrototype *owner = guard->cachedOwnerPrototype;
        const SZrMemberDescriptor *descriptor;
        const SZrTypeValue *value;
        SZrClosureNative *closure;
        if (entry->picSlotCount == 0u || owner == ZR_NULL || owner->memberDescriptors == ZR_NULL ||
            guard->cachedDescriptorIndex >= owner->memberDescriptorCount)
            return imported_fail(context, entry, ZR_CALL_BINDING_LAYOUT_MISMATCH);
        descriptor = &owner->memberDescriptors[guard->cachedDescriptorIndex];
        if (descriptor->name == ZR_NULL || descriptor->methodFunction != candidate->target.vm.function)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
        value = object_get_own_string_value_by_name_cached_unchecked(context->state, &owner->super, descriptor->name);
        if (value == ZR_NULL || value->type != ZR_VALUE_TYPE_CLOSURE || !value->isNative ||
            value->value.object == ZR_NULL || value->value.object->type != ZR_RAW_OBJECT_TYPE_CLOSURE ||
            !value->value.object->isNative)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
        closure = ZR_CAST_NATIVE_CLOSURE(context->state, value->value.object);
        if (closure->aotShimFunction != candidate->target.vm.function ||
            closure->nativeFunction != (FZrNativeFunction)registration->functionPointers[selected] ||
            closure->closureValueCount != candidate->target.vm.function->closureValueLength)
            return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
        candidate->target.callableObject = value->value.object;
    }
    candidate->target.targetKind = ZR_CALL_BINDING_TARGET_AOT;
    candidate->target.aot.thunk = registration->functionPointers[selected];
    candidate->target.aot.methodInfo = registration->methodInfos[selected];
    candidate->target.aot.invoker = registration->methodInfos[selected]->invoker;
    return ZR_TRUE;
}

/* Link one VM_MODULE call site of the consumer. Sites of other modules are left as they are. */
static TZrBool link_imported_site(SZrImportedBindingContext *context, SZrFunction *consumer, TZrUInt32 index) {
    SZrFunctionCallSiteCacheEntry *entry = &consumer->callSiteCaches[index];
    SZrCallBindingCandidate candidate = {0};
    const SZrMetadataTokenRecord *definition = ZR_NULL;
    const SZrTypeValue *callable = ZR_NULL;
    if (entry->bindingLocation.kind != ZR_CALL_BINDING_RELOCATION_VM_MODULE ||
        entry->binding.contract.moduleSignatureHash != context->provider->moduleSignatureHash) return ZR_TRUE;
    if (entry->bindingLocation.targetIndex >= consumer->constantValueLength ||
        consumer->constantValueList == ZR_NULL ||
        consumer->constantValueList[entry->bindingLocation.targetIndex].type != ZR_VALUE_TYPE_STRING ||
        consumer->constantValueList[entry->bindingLocation.targetIndex].value.object == ZR_NULL)
        return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
    if (context->importName == ZR_NULL || !ZrCore_String_Equal(
                ZR_CAST_STRING(context->state,
                        consumer->constantValueList[entry->bindingLocation.targetIndex].value.object),
                context->importName)) return ZR_TRUE;
    if (!zr_call_binding_site_matches(consumer, index))
        return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
    if (entry->binding.target.targetKind != ZR_CALL_BINDING_TARGET_NONE) {
        EZrCallBindingStatus status = ZrCore_CallBinding_Validate(&entry->binding,
                consumer->callBindingGeneration, context->diagnostic);
        if (status == ZR_CALL_BINDING_OK) return ZR_TRUE;
        /* 同契约 provider 重载时只清进程内旧目标；结构性失配仍是链接错误。 */
        if (status != ZR_CALL_BINDING_STALE_GENERATION) return ZR_FALSE;
        ZrCore_CallBinding_Invalidate(&entry->binding);
    }
    for (TZrUInt32 row = 0u; row < context->provider->metadataTokenRecordLength; ++row) {
        const SZrMetadataTokenRecord *record = &context->provider->metadataTokenRecords[row];
        if (record->token != entry->binding.contract.targetMetadataToken) continue;
        if (definition != ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
        definition = record;
    }
    if (definition == ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
    if (definition->reserved0 == ZR_METADATA_TOKEN_RECORD_CALLABLE_CONSTANT) {
        if (definition->ownerIndex >= context->provider->constantValueLength)
            return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
        callable = &context->provider->constantValueList[definition->ownerIndex];
        if (!constant_contract(context->provider, definition, &candidate.contract))
            return imported_fail(context, entry, ZR_CALL_BINDING_INVALID_RELOCATION);
    } else {
        const SZrFunctionTypedExportSymbol *symbol = ZR_NULL;
        for (TZrUInt32 row = 0u; row < context->provider->typedExportedSymbolLength; ++row) {
            const SZrFunctionTypedExportSymbol *item = &context->provider->typedExportedSymbols[row];
            if (item->metadataToken != definition->token ||
                item->symbolKind != ZR_FUNCTION_TYPED_SYMBOL_FUNCTION) continue;
            if (symbol != ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_AMBIGUOUS_TARGET);
            symbol = item;
        }
        if (symbol == ZR_NULL) return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_NOT_FOUND);
        /* 模块初始化后的导出闭包保存捕获状态，必须从已安装导出取得现场值。 */
        callable = ZrCore_Module_GetPubExport(context->state, context->module, symbol->name);
        candidate.contract.bindingKind = ZR_CALL_BINDING_DIRECT;
        candidate.contract.targetMetadataToken = symbol->metadataToken;
        candidate.contract.signatureToken = symbol->signatureToken;
        candidate.contract.signatureHash = symbol->signatureHash;
        candidate.contract.moduleSignatureHash = context->provider->moduleSignatureHash;
        candidate.contract.dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
    }
    candidate.target.vm.function = ZrCore_Closure_GetMetadataFunctionFromValue(context->state, callable);
    if (candidate.target.vm.function == ZR_NULL)
        return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
    if (definition->reserved0 == ZR_METADATA_TOKEN_RECORD_CALLABLE_CONSTANT &&
        ZrCore_CallBinding_FunctionSignatureHash(candidate.target.vm.function) != definition->signatureHash)
        return imported_fail(context, entry, ZR_CALL_BINDING_SIGNATURE_MISMATCH);
    candidate.generation = consumer->callBindingGeneration;
    candidate.target.targetKind = ZR_CALL_BINDING_TARGET_VM;
    candidate.target.callableObject = callable->value.object;
    candidate.target.targetGeneration = candidate.target.vm.function->callBindingGeneration;
    if (!imported_owner(context, consumer, entry, &candidate, definition)) return ZR_FALSE;
    if (context->module->hasMetadataRuntime &&
        context->module->metadataRuntime.codeRegistration != ZR_NULL) {
        if (!imported_aot_target(context, entry, &candidate)) return ZR_FALSE;
    } else if (callable->isNative) {
        return imported_fail(context, entry, ZR_CALL_BINDING_TARGET_KIND_MISMATCH);
    }
    if (ZrCore_CallBinding_Resolve(&entry->binding.contract, &candidate, 1u,
            consumer->callBindingGeneration, &entry->binding, context->diagnostic) != ZR_CALL_BINDING_OK)
        return ZR_FALSE;
    if (candidate.target.targetKind == ZR_CALL_BINDING_TARGET_VM)
        ZrCore_RawObject_Barrier(context->state, ZR_CAST_RAW_OBJECT_AS_SUPER(consumer),
                ZR_CAST_RAW_OBJECT_AS_SUPER(candidate.target.vm.function));
    ZrCore_RawObject_Barrier(context->state, ZR_CAST_RAW_OBJECT_AS_SUPER(consumer), candidate.target.callableObject);
    return ZR_TRUE;
}

/* 导入后扫描 consumer 图，只处理模块签名属于当前 provider 的 VM_MODULE 调用点。 */
static TZrBool link_imported_function(SZrFunction *consumer, void *data) {
    for (TZrUInt32 index = 0u; index < consumer->callSiteCacheLength; ++index) {
        if (!link_imported_site(data, consumer, index)) return ZR_FALSE;
    }
    return ZR_TRUE;
}

/* 模块导入入口：沿 consumer 根图按稳定 token 重定位，供下一次调用直接使用。 */
TZrBool zr_module_link_imported_name(SZrState *state, SZrFunction *consumer,
        SZrObjectModule *module, SZrString *importName, SZrCallBindingDiagnostic *diagnostic) {
    SZrImportedBindingContext context = {state, module, ZR_NULL, diagnostic, importName};
    if (consumer == ZR_NULL || module == ZR_NULL) return ZR_TRUE;
    context.provider = ZrCore_CallBinding_GetModuleFunction(state, module);
    if (context.provider == ZR_NULL) return ZR_TRUE;
    while (consumer->ownerFunction != ZR_NULL) consumer = consumer->ownerFunction;
    return ZrCore_CallBinding_VisitFunctions(consumer, link_imported_function, &context);
}

TZrBool zr_module_link_loaded_site(SZrState *state, SZrFunction *consumer, TZrUInt32 cacheIndex,
        SZrCallBindingDiagnostic *diagnostic) {
    const SZrFunctionCallSiteCacheEntry *entry = &consumer->callSiteCaches[cacheIndex];
    SZrImportedBindingContext context = {state, ZR_NULL, ZR_NULL, diagnostic, ZR_NULL};
    if (entry->bindingLocation.targetIndex >= consumer->constantValueLength ||
        consumer->constantValueList == ZR_NULL ||
        consumer->constantValueList[entry->bindingLocation.targetIndex].type != ZR_VALUE_TYPE_STRING ||
        consumer->constantValueList[entry->bindingLocation.targetIndex].value.object == ZR_NULL) return ZR_TRUE;
    context.importName = ZR_CAST_STRING(state,
            consumer->constantValueList[entry->bindingLocation.targetIndex].value.object);
    context.module = ZrCore_Module_GetFromCache(state, context.importName);
    if (context.module == ZR_NULL) return ZR_TRUE;
    context.provider = ZrCore_CallBinding_GetModuleFunction(state, context.module);
    if (context.provider == ZR_NULL) return ZR_TRUE;
    return link_imported_site(&context, consumer, cacheIndex);
}

TZrBool ZrCore_CallBinding_LinkImportedModule(SZrState *state, SZrFunction *consumer,
        SZrObjectModule *module, SZrCallBindingDiagnostic *diagnostic) {
    return zr_module_link_imported_name(state, consumer, module,
            module != ZR_NULL ? module->moduleName : ZR_NULL, diagnostic);
}
