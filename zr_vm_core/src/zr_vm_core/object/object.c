//
// Created by HeJiahui on 2025/6/22.
//
#include "zr_vm_core/object.h"
#include "object/object_call_internal.h"
#include "object/object_write_internal.h"
#include "object/object_super_array_internal.h"
#include "gc/gc_domain_internal.h"
#include "gc/gc_internal.h"
#include "gc/gc_temporary_roots.h"

#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/conversion.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/gc_domain.h"
#include "zr_vm_core/hash_set.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_common/zr_ast_constants.h"
#include "zr_vm_library/native_binding.h"
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#if defined(ZR_PLATFORM_WIN)
#include <windows.h>
#endif

#define ZR_MODULE_RUNTIME_PENDING_ENTRY_EXPORTS ((TZrUInt8)1)

static volatile TZrUInt64 gObjectPrototypeNextShapeId = 0u;

static TZrUInt64 object_prototype_next_shape_id(void) {
    TZrUInt64 shapeId;

    do {
#if defined(ZR_PLATFORM_WIN)
        shapeId = (TZrUInt64)InterlockedIncrement64((volatile LONG64 *)&gObjectPrototypeNextShapeId);
#else
        shapeId = (TZrUInt64)__atomic_add_fetch(&gObjectPrototypeNextShapeId, 1u, __ATOMIC_RELAXED);
#endif
    } while (shapeId == 0u);
    return shapeId;
}

static void object_bump_member_version(SZrObject *object) {
    if (object == ZR_NULL) {
        return;
    }

    object->memberVersion++;
    if (object->memberVersion == 0u) {
        object->memberVersion++;
    }
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        SZrObjectPrototype *prototype = (SZrObjectPrototype *)object;
        if (prototype->shapeId == 0u) {
            prototype->shapeId = object_prototype_next_shape_id();
        }
        if (prototype->shapeGeneration == 0u) {
            prototype->shapeGeneration = 1u;
        } else {
            prototype->shapeGeneration++;
            if (prototype->shapeGeneration == 0u) {
                prototype->shapeGeneration++;
            }
        }
    }
}

void ZrCore_ObjectPrototype_MarkMutation(SZrObjectPrototype *prototype) {
    if (prototype == ZR_NULL) {
        return;
    }

    if (++prototype->layoutGeneration == 0u) ++prototype->layoutGeneration;
    object_bump_member_version(&prototype->super);
}

enum {
    ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_GET_FLAGS =
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_NO_SELF_REBIND |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_INLINE_VALUE_CONTEXT |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_RESULT_ALWAYS_WRITTEN |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_READONLY_INLINE_VALUE_CONTEXT,
    ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_SET_FLAGS =
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_NO_SELF_REBIND |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_INLINE_VALUE_CONTEXT |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_READONLY_INLINE_VALUE_CONTEXT |
            ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_FLAG_RESULT_OPTIONAL
};

#if defined(ZR_DEBUG)
static TZrBool object_trace_enabled(void);
static void object_trace(const TZrChar *format, ...);
#else
#define object_trace(...) ((void)0)
#endif

static const TZrChar *object_module_name_string(SZrState *state, const SZrObjectModule *module) {
    if (state == ZR_NULL || module == ZR_NULL) {
        return "<module>";
    }

    if (module->moduleName != ZR_NULL) {
        const TZrChar *name = ZrCore_String_GetNativeString(module->moduleName);
        if (name != ZR_NULL) {
            return name;
        }
    }

    if (module->fullPath != ZR_NULL) {
        const TZrChar *name = ZrCore_String_GetNativeString(module->fullPath);
        if (name != ZR_NULL) {
            return name;
        }
    }

    return "<module>";
}

static TZrBool object_can_skip_new_owner_write_barrier_for_object(const SZrObject *object) {
    return (TZrBool)(object != ZR_NULL &&
                     object->super.garbageCollectMark.storageKind ==
                             ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE);
}

static TZrBool object_can_skip_new_owner_write_barrier(const SZrTypeValue *receiver) {
    return (TZrBool)(receiver != ZR_NULL &&
                     (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY) &&
                     receiver->value.object != ZR_NULL &&
                     receiver->value.object->garbageCollectMark.storageKind ==
                             ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE);
}

