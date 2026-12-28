//
// Split from execution_dispatch.c: GET_MEMBER / SET_MEMBER helpers.
//

#include "execution/execution_internal.h"
#include "object/object_internal.h"
#include "object/object_super_array_internal.h"
#include "object/object_write_internal.h"

#include <string.h>

#if defined(_MSC_VER)
#define ZR_MEMBER_NO_INLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define ZR_MEMBER_NO_INLINE __attribute__((noinline))
#else
#define ZR_MEMBER_NO_INLINE
#endif

static ZR_FORCE_INLINE TZrBool execution_member_callsite_sanitize_enabled(void) {
    static TZrInt8 cachedState = -1;
    TZrInt8 state = cachedState;

    if (ZR_LIKELY(state >= 0)) {
        return (TZrBool)(state != 0);
    }

    state = getenv("ZR_VM_TRACE_GC_CALLSITE_SANITIZE") != ZR_NULL ? 1 : 0;
    cachedState = state;
    return (TZrBool)(state != 0);
}

static ZR_FORCE_INLINE SZrString *execution_member_refresh_forwarded_string(SZrString *stringValue) {
    SZrRawObject *rawObject;
    SZrRawObject *forwardedObject;

    if (stringValue == ZR_NULL) {
        return ZR_NULL;
    }

    rawObject = ZR_CAST_RAW_OBJECT_AS_SUPER(stringValue);
    forwardedObject = (SZrRawObject *)rawObject->garbageCollectMark.forwardingAddress;
    if (forwardedObject == ZR_NULL) {
        return stringValue;
    }

    return ZR_CAST_STRING(ZR_NULL, forwardedObject);
}

static ZR_FORCE_INLINE void execution_member_refresh_forwarded_value_copy(SZrTypeValue *value) {
    SZrRawObject *forwardedObject;

    if (value == ZR_NULL || !value->isGarbageCollectable || value->value.object == ZR_NULL) {
        return;
    }

    forwardedObject = (SZrRawObject *)value->value.object->garbageCollectMark.forwardingAddress;
    if (forwardedObject == ZR_NULL || forwardedObject == value->value.object) {
        return;
    }

    value->value.object = forwardedObject;
    value->type = (EZrValueType)forwardedObject->type;
    value->isNative = forwardedObject->isNative;
}

static ZR_FORCE_INLINE SZrProfileRuntime *execution_member_profile_runtime(SZrState *state) {
    return (state != ZR_NULL && state->global != ZR_NULL) ? state->global->profileRuntime : ZR_NULL;
}

static ZR_FORCE_INLINE void execution_member_record_cache_hit(
        SZrState *state,
        const SZrFunctionCallSiteCacheEntry *entry) {
    EZrProfileMemoryMetricKind metricKind;
    TZrUInt32 slotCount;

    if (state == ZR_NULL || entry == ZR_NULL) {
        return;
    }

    slotCount = entry->picSlotCount;
    if (slotCount <= 1u) {
        metricKind = ZR_PROFILE_MEMORY_MEMBER_CACHE_MONOMORPHIC_HIT_COUNT;
    } else if (slotCount < ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
        metricKind = ZR_PROFILE_MEMORY_MEMBER_CACHE_POLYMORPHIC_HIT_COUNT;
    } else {
        metricKind = ZR_PROFILE_MEMORY_MEMBER_CACHE_MEGAMORPHIC_HIT_COUNT;
    }
    ZrCore_Profile_RecordMemoryFromState(state, metricKind, 1u);
}

static ZR_FORCE_INLINE void execution_member_record_helper(SZrState *state, EZrProfileHelperKind kind) {
    SZrProfileRuntime *runtime = execution_member_profile_runtime(state);

    if (ZR_UNLIKELY(runtime != ZR_NULL && runtime->recordHelpers)) {
        runtime->helperCounts[kind]++;
    }
}

static ZR_FORCE_INLINE void execution_member_copy_value_profiled(SZrState *state,
                                                                 SZrTypeValue *destination,
                                                                 const SZrTypeValue *source) {
    execution_member_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
    ZrCore_Profile_RecordMemoryFromState(
            state, ZR_PROFILE_MEMORY_VALUE_COPY_BYTES, (TZrUInt64)sizeof(SZrTypeValue));
    if (ZR_LIKELY(execution_member_can_copy_transient_result_by_bits(state, destination, source))) {
        *destination = *source;
        return;
    }

    ZrCore_Value_CopyNoProfile(state, destination, source);
}

static ZR_FORCE_INLINE void execution_member_reset_local_value_profiled(SZrState *state,
                                                                        SZrTypeValue *value) {
    execution_member_record_helper(state, ZR_PROFILE_HELPER_VALUE_RESET_NULL);
    ZrCore_Value_ResetAsNullNoProfile(value);
}

static ZR_FORCE_INLINE void execution_member_make_key(SZrState *state,
                                                      SZrString *memberName,
                                                      SZrTypeValue *outKey) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(outKey != ZR_NULL);
    memberName = execution_member_refresh_forwarded_string(memberName);
    ZR_ASSERT(memberName != ZR_NULL);
    ZrCore_Value_InitAsRawObject(state, outKey, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    outKey->type = ZR_VALUE_TYPE_STRING;
}

static ZR_FORCE_INLINE EZrFunctionCallSitePicAccessKind execution_member_resolve_pic_access_kind(
        const SZrMemberDescriptor *descriptor) {
    if (descriptor != ZR_NULL &&
        descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_FIELD &&
        !descriptor->isStatic) {
        return ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD;
    }

    return ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_NONE;
}

static ZR_FORCE_INLINE TZrUInt8 execution_member_resolve_pic_slot_flags(
        SZrState *state,
        EZrFunctionCallSitePicAccessKind accessKind,
        SZrString *cachedMemberName) {
    SZrString *hiddenItemsName;

    if (state == ZR_NULL ||
        accessKind != ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        cachedMemberName == ZR_NULL) {
        return 0u;
    }

    hiddenItemsName = ZrCore_Object_CachedKnownFieldString(state, ZR_OBJECT_HIDDEN_ITEMS_FIELD);
    if (hiddenItemsName == ZR_NULL || ZrCore_String_Equal(cachedMemberName, hiddenItemsName)) {
        return 0u;
    }

    return ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET;
}

static ZR_FORCE_INLINE SZrCallInfo *execution_member_prepare_protected_call(SZrState *state,
                                                                            const TZrInstruction *programCounter) {
    SZrCallInfo *callInfo;

    if (state == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_PROTECT_E);
    callInfo = state->callInfoList;
    if (callInfo == ZR_NULL) {
        return ZR_NULL;
    }

    callInfo->context.context.programCounter = programCounter;
    state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
    return callInfo;
}

static TZrBool execution_member_try_anchor_stack_value(SZrState *state,
                                                       SZrTypeValue *value,
                                                       SZrFunctionStackAnchor *anchor) {
    TZrStackValuePointer stackSlot;

    if (state == ZR_NULL || value == ZR_NULL || anchor == ZR_NULL) {
        return ZR_FALSE;
    }

    stackSlot = ZR_CAST(TZrStackValuePointer, value);
    if (stackSlot < state->stackBase.valuePointer || stackSlot >= state->stackTail.valuePointer) {
        return ZR_FALSE;
    }

    ZrCore_Function_StackAnchorInit(state, stackSlot, anchor);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE SZrTypeValue *execution_member_restore_anchored_result(SZrState *state,
                                                                               SZrTypeValue *result,
                                                                               const SZrFunctionStackAnchor *anchor) {
    TZrStackValuePointer restoredSlot;

    if (state == ZR_NULL || result == ZR_NULL || anchor == ZR_NULL) {
        return result;
    }

    restoredSlot = ZrCore_Function_StackAnchorRestore(state, anchor);
    if (restoredSlot == ZR_NULL || restoredSlot == ZR_CAST(TZrStackValuePointer, result)) {
        return result;
    }

    return ZrCore_Stack_GetValueNoProfile(restoredSlot);
}

static ZR_FORCE_INLINE TZrBool execution_member_value_points_into_stack(const SZrState *state,
                                                                        const SZrTypeValue *value) {
    TZrStackValuePointer stackSlot;

    if (state == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    stackSlot = ZR_CAST(TZrStackValuePointer, value);
    return stackSlot >= state->stackBase.valuePointer && stackSlot < state->stackTail.valuePointer;
}

static SZrClosure *execution_member_current_closure(SZrState *state) {
    SZrTypeValue *closureValue;

    if (state == ZR_NULL || state->callInfoList == ZR_NULL || state->callInfoList->functionBase.valuePointer == ZR_NULL) {
        return ZR_NULL;
    }

    closureValue = ZrCore_Stack_GetValue(state->callInfoList->functionBase.valuePointer);
    if (closureValue == ZR_NULL ||
        closureValue->type != ZR_VALUE_TYPE_CLOSURE ||
        closureValue->isNative) {
        return ZR_NULL;
    }

    return ZR_CAST_VM_CLOSURE(state, closureValue->value.object);
}

static SZrString *execution_member_cache_resolve_name(SZrFunction *function, TZrUInt32 memberEntryIndex) {
    SZrString *memberName;

    if (function == ZR_NULL || function->memberEntries == ZR_NULL || memberEntryIndex >= function->memberEntryLength) {
        return ZR_NULL;
    }

    memberName = execution_member_refresh_forwarded_string(function->memberEntries[memberEntryIndex].symbol);
    function->memberEntries[memberEntryIndex].symbol = memberName;
    return memberName;
}

static void execution_member_barrier_callsite_target(SZrState *state,
                                                     SZrFunction *function,
                                                     void *target);

static ZR_FORCE_INLINE EZrFunctionCallSitePicHotFieldKind execution_member_resolve_hot_field_kind(
        SZrString *memberName);

static ZR_FORCE_INLINE SZrString *execution_member_slot_resolve_cached_name(SZrState *state,
                                                                            SZrFunction *function,
                                                                            SZrFunctionCallSitePicSlot *slot,
                                                                            TZrUInt32 memberEntryIndex) {
    SZrString *memberName;

    if (slot != ZR_NULL && slot->cachedMemberName != ZR_NULL) {
        memberName = execution_member_refresh_forwarded_string(slot->cachedMemberName);
        slot->cachedMemberName = memberName;
        if (memberName != ZR_NULL) {
            return memberName;
        }
    }

    memberName = execution_member_cache_resolve_name(function, memberEntryIndex);
    if (slot != ZR_NULL && memberName != ZR_NULL) {
        slot->cachedMemberName = memberName;
        if (slot->cachedHotFieldKind == ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE) {
            slot->cachedHotFieldKind = (TZrUInt16)execution_member_resolve_hot_field_kind(memberName);
        }
        if (state != ZR_NULL && function != ZR_NULL) {
            execution_member_barrier_callsite_target(state, function, memberName);
        }
    }

    return memberName;
}

static ZR_FORCE_INLINE void execution_member_backfill_multi_slot_instance_field_cached_name(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrString *memberName) {
    if (entry == ZR_NULL || memberName == ZR_NULL || entry->picSlotCount <= 1u) {
        return;
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];

        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
            slot->cachedMemberName != ZR_NULL) {
            continue;
        }

        slot->cachedMemberName = memberName;
        if (state != ZR_NULL && function != ZR_NULL) {
            execution_member_barrier_callsite_target(state, function, memberName);
        }
    }
}

static ZR_FORCE_INLINE void execution_member_sanitize_cache_entry_if_needed(SZrFunction *function,
                                                                            TZrUInt16 cacheIndex,
                                                                            SZrFunctionCallSiteCacheEntry *entry) {
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(entry != ZR_NULL);

    if (ZR_UNLIKELY(execution_member_callsite_sanitize_enabled())) {
        garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-callsite-lookup", entry);
    }
}

static ZR_FORCE_INLINE SZrFunctionCallSiteCacheEntry *execution_member_try_get_cache_entry_no_sanitize(
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        EZrFunctionCallSiteCacheKind expectedKind) {
    SZrFunctionCallSiteCacheEntry *entry;

    if (ZR_UNLIKELY(
                function == ZR_NULL || function->callSiteCaches == ZR_NULL ||
                cacheIndex >= function->callSiteCacheLength)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_NULL;
    }

    entry = &function->callSiteCaches[cacheIndex];
    if (ZR_UNLIKELY((EZrFunctionCallSiteCacheKind)entry->kind != expectedKind)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_NULL;
    }

    return entry;
}

SZrFunctionCallSiteCacheEntry *execution_member_get_cache_entry_fast(SZrFunction *function,
                                                                     TZrUInt16 cacheIndex,
                                                                     EZrFunctionCallSiteCacheKind expectedKind) {
    SZrFunctionCallSiteCacheEntry *entry =
            execution_member_try_get_cache_entry_no_sanitize(function, cacheIndex, expectedKind);

    if (entry == ZR_NULL) {
        return ZR_NULL;
    }

    execution_member_sanitize_cache_entry_if_needed(function, cacheIndex, entry);
    return entry;
}

