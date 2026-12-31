//
// Created by Auto on 2025/01/XX.
//

#include "compiler/expression/compile_expression_internal.h"
#include "compiler/compiler_call_binding.h"
#include "compiler/compiler_native_call_binding.h"
#include "type_inference/type_inference_internal.h"

TZrBool compiler_expression_consume_auto_loaded_property_reference(
        const SZrAstNode *expression,
        SZrInferredType *inferredType) {
    const SZrPrimaryExpression *primary;
    const SZrAstNode *lastMember;

    if (expression == ZR_NULL || inferredType == ZR_NULL ||
        inferredType->referenceAccess == ZR_REFERENCE_ACCESS_NONE ||
        expression->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }
    primary = &expression->data.primaryExpression;
    if (primary->members == ZR_NULL || primary->members->count == 0u) {
        return ZR_FALSE;
    }
    lastMember = primary->members->nodes[primary->members->count - 1u];
    if (lastMember == ZR_NULL ||
        lastMember->type != ZR_AST_MEMBER_EXPRESSION) {
        return ZR_FALSE;
    }
    inferredType->referenceAccess = ZR_REFERENCE_ACCESS_NONE;
    if (inferredType->ownershipQualifier ==
                ZR_OWNERSHIP_QUALIFIER_BORROWED ||
        inferredType->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_LOANED) {
        inferredType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    }
    return ZR_TRUE;
}

/* Callers stop when this fails. Without an error, the rest of the expression would be missing from the program. */
static TZrBool property_reference_access_is_recorded(SZrCompilerState *cs, TZrBool recorded, SZrFileRange location) {
    if (!recorded && !cs->hasError) {
        ZrParser_Compiler_Error(cs, "Failed to record property reference access in pre-SemIR", location);
    }
    return recorded;
}

TZrBool compiler_property_reference_load(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 targetSlot,
        SZrFileRange location) {
    if (cs == ZR_NULL || referenceSlot == ZR_PARSER_SLOT_NONE ||
        targetSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    emit_instruction(
            cs,
            create_instruction_1(
                    ZR_INSTRUCTION_ENUM(PROPERTY_REF_LOAD),
                    (TZrUInt16)targetSlot,
                    (TZrInt32)referenceSlot));
    return property_reference_access_is_recorded(
            cs, compiler_semantic_ir_record_property_ref_load(cs, referenceSlot, targetSlot, location), location);
}

TZrBool compiler_property_reference_store(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange location) {
    if (cs == ZR_NULL || referenceSlot == ZR_PARSER_SLOT_NONE ||
        sourceSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    emit_instruction(
            cs,
            create_instruction_2(
                    ZR_INSTRUCTION_ENUM(PROPERTY_REF_STORE),
                    (TZrUInt16)sourceSlot,
                    (TZrUInt16)referenceSlot,
                    0U));
    return property_reference_access_is_recorded(
            cs, compiler_semantic_ir_record_property_ref_store(cs, referenceSlot, sourceSlot, location), location);
}

void emit_constant_to_slot_local(SZrCompilerState *cs, TZrUInt32 slot, const SZrTypeValue *value,
                                        SZrFileRange location) {
    if (cs == ZR_NULL || value == ZR_NULL || cs->hasError) {
        return;
    }

    if (!ZrParser_Compiler_ValidateRuntimeProjectionValue(cs, value, location)) {
        return;
    }

    SZrTypeValue constantValue = *value;
    TZrUInt32 constantIndex = add_constant(cs, &constantValue);
    TZrInstruction inst = create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), (TZrUInt16)slot, (TZrInt32)constantIndex);
    emit_instruction(cs, inst);
    cs->lastExpressionSlot = slot;
}

static TZrBool compiler_append_callsite_cache_entry(SZrCompilerState *cs,
                                                    EZrFunctionCallSiteCacheKind kind,
                                                    TZrUInt32 instructionIndex,
                                                    TZrUInt32 memberEntryIndex,
                                                    TZrUInt32 argumentCount,
                                                    TZrUInt16 *outCacheIndex,
                                                    SZrFileRange location) {
    SZrFunctionCallSiteCacheEntry *newEntries;
    TZrSize oldCount;
    TZrSize newCount;
    TZrSize copyBytes;

    if (outCacheIndex != ZR_NULL) {
        *outCacheIndex = 0;
    }

    if (cs == ZR_NULL || cs->state == ZR_NULL || cs->state->global == ZR_NULL || cs->currentFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    oldCount = (TZrSize)cs->currentFunction->callSiteCacheLength;
    newCount = oldCount + 1u;
    if (newCount - 1u > 0xFFFFu) {
        ZrParser_Compiler_Error(cs, "Too many callsite caches for member-slot emission", location);
        return ZR_FALSE;
    }

    newEntries = (SZrFunctionCallSiteCacheEntry *)ZrCore_Memory_RawMallocWithType(
            cs->state->global,
            sizeof(SZrFunctionCallSiteCacheEntry) * newCount,
            ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if (newEntries == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to allocate member-slot callsite cache", location);
        return ZR_FALSE;
    }

    copyBytes = sizeof(SZrFunctionCallSiteCacheEntry) * oldCount;
    if (cs->currentFunction->callSiteCaches != ZR_NULL && copyBytes > 0) {
        memcpy(newEntries, cs->currentFunction->callSiteCaches, copyBytes);
        ZrCore_Memory_RawFreeWithType(cs->state->global,
                                      cs->currentFunction->callSiteCaches,
                                      sizeof(SZrFunctionCallSiteCacheEntry) * oldCount,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }

    memset(&newEntries[oldCount], 0, sizeof(SZrFunctionCallSiteCacheEntry));
    newEntries[oldCount].kind = (TZrUInt32)kind;
    newEntries[oldCount].instructionIndex = instructionIndex;
    newEntries[oldCount].memberEntryIndex = memberEntryIndex;
    newEntries[oldCount].deoptId = ZR_RUNTIME_SEMIR_DEOPT_ID_NONE;
    newEntries[oldCount].argumentCount = argumentCount;

    cs->currentFunction->callSiteCaches = newEntries;
    cs->currentFunction->callSiteCacheLength = (TZrUInt32)newCount;

    if (outCacheIndex != ZR_NULL) {
        *outCacheIndex = (TZrUInt16)oldCount;
    }
    return ZR_TRUE;
}

static TZrBool emit_member_slot_instruction(SZrCompilerState *cs,
                                            EZrInstructionCode opcode,
                                            TZrUInt32 destinationOrValueSlot,
                                            TZrUInt32 receiverSlot,
                                            TZrUInt32 memberEntryIndex,
                                            SZrFileRange location) {
    TZrUInt16 cacheIndex = 0;
    EZrFunctionCallSiteCacheKind cacheKind;
    TZrInstruction instruction;

    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    cacheKind = opcode == ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT)
                        ? ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET
                        : ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET;
    if (!compiler_append_callsite_cache_entry(cs,
                                              cacheKind,
                                              (TZrUInt32)cs->instructionCount,
                                              memberEntryIndex,
                                              0u,
                                              &cacheIndex,
                                              location)) {
        return ZR_FALSE;
    }

    instruction = create_instruction_2(opcode,
                                       ZR_COMPILE_SLOT_U16(destinationOrValueSlot),
                                       ZR_COMPILE_SLOT_U16(receiverSlot),
                                       cacheIndex);
    emit_instruction(cs, instruction);
    return !cs->hasError;
}

TZrBool emit_member_slot_get(SZrCompilerState *cs,
                             TZrUInt32 destinationSlot,
                             TZrUInt32 receiverSlot,
                             TZrUInt32 memberEntryIndex,
                             SZrFileRange location) {
    return emit_member_slot_instruction(cs,
                                        ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT),
                                        destinationSlot,
                                        receiverSlot,
                                        memberEntryIndex,
                                        location);
}

TZrBool reserve_member_slot_get_cache(SZrCompilerState *cs,
                                      TZrUInt32 memberEntryIndex,
                                      const SZrTypeMemberInfo *memberInfo,
                                      TZrUInt32 argumentCount,
                                      TZrUInt16 *outCacheIndex,
                                      SZrFileRange location) {
    if (!compiler_append_callsite_cache_entry(cs,
                                                ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET,
                                                (TZrUInt32)cs->instructionCount,
                                                memberEntryIndex,
                                                argumentCount,
                                                outCacheIndex,
                                                location)) return ZR_FALSE;
    if (memberInfo != ZR_NULL && memberInfo->isAnnounced) return ZR_TRUE;
    if (memberInfo != ZR_NULL && !memberInfo->isStatic &&
        compiler_native_call_binding_is_provider_contract(&memberInfo->callBindingFact)) {
        SZrTypePrototypeInfo *owner = find_compiler_type_prototype(cs, memberInfo->ownerTypeName);
        /* Native interfaces have no VM dispatch table. Resolve the member on
         * the concrete receiver instead of binding the interface as its class. */
        if (owner != ZR_NULL && owner->type == ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE)
            return ZR_TRUE;
    }
    if (memberInfo != ZR_NULL &&
        (memberInfo->compiledFunction != ZR_NULL ||
         memberInfo->callBindingFact.bindingKind != ZR_CALL_BINDING_NONE ||
         memberInfo->interfaceContractSlot != ZR_CALL_BINDING_SLOT_NONE)) {
        SZrTypeValue value;
        SZrFunctionCallSiteCacheEntry *entry;
        entry = &cs->currentFunction->callSiteCaches[*outCacheIndex];
        if (memberInfo->callBindingFact.bindingKind != ZR_CALL_BINDING_NONE) {
            entry->binding.contract = memberInfo->callBindingFact;
        } else {
            compiler_get_member_call_binding_fact(cs, memberInfo, &entry->binding.contract);
        }
        /* The slot follows when the class is complete; until then the site must not count as a fixed call. */
        if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_DIRECT &&
            compiler_member_dispatches_on_receiver(memberInfo) &&
            compiler_member_is_method_of_open_class(cs, memberInfo)) {
            entry->binding.contract.bindingKind = ZR_CALL_BINDING_VIRTUAL;
        }
        if (memberInfo->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE) {
            SZrTypePrototypeInfo *owner = find_compiler_type_prototype(cs, memberInfo->ownerTypeName);
            if (owner == ZR_NULL || owner->importModuleName == ZR_NULL) {
                ZrParser_Compiler_Error(cs, "Imported callable has no module identity", location);
                return ZR_FALSE;
            }
            ZrCore_Value_InitAsRawObject(cs->state, &value,
                    ZR_CAST_RAW_OBJECT_AS_SUPER(owner->importModuleName));
            /* Module ABI hashes can match across distinct modules. Persist
             * the canonical import name as well as the signature contract. */
            entry->bindingLocation.kind = ZR_CALL_BINDING_RELOCATION_VM_MODULE;
            entry->bindingLocation.targetIndex = add_constant(cs, &value);
        } else if (compiler_native_call_binding_is_provider_contract(&entry->binding.contract)) {
            (void)compiler_native_call_binding_prepare_cache(
                    entry, &entry->binding.contract, memberEntryIndex);
        } else if (memberInfo->compiledFunction != ZR_NULL) {
            TZrUInt32 constantIndex;
            ZrCore_Value_InitAsRawObject(cs->state, &value,
                    ZR_CAST_RAW_OBJECT_AS_SUPER(memberInfo->compiledFunction));
            constantIndex = add_constant(cs, &value);
            entry->bindingLocation.kind = ZR_CALL_BINDING_RELOCATION_CONSTANT;
            entry->bindingLocation.targetIndex = constantIndex;
        } else if (entry->binding.contract.bindingKind == ZR_CALL_BINDING_INTERFACE ||
                   entry->binding.contract.bindingKind == ZR_CALL_BINDING_VIRTUAL) {
            /* Abstract/interface sites have no process-local target.  Keep a
             * module relocation whose target index identifies the bound
             * descriptor; the receiver slot is resolved at invocation. */
            entry->bindingLocation.kind = ZR_CALL_BINDING_RELOCATION_MODULE;
            entry->bindingLocation.targetIndex = memberEntryIndex;
        }
        if (memberEntryIndex == ZR_PARSER_MEMBER_ID_NONE) {
            entry->binding.contract.bindingKind = ZR_CALL_BINDING_DIRECT;
            entry->binding.contract.dispatchSlot = ZR_CALL_BINDING_SLOT_NONE;
        }
    }
    return !cs->hasError;
}

TZrBool reserve_meta_call_binding_cache(SZrCompilerState *cs,
                                        TZrUInt32 memberEntryIndex,
                                        const SZrTypeMemberInfo *memberInfo,
                                        TZrUInt32 argumentCount,
                                        TZrUInt16 *outCacheIndex,
                                        SZrFileRange location) {
    SZrFunctionCallSiteCacheEntry *entry;

    /* Virtual @call lives in the receiver's meta table, outside the ordinary
     * descriptor slots. Resolve it through the runtime meta cache; the base
     * declaration may be all that is compiled while a derived body is built. */
    if (compiler_member_dispatches_on_receiver(memberInfo)) {
        return compiler_append_callsite_cache_entry(cs,
                ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL,
                (TZrUInt32)cs->instructionCount, memberEntryIndex,
                argumentCount, outCacheIndex, location);
    }

    /* Reuse the same contract construction as a bound member call.  META_CALL
     * has a distinct cache kind because the interpreter prepares the callable
     * from the receiver slot before entering the call frame. */
    if (!reserve_member_slot_get_cache(cs,
                                       memberEntryIndex,
                                       memberInfo,
                                       argumentCount,
                                       outCacheIndex,
                                       location)) {
        return ZR_FALSE;
    }
    if (cs == ZR_NULL || cs->currentFunction == ZR_NULL || outCacheIndex == ZR_NULL ||
        *outCacheIndex >= cs->currentFunction->callSiteCacheLength) {
        return ZR_FALSE;
    }
    entry = &cs->currentFunction->callSiteCaches[*outCacheIndex];
    entry->kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL;
    entry->binding.contract.operation = ZR_CALL_BINDING_OPERATION_META;
    return !cs->hasError;
}