static TZrBool object_module_guard_pending_export(SZrState *state,
                                                  SZrObject *object,
                                                  SZrString *memberName) {
    const SZrModuleExportDescriptor *descriptor;
    SZrObjectModule *module;
    const TZrChar *moduleNameText;
    const TZrChar *memberNameText;

    if (state == ZR_NULL || object == ZR_NULL || memberName == ZR_NULL ||
        object->internalType != ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        return ZR_FALSE;
    }

    module = (SZrObjectModule *)object;
    descriptor = ZrCore_Module_FindExportDescriptor(module, memberName);
    if (descriptor != ZR_NULL && descriptor->accessModifier != ZR_ACCESS_CONSTANT_PUBLIC) {
        descriptor = ZR_NULL;
    }

    moduleNameText = object_module_name_string(state, module);
    memberNameText = ZrCore_String_GetNativeString(memberName);
    if (memberNameText == ZR_NULL) {
        memberNameText = "<export>";
    }

    if (module->initState == ZR_MODULE_INIT_STATE_FAILED) {
        ZrCore_Debug_RunError(state,
                              "module initialization failed: export '%s.%s' is unavailable because module '%s' failed during __entry__",
                              moduleNameText,
                              memberNameText,
                              moduleNameText);
    }

    if (descriptor != ZR_NULL &&
        descriptor->readiness == ZR_MODULE_EXPORT_READY_ENTRY &&
        !descriptor->isReady &&
        (module->initState == ZR_MODULE_INIT_STATE_INITIALIZING ||
         (module->reserved0 & ZR_MODULE_RUNTIME_PENDING_ENTRY_EXPORTS) != 0)) {
        ZrCore_Debug_RunError(state,
                              "circular import initialization: export '%s.%s' is not ready because module '%s' is still executing __entry__",
                              moduleNameText,
                              memberNameText,
                              moduleNameText);
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool object_key_matches_known_field(SZrState *state,
                                                              const SZrTypeValue *key,
                                                              const TZrChar *literal) {
    SZrString *knownField;
    SZrString *keyString;

    if (state == ZR_NULL || key == ZR_NULL || literal == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    knownField = ZrCore_Object_CachedKnownFieldString(state, literal);
    if (knownField == ZR_NULL) {
        return ZR_FALSE;
    }
    if (key->value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(knownField)) {
        return ZR_TRUE;
    }

    keyString = ZR_CAST_STRING(state, key->value.object);
    if (keyString == ZR_NULL) {
        return ZR_FALSE;
    }

    /*
     * Short strings are interned by content, so a pointer miss already proves
     * they cannot match the cached known-field literal.
     */
    if (ZrCore_String_IsShort(keyString) || ZrCore_String_IsShort(knownField)) {
        return ZR_FALSE;
    }

    return ZrCore_String_Equal(keyString, knownField);
}

static ZR_FORCE_INLINE TZrBool object_key_matches_string(SZrState *state,
                                                         const SZrTypeValue *key,
                                                         SZrString *expected) {
    SZrString *keyString;

    if (state == ZR_NULL || key == ZR_NULL || expected == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    if (key->value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(expected)) {
        return ZR_TRUE;
    }

    keyString = ZR_CAST_STRING(state, key->value.object);
    if (keyString == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZrCore_String_IsShort(keyString) || ZrCore_String_IsShort(expected)) {
        return ZR_FALSE;
    }

    return ZrCore_String_Equal(keyString, expected);
}

static ZR_FORCE_INLINE TZrBool object_key_is_hidden_items_field(SZrState *state, const SZrTypeValue *key) {
    return object_key_matches_known_field(state, key, ZR_OBJECT_HIDDEN_ITEMS_FIELD);
}

static ZR_FORCE_INLINE const SZrTypeValue *object_try_get_cached_iterator_current_value(
        SZrState *state,
        SZrObject *iteratorObject,
        SZrString *currentMemberName) {
    SZrHashKeyValuePair *pair;

    if (iteratorObject == ZR_NULL || currentMemberName == ZR_NULL) {
        return ZR_NULL;
    }

    pair = iteratorObject->cachedIteratorCurrentPair;
    if (pair == ZR_NULL || !object_key_matches_string(state, &pair->key, currentMemberName)) {
        return ZR_NULL;
    }

    return &pair->value;
}

static ZR_FORCE_INLINE SZrObject *object_try_get_cached_iterator_source_object(SZrState *state,
                                                                               SZrObject *iteratorObject) {
    SZrHashKeyValuePair *pair;
    SZrTypeValue *value;

    if (state == ZR_NULL || iteratorObject == ZR_NULL) {
        return ZR_NULL;
    }

    pair = iteratorObject->cachedIteratorSourcePair;
    if (pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_NULL;
    }

    value = &pair->value;
    if ((value->type != ZR_VALUE_TYPE_OBJECT && value->type != ZR_VALUE_TYPE_ARRAY) || value->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    return ZR_CAST_OBJECT(state, value->value.object);
}

static ZR_FORCE_INLINE TZrBool object_try_get_cached_iterator_index(SZrObject *iteratorObject,
                                                                    TZrInt64 *outIndex) {
    SZrHashKeyValuePair *pair;
    SZrTypeValue *value;

    if (iteratorObject == ZR_NULL || outIndex == ZR_NULL) {
        return ZR_FALSE;
    }

    pair = iteratorObject->cachedIteratorIndexPair;
    if (pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    value = &pair->value;
    if (ZR_VALUE_IS_TYPE_SIGNED_INT(value->type)) {
        *outIndex = value->value.nativeObject.nativeInt64;
        return ZR_TRUE;
    }
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(value->type)) {
        *outIndex = (TZrInt64)value->value.nativeObject.nativeUInt64;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool object_try_set_cached_iterator_int_pair(SZrObject *iteratorObject,
                                                                       SZrHashKeyValuePair *pair,
                                                                       TZrInt64 value) {
    if (iteratorObject == ZR_NULL || pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING ||
        pair->key.value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    ZR_VALUE_FAST_SET(&pair->value, nativeInt64, value, ZR_VALUE_TYPE_INT64);
    object_bump_member_version(iteratorObject);
    iteratorObject->cachedStringLookupPair = pair;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_try_set_cached_iterator_current_null(SZrObject *iteratorObject) {
    SZrHashKeyValuePair *pair;

    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    pair = iteratorObject->cachedIteratorCurrentPair;
    if (pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNullNoProfile(&pair->value);
    object_bump_member_version(iteratorObject);
    iteratorObject->cachedStringLookupPair = pair;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_try_set_cached_iterator_current_value(SZrState *state,
                                                                            SZrObject *iteratorObject,
                                                                            const SZrTypeValue *value) {
    SZrHashKeyValuePair *pair;

    if (state == ZR_NULL || iteratorObject == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    pair = iteratorObject->cachedIteratorCurrentPair;
    if (pair == ZR_NULL || pair->key.type != ZR_VALUE_TYPE_STRING || pair->key.value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Object_SetExistingPairValueUnchecked(state, iteratorObject, pair, value);
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    object_bump_member_version(iteratorObject);
    iteratorObject->cachedStringLookupPair = pair;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_try_move_next_cached_raw_int_array_iterator(SZrState *state,
                                                                                  SZrObject *iteratorObject,
                                                                                  TZrBool *outMoved) {
    SZrObject *source;
    TZrInt64 index;

    if (outMoved != ZR_NULL) {
        *outMoved = ZR_FALSE;
    }
    if (state == ZR_NULL || iteratorObject == ZR_NULL || outMoved == ZR_NULL ||
        iteratorObject->cachedIteratorCurrentPair == ZR_NULL ||
        iteratorObject->cachedIteratorIndexPair == ZR_NULL) {
        return ZR_FALSE;
    }

    source = object_try_get_cached_iterator_source_object(state, iteratorObject);
    if (source == ZR_NULL || source->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
        source->superArrayStorageMode != ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL ||
        source->superArrayRawIntData == ZR_NULL ||
        source->superArrayRawIntLength > source->superArrayRawIntCapacity ||
        !object_try_get_cached_iterator_index(iteratorObject, &index) ||
        index < 0) {
        return ZR_FALSE;
    }

    if ((TZrUInt64)index >= (TZrUInt64)source->superArrayRawIntLength) {
        if (!object_try_set_cached_iterator_current_null(iteratorObject)) {
            return ZR_FALSE;
        }
        *outMoved = ZR_FALSE;
        return ZR_TRUE;
    }

    ZrCore_Profile_RecordMemoryCurrent(ZR_PROFILE_MEMORY_RAW_INT_HIT_COUNT, 1u);
    if (!object_try_set_cached_iterator_int_pair(iteratorObject,
                                                 iteratorObject->cachedIteratorCurrentPair,
                                                 source->superArrayRawIntData[(TZrSize)index]) ||
        !object_try_set_cached_iterator_int_pair(iteratorObject,
                                                 iteratorObject->cachedIteratorIndexPair,
                                                 index + 1)) {
        return ZR_FALSE;
    }
    *outMoved = ZR_TRUE;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_try_move_next_cached_array_iterator(SZrState *state,
                                                                          SZrObject *iteratorObject,
                                                                          TZrBool *outMoved) {
    SZrObject *source;
    TZrInt64 index;
    SZrTypeValue key;
    const SZrTypeValue *current;

    if (outMoved != ZR_NULL) {
        *outMoved = ZR_FALSE;
    }
    if (state == ZR_NULL || iteratorObject == ZR_NULL || outMoved == ZR_NULL ||
        iteratorObject->cachedIteratorCurrentPair == ZR_NULL ||
        iteratorObject->cachedIteratorIndexPair == ZR_NULL) {
        return ZR_FALSE;
    }

    if (object_try_move_next_cached_raw_int_array_iterator(state, iteratorObject, outMoved)) {
        return ZR_TRUE;
    }

    source = object_try_get_cached_iterator_source_object(state, iteratorObject);
    if (source == ZR_NULL || source->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
        !object_try_get_cached_iterator_index(iteratorObject, &index) || index < 0) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsInt(state, &key, index);
    current = ZrCore_Object_GetValue(state, source, &key);
    if (current == ZR_NULL) {
        if (!object_try_set_cached_iterator_current_null(iteratorObject)) {
            return ZR_FALSE;
        }
        *outMoved = ZR_FALSE;
        return ZR_TRUE;
    }

    if (!object_try_set_cached_iterator_current_value(state, iteratorObject, current) ||
        !object_try_set_cached_iterator_int_pair(iteratorObject,
                                                 iteratorObject->cachedIteratorIndexPair,
                                                 index + 1)) {
        return ZR_FALSE;
    }
    *outMoved = ZR_TRUE;
    return ZR_TRUE;
}

static void object_refresh_hidden_items_object_cache(SZrState *state,
                                                     SZrObject *object,
                                                     const SZrTypeValue *key,
                                                     SZrHashKeyValuePair *pair) {
    SZrObject *itemsObject;

    if (object == ZR_NULL || !object_key_is_hidden_items_field(state, key)) {
        return;
    }

    object->cachedHiddenItemsPair = pair;
    object->cachedHiddenItemsObject = ZR_NULL;
    if (pair == ZR_NULL) {
        return;
    }

    if (pair->value.type != ZR_VALUE_TYPE_OBJECT && pair->value.type != ZR_VALUE_TYPE_ARRAY) {
        return;
    }

    itemsObject = ZR_CAST_OBJECT(state, pair->value.value.object);
    if (itemsObject != ZR_NULL && itemsObject->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY) {
        object->cachedHiddenItemsObject = itemsObject;
    }
}

static ZR_FORCE_INLINE SZrProfileRuntime *object_profile_runtime(SZrState *state) {
    return (state != ZR_NULL && state->global != ZR_NULL) ? state->global->profileRuntime : ZR_NULL;
}

static ZR_FORCE_INLINE void object_record_helper(SZrState *state, EZrProfileHelperKind kind) {
    if (kind == ZR_PROFILE_HELPER_VALUE_COPY) {
        ZrCore_Profile_RecordValueCopyFromState(state, sizeof(SZrTypeValue));
    } else {
        SZrProfileRuntime *runtime = object_profile_runtime(state);

        if (ZR_UNLIKELY(runtime != ZR_NULL && runtime->recordHelpers)) {
            runtime->helperCounts[kind]++;
        }
    }
}

/* 范围内的下标写入必须先把原始缓冲交回节点图。范围外的键留在节点图，
 * 原始缓冲继续作为规范存储，会话快照才能同时保留两侧。 */
static ZR_FORCE_INLINE TZrBool object_key_hits_active_raw_index(const SZrObject *object,
                                                                 const SZrTypeValue *key) {
    TZrInt64 index;

    if (object == ZR_NULL || key == ZR_NULL ||
        object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
        object->superArrayStorageMode != ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL ||
        object->superArrayRawIntData == ZR_NULL ||
        object->superArrayRawIntLength == 0u) {
        return ZR_FALSE;
    }
    switch (key->type) {
        case ZR_VALUE_TYPE_INT8:
        case ZR_VALUE_TYPE_INT16:
        case ZR_VALUE_TYPE_INT32:
        case ZR_VALUE_TYPE_INT64:
            index = key->value.nativeObject.nativeInt64;
            break;
        case ZR_VALUE_TYPE_UINT8:
        case ZR_VALUE_TYPE_UINT16:
        case ZR_VALUE_TYPE_UINT32:
        case ZR_VALUE_TYPE_UINT64:
            return (TZrBool)(key->value.nativeObject.nativeUInt64 <
                             (TZrUInt64)object->superArrayRawIntLength);
        default:
            return ZR_FALSE;
    }
    return (TZrBool)(index >= 0 && (TZrUInt64)index < (TZrUInt64)object->superArrayRawIntLength);
}

static ZR_FORCE_INLINE TZrBool object_disable_raw_int_storage_for_generic_array_write(SZrState *state,
                                                                                      SZrObject *object) {
    if (object != ZR_NULL &&
        object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
        object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL) {
        if (!zr_super_array_raw_int_materialize_dirty(state, object)) {
            return ZR_FALSE;
        }
        /* Materialization transfers ownership to the node map. Keep the mode
         * explicit so a following generic write cannot re-enter raw storage. */
        object->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
        object->superArrayRawIntDirty = ZR_FALSE;
    }
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void object_copy_value_profiled(SZrState *state,
                                                       SZrTypeValue *destination,
                                                       const SZrTypeValue *source) {
    object_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
    ZrCore_Value_CopyNoProfile(state, destination, source);
}

static ZR_FORCE_INLINE TZrBool object_can_copy_transient_result_by_bits(const SZrTypeValue *destination,
                                                                        const SZrTypeValue *source) {
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);
    ZR_ASSERT(source->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
              (source->ownershipControl == ZR_NULL && source->ownershipWeakRef == ZR_NULL));
    ZR_ASSERT(destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
              (destination->ownershipControl == ZR_NULL && destination->ownershipWeakRef == ZR_NULL));
    return (TZrBool)(((TZrUInt32)source->ownershipKind | (TZrUInt32)destination->ownershipKind) ==
                     (TZrUInt32)ZR_OWNERSHIP_VALUE_KIND_NONE);
}

static ZR_FORCE_INLINE void object_copy_value_to_transient_result_profiled(SZrState *state,
                                                                           SZrTypeValue *destination,
                                                                           const SZrTypeValue *source) {
    object_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
    if (ZR_LIKELY(object_can_copy_transient_result_by_bits(destination, source))) {
        *destination = *source;
        return;
    }

    ZrCore_Value_CopyNoProfile(state, destination, source);
}

static ZR_FORCE_INLINE TZrBool object_value_resides_on_vm_stack(const SZrState *state, const SZrTypeValue *value) {
    TZrStackValuePointer stackValue;

    if (state == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    stackValue = ZR_CAST(TZrStackValuePointer, value);
    return (TZrBool)(stackValue >= state->stackBase.valuePointer && stackValue < state->stackTail.valuePointer);
}

static ZR_FORCE_INLINE SZrObjectPrototype *object_resolve_index_receiver_prototype_unchecked(
        SZrState *state,
        const SZrTypeValue *receiver,
        SZrObject *object) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    if (object->prototype != ZR_NULL) {
        return object->prototype;
    }

    if (state->global == ZR_NULL || receiver->type >= ZR_VALUE_TYPE_ENUM_MAX) {
        return ZR_NULL;
    }

    return state->global->basicTypeObjectPrototype[receiver->type];
}

static ZR_FORCE_INLINE void object_refresh_cached_string_lookup_pair(SZrObject *object,
                                                                     const SZrTypeValue *key,
                                                                     SZrHashKeyValuePair *pair) {
    if (object == ZR_NULL || pair == ZR_NULL || key == ZR_NULL || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return;
    }

    object_cache_string_lookup_pair_mru(object, pair);
}

static TZrBool ensure_managed_field_capacity(SZrState *state, SZrObjectPrototype *prototype, TZrUInt32 minimumCapacity) {
    SZrManagedFieldInfo *newFields;
    TZrUInt32 newCapacity;
    TZrSize newSize;

    if (state == ZR_NULL || prototype == ZR_NULL) {
        return ZR_FALSE;
    }

    if (prototype->managedFieldCapacity >= minimumCapacity) {
        return ZR_TRUE;
    }

    newCapacity = prototype->managedFieldCapacity > 0 ? prototype->managedFieldCapacity : ZR_RUNTIME_OBJECT_PROTOTYPE_INITIAL_CAPACITY;
    while (newCapacity < minimumCapacity) {
        newCapacity *= ZR_RUNTIME_OBJECT_PROTOTYPE_GROWTH_FACTOR;
    }

    newSize = newCapacity * sizeof(SZrManagedFieldInfo);
    newFields = (SZrManagedFieldInfo *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                 newSize,
                                                                 ZR_MEMORY_NATIVE_TYPE_OBJECT);
    if (newFields == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(newFields, 0, newSize);
    if (prototype->managedFields != ZR_NULL && prototype->managedFieldCount > 0) {
        memcpy(newFields,
               prototype->managedFields,
               prototype->managedFieldCount * sizeof(SZrManagedFieldInfo));
        ZrCore_Memory_RawFreeWithType(state->global,
                                prototype->managedFields,
                                prototype->managedFieldCapacity * sizeof(SZrManagedFieldInfo),
                                ZR_MEMORY_NATIVE_TYPE_OBJECT);
    }

    prototype->managedFields = newFields;
    prototype->managedFieldCapacity = newCapacity;
    return ZR_TRUE;
}

static const SZrManagedFieldInfo *object_prototype_find_managed_field(SZrObjectPrototype *prototype,
                                                                      SZrString *memberName,
                                                                      TZrBool includeInherited) {
    while (prototype != ZR_NULL) {
        for (TZrUInt32 index = 0; index < prototype->managedFieldCount; index++) {
            SZrManagedFieldInfo *fieldInfo = &prototype->managedFields[index];
            if (fieldInfo->name != ZR_NULL && memberName != ZR_NULL &&
                ZrCore_String_Equal(fieldInfo->name, memberName)) {
                return fieldInfo;
            }
        }

        if (!includeInherited) {
            break;
        }
        prototype = prototype->superPrototype;
    }

    return ZR_NULL;
}

static ZR_FORCE_INLINE void object_make_string_key_unchecked(SZrState *state, SZrString *name, SZrTypeValue *outKey) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(name != ZR_NULL);
    ZR_ASSERT(outKey != ZR_NULL);

    ZrCore_Value_InitAsRawObject(state, outKey, ZR_CAST_RAW_OBJECT_AS_SUPER(name));
    outKey->type = ZR_VALUE_TYPE_STRING;
}

static TZrBool object_make_string_key(SZrState *state, SZrString *name, SZrTypeValue *outKey) {
    if (state == ZR_NULL || name == ZR_NULL || outKey == ZR_NULL) {
        return ZR_FALSE;
    }

    object_make_string_key_unchecked(state, name, outKey);
    return ZR_TRUE;
}

static TZrBool object_make_cached_string_key(SZrState *state, const TZrChar *name, SZrTypeValue *outKey) {
    return object_make_string_key(state, ZrCore_Object_CachedKnownFieldString(state, name), outKey);
}

static TZrBool object_make_hidden_key(SZrState *state, const TZrChar *name, SZrTypeValue *outKey) {
    return object_make_cached_string_key(state, name, outKey);
}

static TZrBool object_hidden_set(SZrState *state, SZrObject *object, const TZrChar *name, const SZrTypeValue *value) {
    return ZrCore_Object_TrySetFieldCString(state, object, name, value);
}

static TZrBool object_hidden_get(SZrState *state, SZrObject *object, const TZrChar *name, SZrTypeValue *outValue) {
    SZrTypeValue key;
    const SZrTypeValue *value;

    if (state == ZR_NULL || object == ZR_NULL || outValue == ZR_NULL || !object_make_hidden_key(state, name, &key)) {
        return ZR_FALSE;
    }

    value = ZrCore_Object_GetValue(state, object, &key);
    if (value == ZR_NULL) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(outValue);
    ZrCore_Value_Copy(state, outValue, value);
    return ZR_TRUE;
}

static SZrObjectPrototype *object_value_resolve_prototype(SZrState *state, const SZrTypeValue *value) {
    SZrObject *object;

    if (state == ZR_NULL || value == ZR_NULL) {
        return ZR_NULL;
    }

    if ((value->type != ZR_VALUE_TYPE_OBJECT &&
         value->type != ZR_VALUE_TYPE_ARRAY &&
         value->type != ZR_VALUE_TYPE_STRING) ||
        value->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    if (value->type == ZR_VALUE_TYPE_OBJECT || value->type == ZR_VALUE_TYPE_ARRAY) {
        object = ZR_CAST_OBJECT(state, value->value.object);
        if (object != ZR_NULL && object->prototype != ZR_NULL) {
            return object->prototype;
        }
    }

    if (state->global == ZR_NULL || value->type >= ZR_VALUE_TYPE_ENUM_MAX) {
        return ZR_NULL;
    }

    return state->global->basicTypeObjectPrototype[value->type];
}

static ZR_FORCE_INLINE SZrObjectPrototype *object_value_resolve_prototype_unchecked(SZrState *state,
                                                                                     const SZrTypeValue *value) {
    SZrObject *object = ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT((value->type == ZR_VALUE_TYPE_OBJECT ||
               value->type == ZR_VALUE_TYPE_ARRAY ||
               value->type == ZR_VALUE_TYPE_STRING) &&
              value->value.object != ZR_NULL);

    if (value->type == ZR_VALUE_TYPE_OBJECT || value->type == ZR_VALUE_TYPE_ARRAY) {
        object = ZR_CAST_OBJECT(state, value->value.object);
        if (object != ZR_NULL && object->prototype != ZR_NULL) {
            return object->prototype;
        }
    }

    if (state->global == ZR_NULL || value->type >= ZR_VALUE_TYPE_ENUM_MAX) {
        return ZR_NULL;
    }

    return value->type < ZR_VALUE_TYPE_ENUM_MAX ? state->global->basicTypeObjectPrototype[value->type] : ZR_NULL;
}

static ZR_FORCE_INLINE SZrHashKeyValuePair *object_get_own_pair_unchecked(SZrState *state,
                                                                          SZrObject *object,
                                                                          const SZrTypeValue *key) {
    SZrHashKeyValuePair *pair;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);

    if (object_key_hits_active_raw_index(object, key) &&
        !ZrCore_Object_SuperArrayMaterializeGeneric(state, object)) {
        return ZR_NULL;
    }

    if (!object_node_map_is_ready(object)) {
        return ZR_NULL;
    }

    pair = object_try_get_cached_string_pair_unchecked(state, object, key);
    if (pair != ZR_NULL) {
        return pair;
    }

    pair = ZrCore_HashSet_Find(state, &object->nodeMap, key);
    object_refresh_cached_string_lookup_pair(object, key, pair);
    return pair;
}

static const SZrTypeValue *object_get_own_value(SZrState *state, SZrObject *object, const SZrTypeValue *key) {
    SZrHashKeyValuePair *pair;

    if (state == ZR_NULL || object == ZR_NULL || key == ZR_NULL || !object_node_map_is_ready(object)) {
        return ZR_NULL;
    }

    pair = object_get_own_pair_unchecked(state, object, key);
    return pair != ZR_NULL ? &pair->value : ZR_NULL;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_get_own_value_unchecked(SZrState *state,
                                                                          SZrObject *object,
                                                                          const SZrTypeValue *key) {
    SZrHashKeyValuePair *pair;

    pair = object_get_own_pair_unchecked(state, object, key);
    return pair != ZR_NULL ? &pair->value : ZR_NULL;
}

static ZR_FORCE_INLINE const SZrTypeValue *object_get_prototype_value_unchecked(SZrState *state,
                                                                                SZrObjectPrototype *prototype,
                                                                                const SZrTypeValue *key,
                                                                                TZrBool includeInherited) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);

    while (prototype != ZR_NULL) {
        const SZrTypeValue *value = object_get_own_value_unchecked(state, &prototype->super, key);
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

static TZrBool object_allows_dynamic_member_write(const SZrObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object->prototype == ZR_NULL || object->prototype->dynamicMemberCapable;
}

/* Call sites cache which members a class has and the functions among them, never
 * the value of a static field. */
static ZR_FORCE_INLINE TZrBool object_write_keeps_member_caches_valid(const SZrObject *object,
                                                                      const SZrTypeValue *oldValue,
                                                                      const SZrTypeValue *newValue) {
    return (TZrBool)(object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE &&
                     oldValue->type != ZR_VALUE_TYPE_FUNCTION && oldValue->type != ZR_VALUE_TYPE_CLOSURE &&
                     newValue->type != ZR_VALUE_TYPE_FUNCTION && newValue->type != ZR_VALUE_TYPE_CLOSURE);
}

static ZR_FORCE_INLINE void object_set_existing_pair_value_and_bump_member_version_unchecked(
        SZrState *state,
        SZrObject *object,
        SZrHashKeyValuePair *pair,
        const SZrTypeValue *value,
        TZrBool skipWriteBarrier) {
    TZrBool keepsCaches;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(pair != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    keepsCaches = object_write_keeps_member_caches_valid(object, &pair->value, value);

    if (skipWriteBarrier && object_can_skip_new_owner_write_barrier_for_object(object)) {
        ZrCore_Object_SetExistingPairValueNoWriteBarrierUnchecked(state, object, pair, value);
    } else {
        ZrCore_Object_SetExistingPairValueUnchecked(state, object, pair, value);
    }
    if (!keepsCaches) {
        object_bump_member_version(object);
    }
}

static TZrBool object_can_use_direct_index_fallback(const SZrObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object->prototype == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY;
}

static ZR_FORCE_INLINE TZrBool object_can_use_direct_index_fallback_unchecked(const SZrObject *object) {
    ZR_ASSERT(object != ZR_NULL);
    return object->prototype == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY;
}

static ZR_FORCE_INLINE TZrBool object_cached_readonly_inline_get_fast_shape_matches(
        const SZrObjectKnownNativeDirectDispatch *directDispatch) {
    return (TZrBool)(directDispatch != ZR_NULL &&
                     directDispatch->readonlyInlineGetFastCallback != ZR_NULL &&
                     directDispatch->usesReceiver &&
                     directDispatch->rawArgumentCount == 2u &&
                     (directDispatch->reserved0 & ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_GET_FLAGS) ==
                             ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_GET_FLAGS);
}

static ZR_FORCE_INLINE TZrBool object_cached_readonly_inline_set_fast_shape_matches(
        const SZrObjectKnownNativeDirectDispatch *directDispatch) {
    return (TZrBool)(directDispatch != ZR_NULL &&
                     directDispatch->readonlyInlineSetNoResultFastCallback != ZR_NULL &&
                     directDispatch->usesReceiver &&
                     directDispatch->rawArgumentCount == 3u &&
                     (directDispatch->reserved0 & ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_SET_FLAGS) ==
                             ZR_OBJECT_CACHED_INDEX_READONLY_INLINE_SET_FLAGS);
}

static ZR_FORCE_INLINE TZrBool object_try_call_hot_cached_known_native_get_by_index_readonly_inline_stack_operands(
        SZrState *state,
        const SZrObject *object,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    const SZrObjectKnownNativeDirectDispatch *directDispatch;
    FZrObjectKnownNativeReadonlyInlineGetFastCallback fastCallback;
    TZrBool success = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (state->debugHookSignal != 0u ||
        object->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT ||
        object->prototype == ZR_NULL) {
        return ZR_FALSE;
    }

    directDispatch = &object->prototype->indexContract.getByIndexKnownNativeDirectDispatch;
    fastCallback = directDispatch->readonlyInlineGetFastCallback;
    if (fastCallback == ZR_NULL ||
        ((directDispatch->reserved1 &
          ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_HOT_FLAG_READONLY_INLINE_GET_FAST_READY) == 0u &&
         !object_cached_readonly_inline_get_fast_shape_matches(directDispatch))) {
        return ZR_FALSE;
    }

    success = fastCallback(state, receiver, key, result);
    if (!success && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        ZrCore_Value_ResetAsNullNoProfile(result);
        success = ZR_TRUE;
    }

    return state->threadStatus == ZR_THREAD_STATUS_FINE && success;
}

static ZR_FORCE_INLINE TZrBool object_try_call_hot_cached_known_native_set_by_index_readonly_inline_stack_operands(
        SZrState *state,
        const SZrObject *object,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value) {
    const SZrObjectKnownNativeDirectDispatch *directDispatch;
    FZrObjectKnownNativeReadonlyInlineSetNoResultFastCallback fastCallback;
    TZrBool success = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(object != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    if (state->debugHookSignal != 0u ||
        object->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT ||
        object->prototype == ZR_NULL) {
        return ZR_FALSE;
    }

    directDispatch = &object->prototype->indexContract.setByIndexKnownNativeDirectDispatch;
    fastCallback = directDispatch->readonlyInlineSetNoResultFastCallback;
    if (fastCallback == ZR_NULL ||
        ((directDispatch->reserved1 &
          ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_HOT_FLAG_READONLY_INLINE_SET_NO_RESULT_FAST_READY) == 0u &&
         !object_cached_readonly_inline_set_fast_shape_matches(directDispatch))) {
        return ZR_FALSE;
    }

    success = fastCallback(state, receiver, key, value);
    if (!success && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        success = ZR_TRUE;
    }

    return state->threadStatus == ZR_THREAD_STATUS_FINE && success;
}

static ZR_FORCE_INLINE TZrBool object_try_get_by_index_readonly_inline_fast_stack_operands(
        SZrState *state,
        SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    SZrObject *object;

    if (state == ZR_NULL || receiver == ZR_NULL || key == ZR_NULL || result == ZR_NULL ||
        receiver->value.object == ZR_NULL ||
        ZR_VALUE_IS_TYPE_INT(key->type)) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object_try_call_hot_cached_known_native_get_by_index_readonly_inline_stack_operands(
            state, object, receiver, key, result);
}

static ZR_FORCE_INLINE TZrBool object_try_set_by_index_readonly_inline_fast_stack_operands(
        SZrState *state,
        SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value) {
    SZrObject *object;

    if (state == ZR_NULL || receiver == ZR_NULL || key == ZR_NULL || value == ZR_NULL ||
        receiver->value.object == ZR_NULL ||
        ZR_VALUE_IS_TYPE_INT(key->type)) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object_try_call_hot_cached_known_native_set_by_index_readonly_inline_stack_operands(
            state, object, receiver, key, value);
}

static ZR_FORCE_INLINE TZrBool object_try_get_cached_known_native_index_contract_callable(
        SZrFunction *function,
        SZrRawObject *cachedCallable,
        FZrNativeFunction cachedNativeFunction,
        SZrRawObject **outCallableObject,
        FZrNativeFunction *outNativeFunction) {
    SZrRawObject *rawCallable;

    if (outCallableObject != ZR_NULL) {
        *outCallableObject = ZR_NULL;
    }
    if (outNativeFunction != ZR_NULL) {
        *outNativeFunction = ZR_NULL;
    }

    if (function == ZR_NULL || outCallableObject == ZR_NULL || outNativeFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    rawCallable = ZR_CAST_RAW_OBJECT_AS_SUPER(function);
    if (rawCallable == cachedCallable && cachedNativeFunction != ZR_NULL) {
        *outCallableObject = cachedCallable;
        *outNativeFunction = cachedNativeFunction;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_get_by_index_readonly_inline_mode(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result,
        TZrBool stackOperandsGuaranteed) {
    FZrObjectKnownNativeReadonlyInlineGetFastCallback fastCallback;
    TZrBool success = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(directDispatch != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (state->debugHookSignal != 0u) {
        return ZR_FALSE;
    }

    fastCallback = directDispatch->readonlyInlineGetFastCallback;
    if (fastCallback == ZR_NULL) {
        return ZR_FALSE;
    }
    if ((directDispatch->reserved1 & ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_HOT_FLAG_READONLY_INLINE_GET_FAST_READY) ==
            0u &&
        !object_cached_readonly_inline_get_fast_shape_matches(directDispatch)) {
        return ZR_FALSE;
    }
    if (!stackOperandsGuaranteed &&
        (!object_value_resides_on_vm_stack(state, receiver) || !object_value_resides_on_vm_stack(state, key))) {
        return ZR_FALSE;
    }
    success = fastCallback(state, receiver, key, result);
    if (!success && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        ZrCore_Value_ResetAsNullNoProfile(result);
        success = ZR_TRUE;
    }

    return state->threadStatus == ZR_THREAD_STATUS_FINE && success;
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_get_by_index_readonly_inline(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    return object_try_call_cached_known_native_get_by_index_readonly_inline_mode(
            state, directDispatch, receiver, key, result, ZR_FALSE);
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_get_by_index_readonly_inline_stack_operands(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    FZrObjectKnownNativeReadonlyInlineGetFastCallback fastCallback;
    TZrBool success = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(directDispatch != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (state->debugHookSignal != 0u) {
        return ZR_FALSE;
    }

    fastCallback = directDispatch->readonlyInlineGetFastCallback;
    if (fastCallback == ZR_NULL) {
        return ZR_FALSE;
    }
    if ((directDispatch->reserved1 & ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_HOT_FLAG_READONLY_INLINE_GET_FAST_READY) ==
            0u &&
        !object_cached_readonly_inline_get_fast_shape_matches(directDispatch)) {
        return ZR_FALSE;
    }
    success = fastCallback(state, receiver, key, result);
    if (!success && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        ZrCore_Value_ResetAsNullNoProfile(result);
        success = ZR_TRUE;
    }

    return state->threadStatus == ZR_THREAD_STATUS_FINE && success;
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_set_by_index_readonly_inline_mode(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value,
        TZrBool stackOperandsGuaranteed) {
    FZrObjectKnownNativeReadonlyInlineSetNoResultFastCallback fastCallback;
    TZrBool success = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(directDispatch != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    if (state->debugHookSignal != 0u) {
        return ZR_FALSE;
    }

    fastCallback = directDispatch->readonlyInlineSetNoResultFastCallback;
    if (fastCallback == ZR_NULL) {
        return ZR_FALSE;
    }
    if ((directDispatch->reserved1 &
         ZR_OBJECT_KNOWN_NATIVE_DIRECT_DISPATCH_HOT_FLAG_READONLY_INLINE_SET_NO_RESULT_FAST_READY) == 0u &&
        !object_cached_readonly_inline_set_fast_shape_matches(directDispatch)) {
        return ZR_FALSE;
    }
    if (!stackOperandsGuaranteed &&
        (!object_value_resides_on_vm_stack(state, receiver) || !object_value_resides_on_vm_stack(state, key) ||
         !object_value_resides_on_vm_stack(state, value))) {
        return ZR_FALSE;
    }
    success = fastCallback(state, receiver, key, value);
    if (!success && state->threadStatus == ZR_THREAD_STATUS_FINE) {
        success = ZR_TRUE;
    }

    return state->threadStatus == ZR_THREAD_STATUS_FINE && success;
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_set_by_index_readonly_inline(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value) {
    return object_try_call_cached_known_native_set_by_index_readonly_inline_mode(
            state, directDispatch, receiver, key, value, ZR_FALSE);
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_set_by_index_readonly_inline_stack_operands(
        SZrState *state,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value) {
    return object_try_call_cached_known_native_set_by_index_readonly_inline_mode(
            state, directDispatch, receiver, key, value, ZR_TRUE);
}

static ZR_FORCE_INLINE TZrBool object_try_cache_known_native_index_contract_callable(
        SZrState *state,
        SZrFunction *function,
        TZrSize expectedArgumentCount,
        SZrRawObject **cachedCallableSlot,
        FZrNativeFunction *cachedNativeFunctionSlot,
        SZrObjectKnownNativeDirectDispatch *cachedDirectDispatchSlot,
        SZrRawObject **outCallableObject,
        FZrNativeFunction *outNativeFunction) {
    SZrRawObject *rawCallable;
    SZrClosureNative *nativeClosure;
    FZrNativeFunction nativeFunction;

    if (outCallableObject != ZR_NULL) {
        *outCallableObject = ZR_NULL;
    }
    if (outNativeFunction != ZR_NULL) {
        *outNativeFunction = ZR_NULL;
    }

    if (state == ZR_NULL || function == ZR_NULL || cachedCallableSlot == ZR_NULL || cachedNativeFunctionSlot == ZR_NULL ||
        cachedDirectDispatchSlot == ZR_NULL || outCallableObject == ZR_NULL || outNativeFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    rawCallable = ZR_CAST_RAW_OBJECT_AS_SUPER(function);
    if (*cachedCallableSlot == rawCallable && *cachedNativeFunctionSlot != ZR_NULL) {
        *outCallableObject = rawCallable;
        *outNativeFunction = *cachedNativeFunctionSlot;
        return ZR_TRUE;
    }

    *cachedCallableSlot = ZR_NULL;
    *cachedNativeFunctionSlot = ZR_NULL;
    memset(cachedDirectDispatchSlot, 0, sizeof(*cachedDirectDispatchSlot));
    if (rawCallable == ZR_NULL ||
        !rawCallable->isNative ||
        rawCallable->type != ZR_RAW_OBJECT_TYPE_CLOSURE ||
        !ZrCore_RawObject_IsPermanent(state, rawCallable)) {
        return ZR_FALSE;
    }

    nativeClosure = ZR_CAST(SZrClosureNative *, rawCallable);
    nativeFunction = nativeClosure != ZR_NULL ? nativeClosure->nativeFunction : ZR_NULL;
    if (nativeFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    *cachedCallableSlot = rawCallable;
    *cachedNativeFunctionSlot = nativeFunction;
    (void)ZrCore_Object_TryResolveKnownNativeDirectDispatch(
            state,
            rawCallable,
            expectedArgumentCount,
            cachedDirectDispatchSlot);
    *outCallableObject = rawCallable;
    *outNativeFunction = nativeFunction;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool object_resolve_known_native_index_contract_callable(
        SZrState *state,
        SZrFunction *function,
        TZrSize expectedArgumentCount,
        SZrRawObject **cachedCallableSlot,
        FZrNativeFunction *cachedNativeFunctionSlot,
        SZrObjectKnownNativeDirectDispatch *cachedDirectDispatchSlot,
        SZrRawObject **outCallableObject,
        FZrNativeFunction *outNativeFunction) {
    if (object_try_get_cached_known_native_index_contract_callable(
                function,
                cachedCallableSlot != ZR_NULL ? *cachedCallableSlot : ZR_NULL,
                cachedNativeFunctionSlot != ZR_NULL ? *cachedNativeFunctionSlot : ZR_NULL,
                outCallableObject,
                outNativeFunction)) {
        return ZR_TRUE;
    }

    return object_try_cache_known_native_index_contract_callable(
            state,
            function,
            expectedArgumentCount,
            cachedCallableSlot,
            cachedNativeFunctionSlot,
            cachedDirectDispatchSlot,
            outCallableObject,
            outNativeFunction);
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_get_by_index_dispatch(
        SZrState *state,
        SZrFunction *function,
        SZrIndexContract *indexContract,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        SZrTypeValue *result) {
    SZrRawObject *nativeCallableObject = ZR_NULL;
    FZrNativeFunction nativeFunction = ZR_NULL;

    if (state == ZR_NULL || function == ZR_NULL || indexContract == ZR_NULL || directDispatch == ZR_NULL ||
        receiver == ZR_NULL || key == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZrCore_Object_CallDirectBindingFastOneArgument(state, directDispatch, receiver, key, result)) {
        return ZR_TRUE;
    }
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    if (!object_try_get_cached_known_native_index_contract_callable(function,
                                                                    indexContract->getByIndexKnownNativeCallable,
                                                                    indexContract->getByIndexKnownNativeFunction,
                                                                    &nativeCallableObject,
                                                                    &nativeFunction)) {
        return ZR_FALSE;
    }

    return ZrCore_Object_CallKnownNativeFastOneArgument(state,
                                                        nativeCallableObject,
                                                        nativeFunction,
                                                        directDispatch,
                                                        receiver,
                                                        key,
                                                        result);
}

static ZR_FORCE_INLINE TZrBool object_try_call_cached_known_native_set_by_index_dispatch(
        SZrState *state,
        SZrFunction *function,
        SZrIndexContract *indexContract,
        const SZrObjectKnownNativeDirectDispatch *directDispatch,
        const SZrTypeValue *receiver,
        const SZrTypeValue *key,
        const SZrTypeValue *value) {
    SZrRawObject *nativeCallableObject = ZR_NULL;
    FZrNativeFunction nativeFunction = ZR_NULL;
    SZrTypeValue ignoredResult;

    if (state == ZR_NULL || function == ZR_NULL || indexContract == ZR_NULL || directDispatch == ZR_NULL ||
        receiver == ZR_NULL || key == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZrCore_Object_CallDirectBindingFastTwoArgumentsNoResult(state, directDispatch, receiver, key, value)) {
        return ZR_TRUE;
    }
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(&ignoredResult);
    if (ZrCore_Object_CallDirectBindingFastTwoArguments(state, directDispatch, receiver, key, value, &ignoredResult)) {
        return ZR_TRUE;
    }
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    if (!object_try_get_cached_known_native_index_contract_callable(function,
                                                                    indexContract->setByIndexKnownNativeCallable,
                                                                    indexContract->setByIndexKnownNativeFunction,
                                                                    &nativeCallableObject,
                                                                    &nativeFunction)) {
        return ZR_FALSE;
    }

    return ZrCore_Object_CallKnownNativeFastTwoArguments(state,
                                                         nativeCallableObject,
                                                         nativeFunction,
                                                         directDispatch,
                                                         receiver,
                                                         key,
                                                         value,
                                                         &ignoredResult);
}

static TZrBool object_get_index_length(SZrState *state,
                                       SZrTypeValue *receiver,
                                       SZrTypeValue *result) {
    SZrObject *object;
    SZrObjectPrototype *prototype;

    if (state == ZR_NULL || receiver == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = object_value_resolve_prototype(state, receiver);
    if (prototype != ZR_NULL && prototype->indexContract.getLengthFunction != ZR_NULL) {
        return ZrCore_Object_CallFunctionWithReceiver(state,
                                                      prototype->indexContract.getLengthFunction,
                                                      receiver,
                                                      ZR_NULL,
                                                      0,
                                                      result);
    }

    if (!object_can_use_direct_index_fallback(object)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsInt(state,
                           result,
                           object->inlineArrayElementByteSize != 0u
                                   ? (TZrInt64)object->inlineArrayLength
                                   : (TZrInt64)ZrCore_Object_SuperArrayLength(object));
    return ZR_TRUE;
}

/* A dynamic member access may arrive as a string index. Resolve the built-in
 * property before falling back to a dictionary entry in the element map. */
static TZrBool object_is_array_length_key(SZrState *state, const SZrObject *object,
                                          SZrObjectPrototype *prototype, const SZrTypeValue *key) {
    const SZrMemberDescriptor *descriptor;
    if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY || key->type != ZR_VALUE_TYPE_STRING ||
        key->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    descriptor = ZrCore_ObjectPrototype_FindMemberDescriptor(
            prototype, ZR_CAST_STRING(state, key->value.object), ZR_TRUE);
    return (TZrBool)(descriptor != ZR_NULL && descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH);
}

static void object_truncate_array(SZrState *state, SZrObject *array, TZrSize length) {
    SZrTypeValue key;
    while (array->nodeMap.elementCount > length) {
        SZrHashKeyValuePair *pair;
        SZrTypeValue removed;
        TZrBool locked = ZrCore_GcDomain_MutationBegin(state);
        ZrCore_Value_InitAsInt(state, &key, (TZrInt64)(array->nodeMap.elementCount - 1u));
        pair = ZrCore_HashSet_Find(state, &array->nodeMap, &key);
        if (pair == ZR_NULL) {
            ZrCore_GcDomain_MutationEnd(state, locked);
            ZrCore_Debug_RunError(state, "Array storage is not contiguous");
        }
        /* HashSet_Remove unlinks the pair without dropping the stored value. */
        removed = pair->value;
        ZrCore_Value_ResetAsNull(&pair->value);
        ZrCore_HashSet_Remove(state, &array->nodeMap, &key);
        object_bump_member_version(array);
        ZrCore_GcDomain_MutationEnd(state, locked);
        ZrCore_Ownership_ReleaseValue(state, &removed);
    }
}

static TZrBool object_set_array_length(SZrState *state, SZrObject *array, const SZrTypeValue *value) {
    TZrSize oldLength = ZrCore_Object_SuperArrayLength(array);
    TZrSize rootDepth = state->temporaryRootLength;
    TZrSize length;
    SZrTypeValue key;
    SZrTypeValue empty;

    if (array->inlineArrayElementByteSize != 0u) {
        ZrCore_Debug_RunError(state, "The length of a fixed-size struct array cannot change");
    }
    if (!ZR_VALUE_IS_TYPE_INT(value->type) || value->value.nativeObject.nativeUInt64 > INT32_MAX) {
        ZrCore_Debug_RunError(state, "Array length must be a non-negative integer within the VM length limit");
    }
    length = (TZrSize)value->value.nativeObject.nativeUInt64;
    if (length == oldLength) {
        return ZR_TRUE;
    }
    if (!ZrCore_Gc_TemporaryRootPush(state, &array->super)) {
        return ZR_FALSE;
    }
    if (!ZrCore_Object_SuperArrayMaterializeGeneric(state, array)) {
        ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
        return ZR_FALSE;
    }
    object_truncate_array(state, array, length);
    ZrCore_Value_ResetAsNull(&empty);
    for (TZrSize index = oldLength; index < length; ++index) {
        ZrCore_Value_InitAsInt(state, &key, (TZrInt64)index);
        if (!ZrCore_Object_TrySetValue(state, array, &key, &empty)) {
            object_truncate_array(state, array, oldLength);
            ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
            return ZR_FALSE;
        }
    }
    array->superArrayStorageGeneration++;
    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
    return ZR_TRUE;
}

SZrObject *ZrCore_Object_New(SZrState *state, SZrObjectPrototype *prototype) {
    SZrRawObject *rawObject = ZrCore_RawObject_New(state, ZR_VALUE_TYPE_OBJECT, sizeof(SZrObject), ZR_FALSE);
    if (rawObject == ZR_NULL) {
        return ZR_NULL;
    }
    SZrObject *object = ZR_CAST_OBJECT(state, rawObject);
    object->prototype = prototype;
    object->internalType = ZR_OBJECT_INTERNAL_TYPE_OBJECT;
    object->memberVersion = 0;
    object->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NONE;
    object->superArrayStorageGeneration = 0;
    object->superArrayRawIntData = ZR_NULL;
    object->superArrayRawIntLength = 0;
    object->superArrayRawIntCapacity = 0;
    object->superArrayRawIntDirty = ZR_FALSE;
    ZrCore_HashSet_Construct(&object->nodeMap);
    object_reset_hot_field_pair_cache(object);
    return object;
}

SZrObject *ZrCore_Object_NewCustomized(struct SZrState *state, TZrSize size, EZrObjectInternalType internalType) {
    // 根据 internalType 选择正确的值类型
    EZrValueType valueType = ZR_VALUE_TYPE_OBJECT;
    if (internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY) {
        valueType = ZR_VALUE_TYPE_ARRAY;
    }
    SZrRawObject *rawObject = ZrCore_RawObject_New(state, valueType, size, ZR_FALSE);
    if (rawObject == ZR_NULL) {
        return ZR_NULL;
    }
    SZrObject *object = ZR_CAST_OBJECT(state, rawObject);
    object->prototype = (internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY && state != ZR_NULL && state->global != ZR_NULL)
                                ? state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_ARRAY]
                                : ZR_NULL;
    object->internalType = internalType;
    object->memberVersion = 0;
    object->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NONE;
    object->superArrayStorageGeneration = 0;
    object->superArrayRawIntData = ZR_NULL;
    object->superArrayRawIntLength = 0;
    object->superArrayRawIntCapacity = 0;
    object->superArrayRawIntDirty = ZR_FALSE;
    ZrCore_HashSet_Construct(&object->nodeMap);
    object_reset_hot_field_pair_cache(object);
    return object;
}

void ZrCore_Object_Init(struct SZrState *state, SZrObject *object) {
    object_trace("object init enter object=%p state=%p global=%p internalType=%d nodeMap{valid=%d buckets=%p capacity=%llu}",
                 (void *)object,
                 (void *)state,
                 state != ZR_NULL ? (void *)state->global : ZR_NULL,
                 object != ZR_NULL ? (int)object->internalType : -1,
                 object != ZR_NULL ? (int)object->nodeMap.isValid : -1,
                 object != ZR_NULL ? (void *)object->nodeMap.buckets : ZR_NULL,
                 object != ZR_NULL ? (unsigned long long)object->nodeMap.capacity : 0ull);
    object_reset_hot_field_pair_cache(object);
    ZrCore_HashSet_Init(state, &object->nodeMap, ZR_OBJECT_TABLE_INITIAL_SIZE_LOG2);
    object_trace("object init exit object=%p nodeMap{valid=%d buckets=%p capacity=%llu threshold=%llu elementCount=%llu}",
                 (void *)object,
                 object != ZR_NULL ? (int)object->nodeMap.isValid : -1,
                 object != ZR_NULL ? (void *)object->nodeMap.buckets : ZR_NULL,
                 object != ZR_NULL ? (unsigned long long)object->nodeMap.capacity : 0ull,
                 object != ZR_NULL ? (unsigned long long)object->nodeMap.resizeThreshold : 0ull,
                 object != ZR_NULL ? (unsigned long long)object->nodeMap.elementCount : 0ull);
}

void ZrCore_Object_InitWithCapacity(struct SZrState *state, SZrObject *object, TZrUInt32 entryCount) {
    ZrCore_Object_Init(state, object);
    /* One entry costs one allocation either way. */
    if (entryCount > 1u && entryCount <= ZR_OBJECT_MAX_RESERVED_ENTRIES && object_node_map_is_ready(object)) {
        ZrCore_HashSet_TryReservePairs(state, &object->nodeMap, entryCount);
    }
}

void ZrCore_Object_InitializeArrayElements(SZrState *state, SZrObject *array, TZrUInt32 length) {
    SZrTypeValue key;
    SZrTypeValue value;

    ZR_ASSERT(array != ZR_NULL && array->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY);
    ZR_ASSERT(array->nodeMap.elementCount == 0u);
    ZrCore_Value_ResetAsNull(&value);
    for (TZrUInt32 i = 0; i < length; ++i) {
        ZrCore_Value_InitAsInt(state, &key, (TZrInt64)i);
        ZrCore_Object_SetValue(state, array, &key, &value);
    }
}

void ZrCore_Object_Deconstruct(SZrState *state, SZrObject *object) {
    SZrGlobalState *global;

    if (state == ZR_NULL || object == ZR_NULL || (global = state->global) == ZR_NULL) {
        return;
    }

    /* Deconstruct is also used outside GC teardown; release the canonical raw
     * array sidecar here so those paths cannot leak it. GC teardown has already
     * cleared the sidecar and remains idempotent. */
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
        object->superArrayRawIntData != ZR_NULL) {
        zr_super_array_raw_int_release(global, object);
    }

    if (object->nodeMap.isValid) {
        ZrCore_HashSet_Deconstruct(state, &object->nodeMap);
    }

    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        SZrObjectModule *module = (SZrObjectModule *)object;

        if (module->proNodeMap.isValid) {
            ZrCore_HashSet_Deconstruct(state, &module->proNodeMap);
        }
        if (module->exportDescriptors != ZR_NULL) {
            ZrCore_Memory_RawFreeWithType(global,
                                          module->exportDescriptors,
                                          sizeof(SZrModuleExportDescriptor) *
                                                  module->exportDescriptorLength,
                                          ZR_MEMORY_NATIVE_TYPE_OBJECT);
            module->exportDescriptors = ZR_NULL;
            module->exportDescriptorLength = 0u;
        }
    }

    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        SZrObjectPrototype *prototype = (SZrObjectPrototype *)object;

        if (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
            SZrStructPrototype *structPrototype = (SZrStructPrototype *)prototype;
            if (structPrototype->keyOffsetMap.isValid) {
                ZrCore_HashSet_Deconstruct(state, &structPrototype->keyOffsetMap);
            }
        }
        if (prototype->interfaceDispatchEntries != ZR_NULL) {
            ZrCore_Memory_RawFree(state->global, prototype->interfaceDispatchEntries,
                    prototype->interfaceDispatchCount * sizeof(SZrInterfaceDispatchEntry));
            prototype->interfaceDispatchEntries = ZR_NULL;
            prototype->interfaceDispatchCount = 0u;
        }
        if (prototype->memberDescriptors != ZR_NULL) {
            ZrCore_Memory_RawFreeWithType(global,
                                          prototype->memberDescriptors,
                                          prototype->memberDescriptorCapacity * sizeof(SZrMemberDescriptor),
                                          ZR_MEMORY_NATIVE_TYPE_OBJECT);
            prototype->memberDescriptors = ZR_NULL;
            prototype->memberDescriptorCount = 0u;
            prototype->memberDescriptorCapacity = 0u;
        }
        if (prototype->managedFields != ZR_NULL) {
            ZrCore_Memory_RawFreeWithType(global,
                                          prototype->managedFields,
                                          prototype->managedFieldCapacity * sizeof(SZrManagedFieldInfo),
                                          ZR_MEMORY_NATIVE_TYPE_OBJECT);
            prototype->managedFields = ZR_NULL;
            prototype->managedFieldCount = 0u;
            prototype->managedFieldCapacity = 0u;
        }
        for (TZrSize metaIndex = 0u; metaIndex < ZR_META_ENUM_MAX; metaIndex++) {
            SZrMeta *meta = prototype->metaTable.metas[metaIndex];

            if (meta != ZR_NULL) {
                global->allocator(global->userAllocationArguments,
                                  meta,
                                  sizeof(*meta),
                                  0u,
                                  ZR_MEMORY_NATIVE_TYPE_GLOBAL);
                prototype->metaTable.metas[metaIndex] = ZR_NULL;
            }
        }
    }
}

SZrObject *ZrCore_Object_CloneStruct(struct SZrState *state, const SZrObject *source) {
    SZrObject *clone = ZR_NULL;
    TZrBool failed = ZR_FALSE;
    TZrBool cloneIgnored = ZR_FALSE;

    if (state == ZR_NULL ||
        source == ZR_NULL ||
        source->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT ||
        source->prototype == ZR_NULL) {
        return ZR_NULL;
    }

    clone = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    if (clone == ZR_NULL) {
        return ZR_NULL;
    }
    clone->prototype = source->prototype;
    ZrCore_Object_Init(state, clone);
    if (!object_node_map_is_ready(clone)) {
        state->threadStatus = ZR_THREAD_STATUS_MEMORY_ERROR;
        return ZR_NULL;
    }
    clone->memberVersion = source->memberVersion;

    if (state->global != ZR_NULL) {
        if (!ZrCore_GarbageCollector_IgnoreObjectIfNeededFast(state->global,
                                                              state,
                                                              ZR_CAST_RAW_OBJECT_AS_SUPER(clone),
                                                              &cloneIgnored)) {
            return ZR_NULL;
        }
    }

    if (object_node_map_is_ready(source)) {
        for (TZrSize bucketIndex = 0; bucketIndex < source->nodeMap.capacity; bucketIndex++) {
            for (SZrHashKeyValuePair *pair = source->nodeMap.buckets[bucketIndex]; pair != ZR_NULL; pair = pair->next) {
                if (!ZrCore_Object_TrySetValue(state, clone, &pair->key, &pair->value)) {
                    failed = ZR_TRUE;
                    goto cleanup;
                }
            }
        }
    }

cleanup:
    if (cloneIgnored && state->global != ZR_NULL && clone != ZR_NULL) {
        ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(clone));
    }
    return failed ? ZR_NULL : clone;
}

TZrBool ZrCore_Object_CompareWithAddress(struct SZrState *state, SZrObject *object1, SZrObject *object2) {
    ZR_UNUSED_PARAMETER(state);
    return object1 == object2;
}

/* Representation/cache details stay here; object_write.c owns the transaction. */
TZrBool ZrCore_Object_PrepareGenericStorageWrite(
        SZrState *state, SZrObject *object, const SZrTypeValue *key, TZrBool *skipWriteBarrier) {
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
        object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_NONE) {
        object->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
        object->superArrayStorageGeneration++;
    }
    *skipWriteBarrier = (TZrBool)(*skipWriteBarrier && object_can_skip_new_owner_write_barrier_for_object(object));
    return (TZrBool)(!object_key_hits_active_raw_index(object, key) ||
                     object_disable_raw_int_storage_for_generic_array_write(state, object));
}

/* The key is an interned string or a 64-bit integer. */
static ZR_FORCE_INLINE TZrBool object_try_add_plain_entry(
        SZrState *state, SZrObject *object, const SZrTypeValue *key, const SZrTypeValue *value, TZrBool isStringKey) {
    SZrGlobalState *global;
    const SZrProfileRuntime *profile;
    SZrHashSet *map;
    SZrHashKeyValuePair **bucket;
    SZrHashKeyValuePair *pair;
    TZrUInt64 hash;
    TZrBool isReserved;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL ||
        value == ZR_NULL || !object_node_map_is_ready(object) ||
        key->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE || value->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    /* Copying a struct object can clone it. */
    if (value->isGarbageCollectable &&
        (value->value.object == ZR_NULL ||
         (value->type == ZR_VALUE_TYPE_OBJECT &&
          ZR_CAST(const SZrObject *, value->value.object)->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT))) {
        return ZR_FALSE;
    }
    global = state->global;
    profile = global->profileRuntime;
    if ((profile != ZR_NULL && (profile->recordHelpers || profile->recordSlowPaths)) ||
        /* Looking up the interned name could allocate it. */
        (isStringKey &&
         (strcmp(ZrCore_String_GetNativeStringShort(ZR_CAST(const SZrString *, key->value.object)),
                 ZR_OBJECT_HIDDEN_ITEMS_FIELD) == 0 ||
          !ZrCore_GcDomain_ValidateValueWrite(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), key))) ||
        !ZrCore_GcDomain_ValidateValueWrite(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value) ||
        !ZrCore_GcDomain_TryExclusiveMutation(state->gcDomain)) {
        return ZR_FALSE;
    }

    map = &object->nodeMap;
    hash = isStringKey ? key->value.object->hash : key->value.nativeObject.nativeUInt64;
    /* A concurrent marker may be walking this table. */
    if (global->garbageCollector->concurrentMajorActive ||
        (isStringKey &&
         !garbage_collector_barrier_has_no_effect(global, ZR_CAST_RAW_OBJECT_AS_SUPER(object), key->value.object)) ||
        (value->isGarbageCollectable &&
         !garbage_collector_barrier_has_no_effect(global, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value->value.object))) {
        goto declined;
    }
    for (pair = map->buckets[ZR_HASH_MOD(hash, map->capacity)]; pair != ZR_NULL; pair = pair->next) {
        if (pair->key.type == key->type &&
            (isStringKey ? pair->key.value.object->hash : pair->key.value.nativeObject.nativeUInt64) == hash) {
            goto declined;
        }
    }
    if (map->elementCount + 1u > map->resizeThreshold &&
        !ZrCore_HashSet_Rehash(state, map, map->capacity * ZR_HASH_SET_CAPACITY_GROWTH_FACTOR)) {
        goto declined;
    }
    /* Arrays manage their own reserved pairs. */
    isReserved = (TZrBool)(isStringKey && object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
                           map->pairPoolUsed < map->pairPoolCapacity);
    pair = isReserved ? ZrCore_HashSet_TakeReservedPairAssumeAvailable(map)
                      : ZR_CAST(SZrHashKeyValuePair *,
                                ZrCore_Memory_RawMallocWithType(
                                        global, sizeof(*pair), ZR_MEMORY_NATIVE_TYPE_HASH_PAIR));
    if (pair == ZR_NULL) {
        goto declined;
    }

    pair->key = *key;
    pair->value = *value;
    bucket = &map->buckets[ZR_HASH_MOD(hash, map->capacity)];
    pair->next = *bucket;
    *bucket = pair;
    map->elementCount++;
    if (isStringKey) {
        object_cache_string_lookup_pair_mru(object, pair);
    } else if (object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_NONE) {
        object->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL;
        object->superArrayStorageGeneration++;
    }
    object_bump_member_version(object);
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    if (!isReserved) {
        ZrCore_GarbageCollector_AddDebtSpace(global, (TZrMemoryOffset)sizeof(*pair));
    }
    state->threadStatus = ZR_THREAD_STATUS_FINE;
    return ZR_TRUE;

declined:
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    return ZR_FALSE;
}

TZrBool ZrCore_Object_TryAddPlainStringEntry(
        SZrState *state, SZrObject *object, const SZrTypeValue *key, const SZrTypeValue *value) {
    if (object == ZR_NULL || object_try_get_direct_storage_key_unchecked(key) == ZR_NULL) {
        return ZR_FALSE;
    }
    /* The first write to an array also settles its storage mode. */
    if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_OBJECT &&
        object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT &&
        (object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
         object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_NONE)) {
        return ZR_FALSE;
    }
    return object_try_add_plain_entry(state, object, key, value, ZR_TRUE);
}

TZrBool ZrCore_Object_TryAddPlainIndexEntry(
        SZrState *state, SZrObject *object, const SZrTypeValue *key, const SZrTypeValue *value) {
    if (object == ZR_NULL || key == ZR_NULL || key->type != ZR_VALUE_TYPE_INT64 ||
        object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY ||
        object->superArrayStorageMode == ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL) {
        return ZR_FALSE;
    }
    return object_try_add_plain_entry(state, object, key, value, ZR_FALSE);
}

void ZrCore_Object_CommitStoragePair(
        SZrState *state, SZrObject *object, const SZrTypeValue *key,
        const SZrTypeValue *value, SZrHashKeyValuePair *pair,
        TZrBool newPair, TZrBool skipWriteBarrier) {
    if (!newPair) {
        if (skipWriteBarrier) ZrCore_Object_SetExistingPairValueNoWriteBarrierUnchecked(state, object, pair, value);
        else ZrCore_Object_SetExistingPairValueUnchecked(state, object, pair, value);
    } else {
        /* The write transaction has already copied and rooted this value.
         * Transfer it without a second struct clone or retained reference. */
        pair->value = *value;
        if (!skipWriteBarrier) {
            ZrCore_Gc_WriteBarrier(state, &object->super, &pair->key);
            ZrCore_Gc_WriteBarrier(state, &object->super, &pair->value);
        }
        object_refresh_cached_string_lookup_pair(object, key, pair);
        object_refresh_hidden_items_object_cache(state, object, key, pair);
    }
    object_bump_member_version(object);
}

static void object_set_existing_pair_value_after_fast_miss_unchecked_core(SZrState *state,
                                                                          SZrObject *object,
                                                                          SZrHashKeyValuePair *pair,
                                                                          const SZrTypeValue *value,
                                                                          TZrBool skipWriteBarrier);

void ZrCore_Object_SetExistingPairValueUnchecked(SZrState *state,
                                                 SZrObject *object,
                                                 SZrHashKeyValuePair *pair,
                                                 const SZrTypeValue *value) {
    if (state == ZR_NULL || object == ZR_NULL || pair == ZR_NULL || value == ZR_NULL) {
        return;
    }

    if (!ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return;
    }

    if (object_key_hits_active_raw_index(object, &pair->key) &&
        !object_disable_raw_int_storage_for_generic_array_write(state, object)) {
        return;
    }

    if (object_try_set_existing_pair_plain_value_fast_unchecked(state, object, pair, value)) {
        object_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
        return;
    }

    object_set_existing_pair_value_after_fast_miss_unchecked_core(state, object, pair, value, ZR_FALSE);
}

void ZrCore_Object_SetExistingPairValueNoWriteBarrierUnchecked(SZrState *state,
                                                               SZrObject *object,
                                                               SZrHashKeyValuePair *pair,
                                                               const SZrTypeValue *value) {
    if (state == ZR_NULL || object == ZR_NULL || pair == ZR_NULL || value == ZR_NULL) {
        return;
    }

    if (!ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return;
    }

    if (object_key_hits_active_raw_index(object, &pair->key) &&
        !object_disable_raw_int_storage_for_generic_array_write(state, object)) {
        return;
    }

    object_set_existing_pair_value_after_fast_miss_unchecked_core(state, object, pair, value, ZR_TRUE);
}

static void object_set_existing_pair_value_after_fast_miss_unchecked_core(SZrState *state,
                                                                          SZrObject *object,
                                                                          SZrHashKeyValuePair *pair,
                                                                          const SZrTypeValue *value,
                                                                          TZrBool skipWriteBarrier) {
    TZrBool shouldRefreshHiddenItemsCache;
    TZrBool mutationLocked;

    if (state == ZR_NULL || object == ZR_NULL || pair == ZR_NULL || value == ZR_NULL) {
        return;
    }

    mutationLocked = ZrCore_GcDomain_MutationBegin(state);
    shouldRefreshHiddenItemsCache =
            object->cachedHiddenItemsPair == pair || object->cachedHiddenItemsObject != ZR_NULL;

    if (pair->value.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
        pair->value.ownershipControl == ZR_NULL &&
        pair->value.ownershipWeakRef == ZR_NULL &&
        value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
        value->ownershipControl == ZR_NULL &&
        value->ownershipWeakRef == ZR_NULL) {
        object_record_helper(state, ZR_PROFILE_HELPER_VALUE_COPY);
        if (&pair->value != value) {
            pair->value = *value;
        }
    } else {
        ZrCore_Value_Copy(state, &pair->value, value);
    }

    if (!skipWriteBarrier && ZrCore_Value_IsGarbageCollectable(&pair->value)) {
        ZrCore_Gc_WriteBarrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);
    }
    if (object->cachedStringLookupPair != pair) {
        object_refresh_cached_string_lookup_pair(object, &pair->key, pair);
    }
    if (shouldRefreshHiddenItemsCache) {
        object_refresh_hidden_items_object_cache(state, object, &pair->key, pair);
    }
    ZrCore_GcDomain_MutationEnd(state, mutationLocked);
}

void ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(SZrState *state,
                                                              SZrObject *object,
                                                              SZrHashKeyValuePair *pair,
                                                              const SZrTypeValue *value) {
    if (state == ZR_NULL || object == ZR_NULL || value == ZR_NULL ||
        !ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return;
    }

    object_set_existing_pair_value_after_fast_miss_unchecked_core(state, object, pair, value, ZR_FALSE);
}

#if defined(ZR_DEBUG)
static TZrBool object_trace_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        const TZrChar *flag = getenv("ZR_VM_TRACE_CORE_BOOTSTRAP");
        enabled = (flag != ZR_NULL && flag[0] != '\0') ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static void object_trace(const TZrChar *format, ...) {
    va_list arguments;

    if (!object_trace_enabled() || format == ZR_NULL) {
        return;
    }

    va_start(arguments, format);
    fprintf(stderr, "[zr-object] ");
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(arguments);
}
#endif

const SZrTypeValue *ZrCore_Object_GetValue(struct SZrState *state, SZrObject *object, const SZrTypeValue *key) {
    const SZrTypeValue *resolvedValue;
    SZrObjectPrototype *prototype;

    ZR_ASSERT(object != ZR_NULL);
    if (key == ZR_NULL) {
        ZrCore_Log_Error(state, "attempt to get value with null key");
        return ZR_NULL;
    }
    if (state == ZR_NULL) {
        return ZR_NULL;
    }

    if (object_key_hits_active_raw_index(object, key) &&
        !zr_super_array_raw_int_materialize_dirty(state, object)) {
        return ZR_NULL;
    }

    if (object_node_map_is_ready(object)) {
        resolvedValue = object_get_own_value_unchecked(state, object, key);
        if (resolvedValue != ZR_NULL) {
            return resolvedValue;
        }
    }

    prototype = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                        ? ((SZrObjectPrototype *)object)->superPrototype
                        : object->prototype;

    return object_get_prototype_value_unchecked(state, prototype, key, ZR_TRUE);
}

// 创建基础 ObjectPrototype
SZrObjectPrototype *ZrCore_ObjectPrototype_New(SZrState *state, SZrString *name, EZrObjectPrototypeType type) {
    if (state == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }
    
    // 创建 ObjectPrototype 对象
    SZrObject *objectBase = ZrCore_Object_NewCustomized(state, sizeof(SZrObjectPrototype), ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    if (objectBase == ZR_NULL) {
        return ZR_NULL;
    }
    
    SZrObjectPrototype *prototype = (SZrObjectPrototype *)objectBase;
    
    // 初始化哈希集
    ZrCore_HashSet_Init(state, &prototype->super.nodeMap, ZR_OBJECT_TABLE_INITIAL_SIZE_LOG2);
    
    // 初始化 ObjectPrototype 特定字段
    prototype->name = name;
    prototype->type = type;
    prototype->superPrototype = ZR_NULL;
    prototype->shapeId = object_prototype_next_shape_id();
    prototype->shapeGeneration = 1u;
    prototype->layoutGeneration = 1u;
    prototype->memberDescriptors = ZR_NULL;
    prototype->memberDescriptorCount = 0;
    prototype->memberDescriptorCapacity = 0;
    prototype->interfaceDispatchEntries = ZR_NULL;
    prototype->interfaceDispatchCount = 0u;
    memset(&prototype->indexContract, 0, sizeof(prototype->indexContract));
    memset(&prototype->iterableContract, 0, sizeof(prototype->iterableContract));
    memset(&prototype->iteratorContract, 0, sizeof(prototype->iteratorContract));
    prototype->protocolMask = 0;
    prototype->dynamicMemberCapable = ZR_FALSE;
    prototype->reserved0 = 0;
    prototype->reserved1 = 0;
    prototype->modifierFlags = 0;
    prototype->nextVirtualSlotIndex = 0;
    prototype->nextPropertyIdentity = 0;
    prototype->layoutByteSize = 0;
    prototype->layoutByteAlign = 0;
    prototype->managedFields = ZR_NULL;
    prototype->managedFieldCount = 0;
    prototype->managedFieldCapacity = 0;
    
    // 初始化 metaTable
    ZrCore_MetaTable_Construct(&prototype->metaTable);
    
    // 标记为永久对象（避免被 GC 回收）
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    
    return prototype;
}

// 创建 StructPrototype
SZrStructPrototype *ZrCore_StructPrototype_New(SZrState *state, SZrString *name) {
    if (state == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }
    
    // 创建 StructPrototype 对象
    SZrObject *objectBase = ZrCore_Object_NewCustomized(state, sizeof(SZrStructPrototype), ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    if (objectBase == ZR_NULL) {
        return ZR_NULL;
    }
    
    SZrStructPrototype *prototype = (SZrStructPrototype *)objectBase;
    
    // 初始化哈希集
    ZrCore_HashSet_Init(state, &prototype->super.super.nodeMap, ZR_OBJECT_TABLE_INITIAL_SIZE_LOG2);
    
    // 初始化 ObjectPrototype 特定字段
    prototype->super.name = name;
    prototype->super.type = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT;
    prototype->super.superPrototype = ZR_NULL;
    prototype->super.shapeId = object_prototype_next_shape_id();
    prototype->super.shapeGeneration = 1u;
    prototype->super.layoutGeneration = 1u;
    prototype->super.memberDescriptors = ZR_NULL;
    prototype->super.memberDescriptorCount = 0;
    prototype->super.memberDescriptorCapacity = 0;
    prototype->super.interfaceDispatchEntries = ZR_NULL;
    prototype->super.interfaceDispatchCount = 0u;
    memset(&prototype->super.indexContract, 0, sizeof(prototype->super.indexContract));
    memset(&prototype->super.iterableContract, 0, sizeof(prototype->super.iterableContract));
    memset(&prototype->super.iteratorContract, 0, sizeof(prototype->super.iteratorContract));
    prototype->super.protocolMask = 0;
    prototype->super.dynamicMemberCapable = ZR_FALSE;
    prototype->super.reserved0 = 0;
    prototype->super.reserved1 = 0;
    prototype->super.modifierFlags = 0;
    prototype->super.nextVirtualSlotIndex = 0;
    prototype->super.nextPropertyIdentity = 0;
    prototype->super.layoutByteSize = 0;
    prototype->super.layoutByteAlign = 0;
    prototype->super.managedFields = ZR_NULL;
    prototype->super.managedFieldCount = 0;
    prototype->super.managedFieldCapacity = 0;
    
    // 初始化 metaTable
    ZrCore_MetaTable_Construct(&prototype->super.metaTable);
    
    // 初始化 keyOffsetMap
    ZrCore_HashSet_Construct(&prototype->keyOffsetMap);
    ZrCore_HashSet_Init(state, &prototype->keyOffsetMap, ZR_OBJECT_TABLE_INITIAL_SIZE_LOG2);
    
    // 标记为永久对象（避免被 GC 回收）
    ZrCore_RawObject_MarkAsPermanent(state, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype));
    
    return prototype;
}

/* Prototype tables use the owner's allocator and collector, so the caller and every stored
 * reference must share the prototype's GC domain. */
static TZrBool prototype_can_store(const SZrState *state, SZrObjectPrototype *prototype, const void *reference) {
    return ZrCore_GcDomain_ValidateWrite(
            state, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype), (const SZrRawObject *)reference);
}

// 设置继承关系
void ZrCore_ObjectPrototype_SetSuper(SZrState *state, SZrObjectPrototype *prototype, SZrObjectPrototype *superPrototype) {
    if (prototype == ZR_NULL || !prototype_can_store(state, prototype, superPrototype)) {
        return;
    }
    prototype->superPrototype = superPrototype;
    ZrCore_ObjectPrototype_MarkMutation(prototype);
}

// 初始化元表
void ZrCore_ObjectPrototype_InitMetaTable(SZrState *state, SZrObjectPrototype *prototype) {
    if (prototype == ZR_NULL || !prototype_can_store(state, prototype, ZR_NULL)) {
        return;
    }
    ZrCore_MetaTable_Construct(&prototype->metaTable);
    ZrCore_ObjectPrototype_MarkMutation(prototype);
}

// 向 StructPrototype 添加字段
void ZrCore_StructPrototype_AddField(SZrState *state, SZrStructPrototype *prototype, SZrString *fieldName, TZrSize offset) {
    if (state == ZR_NULL || prototype == ZR_NULL || fieldName == ZR_NULL ||
        !prototype_can_store(state, &prototype->super, fieldName)) {
        return;
    }
    
    // 创建键值（字段名）
    SZrTypeValue key;
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(fieldName));
    key.type = ZR_VALUE_TYPE_STRING;
    
    // 创建值（偏移量）
    SZrTypeValue value;
    ZrCore_Value_InitAsUInt(state, &value, (TZrUInt64)offset);
    
    // 添加到 keyOffsetMap
    SZrHashKeyValuePair *pair = ZrCore_HashSet_Find(state, &prototype->keyOffsetMap, &key);
    if (pair == ZR_NULL) {
        pair = ZrCore_HashSet_Add(state, &prototype->keyOffsetMap, &key);
        if (pair == ZR_NULL) {
            return;
        }
    }
    ZrCore_Value_Copy(state, &pair->value, &value);
    ZrCore_ObjectPrototype_MarkMutation(&prototype->super);
}

// 向 Prototype 添加元函数
void ZrCore_ObjectPrototype_AddMeta(SZrState *state, SZrObjectPrototype *prototype, EZrMetaType metaType, SZrFunction *function) {
    if (state == ZR_NULL || prototype == ZR_NULL || function == ZR_NULL ||
        !prototype_can_store(state, prototype, function)) {
        return;
    }
    
    if (metaType >= ZR_META_ENUM_MAX) {
        return;
    }
    
    // 创建 Meta 对象
    SZrGlobalState *global = state->global;
    SZrMeta *meta = (SZrMeta *)ZrCore_Memory_RawMallocWithType(global, sizeof(SZrMeta), ZR_MEMORY_NATIVE_TYPE_GLOBAL);
    if (meta == ZR_NULL) {
        return;
    }
    
    meta->metaType = metaType;
    meta->function = function;
    
    // 添加到 metaTable
    prototype->metaTable.metas[metaType] = meta;
    ZrCore_ObjectPrototype_MarkMutation(prototype);
}

void ZrCore_ObjectPrototype_AddManagedField(SZrState *state,
                                      SZrObjectPrototype *prototype,
                                      SZrString *fieldName,
                                      TZrUInt32 fieldOffset,
                                      TZrUInt32 fieldSize,
                                      TZrUInt32 ownershipQualifier,
                                      TZrBool callsClose,
                                      TZrBool callsDestructor,
                                      TZrUInt32 declarationOrder) {
    SZrManagedFieldInfo *fieldInfo;

    if (state == ZR_NULL || prototype == ZR_NULL || fieldName == ZR_NULL ||
        !prototype_can_store(state, prototype, fieldName)) {
        return;
    }

    if (!ensure_managed_field_capacity(state, prototype, prototype->managedFieldCount + 1)) {
        return;
    }

    fieldInfo = &prototype->managedFields[prototype->managedFieldCount++];
    fieldInfo->name = fieldName;
    fieldInfo->fieldOffset = fieldOffset;
    fieldInfo->fieldSize = fieldSize;
    fieldInfo->ownershipQualifier = ownershipQualifier;
    fieldInfo->callsClose = callsClose;
    fieldInfo->callsDestructor = callsDestructor;
    fieldInfo->declarationOrder = declarationOrder;
    ZrCore_ObjectPrototype_MarkMutation(prototype);
}

static void object_drop_managed_fields_for_prototype(SZrState *state,
                                                      SZrObject *object,
                                                      SZrObjectPrototype *prototype) {
    TZrUInt32 index;

    if (state == ZR_NULL || object == ZR_NULL || prototype == ZR_NULL) {
        return;
    }

    index = prototype->managedFieldCount;
    while (index > 0U) {
        const SZrManagedFieldInfo *fieldInfo = &prototype->managedFields[--index];
        SZrTypeValue key;
        SZrHashKeyValuePair *pair;

        if (fieldInfo->name == ZR_NULL || fieldInfo->ownershipQualifier == 0U) {
            continue;
        }
        object_make_string_key_unchecked(state, fieldInfo->name, &key);
        pair = ZrCore_HashSet_Find(state, &object->nodeMap, &key);
        if (pair == ZR_NULL || ZR_VALUE_IS_TYPE_NULL(pair->value.type)) {
            continue;
        }
        ZrCore_Ownership_ReleaseValue(state, &pair->value);
    }

    object_drop_managed_fields_for_prototype(state, object, prototype->superPrototype);
}

void ZrCore_Object_DropManagedFields(SZrState *state, SZrObject *object) {
    if (state == ZR_NULL || object == ZR_NULL) {
        return;
    }
    object_drop_managed_fields_for_prototype(state, object, object->prototype);
}

const SZrMemberDescriptor *ZrCore_ObjectPrototype_FindMemberDescriptor(SZrObjectPrototype *prototype,
                                                                       SZrString *memberName,
                                                                       TZrBool includeInherited) {
    while (prototype != ZR_NULL) {
        for (TZrUInt32 index = 0; index < prototype->memberDescriptorCount; index++) {
            SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[index];
            if (descriptor->name != ZR_NULL && memberName != ZR_NULL &&
                ZrCore_String_Equal(descriptor->name, memberName)) {
                return descriptor;
            }
        }

        if (!includeInherited) {
            break;
        }
        prototype = prototype->superPrototype;
    }

    return ZR_NULL;
}

TZrBool ZrCore_ObjectPrototype_DescriptorNameMatches(const SZrObjectPrototype *prototype,
                                                 TZrUInt32 descriptorIndex,
                                                 SZrString *memberName) {
    SZrString *name;

    if (prototype == ZR_NULL || prototype->memberDescriptors == ZR_NULL || memberName == ZR_NULL ||
        descriptorIndex >= prototype->memberDescriptorCount) {
        return ZR_FALSE;
    }
    name = prototype->memberDescriptors[descriptorIndex].name;
    return (TZrBool)(name == ZR_NULL || name == memberName || ZrCore_String_Equal(name, memberName));
}

TZrBool ZrCore_ObjectPrototype_AddMemberDescriptor(struct SZrState *state,
                                                   SZrObjectPrototype *prototype,
                                                   const SZrMemberDescriptor *descriptor) {
    SZrMemberDescriptor *newEntries;
    TZrUInt32 newCapacity;
    TZrSize bytes;

    if (state == ZR_NULL || prototype == ZR_NULL || descriptor == ZR_NULL ||
        !prototype_can_store(state, prototype, descriptor->name) ||
        !prototype_can_store(state, prototype, descriptor->getterFunction) ||
        !prototype_can_store(state, prototype, descriptor->setterFunction) ||
        !prototype_can_store(state, prototype, descriptor->initializerFunction) ||
        !prototype_can_store(state, prototype, descriptor->methodFunction) ||
        !prototype_can_store(state, prototype, descriptor->ownerTypeName) ||
        !prototype_can_store(state, prototype, descriptor->baseDefinitionOwnerTypeName) ||
        !prototype_can_store(state, prototype, descriptor->baseDefinitionName)) {
        return ZR_FALSE;
    }

    if (prototype->memberDescriptorCount >= prototype->memberDescriptorCapacity) {
        newCapacity = prototype->memberDescriptorCapacity > 0
                              ? prototype->memberDescriptorCapacity * ZR_RUNTIME_OBJECT_PROTOTYPE_GROWTH_FACTOR
                              : ZR_RUNTIME_OBJECT_PROTOTYPE_INITIAL_CAPACITY;
        bytes = sizeof(SZrMemberDescriptor) * newCapacity;
        newEntries = (SZrMemberDescriptor *)ZrCore_Memory_RawMallocWithType(state->global,
                                                                             bytes,
                                                                             ZR_MEMORY_NATIVE_TYPE_OBJECT);
        if (newEntries == ZR_NULL) {
            return ZR_FALSE;
        }

        memset(newEntries, 0, bytes);
        if (prototype->memberDescriptors != ZR_NULL && prototype->memberDescriptorCount > 0) {
            memcpy(newEntries,
                   prototype->memberDescriptors,
                   sizeof(SZrMemberDescriptor) * prototype->memberDescriptorCount);
            ZrCore_Memory_RawFreeWithType(state->global,
                                          prototype->memberDescriptors,
                                          sizeof(SZrMemberDescriptor) * prototype->memberDescriptorCapacity,
                                          ZR_MEMORY_NATIVE_TYPE_OBJECT);
        }

        prototype->memberDescriptors = newEntries;
        prototype->memberDescriptorCapacity = newCapacity;
    }

    prototype->memberDescriptors[prototype->memberDescriptorCount++] = *descriptor;
    if (descriptor->methodFunction != ZR_NULL) {
        ZrCore_RawObject_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(prototype),
                                ZR_CAST_RAW_OBJECT_AS_SUPER(descriptor->methodFunction));
    }
    ZrCore_ObjectPrototype_MarkMutation(prototype);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_GetMemberWithKeyUnchecked(struct SZrState *state,
                                                SZrTypeValue *receiver,
                                                struct SZrString *memberName,
                                                const SZrTypeValue *memberKey,
                                                SZrTypeValue *result) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    const SZrTypeValue *resolvedValue;
    const SZrMemberDescriptor *descriptor;
    TZrBool isPrototypeReceiver;

    object_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);
    ZR_ASSERT(memberKey != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT ||
              receiver->type == ZR_VALUE_TYPE_ARRAY ||
              receiver->type == ZR_VALUE_TYPE_STRING);
    ZR_ASSERT(memberKey->type == ZR_VALUE_TYPE_STRING);

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;

    resolvedValue =
            object != ZR_NULL ? object_get_own_value_unchecked(state, object, memberKey) : ZR_NULL;
    if (resolvedValue != ZR_NULL) {
        if (object != ZR_NULL && object_module_guard_pending_export(state, object, memberName)) {
            ZrCore_Value_ResetAsNull(result);
            return state->threadStatus != ZR_THREAD_STATUS_FINE ? ZR_TRUE : ZR_FALSE;
        }
        object_copy_value_profiled(state, result, resolvedValue);
        return ZR_TRUE;
    }

    if (object != ZR_NULL) {
        (void)object_module_guard_pending_export(state, object, memberName);
    }

    prototype = (object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE)
                         ? (SZrObjectPrototype *)object
                         : object_value_resolve_prototype_unchecked(state, receiver);
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE)
                         : ZR_NULL;
    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);

    if (descriptor != ZR_NULL) {
        if (descriptor->isStatic && !isPrototypeReceiver) {
            return ZR_FALSE;
        }

        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            descriptor->getterFunction != ZR_NULL) {
            return ZrCore_Object_CallFunctionWithReceiver(state,
                                                          descriptor->getterFunction,
                                                          descriptor->isStatic ? ZR_NULL : receiver,
                                                          ZR_NULL,
                                                          0,
                                                          result);
        }

        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH) {
            return object_get_index_length(state, receiver, result);
        }
    }

    resolvedValue =
            prototype != ZR_NULL
                    ? object_get_prototype_value_unchecked(state, prototype, memberKey, ZR_TRUE)
                    : ZR_NULL;
    if (resolvedValue != ZR_NULL) {
        if (descriptor == ZR_NULL || !descriptor->isStatic || isPrototypeReceiver) {
            object_copy_value_profiled(state, result, resolvedValue);
            return ZR_TRUE;
        }
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(result);
    return ZR_FALSE;
}

TZrBool ZrCore_Object_TryGetMemberWithKeyFastUnchecked(struct SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       struct SZrString *memberName,
                                                       const SZrTypeValue *memberKey,
                                                       SZrTypeValue *result,
                                                       TZrBool *outHandled) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    const SZrTypeValue *resolvedValue;
    const SZrMemberDescriptor *descriptor;
    TZrBool isPrototypeReceiver;
    const SZrTypeValue *effectiveMemberKey = memberKey;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(outHandled != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    ZR_ASSERT(receiver->value.object != ZR_NULL);
    ZR_ASSERT(memberKey == ZR_NULL || memberKey->type == ZR_VALUE_TYPE_STRING);

    *outHandled = ZR_FALSE;
    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        return ZR_FALSE;
    }

    if (effectiveMemberKey == ZR_NULL) {
        resolvedValue = object_get_own_string_value_by_name_cached_unchecked(state, object, memberName);
    } else {
        resolvedValue = object_get_own_value_unchecked(state, object, effectiveMemberKey);
    }
    if (resolvedValue != ZR_NULL) {
        object_copy_value_profiled(state, result, resolvedValue);
        *outHandled = ZR_TRUE;
        return ZR_TRUE;
    }

    prototype = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                         ? (SZrObjectPrototype *)object
                         : object_value_resolve_prototype_unchecked(state, receiver);
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE)
                         : ZR_NULL;
    isPrototypeReceiver = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE ? ZR_TRUE : ZR_FALSE;

    if (descriptor != ZR_NULL) {
        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            (descriptor->getterFunction != ZR_NULL ||
             descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH)) {
            return ZR_FALSE;
        }

        if (descriptor->isStatic && !isPrototypeReceiver) {
            *outHandled = ZR_TRUE;
            return ZR_FALSE;
        }
    }

    if (prototype != ZR_NULL) {
        resolvedValue = effectiveMemberKey != ZR_NULL
                                ? object_get_prototype_value_unchecked(state, prototype, effectiveMemberKey, ZR_TRUE)
                                : object_get_prototype_string_value_by_name_cached_unchecked(
                                          state, prototype, memberName, ZR_TRUE);
    } else {
        resolvedValue = ZR_NULL;
    }
    if (resolvedValue != ZR_NULL) {
        if (descriptor == ZR_NULL || !descriptor->isStatic || isPrototypeReceiver) {
            object_copy_value_profiled(state, result, resolvedValue);
            *outHandled = ZR_TRUE;
            return ZR_TRUE;
        }
        *outHandled = ZR_TRUE;
        return ZR_FALSE;
    }

    *outHandled = ZR_TRUE;
    return ZR_FALSE;
}

static TZrBool object_set_member_with_key_unchecked_core(struct SZrState *state,
                                                         SZrTypeValue *receiver,
                                                         struct SZrString *memberName,
                                                         const SZrTypeValue *memberKey,
                                                         const SZrTypeValue *value,
                                                         TZrBool stackOperandsGuaranteed,
                                                         TZrBool skipWriteBarrier);

TZrBool ZrCore_Object_SetMember(struct SZrState *state,
                                SZrTypeValue *receiver,
                                struct SZrString *memberName,
                                const SZrTypeValue *value) {
    SZrTypeValue key;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object_make_string_key_unchecked(state, memberName, &key);
    return ZrCore_Object_SetMemberWithKeyUnchecked(state, receiver, memberName, &key, value);
}

TZrBool ZrCore_Object_InitializeMember(struct SZrState *state,
                                       SZrTypeValue *receiver,
                                       struct SZrString *memberName,
                                       const SZrTypeValue *value) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;
    SZrTypeValue key;
    TZrBool isType;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }
    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    isType = (TZrBool)(object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    object_make_string_key_unchecked(state, memberName, &key);
    if (!ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &key) ||
        !ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return ZR_FALSE;
    }

    prototype = isType ? (SZrObjectPrototype *)object : object_value_resolve_prototype(state, receiver);
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(
                                   prototype, memberName, (TZrBool)!isType)
                         : ZR_NULL;
    if (descriptor == ZR_NULL || descriptor->isStatic != isType || descriptor->isWritable ||
        (descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_FIELD &&
         (!isType || descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER))) {
        return ZR_FALSE;
    }
    /* An object is constructed once, but a file can run again and then declares its static fields again. */
    if (!isType && object_get_own_pair_unchecked(state, object, &key) != ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_Object_TrySetValueWithStorageOptions(
            state, object, &key, value, ZR_FALSE, ZR_FALSE, ZR_FALSE, ZR_FALSE);
}

TZrBool ZrCore_Object_InvokePropertyInitializer(
        struct SZrState *state,
        SZrTypeValue *receiver,
        struct SZrString *memberName,
        const SZrTypeValue *value) {
    SZrObject *object;
    SZrObjectPrototype *prototype;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || value == ZR_NULL ||
        (receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        return ZR_FALSE;
    }
    prototype = object_value_resolve_prototype(state, receiver);
    while (prototype != ZR_NULL) {
        const SZrMemberDescriptor *descriptor =
                ZrCore_ObjectPrototype_FindMemberDescriptor(
                        prototype, memberName, ZR_FALSE);
        if (descriptor != ZR_NULL) {
            SZrTypeValue ignoredResult;
            if (descriptor->kind != ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY ||
                descriptor->isStatic || descriptor->initializerFunction == ZR_NULL) {
                return ZR_FALSE;
            }
            ZrCore_Value_ResetAsNull(&ignoredResult);
            return ZrCore_Object_CallFunctionWithReceiver(
                    state,
                    descriptor->initializerFunction,
                    receiver,
                    value,
                    1u,
                    &ignoredResult);
        }
        prototype = prototype->superPrototype;
    }
    return ZR_FALSE;
}

TZrBool ZrCore_Object_SetMemberAssumeNewOwnerNoWriteBarrier(struct SZrState *state,
                                                            SZrTypeValue *receiver,
                                                            struct SZrString *memberName,
                                                            const SZrTypeValue *value) {
    SZrTypeValue key;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object_make_string_key_unchecked(state, memberName, &key);
    return object_set_member_with_key_unchecked_core(
            state,
            receiver,
            memberName,
            &key,
            value,
            ZR_FALSE,
            object_can_skip_new_owner_write_barrier(receiver));
}

TZrBool ZrCore_Object_GetMember(struct SZrState *state,
                                SZrTypeValue *receiver,
                                struct SZrString *memberName,
                                SZrTypeValue *result) {
    SZrTypeValue key;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT &&
         receiver->type != ZR_VALUE_TYPE_ARRAY &&
         receiver->type != ZR_VALUE_TYPE_STRING) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    object_make_string_key_unchecked(state, memberName, &key);
    return ZrCore_Object_GetMemberWithKeyUnchecked(state, receiver, memberName, &key, result);
}

SZrFunction *ZrCore_Object_GetMemberCachedCallableTargetUnchecked(struct SZrState *state,
                                                                  SZrObjectPrototype *ownerPrototype,
                                                                  TZrUInt32 descriptorIndex) {
    const SZrMemberDescriptor *descriptor;
    const SZrTypeValue *resolvedValue;
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(ownerPrototype != ZR_NULL);

    if (ownerPrototype == ZR_NULL || ownerPrototype->memberDescriptors == ZR_NULL ||
        descriptorIndex >= ownerPrototype->memberDescriptorCount) {
        return ZR_NULL;
    }

    descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
    if (descriptor->methodFunction != ZR_NULL) {
        /* A raw function cannot carry the declaration environment. Keep the
         * descriptor path so a cache hit reads the installed closure. */
        return descriptor->methodFunction->closureValueLength == 0u ? descriptor->methodFunction : ZR_NULL;
    }
    if (descriptor->name == ZR_NULL) {
        return ZR_NULL;
    }
    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
        (descriptor->getterFunction != ZR_NULL ||
         descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH)) {
        return ZR_NULL;
    }

    resolvedValue = object_get_own_string_value_by_name_cached_unchecked(state, &ownerPrototype->super, descriptor->name);
    if (resolvedValue == ZR_NULL ||
        (resolvedValue->type != ZR_VALUE_TYPE_FUNCTION && resolvedValue->type != ZR_VALUE_TYPE_CLOSURE) ||
        resolvedValue->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    return ZR_CAST(SZrFunction *, resolvedValue->value.object);
}

static TZrBool object_get_member_cached_callable_unchecked_core(struct SZrState *state,
                                                                SZrObject *object,
                                                                TZrBool isPrototypeReceiver,
                                                                SZrObjectPrototype *ownerPrototype,
                                                                TZrUInt32 descriptorIndex,
                                                                SZrFunction *cachedCallable,
                                                                SZrTypeValue *result) {
    const SZrMemberDescriptor *descriptor;
    const SZrTypeValue *resolvedValue;

    object_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(ownerPrototype != ZR_NULL);
    ZR_ASSERT(cachedCallable != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    if (ownerPrototype == ZR_NULL || ownerPrototype->memberDescriptors == ZR_NULL || cachedCallable == ZR_NULL ||
        descriptorIndex >= ownerPrototype->memberDescriptorCount) {
        return ZR_FALSE;
    }

    descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
    if (descriptor->name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (descriptor->isStatic && !isPrototypeReceiver) {
        return ZR_FALSE;
    }

    resolvedValue = object != ZR_NULL
                            ? object_get_own_string_value_by_name_cached_unchecked(state, object, descriptor->name)
                            : ZR_NULL;
    if (resolvedValue != ZR_NULL) {
        if (object != ZR_NULL && object_module_guard_pending_export(state, object, descriptor->name)) {
            ZrCore_Value_ResetAsNull(result);
            return state->threadStatus != ZR_THREAD_STATUS_FINE ? ZR_TRUE : ZR_FALSE;
        }
        object_copy_value_profiled(state, result, resolvedValue);
        return ZR_TRUE;
    }

    if (object != ZR_NULL) {
        (void)object_module_guard_pending_export(state, object, descriptor->name);
    }
    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
        (descriptor->getterFunction != ZR_NULL ||
         descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(cachedCallable));
    return ZR_TRUE;
}

TZrBool ZrCore_Object_GetMemberCachedCallableUnchecked(struct SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       SZrObjectPrototype *ownerPrototype,
                                                       TZrUInt32 descriptorIndex,
                                                       SZrFunction *cachedCallable,
                                                       SZrTypeValue *result) {
    SZrObject *object;
    TZrBool isPrototypeReceiver;

    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT ||
              receiver->type == ZR_VALUE_TYPE_ARRAY ||
              receiver->type == ZR_VALUE_TYPE_STRING);

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;
    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    return object_get_member_cached_callable_unchecked_core(
            state, object, isPrototypeReceiver, ownerPrototype, descriptorIndex, cachedCallable, result);
}

static TZrBool object_get_member_cached_descriptor_unchecked_core(struct SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  SZrObject *object,
                                                                  TZrBool isPrototypeReceiver,
                                                                  SZrObjectPrototype *ownerPrototype,
                                                                  TZrUInt32 descriptorIndex,
                                                                  SZrTypeValue *result) {
    const SZrMemberDescriptor *descriptor;
    const SZrTypeValue *resolvedValue;

    object_record_helper(state, ZR_PROFILE_HELPER_GET_MEMBER);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(ownerPrototype != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT ||
              receiver->type == ZR_VALUE_TYPE_ARRAY ||
              receiver->type == ZR_VALUE_TYPE_STRING);

    if (ownerPrototype == ZR_NULL || ownerPrototype->memberDescriptors == ZR_NULL ||
        descriptorIndex >= ownerPrototype->memberDescriptorCount) {
        return ZR_FALSE;
    }

    descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
    if (descriptor->name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (descriptor->isStatic && !isPrototypeReceiver) {
        return ZR_FALSE;
    }

    resolvedValue = object != ZR_NULL
                            ? object_get_own_string_value_by_name_cached_unchecked(state, object, descriptor->name)
                            : ZR_NULL;
    if (resolvedValue != ZR_NULL) {
        if (object != ZR_NULL && object_module_guard_pending_export(state, object, descriptor->name)) {
            ZrCore_Value_ResetAsNull(result);
            return state->threadStatus != ZR_THREAD_STATUS_FINE ? ZR_TRUE : ZR_FALSE;
        }
        object_copy_value_profiled(state, result, resolvedValue);
        return ZR_TRUE;
    }

    if (object != ZR_NULL) {
        (void)object_module_guard_pending_export(state, object, descriptor->name);
    }

    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY && descriptor->getterFunction != ZR_NULL) {
        return ZrCore_Object_CallFunctionWithReceiver(state,
                                                      descriptor->getterFunction,
                                                      descriptor->isStatic ? ZR_NULL : receiver,
                                                      ZR_NULL,
                                                      0,
                                                      result);
    }

    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
        descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH) {
        return object_get_index_length(state, receiver, result);
    }

    resolvedValue = object_get_prototype_string_value_by_name_cached_unchecked(
            state, ownerPrototype, descriptor->name, ZR_TRUE);
    if (resolvedValue != ZR_NULL) {
        if (!descriptor->isStatic || isPrototypeReceiver) {
            object_copy_value_profiled(state, result, resolvedValue);
            return ZR_TRUE;
        }
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(result);
    return ZR_FALSE;
}

TZrBool ZrCore_Object_GetMemberCachedDescriptorUnchecked(struct SZrState *state,
                                                         SZrTypeValue *receiver,
                                                         SZrObjectPrototype *ownerPrototype,
                                                         TZrUInt32 descriptorIndex,
                                                         SZrTypeValue *result) {
    SZrObject *object;
    TZrBool isPrototypeReceiver;

    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT ||
              receiver->type == ZR_VALUE_TYPE_ARRAY ||
              receiver->type == ZR_VALUE_TYPE_STRING);

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;
    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    return object_get_member_cached_descriptor_unchecked_core(
            state, receiver, object, isPrototypeReceiver, ownerPrototype, descriptorIndex, result);
}

static TZrBool object_set_member_with_key_unchecked_core(struct SZrState *state,
                                                         SZrTypeValue *receiver,
                                                         struct SZrString *memberName,
                                                         const SZrTypeValue *memberKey,
                                                         const SZrTypeValue *value,
                                                         TZrBool stackOperandsGuaranteed,
                                                         TZrBool skipWriteBarrier) {
    SZrObject *object;
    SZrObject *targetObject;
    SZrHashKeyValuePair *existingPair;
    SZrHashKeyValuePair *targetPair;
    SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;
    const SZrManagedFieldInfo *managedField;
    const SZrTypeValue *prototypeValue;
    TZrBool isPrototypeReceiver;

    object_record_helper(state, ZR_PROFILE_HELPER_SET_MEMBER);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);
    ZR_ASSERT(memberKey != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    ZR_ASSERT(memberKey->type == ZR_VALUE_TYPE_STRING);

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    if (!ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), memberKey) ||
        !ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return ZR_FALSE;
    }

    prototype = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                         ? (SZrObjectPrototype *)object
                         : object_value_resolve_prototype_unchecked(state, receiver);
    existingPair = object_get_own_pair_unchecked(state, object, memberKey);
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE)
                         : ZR_NULL;
    managedField = prototype != ZR_NULL
                           ? object_prototype_find_managed_field(prototype, memberName, ZR_TRUE)
                           : ZR_NULL;
    prototypeValue = prototype != ZR_NULL ? object_get_prototype_value_unchecked(state, prototype, memberKey, ZR_TRUE) : ZR_NULL;
    isPrototypeReceiver = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE ? ZR_TRUE : ZR_FALSE;

    if (descriptor != ZR_NULL) {
        if (descriptor->isStatic && !isPrototypeReceiver) {
            return ZR_FALSE;
        }

        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY &&
            descriptor->setterFunction != ZR_NULL) {
            SZrTypeValue ignoredResult;
            ZrCore_Value_ResetAsNull(&ignoredResult);
            return ZrCore_Object_CallFunctionWithReceiver(state,
                                                          descriptor->setterFunction,
                                                          descriptor->isStatic ? ZR_NULL : receiver,
                                                          value,
                                                          1,
                                                          &ignoredResult);
        }

        if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
            descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH) {
            return object_set_array_length(state, object, value);
        }

        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_FIELD ||
            descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER) {
            if (!descriptor->isWritable) {
                return ZR_FALSE;
            }

            targetObject = descriptor->isStatic && prototype != ZR_NULL ? &prototype->super : object;
            targetPair = targetObject == object ? existingPair : object_get_own_pair_unchecked(state, targetObject, memberKey);
            if (targetPair != ZR_NULL) {
                object_set_existing_pair_value_and_bump_member_version_unchecked(
                        state, targetObject, targetPair, value, skipWriteBarrier);
                return ZR_TRUE;
            }
            return ZrCore_Object_TrySetValueWithStorageOptions(state,
                                  targetObject,
                                  memberKey,
                                  value,
                                  (TZrBool)(stackOperandsGuaranteed && targetObject == object),
                                  ZR_FALSE,
                                  stackOperandsGuaranteed,
                                  skipWriteBarrier);
        }
    }

    if (existingPair != ZR_NULL) {
        object_set_existing_pair_value_and_bump_member_version_unchecked(
                state, object, existingPair, value, skipWriteBarrier);
        return ZR_TRUE;
    }
    if (managedField != ZR_NULL) {
        return ZrCore_Object_TrySetValueWithStorageOptions(
                state, object, memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, skipWriteBarrier);
    }

    if (prototypeValue != ZR_NULL) {
        return ZR_FALSE;
    }

    if (!object_allows_dynamic_member_write(object)) {
        return ZR_FALSE;
    }

    return ZrCore_Object_TrySetValueWithStorageOptions(
            state, object, memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, skipWriteBarrier);
}

TZrBool ZrCore_Object_SetMemberWithKeyUnchecked(struct SZrState *state,
                                                SZrTypeValue *receiver,
                                                struct SZrString *memberName,
                                                const SZrTypeValue *memberKey,
                                                const SZrTypeValue *value) {
    return object_set_member_with_key_unchecked_core(
            state, receiver, memberName, memberKey, value, ZR_FALSE, ZR_FALSE);
}

TZrBool ZrCore_Object_SetMemberWithKeyUncheckedStackOperands(struct SZrState *state,
                                                             SZrTypeValue *receiver,
                                                             struct SZrString *memberName,
                                                             const SZrTypeValue *memberKey,
                                                             const SZrTypeValue *value) {
    return object_set_member_with_key_unchecked_core(
            state, receiver, memberName, memberKey, value, ZR_TRUE, ZR_FALSE);
}

static TZrBool object_set_member_cached_descriptor_unchecked_core(struct SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  SZrObject *object,
                                                                  TZrBool isPrototypeReceiver,
                                                                  SZrObjectPrototype *ownerPrototype,
                                                                  TZrUInt32 descriptorIndex,
                                                                  const SZrTypeValue *value,
                                                                  TZrBool stackOperandsGuaranteed,
                                                                  TZrBool skipWriteBarrier) {
    SZrObject *targetObject;
    SZrHashKeyValuePair *existingPair;
    SZrHashKeyValuePair *targetPair;
    const SZrMemberDescriptor *descriptor;
    const SZrManagedFieldInfo *managedField;
    const SZrTypeValue *prototypeValue;
    SZrTypeValue memberKey;

    object_record_helper(state, ZR_PROFILE_HELPER_SET_MEMBER);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(ownerPrototype != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    if (ownerPrototype == ZR_NULL || ownerPrototype->memberDescriptors == ZR_NULL ||
        descriptorIndex >= ownerPrototype->memberDescriptorCount) {
        return ZR_FALSE;
    }

    descriptor = &ownerPrototype->memberDescriptors[descriptorIndex];
    if (descriptor->name == ZR_NULL) {
        return ZR_FALSE;
    }

    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    object_make_string_key_unchecked(state, descriptor->name, &memberKey);
    if (descriptor->isStatic && !isPrototypeReceiver) {
        return ZR_FALSE;
    }

    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY && descriptor->setterFunction != ZR_NULL) {
        SZrTypeValue ignoredResult;
        ZrCore_Value_ResetAsNull(&ignoredResult);
        return ZrCore_Object_CallFunctionWithReceiver(state,
                                                      descriptor->setterFunction,
                                                      descriptor->isStatic ? ZR_NULL : receiver,
                                                      value,
                                                      1,
                                                      &ignoredResult);
    }

    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
        descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH) {
        return object_set_array_length(state, object, value);
    }

    if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_FIELD ||
        descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER) {
        if (!descriptor->isWritable) {
            return ZR_FALSE;
        }

        targetObject = descriptor->isStatic ? &ownerPrototype->super : object;
        targetPair = targetObject == object ? object_get_own_pair_unchecked(state, object, &memberKey)
                                            : object_get_own_pair_unchecked(state, targetObject, &memberKey);
        if (targetPair != ZR_NULL) {
            object_set_existing_pair_value_and_bump_member_version_unchecked(
                    state, targetObject, targetPair, value, skipWriteBarrier);
            return ZR_TRUE;
        }
        return ZrCore_Object_TrySetValueWithStorageOptions(state,
                              targetObject,
                              &memberKey,
                              value,
                              (TZrBool)(stackOperandsGuaranteed && targetObject == object),
                              ZR_FALSE,
                              stackOperandsGuaranteed,
                              skipWriteBarrier);
    }

    existingPair = object_get_own_pair_unchecked(state, object, &memberKey);
    managedField = object_prototype_find_managed_field(ownerPrototype, descriptor->name, ZR_TRUE);
    if (existingPair != ZR_NULL) {
        object_set_existing_pair_value_and_bump_member_version_unchecked(
                state, object, existingPair, value, skipWriteBarrier);
        return ZR_TRUE;
    }
    if (managedField != ZR_NULL) {
        return ZrCore_Object_TrySetValueWithStorageOptions(
                state, object, &memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, skipWriteBarrier);
    }

    prototypeValue = object_get_prototype_value_unchecked(state, ownerPrototype, &memberKey, ZR_TRUE);
    if (prototypeValue != ZR_NULL) {
        return ZR_FALSE;
    }

    if (!object_allows_dynamic_member_write(object)) {
        return ZR_FALSE;
    }

    return ZrCore_Object_TrySetValueWithStorageOptions(
            state, object, &memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, skipWriteBarrier);
}

TZrBool ZrCore_Object_SetMemberCachedDescriptorUnchecked(struct SZrState *state,
                                                         SZrTypeValue *receiver,
                                                         SZrObjectPrototype *ownerPrototype,
                                                         TZrUInt32 descriptorIndex,
                                                         const SZrTypeValue *value) {
    SZrObject *object;
    TZrBool isPrototypeReceiver;

    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    return object_set_member_cached_descriptor_unchecked_core(
            state, receiver, object, isPrototypeReceiver, ownerPrototype, descriptorIndex, value, ZR_FALSE, ZR_FALSE);
}

TZrBool ZrCore_Object_SetMemberCachedDescriptorUncheckedStackOperands(struct SZrState *state,
                                                                      SZrTypeValue *receiver,
                                                                      SZrObjectPrototype *ownerPrototype,
                                                                      TZrUInt32 descriptorIndex,
                                                                      const SZrTypeValue *value) {
    SZrObject *object;
    TZrBool isPrototypeReceiver;

    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    return object_set_member_cached_descriptor_unchecked_core(
            state, receiver, object, isPrototypeReceiver, ownerPrototype, descriptorIndex, value, ZR_TRUE, ZR_FALSE);
}

static ZR_FORCE_INLINE TZrBool object_prototype_declares_nothing(const SZrObjectPrototype *prototype) {
    return (TZrBool)(prototype == ZR_NULL ||
                     (prototype->superPrototype == ZR_NULL && prototype->memberDescriptorCount == 0u &&
                      prototype->managedFieldCount == 0u && prototype->super.nodeMap.elementCount == 0u));
}

/* `{ a: 1 }` has only the shared base prototype, which normally declares nothing. */
static ZR_FORCE_INLINE TZrBool object_is_plain_literal(const SZrObject *object, const SZrObjectPrototype *basePrototype) {
    return (TZrBool)(object->prototype == ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT &&
                     object_prototype_declares_nothing(basePrototype));
}

TZrBool ZrCore_Object_TryAddLiteralMember(struct SZrState *state,
                                          const SZrTypeValue *receiver,
                                          struct SZrString *memberName,
                                          const SZrTypeValue *value) {
    SZrObject *object;
    SZrTypeValue key;

    if (receiver->type != ZR_VALUE_TYPE_OBJECT || receiver->value.object == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZR_CAST(SZrObject *, receiver->value.object);
    if (!object_is_plain_literal(object, state->global->basicTypeObjectPrototype[ZR_VALUE_TYPE_OBJECT])) {
        return ZR_FALSE;
    }
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    return ZrCore_Object_TryAddPlainStringEntry(state, object, &key, value);
}

static TZrBool object_try_set_member_with_key_fast_unchecked_core(struct SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  struct SZrString *memberName,
                                                                  const SZrTypeValue *memberKey,
                                                                  const SZrTypeValue *value,
                                                                  TZrBool stackOperandsGuaranteed,
                                                                  TZrBool *outHandled) {
    SZrObject *object;
    SZrObject *targetObject;
    SZrHashKeyValuePair *existingPair;
    SZrHashKeyValuePair *targetPair;
    SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;
    const SZrManagedFieldInfo *managedField;
    const SZrTypeValue *prototypeValue;
    TZrBool isPrototypeReceiver;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(memberName != ZR_NULL);
    ZR_ASSERT(memberKey != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(outHandled != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);
    ZR_ASSERT(receiver->value.object != ZR_NULL);
    ZR_ASSERT(memberKey->type == ZR_VALUE_TYPE_STRING);

    *outHandled = ZR_FALSE;
    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL || object->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
        return ZR_FALSE;
    }

    prototype = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                         ? (SZrObjectPrototype *)object
                         : object_value_resolve_prototype_unchecked(state, receiver);
    existingPair = object_get_own_pair_unchecked(state, object, memberKey);
    if (existingPair == ZR_NULL && object_is_plain_literal(object, prototype) &&
        ZrCore_Object_TryAddPlainStringEntry(state, object, memberKey, value)) {
        *outHandled = ZR_TRUE;
        return ZR_TRUE;
    }
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE)
                         : ZR_NULL;
    managedField = prototype != ZR_NULL
                           ? object_prototype_find_managed_field(prototype, memberName, ZR_TRUE)
                           : ZR_NULL;
    prototypeValue = prototype != ZR_NULL ? object_get_prototype_value_unchecked(state, prototype, memberKey, ZR_TRUE) : ZR_NULL;
    isPrototypeReceiver = object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE ? ZR_TRUE : ZR_FALSE;

    if (descriptor != ZR_NULL) {
        if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY &&
            descriptor->contractRole == ZR_MEMBER_CONTRACT_ROLE_INDEX_LENGTH) {
            return ZR_FALSE; /* Resizing needs the protected slow path. */
        }
        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY && descriptor->setterFunction != ZR_NULL) {
            return ZR_FALSE;
        }

        if (descriptor->isStatic && !isPrototypeReceiver) {
            *outHandled = ZR_TRUE;
            return ZR_FALSE;
        }

        if (descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_FIELD ||
            descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_STATIC_MEMBER) {
            if (!descriptor->isWritable) {
                *outHandled = ZR_TRUE;
                return ZR_FALSE;
            }

            targetObject = descriptor->isStatic && prototype != ZR_NULL ? &prototype->super : object;
            targetPair = targetObject == object ? existingPair : object_get_own_pair_unchecked(state, targetObject, memberKey);
            if (targetPair != ZR_NULL) {
                object_set_existing_pair_value_and_bump_member_version_unchecked(
                        state, targetObject, targetPair, value, ZR_FALSE);
                *outHandled = ZR_TRUE;
                return ZR_TRUE;
            }
            *outHandled = ZR_TRUE;
            return ZrCore_Object_TrySetValueWithStorageOptions(state,
                                  targetObject,
                                  memberKey,
                                  value,
                                  (TZrBool)(stackOperandsGuaranteed && targetObject == object),
                                  ZR_FALSE,
                                  stackOperandsGuaranteed,
                                  ZR_FALSE);
        }
    }

    if (existingPair != ZR_NULL) {
        object_set_existing_pair_value_and_bump_member_version_unchecked(
                state, object, existingPair, value, ZR_FALSE);
        *outHandled = ZR_TRUE;
        return ZR_TRUE;
    }
    if (managedField != ZR_NULL) {
        *outHandled = ZR_TRUE;
        return ZrCore_Object_TrySetValueWithStorageOptions(
                state, object, memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, ZR_FALSE);
    }

    if (prototypeValue != ZR_NULL) {
        *outHandled = ZR_TRUE;
        return ZR_FALSE;
    }

    if (!object_allows_dynamic_member_write(object)) {
        *outHandled = ZR_TRUE;
        return ZR_FALSE;
    }

    *outHandled = ZR_TRUE;
    return ZrCore_Object_TrySetValueWithStorageOptions(
            state, object, memberKey, value, stackOperandsGuaranteed, ZR_FALSE, stackOperandsGuaranteed, ZR_FALSE);
}

TZrBool ZrCore_Object_TrySetMemberWithKeyFastUnchecked(struct SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       struct SZrString *memberName,
                                                       const SZrTypeValue *memberKey,
                                                       const SZrTypeValue *value,
                                                       TZrBool *outHandled) {
    return object_try_set_member_with_key_fast_unchecked_core(
            state, receiver, memberName, memberKey, value, ZR_FALSE, outHandled);
}

TZrBool ZrCore_Object_TrySetMemberWithKeyFastUncheckedStackOperands(struct SZrState *state,
                                                                    SZrTypeValue *receiver,
                                                                    struct SZrString *memberName,
                                                                    const SZrTypeValue *memberKey,
                                                                    const SZrTypeValue *value,
                                                                    TZrBool *outHandled) {
    return object_try_set_member_with_key_fast_unchecked_core(
            state, receiver, memberName, memberKey, value, ZR_TRUE, outHandled);
}

TZrBool ZrCore_Object_MemberCallUsesReceiver(SZrState *state,
                                            const SZrTypeValue *receiver,
                                            SZrString *memberName,
                                            const SZrTypeValue *callee) {
    SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;
    SZrFunction *function;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL ||
        callee == ZR_NULL || callee->value.object == ZR_NULL) return ZR_FALSE;
    if (callee->type == ZR_VALUE_TYPE_CLOSURE) {
        if (callee->isNative) {
            if (callee->value.object->type != ZR_RAW_OBJECT_TYPE_CLOSURE ||
                !callee->value.object->isNative) return ZR_FALSE;
            SZrClosureNative *native = ZR_CAST_NATIVE_CLOSURE(state, callee->value.object);
            if (native->nativeBindingUsesReceiver == ZR_NATIVE_BINDING_RECEIVER_CAPTURED)
                return ZR_FALSE;
            if (native->nativeBindingUsesReceiver == ZR_NATIVE_BINDING_RECEIVER_FRAME)
                return ZR_TRUE;
        }
    }
    function = ZrCore_Closure_GetMetadataFunctionFromValue(state, callee);
    if (function == ZR_NULL) return ZR_FALSE;
    prototype = object_value_resolve_prototype(state, receiver);
    if (receiver->type == ZR_VALUE_TYPE_OBJECT && receiver->value.object != ZR_NULL &&
        ZR_CAST_OBJECT(state, receiver->value.object)->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE)
        prototype = (SZrObjectPrototype *)ZR_CAST_OBJECT(state, receiver->value.object);
    descriptor = prototype != ZR_NULL
            ? ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE) : ZR_NULL;
    /* Own lookup wins. A different closure shadowing a METHOD cannot inherit
     * its receiver convention merely because the names match. */
    return descriptor != ZR_NULL && descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_METHOD &&
           !descriptor->isStatic && descriptor->methodFunction == function;
}

TZrBool ZrCore_Object_InvokeMember(struct SZrState *state,
                                   SZrTypeValue *receiver,
                                   struct SZrString *memberName,
                                   const SZrTypeValue *arguments,
                                   TZrSize argumentCount,
                                   SZrTypeValue *result) {
    SZrTypeValue callableValue;
    const SZrTypeValue *callReceiver;
    SZrObject *object;
    SZrObjectPrototype *prototype;
    SZrTypeValue key;

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (receiver->type != ZR_VALUE_TYPE_OBJECT &&
        receiver->type != ZR_VALUE_TYPE_ARRAY &&
        receiver->type != ZR_VALUE_TYPE_STRING) {
        return ZR_FALSE;
    }

    ZrCore_Value_ResetAsNull(&callableValue);
    if (!ZrCore_Object_GetMember(state, receiver, memberName, &callableValue)) {
        return ZR_FALSE;
    }

    callReceiver = ZrCore_Object_MemberCallUsesReceiver(state, receiver, memberName, &callableValue)
                           ? receiver : ZR_NULL;
    /* Keep the host API's legacy descriptorless prototype protocol (notably
     * __constructor). Own fields use the optional ABI's strict identity rule;
     * a shadow must never acquire a receiver from a same-named prototype slot. */
    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object) : ZR_NULL;
    ZrCore_Value_InitAsRawObject(state, &key, ZR_CAST_RAW_OBJECT_AS_SUPER(memberName));
    prototype = object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                        ? (SZrObjectPrototype *)object : object_value_resolve_prototype(state, receiver);
    if (callReceiver == ZR_NULL && prototype != ZR_NULL &&
        (object == ZR_NULL || object_get_own_value_unchecked(state, object, &key) == ZR_NULL) &&
        ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_TRUE) == ZR_NULL &&
        !(callableValue.type == ZR_VALUE_TYPE_CLOSURE && callableValue.isNative &&
          callableValue.value.object != ZR_NULL &&
          callableValue.value.object->type == ZR_RAW_OBJECT_TYPE_CLOSURE &&
          callableValue.value.object->isNative &&
          ZR_CAST_NATIVE_CLOSURE(state, callableValue.value.object)->nativeBindingUsesReceiver ==
                  ZR_NATIVE_BINDING_RECEIVER_CAPTURED)) {
        callReceiver = receiver;
    }

    return ZrCore_Object_CallValue(state,
                                   &callableValue,
                                   callReceiver,
                                   arguments,
                                   argumentCount,
                                   result);
}

TZrBool ZrCore_Object_ResolveMemberCallable(struct SZrState *state,
                                            SZrTypeValue *receiver,
                                            struct SZrString *memberName,
                                            struct SZrObjectPrototype **outOwnerPrototype,
                                            struct SZrFunction **outFunction,
                                            TZrBool *outIsStatic) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    SZrTypeValue key;
    TZrBool isPrototypeReceiver;

    if (outOwnerPrototype != ZR_NULL) {
        *outOwnerPrototype = ZR_NULL;
    }
    if (outFunction != ZR_NULL) {
        *outFunction = ZR_NULL;
    }
    if (outIsStatic != ZR_NULL) {
        *outIsStatic = ZR_FALSE;
    }

    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL) {
        return ZR_FALSE;
    }

    if (receiver->type != ZR_VALUE_TYPE_OBJECT &&
        receiver->type != ZR_VALUE_TYPE_ARRAY &&
        receiver->type != ZR_VALUE_TYPE_STRING) {
        return ZR_FALSE;
    }

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;
    if (!object_make_string_key(state, memberName, &key)) {
        return ZR_FALSE;
    }

    isPrototypeReceiver =
            (TZrBool)(object != ZR_NULL && object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE);
    prototype = isPrototypeReceiver ? (SZrObjectPrototype *)object : object_value_resolve_prototype(state, receiver);
    while (prototype != ZR_NULL) {
        const SZrMemberDescriptor *descriptor =
                ZrCore_ObjectPrototype_FindMemberDescriptor(prototype, memberName, ZR_FALSE);
        const SZrTypeValue *resolvedValue = object_get_own_value(state, &prototype->super, &key);

        if (descriptor != ZR_NULL && descriptor->isStatic && !isPrototypeReceiver) {
            return ZR_FALSE;
        }

        if (resolvedValue != ZR_NULL &&
            (resolvedValue->type == ZR_VALUE_TYPE_FUNCTION || resolvedValue->type == ZR_VALUE_TYPE_CLOSURE) &&
            resolvedValue->value.object != ZR_NULL) {
            if (outOwnerPrototype != ZR_NULL) {
                *outOwnerPrototype = prototype;
            }
            if (outFunction != ZR_NULL) {
                *outFunction = ZR_CAST(SZrFunction *, resolvedValue->value.object);
            }
            if (outIsStatic != ZR_NULL) {
                *outIsStatic = (descriptor != ZR_NULL && descriptor->isStatic) ? ZR_TRUE : ZR_FALSE;
            }
            return ZR_TRUE;
        }

        prototype = prototype->superPrototype;
    }

    return ZR_FALSE;
}