static SZrObjectPrototype *execution_member_resolve_receiver_prototype(SZrState *state,
                                                                       const SZrTypeValue *receiver) {
    SZrObject *object;

    if (state == ZR_NULL || receiver == ZR_NULL) {
        return ZR_NULL;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT &&
         receiver->type != ZR_VALUE_TYPE_ARRAY &&
         receiver->type != ZR_VALUE_TYPE_STRING) ||
        receiver->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;
    if (object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        return (SZrObjectPrototype *)object;
    }
    if (object != ZR_NULL && object->prototype != ZR_NULL) {
        return object->prototype;
    }
    if (state->global == ZR_NULL || receiver->type >= ZR_VALUE_TYPE_ENUM_MAX) {
        return ZR_NULL;
    }

    return state->global->basicTypeObjectPrototype[receiver->type];
}

static ZR_FORCE_INLINE SZrObject *execution_member_resolve_receiver_object(SZrState *state,
                                                                           const SZrTypeValue *receiver) {
    SZrObject *object;

    if (state == ZR_NULL || receiver == ZR_NULL ||
        (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        return ZR_NULL;
    }

    return object;
}

static void execution_member_clear_pic_slot(SZrFunctionCallSitePicSlot *slot) {
    if (slot == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(slot, 0, sizeof(*slot));
    slot->cachedDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
}

static void execution_member_clear_cache_entry(SZrFunction *function,
                                               TZrUInt16 cacheIndex,
                                               SZrFunctionCallSiteCacheEntry *entry,
                                               const TZrChar *reason) {
    TZrUInt32 index;

    if (entry == ZR_NULL) {
        return;
    }

    ZrCore_Profile_RecordMemoryCurrent(ZR_PROFILE_MEMORY_MEMBER_CACHE_INVALIDATION_COUNT, 1u);

    (void)function;
    (void)cacheIndex;
    (void)reason;
    entry->picSlotCount = 0;
    entry->picNextInsertIndex = 0;
    for (index = 0; index < ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY; index++) {
        execution_member_clear_pic_slot(&entry->picSlots[index]);
    }
}

static void execution_member_barrier_callsite_target(SZrState *state,
                                                     SZrFunction *function,
                                                     void *target) {
    if (state == ZR_NULL || function == ZR_NULL || target == ZR_NULL) {
        return;
    }

    ZrCore_RawObject_Barrier(
            state,
            ZR_CAST_RAW_OBJECT_AS_SUPER(function),
            ZR_CAST(SZrRawObject *, target));
}

static TZrBool execution_member_find_owner_descriptor(SZrObjectPrototype *receiverPrototype,
                                                      SZrString *memberName,
                                                      SZrObjectPrototype **outOwnerPrototype,
                                                      TZrUInt32 *outDescriptorIndex) {
    SZrObjectPrototype *ownerPrototype = receiverPrototype;

    if (outOwnerPrototype != ZR_NULL) {
        *outOwnerPrototype = ZR_NULL;
    }
    if (outDescriptorIndex != ZR_NULL) {
        *outDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    }
    if (receiverPrototype == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    while (ownerPrototype != ZR_NULL) {
        for (TZrUInt32 descriptorIndex = 0; descriptorIndex < ownerPrototype->memberDescriptorCount; descriptorIndex++) {
            SZrMemberDescriptor *descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
            descriptor->name = execution_member_refresh_forwarded_string(descriptor->name);
            if (descriptor->name != ZR_NULL && ZrCore_String_Equal(descriptor->name, memberName)) {
                if (outOwnerPrototype != ZR_NULL) {
                    *outOwnerPrototype = ownerPrototype;
                }
                if (outDescriptorIndex != ZR_NULL) {
                    *outDescriptorIndex = descriptorIndex;
                }
                return ZR_TRUE;
            }
        }
        ownerPrototype = ownerPrototype->superPrototype;
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool execution_member_owner_on_receiver_chain(
        const SZrObjectPrototype *receiverPrototype,
        const SZrObjectPrototype *ownerPrototype) {
    while (receiverPrototype != ZR_NULL) {
        if (receiverPrototype == ownerPrototype) {
            return ZR_TRUE;
        }
        receiverPrototype = receiverPrototype->superPrototype;
    }

    return ZR_FALSE;
}

static TZrBool execution_member_find_owner_descriptorless_callable(SZrState *state,
                                                                   SZrObjectPrototype *receiverPrototype,
                                                                   SZrString *memberName,
                                                                   SZrObjectPrototype **outOwnerPrototype) {
    if (outOwnerPrototype != ZR_NULL) {
        *outOwnerPrototype = ZR_NULL;
    }
    if (state == ZR_NULL || receiverPrototype == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    while (receiverPrototype != ZR_NULL) {
        const SZrTypeValue *resolvedValue =
                object_get_own_string_value_by_name_cached_unchecked(state, &receiverPrototype->super, memberName);

        if (resolvedValue != ZR_NULL &&
            (resolvedValue->type == ZR_VALUE_TYPE_FUNCTION || resolvedValue->type == ZR_VALUE_TYPE_CLOSURE) &&
            resolvedValue->value.object != ZR_NULL) {
            if (outOwnerPrototype != ZR_NULL) {
                *outOwnerPrototype = receiverPrototype;
            }
            return ZR_TRUE;
        }

        receiverPrototype = receiverPrototype->superPrototype;
    }

    return ZR_FALSE;
}

static TZrBool execution_member_try_resolve_bound_descriptor(SZrFunction *function,
                                                             const SZrFunctionCallSiteCacheEntry *entry,
                                                             SZrObjectPrototype *receiverPrototype,
                                                             SZrObjectPrototype **outOwnerPrototype,
                                                             TZrUInt32 *outDescriptorIndex) {
    const SZrFunctionMemberEntry *memberEntry;
    SZrObjectPrototype *ownerPrototype;

    if (outOwnerPrototype != ZR_NULL) {
        *outOwnerPrototype = ZR_NULL;
    }
    if (outDescriptorIndex != ZR_NULL) {
        *outDescriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    }

    if (function == ZR_NULL || entry == ZR_NULL || receiverPrototype == ZR_NULL ||
        function->memberEntries == ZR_NULL || entry->memberEntryIndex >= function->memberEntryLength ||
        function->prototypeInstances == ZR_NULL) {
        return ZR_FALSE;
    }

    memberEntry = &function->memberEntries[entry->memberEntryIndex];
    if (memberEntry->entryKind != ZR_FUNCTION_MEMBER_ENTRY_KIND_BOUND_DESCRIPTOR ||
        memberEntry->prototypeIndex >= function->prototypeInstancesLength) {
        return ZR_FALSE;
    }

    ownerPrototype = function->prototypeInstances[memberEntry->prototypeIndex];
    if (ownerPrototype == ZR_NULL || ownerPrototype->memberDescriptors == ZR_NULL ||
        memberEntry->descriptorIndex >= ownerPrototype->memberDescriptorCount ||
        !ZrCore_ObjectPrototype_DescriptorNameMatches(ownerPrototype, memberEntry->descriptorIndex, memberEntry->symbol) ||
        !execution_member_owner_on_receiver_chain(receiverPrototype, ownerPrototype)) {
        return ZR_FALSE;
    }

    if (outOwnerPrototype != ZR_NULL) {
        *outOwnerPrototype = ownerPrototype;
    }
    if (outDescriptorIndex != ZR_NULL) {
        *outDescriptorIndex = memberEntry->descriptorIndex;
    }

    return ZR_TRUE;
}

static void execution_member_store_pic_slot(SZrState *state,
                                            SZrFunction *function,
                                            TZrUInt16 cacheIndex,
                                            SZrFunctionCallSiteCacheEntry *entry,
                                            SZrObject *receiverObject,
                                            SZrObjectPrototype *receiverPrototype,
                                            SZrObjectPrototype *ownerPrototype,
                                            TZrUInt32 descriptorIndex,
                                            TZrBool isStatic) {
    TZrUInt32 slotIndex;
    SZrFunctionCallSitePicSlot *slot;
    SZrFunction *callableTarget;
    const SZrMemberDescriptor *descriptor;
    SZrString *cachedMemberName;
    SZrObject *cachedReceiverObject;
    SZrHashKeyValuePair *cachedReceiverPair;
    EZrFunctionCallSitePicAccessKind accessKind;
    TZrUInt8 slotFlags;
    EZrFunctionCallSitePicHotFieldKind hotFieldKind;
    const TZrChar *traceAction;

    if (entry == ZR_NULL || receiverPrototype == ZR_NULL || ownerPrototype == ZR_NULL) {
        return;
    }

    descriptor = ZR_NULL;
    accessKind = ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_NONE;
    callableTarget = ZR_NULL;
    if (descriptorIndex != ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
        if (ownerPrototype->memberDescriptors == ZR_NULL || descriptorIndex >= ownerPrototype->memberDescriptorCount) {
            return;
        }

        descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
        accessKind = execution_member_resolve_pic_access_kind(descriptor);
        callableTarget = ZrCore_Object_GetMemberCachedCallableTargetUnchecked(state, ownerPrototype, descriptorIndex);
    }
    cachedMemberName = ZR_NULL;
    cachedReceiverObject = ZR_NULL;
    cachedReceiverPair = ZR_NULL;
    slotFlags = 0u;
    hotFieldKind = ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE;
    if (accessKind == ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD || callableTarget != ZR_NULL) {
        if (descriptor != ZR_NULL && descriptor->name != ZR_NULL) {
            cachedMemberName = execution_member_refresh_forwarded_string(descriptor->name);
        }
        if (cachedMemberName == ZR_NULL) {
            cachedMemberName = execution_member_cache_resolve_name(function, entry->memberEntryIndex);
        }
    }
    if (descriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE &&
        callableTarget == ZR_NULL &&
        receiverObject != ZR_NULL) {
        cachedMemberName = execution_member_cache_resolve_name(function, entry->memberEntryIndex);
        if (cachedMemberName != ZR_NULL) {
            const SZrTypeValue *resolvedValue =
                    object_get_own_string_value_by_name_cached_unchecked(state, &ownerPrototype->super, cachedMemberName);

            if (resolvedValue != ZR_NULL &&
                (resolvedValue->type == ZR_VALUE_TYPE_FUNCTION || resolvedValue->type == ZR_VALUE_TYPE_CLOSURE) &&
                resolvedValue->value.object != ZR_NULL &&
                object_get_own_string_value_by_name_cached_unchecked(state, receiverObject, cachedMemberName) == ZR_NULL) {
                callableTarget = ZR_CAST(SZrFunction *, resolvedValue->value.object);
                cachedReceiverObject = receiverObject;
            }
        }
    }
    if (accessKind == ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD && receiverObject != ZR_NULL &&
        cachedMemberName != ZR_NULL) {
        hotFieldKind = execution_member_resolve_hot_field_kind(cachedMemberName);
        cachedReceiverPair = object_get_own_string_pair_by_name_cached_unchecked(state, receiverObject, cachedMemberName);
        if (cachedReceiverPair != ZR_NULL) {
            cachedReceiverObject = receiverObject;
        }
    }
    if (callableTarget != ZR_NULL && receiverObject != ZR_NULL && cachedMemberName != ZR_NULL &&
        object_get_own_string_value_by_name_cached_unchecked(state, receiverObject, cachedMemberName) == ZR_NULL) {
        cachedReceiverObject = receiverObject;
    }
    slotFlags = execution_member_resolve_pic_slot_flags(state, accessKind, cachedMemberName);

    if (execution_member_callsite_sanitize_enabled()) {
        garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-member-store-before", entry);
    }

    for (slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        slot = &entry->picSlots[slotIndex];
        if (slot->cachedReceiverPrototype == receiverPrototype) {
            slot->cachedOwnerPrototype = ownerPrototype;
            slot->cachedReceiverObject = cachedReceiverObject;
            slot->cachedReceiverPair = cachedReceiverPair;
            slot->cachedReceiverVersion = receiverPrototype->super.memberVersion;
            slot->cachedOwnerVersion = ownerPrototype->super.memberVersion;
            slot->cachedReceiverShapeId = receiverPrototype->shapeId;
            slot->cachedOwnerShapeId = ownerPrototype->shapeId;
            slot->cachedReceiverShapeGeneration = receiverPrototype->shapeGeneration;
            slot->cachedOwnerShapeGeneration = ownerPrototype->shapeGeneration;
            slot->cachedDescriptorIndex = descriptorIndex;
            slot->cachedIsStatic = (TZrUInt8)((isStatic ? ZR_TRUE : ZR_FALSE) | slotFlags);
            slot->cachedAccessKind = (TZrUInt8)accessKind;
            slot->cachedHotFieldKind = (TZrUInt16)hotFieldKind;
            slot->cachedFunction = callableTarget;
            slot->cachedMemberName = cachedMemberName;
            execution_member_barrier_callsite_target(state,
                                                      function,
                                                      receiverPrototype);
            execution_member_barrier_callsite_target(state,
                                                      function,
                                                      cachedReceiverObject);
            execution_member_barrier_callsite_target(state,
                                                      function,
                                                      ownerPrototype);
            execution_member_barrier_callsite_target(state,
                                                      function,
                                                      callableTarget);
            execution_member_barrier_callsite_target(state,
                                                      function,
                                                      cachedMemberName);
            garbage_collector_record_callsite_cache_pic_write(function,
                                                              cacheIndex,
                                                              slotIndex,
                                                              "member-store",
                                                              "update",
                                                              entry,
                                                              slot);
            if (execution_member_callsite_sanitize_enabled()) {
                garbage_collector_sanitize_callsite_cache_pic(function,
                                                              cacheIndex,
                                                              "runtime-member-store-after",
                                                              entry);
            }
            return;
        }
    }

    if (entry->picSlotCount < ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
        slotIndex = entry->picSlotCount++;
        traceAction = "insert";
    } else {
        slotIndex = entry->picNextInsertIndex % ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY;
        traceAction = "replace";
    }
    entry->picNextInsertIndex = (slotIndex + 1u) % ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY;

    slot = &entry->picSlots[slotIndex];
    execution_member_clear_pic_slot(slot);
    slot->cachedReceiverPrototype = receiverPrototype;
    slot->cachedOwnerPrototype = ownerPrototype;
    slot->cachedReceiverObject = cachedReceiverObject;
    slot->cachedReceiverPair = cachedReceiverPair;
    slot->cachedReceiverVersion = receiverPrototype->super.memberVersion;
    slot->cachedOwnerVersion = ownerPrototype->super.memberVersion;
    slot->cachedReceiverShapeId = receiverPrototype->shapeId;
    slot->cachedOwnerShapeId = ownerPrototype->shapeId;
    slot->cachedReceiverShapeGeneration = receiverPrototype->shapeGeneration;
    slot->cachedOwnerShapeGeneration = ownerPrototype->shapeGeneration;
    slot->cachedDescriptorIndex = descriptorIndex;
    slot->cachedIsStatic = (TZrUInt8)((isStatic ? ZR_TRUE : ZR_FALSE) | slotFlags);
    slot->cachedAccessKind = (TZrUInt8)accessKind;
    slot->cachedHotFieldKind = (TZrUInt16)hotFieldKind;
    slot->cachedFunction = callableTarget;
    slot->cachedMemberName = cachedMemberName;
    execution_member_barrier_callsite_target(state, function, receiverPrototype);
    execution_member_barrier_callsite_target(state, function, cachedReceiverObject);
    execution_member_barrier_callsite_target(state, function, ownerPrototype);
    execution_member_barrier_callsite_target(state, function, callableTarget);
    execution_member_barrier_callsite_target(state, function, cachedMemberName);
    garbage_collector_record_callsite_cache_pic_write(function,
                                                      cacheIndex,
                                                      slotIndex,
                                                      "member-store",
                                                      traceAction,
                                                      entry,
                                                      slot);
    if (execution_member_callsite_sanitize_enabled()) {
        garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-member-store-after", entry);
    }
}

static void execution_member_refresh_cache(SZrState *state,
                                           SZrFunction *function,
                                           TZrUInt16 cacheIndex,
                                           SZrFunctionCallSiteCacheEntry *entry,
                                           SZrTypeValue *receiver,
                                           SZrString *memberName) {
    SZrObject *receiverObject;
    SZrObjectPrototype *receiverPrototype;
    SZrObjectPrototype *ownerPrototype = ZR_NULL;
    TZrUInt32 descriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;

    if (state == ZR_NULL || entry == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL) {
        return;
    }

    receiverObject = execution_member_resolve_receiver_object(state, receiver);
    receiverPrototype = execution_member_resolve_receiver_prototype(state, receiver);
    if (receiverPrototype == ZR_NULL) {
        return;
    }

    if (!execution_member_try_resolve_bound_descriptor(function,
                                                       entry,
                                                       receiverPrototype,
                                                       &ownerPrototype,
                                                       &descriptorIndex) &&
        !execution_member_find_owner_descriptor(receiverPrototype, memberName, &ownerPrototype, &descriptorIndex)) {
        if (!execution_member_find_owner_descriptorless_callable(state, receiverPrototype, memberName, &ownerPrototype)) {
            return;
        }
        descriptorIndex = ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE;
    }

    execution_member_store_pic_slot(state,
                                    function,
                                    cacheIndex,
                                    entry,
                                    receiverObject,
                                    receiverPrototype,
                                    ownerPrototype,
                                    descriptorIndex,
                                    descriptorIndex != ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE
                                            ? ownerPrototype->memberDescriptors[descriptorIndex].isStatic
                                            : ZR_FALSE);
}

static ZR_FORCE_INLINE TZrBool execution_member_cached_get_requires_result_anchor(
        const SZrMemberDescriptor *descriptor) {
    if (descriptor == ZR_NULL) {
        return ZR_TRUE;
    }

    return descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY && descriptor->getterFunction != ZR_NULL;
}

static ZR_FORCE_INLINE TZrBool execution_member_cached_slot_versions_match(
        const SZrFunctionCallSitePicSlot *slot) {
    if (slot == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL || slot->cachedOwnerPrototype == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((slot->cachedReceiverShapeId != 0u &&
         slot->cachedReceiverPrototype->shapeId != slot->cachedReceiverShapeId) ||
        (slot->cachedOwnerShapeId != 0u &&
         slot->cachedOwnerPrototype->shapeId != slot->cachedOwnerShapeId) ||
        (slot->cachedReceiverShapeGeneration != 0u &&
         slot->cachedReceiverPrototype->shapeGeneration != slot->cachedReceiverShapeGeneration) ||
        (slot->cachedOwnerShapeGeneration != 0u &&
         slot->cachedOwnerPrototype->shapeGeneration != slot->cachedOwnerShapeGeneration)) {
        return ZR_FALSE;
    }
    return slot->cachedReceiverPrototype->super.memberVersion == slot->cachedReceiverVersion &&
           slot->cachedOwnerPrototype->super.memberVersion == slot->cachedOwnerVersion;
}

static ZR_FORCE_INLINE void execution_member_refresh_exact_receiver_slot_versions(
        SZrFunctionCallSitePicSlot *slot) {
    ZR_ASSERT(slot != ZR_NULL);

    if (slot->cachedReceiverPrototype != ZR_NULL) {
        slot->cachedReceiverVersion = slot->cachedReceiverPrototype->super.memberVersion;
        slot->cachedReceiverShapeId = slot->cachedReceiverPrototype->shapeId;
        slot->cachedReceiverShapeGeneration = slot->cachedReceiverPrototype->shapeGeneration;
    }
    if (slot->cachedOwnerPrototype != ZR_NULL) {
        slot->cachedOwnerVersion = slot->cachedOwnerPrototype->super.memberVersion;
        slot->cachedOwnerShapeId = slot->cachedOwnerPrototype->shapeId;
        slot->cachedOwnerShapeGeneration = slot->cachedOwnerPrototype->shapeGeneration;
    }
}

static ZR_FORCE_INLINE SZrObject *execution_member_try_exact_cached_receiver_object_fast(
        const SZrTypeValue *receiver,
        const SZrFunctionCallSitePicSlot *slot) {
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(slot != ZR_NULL);

    if (slot->cachedReceiverObject == ZR_NULL ||
        (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object != ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverObject)) {
        return ZR_NULL;
    }

    return (SZrObject *)receiver->value.object;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_pair_get(
        SZrState *state,
        SZrFunctionCallSitePicSlot *slot,
        SZrTypeValue *result) {
    const SZrTypeValue *sourceValue;
    SZrProfileRuntime *runtime;
    TZrBool recordHelpers;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(slot != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (slot->cachedReceiverPair == ZR_NULL) {
        return ZR_FALSE;
    }

    sourceValue = &slot->cachedReceiverPair->value;
    ZrCore_Profile_RecordMemoryFromState(
            state, ZR_PROFILE_MEMORY_VALUE_COPY_BYTES, (TZrUInt64)sizeof(SZrTypeValue));
    runtime = execution_member_profile_runtime(state);
    recordHelpers = runtime != ZR_NULL && runtime->recordHelpers;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]++;
        runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
    }

    if (ZR_LIKELY(execution_member_can_copy_transient_result_by_bits(state, result, sourceValue))) {
        *result = *sourceValue;
        return ZR_TRUE;
    }

    ZrCore_Value_CopyNoProfile(state, result, sourceValue);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_can_use_exact_receiver_pair_hit(
        SZrFunctionCallSitePicSlot *slot,
        const SZrObject *receiverObject) {
    ZR_ASSERT(slot != ZR_NULL);

    return receiverObject != ZR_NULL &&
           slot->cachedReceiverObject == receiverObject &&
           slot->cachedReceiverPair != ZR_NULL;
}

static ZR_FORCE_INLINE const SZrMemberDescriptor *execution_member_try_get_cached_slot_descriptor(
        const SZrFunctionCallSitePicSlot *slot) {
    if (slot == ZR_NULL || slot->cachedOwnerPrototype == ZR_NULL || slot->cachedOwnerPrototype->memberDescriptors == ZR_NULL ||
        slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE ||
        slot->cachedDescriptorIndex >= slot->cachedOwnerPrototype->memberDescriptorCount) {
        return ZR_NULL;
    }

    return &slot->cachedOwnerPrototype->memberDescriptors[slot->cachedDescriptorIndex];
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_pair_set(
        SZrState *state,
        SZrObject *receiverObject,
        SZrFunctionCallSitePicSlot *slot,
        const SZrTypeValue *assignedValue) {
    SZrProfileRuntime *runtime;
    TZrBool recordHelpers;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiverObject != ZR_NULL);
    ZR_ASSERT(slot != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);

    if (slot->cachedReceiverPair == ZR_NULL) {
        return ZR_FALSE;
    }

    runtime = execution_member_profile_runtime(state);
    recordHelpers = runtime != ZR_NULL && runtime->recordHelpers;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]++;
    }
    if ((slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u &&
        object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                state, receiverObject, slot->cachedReceiverPair, assignedValue)) {
        ZrCore_Profile_RecordMemoryFromState(
                state, ZR_PROFILE_MEMORY_VALUE_COPY_BYTES, (TZrUInt64)sizeof(SZrTypeValue));
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        return ZR_TRUE;
    }
    if (object_try_set_existing_pair_plain_value_fast_unchecked(
                state, receiverObject, slot->cachedReceiverPair, assignedValue)) {
        ZrCore_Profile_RecordMemoryFromState(
                state, ZR_PROFILE_MEMORY_VALUE_COPY_BYTES, (TZrUInt64)sizeof(SZrTypeValue));
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        return ZR_TRUE;
    }
    ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(
            state, receiverObject, slot->cachedReceiverPair, assignedValue);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_object_get(
        SZrState *state,
        SZrObject *object,
        SZrFunctionCallSitePicSlot *slot,
        SZrString *memberName,
        SZrTypeValue *result);

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_object_set(
        SZrState *state,
        SZrObject *object,
        SZrFunctionCallSitePicSlot *slot,
        SZrString *memberName,
        const SZrTypeValue *assignedValue);

static ZR_FORCE_INLINE TZrBool execution_member_string_equals_literal(SZrString *stringValue,
                                                                      const TZrChar *literal) {
    const TZrChar *nativeString;

    if (stringValue == ZR_NULL || literal == ZR_NULL) {
        return ZR_FALSE;
    }

    nativeString = ZrCore_String_GetNativeString(stringValue);
    return nativeString != ZR_NULL && strcmp(nativeString, literal) == 0;
}

static ZR_FORCE_INLINE EZrFunctionCallSitePicHotFieldKind execution_member_resolve_hot_field_kind(
        SZrString *memberName) {
    if (execution_member_string_equals_literal(memberName, "__zr_items") ||
        execution_member_string_equals_literal(memberName, "__zr_entries")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITEMS;
    }
    if (execution_member_string_equals_literal(memberName, "length") ||
        execution_member_string_equals_literal(memberName, "count") ||
        execution_member_string_equals_literal(memberName, "first")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_LENGTH;
    }
    if (execution_member_string_equals_literal(memberName, "capacity") ||
        execution_member_string_equals_literal(memberName, "last") ||
        execution_member_string_equals_literal(memberName, "second")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_CAPACITY;
    }
    if (execution_member_string_equals_literal(memberName, "__zr_source")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_SOURCE;
    }
    if (execution_member_string_equals_literal(memberName, "current") ||
        execution_member_string_equals_literal(memberName, "value")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_CURRENT;
    }
    if (execution_member_string_equals_literal(memberName, "__zr_index") ||
        execution_member_string_equals_literal(memberName, "previous")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_INDEX;
    }
    if (execution_member_string_equals_literal(memberName, "__zr_nextNode") ||
        execution_member_string_equals_literal(memberName, "next")) {
        return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_NEXT_NODE;
    }

    return ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair **execution_member_hot_field_pair_slot(
        SZrObject *object,
        EZrFunctionCallSitePicHotFieldKind fieldKind) {
    if (object == ZR_NULL) {
        return ZR_NULL;
    }

    switch (fieldKind) {
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITEMS:
            return &object->cachedHiddenItemsPair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_LENGTH:
            return &object->cachedLengthPair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_CAPACITY:
            return &object->cachedCapacityPair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_SOURCE:
            return &object->cachedIteratorSourcePair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_CURRENT:
            return &object->cachedIteratorCurrentPair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_INDEX:
            return &object->cachedIteratorIndexPair;
        case ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_ITERATOR_NEXT_NODE:
            return &object->cachedIteratorNextNodePair;
        default:
            break;
    }

    return ZR_NULL;
}

static ZR_FORCE_INLINE void execution_member_refresh_cached_instance_field_slot(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrFunctionCallSitePicSlot *slot,
        SZrObject *receiverObject);

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_same_prototype_instance_field_get(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrFunctionCallSitePicSlot *slot,
        SZrObject *receiverObject,
        SZrTypeValue *result) {
    SZrString *memberName;

    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || slot == ZR_NULL ||
        receiverObject == ZR_NULL || result == ZR_NULL ||
        (EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        slot->cachedReceiverPrototype == ZR_NULL ||
        receiverObject->prototype != slot->cachedReceiverPrototype ||
        !execution_member_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
    if (memberName == ZR_NULL ||
        !execution_member_try_cached_instance_field_object_get(state, receiverObject, slot, memberName, result)) {
        return ZR_FALSE;
    }

    execution_member_refresh_cached_instance_field_slot(state, function, cacheIndex, entry, slot, receiverObject);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

/* A constructor writes fields that the new object does not have yet. Fields whose names share a bucket are common, so
 * the names in it are compared. */
static ZR_FORCE_INLINE TZrBool execution_member_try_add_cached_instance_field(SZrState *state,
                                                                              SZrObject *object,
                                                                              const SZrFunctionCallSitePicSlot *slot,
                                                                              SZrString *memberName,
                                                                              const SZrTypeValue *assignedValue) {
    const SZrObjectPrototype *owner = slot->cachedOwnerPrototype;
    const SZrHashSet *map = &object->nodeMap;
    const SZrMemberDescriptor *descriptor;
    const SZrHashKeyValuePair *pair;
    SZrTypeValue key;

    if ((object->internalType != ZR_OBJECT_INTERNAL_TYPE_OBJECT &&
         object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT) ||
        !map->isValid || map->buckets == ZR_NULL || map->capacity == 0u ||
        owner->memberDescriptors == ZR_NULL || slot->cachedDescriptorIndex >= owner->memberDescriptorCount) {
        return ZR_FALSE;
    }
    descriptor = &owner->memberDescriptors[slot->cachedDescriptorIndex];
    if (descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_FIELD || descriptor->isStatic || !descriptor->isWritable ||
        descriptor->name != memberName) {
        return ZR_FALSE;
    }
    pair = map->buckets[ZR_HASH_MOD(ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)->hash, map->capacity)];
    for (; pair != ZR_NULL; pair = pair->next) {
        if (pair->key.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)) {
            return ZR_FALSE;
        }
    }
    execution_member_make_key(state, memberName, &key);
    return ZrCore_Object_TryAddPlainStringEntry(state, object, &key, assignedValue);
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_same_prototype_instance_field_set(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrFunctionCallSitePicSlot *slot,
        SZrObject *receiverObject,
        const SZrTypeValue *assignedValue) {
    SZrString *memberName;

    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || slot == ZR_NULL ||
        receiverObject == ZR_NULL || assignedValue == ZR_NULL ||
        (EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        slot->cachedReceiverPrototype == ZR_NULL ||
        receiverObject->prototype != slot->cachedReceiverPrototype ||
        !execution_member_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    if (execution_member_try_add_cached_instance_field(state, receiverObject, slot, memberName, assignedValue)) {
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (!execution_member_try_cached_instance_field_object_set(state, receiverObject, slot, memberName, assignedValue)) {
        return ZR_FALSE;
    }

    execution_member_refresh_cached_instance_field_slot(state, function, cacheIndex, entry, slot, receiverObject);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_single_slot_exact_receiver_pair_get_hot_fast(
        SZrState *state,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        SZrTypeValue *result) {
    SZrFunctionCallSitePicSlot *slot;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (entry->picSlotCount != 1u) {
        return ZR_FALSE;
    }

    slot = &entry->picSlots[0];
    if (execution_member_try_exact_cached_receiver_object_fast(receiver, slot) == ZR_NULL ||
        slot->cachedReceiverPair == ZR_NULL ||
        !execution_member_try_cached_instance_field_pair_get(state, slot, result)) {
        return ZR_FALSE;
    }
    execution_member_refresh_exact_receiver_slot_versions(slot);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_single_slot_exact_receiver_pair_set_hot_fast(
        SZrState *state,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);

    if (entry->picSlotCount != 1u) {
        return ZR_FALSE;
    }

    slot = &entry->picSlots[0];
    receiverObject = execution_member_try_exact_cached_receiver_object_fast(receiver, slot);
    if (receiverObject == ZR_NULL ||
        slot->cachedReceiverPair == ZR_NULL ||
        !execution_member_try_cached_instance_field_pair_set(state, receiverObject, slot, assignedValue)) {
        return ZR_FALSE;
    }

    execution_member_refresh_exact_receiver_slot_versions(slot);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_object_get(
        SZrState *state,
        SZrObject *object,
        SZrFunctionCallSitePicSlot *slot,
        SZrString *memberName,
        SZrTypeValue *result) {
    SZrHashKeyValuePair **hotPairSlot;
    SZrHashKeyValuePair *pair;
    const SZrTypeValue *resolvedValue;

    if (state == ZR_NULL || object == ZR_NULL || memberName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    hotPairSlot = execution_member_hot_field_pair_slot(
            object,
            slot != ZR_NULL ? (EZrFunctionCallSitePicHotFieldKind)slot->cachedHotFieldKind
                            : ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE);
    pair = hotPairSlot != ZR_NULL
                   ? object_try_match_cached_string_pair_by_name_unchecked(state, *hotPairSlot, memberName)
                   : ZR_NULL;
    if (pair == ZR_NULL) {
        pair = object_get_own_string_pair_by_name_cached_unchecked(state, object, memberName);
        if (pair != ZR_NULL && hotPairSlot != ZR_NULL) {
            *hotPairSlot = pair;
        }
    }
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    resolvedValue = &pair->value;
    execution_member_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
    execution_member_copy_value_profiled(state, result, resolvedValue);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_instance_field_object_set(
        SZrState *state,
        SZrObject *object,
        SZrFunctionCallSitePicSlot *slot,
        SZrString *memberName,
        const SZrTypeValue *assignedValue) {
    SZrHashKeyValuePair **hotPairSlot;
    SZrHashKeyValuePair *pair;

    if (state == ZR_NULL || object == ZR_NULL || memberName == ZR_NULL || assignedValue == ZR_NULL) {
        return ZR_FALSE;
    }

    hotPairSlot = execution_member_hot_field_pair_slot(
            object,
            slot != ZR_NULL ? (EZrFunctionCallSitePicHotFieldKind)slot->cachedHotFieldKind
                            : ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE);
    pair = hotPairSlot != ZR_NULL
                   ? object_try_match_cached_string_pair_by_name_unchecked(state, *hotPairSlot, memberName)
                   : ZR_NULL;
    if (pair == ZR_NULL) {
        pair = object_get_own_string_pair_by_name_cached_unchecked(state, object, memberName);
        if (pair != ZR_NULL && hotPairSlot != ZR_NULL) {
            *hotPairSlot = pair;
        }
    }
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    execution_member_record_helper(state, ZR_PROFILE_HELPER_SET_MEMBER);
    if (slot != ZR_NULL && (slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u &&
        object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(state, object, pair, assignedValue)) {
        execution_member_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
        return ZR_TRUE;
    }
    if (object_try_set_existing_pair_plain_value_fast_unchecked(state, object, pair, assignedValue)) {
        execution_member_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
        return ZR_TRUE;
    }
    ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(state, object, pair, assignedValue);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void execution_member_refresh_cached_instance_field_slot(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrFunctionCallSitePicSlot *slot,
        SZrObject *receiverObject) {
    SZrHashKeyValuePair *resolvedPair;
    SZrFunctionCallSitePicSlot *mutableSlot;

    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || slot == ZR_NULL || receiverObject == ZR_NULL ||
        (EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
        return;
    }

    resolvedPair = receiverObject->cachedStringLookupPair;
    mutableSlot = (SZrFunctionCallSitePicSlot *)slot;
    if (slot->cachedReceiverPrototype == ZR_NULL || slot->cachedOwnerPrototype == ZR_NULL) {
        if (resolvedPair != ZR_NULL) {
            mutableSlot->cachedReceiverObject = receiverObject;
            mutableSlot->cachedReceiverPair = resolvedPair;
            execution_member_barrier_callsite_target(state, function, receiverObject);
            if (ZR_UNLIKELY(execution_member_callsite_sanitize_enabled())) {
                TZrUInt32 slotIndex = (TZrUInt32)(mutableSlot - entry->picSlots);
                garbage_collector_record_callsite_cache_pic_write(
                        function, cacheIndex, slotIndex, "member-refresh", "exact-receiver-pair", entry, mutableSlot);
                garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-member-refresh-after", entry);
            }
        }
        return;
    }

    if (resolvedPair != ZR_NULL) {
        if (ZR_UNLIKELY(execution_member_callsite_sanitize_enabled())) {
            TZrUInt32 slotIndex = (TZrUInt32)(mutableSlot - entry->picSlots);
            garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-member-refresh-before", entry);
            mutableSlot->cachedReceiverObject = receiverObject;
            mutableSlot->cachedReceiverPair = resolvedPair;
            mutableSlot->cachedReceiverVersion = mutableSlot->cachedReceiverPrototype->super.memberVersion;
            mutableSlot->cachedOwnerVersion = mutableSlot->cachedOwnerPrototype->super.memberVersion;
            mutableSlot->cachedReceiverShapeId = mutableSlot->cachedReceiverPrototype->shapeId;
            mutableSlot->cachedOwnerShapeId = mutableSlot->cachedOwnerPrototype->shapeId;
            mutableSlot->cachedReceiverShapeGeneration = mutableSlot->cachedReceiverPrototype->shapeGeneration;
            mutableSlot->cachedOwnerShapeGeneration = mutableSlot->cachedOwnerPrototype->shapeGeneration;
            execution_member_barrier_callsite_target(state, function, receiverObject);
            garbage_collector_record_callsite_cache_pic_write(
                    function, cacheIndex, slotIndex, "member-refresh", "exact-receiver-pair", entry, mutableSlot);
            garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-member-refresh-after", entry);
            return;
        }
        mutableSlot->cachedReceiverObject = receiverObject;
        mutableSlot->cachedReceiverPair = resolvedPair;
        mutableSlot->cachedReceiverVersion = mutableSlot->cachedReceiverPrototype->super.memberVersion;
        mutableSlot->cachedOwnerVersion = mutableSlot->cachedOwnerPrototype->super.memberVersion;
        mutableSlot->cachedReceiverShapeId = mutableSlot->cachedReceiverPrototype->shapeId;
        mutableSlot->cachedOwnerShapeId = mutableSlot->cachedOwnerPrototype->shapeId;
        mutableSlot->cachedReceiverShapeGeneration = mutableSlot->cachedReceiverPrototype->shapeGeneration;
        mutableSlot->cachedOwnerShapeGeneration = mutableSlot->cachedOwnerPrototype->shapeGeneration;
        execution_member_barrier_callsite_target(state, function, receiverObject);
        return;
    }

    execution_member_store_pic_slot(state,
                                    function,
                                    cacheIndex,
                                    entry,
                                    receiverObject,
                                    slot->cachedReceiverPrototype,
                                    slot->cachedOwnerPrototype,
                                    slot->cachedDescriptorIndex,
                                    (TZrBool)((slot->cachedIsStatic & ZR_TRUE) != 0u));
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_callable_receiver_hit(
        SZrState *state,
        SZrObject *receiverObject,
        const SZrFunctionCallSitePicSlot *slot,
        SZrTypeValue *result) {
    if (state == ZR_NULL || receiverObject == ZR_NULL || slot == ZR_NULL || result == ZR_NULL ||
        slot->cachedFunction == ZR_NULL || slot->cachedReceiverObject == ZR_NULL) {
        return ZR_FALSE;
    }
    if (receiverObject != slot->cachedReceiverObject) {
        return ZR_FALSE;
    }

    execution_member_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
    ZrCore_Value_InitAsRawObject(state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedFunction));
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_resolve_cached_known_vm_function_entry_impl(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrTypeValue *receiver,
        SZrFunction **outFunction,
        TZrUInt32 *outArgumentCount) {
    SZrObject *receiverObject;
    if (outArgumentCount != ZR_NULL) {
        *outArgumentCount = entry->argumentCount;
    }

    if (entry->picSlotCount == 0 || entry->argumentCount == 0) {
        return ZR_FALSE;
    }

    if (entry->picSlotCount == 1u) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[0];

        if (slot->cachedFunction != ZR_NULL && slot->cachedReceiverObject != ZR_NULL) {
            receiverObject = execution_member_try_exact_cached_receiver_object_fast(receiver, slot);
            if (receiverObject != ZR_NULL) {
                if (ZR_UNLIKELY(slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL)) {
                    execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
                    return ZR_FALSE;
                }
                if (ZR_UNLIKELY(receiverObject->prototype != slot->cachedReceiverPrototype)) {
                    return ZR_FALSE;
                }
                if (ZR_UNLIKELY(!execution_member_cached_slot_versions_match(slot))) {
                    execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
                    return ZR_FALSE;
                }
                if (ZR_UNLIKELY(slot->cachedFunction->closureValueLength != 0u)) {
                    return ZR_FALSE;
                }

                if (outFunction != ZR_NULL) {
                    *outFunction = slot->cachedFunction;
                }
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
        }
    }

    receiverObject = execution_member_resolve_receiver_object(state, receiver);
    if (receiverObject == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];

        if (slot->cachedFunction == ZR_NULL || slot->cachedReceiverObject != receiverObject) {
            continue;
        }
        if (slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
            return ZR_FALSE;
        }
        if (receiverObject->prototype != slot->cachedReceiverPrototype) {
            continue;
        }
        if (!execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }
        if (slot->cachedFunction->closureValueLength != 0) {
            return ZR_FALSE;
        }

        if (outFunction != ZR_NULL) {
            *outFunction = slot->cachedFunction;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

TZrBool execution_member_try_resolve_cached_known_vm_function_entry(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrTypeValue *receiver,
        SZrFunction **outFunction,
        TZrUInt32 *outArgumentCount) {
    if (outFunction != ZR_NULL) {
        *outFunction = ZR_NULL;
    }
    if (outArgumentCount != ZR_NULL) {
        *outArgumentCount = 0u;
    }
    if (state == ZR_NULL || function == ZR_NULL || receiver == ZR_NULL || entry == ZR_NULL) {
        return ZR_FALSE;
    }

    return execution_member_try_resolve_cached_known_vm_function_entry_impl(
            state, function, cacheIndex, entry, receiver, outFunction, outArgumentCount);
}

TZrBool execution_member_try_resolve_cached_known_vm_function(SZrState *state,
                                                              SZrFunction *function,
                                                              TZrUInt16 cacheIndex,
                                                              SZrTypeValue *receiver,
                                                              SZrFunction **outFunction,
                                                              TZrUInt32 *outArgumentCount) {
    SZrFunctionCallSiteCacheEntry *entry =
            execution_member_get_cache_entry_fast(function, cacheIndex, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);

    return execution_member_try_resolve_cached_known_vm_function_entry(
            state, function, cacheIndex, entry, receiver, outFunction, outArgumentCount);
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_single_slot_receiver_fast_get(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrTypeValue *receiver,
        SZrTypeValue *result) {
    SZrFunctionCallSitePicSlot *slot;
    SZrString *memberName = ZR_NULL;

    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || receiverObject == ZR_NULL || receiver == ZR_NULL ||
        result == ZR_NULL || entry->picSlotCount != 1u) {
        return ZR_FALSE;
    }

    slot = &entry->picSlots[0];
    if (slot->cachedReceiverObject != receiverObject) {
        if (execution_member_try_cached_same_prototype_instance_field_get(
                    state, function, cacheIndex, entry, slot, receiverObject, result)) {
            return ZR_TRUE;
        }
        return ZR_FALSE;
    }
    if (execution_member_can_use_exact_receiver_pair_hit(slot, receiverObject) &&
        execution_member_try_cached_instance_field_pair_get(state, slot, result)) {
        execution_member_refresh_exact_receiver_slot_versions(slot);
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind == ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
        memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
        if (memberName != ZR_NULL &&
            execution_member_try_cached_instance_field_object_get(state, receiverObject, slot, memberName, result)) {
            execution_member_refresh_cached_instance_field_slot(
                    state, function, cacheIndex, entry, slot, receiverObject);
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
    }
    if (slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
        return ZR_FALSE;
    }
    if (!execution_member_cached_slot_versions_match(slot)) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
        return ZR_FALSE;
    }
    if (slot->cachedFunction != ZR_NULL) {
        execution_member_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
        ZrCore_Value_InitAsRawObject(state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedFunction));
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
        return ZR_FALSE;
    }

    {
        const SZrMemberDescriptor *descriptor = execution_member_try_get_cached_slot_descriptor(slot);
        SZrTypeValue stableReceiver;
        SZrTypeValue stableResult;
        SZrFunctionStackAnchor resultAnchor;
        TZrBool hasResultAnchor;
        SZrTypeValue *targetResult = result;

        if (!execution_member_cached_get_requires_result_anchor(descriptor)) {
            if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                        state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, result)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }

        stableReceiver = *receiver;
        hasResultAnchor = execution_member_try_anchor_stack_value(state, result, &resultAnchor);
        if (hasResultAnchor) {
            execution_member_reset_local_value_profiled(state, &stableResult);
            targetResult = &stableResult;
        }
        if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                    state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, targetResult)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
            return ZR_FALSE;
        }
        if (hasResultAnchor) {
            result = execution_member_restore_anchored_result(state, result, &resultAnchor);
            ZrCore_Value_Copy(state, result, &stableResult);
        }

        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_multi_slot_exact_receiver_fast_get(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrTypeValue *receiver,
        SZrTypeValue *result) {
    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || receiverObject == ZR_NULL || receiver == ZR_NULL ||
        result == ZR_NULL || entry->picSlotCount <= 1u) {
        return ZR_FALSE;
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        SZrString *memberName = ZR_NULL;
        TZrBool needsCachedNameBackfill = ZR_FALSE;

        if (execution_member_can_use_exact_receiver_pair_hit(slot, receiverObject) &&
            execution_member_try_cached_instance_field_pair_get(state, slot, result)) {
            execution_member_refresh_exact_receiver_slot_versions(slot);
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        if (slot->cachedReceiverObject != receiverObject) {
            continue;
        }

        if (slot->cachedOwnerPrototype != ZR_NULL && slot->cachedReceiverPrototype != ZR_NULL &&
            !execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }
        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            needsCachedNameBackfill = (TZrBool)(slot->cachedMemberName == ZR_NULL);
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (needsCachedNameBackfill && memberName != ZR_NULL) {
                execution_member_backfill_multi_slot_instance_field_cached_name(state, function, entry, memberName);
            }
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_get(state, receiverObject, slot, memberName, result)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
        }
        if (slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
            return ZR_FALSE;
        }
        if (slot->cachedFunction != ZR_NULL) {
            execution_member_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
            ZrCore_Value_InitAsRawObject(state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedFunction));
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        {
            const SZrMemberDescriptor *descriptor = execution_member_try_get_cached_slot_descriptor(slot);
            SZrTypeValue stableReceiver;
            SZrTypeValue stableResult;
            SZrFunctionStackAnchor resultAnchor;
            TZrBool hasResultAnchor;
            SZrTypeValue *targetResult = result;

            if (!execution_member_cached_get_requires_result_anchor(descriptor)) {
            if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                        state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, result)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }

            stableReceiver = *receiver;
            hasResultAnchor = execution_member_try_anchor_stack_value(state, result, &resultAnchor);
            if (hasResultAnchor) {
                execution_member_reset_local_value_profiled(state, &stableResult);
                targetResult = &stableResult;
            }
            if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                        state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, targetResult)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }
            if (hasResultAnchor) {
                result = execution_member_restore_anchored_result(state, result, &resultAnchor);
                ZrCore_Value_Copy(state, result, &stableResult);
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_multi_slot_get(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrObjectPrototype *receiverPrototype,
        SZrTypeValue *receiver,
        SZrTypeValue *result) {
    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        SZrString *memberName = ZR_NULL;
        TZrBool prototypeHit = receiverPrototype != ZR_NULL && slot->cachedReceiverPrototype == receiverPrototype;
        TZrBool needsCachedNameBackfill = ZR_FALSE;

        if (!prototypeHit) {
            continue;
        }

        if (slot->cachedOwnerPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (!execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }

        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            needsCachedNameBackfill = (TZrBool)(slot->cachedMemberName == ZR_NULL);
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (needsCachedNameBackfill && memberName != ZR_NULL) {
                execution_member_backfill_multi_slot_instance_field_cached_name(state, function, entry, memberName);
            }
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_get(state, receiverObject, slot, memberName, result)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
            if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "instance-field-miss");
                return ZR_FALSE;
            }
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (slot->cachedFunction != ZR_NULL) {
            if (!ZrCore_Object_GetMemberCachedCallableUnchecked(state,
                                                                receiver,
                                                                slot->cachedOwnerPrototype,
                                                                slot->cachedDescriptorIndex,
                                                                slot->cachedFunction,
                                                                result)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        {
            const SZrMemberDescriptor *descriptor = execution_member_try_get_cached_slot_descriptor(slot);
            SZrTypeValue stableReceiver;
            SZrTypeValue stableResult;
            SZrFunctionStackAnchor resultAnchor;
            TZrBool hasResultAnchor;
            SZrTypeValue *targetResult = result;

            if (!execution_member_cached_get_requires_result_anchor(descriptor)) {
            if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                        state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, result)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }

            stableReceiver = *receiver;
            hasResultAnchor = execution_member_try_anchor_stack_value(state, result, &resultAnchor);
            if (hasResultAnchor) {
                execution_member_reset_local_value_profiled(state, &stableResult);
                targetResult = &stableResult;
            }
            if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(
                        state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, targetResult)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }
            if (hasResultAnchor) {
                result = execution_member_restore_anchored_result(state, result, &resultAnchor);
                ZrCore_Value_Copy(state, result, &stableResult);
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_single_slot_receiver_fast_set(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        TZrBool stackOperandsGuaranteed) {
    SZrFunctionCallSitePicSlot *slot;
    SZrString *memberName = ZR_NULL;

    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || receiverObject == ZR_NULL || receiver == ZR_NULL ||
        assignedValue == ZR_NULL || entry->picSlotCount != 1u) {
        return ZR_FALSE;
    }

    slot = &entry->picSlots[0];
    if (slot->cachedReceiverObject != receiverObject) {
        if (execution_member_try_cached_same_prototype_instance_field_set(
                    state, function, cacheIndex, entry, slot, receiverObject, assignedValue)) {
            return ZR_TRUE;
        }
        return ZR_FALSE;
    }
    if (execution_member_can_use_exact_receiver_pair_hit(slot, receiverObject) &&
        execution_member_try_cached_instance_field_pair_set(state, receiverObject, slot, assignedValue)) {
        execution_member_refresh_exact_receiver_slot_versions(slot);
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind == ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
        memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
        if (memberName != ZR_NULL &&
            execution_member_try_cached_instance_field_object_set(
                    state, receiverObject, slot, memberName, assignedValue)) {
            execution_member_refresh_cached_instance_field_slot(
                    state, function, cacheIndex, entry, slot, receiverObject);
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
    }
    if (slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
        return ZR_FALSE;
    }
    if (!execution_member_cached_slot_versions_match(slot)) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
        return ZR_FALSE;
    }
    if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
        execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
        return ZR_FALSE;
    }
    if (stackOperandsGuaranteed) {
        if (!ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(
                    state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, assignedValue)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
            return ZR_FALSE;
        }
    } else {
        SZrTypeValue stableReceiver = *receiver;
        SZrTypeValue stableAssignedValue = *assignedValue;

        if (!ZrCore_Object_SetMemberCachedDescriptorUnchecked(
                    state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, &stableAssignedValue)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
            return ZR_FALSE;
        }
    }

    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_multi_slot_exact_receiver_fast_set(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        TZrBool stackOperandsGuaranteed) {
    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || receiverObject == ZR_NULL || receiver == ZR_NULL ||
        assignedValue == ZR_NULL || entry->picSlotCount <= 1u) {
        return ZR_FALSE;
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        SZrString *memberName = ZR_NULL;
        TZrBool needsCachedNameBackfill = ZR_FALSE;

        if (execution_member_can_use_exact_receiver_pair_hit(slot, receiverObject) &&
            execution_member_try_cached_instance_field_pair_set(state, receiverObject, slot, assignedValue)) {
            execution_member_refresh_exact_receiver_slot_versions(slot);
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        if (slot->cachedReceiverObject != receiverObject) {
            continue;
        }

        if (slot->cachedOwnerPrototype != ZR_NULL && slot->cachedReceiverPrototype != ZR_NULL &&
            !execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }
        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            needsCachedNameBackfill = (TZrBool)(slot->cachedMemberName == ZR_NULL);
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (needsCachedNameBackfill && memberName != ZR_NULL) {
                execution_member_backfill_multi_slot_instance_field_cached_name(state, function, entry, memberName);
            }
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_set(
                        state, receiverObject, slot, memberName, assignedValue)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
        }
        if (slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-receiver");
            return ZR_FALSE;
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (stackOperandsGuaranteed) {
            if (!ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(
                        state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, assignedValue)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
                return ZR_FALSE;
            }
        } else {
            SZrTypeValue stableReceiver = *receiver;
            SZrTypeValue stableAssignedValue = *assignedValue;

            if (!ZrCore_Object_SetMemberCachedDescriptorUnchecked(
                        state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, &stableAssignedValue)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
                return ZR_FALSE;
            }
        }

        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_cached_multi_slot_set(
        SZrState *state,
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *entry,
        SZrObject *receiverObject,
        SZrObjectPrototype *receiverPrototype,
        SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        TZrBool stackOperandsGuaranteed) {
    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        SZrString *memberName = ZR_NULL;
        TZrBool prototypeHit = receiverPrototype != ZR_NULL && slot->cachedReceiverPrototype == receiverPrototype;
        TZrBool needsCachedNameBackfill = ZR_FALSE;

        if (!prototypeHit) {
            continue;
        }

        if (slot->cachedOwnerPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (!execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }

        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            needsCachedNameBackfill = (TZrBool)(slot->cachedMemberName == ZR_NULL);
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (needsCachedNameBackfill && memberName != ZR_NULL) {
                execution_member_backfill_multi_slot_instance_field_cached_name(state, function, entry, memberName);
            }
            if (memberName != ZR_NULL && receiverObject != ZR_NULL &&
                execution_member_try_add_cached_instance_field(
                        state, receiverObject, slot, memberName, assignedValue)) {
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_set(
                        state, receiverObject, slot, memberName, assignedValue)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
            if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "instance-field-miss");
                return ZR_FALSE;
            }
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (stackOperandsGuaranteed) {
            if (!ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(
                        state, receiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, assignedValue)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
                return ZR_FALSE;
            }
        } else {
            SZrTypeValue stableReceiver = *receiver;
            SZrTypeValue stableAssignedValue = *assignedValue;

            if (!ZrCore_Object_SetMemberCachedDescriptorUnchecked(
                        state, &stableReceiver, slot->cachedOwnerPrototype, slot->cachedDescriptorIndex, &stableAssignedValue)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
                return ZR_FALSE;
            }
        }

        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static ZR_MEMBER_NO_INLINE TZrBool execution_member_try_cached_get(SZrState *state,
                                                                   SZrFunction *function,
                                                                   TZrUInt16 cacheIndex,
                                                                   SZrFunctionCallSiteCacheEntry *entry,
                                                                   SZrTypeValue *receiver,
                                                                   SZrTypeValue *result) {
    SZrObject *receiverObject;
    SZrObjectPrototype *receiverPrototype;

    if (state == ZR_NULL || entry == ZR_NULL || receiver == ZR_NULL || result == ZR_NULL || entry->picSlotCount == 0) {
        return ZR_FALSE;
    }
    receiverObject = execution_member_resolve_receiver_object(state, receiver);
    if (execution_member_try_cached_single_slot_receiver_fast_get(
                state, function, cacheIndex, entry, receiverObject, receiver, result)) {
        return ZR_TRUE;
    }
    if (entry->picSlotCount == 1u &&
        receiverObject != ZR_NULL &&
        entry->picSlots[0].cachedReceiverObject == receiverObject) {
        return ZR_FALSE;
    }

    if (entry->picSlotCount > 1u &&
        execution_member_try_cached_multi_slot_exact_receiver_fast_get(
                state, function, cacheIndex, entry, receiverObject, receiver, result)) {
        return ZR_TRUE;
    }

    receiverPrototype = execution_member_resolve_receiver_prototype(state, receiver);
    if (receiverPrototype == ZR_NULL) {
        return ZR_FALSE;
    }
    if (entry->picSlotCount > 1u) {
        return execution_member_try_cached_multi_slot_get(
                state, function, cacheIndex, entry, receiverObject, receiverPrototype, receiver, result);
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        const SZrMemberDescriptor *descriptor = ZR_NULL;
        SZrString *memberName = ZR_NULL;
        SZrTypeValue stableReceiver;
        SZrTypeValue stableResult;
        SZrFunctionStackAnchor resultAnchor;
        TZrBool hasResultAnchor;
        SZrTypeValue *targetResult = result;

        if (slot->cachedReceiverPrototype != receiverPrototype) {
            continue;
        }
        if (slot->cachedOwnerPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (!execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }

        if (execution_member_try_cached_callable_receiver_hit(state, receiverObject, slot, result)) {
            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_get(state, receiverObject, slot, memberName, result)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
            if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "instance-field-miss");
                return ZR_FALSE;
            }
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (slot->cachedFunction != ZR_NULL) {
            if (!ZrCore_Object_GetMemberCachedCallableUnchecked(state,
                                                                receiver,
                                                                slot->cachedOwnerPrototype,
                                                                slot->cachedDescriptorIndex,
                                                                slot->cachedFunction,
                                                                result)) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }
        if (slot->cachedOwnerPrototype->memberDescriptors != ZR_NULL &&
            slot->cachedDescriptorIndex < slot->cachedOwnerPrototype->memberDescriptorCount) {
            descriptor = &slot->cachedOwnerPrototype->memberDescriptors[slot->cachedDescriptorIndex];
        }

        if (!execution_member_cached_get_requires_result_anchor(descriptor)) {
            TZrBool resolved = ZrCore_Object_GetMemberCachedDescriptorUnchecked(state,
                                                                                receiver,
                                                                                slot->cachedOwnerPrototype,
                                                                                slot->cachedDescriptorIndex,
                                                                                result);
            if (!resolved) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
                return ZR_FALSE;
            }

            entry->runtimeHitCount++;
            return ZR_TRUE;
        }

        stableReceiver = *receiver;
        hasResultAnchor = execution_member_try_anchor_stack_value(state, result, &resultAnchor);
        if (hasResultAnchor) {
            execution_member_reset_local_value_profiled(state, &stableResult);
            targetResult = &stableResult;
        }
        if (!ZrCore_Object_GetMemberCachedDescriptorUnchecked(state,
                                                              &stableReceiver,
                                                              slot->cachedOwnerPrototype,
                                                              slot->cachedDescriptorIndex,
                                                              targetResult)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-get-failed");
            return ZR_FALSE;
        }
        if (hasResultAnchor) {
            result = execution_member_restore_anchored_result(state, result, &resultAnchor);
            ZrCore_Value_Copy(state, result, &stableResult);
        }

        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static ZR_MEMBER_NO_INLINE TZrBool execution_member_try_cached_set(SZrState *state,
                                                                   SZrFunction *function,
                                                                   TZrUInt16 cacheIndex,
                                                                   SZrFunctionCallSiteCacheEntry *entry,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *assignedValue,
                                                                   TZrBool stackOperandsGuaranteed) {
    SZrObject *receiverObject;
    SZrObjectPrototype *receiverPrototype;

    if (state == ZR_NULL || entry == ZR_NULL || receiver == ZR_NULL || assignedValue == ZR_NULL ||
        entry->picSlotCount == 0) {
        return ZR_FALSE;
    }
    receiverObject = execution_member_resolve_receiver_object(state, receiver);
    if (execution_member_try_cached_single_slot_receiver_fast_set(
                state, function, cacheIndex, entry, receiverObject, receiver, assignedValue, stackOperandsGuaranteed)) {
        return ZR_TRUE;
    }
    if (entry->picSlotCount == 1u &&
        receiverObject != ZR_NULL &&
        entry->picSlots[0].cachedReceiverObject == receiverObject) {
        return ZR_FALSE;
    }

    if (entry->picSlotCount > 1u &&
        execution_member_try_cached_multi_slot_exact_receiver_fast_set(
                state, function, cacheIndex, entry, receiverObject, receiver, assignedValue, stackOperandsGuaranteed)) {
        return ZR_TRUE;
    }

    receiverPrototype = execution_member_resolve_receiver_prototype(state, receiver);
    if (receiverPrototype == ZR_NULL) {
        return ZR_FALSE;
    }
    if (entry->picSlotCount > 1u) {
        return execution_member_try_cached_multi_slot_set(
                state,
                function,
                cacheIndex,
                entry,
                receiverObject,
                receiverPrototype,
                receiver,
                assignedValue,
                stackOperandsGuaranteed);
    }

    for (TZrUInt32 slotIndex = 0; slotIndex < entry->picSlotCount; slotIndex++) {
        SZrFunctionCallSitePicSlot *slot = &entry->picSlots[slotIndex];
        SZrString *memberName = ZR_NULL;
        SZrTypeValue stableReceiver;
        SZrTypeValue stableAssignedValue;

        if (slot->cachedReceiverPrototype != receiverPrototype) {
            continue;
        }
        if (slot->cachedOwnerPrototype == ZR_NULL) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }
        if (!execution_member_cached_slot_versions_match(slot)) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "version-mismatch");
            return ZR_FALSE;
        }

        if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind ==
            ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD) {
            memberName = execution_member_slot_resolve_cached_name(state, function, slot, entry->memberEntryIndex);
            if (memberName != ZR_NULL &&
                execution_member_try_cached_instance_field_object_set(
                        state, receiverObject, slot, memberName, assignedValue)) {
                execution_member_refresh_cached_instance_field_slot(
                        state, function, cacheIndex, entry, slot, receiverObject);
                entry->runtimeHitCount++;
                return ZR_TRUE;
            }
            if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
                execution_member_clear_cache_entry(function, cacheIndex, entry, "instance-field-miss");
                return ZR_FALSE;
            }
        }
        if (slot->cachedDescriptorIndex == ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "missing-owner-or-descriptor");
            return ZR_FALSE;
        }

        if (!stackOperandsGuaranteed) {
            stableReceiver = *receiver;
            stableAssignedValue = *assignedValue;
        }
        if (!(stackOperandsGuaranteed
                      ? ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(state,
                                                                                     receiver,
                                                                                     slot->cachedOwnerPrototype,
                                                                                     slot->cachedDescriptorIndex,
                                                                                     assignedValue)
                      : ZrCore_Object_SetMemberCachedDescriptorUnchecked(state,
                                                                        &stableReceiver,
                                                                        slot->cachedOwnerPrototype,
                                                                        slot->cachedDescriptorIndex,
                                                                        &stableAssignedValue))) {
            execution_member_clear_cache_entry(function, cacheIndex, entry, "cached-set-failed");
            return ZR_FALSE;
        }

        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

TZrBool execution_member_get_by_name(SZrState *state,
                                     const TZrInstruction *programCounter,
                                     SZrTypeValue *receiver,
                                     SZrString *memberName,
                                     SZrTypeValue *result) {
    SZrTypeValue memberKey;
    SZrTypeValue aliasedReceiver;
    SZrTypeValue aliasedResult;
    SZrTypeValue stableReceiver;
    SZrTypeValue stableResult;
    SZrFunctionStackAnchor resultAnchor;
    SZrFunctionStackAnchor originalResultAnchor;
    SZrTypeValue *originalResult = result;
    TZrBool fastHandled = ZR_FALSE;
    TZrBool hasResultAnchor = ZR_FALSE;
    TZrBool hasOriginalResultAnchor = ZR_FALSE;
    TZrBool allowGlobalPrototypeRetry = ZR_FALSE;
    TZrBool receiverResultAliased;
    TZrBool shouldTrySlowPath = ZR_TRUE;
    TZrBool resolved = ZR_FALSE;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    if (receiver->type != ZR_VALUE_TYPE_OBJECT &&
        receiver->type != ZR_VALUE_TYPE_ARRAY &&
        receiver->type != ZR_VALUE_TYPE_STRING) {
        return ZR_FALSE;
    }

    receiverResultAliased = (TZrBool)(receiver == result);
    if (receiverResultAliased) {
        aliasedReceiver = *receiver;
        execution_member_refresh_forwarded_value_copy(&aliasedReceiver);
        ZrCore_Value_ResetAsNullNoProfile(&aliasedResult);
        receiver = &aliasedReceiver;
        result = &aliasedResult;
    }

    if (!execution_member_value_points_into_stack(state, receiver)) {
        execution_member_refresh_forwarded_value_copy(receiver);
    }

    allowGlobalPrototypeRetry =
            (receiver->type == ZR_VALUE_TYPE_OBJECT &&
             state->global != ZR_NULL &&
             state->global->zrObject.type == ZR_VALUE_TYPE_OBJECT &&
             state->global->zrObject.value.object == receiver->value.object);
    if (allowGlobalPrototypeRetry &&
        ZrCore_Execution_TryGetDeclaredType(state,
                                            ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, state->callInfoList),
                                            receiver,
                                            memberName,
                                            result)) {
        resolved = ZR_TRUE;
    } else if (receiver->type != ZR_VALUE_TYPE_STRING &&
        ZrCore_Object_TryGetMemberWithKeyFastUnchecked(
                state, receiver, memberName, ZR_NULL, result, &fastHandled)) {
        resolved = ZR_TRUE;
    } else if (fastHandled) {
        shouldTrySlowPath = allowGlobalPrototypeRetry;
    }

    if (!resolved && shouldTrySlowPath) {
        SZrCallInfo *callInfo;
        SZrTypeValue *targetResult = result;

        execution_member_make_key(state, memberName, &memberKey);
        stableReceiver = *receiver;
        hasResultAnchor = execution_member_try_anchor_stack_value(state, result, &resultAnchor);
        if (hasResultAnchor) {
            execution_member_reset_local_value_profiled(state, &stableResult);
            targetResult = &stableResult;
        } else if (receiverResultAliased) {
            hasOriginalResultAnchor =
                    execution_member_try_anchor_stack_value(state, originalResult, &originalResultAnchor);
        }
        callInfo = execution_member_prepare_protected_call(state, programCounter);
        resolved = ZrCore_Object_GetMemberWithKeyUnchecked(
                state, &stableReceiver, memberName, &memberKey, targetResult);
        if (!resolved &&
            execution_try_materialize_global_prototypes(
                    state,
                    execution_member_current_closure(state),
                    callInfo,
                    &stableReceiver,
                    &memberKey)) {
            resolved = ZrCore_Object_GetMemberWithKeyUnchecked(
                    state, &stableReceiver, memberName, &memberKey, targetResult);
        }

        if (resolved && hasResultAnchor) {
            result = execution_member_restore_anchored_result(state, result, &resultAnchor);
            ZrCore_Value_Copy(state, result, &stableResult);
        }
    }

    if (resolved && receiverResultAliased) {
        if (hasOriginalResultAnchor) {
            originalResult = execution_member_restore_anchored_result(state, originalResult, &originalResultAnchor);
        }
        ZrCore_Value_Copy(state, originalResult, result);
    }

    return resolved;
}

TZrBool execution_member_set_by_name(SZrState *state,
                                     const TZrInstruction *programCounter,
                                     SZrTypeValue *receiverAndResult,
                                     SZrString *memberName,
                                     const SZrTypeValue *assignedValue) {
    SZrTypeValue memberKey;
    SZrTypeValue stableReceiver;
    SZrTypeValue stableAssignedValue;
    const SZrTypeValue *effectiveAssignedValue = assignedValue;
    TZrBool fastHandled = ZR_FALSE;
    TZrBool resolved = ZR_FALSE;
    TZrBool stackOperandsGuaranteed;

    if (state == ZR_NULL || receiverAndResult == ZR_NULL || memberName == ZR_NULL || assignedValue == ZR_NULL) {
        return ZR_FALSE;
    }
    if (receiverAndResult->type != ZR_VALUE_TYPE_OBJECT && receiverAndResult->type != ZR_VALUE_TYPE_ARRAY) {
        return ZR_FALSE;
    }

    if (!execution_member_value_points_into_stack(state, receiverAndResult)) {
        execution_member_refresh_forwarded_value_copy(receiverAndResult);
    }
    stackOperandsGuaranteed =
            execution_member_value_points_into_stack(state, receiverAndResult) &&
            execution_member_value_points_into_stack(state, assignedValue);
    if (!stackOperandsGuaranteed) {
        stableAssignedValue = *assignedValue;
        execution_member_refresh_forwarded_value_copy(&stableAssignedValue);
        effectiveAssignedValue = &stableAssignedValue;
    }

    execution_member_make_key(state, memberName, &memberKey);
    if ((stackOperandsGuaranteed
                 ? ZrCore_Object_TrySetMemberWithKeyFastUncheckedStackOperands(
                           state, receiverAndResult, memberName, &memberKey, effectiveAssignedValue, &fastHandled)
                 : ZrCore_Object_TrySetMemberWithKeyFastUnchecked(
                           state, receiverAndResult, memberName, &memberKey, effectiveAssignedValue, &fastHandled))) {
        return ZR_TRUE;
    }
    if (fastHandled) {
        return ZR_FALSE;
    }

    stableReceiver = *receiverAndResult;
    execution_member_refresh_forwarded_value_copy(&stableReceiver);
    execution_member_prepare_protected_call(state, programCounter);
    resolved = stackOperandsGuaranteed
                       ? ZrCore_Object_SetMemberWithKeyUncheckedStackOperands(
                                 state, receiverAndResult, memberName, &memberKey, effectiveAssignedValue)
                       : ZrCore_Object_SetMemberWithKeyUnchecked(
                                 state, &stableReceiver, memberName, &memberKey, effectiveAssignedValue);
    return resolved;
}

static ZR_FORCE_INLINE void execution_member_assign_aliased_result(SZrState *state,
                                                                  SZrTypeValue *result,
                                                                  SZrTypeValue *temporary) {
    SZrTypeValue previous;

    if (!ZrCore_Value_ShouldTransferMaterializedStackOwnership(temporary)) {
        ZrCore_Value_Copy(state, result, temporary);
        return;
    }

    ZrCore_Profile_RecordValueCopyCurrent(sizeof(SZrTypeValue));
    previous = *result;
    *result = *temporary;
    ZrCore_Value_ResetAsNullNoProfile(temporary);
    /* Receiver cleanup can reenter and relocate the stack after installation. */
    ZrCore_Ownership_ReleaseValue(state, &previous);
}

static ZR_FORCE_INLINE TZrBool execution_member_get_cached_impl(SZrState *state,
                                                                 const TZrInstruction *programCounter,
                                                                 SZrFunction *function,
                                                                 TZrUInt16 cacheIndex,
                                                                 SZrTypeValue *receiver,
                                                                 SZrTypeValue *result,
                                                                 TZrBool receiverInStackKnown) {
    SZrFunctionCallSiteCacheEntry *entry;
    SZrString *memberName;
    SZrTypeValue stableReceiver;
    SZrTypeValue stableResult;
    SZrTypeValue *effectiveReceiver = receiver;
    SZrTypeValue *effectiveResult = result;
    SZrTypeValue *refreshReceiver = receiver;
    /* A getter can move the stack: the slot that is needed after it is found again through this. */
    SZrFunctionStackAnchor slotAnchor;
    TZrBool hasSlotAnchor;
    TZrBool receiverInStack;
    TZrBool receiverResultAliased;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(function->callSiteCaches != ZR_NULL);
    ZR_ASSERT(cacheIndex < function->callSiteCacheLength);

    entry = &function->callSiteCaches[cacheIndex];
    if (entry->binding.contract.bindingKind != ZR_CALL_BINDING_NONE) {
        SZrTypeValue boundCallable;
        if (!ZrCore_CallBinding_PrepareMember(state, function, cacheIndex, receiver,
                                               &boundCallable, &state->lastCallBindingError)) {
            return ZR_FALSE;
        }
        ZrCore_Value_Copy(state, result, &boundCallable);
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (ZR_UNLIKELY((EZrFunctionCallSiteCacheKind)entry->kind != ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_FALSE;
    }
    execution_member_sanitize_cache_entry_if_needed(function, cacheIndex, entry);

    receiverResultAliased = (TZrBool)(receiver == result);
    if (receiverResultAliased) {
        stableReceiver = *receiver;
        execution_member_refresh_forwarded_value_copy(&stableReceiver);
        ZrCore_Value_ResetAsNullNoProfile(&stableResult);
        effectiveReceiver = &stableReceiver;
        effectiveResult = &stableResult;
        refreshReceiver = &stableReceiver;
    }

    if (execution_member_try_single_slot_exact_receiver_pair_get_hot_fast(state, entry, effectiveReceiver, effectiveResult)) {
        ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_HIT_COUNT, 1u);
        execution_member_record_cache_hit(state, entry);
        if (receiverResultAliased) {
            execution_member_assign_aliased_result(state, result, effectiveResult);
        }
        return ZR_TRUE;
    }

    receiverInStack =
            (!receiverResultAliased && receiverInStackKnown) ||
            execution_member_value_points_into_stack(state, effectiveReceiver);
    if (!receiverInStack) {
        execution_member_refresh_forwarded_value_copy(effectiveReceiver);
    }

    hasSlotAnchor = execution_member_try_anchor_stack_value(state, receiver, &slotAnchor);
    if (execution_member_try_cached_get(state, function, cacheIndex, entry, effectiveReceiver, effectiveResult)) {
        ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_HIT_COUNT, 1u);
        execution_member_record_cache_hit(state, entry);
        if (receiverResultAliased) {
            if (hasSlotAnchor) {
                result = execution_member_restore_anchored_result(state, result, &slotAnchor);
            }
            execution_member_assign_aliased_result(state, result, effectiveResult);
        }
        return ZR_TRUE;
    }

    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_MISS_COUNT, 1u);

    memberName = execution_member_cache_resolve_name(function, entry->memberEntryIndex);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    entry->runtimeMissCount++;
    if (!execution_member_get_by_name(state, programCounter, effectiveReceiver, memberName, effectiveResult)) {
        return ZR_FALSE;
    }
    if (hasSlotAnchor) {
        receiver = execution_member_restore_anchored_result(state, receiver, &slotAnchor);
        if (receiverResultAliased) {
            result = receiver;
        } else {
            refreshReceiver = receiver;
        }
    }

    /* Cache refresh still borrows the original receiver until result installation. */
    execution_member_refresh_cache(state, function, cacheIndex, entry, refreshReceiver, memberName);
    if (receiverResultAliased) {
        execution_member_assign_aliased_result(state, result, effectiveResult);
    }
    return ZR_TRUE;
}

TZrBool execution_member_get_cached(SZrState *state,
                                    const TZrInstruction *programCounter,
                                    SZrFunction *function,
                                    TZrUInt16 cacheIndex,
                                    SZrTypeValue *receiver,
                                    SZrTypeValue *result) {
    return execution_member_get_cached_impl(
            state, programCounter, function, cacheIndex, receiver, result, ZR_FALSE);
}

TZrBool execution_member_get_cached_stack_receiver(SZrState *state,
                                                   const TZrInstruction *programCounter,
                                                   SZrFunction *function,
                                                   TZrUInt16 cacheIndex,
                                                   SZrTypeValue *receiver,
                                                   SZrTypeValue *result) {
    return execution_member_get_cached_impl(
            state, programCounter, function, cacheIndex, receiver, result, ZR_TRUE);
}

static ZR_FORCE_INLINE TZrBool execution_member_set_cached_impl(SZrState *state,
                                                                const TZrInstruction *programCounter,
                                                                SZrFunction *function,
                                                                TZrUInt16 cacheIndex,
                                                                SZrTypeValue *receiverAndResult,
                                                                const SZrTypeValue *assignedValue,
                                                                TZrBool receiverInStackKnown) {
    SZrFunctionCallSiteCacheEntry *entry;
    SZrString *memberName;
    SZrTypeValue stableAssignedValue;
    const SZrTypeValue *effectiveAssignedValue = assignedValue;
    SZrFunctionStackAnchor receiverAnchor;
    TZrBool hasReceiverAnchor;
    TZrBool receiverInStack;
    TZrBool assignedValueInStack;
    TZrBool stackOperandsGuaranteed;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(receiverAndResult != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);
    ZR_ASSERT(function->callSiteCaches != ZR_NULL);
    ZR_ASSERT(cacheIndex < function->callSiteCacheLength);

    receiverInStack = receiverInStackKnown || execution_member_value_points_into_stack(state, receiverAndResult);
    assignedValueInStack = execution_member_value_points_into_stack(state, assignedValue);
    stackOperandsGuaranteed = receiverInStack && assignedValueInStack;

    if (!assignedValueInStack &&
        assignedValue->isGarbageCollectable &&
        assignedValue->value.object != ZR_NULL) {
        stableAssignedValue = *assignedValue;
        execution_member_refresh_forwarded_value_copy(&stableAssignedValue);
        effectiveAssignedValue = &stableAssignedValue;
    }
    entry = &function->callSiteCaches[cacheIndex];
    if (ZR_UNLIKELY((EZrFunctionCallSiteCacheKind)entry->kind != ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_FALSE;
    }
    execution_member_sanitize_cache_entry_if_needed(function, cacheIndex, entry);

    if (execution_member_try_single_slot_exact_receiver_pair_set_hot_fast(
                state, entry, receiverAndResult, effectiveAssignedValue)) {
        ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_HIT_COUNT, 1u);
        execution_member_record_cache_hit(state, entry);
        return ZR_TRUE;
    }

    if (!receiverInStack) {
        execution_member_refresh_forwarded_value_copy(receiverAndResult);
    }

    if (execution_member_try_cached_set(
                state, function, cacheIndex, entry, receiverAndResult, effectiveAssignedValue, stackOperandsGuaranteed)) {
        ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_HIT_COUNT, 1u);
        execution_member_record_cache_hit(state, entry);
        return ZR_TRUE;
    }

    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MEMBER_CACHE_MISS_COUNT, 1u);

    memberName = execution_member_cache_resolve_name(function, entry->memberEntryIndex);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    entry->runtimeMissCount++;
    /* A setter can move the stack. */
    hasReceiverAnchor = execution_member_try_anchor_stack_value(state, receiverAndResult, &receiverAnchor);
    if (!execution_member_set_by_name(state, programCounter, receiverAndResult, memberName, effectiveAssignedValue)) {
        return ZR_FALSE;
    }
    if (hasReceiverAnchor) {
        receiverAndResult = execution_member_restore_anchored_result(state, receiverAndResult, &receiverAnchor);
    }

    execution_member_refresh_cache(state, function, cacheIndex, entry, receiverAndResult, memberName);
    return ZR_TRUE;
}

TZrBool execution_member_set_cached(SZrState *state,
                                    const TZrInstruction *programCounter,
                                    SZrFunction *function,
                                    TZrUInt16 cacheIndex,
                                    SZrTypeValue *receiverAndResult,
                                    const SZrTypeValue *assignedValue) {
    return execution_member_set_cached_impl(
            state, programCounter, function, cacheIndex, receiverAndResult, assignedValue, ZR_FALSE);
}

TZrBool execution_member_set_cached_stack_receiver(SZrState *state,
                                                   const TZrInstruction *programCounter,
                                                   SZrFunction *function,
                                                   TZrUInt16 cacheIndex,
                                                   SZrTypeValue *receiverAndResult,
                                                   const SZrTypeValue *assignedValue) {
    return execution_member_set_cached_impl(
            state, programCounter, function, cacheIndex, receiverAndResult, assignedValue, ZR_TRUE);
}

static ZR_FORCE_INLINE SZrFunctionCallSiteCacheEntry *execution_member_site_for_object(
        SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 cacheIndex,
        EZrFunctionCallSiteCacheKind kind,
        const SZrTypeValue *receiver) {
    SZrFunctionCallSiteCacheEntry *entry;

    if (function == ZR_NULL || receiver == ZR_NULL || function->callSiteCaches == ZR_NULL ||
        cacheIndex >= function->callSiteCacheLength || cacheIndex > UINT16_MAX ||
        instructionIndex >= function->instructionsLength ||
        (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        !receiver->isGarbageCollectable || receiver->value.object == ZR_NULL) {
        return ZR_NULL;
    }
    entry = &function->callSiteCaches[cacheIndex];
    return (EZrFunctionCallSiteCacheKind)entry->kind == kind &&
                           entry->binding.contract.bindingKind == ZR_CALL_BINDING_NONE
                   ? entry
                   : ZR_NULL;
}

static ZR_FORCE_INLINE TZrBool execution_member_field_is_writable_site(const SZrFunction *function,
                                                                       const SZrFunctionCallSiteCacheEntry *entry) {
    /* Writing a constant field during construction is a different operation. */
    return (TZrBool)(function->memberEntries != ZR_NULL && entry->memberEntryIndex < function->memberEntryLength &&
                     (function->memberEntries[entry->memberEntryIndex].reserved0 &
                      ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE) == 0u);
}

/* The field of an object of a class that this slot saw before, or null. A lookup by the interned name
 * leaves the cache as it is, so a site that sees many objects does not write to it each time. */
static ZR_FORCE_INLINE SZrHashKeyValuePair *execution_member_slot_field_of_class(
        const SZrFunctionCallSitePicSlot *slot,
        const SZrObject *object) {
    const SZrRawObject *name = ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedMemberName);
    SZrHashKeyValuePair *pair;

    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        object->internalType != ZR_OBJECT_INTERNAL_TYPE_OBJECT || name == ZR_NULL ||
        name->garbageCollectMark.forwardingAddress != ZR_NULL || !object_node_map_is_ready(object) ||
        !execution_member_cached_slot_versions_match(slot)) {
        return ZR_NULL;
    }
    pair = object->nodeMap.buckets[ZR_HASH_MOD(name->hash, object->nodeMap.capacity)];
    while (pair != ZR_NULL && (pair->key.value.object != name || pair->key.type != ZR_VALUE_TYPE_STRING)) {
        pair = pair->next;
    }
    return pair;
}

/* The field that a site reads or writes when its cache knows the receiver or its class, or null. The
 * full path handles everything that has to be recorded or checked. */
/* The field of a class itself, when the receiver is the class that declares it. */
static ZR_FORCE_INLINE SZrHashKeyValuePair *execution_member_slot_static_field(const SZrFunctionCallSitePicSlot *slot,
                                                                               const SZrObject *object) {
    const SZrObjectPrototype *owner = slot->cachedOwnerPrototype;
    const SZrMemberDescriptor *descriptor;
    const SZrRawObject *name;
    SZrHashKeyValuePair *pair;

    if (owner == ZR_NULL || &owner->super != object || slot->cachedReceiverPrototype != owner ||
        slot->cachedFunction != ZR_NULL || owner->memberDescriptors == ZR_NULL ||
        slot->cachedDescriptorIndex >= owner->memberDescriptorCount || !object_node_map_is_ready(object) ||
        !execution_member_cached_slot_versions_match(slot)) {
        return ZR_NULL;
    }
    descriptor = &owner->memberDescriptors[slot->cachedDescriptorIndex];
    name = ZR_CAST_RAW_OBJECT_AS_SUPER(descriptor->name);
    if (!descriptor->isStatic || name == ZR_NULL || name->garbageCollectMark.forwardingAddress != ZR_NULL ||
        (descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_FIELD &&
         descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER)) {
        return ZR_NULL;
    }
    pair = object->nodeMap.buckets[ZR_HASH_MOD(name->hash, object->nodeMap.capacity)];
    while (pair != ZR_NULL && (pair->key.value.object != name || pair->key.type != ZR_VALUE_TYPE_STRING)) {
        pair = pair->next;
    }
    return pair;
}

/* Call sites cache functions, so storing or replacing one takes the complete write. */
static ZR_FORCE_INLINE TZrBool execution_member_try_write_static_field(SZrState *state,
                                                                       const SZrFunctionCallSitePicSlot *slot,
                                                                       SZrHashKeyValuePair *field,
                                                                       const SZrTypeValue *value) {
    return (TZrBool)(slot->cachedOwnerPrototype->memberDescriptors[slot->cachedDescriptorIndex].isWritable &&
                     field->value.type != ZR_VALUE_TYPE_FUNCTION && field->value.type != ZR_VALUE_TYPE_CLOSURE &&
                     value->type != ZR_VALUE_TYPE_FUNCTION && value->type != ZR_VALUE_TYPE_CLOSURE &&
                     execution_member_can_copy_transient_result_by_bits(state, &field->value, value) &&
                     object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                             state, &slot->cachedOwnerPrototype->super, field, value));
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *execution_member_cached_field(
        const SZrState *state,
        const SZrFunctionCallSiteCacheEntry *entry,
        EZrFunctionCallSiteCacheKind kind,
        const SZrTypeValue *receiver,
        const SZrFunctionCallSitePicSlot **outSlot) {
    const SZrObject *object;

    if ((EZrFunctionCallSiteCacheKind)entry->kind != kind || entry->picSlotCount == 0u ||
        entry->binding.contract.bindingKind != ZR_CALL_BINDING_NONE || state->global->profileRuntime != ZR_NULL ||
        execution_member_callsite_sanitize_enabled()) {
        return ZR_NULL;
    }
    *outSlot = &entry->picSlots[0];
    if (entry->picSlotCount == 1u &&
        execution_member_try_exact_cached_receiver_object_fast(receiver, &entry->picSlots[0]) != ZR_NULL) {
        return entry->picSlots[0].cachedReceiverPair;
    }
    if (receiver->type != ZR_VALUE_TYPE_OBJECT || receiver->value.object == ZR_NULL) return ZR_NULL;
    object = ZR_CAST(const SZrObject *, receiver->value.object);
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        return entry->picSlotCount == 1u ? execution_member_slot_static_field(&entry->picSlots[0], object) : ZR_NULL;
    }
    if (object->prototype == ZR_NULL) return ZR_NULL;
    for (TZrUInt32 index = 0u; index < entry->picSlotCount; index++) {
        if (entry->picSlots[index].cachedReceiverPrototype == object->prototype) {
            *outSlot = &entry->picSlots[index];
            return execution_member_slot_field_of_class(&entry->picSlots[index], object);
        }
    }
    return ZR_NULL;
}

TZrBool ZrCore_Execution_TryReadCachedField(SZrState *state,
                                            SZrFunction *function,
                                            TZrUInt32 cacheIndex,
                                            const SZrTypeValue *receiver,
                                            SZrTypeValue *result) {
    SZrFunctionCallSiteCacheEntry *entry;
    const SZrFunctionCallSitePicSlot *slot = ZR_NULL;
    const SZrHashKeyValuePair *field;

    if (function->callSiteCaches == ZR_NULL || cacheIndex >= function->callSiteCacheLength) return ZR_FALSE;
    entry = &function->callSiteCaches[cacheIndex];
    field = execution_member_cached_field(
            state, entry, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET, receiver, &slot);
    if (field == ZR_NULL || !execution_member_can_copy_transient_result_by_bits(state, result, &field->value)) {
        return ZR_FALSE;
    }
    *result = field->value;
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

/* The first write of a field to an object of a class that this slot saw before. */
static ZR_FORCE_INLINE TZrBool execution_member_try_add_field_of_class(SZrState *state,
                                                                       const SZrFunctionCallSitePicSlot *slot,
                                                                       const SZrTypeValue *receiver,
                                                                       const SZrTypeValue *value) {
    SZrObject *object;

    if (receiver->type != ZR_VALUE_TYPE_OBJECT || receiver->value.object == ZR_NULL ||
        (EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        slot->cachedMemberName == ZR_NULL ||
        ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedMemberName)->garbageCollectMark.forwardingAddress != ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZR_CAST(SZrObject *, receiver->value.object);
    return object->prototype != ZR_NULL && object->prototype == slot->cachedReceiverPrototype &&
           execution_member_cached_slot_versions_match(slot) &&
           execution_member_try_add_cached_instance_field(state, object, slot, slot->cachedMemberName, value);
}

TZrBool ZrCore_Execution_TryWriteCachedField(SZrState *state,
                                             SZrFunction *function,
                                             TZrUInt32 cacheIndex,
                                             const SZrTypeValue *receiver,
                                             const SZrTypeValue *value) {
    SZrFunctionCallSiteCacheEntry *entry;
    const SZrFunctionCallSitePicSlot *slot = ZR_NULL;
    SZrHashKeyValuePair *field;

    if (function->callSiteCaches == ZR_NULL || cacheIndex >= function->callSiteCacheLength) return ZR_FALSE;
    entry = &function->callSiteCaches[cacheIndex];
    field = execution_member_cached_field(
            state, entry, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET, receiver, &slot);
    if (slot == ZR_NULL || !execution_member_field_is_writable_site(function, entry)) {
        return ZR_FALSE;
    }
    if (field == ZR_NULL) {
        if (!execution_member_try_add_field_of_class(state, slot, receiver, value)) return ZR_FALSE;
    } else if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                       ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD &&
               receiver->value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedOwnerPrototype)) {
        if (!execution_member_try_write_static_field(state, slot, field, value)) return ZR_FALSE;
    } else if ((slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) == 0u ||
               !object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                       state, ZR_CAST(SZrObject *, receiver->value.object), field, value)) {
        return ZR_FALSE;
    }
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

TZrBool ZrCore_Execution_SetMemberByName(SZrState *state,
                                         const SZrFunction *function,
                                         TZrUInt32 instructionIndex,
                                         SZrTypeValue *receiver,
                                         SZrString *memberName,
                                         const SZrTypeValue *value) {
    if (function == ZR_NULL || instructionIndex >= function->instructionsLength) return ZR_FALSE;
    return execution_member_set_by_name(
            state, function->instructionsList + instructionIndex, receiver, memberName, value);
}

TZrBool ZrCore_Execution_GetCachedMember(SZrState *state,
                                         SZrFunction *function,
                                         TZrUInt32 instructionIndex,
                                         TZrUInt32 cacheIndex,
                                         SZrTypeValue *receiver,
                                         SZrTypeValue *result) {
    if (state == ZR_NULL || result == ZR_NULL ||
        execution_member_site_for_object(function, instructionIndex, cacheIndex,
                                         ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET, receiver) == ZR_NULL) {
        return ZR_FALSE;
    }
    return execution_member_get_cached_impl(state, function->instructionsList + instructionIndex, function,
                                            (TZrUInt16)cacheIndex, receiver, result, ZR_TRUE);
}

TZrBool ZrCore_Execution_SetCachedMember(SZrState *state,
                                         SZrFunction *function,
                                         TZrUInt32 instructionIndex,
                                         TZrUInt32 cacheIndex,
                                         SZrTypeValue *receiver,
                                         const SZrTypeValue *value) {
    const SZrFunctionCallSiteCacheEntry *entry =
            execution_member_site_for_object(function, instructionIndex, cacheIndex,
                                             ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET, receiver);

    if (state == ZR_NULL || value == ZR_NULL || entry == ZR_NULL ||
        !execution_member_field_is_writable_site(function, entry)) {
        return ZR_FALSE;
    }
    return execution_member_set_cached_impl(state, function->instructionsList + instructionIndex, function,
                                            (TZrUInt16)cacheIndex, receiver, value, ZR_TRUE);
}