TZrBool emit_known_vm_member_call_cached(SZrCompilerState *cs,
                                         TZrUInt32 destinationSlot,
                                         TZrUInt16 cacheIndex,
                                         SZrFileRange location) {
    TZrInstruction instruction;

    ZR_UNUSED_PARAMETER(location);

    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    instruction = create_instruction_2(ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL),
                                       ZR_COMPILE_SLOT_U16(destinationSlot),
                                       cacheIndex,
                                       0u);
    emit_instruction(cs, instruction);
    return !cs->hasError;
}

TZrBool compiler_record_known_call_binding(SZrCompilerState *cs,
        const SZrTypeMemberInfo *memberInfo, TZrUInt32 argumentCount, SZrFileRange location) {
    TZrUInt16 cacheIndex;
    /* Imported instance methods carry their owner/receiver contract on the
     * bound GET_MEMBER_SLOT. A second static call binding would lose it. */
    if (memberInfo != ZR_NULL && !memberInfo->isStatic &&
        memberInfo->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE)
        return ZR_TRUE;
    /* The callable was loaded from the receiver, or from the base class for
     * super.name(). A fixed target would replace an override with it. */
    if (compiler_member_dispatches_on_receiver(memberInfo)) return ZR_TRUE;
    if (memberInfo == ZR_NULL ||
        (memberInfo->callBindingLocationKind != ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
         !compiler_native_call_binding_is_provider_contract(&memberInfo->callBindingFact) &&
         (memberInfo->compiledFunction == ZR_NULL || memberInfo->compiledFunction->closureValueLength != 0u)))
        return ZR_TRUE;
    if (!reserve_member_slot_get_cache(cs, ZR_PARSER_MEMBER_ID_NONE, memberInfo,
                                      argumentCount, &cacheIndex, location)) return ZR_FALSE;
    cs->currentFunction->callSiteCaches[cacheIndex].kind = ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL;
    /* An explicitly selected super meta method is loaded as a function
     * constant. Its invocation uses CALL, even though the declaration is @call. */
    cs->currentFunction->callSiteCaches[cacheIndex].binding.contract.operation = ZR_CALL_BINDING_OPERATION_CALL;
    return ZR_TRUE;
}


TZrBool emit_known_native_member_call_cached(SZrCompilerState *cs,
                                             TZrUInt32 destinationSlot,
                                             TZrUInt16 cacheIndex,
                                             TZrUInt32 argumentCount,
                                             SZrFileRange location) {
    TZrInstruction instruction;

    ZR_UNUSED_PARAMETER(location);

    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    instruction = create_instruction_2(ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL),
                                       ZR_COMPILE_SLOT_U16(destinationSlot),
                                       cacheIndex,
                                       ZR_COMPILE_SLOT_U16(argumentCount));
    emit_instruction(cs, instruction);
    return !cs->hasError;
}

TZrBool emit_member_slot_set(SZrCompilerState *cs,
                             TZrUInt32 valueSlot,
                             TZrUInt32 receiverSlot,
                             TZrUInt32 memberEntryIndex,
                             SZrFileRange location) {
    return emit_member_slot_instruction(cs,
                                        ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT),
                                        valueSlot,
                                        receiverSlot,
                                        memberEntryIndex,
                                        location);
}

TZrBool emit_member_slot_set_null(SZrCompilerState *cs,
                                  TZrUInt32 receiverSlot,
                                  TZrUInt32 memberEntryIndex,
                                  SZrFileRange location) {
    TZrUInt16 cacheIndex = 0;
    TZrInstruction instruction;

    if (cs == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    if (!compiler_append_callsite_cache_entry(cs,
                                              ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET,
                                              (TZrUInt32)cs->instructionCount,
                                              memberEntryIndex,
                                              0u,
                                              &cacheIndex,
                                              location)) {
        return ZR_FALSE;
    }

    instruction = create_instruction_2(ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT_NULL),
                                       0u,
                                       ZR_COMPILE_SLOT_U16(receiverSlot),
                                       cacheIndex);
    emit_instruction(cs, instruction);
    return !cs->hasError;
}