TZrBool ZrCore_Object_InvokeResolvedFunction(struct SZrState *state,
                                             struct SZrFunction *function,
                                             TZrBool isStatic,
                                             SZrTypeValue *receiver,
                                             const SZrTypeValue *arguments,
                                             TZrSize argumentCount,
                                             SZrTypeValue *result) {
    if (state == ZR_NULL || function == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_Object_CallFunctionWithReceiver(state,
                                                  function,
                                                  isStatic ? ZR_NULL : receiver,
                                                  arguments,
                                                  argumentCount,
                                                  result);
}

TZrBool ZrCore_Object_InvokeResolvedFunctionWithReceiverSource(
        struct SZrState *state,
        struct SZrFunction *function,
        TZrBool isStatic,
        SZrTypeValue *receiver,
        const SZrTypeValue *arguments,
        TZrSize argumentCount,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        SZrTypeValue *result) {
    if (state == ZR_NULL || function == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }
    if (isStatic) {
        return ZrCore_Object_CallFunctionWithReceiver(
                state, function, ZR_NULL, arguments, argumentCount, result);
    }

    return ZrCore_Object_CallFunctionWithReceiverSource(
            state,
            function,
            receiver,
            arguments,
            argumentCount,
            receiverSourceFrameBase,
            receiverSourceSlot,
            result);
}

static const SZrMemberDescriptor *object_resolve_property_descriptor_for_receiver(
        SZrState *state,
        SZrTypeValue *receiver,
        SZrString *memberName,
        TZrBool *outIsPrototypeReceiver) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    const SZrMemberDescriptor *descriptor;

    if (outIsPrototypeReceiver != ZR_NULL) {
        *outIsPrototypeReceiver = ZR_FALSE;
    }
    if (state == ZR_NULL || receiver == ZR_NULL || memberName == ZR_NULL ||
        (receiver->type != ZR_VALUE_TYPE_OBJECT &&
         receiver->type != ZR_VALUE_TYPE_ARRAY &&
         receiver->type != ZR_VALUE_TYPE_STRING) ||
        receiver->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    object = (receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY)
                     ? ZR_CAST_OBJECT(state, receiver->value.object)
                     : ZR_NULL;
    if (outIsPrototypeReceiver != ZR_NULL && object != ZR_NULL &&
        object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
        *outIsPrototypeReceiver = ZR_TRUE;
    }
    prototype = object != ZR_NULL &&
                                object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE
                        ? (SZrObjectPrototype *)object
                        : object_value_resolve_prototype(state, receiver);
    descriptor = prototype != ZR_NULL
                         ? ZrCore_ObjectPrototype_FindMemberDescriptor(
                                   prototype, memberName, ZR_TRUE)
                         : ZR_NULL;
    return descriptor != ZR_NULL && descriptor->kind == ZR_MEMBER_DESCRIPTOR_KIND_PROPERTY
                   ? descriptor
                   : ZR_NULL;
}

TZrBool ZrCore_Object_TryInvokePropertyGetterWithReceiverSource(
        struct SZrState *state,
        SZrTypeValue *receiver,
        struct SZrString *memberName,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        SZrTypeValue *result,
        TZrBool *outHandled) {
    const SZrMemberDescriptor *descriptor;
    TZrBool isPrototypeReceiver = ZR_FALSE;

    if (outHandled != ZR_NULL) {
        *outHandled = ZR_FALSE;
    }
    if (result == ZR_NULL || outHandled == ZR_NULL) {
        return ZR_FALSE;
    }
    descriptor = object_resolve_property_descriptor_for_receiver(
            state, receiver, memberName, &isPrototypeReceiver);
    if (descriptor == ZR_NULL || descriptor->getterFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    *outHandled = ZR_TRUE;
    if (descriptor->isStatic) {
        return isPrototypeReceiver
                       ? ZrCore_Object_CallFunctionWithReceiver(
                                 state, descriptor->getterFunction, ZR_NULL, ZR_NULL, 0u, result)
                       : ZR_FALSE;
    }
    return receiverSourceFrameBase != ZR_NULL
                   ? ZrCore_Object_CallFunctionWithReceiverSource(
                             state,
                             descriptor->getterFunction,
                             receiver,
                             ZR_NULL,
                             0u,
                             receiverSourceFrameBase,
                             receiverSourceSlot,
                             result)
                   : ZrCore_Object_CallFunctionWithReceiver(
                             state,
                             descriptor->getterFunction,
                             receiver,
                             ZR_NULL,
                             0u,
                             result);
}

TZrBool ZrCore_Object_TryInvokePropertySetterWithReceiverSource(
        struct SZrState *state,
        SZrTypeValue *receiver,
        struct SZrString *memberName,
        const SZrTypeValue *value,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot,
        TZrBool *outHandled) {
    const SZrMemberDescriptor *descriptor;
    SZrTypeValue ignoredResult;
    TZrBool isPrototypeReceiver = ZR_FALSE;

    if (outHandled != ZR_NULL) {
        *outHandled = ZR_FALSE;
    }
    if (value == ZR_NULL || outHandled == ZR_NULL) {
        return ZR_FALSE;
    }
    descriptor = object_resolve_property_descriptor_for_receiver(
            state, receiver, memberName, &isPrototypeReceiver);
    if (descriptor == ZR_NULL || descriptor->setterFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    *outHandled = ZR_TRUE;
    ZrCore_Value_ResetAsNull(&ignoredResult);
    if (descriptor->isStatic) {
        return isPrototypeReceiver
                       ? ZrCore_Object_CallFunctionWithReceiver(
                                 state,
                                 descriptor->setterFunction,
                                 ZR_NULL,
                                 value,
                                 1u,
                                 &ignoredResult)
                       : ZR_FALSE;
    }
    return receiverSourceFrameBase != ZR_NULL
                   ? ZrCore_Object_CallFunctionWithReceiverSource(
                             state,
                             descriptor->setterFunction,
                             receiver,
                             value,
                             1u,
                             receiverSourceFrameBase,
                             receiverSourceSlot,
                             &ignoredResult)
                   : ZrCore_Object_CallFunctionWithReceiver(
                             state,
                             descriptor->setterFunction,
                             receiver,
                             value,
                             1u,
                             &ignoredResult);
}

static ZR_FORCE_INLINE TZrBool object_get_by_index_unchecked_core(SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  const SZrTypeValue *key,
                                                                  SZrTypeValue *result,
                                                                  TZrBool stackOperandsGuaranteed) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    SZrIndexContract *indexContract;
    const SZrObjectKnownNativeDirectDispatch *cachedDirectDispatch;
    SZrFunction *indexFunction;
    TZrBool canTryKnownNativeIndexFastPath = ZR_FALSE;
    const SZrTypeValue *resolvedValue;
    TZrBool superArrayApplicable = ZR_FALSE;

    object_record_helper(state, ZR_PROFILE_HELPER_GET_BY_INDEX);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY && ZR_VALUE_IS_TYPE_INT(key->type) &&
        (TZrUInt64)key->value.nativeObject.nativeInt64 >=
                (TZrUInt64)zr_super_array_raw_int_length_or_node_count(object)) {
        if (object->inlineArrayElementByteSize != 0u &&
            ZrCore_Object_GetInlineArrayElement(state, object, key->value.nativeObject.nativeInt64, result)) {
            return ZR_TRUE;
        }
        ZrCore_Debug_RunError(state, "Array index out of range");
    }
    if (stackOperandsGuaranteed && !ZR_VALUE_IS_TYPE_INT(key->type)) {
        if (object_try_call_hot_cached_known_native_get_by_index_readonly_inline_stack_operands(
                    state,
                    object,
                    receiver,
                    key,
                    result)) {
            return ZR_TRUE;
        }
    }
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    if (ZR_VALUE_IS_TYPE_INT(key->type)) {
        if (!ZrCore_Object_SuperArrayTryGetIntFast(state, receiver, key, result, &superArrayApplicable)) {
            return ZR_FALSE;
        }
        if (superArrayApplicable) {
            return ZR_TRUE;
        }
    }

    prototype = object_resolve_index_receiver_prototype_unchecked(state, receiver, object);
    if (prototype != ZR_NULL && prototype->indexContract.getByIndexFunction != ZR_NULL) {
        SZrRawObject *nativeCallableObject = ZR_NULL;
        FZrNativeFunction nativeFunction = ZR_NULL;

        indexContract = &prototype->indexContract;
        cachedDirectDispatch = &indexContract->getByIndexKnownNativeDirectDispatch;
        indexFunction = indexContract->getByIndexFunction;
        canTryKnownNativeIndexFastPath = (TZrBool)(object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT);

        if (canTryKnownNativeIndexFastPath) {
            if ((stackOperandsGuaranteed
                          ? object_try_call_cached_known_native_get_by_index_readonly_inline_stack_operands(
                                     state, cachedDirectDispatch, receiver, key, result)
                          : object_try_call_cached_known_native_get_by_index_readonly_inline(
                                     state, cachedDirectDispatch, receiver, key, result))) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            if (object_try_call_cached_known_native_get_by_index_dispatch(state,
                                                                          indexFunction,
                                                                          indexContract,
                                                                          cachedDirectDispatch,
                                                                          receiver,
                                                                          key,
                                                                          result)) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
        }

        if (canTryKnownNativeIndexFastPath &&
            object_resolve_known_native_index_contract_callable(state,
                                                                indexFunction,
                                                                1u,
                                                                &indexContract->getByIndexKnownNativeCallable,
                                                                &indexContract->getByIndexKnownNativeFunction,
                                                                &indexContract->getByIndexKnownNativeDirectDispatch,
                                                                 &nativeCallableObject,
                                                                &nativeFunction)) {
            if ((stackOperandsGuaranteed
                         ? object_try_call_cached_known_native_get_by_index_readonly_inline_stack_operands(
                                    state, &indexContract->getByIndexKnownNativeDirectDispatch, receiver, key, result)
                         : object_try_call_cached_known_native_get_by_index_readonly_inline(
                                    state, &indexContract->getByIndexKnownNativeDirectDispatch, receiver, key, result))) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            if (ZrCore_Object_CallDirectBindingFastOneArgument(
                        state,
                        &indexContract->getByIndexKnownNativeDirectDispatch,
                        receiver,
                        key,
                        result)) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            return ZrCore_Object_CallKnownNativeFastOneArgument(state,
                                                                nativeCallableObject,
                                                                nativeFunction,
                                                                &indexContract->getByIndexKnownNativeDirectDispatch,
                                                                receiver,
                                                                key,
                                                                result);
        }

        return ZrCore_Object_CallFunctionWithReceiver(state,
                                                      indexFunction,
                                                      receiver,
                                                      key,
                                                      1,
                                                      result);
    }

    if (!object_can_use_direct_index_fallback_unchecked(object)) {
        return ZR_FALSE;
    }

    /* Compound assignments use indexed reads for dynamic member names. */
    if (object_is_array_length_key(state, object, prototype, key)) {
        return object_get_index_length(state, receiver, result);
    }
    resolvedValue = object_get_own_value_unchecked(state, object, key);
    if (resolvedValue == ZR_NULL) {
        if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY && ZR_VALUE_IS_TYPE_INT(key->type)) {
            ZrCore_Debug_RunError(state, "Array index out of range");
        }
        if (key->type == ZR_VALUE_TYPE_STRING && key->value.object != ZR_NULL) {
            if (object_module_guard_pending_export(state, object, ZR_CAST_STRING(state, key->value.object))) {
                return state->threadStatus != ZR_THREAD_STATUS_FINE ? ZR_TRUE : ZR_FALSE;
            }
        }
        ZrCore_Value_ResetAsNull(result);
    } else {
        if (key->type == ZR_VALUE_TYPE_STRING && key->value.object != ZR_NULL &&
            object_module_guard_pending_export(state, object, ZR_CAST_STRING(state, key->value.object))) {
            return state->threadStatus != ZR_THREAD_STATUS_FINE ? ZR_TRUE : ZR_FALSE;
        }
        ZrCore_Value_Copy(state, result, resolvedValue);
    }
    return ZR_TRUE;
}

