#ifndef ZR_VM_CORE_OBJECT_INTERNAL_H
#define ZR_VM_CORE_OBJECT_INTERNAL_H

#include "zr_vm_core/object.h"
#include "zr_vm_core/gc.h"

TZrBool ZrCore_Object_InvokePropertyInitializer(struct SZrState *state,
                                                SZrTypeValue *receiver,
                                                struct SZrString *memberName,
                                                const SZrTypeValue *value);

static ZR_FORCE_INLINE TZrBool object_node_map_is_ready(const SZrObject *object) {
    return object != ZR_NULL && object->nodeMap.isValid && object->nodeMap.buckets != ZR_NULL &&
           object->nodeMap.capacity > 0;
}

static ZR_FORCE_INLINE void object_reset_hot_field_pair_cache(SZrObject *object) {
    if (object == ZR_NULL) {
        return;
    }

    object->cachedHiddenItemsPair = ZR_NULL;
    object->cachedHiddenItemsObject = ZR_NULL;
    object->cachedLengthPair = ZR_NULL;
    object->cachedCapacityPair = ZR_NULL;
    object->cachedStringLookupPair = ZR_NULL;
    object->cachedStringLookupPair2 = ZR_NULL;
    object->cachedIteratorSourcePair = ZR_NULL;
    object->cachedIteratorCurrentPair = ZR_NULL;
    object->cachedIteratorIndexPair = ZR_NULL;
    object->cachedIteratorNextNodePair = ZR_NULL;
}

static ZR_FORCE_INLINE void object_cache_string_lookup_pair_mru(SZrObject *object, SZrHashKeyValuePair *pair) {
    if (object == ZR_NULL || pair == ZR_NULL) {
        return;
    }

    if (object->cachedStringLookupPair == pair) {
        return;
    }
    if (object->cachedStringLookupPair2 == pair) {
        object->cachedStringLookupPair2 = object->cachedStringLookupPair;
        object->cachedStringLookupPair = pair;
        return;
    }
    object->cachedStringLookupPair2 = object->cachedStringLookupPair;
    object->cachedStringLookupPair = pair;
}