TZrBool resolve_declared_field_member_access(SZrCompilerState *cs,
                                             SZrString *ownerTypeName,
                                             SZrString *memberName,
                                             SZrString **outFieldTypeName,
                                             TZrBool *outIsStatic,
                                             EZrOwnershipQualifier *outOwnershipQualifier) {
    SZrTypeMemberInfo *memberInfo;
    SZrAstNode *typeDecl;
    SZrAstNodeArray *members = ZR_NULL;

    if (outFieldTypeName != ZR_NULL) {
        *outFieldTypeName = ZR_NULL;
    }
    if (outIsStatic != ZR_NULL) {
        *outIsStatic = ZR_FALSE;
    }
    if (outOwnershipQualifier != ZR_NULL) {
        *outOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    }
    if (cs == ZR_NULL || ownerTypeName == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    memberInfo = find_compiler_type_member(cs, ownerTypeName, memberName);
    if (memberInfo != ZR_NULL &&
        (memberInfo->memberType == ZR_AST_STRUCT_FIELD || memberInfo->memberType == ZR_AST_CLASS_FIELD)) {
        if (outFieldTypeName != ZR_NULL) {
            *outFieldTypeName = memberInfo->fieldTypeName;
        }
        if (outIsStatic != ZR_NULL) {
            *outIsStatic = memberInfo->isStatic;
        }
        if (outOwnershipQualifier != ZR_NULL) {
            *outOwnershipQualifier = memberInfo->ownershipQualifier;
        }
        return ZR_TRUE;
    }

    typeDecl = find_type_declaration(cs, ownerTypeName);
    if (typeDecl == ZR_NULL) {
        return ZR_FALSE;
    }

    if (typeDecl->type == ZR_AST_CLASS_DECLARATION) {
        members = typeDecl->data.classDeclaration.members;
    } else if (typeDecl->type == ZR_AST_STRUCT_DECLARATION) {
        members = typeDecl->data.structDeclaration.members;
    }
    if (members == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < members->count; index++) {
        SZrAstNode *memberNode = members->nodes[index];

        if (memberNode == ZR_NULL) {
            continue;
        }

        if (memberNode->type == ZR_AST_CLASS_FIELD) {
            SZrClassField *field = &memberNode->data.classField;
            if (field->name == ZR_NULL || field->name->name == ZR_NULL ||
                !ZrCore_String_Equal(field->name->name, memberName)) {
                continue;
            }
            if (outFieldTypeName != ZR_NULL && field->typeInfo != ZR_NULL) {
                *outFieldTypeName = extract_type_name_string(cs, field->typeInfo);
            }
            if (outIsStatic != ZR_NULL) {
                *outIsStatic = field->isStatic;
            }
            return ZR_TRUE;
        }

        if (memberNode->type == ZR_AST_STRUCT_FIELD) {
            SZrStructField *field = &memberNode->data.structField;
            if (field->name == ZR_NULL || field->name->name == ZR_NULL ||
                !ZrCore_String_Equal(field->name->name, memberName)) {
                continue;
            }
            if (outFieldTypeName != ZR_NULL && field->typeInfo != ZR_NULL) {
                *outFieldTypeName = extract_type_name_string(cs, field->typeInfo);
            }
            if (outIsStatic != ZR_NULL) {
                *outIsStatic = field->isStatic;
            }
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool compiler_type_member_emits_runtime_descriptor(const SZrTypeMemberInfo *memberInfo) {
    if (memberInfo == ZR_NULL || memberInfo->isMetaMethod) {
        return ZR_FALSE;
    }

    switch (memberInfo->memberType) {
        case ZR_AST_STRUCT_FIELD:
        case ZR_AST_CLASS_FIELD:
        case ZR_AST_STRUCT_METHOD:
        case ZR_AST_CLASS_METHOD:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}


static TZrBool compiler_resolve_type_member_runtime_descriptor_binding(SZrCompilerState *cs,
                                                                       const SZrTypeMemberInfo *memberInfo,
                                                                       TZrUInt32 *outPrototypeIndex,
                                                                       TZrUInt32 *outDescriptorIndex) {
    SZrString *ownerTypeName;
    SZrTypePrototypeInfo *prototypeInfo;
    TZrUInt32 serializedPrototypeIndex = 0u;

    if (outPrototypeIndex != ZR_NULL) {
        *outPrototypeIndex = 0u;
    }
    if (outDescriptorIndex != ZR_NULL) {
        *outDescriptorIndex = 0u;
    }

    if (cs == ZR_NULL || memberInfo == ZR_NULL || !compiler_type_member_emits_runtime_descriptor(memberInfo)) {
        return ZR_FALSE;
    }

    ownerTypeName = memberInfo->ownerTypeName != ZR_NULL
                            ? memberInfo->ownerTypeName
                            : memberInfo->baseDefinitionOwnerTypeName;
    if (ownerTypeName == ZR_NULL) {
        return ZR_FALSE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, ownerTypeName);
    /* The members of an unfinished type do not have their final places. */
    if (prototypeInfo == ZR_NULL || prototypeInfo->buildState != ZR_TYPE_BUILD_COMPLETE) {
        return ZR_FALSE;
    }

    for (TZrUInt32 prototypeIndex = 0u; prototypeIndex < (TZrUInt32)cs->typePrototypes.length; prototypeIndex++) {
        SZrTypePrototypeInfo *candidatePrototype =
                (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, prototypeIndex);

        if (!compiler_type_prototype_serializes_to_runtime(cs, candidatePrototype)) {
            continue;
        }

        if (candidatePrototype != prototypeInfo) {
            serializedPrototypeIndex++;
            continue;
        }

        {
            TZrUInt32 descriptorIndex = 0u;

            if (!compiler_type_prototype_serializes_to_runtime(cs, prototypeInfo)) {
                return ZR_FALSE;
            }

            for (TZrUInt32 memberIndex = 0u; memberIndex < (TZrUInt32)prototypeInfo->members.length; memberIndex++) {
                SZrTypeMemberInfo *candidateMember =
                        (SZrTypeMemberInfo *)ZrCore_Array_Get(&prototypeInfo->members, memberIndex);

                if (candidateMember->memberType == ZR_AST_PROPERTY_DECLARATION) {
                    /* The runtime also has an entry for a property with accessors that have a body. */
                    if (prototypeInfo->type != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE) {
                        descriptorIndex++;
                    }
                    continue;
                }
                if (!compiler_type_member_emits_runtime_descriptor(candidateMember)) {
                    continue;
                }
                if (candidateMember == memberInfo ||
                    (memberInfo->symbolId != ZR_SEMANTIC_ID_INVALID &&
                     candidateMember->symbolId == memberInfo->symbolId) ||
                    (memberInfo->metadataToken != 0u &&
                     candidateMember->metadataToken == memberInfo->metadataToken &&
                     candidateMember->signatureHash == memberInfo->signatureHash)) {
                    if (outPrototypeIndex != ZR_NULL) {
                        *outPrototypeIndex = serializedPrototypeIndex;
                    }
                    if (outDescriptorIndex != ZR_NULL) {
                        *outDescriptorIndex = descriptorIndex;
                    }
                    return ZR_TRUE;
                }

                descriptorIndex++;
            }
        }

        return ZR_FALSE;
    }

    return ZR_FALSE;
}

TZrUInt32 compiler_get_or_add_member_entry_for_type_member(SZrCompilerState *cs,
                                                           SZrString *memberName,
                                                           const SZrTypeMemberInfo *memberInfo,
                                                           TZrUInt8 flags) {
    TZrUInt32 prototypeIndex = 0u;
    TZrUInt32 descriptorIndex = 0u;
    TZrUInt8 effectiveFlags = flags;

    if (memberInfo != ZR_NULL && memberInfo->isStatic) {
        effectiveFlags |= ZR_FUNCTION_MEMBER_ENTRY_FLAG_STATIC_ACCESSOR;
    }

    /* A module exports an overload of a function under the name of its variable. */
    if (memberInfo != ZR_NULL && memberInfo->isStatic && memberInfo->baseDefinitionName != ZR_NULL &&
        memberName != ZR_NULL && memberInfo->callBindingLocationKind == ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
        strchr(ZrCore_String_GetNativeString(memberInfo->baseDefinitionName), '#') != ZR_NULL) {
        memberName = memberInfo->baseDefinitionName;
    }

    /* An announced member has no function yet, so its site finds it by name. */
    if (memberInfo != ZR_NULL && !memberInfo->isAnnounced &&
        compiler_resolve_type_member_runtime_descriptor_binding(cs,
                                                                memberInfo,
                                                                &prototypeIndex,
                                                                &descriptorIndex)) {
        return compiler_get_or_add_member_entry_bound_with_flags(cs,
                                                                 memberName,
                                                                 prototypeIndex,
                                                                 descriptorIndex,
                                                                 effectiveFlags);
    }

    if (memberInfo != ZR_NULL && memberInfo->isAnnounced && memberName != ZR_NULL && memberInfo->name != ZR_NULL &&
        memberInfo->memberType == ZR_AST_CLASS_METHOD && ZrCore_String_Equal(memberInfo->name, memberName)) {
        SZrString *runtimeName = compiler_runtime_method_name(cs, memberInfo);
        const TZrUInt32 virtualFlags = ZR_DECLARATION_MODIFIER_VIRTUAL | ZR_DECLARATION_MODIFIER_OVERRIDE |
                                       ZR_DECLARATION_MODIFIER_ABSTRACT;

        /* The method of a derived class has another name, so it would not be found. */
        if (!ZrCore_String_Equal(runtimeName, memberName) && (memberInfo->modifierFlags & virtualFlags) != 0u) {
            ZrParser_Compiler_Error(cs, "An overloaded virtual method can only be called below its declaration",
                                    memberInfo->declarationNode != ZR_NULL ? memberInfo->declarationNode->location
                                                                           : (SZrFileRange){0});
            return ZR_PARSER_MEMBER_ID_NONE;
        }
        memberName = runtimeName;
    }
    return compiler_get_or_add_member_entry_with_flags(cs, memberName, effectiveFlags);
}

static EZrOwnershipBuiltinKind resolve_construct_expression_builtin_kind(
        const SZrConstructExpression *constructExpr) {
    return constructExpr != ZR_NULL
                   ? constructExpr->builtinKind
                   : ZR_OWNERSHIP_BUILTIN_KIND_NONE;
}

TZrBool construct_expression_is_ownership_builtin(const SZrConstructExpression *constructExpr) {
    return constructExpr != ZR_NULL &&
           !constructExpr->isNew &&
           resolve_construct_expression_builtin_kind(constructExpr) != ZR_OWNERSHIP_BUILTIN_KIND_NONE;
}

EZrInstructionCode compiler_ownership_builtin_opcode_from_kind(EZrOwnershipBuiltinKind builtinKind) {
    switch (builtinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE:
            return ZR_INSTRUCTION_ENUM(OWN_UNIQUE);
        case ZR_OWNERSHIP_BUILTIN_KIND_BORROW:
            return ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED);
        case ZR_OWNERSHIP_BUILTIN_KIND_LOAN:
            return ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT);
        case ZR_OWNERSHIP_BUILTIN_KIND_SHARE:
            return ZR_INSTRUCTION_ENUM(OWN_SHARE);
        case ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE:
            return ZR_INSTRUCTION_ENUM(OWN_DEGRADE);
        case ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC:
            return ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX);
        case ZR_OWNERSHIP_BUILTIN_KIND_WAKE:
            return ZR_INSTRUCTION_ENUM(OWN_WAKE);
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            return ZR_INSTRUCTION_ENUM(OWN_DROP);
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        default:
            return ZR_INSTRUCTION_ENUM(ENUM_MAX);
    }
}

static const TZrChar *compile_ownership_builtin_operand_error_message(EZrOwnershipBuiltinKind builtinKind) {
    switch (builtinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_SHARE:
            return "share(owner) requires a Unique owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE:
            return "degrade(shared) requires a Shared owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_LOAN:
            return "A mutable reference requires a Unique owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_WAKE:
            return "wake(weak) requires a Weak owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            return "drop(owner) requires a Unique, Shared, or Weak owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC:
            return "intoGc(owner) requires a Unique<T> resource owner";
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        case ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE:
        case ZR_OWNERSHIP_BUILTIN_KIND_BORROW:
        default:
            return ZR_NULL;
    }
}

static TZrBool compile_ownership_builtin_operand_matches_qualifier(EZrOwnershipBuiltinKind builtinKind,
                                                                   EZrOwnershipQualifier qualifier) {
    switch (builtinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_SHARE:
        case ZR_OWNERSHIP_BUILTIN_KIND_LOAN:
        case ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC:
            return qualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE;
        case ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE:
            return qualifier == ZR_OWNERSHIP_QUALIFIER_SHARED;
        case ZR_OWNERSHIP_BUILTIN_KIND_WAKE:
            return qualifier == ZR_OWNERSHIP_QUALIFIER_WEAK;
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            return qualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE ||
                   qualifier == ZR_OWNERSHIP_QUALIFIER_SHARED ||
                   qualifier == ZR_OWNERSHIP_QUALIFIER_WEAK;
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        case ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE:
        case ZR_OWNERSHIP_BUILTIN_KIND_BORROW:
        default:
            return ZR_TRUE;
    }
}

static TZrBool validate_ownership_builtin_operand_expression(SZrCompilerState *cs,
                                                             const SZrConstructExpression *constructExpr,
                                                             SZrFileRange errorLocation) {
    EZrOwnershipBuiltinKind builtinKind;
    SZrInferredType inferredType;
    const TZrChar *errorMessage;
    TZrBool success;

    if (cs == ZR_NULL || constructExpr == ZR_NULL) {
        return ZR_FALSE;
    }

    builtinKind = resolve_construct_expression_builtin_kind(constructExpr);
    errorMessage = compile_ownership_builtin_operand_error_message(builtinKind);
    if (errorMessage == ZR_NULL) {
        return ZR_TRUE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    success = ZrParser_ExpressionType_Infer(cs, constructExpr->target, &inferredType);
    if (!success) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_FALSE;
    }

    if (!compile_ownership_builtin_operand_matches_qualifier(builtinKind, inferredType.ownershipQualifier)) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        ZrParser_Compiler_Error(cs, errorMessage, errorLocation);
        return ZR_FALSE;
    }

    ZrParser_InferredType_Free(cs->state, &inferredType);
    return ZR_TRUE;
}

TZrBool compile_ownership_builtin_expression(SZrCompilerState *cs,
                                             SZrConstructExpression *constructExpr,
                                             TZrUInt32 targetSlot,
                                             SZrFileRange location) {
    EZrOwnershipBuiltinKind builtinKind;
    TZrUInt32 resultSlot;
    TZrUInt32 argumentSlot;
    TZrBool shouldResetTemporaryArgument = ZR_FALSE;
    TZrBool shouldUseDirectIdentifier = ZR_FALSE;
    TZrBool shouldResetConsumedIdentifier = ZR_FALSE;

    if (cs == ZR_NULL || constructExpr == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    builtinKind = resolve_construct_expression_builtin_kind(constructExpr);
    if (builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
        builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN) {
        ZrParser_Compiler_Error(cs, "Unsupported ownership builtin expression", location);
        return ZR_FALSE;
    }

    if (!validate_ownership_builtin_operand_expression(cs,
                                                       constructExpr,
                                                       constructExpr->target != ZR_NULL ? constructExpr->target->location : location)) {
        return ZR_FALSE;
    }

    resultSlot = targetSlot;
    if (resultSlot == ZR_PARSER_SLOT_NONE) {
        resultSlot = allocate_stack_slot(cs);
    } else if (cs->stackSlotCount <= (TZrSize)resultSlot) {
        cs->stackSlotCount = (TZrSize)resultSlot + 1u;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }

    if (builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_DROP) {
        TZrUInt32 sourceSlot;

        if (constructExpr->target == ZR_NULL || constructExpr->target->type != ZR_AST_IDENTIFIER_LITERAL) {
            ZrParser_Compiler_Error(cs,
                                    "drop() currently requires a local identifier binding",
                                    location);
            return ZR_FALSE;
        }

        sourceSlot = find_local_var_with_context(
                cs,
                constructExpr->target->data.identifier.name,
                constructExpr->target->data.identifier.syntaxContext);
        if (sourceSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs,
                                    "drop() currently only supports local identifier bindings",
                                    location);
            return ZR_FALSE;
        }

        if (!compiler_semantic_ir_lower_ownership(
                    cs,
                    builtinKind,
                    sourceSlot,
                    resultSlot,
                    constructExpr->target,
                    location)) {
            ZrParser_Compiler_Error(
                    cs,
                    "Failed to lower ownership through pre-execution Semantic IR",
                    location);
            return ZR_FALSE;
        }
        collapse_stack_to_slot(cs, resultSlot);
        return ZR_TRUE;
    }

    shouldResetConsumedIdentifier =
            (builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_SHARE ||
             builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_LOAN ||
             builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC) &&
            constructExpr->target != ZR_NULL &&
            constructExpr->target->type == ZR_AST_IDENTIFIER_LITERAL &&
            infer_expression_ownership_qualifier_local(cs, constructExpr->target) ==
                    ZR_OWNERSHIP_QUALIFIER_UNIQUE;
    shouldUseDirectIdentifier =
            constructExpr->target != ZR_NULL &&
            constructExpr->target->type == ZR_AST_IDENTIFIER_LITERAL &&
            (builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_BORROW ||
             builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE ||
             builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_WAKE ||
             shouldResetConsumedIdentifier);

    if (shouldUseDirectIdentifier) {
        argumentSlot = find_local_var_with_context(
                cs,
                constructExpr->target->data.identifier.name,
                constructExpr->target->data.identifier.syntaxContext);
        if (argumentSlot == ZR_PARSER_SLOT_NONE) {
            ZrParser_Compiler_Error(cs,
                                    "Failed to resolve ownership source binding",
                                    location);
            return ZR_FALSE;
        }
    } else {
        argumentSlot = allocate_stack_slot(cs);
        if (compile_expression_into_slot(cs, constructExpr->target, argumentSlot) == ZR_PARSER_SLOT_NONE) {
            return ZR_FALSE;
        }
        shouldResetTemporaryArgument =
                builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE ||
                builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_WAKE;
    }

    if (!compiler_semantic_ir_lower_ownership(
                cs,
                builtinKind,
                argumentSlot,
                resultSlot,
                constructExpr->target,
                location)) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to lower ownership through pre-execution Semantic IR",
                location);
        return ZR_FALSE;
    }
    if (shouldResetTemporaryArgument) {
        emit_instruction(
                cs,
                create_instruction_0(
                        ZR_INSTRUCTION_ENUM(RESET_STACK_NULL),
                        (TZrUInt16)argumentSlot));
    }
    collapse_stack_to_slot(cs, resultSlot);
    if (shouldResetConsumedIdentifier) {
        if (!emit_null_reset_to_identifier_binding_local_with_context(
                    cs,
                    constructExpr->target->data.identifier.name,
                    constructExpr->target->data.identifier.syntaxContext,
                    location)) {
            ZrParser_Compiler_Error(cs,
                                     "Failed to reset consumed ownership source binding",
                                     location);
            return ZR_FALSE;
        }
        cs->lastExpressionSlot = resultSlot;
    }
    return ZR_TRUE;
}

TZrBool wrap_constructed_result_with_ownership_builtin(SZrCompilerState *cs,
                                                       SZrConstructExpression *constructExpr,
                                                       TZrUInt32 targetSlot,
                                                       SZrAstNode *constructNode,
                                                       SZrFileRange location) {
    EZrOwnershipBuiltinKind builtinKind;
    TZrUInt32 constructedSlot;
    TZrUInt32 resultSlot;
    TZrUInt32 argumentSlot;

    if (cs == ZR_NULL || constructExpr == ZR_NULL || constructNode == ZR_NULL ||
        cs->hasError || cs->stackSlotCount == 0) {
        return ZR_FALSE;
    }

    builtinKind = resolve_construct_expression_builtin_kind(constructExpr);
    if (builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
        builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN) {
        ZrParser_Compiler_Error(cs, "Unsupported ownership construct wrapper", location);
        return ZR_FALSE;
    }

    constructedSlot = cs->lastExpressionSlot != ZR_PARSER_SLOT_NONE
                              ? cs->lastExpressionSlot
                              : (TZrUInt32)(cs->stackSlotCount - 1);
    if (targetSlot != ZR_PARSER_SLOT_NONE) {
        resultSlot = targetSlot;
        argumentSlot = constructedSlot;
    } else {
        resultSlot = constructedSlot;
        argumentSlot = allocate_stack_slot(cs);
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)argumentSlot,
                                              (TZrInt32)resultSlot));
    }

    if (!compiler_semantic_ir_lower_constructed_ownership(
                cs,
                builtinKind,
                argumentSlot,
                resultSlot,
                constructNode,
                location)) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to lower ownership construct through pre-execution Semantic IR",
                location);
        return ZR_FALSE;
    }
    collapse_stack_to_slot(cs, resultSlot);
    return ZR_TRUE;
}

static TZrBool zr_string_equals_cstr_local(SZrString *value, const TZrChar *literal) {
    TZrNativeString nativeValue;

    if (value == ZR_NULL || literal == ZR_NULL) {
        return ZR_FALSE;
    }

    nativeValue = ZrCore_String_GetNativeString(value);
    return nativeValue != ZR_NULL && strcmp(nativeValue, literal) == 0;
}

TZrBool compiler_is_super_identifier_node(SZrAstNode *node) {
    return node != ZR_NULL &&
           node->type == ZR_AST_IDENTIFIER_LITERAL &&
           zr_string_equals_cstr_local(node->data.identifier.name, "super");
}