TZrBool ZrCore_Object_GetByIndexUnchecked(struct SZrState *state,
                                          SZrTypeValue *receiver,
                                          const SZrTypeValue *key,
                                          SZrTypeValue *result) {
    return object_get_by_index_unchecked_core(state, receiver, key, result, ZR_FALSE);
}

TZrBool ZrCore_Object_GetByIndexUncheckedStackOperands(struct SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       const SZrTypeValue *key,
                                                       SZrTypeValue *result) {
    return object_get_by_index_unchecked_core(state, receiver, key, result, ZR_TRUE);
}

TZrBool ZrCore_Object_TryGetByIndexReadonlyInlineFastStackOperands(struct SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   SZrTypeValue *result) {
    return object_try_get_by_index_readonly_inline_fast_stack_operands(state, receiver, key, result);
}

static ZR_FORCE_INLINE TZrBool object_set_by_index_unchecked_core(SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  const SZrTypeValue *key,
                                                                  const SZrTypeValue *value,
                                                                  TZrBool stackOperandsGuaranteed,
                                                                  TZrBool skipWriteBarrier);

TZrBool ZrCore_Object_SetByIndex(struct SZrState *state,
                                 SZrTypeValue *receiver,
                                 const SZrTypeValue *key,
                                 const SZrTypeValue *value) {
    if (state == ZR_NULL || receiver == ZR_NULL || key == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_Object_SetByIndexUnchecked(state, receiver, key, value);
}

TZrBool ZrCore_Object_SetByIndexAssumeNewOwnerNoWriteBarrier(struct SZrState *state,
                                                             SZrTypeValue *receiver,
                                                             const SZrTypeValue *key,
                                                             const SZrTypeValue *value) {
    if (state == ZR_NULL || receiver == ZR_NULL || key == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object_set_by_index_unchecked_core(
            state, receiver, key, value, ZR_FALSE, object_can_skip_new_owner_write_barrier(receiver));
}

TZrBool ZrCore_Object_GetByIndex(struct SZrState *state,
                                 SZrTypeValue *receiver,
                                 const SZrTypeValue *key,
                                 SZrTypeValue *result) {
    if (state == ZR_NULL || receiver == ZR_NULL || key == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrCore_Object_GetByIndexUnchecked(state, receiver, key, result);
}

static ZR_FORCE_INLINE TZrBool object_set_by_index_unchecked_core(SZrState *state,
                                                                  SZrTypeValue *receiver,
                                                                  const SZrTypeValue *key,
                                                                  const SZrTypeValue *value,
                                                                  TZrBool stackOperandsGuaranteed,
                                                                  TZrBool skipWriteBarrier) {
    SZrObject *object;
    SZrObjectPrototype *prototype;
    SZrIndexContract *indexContract;
    TZrBool superArrayApplicable = ZR_FALSE;

    object_record_helper(state, ZR_PROFILE_HELPER_SET_BY_INDEX);
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(key != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(receiver->type == ZR_VALUE_TYPE_OBJECT || receiver->type == ZR_VALUE_TYPE_ARRAY);

    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_ARRAY && ZR_VALUE_IS_TYPE_INT(key->type) &&
        (TZrUInt64)key->value.nativeObject.nativeInt64 >=
                (TZrUInt64)zr_super_array_raw_int_length_or_node_count(object)) {
        if (object->inlineArrayElementByteSize != 0u &&
            ZrCore_Object_SetInlineArrayElement(state, object, key->value.nativeObject.nativeInt64, value)) {
            return ZR_TRUE;
        }
        ZrCore_Debug_RunError(state, "Array index out of range");
    }
    if (!ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), key) ||
        !ZrCore_GcDomain_ValidateValueWrite(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value)) {
        return ZR_FALSE;
    }

    if (stackOperandsGuaranteed && !ZR_VALUE_IS_TYPE_INT(key->type)) {
        if (object_try_call_hot_cached_known_native_set_by_index_readonly_inline_stack_operands(
                    state,
                    object,
                    receiver,
                    key,
                    value)) {
            return ZR_TRUE;
        }
    }
    if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
        return ZR_FALSE;
    }

    if (ZR_VALUE_IS_TYPE_INT(key->type)) {
        if (!ZrCore_Object_SuperArrayTrySetIntFast(state, receiver, key, value, &superArrayApplicable)) {
            return ZR_FALSE;
        }
        if (superArrayApplicable) {
            return ZR_TRUE;
        }
    }

    prototype = object_resolve_index_receiver_prototype_unchecked(state, receiver, object);
    if (prototype != ZR_NULL && prototype->indexContract.setByIndexFunction != ZR_NULL) {
        SZrTypeValue ignoredResult;
        const SZrObjectKnownNativeDirectDispatch *cachedDirectDispatch;
        SZrFunction *indexFunction;
        SZrRawObject *nativeCallableObject = ZR_NULL;
        FZrNativeFunction nativeFunction = ZR_NULL;
        indexContract = &prototype->indexContract;
        cachedDirectDispatch = &indexContract->setByIndexKnownNativeDirectDispatch;
        indexFunction = indexContract->setByIndexFunction;

        if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT) {
            if ((stackOperandsGuaranteed
                          ? object_try_call_cached_known_native_set_by_index_readonly_inline_stack_operands(
                                     state, cachedDirectDispatch, receiver, key, value)
                          : object_try_call_cached_known_native_set_by_index_readonly_inline(
                                     state, cachedDirectDispatch, receiver, key, value))) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            if (object_try_call_cached_known_native_set_by_index_dispatch(state,
                                                                          indexFunction,
                                                                          indexContract,
                                                                          cachedDirectDispatch,
                                                                          receiver,
                                                                          key,
                                                                          value)) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
        }

        if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT &&
            object_resolve_known_native_index_contract_callable(state,
                                                                indexFunction,
                                                                2u,
                                                                &indexContract->setByIndexKnownNativeCallable,
                                                                &indexContract->setByIndexKnownNativeFunction,
                                                                &indexContract->setByIndexKnownNativeDirectDispatch,
                                                                 &nativeCallableObject,
                                                                 &nativeFunction)) {
            if ((stackOperandsGuaranteed
                         ? object_try_call_cached_known_native_set_by_index_readonly_inline_stack_operands(
                                    state, &indexContract->setByIndexKnownNativeDirectDispatch, receiver, key, value)
                         : object_try_call_cached_known_native_set_by_index_readonly_inline(
                                    state, &indexContract->setByIndexKnownNativeDirectDispatch, receiver, key, value))) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            if (ZrCore_Object_CallDirectBindingFastTwoArgumentsNoResult(state,
                                                                        &indexContract->setByIndexKnownNativeDirectDispatch,
                                                                        receiver,
                                                                        key,
                                                                        value)) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            ZrCore_Value_ResetAsNull(&ignoredResult);
            if (ZrCore_Object_CallDirectBindingFastTwoArguments(
                        state,
                        &indexContract->setByIndexKnownNativeDirectDispatch,
                        receiver,
                        key,
                        value,
                        &ignoredResult)) {
                return ZR_TRUE;
            }
            if (state->threadStatus != ZR_THREAD_STATUS_FINE) {
                return ZR_FALSE;
            }
            return ZrCore_Object_CallKnownNativeFastTwoArguments(state,
                                                                 nativeCallableObject,
                                                                 nativeFunction,
                                                                 &indexContract->setByIndexKnownNativeDirectDispatch,
                                                                 receiver,
                                                                 key,
                                                                 value,
                                                                 &ignoredResult);
        }

        return ZrCore_Object_CallFunctionWithReceiverTwoArguments(state,
                                                                 indexContract->setByIndexFunction,
                                                                 receiver,
                                                                 key,
                                                                 value,
                                                                 &ignoredResult);
    }

    if (!object_can_use_direct_index_fallback_unchecked(object)) {
        return ZR_FALSE;
    }

    if (object_is_array_length_key(state, object, prototype, key)) {
        return object_set_array_length(state, object, value);
    }
    return ZrCore_Object_TrySetValueWithStorageOptions(
            state, object, key, value, stackOperandsGuaranteed, stackOperandsGuaranteed, stackOperandsGuaranteed,
            skipWriteBarrier);
}