static ZR_FORCE_INLINE void object_make_string_key_cached_unchecked(SZrState *state,
                                                                    struct SZrString *name,
                                                                    SZrTypeValue *outKey) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(name != ZR_NULL);
    ZR_ASSERT(outKey != ZR_NULL);

    ZrCore_Value_InitAsRawObject(state, outKey, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    outKey->type = ZR_VALUE_TYPE_STRING;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_try_get_direct_storage_key_unchecked(const SZrTypeValue *key) {
    const SZrString *keyString;

    if (key == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING || key->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    keyString = ZR_CAST(const SZrString *, key->value.object);
    if (!ZrCore_String_IsShort(keyString) ||
        ZrCore_RawObject_IsReleased(ZR_CAST_RAW_OBJECT_AS_SUPER((SZrString *)keyString))) {
        return ZR_NULL;
    }

    return key;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_try_get_cached_string_value_by_name_pointer_unchecked(
        SZrObject *object,
        struct SZrString *memberName) {
    SZrHashKeyValuePair *pair;

    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);

    pair = object->cachedStringLookupPair;
    if (pair != ZR_NULL &&
        pair->key.type == ZR_VALUE_TYPE_STRING &&
        pair->key.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)) {
        return &pair->value;
    }

    pair = object->cachedStringLookupPair2;
    if (pair != ZR_NULL &&
        pair->key.type == ZR_VALUE_TYPE_STRING &&
        pair->key.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)) {
        object_cache_string_lookup_pair_mru(object, pair);
        return &pair->value;
    }

    return ZR_NULL;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_try_match_cached_string_pair_by_name_unchecked(
        SZrState *state,
        SZrHashKeyValuePair *pair,
        struct SZrString *memberName) {
    SZrString *cachedKeyString;

    if (state == ZR_NULL || pair == ZR_NULL || memberName == ZR_NULL ||
        pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_NULL;
    }

    if (pair->key.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(memberName)) {
        return pair;
    }

    cachedKeyString = ZR_CAST(SZrString *, pair->key.value.object);
    if (memberName->shortStringLength < ZR_VM_LONG_STRING_FLAG ||
        cachedKeyString->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZR_NULL;
    }

    return ZrCore_String_Equal(memberName, cachedKeyString) ? pair : ZR_NULL;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_try_get_cached_string_pair_by_name_unchecked(
        SZrState *state,
        SZrObject *object,
        struct SZrString *memberName) {
    SZrHashKeyValuePair *pair;

    if (state == ZR_NULL || object == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    pair = object->cachedStringLookupPair;
    pair = object_try_match_cached_string_pair_by_name_unchecked(state, pair, memberName);
    if (pair != ZR_NULL) {
        return pair;
    }

    pair = object->cachedStringLookupPair2;
    pair = object_try_match_cached_string_pair_by_name_unchecked(state, pair, memberName);
    if (pair != ZR_NULL) {
        object_cache_string_lookup_pair_mru(object, pair);
        return pair;
    }

    return pair;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_try_match_cached_string_pair_unchecked(
        SZrState *state,
        SZrHashKeyValuePair *pair,
        const SZrTypeValue *key) {
    SZrString *keyString;
    SZrString *cachedKeyString;
    if (state == ZR_NULL || pair == ZR_NULL || key == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    if (pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_NULL;
    }

    if (pair->key.value.object == key->value.object) {
        return pair;
    }

    keyString = ZR_CAST(SZrString *, key->value.object);
    cachedKeyString = ZR_CAST(SZrString *, pair->key.value.object);
    if (keyString->shortStringLength < ZR_VM_LONG_STRING_FLAG ||
        cachedKeyString->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        return ZR_NULL;
    }

    return ZrCore_String_Equal(keyString, cachedKeyString) ? pair : ZR_NULL;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_try_get_cached_string_pair_unchecked(
        SZrState *state,
        SZrObject *object,
        const SZrTypeValue *key) {
    SZrHashKeyValuePair *pair;

    if (state == ZR_NULL || object == ZR_NULL || key == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    pair = object_try_match_cached_string_pair_unchecked(state, object->cachedStringLookupPair, key);
    if (pair != ZR_NULL) {
        return pair;
    }

    pair = object_try_match_cached_string_pair_unchecked(state, object->cachedStringLookupPair2, key);
    if (pair != ZR_NULL) {
        object_cache_string_lookup_pair_mru(object, pair);
        return pair;
    }

    return pair;
}

/* Read an own member whose key is the same string object as name, when copying
 * its value needs nothing but its bits. A false result says nothing about the
 * member: the caller continues with the complete lookup. The result may be the
 * receiver's own slot. This leaves the two-entry lookup cache alone, since
 * probing it loads up to two unrelated entries of an object seen again. */
static ZR_FORCE_INLINE TZrBool object_try_copy_own_member_by_interned_name(const SZrTypeValue *receiver,
                                                                           const SZrString *name,
                                                                           SZrTypeValue *result) {
    const SZrObject *object;
    const SZrHashKeyValuePair *pair;

    ZR_ASSERT(receiver != ZR_NULL && name != ZR_NULL && result != ZR_NULL);
    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL || result->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    object = ZR_CAST(const SZrObject *, receiver->value.object);
    /* Reading a module member can raise for an export that is still pending. */
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE || !object_node_map_is_ready(object)) {
        return ZR_FALSE;
    }

    pair = object->nodeMap.buckets[ZR_HASH_MOD(name->super.hash, object->nodeMap.capacity)];
    while (pair != ZR_NULL && (pair->key.value.object != ZR_CAST(const SZrRawObject *, name) ||
                               pair->key.type != ZR_VALUE_TYPE_STRING)) {
        pair = pair->next;
    }
    if (pair == ZR_NULL || pair->value.ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    /* Copying a struct object can clone it. */
    if (pair->value.type == ZR_VALUE_TYPE_OBJECT && pair->value.isGarbageCollectable &&
        (pair->value.value.object == ZR_NULL ||
         ZR_CAST(const SZrObject *, pair->value.value.object)->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT)) {
        return ZR_FALSE;
    }

    *result = pair->value;
    return ZR_TRUE;
}

/* Read the built-in length of an array. The complete lookup returns an own entry named like the
 * property first, then the first descriptor with that name, so this declines unless the prototype
 * starts with the plain length property and the array has no such entry. A false result changes
 * nothing. The result may be the receiver's own slot. */
static ZR_FORCE_INLINE TZrBool object_try_read_array_length(SZrState *state,
                                                            const SZrTypeValue *receiver,
                                                            const SZrString *name,
                                                            SZrTypeValue *result) {
    const SZrObject *object;
    const SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;

    ZR_ASSERT(state != ZR_NULL && receiver != ZR_NULL && name != ZR_NULL && result != ZR_NULL);
    if ((receiver->type != ZR_VALUE_TYPE_ARRAY && receiver->type != ZR_VALUE_TYPE_OBJECT) ||
        receiver->value.object == ZR_NULL || result->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    object = ZR_CAST(const SZrObject *, receiver->value.object);
    if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY || object->prototype == ZR_NULL ||
        object->inlineArrayElementByteSize != 0u) {
        return ZR_FALSE;
    }

    prototype = object->prototype;
    if (prototype->memberDescriptorCount == 0u || prototype->indexContract.getLengthFunction != ZR_NULL) {
        return ZR_FALSE;
    }
    descriptor = &prototype->memberDescriptors[0];
    if (descriptor->name != name || descriptor->contractRole != ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH ||
        descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY || descriptor->getterFunction != ZR_NULL ||
        descriptor->isStatic) {
        return ZR_FALSE;
    }

    if (object_node_map_is_ready(object)) {
        const SZrHashKeyValuePair *pair =
                object->nodeMap.buckets[ZR_HASH_MOD(name->super.hash, object->nodeMap.capacity)];

        while (pair != ZR_NULL) {
            if (pair->key.type == ZR_VALUE_TYPE_STRING &&
                pair->key.value.object == ZR_CAST(const SZrRawObject *, name)) {
                return ZR_FALSE;
            }
            pair = pair->next;
        }
    }

    ZrCore_Value_InitAsInt(state, result, (TZrInt64)ZrCore_Object_SuperArrayLength(object));
    return ZR_TRUE;
}

/* Read receiver[key] for the two shapes most indexed reads have: an array whose elements are in its
 * node map, and a string key of an object without a prototype. A false result changes nothing and
 * says nothing about the entry: the caller continues with the complete lookup, which also reports
 * errors. The result may be the slot of the receiver or the key. */
static ZR_FORCE_INLINE TZrBool object_try_copy_own_entry_by_index(const SZrState *state,
                                                                  const SZrTypeValue *receiver,
                                                                  const SZrTypeValue *key,
                                                                  SZrTypeValue *result) {
    const SZrObject *object;
    const SZrObjectPrototype *prototype;
    const SZrHashKeyValuePair *pair;

    ZR_ASSERT(state != ZR_NULL && receiver != ZR_NULL && key != ZR_NULL && result != ZR_NULL);
    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL || result->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    object = ZR_CAST(const SZrObject *, receiver->value.object);
    if (!object_node_map_is_ready(object)) {
        return ZR_FALSE;
    }

    prototype = object->prototype;
    if (ZR_VALUE_IS_TYPE_INT(key->type)) {
        TZrUInt64 index = key->value.nativeObject.nativeUInt64;

        /* Raw integer storage and hidden items keep the elements elsewhere. Every write of the hidden
         * items field, and a checkpoint restore, records its pair in the array. */
        if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY || prototype == ZR_NULL ||
            object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL ||
            object->cachedHiddenItemsPair != ZR_NULL || object->cachedHiddenItemsObject != ZR_NULL ||
            prototype->indexContract.getByIndexFunction != ZR_NULL ||
            index >= (TZrUInt64)object->nodeMap.elementCount) {
            return ZR_FALSE;
        }
        pair = object->nodeMap.buckets[ZR_HASH_MOD(index, object->nodeMap.capacity)];
        while (pair != ZR_NULL && (pair->key.value.nativeObject.nativeUInt64 != index ||
                                   pair->key.type != key->type)) {
            pair = pair->next;
        }
        if (pair == ZR_NULL) {
            return ZR_FALSE;
        }
    } else if (key->type == ZR_VALUE_TYPE_STRING && key->value.object != ZR_NULL &&
               object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT && prototype == ZR_NULL &&
               state->global != ZR_NULL) {
        const SZrRawObject *name = key->value.object;

        prototype = state->global->basicTypeObjectPrototype[receiver->type];
        if (prototype != ZR_NULL && prototype->indexContract.getByIndexFunction != ZR_NULL) {
            return ZR_FALSE;
        }
        pair = object->nodeMap.buckets[ZR_HASH_MOD(name->hash, object->nodeMap.capacity)];
        while (pair != ZR_NULL && (pair->key.value.object != name || pair->key.type != ZR_VALUE_TYPE_STRING)) {
            /* Another string object with this hash can have the same text. */
            if (pair->key.type == ZR_VALUE_TYPE_STRING &&
                (pair->key.value.object == ZR_NULL || pair->key.value.object->hash == name->hash)) {
                return ZR_FALSE;
            }
            pair = pair->next;
        }
        if (pair == ZR_NULL) {
            ZrCore_Value_ResetAsNullNoProfile(result);
            return ZR_TRUE;
        }
    } else {
        return ZR_FALSE;
    }

    /* Copying a struct object can clone it. */
    if (pair->value.ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
        (pair->value.type == ZR_VALUE_TYPE_OBJECT && pair->value.isGarbageCollectable &&
         (pair->value.value.object == ZR_NULL ||
          ZR_CAST(const SZrObject *, pair->value.value.object)->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT))) {
        return ZR_FALSE;
    }

    *result = pair->value;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_get_own_string_pair_by_name_cached_unchecked(
        SZrState *state,
        SZrObject *object,
        struct SZrString *memberName) {
    SZrHashKeyValuePair *pair;
    SZrTypeValue memberKey;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);

    if (!object_node_map_is_ready(object)) {
        return ZR_NULL;
    }

    pair = object_try_get_cached_string_pair_by_name_unchecked(state, object, memberName);
    if (pair != ZR_NULL) {
        return pair;
    }

    object_make_string_key_cached_unchecked(state, memberName, &memberKey);
    pair = ZrCore_HashSet_Find(state, &object->nodeMap, &memberKey);
    if (pair != ZR_NULL && pair->key.type == ZR_VALUE_TYPE_STRING && pair->key.value.object != ZR_NULL) {
        object_cache_string_lookup_pair_mru(object, pair);
    }
    return pair;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_get_own_string_value_by_name_cached_unchecked(
        SZrState *state,
        SZrObject *object,
        struct SZrString *memberName) {
    SZrHashKeyValuePair *pair;

    pair = object_get_own_string_pair_by_name_cached_unchecked(state, object, memberName);
    return pair != ZR_NULL ? &pair->value : ZR_NULL;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_get_prototype_string_value_by_name_cached_unchecked(
        SZrState *state,
        SZrObjectPrototype *prototype,
        struct SZrString *memberName,
        TZrBool includeInherited) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);

    while (prototype != ZR_NULL) {
        const SZrTypeValue *value =
                object_get_own_string_value_by_name_cached_unchecked(state, &prototype->super, memberName);

        if (value != ZR_NULL) {
            return value;
        }
        if (!includeInherited) {
            break;
        }
        prototype = prototype->superPrototype;
    }

    return ZR_NULL;
}

static ZR_FORCE_INLINE TZrBool object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
        SZrState *state,
        SZrObject *object,
        SZrHashKeyValuePair *pair,
        const SZrTypeValue *value) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(pair != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(pair->key.type == ZR_VALUE_TYPE_STRING && pair->key.value.object != ZR_NULL);

    if (!ZrCore_Value_HasNormalizedNoOwnership(&pair->value) ||
        !ZrCore_Value_HasNormalizedNoOwnership(value)) {
        return ZR_FALSE;
    }

    if (&pair->value != value) {
        pair->value = *value;
    }
    if (value->isGarbageCollectable) {
        ZrCore_Gc_WriteBarrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);
    }
    object_cache_string_lookup_pair_mru(object, pair);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_try_set_existing_pair_plain_value_fast_unchecked(
        SZrState *state,
        SZrObject *object,
        SZrHashKeyValuePair *pair,
        const SZrTypeValue *value) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(pair != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    if (object->cachedHiddenItemsPair != ZR_NULL ||
        object->cachedHiddenItemsObject != ZR_NULL ||
        pair->key.type != ZR_VALUE_TYPE_STRING ||
        pair->key.value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(state, object, pair, value);
}

ZR_CORE_API TZrBool ZrCore_Object_GetMemberWithKeyUnchecked(SZrState *state,
                                                            SZrTypeValue *receiver,
                                                            struct SZrString *memberName,
                                                            const SZrTypeValue *memberKey,
                                                            SZrTypeValue *result);

struct SZrFunction *ZrCore_Object_GetMemberCachedCallableTargetUnchecked(SZrState *state,
                                                                         struct SZrObjectPrototype *ownerPrototype,
                                                                         TZrUInt32 descriptorIndex);

TZrBool ZrCore_Object_GetMemberCachedCallableUnchecked(SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       struct SZrObjectPrototype *ownerPrototype,
                                                       TZrUInt32 descriptorIndex,
                                                       struct SZrFunction *cachedCallable,
                                                       SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_TryGetMemberWithKeyFastUnchecked(SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   struct SZrString *memberName,
                                                                   const SZrTypeValue *memberKey,
                                                                   SZrTypeValue *result,
                                                                   TZrBool *outHandled);

TZrBool ZrCore_Object_SetMemberWithKeyUnchecked(SZrState *state,
                                                SZrTypeValue *receiver,
                                                struct SZrString *memberName,
                                                const SZrTypeValue *memberKey,
                                                const SZrTypeValue *value);

TZrBool ZrCore_Object_SetMemberWithKeyUncheckedStackOperands(SZrState *state,
                                                             SZrTypeValue *receiver,
                                                             struct SZrString *memberName,
                                                             const SZrTypeValue *memberKey,
                                                             const SZrTypeValue *value);

TZrBool ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(SZrState *state,
                                                                      SZrTypeValue *receiver,
                                                                      struct SZrObjectPrototype *ownerPrototype,
                                                                      TZrUInt32 descriptorIndex,
                                                                      const SZrTypeValue *value);

void ZrCore_Object_SetExistingPairValueUnchecked(SZrState *state,
                                                 SZrObject *object,
                                                 SZrHashKeyValuePair *pair,
                                                 const SZrTypeValue *value);

ZR_CORE_API void ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(SZrState *state,
                                                                          SZrObject *object,
                                                                          SZrHashKeyValuePair *pair,
                                                                          const SZrTypeValue *value);

TZrBool ZrCore_Object_TrySetMemberWithKeyFastUnchecked(SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       struct SZrString *memberName,
                                                       const SZrTypeValue *memberKey,
                                                       const SZrTypeValue *value,
                                                       TZrBool *outHandled);

TZrBool ZrCore_Object_TrySetMemberWithKeyFastUncheckedStackOperands(SZrState *state,
                                                                    SZrTypeValue *receiver,
                                                                    struct SZrString *memberName,
                                                                    const SZrTypeValue *memberKey,
                                                                    const SZrTypeValue *value,
                                                                    TZrBool *outHandled);

ZR_CORE_API TZrBool ZrCore_Object_GetByIndexUnchecked(SZrState *state,
                                                      SZrTypeValue *receiver,
                                                      const SZrTypeValue *key,
                                                      SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_GetByIndexUncheckedStackOperands(SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   SZrTypeValue *result);

TZrBool ZrCore_Object_TryGetByIndexReadonlyInlineFastStackOperands(SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   SZrTypeValue *result);

ZR_CORE_API TZrBool ZrCore_Object_SetByIndexUnchecked(SZrState *state,
                                                      SZrTypeValue *receiver,
                                                      const SZrTypeValue *key,
                                                      const SZrTypeValue *value);

/* Replace a plain value in an entry that receiver[key] already has: an integer index of a script array
 * whose elements are in its node map, or a string key of an object without a prototype. A false result
 * changes nothing, and the caller continues with the complete write, which also reports errors. */
ZR_CORE_API TZrBool ZrCore_Object_TryReplaceEntryByIndex(SZrState *state,
                                                         const SZrTypeValue *receiver,
                                                         const SZrTypeValue *key,
                                                         const SZrTypeValue *value);

ZR_CORE_API TZrBool ZrCore_Object_SetByIndexUncheckedStackOperands(SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   const SZrTypeValue *value);

TZrBool ZrCore_Object_TrySetByIndexReadonlyInlineFastStackOperands(SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   const SZrTypeValue *value);

#endif