TZrBool compiler_resolve_super_member_context(SZrCompilerState *cs,
                                              SZrFileRange location,
                                              SZrString **outSuperTypeName,
                                              TZrUInt32 *outReceiverSlot,
                                              EZrOwnershipQualifier *outReceiverOwnershipQualifier) {
    SZrString *thisName;
    TZrUInt32 receiverSlot = ZR_PARSER_SLOT_NONE;
    EZrOwnershipQualifier receiverQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;

    if (outSuperTypeName != ZR_NULL) {
        *outSuperTypeName = ZR_NULL;
    }
    if (outReceiverSlot != ZR_NULL) {
        *outReceiverSlot = ZR_PARSER_SLOT_NONE;
    }
    if (outReceiverOwnershipQualifier != ZR_NULL) {
        *outReceiverOwnershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
    }

    if (cs == ZR_NULL) {
        return ZR_FALSE;
    }

    if (cs->currentTypePrototypeInfo == ZR_NULL || cs->currentTypePrototypeInfo->extendsTypeName == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "super.member requires a direct base class",
                                location);
        return ZR_FALSE;
    }

    if (cs->currentFunctionNode == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "super.member is only valid inside instance methods, property accessors, or non-constructor meta methods",
                                location);
        return ZR_FALSE;
    }

    switch (cs->currentFunctionNode->type) {
        case ZR_AST_CLASS_METHOD:
            if (cs->currentFunctionNode->data.classMethod.isStatic) {
                ZrParser_Compiler_Error(cs,
                                        "super.member is not available inside static methods",
                                        location);
                return ZR_FALSE;
            }
            receiverQualifier =
                    get_implicit_this_ownership_qualifier(get_member_receiver_qualifier(cs->currentFunctionNode));
            break;

        case ZR_AST_CLASS_PROPERTY:
            if (cs->currentFunctionNode->data.classProperty.isStatic) {
                ZrParser_Compiler_Error(cs,
                                        "super.member is not available inside static property accessors",
                                        location);
                return ZR_FALSE;
            }
            break;

        case ZR_AST_PROPERTY_DECLARATION:
            if (cs->currentFunctionNode->data.propertyDeclaration.isStatic) {
                ZrParser_Compiler_Error(cs,
                                        "super.member is not available inside static property accessors",
                                        location);
                return ZR_FALSE;
            }
            break;

        case ZR_AST_CLASS_META_FUNCTION:
            if (cs->currentFunctionNode->data.classMetaFunction.isStatic) {
                ZrParser_Compiler_Error(cs,
                                        "super.member is not available inside static meta methods",
                                        location);
                return ZR_FALSE;
            }
            if (cs->currentFunctionNode->data.classMetaFunction.meta != ZR_NULL &&
                zr_string_equals_cstr_local(cs->currentFunctionNode->data.classMetaFunction.meta->name,
                                            "constructor")) {
                ZrParser_Compiler_Error(cs,
                                        "super.member is not available inside constructors; use super(...) for constructor chaining",
                                        location);
                return ZR_FALSE;
            }
            break;

        default:
            ZrParser_Compiler_Error(cs,
                                    "super.member is only valid inside instance methods, property accessors, or non-constructor meta methods",
                                    location);
            return ZR_FALSE;
    }

    thisName = ZrCore_String_CreateFromNative(cs->state, "this");
    if (thisName == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to allocate implicit receiver binding for super.member", location);
        return ZR_FALSE;
    }

    receiverSlot = find_local_var(cs, thisName);
    if (receiverSlot == ZR_PARSER_SLOT_NONE) {
        ZrParser_Compiler_Error(cs,
                                "super.member requires an implicit instance receiver",
                                location);
        return ZR_FALSE;
    }

    if (outSuperTypeName != ZR_NULL) {
        *outSuperTypeName = cs->currentTypePrototypeInfo->extendsTypeName;
    }
    if (outReceiverSlot != ZR_NULL) {
        *outReceiverSlot = receiverSlot;
    }
    if (outReceiverOwnershipQualifier != ZR_NULL) {
        *outReceiverOwnershipQualifier = receiverQualifier;
    }
    return ZR_TRUE;
}

TZrBool emit_member_function_constant_to_slot(SZrCompilerState *cs,
                                              TZrUInt32 targetSlot,
                                              const SZrTypeMemberInfo *memberInfo,
                                              SZrFileRange location) {
    SZrTypeValue functionValue;
    TZrUInt32 constantIndex;

    if (cs == ZR_NULL || memberInfo == ZR_NULL) {
        return ZR_FALSE;
    }

    if (memberInfo->compiledFunction == ZR_NULL) {
        ZrParser_Compiler_Error(cs,
                                "Failed to bind base meta member for super dispatch",
                                location);
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(cs->state,
                                 &functionValue,
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(memberInfo->compiledFunction));
    constantIndex = add_constant(cs, &functionValue);
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                                          (TZrUInt16)targetSlot,
                                          (TZrInt32)constantIndex));
    return !cs->hasError;
}

TZrBool emit_super_accessor_call_from_prototype(SZrCompilerState *cs,
                                                TZrUInt32 prototypeSlot,
                                                TZrUInt32 receiverSlot,
                                                SZrString *accessorName,
                                                const TZrUInt32 *argumentSlots,
                                                TZrUInt32 argumentCount,
                                                SZrFileRange location) {
    TZrUInt32 memberId;
    TZrUInt32 receiverArgSlot;

    if (cs == ZR_NULL || accessorName == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    memberId = compiler_get_or_add_member_entry(cs, accessorName);
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs,
                                "Failed to register base accessor symbol for super dispatch",
                                location);
        return ZR_FALSE;
    }

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER),
                                          (TZrUInt16)prototypeSlot,
                                          (TZrUInt16)prototypeSlot,
                                          (TZrUInt16)memberId));

    receiverArgSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                          (TZrUInt16)receiverArgSlot,
                                          (TZrInt32)receiverSlot));

    for (TZrUInt32 index = 0; index < argumentCount; index++) {
        TZrUInt32 copiedArgSlot = allocate_stack_slot(cs);
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)copiedArgSlot,
                                              (TZrInt32)argumentSlots[index]));
    }

    emit_instruction(cs,
                     create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL),
                                          (TZrUInt16)prototypeSlot,
                                          (TZrUInt16)prototypeSlot,
                                          (TZrUInt16)(argumentCount + 1)));
    collapse_stack_to_slot(cs, prototypeSlot);
    return !cs->hasError;
}

TZrBool receiver_ownership_can_call_member_local(EZrOwnershipQualifier receiverQualifier,
                                                        EZrOwnershipQualifier memberQualifier) {
    switch (receiverQualifier) {
        case ZR_OWNERSHIP_QUALIFIER_NONE:
            return ZR_TRUE;
        case ZR_OWNERSHIP_QUALIFIER_WEAK:
            return memberQualifier == ZR_OWNERSHIP_QUALIFIER_WEAK;
        case ZR_OWNERSHIP_QUALIFIER_SHARED:
            return memberQualifier == ZR_OWNERSHIP_QUALIFIER_SHARED ||
                   memberQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED;
        case ZR_OWNERSHIP_QUALIFIER_UNIQUE:
            return memberQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED;
        case ZR_OWNERSHIP_QUALIFIER_LOANED:
            return memberQualifier == ZR_OWNERSHIP_QUALIFIER_LOANED ||
                   memberQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED;
        case ZR_OWNERSHIP_QUALIFIER_BORROWED:
            return memberQualifier == ZR_OWNERSHIP_QUALIFIER_BORROWED;
        default:
            return ZR_FALSE;
    }
}

const TZrChar *receiver_ownership_call_error_local(EZrOwnershipQualifier receiverQualifier) {
    switch (receiverQualifier) {
        case ZR_OWNERSHIP_QUALIFIER_WEAK:
            return "Weak-owned receivers must be woken before calling methods that require a strong owner";
        case ZR_OWNERSHIP_QUALIFIER_SHARED:
            return "Shared-owned receivers can only call shared or readonly-reference methods";
        case ZR_OWNERSHIP_QUALIFIER_UNIQUE:
            return "Unique-owned receivers can only call readonly-reference methods through this path";
        case ZR_OWNERSHIP_QUALIFIER_LOANED:
            return "Mutable-reference receivers can only call reference-compatible methods";
        case ZR_OWNERSHIP_QUALIFIER_BORROWED:
            return "Readonly-reference receivers can only call readonly-reference methods";
        case ZR_OWNERSHIP_QUALIFIER_NONE:
        default:
            return "Receiver ownership qualifier is not compatible with this method";
    }
}

EZrOwnershipQualifier infer_expression_ownership_qualifier_local(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType inferredType;
    EZrOwnershipQualifier qualifier = ZR_OWNERSHIP_QUALIFIER_NONE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_OWNERSHIP_QUALIFIER_NONE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, node, &inferredType)) {
        qualifier = inferredType.ownershipQualifier;
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return qualifier;
}

TZrBool emit_null_reset_to_identifier_binding_local(SZrCompilerState *cs,
                                                    SZrString *name,
                                                    SZrFileRange location) {
    return emit_null_reset_to_identifier_binding_local_with_context(
            cs, name, ZrParser_SyntaxContext_Root(), location);
}

TZrBool emit_null_reset_to_identifier_binding_local_with_context(
        SZrCompilerState *cs,
        SZrString *name,
        SZrSyntaxContext syntaxContext,
        SZrFileRange location) {
    SZrTypeValue nullValue;
    TZrUInt32 nullSlot;
    TZrUInt32 localVarIndex;
    TZrUInt32 closureVarIndex;

    if (cs == ZR_NULL || name == ZR_NULL || cs->hasError) {
        return ZR_FALSE;
    }

    nullSlot = allocate_stack_slot(cs);
    ZrCore_Value_ResetAsNull(&nullValue);
    emit_constant_to_slot_local(cs, nullSlot, &nullValue, location);

    localVarIndex = find_local_var_with_context(cs, name, syntaxContext);
    if (localVarIndex != ZR_PARSER_SLOT_NONE) {
        emit_instruction(cs,
                         create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                              (TZrUInt16)localVarIndex,
                                              (TZrInt32)nullSlot));
        ZrParser_Compiler_TrimStackBy(cs, 1);
        return ZR_TRUE;
    }

    closureVarIndex = find_closure_var_with_context(cs, name, syntaxContext);
    if (closureVarIndex != ZR_PARSER_INDEX_NONE) {
        SZrFunctionClosureVariable *closureVar =
                (SZrFunctionClosureVariable *)ZrCore_Array_Get(&cs->closureVars, closureVarIndex);
        if (closureVar != ZR_NULL && closureVar->inStack) {
            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(SETUPVAL),
                                                  (TZrUInt16)nullSlot,
                                                  (TZrUInt16)closureVarIndex,
                                                  0));
        } else {
            emit_instruction(cs,
                             create_instruction_2(ZR_INSTRUCTION_ENUM(SET_CLOSURE),
                                                  (TZrUInt16)nullSlot,
                                                  (TZrUInt16)closureVarIndex,
                                                  0));
        }
        ZrParser_Compiler_TrimStackBy(cs, 1);
        return ZR_TRUE;
    }

    ZrParser_Compiler_TrimStackBy(cs, 1);
    return ZR_FALSE;
}