TZrBool ZrCore_Object_SetByIndexUnchecked(struct SZrState *state,
                                          SZrTypeValue *receiver,
                                          const SZrTypeValue *key,
                                          const SZrTypeValue *value) {
    return object_set_by_index_unchecked_core(state, receiver, key, value, ZR_FALSE, ZR_FALSE);
}

TZrBool ZrCore_Object_TryReplaceEntryByIndex(struct SZrState *state,
                                             const SZrTypeValue *receiver,
                                             const SZrTypeValue *key,
                                             const SZrTypeValue *value) {
    SZrObject *object;
    const SZrObjectPrototype *prototype;
    SZrHashKeyValuePair *pair;
    TZrBool hasStringKey;

    ZR_ASSERT(state != ZR_NULL && receiver != ZR_NULL && key != ZR_NULL && value != ZR_NULL);
    if ((receiver->type != ZR_VALUE_TYPE_OBJECT && receiver->type != ZR_VALUE_TYPE_ARRAY) ||
        receiver->value.object == ZR_NULL || value->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
        state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZR_CAST(SZrObject *, receiver->value.object);
    if (!object_node_map_is_ready(object) || object->cachedHiddenItemsPair != ZR_NULL ||
        object->cachedHiddenItemsObject != ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = object->prototype;
    hasStringKey = (TZrBool)(key->type == ZR_VALUE_TYPE_STRING);
    if (ZR_VALUE_IS_TYPE_INT(key->type)) {
        TZrUInt64 index = key->value.nativeObject.nativeUInt64;

        if (object->internalType != ZR_OBJECT_INTERNAL_TYPE_ARRAY || prototype == ZR_NULL ||
            object->superArrayStorageMode != ZR_SUPER_ARRAY_STORAGE_MODE_NODE_CANONICAL ||
            index >= (TZrUInt64)object->nodeMap.elementCount) {
            return ZR_FALSE;
        }
        pair = object->nodeMap.buckets[ZR_HASH_MOD(index, object->nodeMap.capacity)];
        while (pair != ZR_NULL && (pair->key.value.nativeObject.nativeUInt64 != index ||
                                   pair->key.type != key->type)) {
            pair = pair->next;
        }
    } else if (hasStringKey && key->value.object != ZR_NULL && prototype == ZR_NULL &&
               object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT) {
        const SZrRawObject *name = key->value.object;

        prototype = state->global->basicTypeObjectPrototype[receiver->type];
        pair = object->nodeMap.buckets[ZR_HASH_MOD(name->hash, object->nodeMap.capacity)];
        while (pair != ZR_NULL && (pair->key.value.object != name || pair->key.type != ZR_VALUE_TYPE_STRING)) {
            pair = pair->next;
        }
    } else {
        return ZR_FALSE;
    }

    if (pair == ZR_NULL || pair->value.ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
        (prototype != ZR_NULL && prototype->indexContract.setByIndexFunction != ZR_NULL) ||
        !ZrCore_GcDomain_ValidateValueWrite(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), value) ||
        !ZrCore_GcDomain_TryExclusiveMutation(state->gcDomain)) {
        return ZR_FALSE;
    }
    /* A concurrent marker may be reading the entry. */
    if (state->global->garbageCollector->concurrentMajorActive) {
        ZrCore_GcDomain_MutationUnlock(state->gcDomain);
        return ZR_FALSE;
    }

    pair->value = *value;
    if (hasStringKey) {
        object_cache_string_lookup_pair_mru(object, pair);
    }
    object_bump_member_version(object);
    ZrCore_GcDomain_MutationUnlock(state->gcDomain);
    if (value->isGarbageCollectable) {
        ZrCore_Gc_WriteBarrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(object), &pair->value);
    }
    return ZR_TRUE;
}