static TZrBool has_compile_time_variable_binding_local(SZrCompilerState *cs, SZrString *name) {
    if (cs == ZR_NULL || name == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < cs->compileTimeVariables.length; index++) {
        SZrCompileTimeVariable **varPtr =
                (SZrCompileTimeVariable **)ZrCore_Array_Get(&cs->compileTimeVariables, index);
        if (varPtr != ZR_NULL && *varPtr != ZR_NULL && (*varPtr)->name != ZR_NULL &&
            ZrCore_String_Equal((*varPtr)->name, name)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool has_compile_time_function_binding_local(SZrCompilerState *cs, SZrString *name) {
    if (cs == ZR_NULL || name == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize index = 0; index < cs->compileTimeFunctions.length; index++) {
        SZrCompileTimeFunction **funcPtr =
                (SZrCompileTimeFunction **)ZrCore_Array_Get(&cs->compileTimeFunctions, index);
        if (funcPtr != ZR_NULL && *funcPtr != ZR_NULL && (*funcPtr)->name != ZR_NULL &&
            ZrCore_String_Equal((*funcPtr)->name, name)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool is_compile_time_projection_candidate(SZrCompilerState *cs, SZrString *rootName) {
    if (cs == ZR_NULL || rootName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (cs->isCompilingCompileTimeRuntimeSupport) {
        return ZR_FALSE;
    }

    if (zr_string_equals_cstr_local(rootName, "Assert") ||
        zr_string_equals_cstr_local(rootName, "FatalError")) {
        return ZR_TRUE;
    }

    return has_compile_time_variable_binding_local(cs, rootName) ||
           has_compile_time_function_binding_local(cs, rootName);
}

static TZrBool import_expression_targets_module(SZrAstNode *rootNode, const TZrChar *moduleName) {
    SZrAstNode *modulePathNode;

    if (rootNode == ZR_NULL || moduleName == ZR_NULL || rootNode->type != ZR_AST_IMPORT_EXPRESSION) {
        return ZR_FALSE;
    }

    modulePathNode = rootNode->data.importExpression.modulePath;
    return modulePathNode != ZR_NULL &&
           modulePathNode->type == ZR_AST_STRING_LITERAL &&
           modulePathNode->data.stringLiteral.value != ZR_NULL &&
           zr_string_equals_cstr_local(modulePathNode->data.stringLiteral.value, moduleName);
}

static SZrAstNode *compile_time_projection_root_node(SZrAstNode *node) {
    while (node != ZR_NULL && node->type == ZR_AST_PRIMARY_EXPRESSION) {
        SZrPrimaryExpression *primary = &node->data.primaryExpression;

        if (primary->property == ZR_NULL) {
            return ZR_NULL;
        }

        node = primary->property;
    }

    return node;
}

static TZrBool primary_expression_contains_function_call_member(SZrAstNode *node) {
    SZrPrimaryExpression *primary;

    if (node == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    primary = &node->data.primaryExpression;
    if (primary->members != ZR_NULL) {
        for (TZrSize index = 0; index < primary->members->count; index++) {
            SZrAstNode *memberNode = primary->members->nodes[index];

            if (memberNode != ZR_NULL && memberNode->type == ZR_AST_FUNCTION_CALL) {
                return ZR_TRUE;
            }
        }
    }

    return primary_expression_contains_function_call_member(primary->property);
}

static TZrBool primary_expression_contains_spread_argument(SZrAstNode *node) {
    SZrPrimaryExpression *primary;

    if (node == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    primary = &node->data.primaryExpression;
    if (primary->members != ZR_NULL) {
        for (TZrSize index = 0u;
             index < primary->members->count;
             index++) {
            SZrAstNode *memberNode = primary->members->nodes[index];

            if (memberNode != ZR_NULL &&
                memberNode->type == ZR_AST_FUNCTION_CALL &&
                compiler_call_has_spread_argument(
                        &memberNode->data.functionCall)) {
                return ZR_TRUE;
            }
        }
    }

    return primary_expression_contains_spread_argument(primary->property);
}

static TZrBool primary_root_is_compile_time_projection_candidate(SZrCompilerState *cs, SZrAstNode *rootNode) {
    rootNode = compile_time_projection_root_node(rootNode);
    if (rootNode == ZR_NULL) {
        return ZR_FALSE;
    }

    if (rootNode->type == ZR_AST_IMPORT_EXPRESSION) {
        if (import_expression_targets_module(rootNode, "zr.task")) {
            return ZR_FALSE;
        }
        return ZR_TRUE;
    }

    if (rootNode->type != ZR_AST_IDENTIFIER_LITERAL) {
        return ZR_FALSE;
    }

    return is_compile_time_projection_candidate(cs, rootNode->data.identifier.name);
}

TZrBool try_emit_compile_time_function_call(SZrCompilerState *cs, SZrAstNode *node) {
    SZrPrimaryExpression *primary;
    SZrTypeValue compileTimeValue;
    TZrUInt32 destSlot;

    if (cs == ZR_NULL || node == ZR_NULL || node->type != ZR_AST_PRIMARY_EXPRESSION) {
        return ZR_FALSE;
    }

    primary = &node->data.primaryExpression;
    if (primary->property == ZR_NULL || primary->members == ZR_NULL || primary->members->count == 0) {
        return ZR_FALSE;
    }

    if (!primary_expression_contains_function_call_member(node)) {
        return ZR_FALSE;
    }

    if (primary_expression_contains_spread_argument(node)) {
        return ZR_FALSE;
    }

    if (!primary_root_is_compile_time_projection_candidate(cs, primary->property)) {
        return ZR_FALSE;
    }

    if (!ZrParser_Compiler_EvaluateCompileTimeExpression(cs, node, &compileTimeValue)) {
        return cs->hasError || cs->hasCompileTimeError || cs->hasFatalError;
    }

    destSlot = allocate_stack_slot(cs);
    emit_constant_to_slot_local(cs, destSlot, &compileTimeValue, node->location);
    return ZR_TRUE;
}

// 类型转换辅助函数
void emit_type_conversion(SZrCompilerState *cs, TZrUInt32 destSlot, TZrUInt32 srcSlot, EZrInstructionCode conversionOpcode) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }
    // 类型转换指令格式: operandExtra = destSlot, operand1[0] = srcSlot, operand1[1] = 0
    TZrInstruction convInst = create_instruction_2(conversionOpcode, (TZrUInt16)destSlot, (TZrUInt16)srcSlot, 0);
    emit_instruction(cs, convInst);
}

/* A nullable value keeps null when it goes to a nullable place. The conversion alone would make a number of it. */
TZrBool conversion_keeps_null(const SZrInferredType *valueType, const SZrInferredType *targetType) {
    return (TZrBool)(valueType->isNullable && targetType->isNullable);
}

void emit_value_conversion(SZrCompilerState *cs, TZrUInt32 destSlot, TZrUInt32 srcSlot,
                           EZrInstructionCode conversionOpcode, TZrBool keepsNull) {
    TZrSize endLabelId;

    if (!keepsNull) {
        emit_type_conversion(cs, destSlot, srcSlot, conversionOpcode);
        return;
    }
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }
    if (destSlot != srcSlot) {
        emit_instruction(cs, create_instruction_1(
                ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)destSlot, (TZrInt32)srcSlot));
    }
    endLabelId = create_label(cs);
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(JUMP_IF_NULL), (TZrUInt16)destSlot, 0u, 0u));
    add_pending_jump(cs, cs->instructionCount - 1u, endLabelId);
    emit_type_conversion(cs, destSlot, destSlot, conversionOpcode);
    resolve_label(cs, endLabelId);
}

// 带原型信息的类型转换辅助函数（用于 TO_STRUCT 和 TO_OBJECT）
void emit_type_conversion_with_prototype(SZrCompilerState *cs, TZrUInt32 destSlot, TZrUInt32 srcSlot, 
                                                EZrInstructionCode conversionOpcode, TZrUInt32 prototypeConstantIndex) {
    if (cs == ZR_NULL || cs->hasError) {
        return;
    }
    // 类型转换指令格式: operandExtra = destSlot, operand1[0] = srcSlot, operand1[1] = prototypeConstantIndex
    TZrInstruction convInst = create_instruction_2(conversionOpcode, (TZrUInt16)destSlot, (TZrUInt16)srcSlot, (TZrUInt16)prototypeConstantIndex);
    emit_instruction(cs, convInst);
}

EZrValueType binary_expression_effective_type_after_conversion(EZrValueType originalType,
                                                                      EZrInstructionCode conversionOpcode) {
    switch (conversionOpcode) {
        case ZR_INSTRUCTION_ENUM(TO_BOOL):
            return ZR_VALUE_TYPE_BOOL;
        case ZR_INSTRUCTION_ENUM(TO_INT):
        case ZR_INSTRUCTION_ENUM(TO_INT_FLOAT):
        case ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED):
            return ZR_VALUE_TYPE_INT64;
        case ZR_INSTRUCTION_ENUM(TO_UINT):
        case ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT):
        case ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED):
            return ZR_VALUE_TYPE_UINT64;
        case ZR_INSTRUCTION_ENUM(TO_FLOAT):
        case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED):
        case ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED):
            return ZR_VALUE_TYPE_DOUBLE;
        case ZR_INSTRUCTION_ENUM(TO_STRING):
            return ZR_VALUE_TYPE_STRING;
        default:
            return originalType;
    }
}

TZrBool binary_expression_type_is_float_like(EZrValueType type) {
    return (TZrBool)(type == ZR_VALUE_TYPE_FLOAT || type == ZR_VALUE_TYPE_DOUBLE);
}

static TZrBool compiler_type_is_integral(EZrValueType type) {
    return (TZrBool)(ZR_VALUE_IS_TYPE_SIGNED_INT(type) || ZR_VALUE_IS_TYPE_UNSIGNED_INT(type));
}

static TZrBool compiler_type_is_numeric_like_for_arithmetic(EZrValueType type) {
    return (TZrBool)(ZR_VALUE_IS_TYPE_NUMBER(type) || type == ZR_VALUE_TYPE_BOOL);
}

static TZrBool compiler_operands_can_use_numeric_fast_path(EZrValueType leftType, EZrValueType rightType) {
    return (TZrBool)(compiler_type_is_numeric_like_for_arithmetic(leftType) &&
                     compiler_type_is_numeric_like_for_arithmetic(rightType));
}

static TZrBool compiler_type_prefers_unsigned(EZrValueType resultType, EZrValueType leftType, EZrValueType rightType) {
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(resultType)) {
        return ZR_TRUE;
    }
    if (ZR_VALUE_IS_TYPE_SIGNED_INT(resultType)) {
        return ZR_FALSE;
    }
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftType) && !ZR_VALUE_IS_TYPE_SIGNED_INT(rightType)) {
        return ZR_TRUE;
    }
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(rightType) && !ZR_VALUE_IS_TYPE_SIGNED_INT(leftType)) {
        return ZR_TRUE;
    }
    return ZR_FALSE;
}

TZrBool compiler_try_infer_expression_base_type(SZrCompilerState *cs, SZrAstNode *expression, EZrValueType *outType) {
    SZrInferredType inferredType;
    TZrBool success;

    if (outType != ZR_NULL) {
        *outType = ZR_VALUE_TYPE_OBJECT;
    }
    if (cs == ZR_NULL || expression == ZR_NULL || outType == ZR_NULL || cs->typeEnv == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    success = ZrParser_ExpressionType_Infer(cs, expression, &inferredType);
    if (success) {
        *outType = inferredType.baseType;
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return success;
}

EZrInstructionCode compiler_select_binary_arithmetic_opcode(const TZrChar *op,
                                                            TZrBool hasTypeInfo,
                                                            EZrValueType resultType,
                                                            EZrValueType leftType,
                                                            EZrValueType rightType) {
    TZrBool prefersUnsigned;
    TZrBool integralOperands;

    if (op == ZR_NULL) {
        return ZR_INSTRUCTION_ENUM(ENUM_MAX);
    }

    prefersUnsigned = compiler_type_prefers_unsigned(resultType, leftType, rightType);
    integralOperands = (TZrBool)(compiler_type_is_integral(resultType) || compiler_type_is_integral(leftType) ||
                                 compiler_type_is_integral(rightType));

    if (strcmp(op, "+") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(ADD);
        }
        if (resultType == ZR_VALUE_TYPE_STRING && leftType == ZR_VALUE_TYPE_STRING &&
            rightType == ZR_VALUE_TYPE_STRING) {
            return ZR_INSTRUCTION_ENUM(ADD_STRING);
        }
        if (resultType == ZR_VALUE_TYPE_STRING || leftType == ZR_VALUE_TYPE_STRING || rightType == ZR_VALUE_TYPE_STRING) {
            return ZR_INSTRUCTION_ENUM(ADD);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(ADD);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(ADD_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(ADD);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(ADD_UNSIGNED) : ZR_INSTRUCTION_ENUM(ADD_SIGNED);
    }

    if (strcmp(op, "-") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(SUB);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(SUB);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(SUB_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(SUB);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(SUB_UNSIGNED) : ZR_INSTRUCTION_ENUM(SUB_SIGNED);
    }

    if (strcmp(op, "*") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(MUL);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(MUL);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(MUL_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(MUL);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(MUL_UNSIGNED) : ZR_INSTRUCTION_ENUM(MUL_SIGNED);
    }

    if (strcmp(op, "/") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(DIV);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(DIV);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(DIV_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(DIV);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(DIV_UNSIGNED) : ZR_INSTRUCTION_ENUM(DIV_SIGNED);
    }

    if (strcmp(op, "%") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(MOD);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(MOD);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(MOD_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(MOD);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(MOD_UNSIGNED) : ZR_INSTRUCTION_ENUM(MOD_SIGNED);
    }

    if (strcmp(op, "**") == 0) {
        if (!hasTypeInfo) {
            return ZR_INSTRUCTION_ENUM(POW);
        }
        if (!compiler_operands_can_use_numeric_fast_path(leftType, rightType)) {
            return ZR_INSTRUCTION_ENUM(POW);
        }
        if (binary_expression_type_is_float_like(resultType) || binary_expression_type_is_float_like(leftType) ||
            binary_expression_type_is_float_like(rightType)) {
            return ZR_INSTRUCTION_ENUM(POW_FLOAT);
        }
        if (!integralOperands) {
            return ZR_INSTRUCTION_ENUM(POW);
        }
        return prefersUnsigned ? ZR_INSTRUCTION_ENUM(POW_UNSIGNED) : ZR_INSTRUCTION_ENUM(POW_SIGNED);
    }

    return ZR_INSTRUCTION_ENUM(ENUM_MAX);
}

EZrInstructionCode compiler_select_binary_equality_opcode(TZrBool isNotEqual,
                                                          TZrBool hasTypeInfo,
                                                          EZrValueType leftType,
                                                          EZrValueType rightType) {
    if (!hasTypeInfo) {
        return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL) : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL);
    }

    if (leftType == ZR_VALUE_TYPE_BOOL && rightType == ZR_VALUE_TYPE_BOOL) {
        return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL)
                          : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL);
    }

    if (leftType == ZR_VALUE_TYPE_STRING && rightType == ZR_VALUE_TYPE_STRING) {
        return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_STRING)
                          : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_STRING);
    }

    if (binary_expression_type_is_float_like(leftType) && binary_expression_type_is_float_like(rightType)) {
        return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_FLOAT)
                          : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_FLOAT);
    }

    if (compiler_type_is_integral(leftType) && compiler_type_is_integral(rightType)) {
        if (compiler_type_prefers_unsigned(ZR_VALUE_TYPE_OBJECT, leftType, rightType)) {
            return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_UNSIGNED)
                              : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_UNSIGNED);
        }
        return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED)
                          : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED);
    }

    return isNotEqual ? ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL) : ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL);
}

void update_identifier_assignment_type_environment(SZrCompilerState *cs,
                                                          SZrString *name,
                                                          SZrAstNode *valueExpression) {
    SZrInferredType inferredType;

    if (cs == ZR_NULL || name == ZR_NULL || valueExpression == ZR_NULL || cs->typeEnv == ZR_NULL) {
        return;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (ZrParser_ExpressionType_Infer(cs, valueExpression, &inferredType)) {
        type_inference_note_assigned_type(cs, name, &inferredType);
    }
    ZrParser_InferredType_Free(cs->state, &inferredType);
}

// 在脚本 AST 中查找类型定义（struct 或 class）
// 返回找到的 AST 节点，如果未找到返回 ZR_NULL

SZrString *create_hidden_property_accessor_name(SZrCompilerState *cs, SZrString *propertyName,
                                                TZrBool isSetter) {
    if (cs == ZR_NULL || propertyName == ZR_NULL) {
        return ZR_NULL;
    }

    const TZrChar *prefix = isSetter ? "__set_" : "__get_";
    TZrNativeString propertyNameString = ZrCore_String_GetNativeString(propertyName);
    if (propertyNameString == ZR_NULL) {
        return ZR_NULL;
    }

    TZrSize prefixLength = strlen(prefix);
    TZrSize propertyNameLength = propertyName->shortStringLength < ZR_VM_LONG_STRING_FLAG
                                         ? propertyName->shortStringLength
                                         : propertyName->longStringLength;
    TZrSize bufferSize = prefixLength + propertyNameLength + 1;
    TZrChar *buffer = (TZrChar *)ZrCore_Memory_RawMalloc(cs->state->global, bufferSize);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }

    memcpy(buffer, prefix, prefixLength);
    memcpy(buffer + prefixLength, propertyNameString, propertyNameLength);
    buffer[bufferSize - 1] = '\0';

    SZrString *result = ZrCore_String_CreateFromNative(cs->state, buffer);
    ZrCore_Memory_RawFree(cs->state->global, buffer, bufferSize);
    return result;
}

// 辅助函数：查找类型成员信息（检查字段是否是 const）

void collapse_stack_to_slot(SZrCompilerState *cs, TZrUInt32 slot) {
    if (cs == ZR_NULL) {
        return;
    }

    ZrParser_Compiler_TrimStackToSlot(cs, slot);
    cs->lastExpressionSlot = slot;
}

TZrUInt32 allocate_fresh_stack_slot_after(SZrCompilerState *cs, TZrUInt32 lowerBoundSlot) {
    TZrSize targetCount;

    if (cs == ZR_NULL) {
        return ZR_PARSER_SLOT_NONE;
    }

    targetCount = cs->maxStackSlotCount;
    if (lowerBoundSlot != ZR_PARSER_SLOT_NONE &&
        targetCount <= (TZrSize)lowerBoundSlot) {
        targetCount = (TZrSize)lowerBoundSlot + 1u;
    }
    if (cs->stackSlotCount < targetCount) {
        cs->stackSlotCount = targetCount;
    }

    return allocate_stack_slot(cs);
}

/* A slot has one struct type for the whole function. Without this, building one argument could use the
 * slots of later arguments for structs of another type. */
void reserve_argument_window(SZrCompilerState *cs, TZrUInt32 firstSlot, TZrSize slotCount) {
    TZrSize windowEnd = (TZrSize)firstSlot + slotCount;

    if (cs != ZR_NULL && firstSlot != ZR_PARSER_SLOT_NONE && slotCount > 1u && cs->maxStackSlotCount < windowEnd) {
        cs->maxStackSlotCount = windowEnd;
    }
}

TZrUInt32 normalize_top_result_to_slot(SZrCompilerState *cs, TZrUInt32 targetSlot) {
    TZrUInt32 resultSlot;

    if (cs == ZR_NULL || cs->hasError || cs->stackSlotCount == 0) {
        return ZR_PARSER_SLOT_NONE;
    }

    resultSlot = cs->lastExpressionSlot != ZR_PARSER_SLOT_NONE
            ? cs->lastExpressionSlot
            : (TZrUInt32)(cs->stackSlotCount - 1);
    if (resultSlot != targetSlot) {
        TZrInstruction copyInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)targetSlot, (TZrInt32)resultSlot);
        emit_instruction(cs, copyInst);
    }

    collapse_stack_to_slot(cs, targetSlot);
    return targetSlot;
}

void compile_expression_non_tail(SZrCompilerState *cs, SZrAstNode *node) {
    TZrUInt32 oldLastExpressionSlot;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return;
    }

    TZrBool oldTailCallContext = cs->isInTailCallContext;
    oldLastExpressionSlot = cs->lastExpressionSlot;
    cs->lastExpressionSlot = ZR_PARSER_SLOT_NONE;
    cs->isInTailCallContext = ZR_FALSE;
    ZrParser_Expression_Compile(cs, node);
    cs->isInTailCallContext = oldTailCallContext;
    if (cs->hasError || cs->lastExpressionSlot == ZR_PARSER_SLOT_NONE) {
        cs->lastExpressionSlot = oldLastExpressionSlot;
    }
}

TZrUInt32 emit_string_constant(SZrCompilerState *cs, SZrString *value) {
    if (cs == ZR_NULL || value == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    SZrTypeValue constantValue;
    ZrCore_Value_InitAsRawObject(cs->state, &constantValue, ZR_CAST_RAW_OBJECT_AS_SUPER(value));
    constantValue.type = ZR_VALUE_TYPE_STRING;

    TZrUInt32 constantIndex = add_constant(cs, &constantValue);
    TZrUInt32 slot = allocate_stack_slot(cs);
    TZrInstruction inst =
            create_instruction_1(ZR_INSTRUCTION_ENUM(GET_CONSTANT), ZR_COMPILE_SLOT_U16(slot), (TZrInt32)constantIndex);
    emit_instruction(cs, inst);
    cs->lastExpressionSlot = slot;
    return slot;
}

SZrString *resolve_member_expression_symbol(SZrCompilerState *cs, SZrMemberExpression *memberExpr) {
    SZrInferredType inferredType;

    if (cs == ZR_NULL || memberExpr == ZR_NULL || memberExpr->property == ZR_NULL || memberExpr->computed) {
        return ZR_NULL;
    }

    if (memberExpr->property->type == ZR_AST_IDENTIFIER_LITERAL) {
        return memberExpr->property->data.identifier.name;
    }

    if (memberExpr->property->type != ZR_AST_TYPE) {
        return ZR_NULL;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_AstTypeToInferredType_Convert(cs, &memberExpr->property->data.type, &inferredType)) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_NULL;
    }

    {
        SZrString *resolvedName = inferredType.typeName;
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return resolvedName;
    }
}

static TZrBool compile_expression_type_has_inline_union_layout(SZrCompilerState *cs,
                                                               const SZrInferredType *type) {
    SZrTypePrototypeInfo *prototypeInfo;

    if (cs == ZR_NULL || type == ZR_NULL || type->typeName == ZR_NULL || type->isNullable) {
        return ZR_FALSE;
    }

    prototypeInfo = find_compiler_type_prototype(cs, type->typeName);
    if (prototypeInfo == ZR_NULL) {
        const TZrChar *typeText = ZrCore_String_GetNativeString(type->typeName);
        const TZrChar *genericStart = typeText != ZR_NULL ? strchr(typeText, '<') : ZR_NULL;
        TZrSize baseLength = genericStart != ZR_NULL ? (TZrSize)(genericStart - typeText) : 0u;

        while (baseLength > 0u &&
               (typeText[baseLength - 1u] == ' ' ||
                typeText[baseLength - 1u] == '\t' ||
                typeText[baseLength - 1u] == '\r' ||
                typeText[baseLength - 1u] == '\n')) {
            baseLength--;
        }

        for (TZrSize index = 0; index < cs->typePrototypes.length && baseLength > 0u; index++) {
            SZrTypePrototypeInfo *candidate =
                    (SZrTypePrototypeInfo *)ZrCore_Array_Get(&cs->typePrototypes, index);
            const TZrChar *candidateText = candidate != ZR_NULL && candidate->name != ZR_NULL
                                                   ? ZrCore_String_GetNativeString(candidate->name)
                                                   : ZR_NULL;

            if (candidateText != ZR_NULL &&
                strlen(candidateText) == baseLength &&
                strncmp(candidateText, typeText, baseLength) == 0) {
                prototypeInfo = candidate;
                break;
            }
        }
    }
    return (TZrBool)(prototypeInfo != ZR_NULL &&
                     prototypeInfo->type == ZR_OBJECT_PROTOTYPE_TYPE_UNION &&
                     prototypeInfo->layoutByteSize > 0u &&
                     prototypeInfo->layoutByteAlign > 0u);
}

TZrBool compile_expression_try_get_inline_union_identifier_slot_for_type(SZrCompilerState *cs,
                                                                         SZrAstNode *node,
                                                                         const SZrInferredType *expectedType,
                                                                         TZrUInt32 *outSlot) {
    SZrString *name;
    TZrUInt32 localSlot;
    SZrInferredType inferredType;
    const SZrInferredType *layoutType;

    if (outSlot != ZR_NULL) {
        *outSlot = ZR_PARSER_SLOT_NONE;
    }
    if (cs == ZR_NULL || node == ZR_NULL || outSlot == ZR_NULL || cs->hasError ||
        node->type != ZR_AST_IDENTIFIER_LITERAL || node->data.identifier.name == ZR_NULL) {
        return ZR_FALSE;
    }

    name = node->data.identifier.name;
    localSlot = find_local_var_with_context(
            cs, name, node->data.identifier.syntaxContext);
    /* The slot of a reference does not contain the union itself. */
    if (localSlot == ZR_PARSER_SLOT_NONE || compiler_stack_slot_is_reference_parameter(cs, localSlot)) {
        return ZR_FALSE;
    }

    ZrParser_InferredType_Init(cs->state, &inferredType, ZR_VALUE_TYPE_OBJECT);
    if (!ZrParser_ExpressionType_Infer(cs, node, &inferredType)) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_FALSE;
    }

    layoutType = expectedType != ZR_NULL ? expectedType : &inferredType;
    if (!compile_expression_type_has_inline_union_layout(cs, layoutType)) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_FALSE;
    }

    if (expectedType != ZR_NULL &&
        (expectedType->typeName == ZR_NULL ||
         inferredType.typeName == ZR_NULL ||
         !ZrCore_String_Equal(expectedType->typeName, inferredType.typeName))) {
        ZrParser_InferredType_Free(cs->state, &inferredType);
        return ZR_FALSE;
    }

    *outSlot = localSlot;
    ZrParser_InferredType_Free(cs->state, &inferredType);
    return ZR_TRUE;
}

static TZrBool expression_has_inline_struct_type(SZrCompilerState *cs, SZrAstNode *node) {
    SZrInferredType type;
    TZrBool result;

    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    result = (TZrBool)(ZrParser_ExpressionType_Infer(cs, node, &type) &&
                       type.referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
                       compiler_find_inline_type_layout_for_inferred(cs, &type, ZR_NULL, ZR_NULL, ZR_NULL));
    ZrParser_InferredType_Free(cs->state, &type);
    return result;
}

static TZrUInt32 compile_expression_into_slot_impl(SZrCompilerState *, SZrAstNode *, TZrUInt32, TZrBool);
TZrUInt32 compile_expression_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot) {
    return compile_expression_into_slot_impl(cs, node, targetSlot, ZR_FALSE);
}
TZrUInt32 compile_scalar_argument_into_slot(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot) {
    TZrUInt32 resultSlot = compile_expression_into_slot_impl(cs, node, targetSlot, ZR_TRUE);
    if (resultSlot == ZR_PARSER_SLOT_NONE || cs->hasError) return resultSlot;
    if (!cs->preservePropertyReferenceResult) {
        SZrInferredType type;
        ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
        if (ZrParser_ExpressionType_Infer(cs, node, &type) &&
            type.referenceAccess == ZR_REFERENCE_ACCESS_NONE && !type.isNullable &&
            type.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE) {
            SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, type.typeName);
            if (prototype != ZR_NULL && prototype->isImportedNative &&
                prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT &&
                prototype->layoutByteSize > 0u && prototype->genericParameters.length == 0u) {
                (void)note_inline_struct_result_slot(cs, targetSlot, type.typeName);
            }
        }
        ZrParser_InferredType_Free(cs->state, &type);
    }
    return resultSlot;
}