TZrBool ZrCore_Object_SetByIndexUncheckedStackOperands(struct SZrState *state,
                                                       SZrTypeValue *receiver,
                                                       const SZrTypeValue *key,
                                                       const SZrTypeValue *value) {
    return object_set_by_index_unchecked_core(state, receiver, key, value, ZR_TRUE, ZR_FALSE);
}

TZrBool ZrCore_Object_TrySetByIndexReadonlyInlineFastStackOperands(struct SZrState *state,
                                                                   SZrTypeValue *receiver,
                                                                   const SZrTypeValue *key,
                                                                   const SZrTypeValue *value) {
    return object_try_set_by_index_readonly_inline_fast_stack_operands(state, receiver, key, value);
}

TZrBool ZrCore_Object_IterInit(struct SZrState *state,
                               SZrTypeValue *iterableValue,
                               SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    SZrTypeValue indexValue;
    SZrTypeValue currentValue;
    SZrTypeValue currentValidValue;

    if (state == ZR_NULL || iterableValue == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    if (iterableValue->type != ZR_VALUE_TYPE_ARRAY && iterableValue->type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_FALSE;
    }

    prototype = object_value_resolve_prototype(state, iterableValue);
    if (iterableValue->type != ZR_VALUE_TYPE_ARRAY &&
        prototype != ZR_NULL &&
        prototype->iterableContract.iterInitFunction != ZR_NULL) {
        if (ZrCore_Object_CallFunctionWithReceiver(state,
                                                   prototype->iterableContract.iterInitFunction,
                                                   iterableValue,
                                                   ZR_NULL,
                                                   0,
                                                   result)) {
            return ZR_TRUE;
        }
    }

    if (iterableValue->type != ZR_VALUE_TYPE_ARRAY) {
        return ZR_FALSE;
    }

    iteratorObject = ZrCore_Object_New(state, ZR_NULL);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCore_Object_Init(state, iteratorObject);

    ZrCore_Value_InitAsInt(state, &indexValue, -1);
    ZrCore_Value_ResetAsNull(&currentValue);
    ZrCore_Value_InitAsBool(state, &currentValidValue, ZR_FALSE);

    if (!object_hidden_set(state, iteratorObject, "__zr_iter_source", iterableValue) ||
        !object_hidden_set(state, iteratorObject, "__zr_iter_index", &indexValue) ||
        !object_hidden_set(state, iteratorObject, "__zr_iter_current", &currentValue) ||
        !object_hidden_set(state, iteratorObject, "__zr_iter_has_current", &currentValidValue)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsRawObject(state, result, ZR_CAST_RAW_OBJECT_AS_SUPER(iteratorObject));
    result->type = ZR_VALUE_TYPE_OBJECT;
    return ZR_TRUE;
}

TZrBool ZrCore_Object_IterMoveNext(struct SZrState *state,
                                   SZrTypeValue *iteratorValue,
                                   SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    SZrTypeValue sourceValue;
    SZrTypeValue indexValue;
    SZrTypeValue nextIndexValue;
    SZrTypeValue currentValue;
    SZrTypeValue elementValue;
    SZrTypeValue hasCurrentValue;
    const SZrTypeValue *resolvedValue;
    SZrObject *sourceObject;
    TZrBool fastMoved = ZR_FALSE;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }
    prototype = object_value_resolve_prototype(state, iteratorValue);
    if (prototype != ZR_NULL && prototype->iteratorContract.moveNextFunction != ZR_NULL) {
        if (object_try_move_next_cached_array_iterator(state, iteratorObject, &fastMoved)) {
            ZrCore_Value_InitAsBool(state, result, fastMoved);
            return ZR_TRUE;
        }

        if (ZrCore_Object_CallFunctionWithReceiver(state,
                                                   prototype->iteratorContract.moveNextFunction,
                                                   iteratorValue,
                                                   ZR_NULL,
                                                   0,
                                                   result)) {
            return ZR_TRUE;
        }
    }

    if (!object_hidden_get(state, iteratorObject, "__zr_iter_source", &sourceValue) ||
        !object_hidden_get(state, iteratorObject, "__zr_iter_index", &indexValue)) {
        return ZR_FALSE;
    }

    if (sourceValue.type != ZR_VALUE_TYPE_ARRAY && sourceValue.type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsInt(state, &nextIndexValue, indexValue.value.nativeObject.nativeInt64 + 1);
    sourceObject = ZR_CAST_OBJECT(state, sourceValue.value.object);
    if (sourceObject->inlineArrayElementByteSize != 0u) {
        ZrCore_Value_ResetAsNull(&elementValue);
        resolvedValue = ZrCore_Object_GetInlineArrayElement(
                                state, sourceObject, nextIndexValue.value.nativeObject.nativeInt64, &elementValue)
                                ? &elementValue
                                : ZR_NULL;
    } else {
        resolvedValue = ZrCore_Object_GetValue(state, sourceObject, &nextIndexValue);
    }
    if (resolvedValue == ZR_NULL) {
        ZrCore_Value_ResetAsNull(&currentValue);
        ZrCore_Value_InitAsBool(state, &hasCurrentValue, ZR_FALSE);
        object_hidden_set(state, iteratorObject, "__zr_iter_current", &currentValue);
        object_hidden_set(state, iteratorObject, "__zr_iter_has_current", &hasCurrentValue);
        ZrCore_Value_InitAsBool(state, result, ZR_FALSE);
        return ZR_TRUE;
    }

    // Value copy is ownership-aware, so the destination must be initialized first.
    ZrCore_Value_ResetAsNull(&currentValue);
    ZrCore_Value_Copy(state, &currentValue, resolvedValue);
    ZrCore_Value_InitAsBool(state, &hasCurrentValue, ZR_TRUE);
    object_hidden_set(state, iteratorObject, "__zr_iter_index", &nextIndexValue);
    object_hidden_set(state, iteratorObject, "__zr_iter_current", &currentValue);
    object_hidden_set(state, iteratorObject, "__zr_iter_has_current", &hasCurrentValue);
    ZrCore_Value_InitAsBool(state, result, ZR_TRUE);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_TryIterMoveNextCachedRawIntArrayFast(struct SZrState *state,
                                                           const SZrTypeValue *iteratorValue,
                                                           SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    TZrBool moved = ZR_FALSE;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT || iteratorValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = iteratorObject->prototype;
    if (prototype == ZR_NULL || prototype->iteratorContract.moveNextFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!object_try_move_next_cached_raw_int_array_iterator(state, iteratorObject, &moved)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsBool(state, result, moved);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_TryIterMoveNextCachedArrayFast(struct SZrState *state,
                                                     const SZrTypeValue *iteratorValue,
                                                     SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    TZrBool moved = ZR_FALSE;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT || iteratorValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = iteratorObject->prototype;
    if (prototype == ZR_NULL || prototype->iteratorContract.moveNextFunction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (!object_try_move_next_cached_array_iterator(state, iteratorObject, &moved)) {
        return ZR_FALSE;
    }

    ZrCore_Value_InitAsBool(state, result, moved);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_TryIterCurrentCachedMemberFast(struct SZrState *state,
                                                     const SZrTypeValue *iteratorValue,
                                                     SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    const SZrTypeValue *cachedCurrent;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT || iteratorValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = iteratorObject->prototype;
    if (prototype == ZR_NULL ||
        prototype->iteratorContract.currentFunction != ZR_NULL ||
        prototype->iteratorContract.currentMemberName == ZR_NULL) {
        return ZR_FALSE;
    }

    cachedCurrent = object_try_get_cached_iterator_current_value(state,
                                                                 iteratorObject,
                                                                 prototype->iteratorContract.currentMemberName);
    if (cachedCurrent == ZR_NULL) {
        return ZR_FALSE;
    }

    object_copy_value_profiled(state, result, cachedCurrent);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_TryIterCurrentCachedMemberFastStackResult(struct SZrState *state,
                                                                const SZrTypeValue *iteratorValue,
                                                                SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    const SZrTypeValue *cachedCurrent;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT || iteratorValue->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    prototype = iteratorObject->prototype;
    if (prototype == ZR_NULL ||
        prototype->iteratorContract.currentFunction != ZR_NULL ||
        prototype->iteratorContract.currentMemberName == ZR_NULL) {
        return ZR_FALSE;
    }

    cachedCurrent = object_try_get_cached_iterator_current_value(state,
                                                                 iteratorObject,
                                                                 prototype->iteratorContract.currentMemberName);
    if (cachedCurrent == ZR_NULL) {
        return ZR_FALSE;
    }

    object_copy_value_to_transient_result_profiled(state, result, cachedCurrent);
    return ZR_TRUE;
}

TZrBool ZrCore_Object_IterCurrent(struct SZrState *state,
                                  SZrTypeValue *iteratorValue,
                                  SZrTypeValue *result) {
    SZrObject *iteratorObject;
    SZrObjectPrototype *prototype;
    SZrTypeValue currentValue;

    if (state == ZR_NULL || iteratorValue == ZR_NULL || result == ZR_NULL ||
        iteratorValue->type != ZR_VALUE_TYPE_OBJECT) {
        return ZR_FALSE;
    }

    iteratorObject = ZR_CAST_OBJECT(state, iteratorValue->value.object);
    if (iteratorObject == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZrCore_Object_TryIterCurrentCachedMemberFast(state, iteratorValue, result)) {
        return ZR_TRUE;
    }

    prototype = object_value_resolve_prototype(state, iteratorValue);
    if (prototype != ZR_NULL) {
        if (prototype->iteratorContract.currentFunction != ZR_NULL) {
            if (ZrCore_Object_CallFunctionWithReceiver(state,
                                                       prototype->iteratorContract.currentFunction,
                                                       iteratorValue,
                                                       ZR_NULL,
                                                       0,
                                                       result)) {
                return ZR_TRUE;
            }
        }

        if (prototype->iteratorContract.currentMemberName != ZR_NULL) {
            const SZrTypeValue *cachedCurrent =
                    object_try_get_cached_iterator_current_value(state,
                                                                 iteratorObject,
                                                                 prototype->iteratorContract.currentMemberName);
            if (cachedCurrent != ZR_NULL) {
                object_copy_value_profiled(state, result, cachedCurrent);
                return ZR_TRUE;
            }

            if (ZrCore_Object_GetMember(state,
                                        iteratorValue,
                                        prototype->iteratorContract.currentMemberName,
                                        result)) {
                return ZR_TRUE;
            }
        }
    }

    if (!object_hidden_get(state, iteratorObject, "__zr_iter_current", &currentValue)) {
        return ZR_FALSE;
    }

    ZrCore_Value_Copy(state, result, &currentValue);
    return ZR_TRUE;
}

void ZrCore_ObjectPrototype_SetIndexContract(SZrObjectPrototype *prototype,
                                             const SZrIndexContract *contract) {
    if (prototype == ZR_NULL) {
        return;
    }

    if (contract == ZR_NULL) {
        memset(&prototype->indexContract, 0, sizeof(prototype->indexContract));
        return;
    }

    prototype->indexContract = *contract;
    prototype->indexContract.getByIndexKnownNativeCallable = ZR_NULL;
    prototype->indexContract.setByIndexKnownNativeCallable = ZR_NULL;
    prototype->indexContract.getByIndexKnownNativeFunction = ZR_NULL;
    prototype->indexContract.setByIndexKnownNativeFunction = ZR_NULL;
    memset(&prototype->indexContract.getByIndexKnownNativeDirectDispatch,
           0,
           sizeof(prototype->indexContract.getByIndexKnownNativeDirectDispatch));
    memset(&prototype->indexContract.setByIndexKnownNativeDirectDispatch,
           0,
           sizeof(prototype->indexContract.setByIndexKnownNativeDirectDispatch));
}

void ZrCore_ObjectPrototype_SetIterableContract(SZrObjectPrototype *prototype,
                                                const SZrIterableContract *contract) {
    if (prototype == ZR_NULL) {
        return;
    }

    if (contract == ZR_NULL) {
        memset(&prototype->iterableContract, 0, sizeof(prototype->iterableContract));
        return;
    }

    prototype->iterableContract = *contract;
}

void ZrCore_ObjectPrototype_SetIteratorContract(SZrObjectPrototype *prototype,
                                                const SZrIteratorContract *contract) {
    if (prototype == ZR_NULL) {
        return;
    }

    if (contract == ZR_NULL) {
        memset(&prototype->iteratorContract, 0, sizeof(prototype->iteratorContract));
        return;
    }

    prototype->iteratorContract = *contract;
}

void ZrCore_ObjectPrototype_AddProtocol(SZrObjectPrototype *prototype, EZrProtocolId protocolId) {
    if (prototype == ZR_NULL || protocolId <= ZR_PROTOCOL_ID_NONE) {
        return;
    }

    prototype->protocolMask |= ZR_PROTOCOL_BIT(protocolId);
}

TZrBool ZrCore_ObjectPrototype_ImplementsProtocol(SZrObjectPrototype *prototype, EZrProtocolId protocolId) {
    if (prototype == ZR_NULL || protocolId <= ZR_PROTOCOL_ID_NONE) {
        return ZR_FALSE;
    }

    return (prototype->protocolMask & ZR_PROTOCOL_BIT(protocolId)) != 0;
}

TZrBool ZrCore_Object_IsInstanceOfPrototype(SZrObject *object, SZrObjectPrototype *prototype) {
    SZrObjectPrototype *currentPrototype;

    if (object == ZR_NULL || prototype == ZR_NULL) {
        return ZR_FALSE;
    }

    currentPrototype = object->prototype;
    while (currentPrototype != ZR_NULL) {
        if (currentPrototype == prototype) {
            return ZR_TRUE;
        }
        currentPrototype = currentPrototype->superPrototype;
    }

    return ZR_FALSE;
}