static TZrUInt32 compile_expression_into_slot_impl(SZrCompilerState *cs, SZrAstNode *node, TZrUInt32 targetSlot, TZrBool scalarArgument) {
    TZrBool oldTailCallContext;
    TZrUInt32 directInlineSourceSlot = ZR_PARSER_SLOT_NONE;

    if (cs == ZR_NULL || node == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    oldTailCallContext = cs->isInTailCallContext;
    cs->isInTailCallContext = ZR_FALSE;

    if (node->type == ZR_AST_CONSTRUCT_EXPRESSION &&
        construct_expression_is_ownership_builtin(&node->data.constructExpression)) {
        if (!compile_ownership_builtin_expression(
                    cs, &node->data.constructExpression, targetSlot, node->location)) {
            cs->isInTailCallContext = oldTailCallContext;
            return ZR_PARSER_SLOT_NONE;
        }
        cs->isInTailCallContext = oldTailCallContext;
        return cs->lastExpressionSlot;
    }
    if (node->type == ZR_AST_CONSTRUCT_EXPRESSION &&
        node->data.constructExpression.isNew &&
        (node->data.constructExpression.isUsing ||
         node->data.constructExpression.isResourceSurface ||
         node->data.constructExpression.builtinKind != ZR_OWNERSHIP_BUILTIN_KIND_NONE)) {
        TZrUInt32 slot = compile_ownership_construct_expression_into_slot(cs, node, targetSlot);
        cs->isInTailCallContext = oldTailCallContext;
        return slot;
    }

    if (node->type == ZR_AST_IDENTIFIER_LITERAL &&
        node->data.identifier.name != ZR_NULL) {
        SZrInferredType sourceType;
        TZrUInt32 sourceSlot = find_local_var_with_context(
                cs,
                node->data.identifier.name,
                node->data.identifier.syntaxContext);
        TZrBool isDirectResourceOwner = ZR_FALSE;

        ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
        if (sourceSlot != ZR_PARSER_SLOT_NONE &&
            ZrParser_ExpressionType_Infer(cs, node, &sourceType) &&
            sourceType.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_UNIQUE &&
            sourceType.typeName != ZR_NULL) {
            SZrTypePrototypeInfo *prototype = find_compiler_type_prototype(cs, sourceType.typeName);
            isDirectResourceOwner =
                    prototype != ZR_NULL &&
                    (prototype->modifierFlags & ZR_DECLARATION_MODIFIER_RESOURCE) != 0;
        }
        if (isDirectResourceOwner) {
            if (targetSlot == ZR_PARSER_SLOT_NONE) {
                targetSlot = allocate_stack_slot(cs);
            }
            if (targetSlot == sourceSlot) {
                ZrParser_InferredType_Free(cs->state, &sourceType);
                cs->isInTailCallContext = oldTailCallContext;
                return sourceSlot;
            }
            if (cs->stackSlotCount <= (TZrSize)targetSlot) {
                cs->stackSlotCount = (TZrSize)targetSlot + 1u;
                if (cs->maxStackSlotCount < cs->stackSlotCount) {
                    cs->maxStackSlotCount = cs->stackSlotCount;
                }
            }
            if (!compiler_register_stack_slot_type_hint(cs, targetSlot, &sourceType) ||
                !compiler_semantic_ir_lower_ownership(cs,
                                                      ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE,
                                                      sourceSlot,
                                                      targetSlot,
                                                      node,
                                                      node->location)) {
                ZrParser_InferredType_Free(cs->state, &sourceType);
                cs->isInTailCallContext = oldTailCallContext;
                return ZR_PARSER_SLOT_NONE;
            }
            ZrParser_InferredType_Free(cs->state, &sourceType);
            collapse_stack_to_slot(cs, targetSlot);
            cs->isInTailCallContext = oldTailCallContext;
            return targetSlot;
        }
        if (scalarArgument && !cs->preservePropertyReferenceResult && sourceSlot != ZR_PARSER_SLOT_NONE && targetSlot != ZR_PARSER_SLOT_NONE &&
            sourceType.ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
            (ZR_VALUE_IS_TYPE_INT(sourceType.baseType) || ZR_VALUE_IS_TYPE_FLOAT(sourceType.baseType) ||
             sourceType.baseType == ZR_VALUE_TYPE_BOOL)) {
            if (cs->stackSlotCount <= (TZrSize)targetSlot) {
                cs->stackSlotCount = (TZrSize)targetSlot + 1u;
                if (cs->maxStackSlotCount < cs->stackSlotCount) cs->maxStackSlotCount = cs->stackSlotCount;
            }
            TZrBool lowered = (TZrBool)(compiler_register_stack_slot_type_hint(cs, targetSlot, &sourceType) &&
                    compiler_semantic_ir_lower_load(cs, sourceSlot, targetSlot, node->location));
            ZrParser_InferredType_Free(cs->state, &sourceType);
            cs->isInTailCallContext = oldTailCallContext;
            if (!lowered) {
                ZrParser_Compiler_Error(cs, "Failed to load scalar directly into result slot", node->location);
                return ZR_PARSER_SLOT_NONE;
            }
            collapse_stack_to_slot(cs, targetSlot);
            cs->lastExpressionSlot = targetSlot;
            return targetSlot;
        }
        ZrParser_InferredType_Free(cs->state, &sourceType);
        if (cs->hasError) {
            cs->isInTailCallContext = oldTailCallContext;
            return ZR_PARSER_SLOT_NONE;
        }
    }

    if (compile_expression_try_get_inline_union_identifier_slot_for_type(
                cs,
                node,
                ZR_NULL,
                &directInlineSourceSlot)) {
        SZrInferredType sourceType;
        TZrInstruction copyInst;

        ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
        if (!ZrParser_ExpressionType_Infer(cs, node, &sourceType) ||
            !compiler_register_stack_slot_type_hint(cs, targetSlot, &sourceType)) {
            ZrParser_InferredType_Free(cs->state, &sourceType);
            cs->isInTailCallContext = oldTailCallContext;
            ZrParser_Compiler_Error(cs, "Failed to record inline identifier target slot type", node->location);
            return ZR_PARSER_SLOT_NONE;
        }
        ZrParser_InferredType_Free(cs->state, &sourceType);

        copyInst = create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                        (TZrUInt16)targetSlot,
                                        (TZrInt32)directInlineSourceSlot);
        emit_instruction(cs, copyInst);
        collapse_stack_to_slot(cs, targetSlot);
        cs->isInTailCallContext = oldTailCallContext;
        return targetSlot;
    }

    if (node->type == ZR_AST_PRIMARY_EXPRESSION) {
        TZrUInt32 slot = compile_primary_expression_into_slot(cs, node, targetSlot);
        cs->isInTailCallContext = oldTailCallContext;
        return slot;
    }
    if (node->type == ZR_AST_STRUCT_INIT_EXPRESSION) {
        /* The constructor uses the slot before its receiver as the callable.
         * An expression destination may belong to an enclosing call, so reserve
         * a separate window before copying the completed value into that slot. */
        TZrUInt32 functionSlot = allocate_fresh_stack_slot_after(cs, targetSlot);
        TZrUInt32 slot = allocate_stack_slot(cs);
        if (functionSlot == ZR_PARSER_SLOT_NONE || slot == ZR_PARSER_SLOT_NONE ||
            slot != functionSlot + 1u ||
            compile_struct_init_expression_into_slot(cs, node, slot) == ZR_PARSER_SLOT_NONE) {
            cs->isInTailCallContext = oldTailCallContext;
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs, create_instruction_1(
                ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)targetSlot, (TZrInt32)slot));
        collapse_stack_to_slot(cs, targetSlot);
        cs->isInTailCallContext = oldTailCallContext;
        return targetSlot;
    }

    /* The slots after the target can belong to later arguments, and each has the layout of one struct type. A
     * temporary struct of another type there would lose its fields. */
    if (targetSlot != ZR_PARSER_SLOT_NONE && (TZrSize)targetSlot + 1u < cs->maxStackSlotCount &&
        expression_has_inline_struct_type(cs, node)) {
        compiler_advance_stack_to_fresh_slot(cs);
    }
    compile_expression_non_tail(cs, node);
    cs->isInTailCallContext = oldTailCallContext;
    if (cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (!compiler_semantic_ir_transfer_expression_result(
                cs, cs->lastExpressionSlot, targetSlot, node->location)) {
        ZrParser_Compiler_Error(
                cs, "Failed to transfer expression value in pre-execution Semantic IR",
                node->location);
        return ZR_PARSER_SLOT_NONE;
    }
    return normalize_top_result_to_slot(cs, targetSlot);
}

static TZrBool finish_property_getter_call(SZrCompilerState *cs,
                                           TZrUInt32 resultSlot,
                                           TZrUInt32 semanticReceiverSlot,
                                           const SZrTypeMemberInfo *propertyMember,
                                           const SZrTypeMemberInfo *getterAccessor,
                                           SZrFileRange location) {
    if (!compiler_semantic_ir_record_property_ref_get(
                cs,
                semanticReceiverSlot,
                resultSlot,
                propertyMember,
                getterAccessor,
                location)) {
        ZrParser_Compiler_Error(
                cs,
                "Failed to record property reference getter in pre-SemIR",
                location);
        return ZR_FALSE;
    }
    collapse_stack_to_slot(cs, resultSlot);
    return ZR_TRUE;
}

/* Calls the getter of the base class. The slot of the prototype keeps its value if the result has its own slot. */
TZrBool emit_super_property_getter_call(SZrCompilerState *cs,
                                        TZrUInt32 resultSlot,
                                        TZrUInt32 prototypeSlot,
                                        TZrUInt32 receiverSlot,
                                        const SZrTypeMemberInfo *propertyMember,
                                        const SZrTypeMemberInfo *getterAccessor,
                                        SZrFileRange location) {
    if (resultSlot != prototypeSlot) {
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)resultSlot,
                                                  (TZrInt32)prototypeSlot));
    }
    return (TZrBool)(emit_super_accessor_call_from_prototype(
                             cs, resultSlot, receiverSlot, getterAccessor->name, ZR_NULL, 0u, location) &&
                     finish_property_getter_call(
                             cs, resultSlot, receiverSlot, propertyMember, getterAccessor, location));
}

/* Whether the accessor can be called with the frame storage of its struct as the receiver, like a method. */
static TZrBool struct_accessor_is_direct_call(const SZrTypeMemberInfo *accessor) {
    return (TZrBool)(compiler_member_is_imported_struct_method(accessor) ||
                     (accessor != ZR_NULL && accessor->memberType == ZR_AST_STRUCT_METHOD && !accessor->isStatic &&
                      accessor->callBindingLocationKind != ZR_CALL_BINDING_RELOCATION_VM_MODULE &&
                      (accessor->isAnnounced || (accessor->compiledFunction != ZR_NULL &&
                                                 accessor->compiledFunction->closureValueLength == 0u))));
}

/* An accessor that is not compiled yet has no function to bind. The receiver, or the type of a static accessor, has it
 * under its hidden name when the call runs. */
static TZrBool emit_announced_accessor_call(SZrCompilerState *cs, const SZrTypeMemberInfo *accessor,
                                            TZrUInt32 receiverSlot, TZrUInt32 assignedValueSlot,
                                            TZrUInt32 *outCallSlot) {
    const TZrUInt32 memberId = compiler_get_or_add_member_entry(cs, accessor->name);
    const TZrUInt32 callSlot = allocate_fresh_stack_slot_after(
            cs, assignedValueSlot != ZR_PARSER_SLOT_NONE && assignedValueSlot > receiverSlot ? assignedValueSlot
                                                                                             : receiverSlot);
    TZrUInt16 argumentCount = 0u;

    if (memberId == ZR_PARSER_MEMBER_ID_NONE || callSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(GET_MEMBER), (TZrUInt16)callSlot,
                                              (TZrUInt16)receiverSlot, (TZrUInt16)memberId));
    if (!accessor->isStatic) {
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)allocate_stack_slot(cs),
                                                  (TZrInt32)receiverSlot));
        argumentCount++;
    }
    if (assignedValueSlot != ZR_PARSER_SLOT_NONE) {
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)allocate_stack_slot(cs),
                                                  (TZrInt32)assignedValueSlot));
        argumentCount++;
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(FUNCTION_CALL), (TZrUInt16)callSlot,
                                              (TZrUInt16)callSlot, argumentCount));
    *outCallSlot = callSlot;
    return (TZrBool)!cs->hasError;
}

/* Calls a struct accessor with a copy of the receiver. The result is in outCallSlot, and the copy, which a setter
 * changes, in outReceiverSlot. */
static TZrBool emit_struct_accessor_call(SZrCompilerState *cs,
                                         const SZrTypeMemberInfo *accessor,
                                         SZrString *structName,
                                         TZrUInt32 receiverSlot,
                                         TZrUInt32 assignedValueSlot,
                                         TZrUInt32 *outCallSlot,
                                         TZrUInt32 *outReceiverSlot,
                                         SZrFileRange location) {
    const TZrBool hasAssignedValue = (TZrBool)(assignedValueSlot != ZR_PARSER_SLOT_NONE);
    TZrUInt32 callSlot;
    TZrUInt32 receiverArgumentSlot;
    TZrUInt32 valueArgumentSlot;

    if (hasAssignedValue && !compiler_stack_slot_has_direct_inline_frame_storage(cs, assignedValueSlot)) {
        const TZrUInt32 firstSlot = (TZrSize)receiverSlot < cs->stackSlotCount ? (TZrUInt32)cs->stackSlotCount
                                                                              : receiverSlot + 1u;
        compiler_advance_stack_past_struct_slot(cs, firstSlot + 2u);
    }
    callSlot = allocate_fresh_stack_slot_after(cs, receiverSlot);
    receiverArgumentSlot = allocate_stack_slot(cs);
    valueArgumentSlot = hasAssignedValue ? allocate_stack_slot(cs) : ZR_PARSER_SLOT_NONE;

    if (cs->hasError || !note_inline_struct_result_slot(cs, receiverArgumentSlot, structName)) {
        return ZR_FALSE;
    }
    if (accessor->isAnnounced || compiler_member_is_imported_struct_method(accessor)) {
        const TZrUInt32 accessorSlot = accessor->isAnnounced
                                               ? emit_load_announced_member(cs, accessor)
                                               : emit_load_imported_struct_method(cs, structName, accessor, location);

        if (accessorSlot == ZR_PARSER_SLOT_NONE) {
            return ZR_FALSE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)callSlot,
                                                  (TZrInt32)accessorSlot));
    } else if (!emit_member_function_constant_to_slot(cs, callSlot, accessor, location)) {
        return ZR_FALSE;
    }
    emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)receiverArgumentSlot,
                                              (TZrInt32)receiverSlot));
    if (hasAssignedValue) {
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)valueArgumentSlot,
                                                  (TZrInt32)assignedValueSlot));
    }
    emit_instruction(cs, create_instruction_2(ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL), (TZrUInt16)callSlot,
                                              (TZrUInt16)callSlot, (TZrUInt16)(hasAssignedValue ? 2u : 1u)));
    *outCallSlot = callSlot;
    *outReceiverSlot = receiverArgumentSlot;
    return (TZrBool)!cs->hasError;
}

/* An accessor of an interface has no function of its own; the class of the receiver selects one. */
static TZrBool accessor_is_bound_interface_member(const SZrTypeMemberInfo *accessor) {
    return (TZrBool)(!accessor->isStatic && accessor->compiledFunction == ZR_NULL && accessor->signatureHash != 0u &&
                     accessor->interfaceContractSlot != ZR_CALL_BINDING_SLOT_NONE);
}

TZrBool emit_property_getter_call(SZrCompilerState *cs,
                                  TZrUInt32 resultSlot,
                                  TZrUInt32 receiverSlot,
                                  TZrUInt32 semanticReceiverSlot,
                                  SZrString *receiverTypeName,
                                  SZrString *propertyName,
                                  const SZrTypeMemberInfo *propertyMember,
                                  const SZrTypeMemberInfo *getterAccessor,
                                  SZrFileRange location) {
    TZrUInt32 memberId;
    TZrInstruction metaGetInst;
    TZrUInt16 cacheIndex = 0u;
    TZrBool useCachedBinding = ZR_FALSE;
    TZrUInt8 memberFlags = getterAccessor != ZR_NULL && getterAccessor->isStatic
                                   ? ZR_FUNCTION_MEMBER_ENTRY_FLAG_STATIC_ACCESSOR
                                   : 0;

    if (cs == ZR_NULL || resultSlot == ZR_PARSER_SLOT_NONE ||
        receiverSlot == ZR_PARSER_SLOT_NONE || propertyName == ZR_NULL ||
        cs->hasError) {
        return ZR_FALSE;
    }

    if (struct_accessor_is_direct_call(getterAccessor) &&
        (propertyMember == ZR_NULL ||
         propertyMember->structuredReturnType.referenceAccess == ZR_REFERENCE_ACCESS_NONE)) {
        TZrUInt32 callSlot;
        TZrUInt32 receiverArgumentSlot;

        if (!emit_struct_accessor_call(cs, getterAccessor, receiverTypeName, receiverSlot, ZR_PARSER_SLOT_NONE, &callSlot,
                                       &receiverArgumentSlot, location) ||
            (!(propertyMember != ZR_NULL && propertyMember->structuredReturnType.isNullable) &&
             !note_inline_struct_result_slot(cs, callSlot, getterAccessor->returnTypeName))) {
            return ZR_FALSE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)resultSlot,
                                                  (TZrInt32)callSlot));
        return finish_property_getter_call(
                cs, resultSlot, semanticReceiverSlot, propertyMember, getterAccessor, location);
    }

    if (getterAccessor != ZR_NULL && getterAccessor->isAnnounced) {
        TZrUInt32 callSlot;

        if (!emit_announced_accessor_call(cs, getterAccessor, receiverSlot, ZR_PARSER_SLOT_NONE, &callSlot)) {
            return ZR_FALSE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)resultSlot,
                                                  (TZrInt32)callSlot));
        return finish_property_getter_call(
                cs, resultSlot, semanticReceiverSlot, propertyMember, getterAccessor, location);
    }

    memberId = compiler_get_or_add_member_entry_for_type_member(cs, propertyName, getterAccessor, memberFlags);
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to register property getter member symbol", location);
        return ZR_FALSE;
    }
    if (getterAccessor != ZR_NULL &&
        (getterAccessor->compiledFunction != ZR_NULL || accessor_is_bound_interface_member(getterAccessor) ||
         getterAccessor->callBindingFact.bindingKind != ZR_CALL_BINDING_NONE ||
         compiler_native_call_binding_is_provider_contract(&getterAccessor->callBindingFact))) {
        if (!reserve_member_slot_get_cache(cs, memberId, getterAccessor, 0u, &cacheIndex, location))
            return ZR_FALSE;
        cs->currentFunction->callSiteCaches[cacheIndex].kind = getterAccessor->isStatic
                ? ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET_STATIC
                : ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET;
        useCachedBinding = ZR_TRUE;
    }
    metaGetInst = create_instruction_2(useCachedBinding
                                               ? (getterAccessor->isStatic
                                                          ? ZR_INSTRUCTION_ENUM(SUPER_META_GET_STATIC_CACHED)
                                                          : ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED))
                                               : ZR_INSTRUCTION_ENUM(META_GET),
                                       (TZrUInt16)resultSlot,
                                       (TZrUInt16)receiverSlot,
                                       (TZrUInt16)(useCachedBinding ? cacheIndex : memberId));
    emit_instruction(cs, metaGetInst);
    return finish_property_getter_call(
            cs, resultSlot, semanticReceiverSlot, propertyMember, getterAccessor, location);
}

/* The value of the assignment expression is the assigned value. */
static TZrUInt32 finish_property_setter_call(SZrCompilerState *cs, TZrUInt32 objectSlot, TZrUInt32 assignedValueSlot) {
    TZrUInt32 resultSlot;

    if (assignedValueSlot > objectSlot) {
        /* The object can be a local variable, and then the slots after it belong to other variables. */
        collapse_stack_to_slot(cs, assignedValueSlot);
        return assignedValueSlot;
    }

    collapse_stack_to_slot(cs, objectSlot);
    resultSlot = allocate_stack_slot(cs);
    emit_instruction(cs,
                     create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK),
                                          (TZrUInt16)resultSlot,
                                          (TZrInt32)assignedValueSlot));
    return resultSlot;
}

TZrUInt32 emit_property_setter_call(SZrCompilerState *cs, TZrUInt32 objectSlot, SZrString *receiverTypeName,
                                    SZrString *propertyName,
                                    const SZrTypeMemberInfo *setterAccessor,
                                    TZrUInt32 assignedValueSlot, SZrFileRange location) {
    TZrUInt32 memberId;
    TZrUInt32 valueSlot = assignedValueSlot;
    TZrInstruction metaSetInst;
    TZrUInt16 cacheIndex = 0u;
    TZrBool useCachedBinding = ZR_FALSE;
    TZrUInt8 memberFlags = setterAccessor != ZR_NULL && setterAccessor->isStatic
                                  ? ZR_FUNCTION_MEMBER_ENTRY_FLAG_STATIC_ACCESSOR : 0;

    if (setterAccessor != ZR_NULL && setterAccessor->accessorRole == ZR_PROPERTY_ACCESSOR_ROLE_INIT) {
        memberFlags |= ZR_FUNCTION_MEMBER_ENTRY_FLAG_PROPERTY_INITIALIZER;
    }

    if (cs == ZR_NULL || propertyName == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (struct_accessor_is_direct_call(setterAccessor)) {
        TZrUInt32 callSlot;
        TZrUInt32 receiverArgumentSlot;

        if (!emit_struct_accessor_call(cs, setterAccessor, receiverTypeName, objectSlot, assignedValueSlot, &callSlot,
                                       &receiverArgumentSlot, location)) {
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)objectSlot,
                                                  (TZrInt32)receiverArgumentSlot));
        return finish_property_setter_call(cs, objectSlot, assignedValueSlot);
    }

    /* The setter gets a value. A struct that was just created is still in the storage of this frame. */
    if (compiler_stack_slot_has_direct_inline_frame_storage(cs, assignedValueSlot)) {
        valueSlot = allocate_fresh_stack_slot_after(cs, assignedValueSlot > objectSlot ? assignedValueSlot : objectSlot);
        if (valueSlot == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(GET_STACK), (TZrUInt16)valueSlot,
                                                  (TZrInt32)assignedValueSlot));
    }

    if (setterAccessor != ZR_NULL && setterAccessor->isAnnounced) {
        TZrUInt32 callSlot;

        if (!emit_announced_accessor_call(cs, setterAccessor, objectSlot, valueSlot, &callSlot)) {
            return ZR_PARSER_SLOT_NONE;
        }
        emit_instruction(cs, create_instruction_1(ZR_INSTRUCTION_ENUM(SET_STACK), (TZrUInt16)objectSlot,
                                                  (TZrInt32)valueSlot));
        return finish_property_setter_call(cs, objectSlot, assignedValueSlot);
    }

    memberId = compiler_get_or_add_member_entry_for_type_member(cs, propertyName, setterAccessor, memberFlags);
    if (memberId == ZR_PARSER_MEMBER_ID_NONE) {
        ZrParser_Compiler_Error(cs, "Failed to register property setter member symbol", location);
        return ZR_PARSER_SLOT_NONE;
    }
    if (setterAccessor != ZR_NULL &&
        (setterAccessor->compiledFunction != ZR_NULL || accessor_is_bound_interface_member(setterAccessor) ||
         setterAccessor->callBindingFact.bindingKind != ZR_CALL_BINDING_NONE ||
         compiler_native_call_binding_is_provider_contract(&setterAccessor->callBindingFact))) {
        if (!reserve_member_slot_get_cache(cs, memberId, setterAccessor, 1u, &cacheIndex, location))
            return ZR_PARSER_SLOT_NONE;
        cs->currentFunction->callSiteCaches[cacheIndex].kind = setterAccessor->isStatic
                ? ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET_STATIC
                : ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET;
        useCachedBinding = ZR_TRUE;
    }
    metaSetInst = create_instruction_2(useCachedBinding
                                               ? (setterAccessor->isStatic
                                                          ? ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED)
                                                          : ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED))
                                               : ZR_INSTRUCTION_ENUM(META_SET),
                                       (TZrUInt16)objectSlot,
                                       (TZrUInt16)valueSlot,
                                       (TZrUInt16)(useCachedBinding ? cacheIndex : memberId));
    emit_instruction(cs, metaSetInst);
    return finish_property_setter_call(cs, objectSlot, assignedValueSlot);
}

TZrUInt32 compile_member_key_into_slot(SZrCompilerState *cs, SZrMemberExpression *memberExpr, TZrUInt32 targetSlot) {
    if (cs == ZR_NULL || memberExpr == ZR_NULL || memberExpr->property == ZR_NULL || cs->hasError) {
        return ZR_PARSER_SLOT_NONE;
    }

    if (targetSlot != ZR_PARSER_SLOT_NONE && cs->stackSlotCount <= (TZrSize)targetSlot) {
        cs->stackSlotCount = (TZrSize)targetSlot + 1u;
        if (cs->maxStackSlotCount < cs->stackSlotCount) {
            cs->maxStackSlotCount = cs->stackSlotCount;
        }
    }

    if (!memberExpr->computed) {
        SZrString *fieldName = resolve_member_expression_symbol(cs, memberExpr);
        if (fieldName == ZR_NULL || emit_string_constant(cs, fieldName) == ZR_PARSER_SLOT_NONE) {
            return ZR_PARSER_SLOT_NONE;
        }
        return normalize_top_result_to_slot(cs, targetSlot);
    }

    return compile_expression_into_slot(cs, memberExpr->property, targetSlot);
}

TZrBool expression_uses_dynamic_object_access(SZrAstNode *node) {
    if (node == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (node->type) {
        case ZR_AST_PRIMARY_EXPRESSION: {
            SZrPrimaryExpression *primary = &node->data.primaryExpression;
            if (primary->members != ZR_NULL && primary->members->count > 0) {
                return ZR_TRUE;
            }
            return expression_uses_dynamic_object_access(primary->property);
        }
        case ZR_AST_MEMBER_EXPRESSION:
        case ZR_AST_FUNCTION_CALL:
            return ZR_TRUE;
        case ZR_AST_IMPORT_EXPRESSION:
            return ZR_FALSE;
        case ZR_AST_TYPE_QUERY_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.typeQueryExpression.operand);
        case ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.prototypeReferenceExpression.target);
        case ZR_AST_CONSTRUCT_EXPRESSION:
            return ZR_TRUE;
        case ZR_AST_BINARY_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.binaryExpression.left) ||
                   expression_uses_dynamic_object_access(node->data.binaryExpression.right);
        case ZR_AST_UNARY_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.unaryExpression.argument);
        case ZR_AST_CONDITIONAL_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.conditionalExpression.test) ||
                   expression_uses_dynamic_object_access(node->data.conditionalExpression.consequent) ||
                   expression_uses_dynamic_object_access(node->data.conditionalExpression.alternate);
        case ZR_AST_ASSIGNMENT_EXPRESSION:
            return expression_uses_dynamic_object_access(node->data.assignmentExpression.left) ||
                   expression_uses_dynamic_object_access(node->data.assignmentExpression.right);
        default:
            return ZR_FALSE;
    }
}


