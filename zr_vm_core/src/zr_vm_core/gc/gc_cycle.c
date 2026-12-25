//
// GC cycle, phase-transition, and scheduling helpers.
//

#include "gc/gc_internal.h"
#include "zr_vm_core/profile.h"
#include "gc/gc_domain_internal.h"

#include <stdio.h>
#include <stdlib.h>

#include "zr_vm_common/zr_aot_abi.h"
#include "zr_vm_common/zr_runtime_sentinel_conf.h"

/* No GC allocation while recording the stopped-world rewrite set. Failure
 * keeps the old checked heap walk for this collection. */
void garbage_collector_minor_record_rewrite(SZrGlobalState *global, SZrRawObject *object) {
    SZrGarbageCollector *collector = global->garbageCollector;
    if (!garbage_collector_minor_collection_is_active_fast(collector) || collector->minorRewriteOverflow) return;
    if (collector->minorRewriteCount == collector->minorRewriteCapacity) {
        if (collector->minorRewriteCapacity > ZR_MAX_SIZE / (2u * sizeof(SZrRawObject *))) {
            collector->minorRewriteOverflow = ZR_TRUE;
            return;
        }
        TZrSize capacity = collector->minorRewriteCapacity ? collector->minorRewriteCapacity * 2u : 256u;
        SZrRawObject **items = ZrCore_Memory_Allocate(global, collector->minorRewriteObjects,
                collector->minorRewriteCapacity * sizeof(*items), capacity * sizeof(*items), ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (items == ZR_NULL) { collector->minorRewriteOverflow = ZR_TRUE; return; }
        collector->minorRewriteObjects = items;
        collector->minorRewriteCapacity = capacity;
    }
    collector->minorRewriteObjects[collector->minorRewriteCount++] = object;
}

static TZrUInt64 garbage_collector_young_bytes(SZrGarbageCollector *collector) {
    TZrUInt64 bytes = 0u;
    for (TZrSize i = 0u; i < collector->regionCount; ++i)
        if (collector->regions[i].kind == ZR_GARBAGE_COLLECT_REGION_KIND_EDEN ||
            collector->regions[i].kind == ZR_GARBAGE_COLLECT_REGION_KIND_SURVIVOR)
            bytes += collector->regions[i].usedBytes;
    return bytes;
}

static TZrUInt64 garbage_collector_nursery_target(SZrGarbageCollector *collector) {
    TZrUInt64 target = collector->youngRegionSize * collector->youngRegionCountTarget;
    if (target < 65536u) target = 65536u;
    if (collector->minorNurseryCapBytes != 0u && collector->minorNurseryCapBytes < target)
        target = collector->minorNurseryCapBytes;
    return target;
}

/* Partition only the new/surviving prefix. New old/pinned allocations may
 * also appear there; moving them into the suffix costs once per allocation. */
static void garbage_collector_consolidate_minor_prefix(SZrGarbageCollector *collector) {
    SZrRawObject *young = ZR_NULL, **youngTail = &young;
    SZrRawObject *old = collector->minorOldBoundary;
    SZrRawObject *object = collector->gcObjectList;
    while (object != collector->minorOldBoundary && object != ZR_NULL) {
        SZrRawObject *next = object->next;
        if (object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE) {
            *youngTail = object;
            youngTail = &object->next;
        } else {
            object->next = old;
            old = object;
        }
        object = next;
    }
    *youngTail = old;
    collector->gcObjectList = young;
    collector->minorOldBoundary = old;
#ifdef ZR_DEBUG
    for (SZrRawObject *check = old; check != ZR_NULL; check = check->next)
        ZR_ASSERT(check->garbageCollectMark.storageKind != ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE);
#endif
}

static TZrBool garbage_collector_trace_rewrite_slots_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        enabled = getenv("ZR_VM_TRACE_GC_REWRITE_SLOTS") != ZR_NULL ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static TZrBool garbage_collector_trace_callsite_sanitize_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        enabled = getenv("ZR_VM_TRACE_GC_CALLSITE_SANITIZE") != ZR_NULL ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

TZrBool garbage_collector_callsite_sanitize_tracing_enabled(void) {
    return garbage_collector_trace_callsite_sanitize_enabled();
}

static const TZrChar *garbage_collector_trace_function_name(const SZrFunction *function);

static const TZrChar *garbage_collector_callsite_cache_kind_name(TZrUInt32 kind) {
    switch ((EZrFunctionCallSiteCacheKind)kind) {
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET:
            return "META_GET";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET:
            return "META_SET";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET_STATIC:
            return "META_GET_STATIC";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET_STATIC:
            return "META_SET_STATIC";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL:
            return "META_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_CALL: return "DYN_MEMBER_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_TAIL_CALL: return "DYN_MEMBER_TAIL_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_MEMBER_CALL_SPREAD: return "DYN_MEMBER_CALL_SPREAD";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_CALL:
            return "DYN_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_META_TAIL_CALL:
            return "META_TAIL_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_TAIL_CALL:
            return "DYN_TAIL_CALL";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET:
            return "MEMBER_GET";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET:
            return "MEMBER_SET";
        case ZR_FUNCTION_CALLSITE_CACHE_KIND_NONE:
        default:
            return "NONE";
    }
}

#define ZR_GC_CALLSITE_TRACE_WRITE_TABLE_CAPACITY ((TZrUInt32)256u)

typedef struct SZrGcCallsitePicWriteTrace {
    const SZrFunction *function;
    TZrUInt32 cacheIndex;
    TZrUInt32 slotIndex;
    TZrUInt32 sequence;
    const TZrChar *writer;
    const TZrChar *action;
    TZrUInt32 picSlotCount;
    TZrUInt32 picNextInsertIndex;
    const void *receiver;
    const void *receiverObject;
    const void *owner;
    const void *memberName;
    const void *target;
} SZrGcCallsitePicWriteTrace;

static SZrGcCallsitePicWriteTrace g_gc_callsite_pic_write_traces[ZR_GC_CALLSITE_TRACE_WRITE_TABLE_CAPACITY];
static TZrUInt32 g_gc_callsite_pic_write_trace_count = 0;
static TZrUInt32 g_gc_callsite_pic_write_trace_sequence = 0;

static SZrGcCallsitePicWriteTrace *garbage_collector_find_callsite_pic_write_trace(const SZrFunction *function,
                                                                                    TZrUInt32 cacheIndex,
                                                                                    TZrUInt32 slotIndex) {
    for (TZrUInt32 index = 0; index < g_gc_callsite_pic_write_trace_count; index++) {
        SZrGcCallsitePicWriteTrace *trace = &g_gc_callsite_pic_write_traces[index];

        if (trace->function == function && trace->cacheIndex == cacheIndex && trace->slotIndex == slotIndex) {
            return trace;
        }
    }

    return ZR_NULL;
}

static void garbage_collector_trace_last_callsite_cache_write(const SZrFunction *function,
                                                              TZrUInt32 cacheIndex,
                                                              const TZrChar *phase,
                                                              const TZrChar *event,
                                                              TZrUInt32 slotIndex) {
    const SZrGcCallsitePicWriteTrace *trace;

    if (!garbage_collector_trace_callsite_sanitize_enabled()) {
        return;
    }

    trace = garbage_collector_find_callsite_pic_write_trace(function, cacheIndex, slotIndex);
    if (trace == ZR_NULL) {
        fprintf(stderr,
                "[gc-callsite-sanitize] phase=%s event=%s function=%p name=%s cacheIndex=%u slotIndex=%u lastWrite=missing\n",
                phase != ZR_NULL ? phase : "unknown",
                event != ZR_NULL ? event : "unknown",
                (const void *)function,
                garbage_collector_trace_function_name(function),
                (unsigned int)cacheIndex,
                (unsigned int)slotIndex);
        return;
    }

    fprintf(stderr,
            "[gc-callsite-sanitize] phase=%s event=%s function=%p name=%s cacheIndex=%u slotIndex=%u "
            "lastWriteSequence=%u writer=%s action=%s picSlotCount=%u picNextInsertIndex=%u "
            "receiver=%p receiverObject=%p owner=%p memberName=%p target=%p\n",
            phase != ZR_NULL ? phase : "unknown",
            event != ZR_NULL ? event : "unknown",
            (const void *)function,
            garbage_collector_trace_function_name(function),
            (unsigned int)cacheIndex,
            (unsigned int)slotIndex,
            (unsigned int)trace->sequence,
            trace->writer != ZR_NULL ? trace->writer : "unknown",
            trace->action != ZR_NULL ? trace->action : "unknown",
            (unsigned int)trace->picSlotCount,
            (unsigned int)trace->picNextInsertIndex,
            trace->receiver,
            trace->receiverObject,
            trace->owner,
            trace->memberName,
            trace->target);
}

static const TZrChar *garbage_collector_trace_function_name(const SZrFunction *function) {
    if (function == ZR_NULL || function->functionName == ZR_NULL) {
        return "<anonymous>";
    }

    return ZrCore_String_GetNativeString(function->functionName);
}

static void garbage_collector_trace_callsite_cache_entry(const SZrFunction *function,
                                                         TZrUInt32 cacheIndex,
                                                         const TZrChar *phase,
                                                         const TZrChar *event,
                                                         const SZrFunctionCallSiteCacheEntry *cacheEntry) {
    if (!garbage_collector_trace_callsite_sanitize_enabled() || cacheEntry == ZR_NULL) {
        return;
    }

    fprintf(stderr,
            "[gc-callsite-sanitize] phase=%s event=%s function=%p name=%s cacheIndex=%u kind=%s instructionIndex=%u "
            "memberEntryIndex=%u argumentCount=%u picSlotCount=%u picNextInsertIndex=%u\n",
            phase != ZR_NULL ? phase : "unknown",
            event != ZR_NULL ? event : "unknown",
            (const void *)function,
            garbage_collector_trace_function_name(function),
            (unsigned int)cacheIndex,
            garbage_collector_callsite_cache_kind_name(cacheEntry->kind),
            (unsigned int)cacheEntry->instructionIndex,
            (unsigned int)cacheEntry->memberEntryIndex,
            (unsigned int)cacheEntry->argumentCount,
            (unsigned int)cacheEntry->picSlotCount,
            (unsigned int)cacheEntry->picNextInsertIndex);
}

static void garbage_collector_trace_callsite_cache_slot(const SZrFunction *function,
                                                        TZrUInt32 cacheIndex,
                                                        const TZrChar *phase,
                                                        const TZrChar *event,
                                                        const SZrFunctionCallSiteCacheEntry *cacheEntry,
                                                        TZrUInt32 slotIndex,
                                                        const SZrFunctionCallSitePicSlot *slot) {
    if (!garbage_collector_trace_callsite_sanitize_enabled() || cacheEntry == ZR_NULL || slot == ZR_NULL) {
        return;
    }

    fprintf(stderr,
            "[gc-callsite-sanitize] phase=%s event=%s function=%p name=%s cacheIndex=%u kind=%s instructionIndex=%u "
            "slotIndex=%u receiver=%p receiverObject=%p owner=%p memberName=%p target=%p receiverVersion=%u ownerVersion=%u descriptorIndex=%u "
            "isStatic=%u picSlotCount=%u picNextInsertIndex=%u\n",
            phase != ZR_NULL ? phase : "unknown",
            event != ZR_NULL ? event : "unknown",
            (const void *)function,
            garbage_collector_trace_function_name(function),
            (unsigned int)cacheIndex,
            garbage_collector_callsite_cache_kind_name(cacheEntry->kind),
            (unsigned int)cacheEntry->instructionIndex,
            (unsigned int)slotIndex,
            (const void *)slot->cachedReceiverPrototype,
            (const void *)slot->cachedReceiverObject,
            (const void *)slot->cachedOwnerPrototype,
            (const void *)slot->cachedMemberName,
            (const void *)slot->cachedFunction,
            (unsigned int)slot->cachedReceiverVersion,
            (unsigned int)slot->cachedOwnerVersion,
            (unsigned int)slot->cachedDescriptorIndex,
            (unsigned int)slot->cachedIsStatic,
            (unsigned int)cacheEntry->picSlotCount,
            (unsigned int)cacheEntry->picNextInsertIndex);
}

void garbage_collector_record_callsite_cache_pic_write(const SZrFunction *function,
                                                       TZrUInt32 cacheIndex,
                                                       TZrUInt32 slotIndex,
                                                       const TZrChar *writer,
                                                       const TZrChar *action,
                                                       const SZrFunctionCallSiteCacheEntry *cacheEntry,
                                                       const SZrFunctionCallSitePicSlot *slot) {
    SZrGcCallsitePicWriteTrace *trace;

    if (!garbage_collector_trace_callsite_sanitize_enabled() || cacheEntry == ZR_NULL || slot == ZR_NULL) {
        return;
    }

    trace = garbage_collector_find_callsite_pic_write_trace(function, cacheIndex, slotIndex);
    if (trace == ZR_NULL) {
        if (g_gc_callsite_pic_write_trace_count < ZR_GC_CALLSITE_TRACE_WRITE_TABLE_CAPACITY) {
            trace = &g_gc_callsite_pic_write_traces[g_gc_callsite_pic_write_trace_count++];
        } else {
            trace = &g_gc_callsite_pic_write_traces[g_gc_callsite_pic_write_trace_sequence %
                                                    ZR_GC_CALLSITE_TRACE_WRITE_TABLE_CAPACITY];
        }
    }

    trace->function = function;
    trace->cacheIndex = cacheIndex;
    trace->slotIndex = slotIndex;
    trace->sequence = ++g_gc_callsite_pic_write_trace_sequence;
    trace->writer = writer;
    trace->action = action;
    trace->picSlotCount = cacheEntry->picSlotCount;
    trace->picNextInsertIndex = cacheEntry->picNextInsertIndex;
    trace->receiver = slot->cachedReceiverPrototype;
    trace->receiverObject = slot->cachedReceiverObject;
    trace->owner = slot->cachedOwnerPrototype;
    trace->memberName = slot->cachedMemberName;
    trace->target = slot->cachedFunction;
}

static void garbage_collector_trace_rewrite_function_slot(const TZrChar *slotKind,
                                                          const SZrFunction *ownerFunction,
                                                          const SZrFunction *targetFunction) {
    if (!garbage_collector_trace_rewrite_slots_enabled()) {
        return;
    }

    fprintf(stderr,
            "[gc-rewrite-slot] kind=%s owner=%p target=%p\n",
            slotKind != ZR_NULL ? slotKind : "unknown",
            (const void *)ownerFunction,
            (const void *)targetFunction);
}

static TZrBool garbage_collector_raw_heap_pointer_plausible_for_gc_slot(TZrPtr pointer) {
    if (pointer < (TZrPtr)(TZrSize)ZR_RUNTIME_INVALID_POINTER_GUARD_LOW_BOUND) {
        return ZR_FALSE;
    }
#if defined(ZR_RUNTIME_LIKELY_USER_POINTER_MAX_INCLUSIVE)
    if (pointer > ZR_RUNTIME_LIKELY_USER_POINTER_MAX_INCLUSIVE) {
        return ZR_FALSE;
    }
#endif
    if ((((TZrNativePtr)pointer) & (TZrNativePtr)(sizeof(TZrPtr) - 1u)) != 0) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool garbage_collector_callsite_pic_slot_triple_plausible(const SZrFunctionCallSitePicSlot *picSlot) {
    const TZrPtr pointers[5] = {(TZrPtr)picSlot->cachedReceiverPrototype,
                                (TZrPtr)picSlot->cachedReceiverObject,
                                (TZrPtr)picSlot->cachedOwnerPrototype,
                                (TZrPtr)picSlot->cachedMemberName,
                                (TZrPtr)picSlot->cachedFunction};
    TZrSize index;

    for (index = 0; index < 5u; index++) {
        TZrPtr candidate = pointers[index];

        if (candidate == (TZrPtr)0) {
            continue;
        }
        if (!garbage_collector_raw_heap_pointer_plausible_for_gc_slot(candidate)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

void garbage_collector_sanitize_callsite_cache_pic(const SZrFunction *function,
                                                   TZrUInt32 cacheIndex,
                                                   const TZrChar *phase,
                                                   SZrFunctionCallSiteCacheEntry *cacheEntry) {
    TZrUInt32 slotIndex;
    TZrUInt32 limit;

    if (cacheEntry == ZR_NULL) {
        return;
    }
    if (cacheEntry->picSlotCount > ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
        /*
         * TODO: Root-cause corrupt picSlotCount (observed as garbage with cap still scanning picSlots);
         * clearing avoids mark/rewrite treating uninitialized picSlots as live pointers during full GC.
         */
        garbage_collector_trace_callsite_cache_entry(function, cacheIndex, phase, "corrupt-slot-count", cacheEntry);
        for (slotIndex = 0; slotIndex < ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY; slotIndex++) {
            garbage_collector_trace_callsite_cache_slot(function,
                                                        cacheIndex,
                                                        phase,
                                                        "corrupt-slot-snapshot",
                                                        cacheEntry,
                                                        slotIndex,
                                                        &cacheEntry->picSlots[slotIndex]);
            garbage_collector_trace_last_callsite_cache_write(function,
                                                              cacheIndex,
                                                              phase,
                                                              "corrupt-slot-last-write",
                                                              slotIndex);
        }
        ZrCore_Memory_RawSet(cacheEntry->picSlots, 0, sizeof(cacheEntry->picSlots));
        cacheEntry->picSlotCount = 0;
        cacheEntry->picNextInsertIndex = 0;
        return;
    }
    limit = cacheEntry->picSlotCount;
    for (slotIndex = 0; slotIndex < limit; slotIndex++) {
        if (!garbage_collector_callsite_pic_slot_triple_plausible(&cacheEntry->picSlots[slotIndex])) {
            /*
             * TODO: Root-cause PIC slots holding non-heap patterns while picSlotCount stays within capacity
             * (native_numeric_pipeline full GC).
             */
            garbage_collector_trace_callsite_cache_entry(function, cacheIndex, phase, "bad-slot", cacheEntry);
            garbage_collector_trace_callsite_cache_slot(function,
                                                        cacheIndex,
                                                        phase,
                                                        "bad-slot-detail",
                                                        cacheEntry,
                                                        slotIndex,
                                                        &cacheEntry->picSlots[slotIndex]);
            garbage_collector_trace_last_callsite_cache_write(function,
                                                              cacheIndex,
                                                              phase,
                                                              "bad-slot-last-write",
                                                              slotIndex);
            ZrCore_Memory_RawSet(cacheEntry->picSlots, 0, sizeof(cacheEntry->picSlots));
            cacheEntry->picSlotCount = 0;
            cacheEntry->picNextInsertIndex = 0;
            return;
        }
    }
}

void garbage_collector_run_until_state(SZrState *state, EZrGarbageCollectRunningStatus targetState) {
    SZrGlobalState *global = state->global;
    TZrSize iterationCount = 0;
    const TZrSize maxIterations = ZR_GC_RUN_UNTIL_STATE_ITERATION_LIMIT;

    while (global->garbageCollector->gcRunningStatus != targetState) {
        EZrGarbageCollectRunningStatus previous = global->garbageCollector->gcRunningStatus;
        if (++iterationCount > maxIterations) {
            global->garbageCollector->gcRunningStatus = targetState;
            global->garbageCollector->waitToScanObjectList = ZR_NULL;
            global->garbageCollector->waitToScanAgainObjectList = ZR_NULL;
            break;
        }

        /* The guard detects a stalled state machine, not a large valid heap. */
        if (garbage_collector_single_step(state) > 0u ||
            previous != global->garbageCollector->gcRunningStatus) iterationCount = 0u;
        if (global->garbageCollector->stopGcFlag) {
            break;
        }
    }
}

void garbage_collector_check_sizes(SZrState *state, SZrGlobalState *global) {
    TZrMemoryOffset actualMemories = 0;
    SZrGarbageCollector *collector = global->garbageCollector;

    ZR_UNUSED_PARAMETER(state);

    for (TZrSize regionIndex = 0; regionIndex < collector->regionCount; regionIndex++) {
        actualMemories += (TZrMemoryOffset)collector->regions[regionIndex].liveBytes;
    }

    TZrMemoryOffset estimatedMemories = global->garbageCollector->managedMemories;
    TZrMemoryOffset difference = actualMemories - estimatedMemories;
    TZrMemoryOffset driftTolerance = estimatedMemories / ZR_GC_MANAGED_MEMORY_DRIFT_TOLERANCE_DIVISOR;
    if (difference > driftTolerance || difference < -driftTolerance) {
        global->garbageCollector->managedMemories = actualMemories;
    }
}

static TZrUInt64 garbage_collector_old_live_bytes(const SZrGarbageCollector *collector) {
    TZrUInt64 bytes = 0u;
    for (TZrSize index = 0u; index < collector->regionCount; ++index) {
        const SZrGarbageCollectRegionDescriptor *region = &collector->regions[index];
        if (region->kind == ZR_GARBAGE_COLLECT_REGION_KIND_OLD ||
            region->kind == ZR_GARBAGE_COLLECT_REGION_KIND_PINNED ||
            region->kind == ZR_GARBAGE_COLLECT_REGION_KIND_LARGE) {
            if (region->liveBytes > (TZrUInt64)ZR_MAX_MEMORY_OFFSET - bytes)
                return (TZrUInt64)ZR_MAX_MEMORY_OFFSET;
            bytes += region->liveBytes;
        }
    }
    return bytes;
}

static TZrBool garbage_collector_object_is_live_in_minor(const SZrRawObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_REFERENCED ||
           object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_WAIT_TO_SCAN ||
           object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT;
}

static TZrBool garbage_collector_object_is_old_or_pinned_for_remembered(const SZrRawObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE ||
           object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_PINNED ||
           object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_LARGE_PERSISTENT ||
           object->garbageCollectMark.regionKind == ZR_GARBAGE_COLLECT_REGION_KIND_PERMANENT;
}

static TZrBool garbage_collector_raw_object_is_live_young(const SZrRawObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    return object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE &&
           object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_UNREFERENCED &&
           object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED;
}

static TZrBool garbage_collector_value_references_live_young(const SZrTypeValue *value) {
    return value != ZR_NULL && ZrCore_Value_IsGarbageCollectable((SZrTypeValue *)value) &&
           garbage_collector_raw_object_is_live_young(value->value.object);
}

static TZrBool garbage_collector_hash_set_references_live_young(const SZrHashSet *set) {
    if (set == ZR_NULL || !set->isValid || set->buckets == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrSize bucketIndex = 0; bucketIndex < set->capacity; bucketIndex++) {
        for (SZrHashKeyValuePair *pair = set->buckets[bucketIndex]; pair != ZR_NULL; pair = pair->next) {
            if (garbage_collector_value_references_live_young(&pair->key) ||
                garbage_collector_value_references_live_young(&pair->value)) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

static TZrBool garbage_collector_closure_references_live_young(SZrState *state, SZrRawObject *object) {
    if (state == ZR_NULL || object == ZR_NULL || object->type != ZR_RAW_OBJECT_TYPE_CLOSURE) {
        return ZR_FALSE;
    }

    if (object->isNative) {
        SZrClosureNative *closure = ZR_CAST_NATIVE_CLOSURE(state, object);

        if (closure == ZR_NULL) {
            return ZR_FALSE;
        }
        if (garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(closure->aotShimFunction))) {
            return ZR_TRUE;
        }
        for (TZrSize index = 0; index < closure->closureValueCount; index++) {
            if (garbage_collector_raw_object_is_live_young(ZrCore_ClosureNative_GetCaptureOwner(closure, index)) ||
                garbage_collector_value_references_live_young(closure->closureValuesExtend[index])) {
                return ZR_TRUE;
            }
        }
        return ZR_FALSE;
    }

    {
        SZrClosure *closure = ZR_CAST_VM_CLOSURE(state, object);

        if (closure == ZR_NULL) {
            return ZR_FALSE;
        }
        if (garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(closure->function))) {
            return ZR_TRUE;
        }
        for (TZrSize index = 0; index < closure->closureValueCount; index++) {
            if (garbage_collector_raw_object_is_live_young(
                        ZR_CAST_RAW_OBJECT_AS_SUPER(closure->closureValuesExtend[index]))) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE TZrBool garbage_collector_string_references_live_young(const SZrString *stringObject) {
    return stringObject != ZR_NULL &&
           garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(stringObject));
}

static ZR_FORCE_INLINE TZrBool garbage_collector_typed_type_ref_references_live_young(
        const SZrFunctionTypedTypeRef *typeRef) {
    return typeRef != ZR_NULL &&
           (garbage_collector_string_references_live_young(typeRef->typeName) ||
            garbage_collector_string_references_live_young(typeRef->elementTypeName));
}

static TZrBool garbage_collector_metadata_parameters_reference_live_young(
        const SZrFunctionMetadataParameter *parameters,
        TZrUInt32 parameterCount) {
    if (parameters == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0; index < parameterCount; index++) {
        const SZrFunctionMetadataParameter *parameter = &parameters[index];

        if (garbage_collector_string_references_live_young(parameter->name) ||
            garbage_collector_typed_type_ref_references_live_young(&parameter->type) ||
            (parameter->hasDefaultValue && garbage_collector_value_references_live_young(&parameter->defaultValue)) ||
            (parameter->hasDecoratorMetadata &&
             garbage_collector_value_references_live_young(&parameter->decoratorMetadataValue))) {
            return ZR_TRUE;
        }
        if (parameter->decoratorNames != ZR_NULL) {
            for (TZrUInt32 decoratorIndex = 0; decoratorIndex < parameter->decoratorCount; decoratorIndex++) {
                if (garbage_collector_string_references_live_young(parameter->decoratorNames[decoratorIndex])) {
                    return ZR_TRUE;
                }
            }
        }
    }

    return ZR_FALSE;
}

static TZrBool garbage_collector_function_callsite_caches_reference_live_young(const SZrFunction *function) {
    if (function == ZR_NULL || function->callSiteCaches == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 cacheIndex = 0; cacheIndex < function->callSiteCacheLength; cacheIndex++) {
        const SZrFunctionCallSiteCacheEntry *cacheEntry = &function->callSiteCaches[cacheIndex];
        TZrUInt32 picLimit = cacheEntry->picSlotCount;

        if ((cacheEntry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM &&
             garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(cacheEntry->binding.target.vm.function))) ||
            garbage_collector_raw_object_is_live_young(cacheEntry->binding.target.callableObject)) return ZR_TRUE;

        if (picLimit > ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
            picLimit = ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY;
        }
        for (TZrUInt32 picIndex = 0; picIndex < picLimit; picIndex++) {
            const SZrFunctionCallSitePicSlot *slot = &cacheEntry->picSlots[picIndex];

            if (garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverPrototype)) ||
                garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedOwnerPrototype)) ||
                garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverObject)) ||
                garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedFunction)) ||
                garbage_collector_string_references_live_young(slot->cachedMemberName)) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

static TZrBool garbage_collector_function_references_live_young(SZrState *state, SZrRawObject *object) {
    SZrFunction *function;

    if (state == ZR_NULL || object == ZR_NULL || object->type != ZR_RAW_OBJECT_TYPE_FUNCTION) {
        return ZR_FALSE;
    }

    function = ZR_CAST_FUNCTION(state, object);
    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    if (garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(function->ownerFunction)) ||
        garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(function->prototypeContextFunction)) ||
        garbage_collector_string_references_live_young(function->functionName) ||
        garbage_collector_raw_object_is_live_young(ZR_CAST_RAW_OBJECT_AS_SUPER(function->cachedStatelessClosure)) ||
        garbage_collector_string_references_live_young(function->sourceCodeList) ||
        garbage_collector_string_references_live_young(function->sourceHash) ||
        (function->hasDecoratorMetadata && garbage_collector_value_references_live_young(&function->decoratorMetadataValue)) ||
        garbage_collector_function_callsite_caches_reference_live_young(function)) {
        return ZR_TRUE;
    }

    for (TZrUInt32 index = 0; index < function->closureValueLength; index++) {
        if (garbage_collector_string_references_live_young(function->closureValueList[index].name)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->constantValueLength; index++) {
        if (garbage_collector_value_references_live_young(&function->constantValueList[index])) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->catchClauseCount; index++) {
        if (garbage_collector_string_references_live_young(function->catchClauseList[index].typeName)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->childFunctionLength; index++) {
        if (function->childFunctionList[index].super.type == ZR_RAW_OBJECT_TYPE_FUNCTION &&
            garbage_collector_raw_object_is_live_young(&function->childFunctionList[index].super)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->localVariableLength; index++) {
        if (garbage_collector_string_references_live_young(function->localVariableList[index].name)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->exportedVariableLength; index++) {
        if (garbage_collector_string_references_live_young(function->exportedVariables[index].name)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->typedLocalBindingLength; index++) {
        if (garbage_collector_string_references_live_young(function->typedLocalBindings[index].name) ||
            garbage_collector_typed_type_ref_references_live_young(&function->typedLocalBindings[index].type)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->typedClosureBindingLength; index++) {
        if (garbage_collector_typed_type_ref_references_live_young(
                    &function->typedClosureBindings[index].type)) {
            return ZR_TRUE;
        }
    }
    for (TZrUInt32 index = 0; index < function->typedExportedSymbolLength; index++) {
        const SZrFunctionTypedExportSymbol *symbol = &function->typedExportedSymbols[index];

        if (garbage_collector_string_references_live_young(symbol->name) ||
            garbage_collector_typed_type_ref_references_live_young(&symbol->valueType)) {
            return ZR_TRUE;
        }
        if (symbol->parameterTypes != ZR_NULL) {
            for (TZrUInt32 parameterIndex = 0; parameterIndex < symbol->parameterCount; parameterIndex++) {
                if (garbage_collector_typed_type_ref_references_live_young(&symbol->parameterTypes[parameterIndex])) {
                    return ZR_TRUE;
                }
            }
        }
    }
    if (garbage_collector_string_references_live_young(function->moduleVersion) ||
        (function->hasCallableReturnType &&
         garbage_collector_typed_type_ref_references_live_young(&function->callableReturnType))) return ZR_TRUE;
    for (TZrUInt32 i = 0u; i < function->metadataStringHeapLength; ++i) {
        if (garbage_collector_string_references_live_young(function->metadataStringHeap[i].value)) return ZR_TRUE;
    }
    for (TZrUInt32 table = 0u; table < 2u; ++table) {
        const SZrMetadataTokenRecord *records = table == 0u
                ? function->metadataTokenRecords : function->moduleMetadataTokenRecords;
        TZrUInt32 count = table == 0u
                ? function->metadataTokenRecordLength : function->moduleMetadataTokenRecordLength;
        for (TZrUInt32 i = 0u; i < count; ++i) {
            if (garbage_collector_string_references_live_young(records[i].requestedModuleVersion) ||
                garbage_collector_string_references_live_young(records[i].minModuleVersionInclusive) ||
                garbage_collector_string_references_live_young(records[i].maxModuleVersionExclusive)) return ZR_TRUE;
        }
    }
    if (function->staticImports != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->staticImportLength; index++) {
            if (garbage_collector_string_references_live_young(function->staticImports[index])) {
                return ZR_TRUE;
            }
        }
    }
    if (function->moduleEntryEffects != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->moduleEntryEffectLength; index++) {
            if (garbage_collector_string_references_live_young(function->moduleEntryEffects[index].moduleName) ||
                garbage_collector_string_references_live_young(function->moduleEntryEffects[index].assemblyName) ||
                garbage_collector_string_references_live_young(function->moduleEntryEffects[index].symbolName) ||
                garbage_collector_string_references_live_young(function->moduleEntryEffects[index].requestedModuleVersion) ||
                garbage_collector_string_references_live_young(function->moduleEntryEffects[index].minModuleVersionInclusive) ||
                garbage_collector_string_references_live_young(function->moduleEntryEffects[index].maxModuleVersionExclusive)) {
                return ZR_TRUE;
            }
        }
    }
    if (function->exportedCallableSummaries != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->exportedCallableSummaryLength; index++) {
            const SZrFunctionCallableSummary *summary = &function->exportedCallableSummaries[index];

            if (garbage_collector_string_references_live_young(summary->name)) {
                return ZR_TRUE;
            }
            if (summary->effects != ZR_NULL) {
                for (TZrUInt32 effectIndex = 0; effectIndex < summary->effectCount; effectIndex++) {
                    if (garbage_collector_string_references_live_young(summary->effects[effectIndex].moduleName) ||
                        garbage_collector_string_references_live_young(summary->effects[effectIndex].assemblyName) ||
                        garbage_collector_string_references_live_young(summary->effects[effectIndex].symbolName) ||
                garbage_collector_string_references_live_young(summary->effects[effectIndex].requestedModuleVersion) ||
                garbage_collector_string_references_live_young(summary->effects[effectIndex].minModuleVersionInclusive) ||
                garbage_collector_string_references_live_young(summary->effects[effectIndex].maxModuleVersionExclusive)) {
                        return ZR_TRUE;
                    }
                }
            }
        }
    }
    if (function->topLevelCallableBindings != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->topLevelCallableBindingLength; index++) {
            if (garbage_collector_string_references_live_young(function->topLevelCallableBindings[index].name)) {
                return ZR_TRUE;
            }
        }
    }
    if (garbage_collector_metadata_parameters_reference_live_young(
                function->parameterMetadata, function->parameterMetadataCount)) {
        return ZR_TRUE;
    }
    for (TZrUInt32 index = 0; index < function->compileTimeVariableInfoLength; index++) {
        const SZrFunctionCompileTimeVariableInfo *info = &function->compileTimeVariableInfos[index];

        if (garbage_collector_string_references_live_young(info->name) ||
            garbage_collector_typed_type_ref_references_live_young(&info->type)) {
            return ZR_TRUE;
        }
        if (info->pathBindings != ZR_NULL) {
            for (TZrUInt32 bindingIndex = 0; bindingIndex < info->pathBindingCount; bindingIndex++) {
                if (garbage_collector_string_references_live_young(info->pathBindings[bindingIndex].path) ||
                    garbage_collector_string_references_live_young(info->pathBindings[bindingIndex].targetName)) {
                    return ZR_TRUE;
                }
            }
        }
    }
    for (TZrUInt32 index = 0; index < function->compileTimeFunctionInfoLength; index++) {
        const SZrFunctionCompileTimeFunctionInfo *info = &function->compileTimeFunctionInfos[index];

        if (garbage_collector_string_references_live_young(info->name) ||
            garbage_collector_typed_type_ref_references_live_young(&info->returnType) ||
            garbage_collector_metadata_parameters_reference_live_young(info->parameters, info->parameterCount)) {
            return ZR_TRUE;
        }
    }
    if (function->escapeBindings != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->escapeBindingLength; index++) {
            if (garbage_collector_string_references_live_young(function->escapeBindings[index].name)) {
                return ZR_TRUE;
            }
        }
    }
    if (function->decoratorNames != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->decoratorCount; index++) {
            if (garbage_collector_string_references_live_young(function->decoratorNames[index])) {
                return ZR_TRUE;
            }
        }
    }
    if (function->memberEntries != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->memberEntryLength; index++) {
            if (garbage_collector_string_references_live_young(function->memberEntries[index].symbol)) {
                return ZR_TRUE;
            }
        }
    }
    if (function->prototypeInstances != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->prototypeInstancesLength; index++) {
            if (garbage_collector_raw_object_is_live_young(
                        ZR_CAST_RAW_OBJECT_AS_SUPER(function->prototypeInstances[index]))) {
                return ZR_TRUE;
            }
        }
    }
    for (TZrUInt32 index = 0; index < function->semIrTypeTableLength; index++) {
        if (garbage_collector_typed_type_ref_references_live_young(&function->semIrTypeTable[index])) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool garbage_collector_native_data_references_live_young(SZrRawObject *object) {
    struct SZrNativeData *nativeData;

    if (object == ZR_NULL || object->type != ZR_RAW_OBJECT_TYPE_NATIVE_DATA) {
        return ZR_FALSE;
    }

    nativeData = ZR_CAST(struct SZrNativeData *, object);
    if (nativeData == ZR_NULL) {
        return ZR_FALSE;
    }
    if (object->scanMarkGcFunction != ZR_NULL) {
        return ZR_TRUE;
    }
    for (TZrUInt32 index = 0; index < nativeData->valueLength; index++) {
        if (garbage_collector_value_references_live_young(&nativeData->valueExtend[index])) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

typedef struct SZrGcExternalYoungReferenceCheck {
    TZrBool found;
} SZrGcExternalYoungReferenceCheck;

static void garbage_collector_check_external_value_for_live_young(
        SZrState *state,
        SZrTypeValue *value,
        TZrPtr userData) {
    SZrGcExternalYoungReferenceCheck *check =
            (SZrGcExternalYoungReferenceCheck *)userData;

    ZR_UNUSED_PARAMETER(state);
    if (check != ZR_NULL && !check->found &&
        garbage_collector_value_references_live_young(value)) {
        check->found = ZR_TRUE;
    }
}

static TZrBool garbage_collector_object_references_live_young(SZrState *state, SZrRawObject *object) {
    SZrGcExternalYoungReferenceCheck externalCheck = {0};

    if (state == ZR_NULL || object == ZR_NULL || !garbage_collector_object_can_hold_gc_references(object)) {
        return ZR_FALSE;
    }
    if (object->traceGcFunction != ZR_NULL) {
        object->traceGcFunction(
                state,
                object,
                garbage_collector_check_external_value_for_live_young,
                &externalCheck);
        if (externalCheck.found) {
            return ZR_TRUE;
        }
    }

    switch (object->type) {
        case ZR_RAW_OBJECT_TYPE_OBJECT:
        case ZR_RAW_OBJECT_TYPE_ARRAY: {
            SZrObject *runtimeObject = ZR_CAST_OBJECT(state, object);
            SZrRawObject *prototypeObject;
            SZrRawObject *hiddenItemsObject;

            if (runtimeObject == ZR_NULL) {
                return ZR_FALSE;
            }
            prototypeObject = runtimeObject->prototype != ZR_NULL
                                      ? ZR_CAST_RAW_OBJECT_AS_SUPER(runtimeObject->prototype)
                                      : ZR_NULL;
            hiddenItemsObject = runtimeObject->cachedHiddenItemsObject != ZR_NULL
                                        ? ZR_CAST_RAW_OBJECT_AS_SUPER(runtimeObject->cachedHiddenItemsObject)
                                        : ZR_NULL;
            if (garbage_collector_raw_object_is_live_young(prototypeObject) ||
                garbage_collector_raw_object_is_live_young(hiddenItemsObject) ||
                garbage_collector_hash_set_references_live_young(&runtimeObject->nodeMap)) {
                return ZR_TRUE;
            }
            if (runtimeObject->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
                SZrObjectModule *module = (SZrObjectModule *)runtimeObject;
                SZrRawObject *moduleNameObject = module->moduleName != ZR_NULL
                                                        ? ZR_CAST_RAW_OBJECT_AS_SUPER(module->moduleName)
                                                        : ZR_NULL;
                SZrRawObject *fullPathObject = module->fullPath != ZR_NULL
                                                      ? ZR_CAST_RAW_OBJECT_AS_SUPER(module->fullPath)
                                                      : ZR_NULL;

                return garbage_collector_raw_object_is_live_young(moduleNameObject) ||
                       garbage_collector_raw_object_is_live_young(fullPathObject) ||
                       garbage_collector_hash_set_references_live_young(&module->proNodeMap);
            }
            return ZR_FALSE;
        }
        case ZR_RAW_OBJECT_TYPE_CLOSURE:
            return garbage_collector_closure_references_live_young(state, object);
        case ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE: {
            SZrClosureValue *closureValue = ZR_CAST_VM_CLOSURE_VALUE(state, object);
            SZrTypeValue *value = closureValue != ZR_NULL ? ZrCore_ClosureValue_GetValue(closureValue) : ZR_NULL;

            return garbage_collector_value_references_live_young(value);
        }
        case ZR_RAW_OBJECT_TYPE_FUNCTION:
            return garbage_collector_function_references_live_young(state, object);
        case ZR_RAW_OBJECT_TYPE_THREAD:
            return ZR_TRUE;
        case ZR_RAW_OBJECT_TYPE_NATIVE_DATA:
            return garbage_collector_native_data_references_live_young(object);
        default:
            return ZR_FALSE;
    }
}

static void garbage_collector_prune_remembered_registry(SZrState *state) {
    SZrGarbageCollector *collector;
    TZrSize newCount = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return;
    }

    collector = state->global->garbageCollector;
    for (TZrSize index = 0; index < collector->rememberedObjectCount; index++) {
        SZrRawObject *object = collector->rememberedObjects[index];

        if (object == ZR_NULL ||
            !garbage_collector_object_is_old_or_pinned_for_remembered(object) ||
            garbage_collector_object_is_unreferenced_fast(collector, object) ||
            object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED ||
            !garbage_collector_object_references_live_young(state, object)) {
            if (object != ZR_NULL) {
                object->garbageCollectMark.rememberedRegistryIndex = ZR_MAX_SIZE;
            }
            continue;
        }

        collector->rememberedObjects[newCount] = object;
        object->garbageCollectMark.rememberedRegistryIndex = newCount;
        newCount++;
    }

    for (TZrSize index = newCount; index < collector->rememberedObjectCount; index++) {
        collector->rememberedObjects[index] = ZR_NULL;
    }

    collector->rememberedObjectCount = newCount;
    collector->statsSnapshot.rememberedObjectCount = (TZrUInt32)newCount;
}

static void garbage_collector_remember_promoted_minor_object(SZrState *state, SZrRawObject *object) {
    SZrGlobalState *global;
    SZrGarbageCollector *collector;

    if (state == ZR_NULL || object == ZR_NULL) {
        return;
    }

    global = state->global;
    if (global == ZR_NULL || global->garbageCollector == ZR_NULL) {
        return;
    }

    if (object->garbageCollectMark.storageKind != ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE &&
        object->garbageCollectMark.storageKind != ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_PINNED) {
        return;
    }
    if (!garbage_collector_object_can_hold_gc_references(object)) {
        return;
    }

    collector = global->garbageCollector;
    if (garbage_collector_remembered_registry_contains(collector, object)) {
        return;
    }

    if (!garbage_collector_ensure_remembered_registry_capacity(global, collector->rememberedObjectCount + 1u)) {
        return;
    }

    collector->rememberedObjects[collector->rememberedObjectCount] = object;
    object->garbageCollectMark.rememberedRegistryIndex = collector->rememberedObjectCount;
    collector->rememberedObjectCount++;
    collector->statsSnapshot.rememberedObjectCount = (TZrUInt32)collector->rememberedObjectCount;
}

static void garbage_collector_clear_forwarding_metadata(SZrGarbageCollector *collector) {
    SZrRawObject *object;

    if (collector == ZR_NULL) {
        return;
    }

    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        object->garbageCollectMark.forwardingAddress = ZR_NULL;
        object->garbageCollectMark.forwardingRefLocation = ZR_NULL;
        object = object->next;
    }
}

static void garbage_collector_begin_minor_scan_epoch(SZrGarbageCollector *collector) {
    SZrRawObject *object;

    if (collector == ZR_NULL) {
        return;
    }

    collector->minorCollectionEpoch++;
    if (collector->minorCollectionEpoch != 0u) {
        return;
    }

    collector->minorCollectionEpoch = 1u;
    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        object->garbageCollectMark.minorScanEpoch = 0u;
        object = object->next;
    }
}

static TZrSize garbage_collector_prepare_minor_collection(SZrState *state) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrSize work = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return 0;
    }

    collector = state->global->garbageCollector;
    collector->minorRewriteCount = 0u;
    collector->minorRewriteOverflow = ZR_FALSE;
    object = collector->gcObjectList;
    while (object != ZR_NULL && object != collector->minorOldBoundary) {
        object->garbageCollectMark.forwardingAddress = ZR_NULL;
        object->garbageCollectMark.forwardingRefLocation = ZR_NULL;
        if (object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE &&
            object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_UNREFERENCED &&
            object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED &&
            object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT) {
            object->garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED;
            object->garbageCollectMark.generation = collector->gcGeneration;
            work++;
        }

        object = object->next;
    }

    return work;
}

static TZrSize garbage_collector_mark_minor_root_object(SZrState *state, SZrRawObject *object) {
    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL || object == ZR_NULL) {
        return 0;
    }

    if (object->type >= ZR_RAW_OBJECT_TYPE_CLOSURE_ENUM_MAX ||
        object->type == ZR_RAW_OBJECT_TYPE_INVALID ||
        ZrCore_RawObject_IsReleased(object)) {
        return 0;
    }

    garbage_collector_mark_object(state, object);
    return 1;
}

static TZrSize garbage_collector_mark_minor_root_value(SZrState *state, SZrTypeValue *value) {
    if (value == ZR_NULL || !ZrCore_Value_IsGarbageCollectable(value) || value->value.object == ZR_NULL) {
        return 0;
    }

    garbage_collector_mark_value(state, value);
    return 1;
}

static TZrSize garbage_collector_restart_minor_collection(SZrState *state) {
    SZrGlobalState *global;
    SZrGarbageCollector *collector;
    TZrSize work = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return 0;
    }

    global = state->global;
    collector = global->garbageCollector;
    collector->waitToScanObjectList = ZR_NULL;
    collector->waitToScanAgainObjectList = ZR_NULL;
    collector->waitToReleaseObjectList = ZR_NULL;
    collector->releasedObjectList = ZR_NULL;
    collector->weakStringPruneActive = ZR_FALSE;
    collector->finalizerScanHead = collector->finalizerScanCursor = ZR_NULL;
    garbage_collector_prune_remembered_registry(state);
    garbage_collector_begin_minor_scan_epoch(collector);

    work += garbage_collector_prepare_minor_collection(state);
    /* Permanent objects are roots even when their former owners have died.
     * Their metadata can still contain young strings and must be scanned. */
    if (collector->permanentRootRegistryComplete) {
        for (TZrSize index = 0u; index < collector->permanentRootCount; ++index)
            work += garbage_collector_mark_minor_root_object(state, collector->permanentRoots[index]);
    } else {
        /* Registration OOM retains conservative root discovery. */
        for (SZrRawObject *object = collector->gcObjectList; object != ZR_NULL; object = object->next)
            if (object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT)
                work += garbage_collector_mark_minor_root_object(state, object);
    }
    work += garbage_collector_mark_minor_root_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(state));
    work += garbage_collector_mark_minor_root_value(state, &global->loadedModulesRegistry);
    work += garbage_collector_mark_minor_root_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->errorPrototype));
    work += garbage_collector_mark_minor_root_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->stackFramePrototype));
    if (global->hasUnhandledExceptionHandler) {
        work += garbage_collector_mark_minor_root_value(state, &global->unhandledExceptionHandler);
    }

    work += garbage_collector_mark_string_roots(state);
    work += garbage_collector_mark_ignored_roots(state);
    work += garbage_collector_mark_domain_roots(state);

    for (TZrSize i = 0; i < ZR_VALUE_TYPE_ENUM_MAX; i++) {
        work += garbage_collector_mark_minor_root_object(
                state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->basicTypeObjectPrototype[i]));
    }

    work += garbage_collector_mark_minor_root_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->mainThreadState));

    for (TZrSize rememberedIndex = 0; rememberedIndex < collector->rememberedObjectCount; rememberedIndex++) {
        work += garbage_collector_mark_minor_root_object(state, collector->rememberedObjects[rememberedIndex]);
    }

    return work;
}

static TZrBool garbage_collector_rewrite_value_if_forwarded(SZrTypeValue *value) {
    SZrRawObject *forwardedObject;

    if (value == ZR_NULL || !value->isGarbageCollectable || value->value.object == ZR_NULL) {
        return ZR_FALSE;
    }

    forwardedObject = (SZrRawObject *)value->value.object->garbageCollectMark.forwardingAddress;
    if (forwardedObject == ZR_NULL) {
        return ZR_FALSE;
    }

    value->value.object = forwardedObject;
    value->type = (EZrValueType)forwardedObject->type;
    value->isNative = forwardedObject->isNative;
    return ZR_TRUE;
}

static void garbage_collector_rewrite_raw_object_slot(SZrRawObject **slot) {
    if (slot == ZR_NULL || *slot == ZR_NULL) {
        return;
    }

    if ((*slot)->garbageCollectMark.forwardingAddress != ZR_NULL) {
        *slot = (SZrRawObject *)(*slot)->garbageCollectMark.forwardingAddress;
    }
}

static TZrSize garbage_collector_rewrite_raw_object_slot_counted(SZrRawObject **slot) {
    SZrRawObject *before;

    if (slot == ZR_NULL || *slot == ZR_NULL) {
        return 0;
    }

    before = *slot;
    garbage_collector_rewrite_raw_object_slot(slot);
    return *slot != before ? 1u : 0u;
}

static TZrSize garbage_collector_rewrite_raw_object_registry(SZrRawObject **items,
                                                             TZrSize count,
                                                             TZrBool isIgnoredRegistry) {
    TZrSize work = 0;
    TZrSize index;

    if (items == ZR_NULL) {
        return 0;
    }

    for (index = 0; index < count; index++) {
        SZrRawObject *before = items[index];

        garbage_collector_rewrite_raw_object_slot(&items[index]);
        if (items[index] != before) {
            work++;
        }
        if (items[index] != ZR_NULL) {
            if (isIgnoredRegistry) {
                items[index]->garbageCollectMark.ignoredRegistryIndex = index;
            } else {
                items[index]->garbageCollectMark.rememberedRegistryIndex = index;
            }
        }
    }

    return work;
}

static TZrSize garbage_collector_rewrite_domain_roots(SZrGcDomain *domain) {
    TZrSize work = 0u;

    if (domain == ZR_NULL || domain->roots == ZR_NULL) {
        return 0u;
    }
    ZrCore_GcDomain_Lock(domain);
    for (TZrSize index = 0u; index < domain->rootLength; index++) {
        SZrGcDomainRootSlot *slot = &domain->roots[index];
        SZrRawObject *before;

        if (slot->kind == ZR_GC_DOMAIN_ROOT_KIND_FREE || slot->target == ZR_NULL) {
            continue;
        }
        before = slot->target;
        garbage_collector_rewrite_raw_object_slot(&slot->target);
        if (slot->target != before) {
            work++;
        }
    }
    ZrCore_GcDomain_Unlock(domain);
    return work;
}

static TZrSize garbage_collector_rewrite_domain_mutators(SZrGcDomain *domain) {
    TZrSize work = 0u;

    if (domain == ZR_NULL) {
        return 0u;
    }
    ZrCore_GcDomain_Lock(domain);
    if (domain->attachedState != ZR_NULL) {
        SZrState *before = domain->attachedState;
        garbage_collector_rewrite_raw_object_slot(
                (SZrRawObject **)&domain->attachedState);
        if (before != domain->attachedState) {
            work++;
        }
    }
    for (TZrSize index = 0u; index < domain->mutatorLength; index++) {
        SZrState *before = domain->mutators[index].state;
        garbage_collector_rewrite_raw_object_slot(
                (SZrRawObject **)&domain->mutators[index].state);
        if (before != domain->mutators[index].state) {
            work++;
        }
    }
    ZrCore_GcDomain_Unlock(domain);
    return work;
}

static TZrSize garbage_collector_rewrite_hash_set(SZrHashSet *set) {
    TZrSize work = 0;

    if (set == ZR_NULL || !set->isValid || set->buckets == ZR_NULL || set->elementCount == 0u) {
        return 0;
    }

    for (TZrSize bucketIndex = 0; bucketIndex < set->capacity; bucketIndex++) {
        SZrHashKeyValuePair *pair = set->buckets[bucketIndex];

        while (pair != ZR_NULL) {
            if (garbage_collector_rewrite_value_if_forwarded(&pair->key)) {
                work++;
            }
            if (garbage_collector_rewrite_value_if_forwarded(&pair->value)) {
                work++;
            }
            pair = pair->next;
        }
    }

    return work;
}

static TZrSize garbage_collector_rewrite_string_table_keys(SZrHashSet *set) {
    TZrSize work = 0;

    if (set == ZR_NULL || !set->isValid || set->buckets == ZR_NULL || set->elementCount == 0u) {
        return 0;
    }

    for (TZrSize bucketIndex = 0; bucketIndex < set->capacity; bucketIndex++) {
        SZrHashKeyValuePair *pair = set->buckets[bucketIndex];

        while (pair != ZR_NULL) {
            SZrRawObject *forwardedObject;

            if (pair->key.value.object != ZR_NULL) {
                forwardedObject = (SZrRawObject *)pair->key.value.object->garbageCollectMark.forwardingAddress;
                if (forwardedObject != ZR_NULL) {
                    pair->key.value.object = forwardedObject;
                    pair->key.type = ZR_VALUE_TYPE_STRING;
                    pair->key.isNative = forwardedObject->isNative;
                    work++;
                }
            }
            pair = pair->next;
        }
    }

    return work;
}

/* Run before freeing young from-space, or before flipping the major epoch.
 * Short strings currently promote in place; retain forwarding support so that
 * weak keys and the diagnostic chain remain valid if that policy changes. */
static TZrBool garbage_collector_weak_string_is_dead(
        SZrGarbageCollector *collector, SZrRawObject *object, TZrBool minor) {
    if (object == ZR_NULL) return ZR_TRUE;
    if (object->garbageCollectMark.forwardingAddress != ZR_NULL ||
        object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT ||
        garbage_collector_ignore_registry_contains(collector, object)) return ZR_FALSE;
    if (minor && object->garbageCollectMark.storageKind != ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE)
        return ZR_FALSE;
    return !ZR_GC_IS_REFERENCED(object) && !ZR_GC_IS_WAIT_TO_SCAN(object);
}

/* Clear caches before any pointed-to string can be freed. API cache misses
 * use the permanent OOM string as their sentinel. */
static void garbage_collector_clear_weak_string_caches(SZrGlobalState *global) {
    for (TZrSize bucket = 0u; bucket < ZR_GLOBAL_API_STRING_CACHE_BUCKET_COUNT; ++bucket)
        for (TZrSize depth = 0u; depth < ZR_GLOBAL_API_STRING_CACHE_BUCKET_DEPTH; ++depth)
            global->stringHashApiCache[bucket][depth] = global->memoryErrorMessage;
    ZrCore_Memory_RawSet(global->stringConcatPairCache, 0, sizeof(global->stringConcatPairCache));
}

static TZrSize garbage_collector_prune_weak_strings(SZrState *state, TZrBool minor) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;
    SZrStringTable *table = global->stringTable;
    TZrSize work = 0u;

    garbage_collector_clear_weak_string_caches(global);
    if (table == ZR_NULL) return work;

    if (!minor) table->minorOldShortStringBoundary = ZR_NULL;
    SZrString **link = &table->shortStringListHead;
    while (*link != ZR_NULL && (!minor || *link != table->minorOldShortStringBoundary)) {
        SZrString *string = *link;
        SZrString *next = string->nextShortString;
        if (garbage_collector_weak_string_is_dead(collector, &string->super, minor)) {
            *link = next;
            string->nextShortString = ZR_NULL;
        } else {
            if (string->super.garbageCollectMark.forwardingAddress != ZR_NULL) {
                string = (SZrString *)string->super.garbageCollectMark.forwardingAddress;
                *link = string;
                string->nextShortString = next;
            }
            link = &string->nextShortString;
        }
        work++;
    }

    if (minor) {
        SZrString *young = ZR_NULL, **tail = &young;
        SZrString *old = table->minorOldShortStringBoundary;
        SZrString *string = table->shortStringListHead;
        while (string != ZR_NULL && string != table->minorOldShortStringBoundary) {
            SZrString *next = string->nextShortString;
            if (string->super.garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE) {
                *tail = string;
                tail = &string->nextShortString;
            } else {
                string->nextShortString = old;
                old = string;
            }
            string = next;
        }
        *tail = old;
        table->shortStringListHead = young;
        table->minorOldShortStringBoundary = old;
    }

    SZrHashSet *set = &table->stringHashSet;
    if (!set->isValid || set->buckets == ZR_NULL) return work;
    TZrBool indexed = minor && (ZrCore_StringTable_MinorYoungBucketFlagsReady(table) ||
                                ZrCore_StringTable_SyncMinorYoungBucketFlags(global));
    for (TZrSize index = 0u; index < (indexed ? table->minorYoungBucketCount : set->capacity);) {
        TZrSize bucket = indexed ? table->minorYoungBucketIndexes[index] : index;
        SZrHashKeyValuePair **pairLink = &set->buckets[bucket];
        TZrBool hasYoung = ZR_FALSE;
        while (*pairLink != ZR_NULL) {
            SZrHashKeyValuePair *pair = *pairLink;
            SZrRawObject *object = pair->key.value.object;
            if (garbage_collector_weak_string_is_dead(collector, object, minor)) {
                *pairLink = pair->next;
                set->elementCount--;
                if (!zr_hash_pair_pool_contains(set, pair))
                    ZrCore_Memory_RawFreeWithType(global, pair, sizeof(*pair), ZR_MEMORY_NATIVE_TYPE_HASH_PAIR);
            } else {
                if (object->garbageCollectMark.forwardingAddress != ZR_NULL)
                    pair->key.value.object = object = object->garbageCollectMark.forwardingAddress;
                if (object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE)
                    hasYoung = ZR_TRUE;
                pairLink = &pair->next;
            }
            work++;
        }
        if (indexed && !hasYoung) ZrCore_StringTable_ClearMinorYoungBucketAt(table, index);
        else index++;
    }
    return work;
}

/* Major pruning in slices. The generation has already changed, so this uses the
 * sweep's test for a dead object, and no object is swept until it finishes.
 * Buckets go first: once a string has left them no lookup can return it, and
 * until then a lookup keeps it alive in both the buckets and the list. */
static void garbage_collector_begin_weak_string_prune(SZrState *state) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;

    garbage_collector_clear_weak_string_caches(global);
    if (global->stringTable == ZR_NULL) return;
    global->stringTable->minorOldShortStringBoundary = ZR_NULL;
    collector->weakStringPruneBucket = 0u;
    collector->weakStringPruneCapacity = global->stringTable->stringHashSet.capacity;
    collector->weakStringPruneLink = ZR_NULL;
    collector->weakStringPruneActive = ZR_TRUE;
}

static ZR_FORCE_INLINE void garbage_collector_release_string_pair(SZrGlobalState *global,
                                                                 SZrStringTable *table,
                                                                 SZrHashKeyValuePair *pair) {
    if (zr_hash_pair_pool_contains(&table->stringHashSet, pair)) return;
    if (table->sparePairCount >= ZR_GC_SPARE_STRING_PAIRS_MAX) {
        ZrCore_Memory_RawFreeWithType(global, pair, sizeof(*pair), ZR_MEMORY_NATIVE_TYPE_HASH_PAIR);
        return;
    }
    pair->next = table->sparePairs;
    table->sparePairs = pair;
    table->sparePairCount++;
}

static TZrSize garbage_collector_weak_string_prune_slice(SZrState *state) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;
    SZrStringTable *table = global->stringTable;
    SZrHashSet *set = &table->stringHashSet;
    TZrSize budget = collector->gcWeakStringSliceBudget > 0u ? (TZrSize)collector->gcWeakStringSliceBudget : 1u;
    TZrSize work = 0u;

    if (collector->weakStringPruneLink == ZR_NULL) {
        TZrSize capacity = set->isValid && set->buckets != ZR_NULL ? set->capacity : 0u;

        /* Growing the table moves entries between buckets. */
        if (capacity != collector->weakStringPruneCapacity) {
            collector->weakStringPruneCapacity = capacity;
            collector->weakStringPruneBucket = 0u;
        }
        while (collector->weakStringPruneBucket < capacity) {
            SZrHashKeyValuePair **pairLink = &set->buckets[collector->weakStringPruneBucket];

            if (work >= budget) return work;
            work++;
            while (*pairLink != ZR_NULL) {
                SZrHashKeyValuePair *pair = *pairLink;

                if (garbage_collector_object_is_unreferenced_fast(collector, pair->key.value.object)) {
                    *pairLink = pair->next;
                    set->elementCount--;
                    garbage_collector_release_string_pair(global, table, pair);
                } else {
                    pairLink = &pair->next;
                }
                work++;
            }
            collector->weakStringPruneBucket++;
        }
        collector->weakStringPruneLink = &table->shortStringListHead;
    }

    while (*collector->weakStringPruneLink != ZR_NULL) {
        SZrString *string = *collector->weakStringPruneLink;

        if (work >= budget) return work;
        work++;
        if (garbage_collector_object_is_unreferenced_fast(collector, &string->super)) {
            *collector->weakStringPruneLink = string->nextShortString;
            string->nextShortString = ZR_NULL;
        } else {
            collector->weakStringPruneLink = &string->nextShortString;
        }
    }
    collector->weakStringPruneLink = ZR_NULL;
    collector->weakStringPruneActive = ZR_FALSE;
    return work;
}

void garbage_collector_revive_weak_string(SZrGarbageCollector *collector, SZrRawObject *object) {
    if (!garbage_collector_object_is_unreferenced_fast(collector, object)) return;
    object->garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED;
    object->garbageCollectMark.generation = collector->gcGeneration;
}

typedef struct SZrGcInlineFrameRewriteWork {
    TZrSize work;
} SZrGcInlineFrameRewriteWork;

static const SZrTypeLayout *garbage_collector_resolve_metadata_frame_type_layout(
        const SZrFunction *function,
        TZrUInt32 typeLayoutId,
        TZrPtr userData) {
    const SZrTypeLayout *layout = ZrCore_MetadataRuntime_ResolveFunctionTypeLayout(function, typeLayoutId);
    const SZrFunction *registryFunction = function;

    if (layout != ZR_NULL) {
        return layout;
    }
    if (registryFunction != ZR_NULL &&
        registryFunction->metadataCodeRegistration == ZR_NULL &&
        registryFunction->prototypeContextFunction != ZR_NULL) {
        registryFunction = registryFunction->prototypeContextFunction;
    }
    if (registryFunction != ZR_NULL && registryFunction->metadataCodeRegistration != ZR_NULL) {
        return ZR_NULL;
    }
    return ZrCore_Function_ResolvePrototypeFrameTypeLayout(function, typeLayoutId, userData);
}

static TZrBool garbage_collector_function_has_frame_gc_layouts(SZrState *threadState,
                                                               const SZrFunction *function) {
    TZrBool hasGcLayout = ZrCore_Function_HasFrameGcLayouts(function);
    if (!hasGcLayout) return ZR_FALSE;
    if (function->frameGcSummaryValid &&
        function->frameGcSummaryLayouts == function->frameSlotLayouts &&
        function->frameGcSummaryLength == function->frameSlotLayoutLength &&
        function->frameGcSummaryByteSize == function->frameByteSize &&
        !function->frameGcInlineLayoutsPresent) return ZR_TRUE;

    if (threadState == ZR_NULL || function == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];

        if (slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE) {
            if (slotLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
                hasGcLayout = ZR_TRUE;
            }
            continue;
        }

        if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        hasGcLayout = ZR_TRUE;
        if (garbage_collector_resolve_metadata_frame_type_layout(function, slotLayout->typeLayoutId, threadState) ==
            ZR_NULL) {
            return ZR_FALSE;
        }
    }

    return hasGcLayout;
}

static void garbage_collector_rewrite_inline_frame_value(SZrState *state, SZrTypeValue *value, TZrPtr userData) {
    SZrGcInlineFrameRewriteWork *rewriteWork = ZR_CAST(SZrGcInlineFrameRewriteWork *, userData);

    ZR_UNUSED_PARAMETER(state);
    if (garbage_collector_rewrite_value_if_forwarded(value) && rewriteWork != ZR_NULL) {
        rewriteWork->work++;
    }
}

static SZrTypeValue *garbage_collector_aot_root_frame_value(SZrState *threadState,
                                                            const SZrAotGcRootFrame *frame,
                                                            const SZrAotGcRootSlot *root) {
    TZrByte *stackBegin;
    TZrByte *stackEnd;
    TZrByte *rootAddress;

    if (threadState == ZR_NULL ||
        frame == ZR_NULL ||
        frame->frameBase == ZR_NULL ||
        root == ZR_NULL ||
        root->locationKind != (TZrUInt8)ZR_AOT_GC_ROOT_LOCATION_FRAME_BYTE_OFFSET ||
        threadState->stackBase.valuePointer == ZR_NULL ||
        threadState->stackTail.valuePointer == ZR_NULL) {
        return ZR_NULL;
    }

    stackBegin = (TZrByte *)threadState->stackBase.valuePointer;
    stackEnd = (TZrByte *)threadState->stackTail.valuePointer;
    rootAddress = (TZrByte *)frame->frameBase + root->frameByteOffset;
    if (rootAddress < stackBegin ||
        rootAddress > stackEnd ||
        (TZrSize)(stackEnd - rootAddress) < sizeof(SZrTypeValue)) {
        return ZR_NULL;
    }

    return (SZrTypeValue *)rootAddress;
}

static SZrRawObject **garbage_collector_aot_root_frame_local_address_slot(const SZrAotGcRootFrame *frame,
                                                                          const SZrAotGcRootSlot *root) {
    if (frame == ZR_NULL ||
        frame->frameBase == ZR_NULL ||
        root == ZR_NULL ||
        root->locationKind != (TZrUInt8)ZR_AOT_GC_ROOT_LOCATION_LOCAL_ADDRESS) {
        return ZR_NULL;
    }

    return (SZrRawObject **)((TZrByte *)frame->frameBase + root->frameByteOffset);
}

static TZrSize garbage_collector_rewrite_aot_root_frames(SZrState *threadState) {
    TZrSize work = 0;
    SZrAotGcRootFrame *frame;

    if (threadState == ZR_NULL) {
        return 0;
    }

    for (TZrSize i = 0u; i < threadState->temporaryRootLength; ++i)
        work += garbage_collector_rewrite_raw_object_slot_counted(&threadState->temporaryRoots[i]);
    frame = threadState->aotGcRootFrameStack;
    while (frame != ZR_NULL) {
        const SZrAotGcRootMap *rootMap = frame->rootMap;

        if (rootMap != ZR_NULL && rootMap->roots != ZR_NULL) {
            for (TZrUInt32 rootIndex = 0u; rootIndex < rootMap->rootCount; rootIndex++) {
                const SZrAotGcRootSlot *root = &rootMap->roots[rootIndex];

                switch (root->locationKind) {
                    case ZR_AOT_GC_ROOT_LOCATION_FRAME_BYTE_OFFSET: {
                        SZrTypeValue *value = garbage_collector_aot_root_frame_value(threadState, frame, root);
                        if (value != ZR_NULL && garbage_collector_rewrite_value_if_forwarded(value)) {
                            work++;
                        }
                        break;
                    }
                    case ZR_AOT_GC_ROOT_LOCATION_LOCAL_ADDRESS: {
                        SZrRawObject **slot = garbage_collector_aot_root_frame_local_address_slot(frame, root);
                        work += garbage_collector_rewrite_raw_object_slot_counted(slot);
                        break;
                    }
                    default:
                        break;
                }
            }
        }
        frame = frame->previous;
    }

    return work;
}

static TZrBool garbage_collector_rewrite_resolved_inline_frame_values(SZrState *threadState,
                                                                      const SZrFunction *function,
                                                                      TZrStackValuePointer frameBase,
                                                                      TZrSize *work) {
    SZrGcInlineFrameRewriteWork rewriteWork = {0u};

    if (!garbage_collector_function_has_frame_gc_layouts(threadState, function)) {
        return ZR_FALSE;
    }

    if (!ZrCore_Function_VisitFrameGcValues(threadState,
                                            function,
                                            frameBase,
                                            garbage_collector_resolve_metadata_frame_type_layout,
                                            threadState,
                                            garbage_collector_rewrite_inline_frame_value,
                                            &rewriteWork)) {
        return ZR_FALSE;
    }

    if (work != ZR_NULL) {
        *work += rewriteWork.work;
    }
    return ZR_TRUE;
}

static TZrSize garbage_collector_rewrite_thread_frame_slots(SZrState *threadState) {
    TZrSize work = 0;
    SZrCallInfo *callInfo;
    TZrStackValuePointer youngerFrameBase;

    if (threadState == ZR_NULL) {
        return 0;
    }

    youngerFrameBase = threadState->stackTop.valuePointer;
    callInfo = threadState->callInfoList;
    while (callInfo != ZR_NULL) {
        if (garbage_collector_rewrite_value_if_forwarded(
                    &callInfo->interpreterGenericContext)) {
            work++;
        }
        if (garbage_collector_rewrite_value_if_forwarded(
                    &callInfo->interpreterGenericMethodContext)) {
            work++;
        }
        if (callInfo->functionBase.valuePointer != ZR_NULL) {
            TZrStackValuePointer functionBase = callInfo->functionBase.valuePointer;
            TZrStackValuePointer frameBase = functionBase + 1;
            TZrStackValuePointer funcBase = functionBase;
            TZrStackValuePointer funcTop = youngerFrameBase;
            /* Only explicitly activated generated native layouts participate. */
            SZrFunction *metadataFunction = ZrCore_CallInfo_HasActiveFrameLayout(callInfo)
                                                   ? ZrCore_Closure_GetMetadataFunctionFromCallInfo(threadState, callInfo)
                                                   : ZR_NULL;
            TZrBool inlineFrameRewritten =
                    garbage_collector_rewrite_resolved_inline_frame_values(threadState,
                                                                           metadataFunction,
                                                                           frameBase,
                                                                           &work);

            if (callInfo == threadState->callInfoList &&
                ZrCore_CallInfo_HasActiveFrameLayout(callInfo) &&
                callInfo->functionTop.valuePointer > funcTop)
                funcTop = callInfo->functionTop.valuePointer;
            ZR_ASSERT(functionBase >= threadState->stackBase.valuePointer &&
                      funcTop <= threadState->stackTail.valuePointer);
            ZR_ASSERT(!inlineFrameRewritten || (funcTop >= frameBase &&
                      metadataFunction->frameByteSize <=
                      (TZrSize)(funcTop - frameBase) * sizeof(SZrTypeValueOnStack)));

            if (funcTop != ZR_NULL && funcTop > funcBase) {
                while (funcBase < funcTop) {
                    if ((!inlineFrameRewritten ||
                         !ZrCore_Function_FrameStackSlotIntersectsFrameGcValue(metadataFunction,
                                                                               frameBase,
                                                                               funcBase)) &&
                        garbage_collector_rewrite_value_if_forwarded(&funcBase->value)) {
                        work++;
                    }
                    funcBase++;
                }
            }

            youngerFrameBase = callInfo->functionBase.valuePointer;
        }

        callInfo = callInfo->previous;
    }

    for (TZrStackValuePointer slot = threadState->stackBase.valuePointer;
         slot < youngerFrameBase; ++slot)
        if (garbage_collector_rewrite_value_if_forwarded(&slot->value)) work++;
    return work;
}

static TZrSize garbage_collector_rewrite_string_slot(SZrString **slot) {
    SZrString *beforeString;

    if (slot == ZR_NULL || *slot == ZR_NULL) {
        return 0;
    }

    beforeString = *slot;
    if (beforeString->super.garbageCollectMark.status ==
        ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT) {
        return 0;
    }
    garbage_collector_rewrite_raw_object_slot((SZrRawObject **)slot);
    return *slot != beforeString ? 1u : 0u;
}

static TZrSize garbage_collector_rewrite_function_slot(SZrFunction **slot) {
    return garbage_collector_rewrite_raw_object_slot_counted((SZrRawObject **)slot);
}

static TZrSize garbage_collector_rewrite_function_graph(SZrState *state, SZrFunction *function);

static TZrSize garbage_collector_rewrite_function_entry_slot(SZrState *state, SZrFunction **slot) {
    TZrSize work;
    SZrRawObject *callableObject;

    if (state == ZR_NULL || slot == ZR_NULL || *slot == ZR_NULL) {
        return 0;
    }

    work = garbage_collector_rewrite_function_slot(slot);
    callableObject = ZR_CAST_RAW_OBJECT_AS_SUPER(*slot);
    if (callableObject != ZR_NULL && callableObject->type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
        work += garbage_collector_rewrite_function_graph(state, *slot);
    }

    return work;
}

static TZrSize garbage_collector_rewrite_object_prototype_slot(SZrObjectPrototype **slot) {
    return garbage_collector_rewrite_raw_object_slot_counted((SZrRawObject **)slot);
}

static TZrSize garbage_collector_rewrite_meta_table(SZrState *state, SZrMetaTable *table) {
    TZrSize work = 0;

    if (state == ZR_NULL || table == ZR_NULL) {
        return 0;
    }

    for (TZrUInt32 metaIndex = 0; metaIndex < ZR_META_ENUM_MAX; metaIndex++) {
        SZrMeta *meta = table->metas[metaIndex];

        if (meta != ZR_NULL) {
            work += garbage_collector_rewrite_function_entry_slot(state, &meta->function);
        }
    }

    return work;
}

static TZrSize garbage_collector_rewrite_object_prototype_graph(SZrState *state, SZrObjectPrototype *prototype) {
    TZrSize work = 0;

    if (prototype == ZR_NULL) {
        return 0;
    }

    work += garbage_collector_rewrite_string_slot(&prototype->name);
    work += garbage_collector_rewrite_object_prototype_slot(&prototype->superPrototype);
    work += garbage_collector_rewrite_meta_table(state, &prototype->metaTable);
    for (TZrUInt32 index = 0u; index < prototype->interfaceDispatchCount; ++index) {
        SZrInterfaceDispatchEntry *entry = &prototype->interfaceDispatchEntries[index];
        work += garbage_collector_rewrite_object_prototype_slot(&entry->interfacePrototype);
        work += garbage_collector_rewrite_object_prototype_slot(&entry->implementationPrototype);
    }

    for (TZrUInt32 memberIndex = 0; memberIndex < prototype->memberDescriptorCount; memberIndex++) {
        SZrMemberDescriptor *descriptor = &prototype->memberDescriptors[memberIndex];

        work += garbage_collector_rewrite_string_slot(&descriptor->name);
        work += garbage_collector_rewrite_function_entry_slot(state, &descriptor->getterFunction);
        work += garbage_collector_rewrite_function_entry_slot(state, &descriptor->methodFunction);
        work += garbage_collector_rewrite_function_entry_slot(state, &descriptor->setterFunction);
        work += garbage_collector_rewrite_function_entry_slot(state, &descriptor->initializerFunction);
        work += garbage_collector_rewrite_string_slot(&descriptor->ownerTypeName);
        work += garbage_collector_rewrite_string_slot(&descriptor->baseDefinitionOwnerTypeName);
        work += garbage_collector_rewrite_string_slot(&descriptor->baseDefinitionName);
    }

    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->indexContract.getByIndexFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->indexContract.setByIndexFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->indexContract.containsKeyFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->indexContract.getLengthFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->iterableContract.iterInitFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->iteratorContract.moveNextFunction);
    work += garbage_collector_rewrite_function_entry_slot(state, &prototype->iteratorContract.currentFunction);
    work += garbage_collector_rewrite_string_slot(&prototype->iteratorContract.currentMemberName);

    for (TZrUInt32 fieldIndex = 0; fieldIndex < prototype->managedFieldCount; fieldIndex++) {
        work += garbage_collector_rewrite_string_slot(&prototype->managedFields[fieldIndex].name);
    }

    if (prototype->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT) {
        SZrStructPrototype *structPrototype = (SZrStructPrototype *)prototype;

        work += garbage_collector_rewrite_hash_set(&structPrototype->keyOffsetMap);
    }

    return work;
}

static TZrSize garbage_collector_rewrite_typed_type_ref(SZrFunctionTypedTypeRef *typeRef) {
    TZrSize work = 0;

    if (typeRef == ZR_NULL) {
        return 0;
    }

    work += garbage_collector_rewrite_string_slot(&typeRef->typeName);
    work += garbage_collector_rewrite_string_slot(&typeRef->elementTypeName);
    return work;
}

static TZrSize garbage_collector_rewrite_module_effect(SZrFunctionModuleEffect *effect) {
    return garbage_collector_rewrite_string_slot(&effect->moduleName) +
           garbage_collector_rewrite_string_slot(&effect->assemblyName) +
           garbage_collector_rewrite_string_slot(&effect->symbolName) +
           garbage_collector_rewrite_string_slot(&effect->requestedModuleVersion) +
           garbage_collector_rewrite_string_slot(&effect->minModuleVersionInclusive) +
           garbage_collector_rewrite_string_slot(&effect->maxModuleVersionExclusive);
}

static TZrSize garbage_collector_rewrite_metadata_records(SZrMetadataTokenRecord *records, TZrUInt32 count) {
    TZrSize work = 0u;
    for (TZrUInt32 i = 0u; i < count; ++i) {
        work += garbage_collector_rewrite_string_slot(&records[i].requestedModuleVersion);
        work += garbage_collector_rewrite_string_slot(&records[i].minModuleVersionInclusive);
        work += garbage_collector_rewrite_string_slot(&records[i].maxModuleVersionExclusive);
    }
    return work;
}

static TZrSize garbage_collector_rewrite_metadata_parameters(SZrFunctionMetadataParameter *parameters,
                                                             TZrUInt32 parameterCount) {
    TZrSize work = 0;

    if (parameters == ZR_NULL) {
        return 0;
    }

    for (TZrUInt32 index = 0; index < parameterCount; index++) {
        SZrFunctionMetadataParameter *parameter = &parameters[index];

        work += garbage_collector_rewrite_string_slot(&parameter->name);
        work += garbage_collector_rewrite_typed_type_ref(&parameter->type);
        if (parameter->hasDefaultValue &&
            garbage_collector_rewrite_value_if_forwarded(&parameter->defaultValue)) {
            work++;
        }
        if (parameter->hasDecoratorMetadata &&
            garbage_collector_rewrite_value_if_forwarded(&parameter->decoratorMetadataValue)) {
            work++;
        }
        if (parameter->decoratorNames != ZR_NULL) {
            for (TZrUInt32 decoratorIndex = 0; decoratorIndex < parameter->decoratorCount; decoratorIndex++) {
                work += garbage_collector_rewrite_string_slot(&parameter->decoratorNames[decoratorIndex]);
            }
        }
    }

    return work;
}

static TZrSize garbage_collector_rewrite_call_info_functions(SZrState *state, SZrState *threadState);

static TZrSize garbage_collector_rewrite_function_graph(SZrState *state, SZrFunction *function) {
    TZrSize work = 0;

    if (state == ZR_NULL || function == ZR_NULL) {
        return 0;
    }

    garbage_collector_trace_rewrite_function_slot("ownerFunction", function, function->ownerFunction);
    work += garbage_collector_rewrite_function_slot(&function->ownerFunction);
    work += garbage_collector_rewrite_function_slot(&function->prototypeContextFunction);
    work += garbage_collector_rewrite_string_slot(&function->functionName);
    work += garbage_collector_rewrite_string_slot(&function->sourceCodeList);
    work += garbage_collector_rewrite_string_slot(&function->sourceHash);

    for (TZrUInt32 index = 0; index < function->closureValueLength; index++) {
        work += garbage_collector_rewrite_string_slot(&function->closureValueList[index].name);
    }
    for (TZrUInt32 index = 0; index < function->constantValueLength; index++) {
        if (garbage_collector_rewrite_value_if_forwarded(&function->constantValueList[index])) {
            work++;
        }
    }
    for (TZrUInt32 index = 0; index < function->localVariableLength; index++) {
        work += garbage_collector_rewrite_string_slot(&function->localVariableList[index].name);
    }
    for (TZrUInt32 index = 0; index < function->catchClauseCount; index++) {
        work += garbage_collector_rewrite_string_slot(&function->catchClauseList[index].typeName);
    }
    for (TZrUInt32 index = 0; index < function->childFunctionLength; index++) {
        work += garbage_collector_rewrite_function_graph(state, &function->childFunctionList[index]);
    }
    for (TZrUInt32 index = 0; index < function->exportedVariableLength; index++) {
        work += garbage_collector_rewrite_string_slot(&function->exportedVariables[index].name);
    }
    for (TZrUInt32 index = 0; index < function->typedLocalBindingLength; index++) {
        work += garbage_collector_rewrite_string_slot(&function->typedLocalBindings[index].name);
        work += garbage_collector_rewrite_typed_type_ref(&function->typedLocalBindings[index].type);
    }
    for (TZrUInt32 index = 0; index < function->typedClosureBindingLength; index++) {
        work += garbage_collector_rewrite_typed_type_ref(&function->typedClosureBindings[index].type);
    }
    for (TZrUInt32 index = 0; index < function->typedExportedSymbolLength; index++) {
        SZrFunctionTypedExportSymbol *symbol = &function->typedExportedSymbols[index];

        work += garbage_collector_rewrite_string_slot(&symbol->name);
        work += garbage_collector_rewrite_typed_type_ref(&symbol->valueType);
        if (symbol->parameterTypes != ZR_NULL) {
            for (TZrUInt32 parameterIndex = 0; parameterIndex < symbol->parameterCount; parameterIndex++) {
                work += garbage_collector_rewrite_typed_type_ref(&symbol->parameterTypes[parameterIndex]);
            }
        }
    }
    work += garbage_collector_rewrite_string_slot(&function->moduleVersion);
    work += garbage_collector_rewrite_metadata_records(function->metadataTokenRecords,
                                                       function->metadataTokenRecordLength);
    work += garbage_collector_rewrite_metadata_records(function->moduleMetadataTokenRecords,
                                                       function->moduleMetadataTokenRecordLength);
    for (TZrUInt32 i = 0u; i < function->metadataStringHeapLength; ++i) {
        work += garbage_collector_rewrite_string_slot(&function->metadataStringHeap[i].value);
    }
    if (function->hasCallableReturnType) {
        work += garbage_collector_rewrite_typed_type_ref(&function->callableReturnType);
    }
    if (function->staticImports != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->staticImportLength; index++) {
            work += garbage_collector_rewrite_string_slot(&function->staticImports[index]);
        }
    }
    if (function->moduleEntryEffects != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->moduleEntryEffectLength; index++) {
            work += garbage_collector_rewrite_module_effect(&function->moduleEntryEffects[index]);
        }
    }
    if (function->exportedCallableSummaries != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->exportedCallableSummaryLength; index++) {
            SZrFunctionCallableSummary *summary = &function->exportedCallableSummaries[index];

            work += garbage_collector_rewrite_string_slot(&summary->name);
            if (summary->effects != ZR_NULL) {
                for (TZrUInt32 effectIndex = 0; effectIndex < summary->effectCount; effectIndex++) {
                    work += garbage_collector_rewrite_module_effect(&summary->effects[effectIndex]);
                }
            }
        }
    }
    if (function->topLevelCallableBindings != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->topLevelCallableBindingLength; index++) {
            work += garbage_collector_rewrite_string_slot(&function->topLevelCallableBindings[index].name);
        }
    }

    work += garbage_collector_rewrite_metadata_parameters(function->parameterMetadata,
                                                          function->parameterMetadataCount);

    if (function->compileTimeVariableInfos != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->compileTimeVariableInfoLength; index++) {
            SZrFunctionCompileTimeVariableInfo *info = &function->compileTimeVariableInfos[index];

            work += garbage_collector_rewrite_string_slot(&info->name);
            work += garbage_collector_rewrite_typed_type_ref(&info->type);
            if (info->pathBindings != ZR_NULL) {
                for (TZrUInt32 bindingIndex = 0; bindingIndex < info->pathBindingCount; bindingIndex++) {
                    work += garbage_collector_rewrite_string_slot(&info->pathBindings[bindingIndex].path);
                    work += garbage_collector_rewrite_string_slot(&info->pathBindings[bindingIndex].targetName);
                }
            }
        }
    }
    if (function->compileTimeFunctionInfos != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->compileTimeFunctionInfoLength; index++) {
            SZrFunctionCompileTimeFunctionInfo *info = &function->compileTimeFunctionInfos[index];

            work += garbage_collector_rewrite_string_slot(&info->name);
            work += garbage_collector_rewrite_typed_type_ref(&info->returnType);
            work += garbage_collector_rewrite_metadata_parameters(info->parameters, info->parameterCount);
        }
    }
    if (function->escapeBindings != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->escapeBindingLength; index++) {
            work += garbage_collector_rewrite_string_slot(&function->escapeBindings[index].name);
        }
    }
    if (function->hasDecoratorMetadata &&
        garbage_collector_rewrite_value_if_forwarded(&function->decoratorMetadataValue)) {
        work++;
    }
    if (function->decoratorNames != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->decoratorCount; index++) {
            work += garbage_collector_rewrite_string_slot(&function->decoratorNames[index]);
        }
    }
    if (function->memberEntries != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->memberEntryLength; index++) {
            work += garbage_collector_rewrite_string_slot(&function->memberEntries[index].symbol);
        }
    }
    if (function->prototypeInstances != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->prototypeInstancesLength; index++) {
            garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&function->prototypeInstances[index]);
        }
    }
    if (function->semIrTypeTable != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->semIrTypeTableLength; index++) {
            work += garbage_collector_rewrite_typed_type_ref(&function->semIrTypeTable[index]);
        }
    }
    if (function->callSiteCaches != ZR_NULL) {
        for (TZrUInt32 index = 0; index < function->callSiteCacheLength; index++) {
            SZrFunctionCallSiteCacheEntry *cacheEntry = &function->callSiteCaches[index];

            if (cacheEntry->binding.target.targetKind == ZR_CALL_BINDING_TARGET_VM) {
                garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&cacheEntry->binding.target.vm.function);
            }
            garbage_collector_rewrite_raw_object_slot(&cacheEntry->binding.target.callableObject);

            garbage_collector_sanitize_callsite_cache_pic(function, index, "rewrite", cacheEntry);
            TZrUInt32 picLimit = cacheEntry->picSlotCount;

            if (picLimit > ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY) {
                picLimit = ZR_FUNCTION_CALLSITE_CACHE_PIC_CAPACITY;
            }
            for (TZrUInt32 picIndex = 0; picIndex < picLimit; picIndex++) {
                garbage_collector_rewrite_raw_object_slot(
                        (SZrRawObject **)&cacheEntry->picSlots[picIndex].cachedReceiverObject);
                garbage_collector_rewrite_raw_object_slot(
                        (SZrRawObject **)&cacheEntry->picSlots[picIndex].cachedReceiverPrototype);
                garbage_collector_rewrite_raw_object_slot(
                        (SZrRawObject **)&cacheEntry->picSlots[picIndex].cachedOwnerPrototype);
                work += garbage_collector_rewrite_string_slot(&cacheEntry->picSlots[picIndex].cachedMemberName);
                garbage_collector_trace_rewrite_function_slot("callSiteCachedFunction",
                                                              function,
                                                              cacheEntry->picSlots[picIndex].cachedFunction);
                garbage_collector_rewrite_raw_object_slot(
                        (SZrRawObject **)&cacheEntry->picSlots[picIndex].cachedFunction);
            }
        }
    }

    garbage_collector_trace_rewrite_function_slot("cachedStatelessClosure",
                                                  function,
                                                  ZR_CAST(SZrFunction *, function->cachedStatelessClosure));
    garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&function->cachedStatelessClosure);

    return work;
}

static TZrSize garbage_collector_rewrite_call_info_functions(SZrState *state, SZrState *threadState) {
    TZrSize work = 0;
    SZrCallInfo *callInfo;

    if (state == ZR_NULL || threadState == ZR_NULL) {
        return 0;
    }

    callInfo = threadState->callInfoList;
    while (callInfo != ZR_NULL) {
        /* This cache is authoritative even when the callable slot is replaced. */
        work += garbage_collector_rewrite_function_slot(&callInfo->metadataFunction);
        SZrFunction *function = ZrCore_Closure_GetMetadataFunctionFromCallInfo(threadState, callInfo);
        if (function != ZR_NULL) {
            work += garbage_collector_rewrite_function_graph(state, function);
        }
        callInfo = callInfo->previous;
    }

    return work;
}

static void garbage_collector_rewrite_external_value(
        SZrState *state,
        SZrTypeValue *value,
        TZrPtr userData) {
    TZrSize *work = (TZrSize *)userData;

    ZR_UNUSED_PARAMETER(state);
    if (garbage_collector_rewrite_value_if_forwarded(value) &&
        work != ZR_NULL) {
        (*work)++;
    }
}

static TZrSize garbage_collector_rewrite_suspended_control(SZrState *threadState) {
    TZrSize work = 0u;
    for (TZrUInt32 index = 0u; index < threadState->exceptionHandlerStackLength; ++index) {
        SZrVmExceptionHandlerState *handler = &threadState->exceptionHandlerStack[index];
        if (handler->suspendedControl.hasValue &&
            garbage_collector_rewrite_value_if_forwarded(&handler->suspendedControl.value)) {
            work++;
        }
        if (handler->hasSuspendedException &&
            garbage_collector_rewrite_value_if_forwarded(&handler->suspendedException)) {
            work++;
        }
    }
    return work;
}

static TZrSize garbage_collector_rewrite_object_graph(SZrState *state, SZrRawObject *object) {
    TZrSize work = 0;

    if (state == ZR_NULL || object == ZR_NULL) {
        return 0;
    }

    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_REWRITE_OBJECT_COUNT, 1u);

    switch (object->type) {
        case ZR_RAW_OBJECT_TYPE_OBJECT:
        case ZR_RAW_OBJECT_TYPE_ARRAY: {
            SZrObject *runtimeObject = ZR_CAST_OBJECT(state, object);

            garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&runtimeObject->prototype);
            garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&runtimeObject->cachedHiddenItemsObject);
            work += garbage_collector_rewrite_hash_set(&runtimeObject->nodeMap);
            if (runtimeObject->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) {
                work += garbage_collector_rewrite_object_prototype_graph(state, (SZrObjectPrototype *)runtimeObject);
            }

            if (runtimeObject->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE) {
                SZrObjectModule *module = (SZrObjectModule *)runtimeObject;

                work += garbage_collector_rewrite_string_slot(&module->moduleName);
                work += garbage_collector_rewrite_string_slot(&module->fullPath);
                if (module->hasMetadataRuntime) {
                    module->metadataRuntime.module = module;
                    garbage_collector_rewrite_raw_object_slot(
                            (SZrRawObject **)&module->metadataRuntime.metadataFunction);
                }
                work += garbage_collector_rewrite_hash_set(&module->proNodeMap);
                for (TZrUInt32 descriptorIndex = 0; descriptorIndex < module->exportDescriptorLength; descriptorIndex++) {
                    work += garbage_collector_rewrite_string_slot(&module->exportDescriptors[descriptorIndex].name);
                }
            }
            break;
        }
        case ZR_RAW_OBJECT_TYPE_CLOSURE: {
            if (object->isNative) {
                SZrClosureNative *closure = ZR_CAST_NATIVE_CLOSURE(state, object);
                SZrRawObject **captureOwners = ZrCore_ClosureNative_GetCaptureOwners(closure);

                work += garbage_collector_rewrite_function_entry_slot(state, &closure->aotShimFunction);
                for (TZrSize captureIndex = 0; captureIndex < closure->closureValueCount; captureIndex++) {
                    if (captureOwners != ZR_NULL && captureOwners[captureIndex] != ZR_NULL) {
                        garbage_collector_rewrite_raw_object_slot(&captureOwners[captureIndex]);
                        work++;
                    } else if (closure->closureValuesExtend[captureIndex] != ZR_NULL &&
                               garbage_collector_rewrite_value_if_forwarded(closure->closureValuesExtend[captureIndex])) {
                        work++;
                    }
                }
            } else {
                SZrClosure *closure = ZR_CAST_VM_CLOSURE(state, object);

                work += garbage_collector_rewrite_function_entry_slot(state, &closure->function);
                for (TZrSize captureIndex = 0; captureIndex < closure->closureValueCount; captureIndex++) {
                    garbage_collector_rewrite_raw_object_slot(
                            (SZrRawObject **)&closure->closureValuesExtend[captureIndex]);
                }
            }
            break;
        }
        case ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE: {
            SZrClosureValue *closureValue = ZR_CAST_VM_CLOSURE_VALUE(state, object);

            if (ZrCore_ClosureValue_IsClosed(closureValue)) {
                if (garbage_collector_rewrite_value_if_forwarded(&closureValue->link.closedValue)) {
                    work++;
                }
                closureValue->value.valuePointer = ZR_CAST_STACK_VALUE(&closureValue->link.closedValue);
            }
            break;
        }
        case ZR_RAW_OBJECT_TYPE_FUNCTION: {
            work += garbage_collector_rewrite_function_graph(state, ZR_CAST_FUNCTION(state, object));
            break;
        }
        case ZR_RAW_OBJECT_TYPE_NATIVE_DATA: {
            struct SZrNativeData *nativeData = (struct SZrNativeData *)object;

            for (TZrUInt32 valueIndex = 0; valueIndex < nativeData->valueLength; valueIndex++) {
                if (garbage_collector_rewrite_value_if_forwarded(&nativeData->valueExtend[valueIndex])) {
                    work++;
                }
            }
            break;
        }
        case ZR_RAW_OBJECT_TYPE_THREAD: {
            SZrState *threadState = (SZrState *)object;

            work += garbage_collector_rewrite_thread_frame_slots(threadState);
            work += garbage_collector_rewrite_aot_root_frames(threadState);
            work += garbage_collector_rewrite_call_info_functions(state, threadState);
            work += garbage_collector_rewrite_suspended_control(threadState);

            if (threadState->hasCurrentException &&
                garbage_collector_rewrite_value_if_forwarded(&threadState->currentException)) {
                work++;
            }
            if (threadState->pendingControl.hasValue &&
                garbage_collector_rewrite_value_if_forwarded(&threadState->pendingControl.value)) {
                work++;
            }
            break;
        }
        default:
            break;
    }

    if (object->traceGcFunction != ZR_NULL) {
        object->traceGcFunction(
                state,
                object,
                garbage_collector_rewrite_external_value,
                &work);
    }

    return work;
}

static TZrSize garbage_collector_rewrite_domain_mutator_frames(
        SZrState *state,
        SZrGcDomain *domain) {
    TZrSize work = 0u;

    if (state == ZR_NULL || domain == ZR_NULL) {
        return 0u;
    }
    ZrCore_GcDomain_Lock(domain);
    for (TZrSize index = 0u; index < domain->mutatorLength; index++) {
        SZrState *threadState = domain->mutators[index].state;

        if (threadState == ZR_NULL) {
            continue;
        }
        work += garbage_collector_rewrite_thread_frame_slots(threadState);
        work += garbage_collector_rewrite_aot_root_frames(threadState);
        work += garbage_collector_rewrite_call_info_functions(state, threadState);
        work += garbage_collector_rewrite_suspended_control(threadState);
        if (threadState->hasCurrentException &&
            garbage_collector_rewrite_value_if_forwarded(
                    &threadState->currentException)) {
            work++;
        }
        if (threadState->pendingControl.hasValue &&
            garbage_collector_rewrite_value_if_forwarded(
                    &threadState->pendingControl.value)) {
            work++;
        }
    }
    ZrCore_GcDomain_Unlock(domain);
    return work;
}

static TZrSize garbage_collector_rewrite_forwarded_roots(SZrState *state) {
    SZrGlobalState *global;
    TZrSize work = 0;

    if (state == ZR_NULL || state->global == ZR_NULL) {
        return 0;
    }

    global = state->global;

    if (garbage_collector_rewrite_value_if_forwarded(&global->loadedModulesRegistry)) {
        work++;
    }
    if (global->hasUnhandledExceptionHandler &&
        garbage_collector_rewrite_value_if_forwarded(&global->unhandledExceptionHandler)) {
        work++;
    }

    garbage_collector_rewrite_raw_object_slot((SZrRawObject **)&global->mainThreadState);

    for (TZrSize bucketIndex = 0; bucketIndex < ZR_GLOBAL_API_STRING_CACHE_BUCKET_COUNT; bucketIndex++) {
        for (TZrSize depthIndex = 0; depthIndex < ZR_GLOBAL_API_STRING_CACHE_BUCKET_DEPTH; depthIndex++) {
            if (global->stringHashApiCache[bucketIndex][depthIndex] == global->memoryErrorMessage) {
                continue;
            }
            garbage_collector_rewrite_string_slot(&global->stringHashApiCache[bucketIndex][depthIndex]);
        }
    }

    for (TZrSize bucketIndex = 0; bucketIndex < ZR_GLOBAL_CONCAT_PAIR_CACHE_BUCKET_COUNT; bucketIndex++) {
        for (TZrSize depthIndex = 0; depthIndex < ZR_GLOBAL_CONCAT_PAIR_CACHE_BUCKET_DEPTH; depthIndex++) {
            ZrStringConcatPairCacheEntry *entry = &global->stringConcatPairCache[bucketIndex][depthIndex];

            garbage_collector_rewrite_string_slot(&entry->left);
            garbage_collector_rewrite_string_slot(&entry->right);
            garbage_collector_rewrite_string_slot(&entry->result);
        }
    }

    if (global->stringTable != ZR_NULL) {
        /*
         * Interned short strings now stay at stable addresses across the accepted
         * minor-promotion and old-compaction paths, so the weak short-string list
         * does not need a forwarding rewrite walk here.
         */
        if (global->garbageCollector != ZR_NULL &&
            global->garbageCollector->collectionPhase == ZR_GARBAGE_COLLECT_COLLECTION_PHASE_MINOR_EVACUATE) {
            work += garbage_collector_prune_weak_strings(state, ZR_TRUE);
        } else {
            work += garbage_collector_rewrite_string_table_keys(&global->stringTable->stringHashSet);
        }
    }

    if (global->garbageCollector != ZR_NULL) {
        work += garbage_collector_rewrite_raw_object_registry(global->garbageCollector->ignoredObjects,
                                                              global->garbageCollector->ignoredObjectCount,
                                                              ZR_TRUE);
        work += garbage_collector_rewrite_raw_object_registry(global->garbageCollector->rememberedObjects,
                                                              global->garbageCollector->rememberedObjectCount,
                                                              ZR_FALSE);
    }
    work += garbage_collector_rewrite_domain_roots(global->gcDomain);
    work += garbage_collector_rewrite_domain_mutators(global->gcDomain);
    work += garbage_collector_rewrite_domain_mutator_frames(
            state, global->gcDomain);

    return work;
}

static void garbage_collector_minor_target_for_object(SZrGarbageCollector *collector,
                                                      const SZrRawObject *object,
                                                      EZrGarbageCollectRegionKind *outRegionKind,
                                                      EZrGarbageCollectStorageKind *outStorageKind,
                                                      EZrGarbageCollectGenerationalObjectStatus *outGenerationalStatus,
                                                      EZrGarbageCollectPromotionReason *outPromotionReason,
                                                      TZrUInt32 *outSurvivalAge) {
    TZrUInt32 newAge = object->garbageCollectMark.survivalAge + 1u;
    EZrGarbageCollectPromotionReason reason = object->garbageCollectMark.promotionReason;

    if (reason == ZR_GARBAGE_COLLECT_PROMOTION_REASON_NONE) {
        reason = ZR_GARBAGE_COLLECT_PROMOTION_REASON_SURVIVAL;
    }

    if (object->garbageCollectMark.pinFlags != ZR_GARBAGE_COLLECT_PIN_KIND_NONE) {
        *outRegionKind = ZR_GARBAGE_COLLECT_REGION_KIND_PINNED;
        *outStorageKind = ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_PINNED;
        *outGenerationalStatus = ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_ALIVE;
        *outPromotionReason = object->garbageCollectMark.promotionReason != ZR_GARBAGE_COLLECT_PROMOTION_REASON_NONE
                                      ? object->garbageCollectMark.promotionReason
                                      : ZR_GARBAGE_COLLECT_PROMOTION_REASON_PINNED;
        *outSurvivalAge = newAge;
        return;
    }

    if (object->garbageCollectMark.escapeFlags != ZR_GARBAGE_COLLECT_ESCAPE_KIND_NONE ||
        newAge >= collector->survivorAgeThreshold) {
        *outRegionKind = ZR_GARBAGE_COLLECT_REGION_KIND_OLD;
        *outStorageKind = ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE;
        *outGenerationalStatus = ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_ALIVE;
        *outPromotionReason = object->garbageCollectMark.promotionReason != ZR_GARBAGE_COLLECT_PROMOTION_REASON_NONE
                                      ? object->garbageCollectMark.promotionReason
                                      : reason;
        *outSurvivalAge = newAge;
        return;
    }

    *outRegionKind = ZR_GARBAGE_COLLECT_REGION_KIND_SURVIVOR;
    *outStorageKind = ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE;
    *outGenerationalStatus = ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_SURVIVAL;
    *outPromotionReason = ZR_GARBAGE_COLLECT_PROMOTION_REASON_SURVIVAL;
    *outSurvivalAge = newAge;
}

static TZrBool garbage_collector_object_supports_evacuation(SZrState *state, SZrRawObject *object) {
    if (state == ZR_NULL || object == ZR_NULL) {
        return ZR_FALSE;
    }

    /* Stack/native lease tokens keep their borrowed address until Release.
     * No storage/region change is required when acquiring an ordinary root. */
    if (object->garbageCollectMark.temporaryRootRefCount != 0) return ZR_FALSE;

    switch (object->type) {
        case ZR_RAW_OBJECT_TYPE_STRING:
        case ZR_RAW_OBJECT_TYPE_OBJECT:
        case ZR_RAW_OBJECT_TYPE_ARRAY:
        case ZR_RAW_OBJECT_TYPE_BUFFER:
        case ZR_RAW_OBJECT_TYPE_CLOSURE:
        case ZR_RAW_OBJECT_TYPE_NATIVE_DATA:
            return ZR_TRUE;
        case ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE: {
            SZrClosureValue *closureValue = ZR_CAST_VM_CLOSURE_VALUE(state, object);
            return closureValue != ZR_NULL && ZrCore_ClosureValue_IsClosed(closureValue);
        }
        default:
            return ZR_FALSE;
    }
}

static ZR_FORCE_INLINE TZrBool garbage_collector_should_reassign_minor_in_place(const SZrRawObject *object) {
    if (object == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (object->type) {
        case ZR_RAW_OBJECT_TYPE_STRING:
        case ZR_RAW_OBJECT_TYPE_OBJECT:
        case ZR_RAW_OBJECT_TYPE_ARRAY:
        case ZR_RAW_OBJECT_TYPE_BUFFER:
        case ZR_RAW_OBJECT_TYPE_CLOSURE:
        case ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE:
        case ZR_RAW_OBJECT_TYPE_NATIVE_DATA:
            /*
             * Minor promotion only changes generational/region metadata; these objects
             * already participate in the post-mark rewrite pass and the promoted-object
             * remembered-set registration. Because the runtime stores objects as
             * individually allocated nodes instead of bump-pointer semispaces, keeping
             * the address stable avoids clone+root-rewrite+from-space-free churn
             * without removing any required graph rewrite work.
             */
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static ZR_FORCE_INLINE void garbage_collector_apply_minor_target(SZrGarbageCollector *collector,
                                                                 SZrRawObject *object,
                                                                 TZrUInt32 regionId,
                                                                 TZrSize regionDescriptorIndex,
                                                                 EZrGarbageCollectRegionKind regionKind,
                                                                 EZrGarbageCollectStorageKind storageKind,
                                                                 EZrGarbageCollectGenerationalObjectStatus generationalStatus,
                                                                 EZrGarbageCollectPromotionReason promotionReason,
                                                                 TZrUInt32 survivalAge) {
    ZrCore_RawObject_SetStorageKind(object, storageKind);
    ZrCore_RawObject_SetRegionKind(object, regionKind);
    object->garbageCollectMark.regionId = regionId;
    object->garbageCollectMark.regionDescriptorIndex = regionDescriptorIndex;
    object->garbageCollectMark.generationalStatus = generationalStatus;
    object->garbageCollectMark.promotionReason = promotionReason;
    object->garbageCollectMark.survivalAge = survivalAge;
    object->garbageCollectMark.generation = collector->gcGeneration;
    object->garbageCollectMark.minorScanEpoch = collector->minorCollectionEpoch;
}

static void garbage_collector_reassign_minor_target(SZrState *state,
                                                 SZrRawObject *object,
                                                 EZrGarbageCollectRegionKind regionKind,
                                                 EZrGarbageCollectStorageKind storageKind,
                                                 EZrGarbageCollectGenerationalObjectStatus generationalStatus,
                                                 EZrGarbageCollectPromotionReason promotionReason,
                                                 TZrUInt32 survivalAge,
                                                 TZrSize objectSize) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    TZrUInt32 previousRegionId = object->garbageCollectMark.regionId;
    TZrUInt32 regionId;
    TZrSize regionDescriptorIndex;

    if (!garbage_collector_try_release_region_allocation_fast(collector,
                                                              previousRegionId,
                                                              object->garbageCollectMark.regionDescriptorIndex,
                                                              objectSize)) {
        garbage_collector_release_region_allocation_cached(state->global,
                                                           previousRegionId,
                                                           object->garbageCollectMark.regionDescriptorIndex,
                                                           objectSize);
    }

    if (regionKind == ZR_GARBAGE_COLLECT_REGION_KIND_OLD) {
        regionId = garbage_collector_try_allocate_old_region_id_current_fast(
                collector, objectSize, &regionDescriptorIndex);
        if (regionId == 0u) {
            regionId = garbage_collector_allocate_old_region_id_cached(
                    state->global, objectSize, &regionDescriptorIndex);
        }
    } else {
        regionId = garbage_collector_try_allocate_region_id_current_fast(
                collector, regionKind, objectSize, &regionDescriptorIndex);
        if (regionId == 0u) {
            regionId = garbage_collector_allocate_region_id_cached(
                    state->global, regionKind, objectSize, &regionDescriptorIndex);
        }
    }
    garbage_collector_apply_minor_target(collector,
                                         object,
                                         regionId,
                                         regionDescriptorIndex,
                                         regionKind,
                                         storageKind,
                                         generationalStatus,
                                         promotionReason,
                                         survivalAge);
}

static ZR_FORCE_INLINE TZrBool garbage_collector_reassign_old_compaction_target(SZrState *state,
                                                                                 SZrRawObject *object,
                                                                                 TZrSize objectSize) {
    SZrGarbageCollector *collector;
    TZrUInt32 previousRegionId;
    TZrUInt32 regionId;
    TZrSize regionDescriptorIndex;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL ||
        object == ZR_NULL || objectSize == 0u) {
        return ZR_FALSE;
    }

    collector = state->global->garbageCollector;
    previousRegionId = object->garbageCollectMark.regionId;
    if (!garbage_collector_try_release_region_allocation_fast(collector,
                                                              previousRegionId,
                                                              object->garbageCollectMark.regionDescriptorIndex,
                                                              objectSize)) {
        garbage_collector_release_region_allocation_cached(state->global,
                                                           previousRegionId,
                                                           object->garbageCollectMark.regionDescriptorIndex,
                                                           objectSize);
    }

    regionId = garbage_collector_try_allocate_old_region_id_current_fast(
            collector, objectSize, &regionDescriptorIndex);
    if (regionId == 0u) {
        regionId = garbage_collector_allocate_old_region_id_cached(
                state->global, objectSize, &regionDescriptorIndex);
    }
    if (regionId == 0u) {
        return ZR_FALSE;
    }

    object->garbageCollectMark.regionId = regionId;
    object->garbageCollectMark.regionDescriptorIndex = regionDescriptorIndex;
    object->garbageCollectMark.generation = collector->gcGeneration;
    object->garbageCollectMark.minorScanEpoch = collector->minorCollectionEpoch;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrPtr garbage_collector_allocate_evacuation_clone_memory(
        SZrState *state,
        TZrSize objectSize) {
    TZrPtr cloneMemory;

    if (state == ZR_NULL || state->global == ZR_NULL || objectSize == 0u) {
        return ZR_NULL;
    }

    /*
     * Evacuation moves an existing live object and frees the from-space copy in the
     * same collection. Avoid charging GC debt or attempting recursive GC from this
     * hot internal path; an allocation failure here is terminal anyway.
     */
    cloneMemory = ZrCore_Memory_RawMallocWithType(state->global, objectSize, ZR_MEMORY_NATIVE_TYPE_OBJECT);
    if (ZR_UNLIKELY(cloneMemory == ZR_NULL)) {
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
    }
    return cloneMemory;
}

static ZR_FORCE_INLINE void garbage_collector_clone_object_raw_int_storage(
        SZrState *state,
        SZrRawObject *sourceObject,
        SZrRawObject *cloneObject,
        TZrSize objectSize) {
    SZrObject *sourceCoreObject;
    SZrObject *cloneCoreObject;
    TZrSize rawBytes;
    TZrInt64 *cloneData;

    if (state == ZR_NULL || state->global == ZR_NULL || sourceObject == ZR_NULL || cloneObject == ZR_NULL ||
        objectSize < sizeof(SZrObject) ||
        (sourceObject->type != ZR_RAW_OBJECT_TYPE_ARRAY && sourceObject->type != ZR_RAW_OBJECT_TYPE_OBJECT)) {
        return;
    }

    sourceCoreObject = ZR_CAST(SZrObject *, sourceObject);
    cloneCoreObject = ZR_CAST(SZrObject *, cloneObject);
    cloneCoreObject->superArrayStorageMode = sourceCoreObject->superArrayStorageMode;
    cloneCoreObject->superArrayStorageGeneration = sourceCoreObject->superArrayStorageGeneration;
    if (sourceCoreObject->superArrayRawIntData == ZR_NULL ||
        sourceCoreObject->superArrayStorageMode != ZR_SUPER_ARRAY_STORAGE_MODE_RAW_CANONICAL ||
        sourceCoreObject->superArrayRawIntCapacity == 0 ||
        sourceCoreObject->superArrayRawIntLength > sourceCoreObject->superArrayRawIntCapacity ||
        sourceCoreObject->superArrayRawIntCapacity > (ZR_MAX_SIZE / sizeof(TZrInt64))) {
        cloneCoreObject->superArrayRawIntData = ZR_NULL;
        cloneCoreObject->superArrayRawIntLength = 0;
        cloneCoreObject->superArrayRawIntCapacity = 0;
        cloneCoreObject->superArrayStorageMode = sourceCoreObject->superArrayStorageMode;
        cloneCoreObject->superArrayRawIntDirty = ZR_FALSE;
        return;
    }

    rawBytes = sourceCoreObject->superArrayRawIntCapacity * sizeof(TZrInt64);
    cloneData = (TZrInt64 *)ZrCore_Memory_RawMallocWithType(state->global, rawBytes, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (cloneData == ZR_NULL) {
        /* The preceding object copy aliases the source sidecar. Clear that
         * alias and release the unlinked clone before unwinding. */
        cloneCoreObject->superArrayRawIntData = ZR_NULL;
        cloneCoreObject->superArrayRawIntLength = 0u;
        cloneCoreObject->superArrayRawIntCapacity = 0u;
        cloneCoreObject->superArrayStorageMode = ZR_SUPER_ARRAY_STORAGE_MODE_NONE;
        cloneCoreObject->superArrayRawIntDirty = ZR_FALSE;
        ZrCore_Memory_RawFreeWithType(state->global,
                                      cloneObject,
                                      objectSize,
                                      ZR_MEMORY_NATIVE_TYPE_OBJECT);
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
        return;
    }

    if (sourceCoreObject->superArrayRawIntLength > 0) {
        ZrCore_Memory_RawCopy(cloneData,
                              sourceCoreObject->superArrayRawIntData,
                              sourceCoreObject->superArrayRawIntLength * sizeof(TZrInt64));
    }
    cloneCoreObject->superArrayRawIntData = cloneData;
    cloneCoreObject->superArrayRawIntLength = sourceCoreObject->superArrayRawIntLength;
    cloneCoreObject->superArrayRawIntCapacity = sourceCoreObject->superArrayRawIntCapacity;
    cloneCoreObject->superArrayRawIntDirty = sourceCoreObject->superArrayRawIntDirty;
}

static SZrRawObject *garbage_collector_clone_for_minor_evacuation(
        SZrState *state,
        SZrRawObject *object,
        TZrSize objectSize,
        EZrGarbageCollectRegionKind regionKind,
        EZrGarbageCollectStorageKind storageKind,
        EZrGarbageCollectGenerationalObjectStatus generationalStatus,
        EZrGarbageCollectPromotionReason promotionReason,
        TZrUInt32 survivalAge) {
    SZrGlobalState *global;
    SZrGarbageCollector *collector;
    TZrPtr cloneMemory;
    SZrRawObject *cloneObject;
    SZrRawObject *insertedNext;
    TZrUInt32 cloneRegionId;
    TZrSize cloneRegionDescriptorIndex;
    TZrBool wasClosedClosureValue = ZR_FALSE;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL || object == ZR_NULL ||
        objectSize == 0u) {
        return ZR_NULL;
    }

    global = state->global;
    collector = global->garbageCollector;
    if (object->type == ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE) {
        wasClosedClosureValue = ZrCore_ClosureValue_IsClosed(ZR_CAST_VM_CLOSURE_VALUE(state, object));
    }

    cloneMemory = garbage_collector_allocate_evacuation_clone_memory(state, objectSize);
    cloneObject = ZR_CAST_RAW_OBJECT(cloneMemory);
    if (cloneObject == ZR_NULL) {
        return ZR_NULL;
    }

    if (regionKind == ZR_GARBAGE_COLLECT_REGION_KIND_OLD &&
        storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE) {
        cloneRegionId = garbage_collector_try_allocate_old_region_id_current_fast(
                collector, objectSize, &cloneRegionDescriptorIndex);
        if (cloneRegionId == 0u) {
            cloneRegionId = garbage_collector_allocate_old_region_id_cached(
                    global, objectSize, &cloneRegionDescriptorIndex);
        }
    } else {
        cloneRegionId = garbage_collector_try_allocate_region_id_current_fast(
                collector, regionKind, objectSize, &cloneRegionDescriptorIndex);
        if (cloneRegionId == 0u) {
            cloneRegionId = garbage_collector_allocate_region_id_cached(
                    global, regionKind, objectSize, &cloneRegionDescriptorIndex);
        }
    }
    insertedNext = collector->gcObjectList;
    ZrCore_Memory_RawCopy(cloneObject, object, objectSize);
    garbage_collector_clone_object_raw_int_storage(state, object, cloneObject, objectSize);
    cloneObject->next = insertedNext;
    collector->gcObjectList = cloneObject;
    cloneObject->gcList = ZR_NULL;
    cloneObject->garbageCollectMark.forwardingAddress = ZR_NULL;
    cloneObject->garbageCollectMark.forwardingRefLocation = ZR_NULL;
    garbage_collector_apply_minor_target(collector,
                                         cloneObject,
                                         cloneRegionId,
                                         cloneRegionDescriptorIndex,
                                         regionKind,
                                         storageKind,
                                         generationalStatus,
                                         promotionReason,
                                         survivalAge);

    if (cloneObject->type == ZR_RAW_OBJECT_TYPE_CLOSURE_VALUE) {
        SZrClosureValue *closureValue = ZR_CAST_VM_CLOSURE_VALUE(state, cloneObject);

        if (closureValue != ZR_NULL && wasClosedClosureValue) {
            closureValue->value.valuePointer = ZR_CAST_STACK_VALUE(&closureValue->link.closedValue);
        }
    }

    object->garbageCollectMark.forwardingAddress = cloneObject;
    object->garbageCollectMark.forwardingRefLocation = ZR_NULL;
    return cloneObject;
}

static ZR_FORCE_INLINE TZrBool garbage_collector_object_is_live_after_major(const SZrGarbageCollector *collector,
                                                                            const SZrRawObject *object) {
    if (collector == ZR_NULL || object == ZR_NULL) {
        return ZR_FALSE;
    }
    if (object->type >= ZR_RAW_OBJECT_TYPE_CLOSURE_ENUM_MAX ||
        object->type == ZR_RAW_OBJECT_TYPE_INVALID) {
        return ZR_FALSE;
    }
    if (object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED) {
        return ZR_FALSE;
    }

    return !garbage_collector_object_is_unreferenced_fast(collector, object);
}

static ZR_FORCE_INLINE TZrBool garbage_collector_object_can_old_compact(SZrGarbageCollector *collector,
                                                                        SZrState *state,
                                                                        SZrRawObject *object) {
    if (collector == ZR_NULL || state == ZR_NULL || object == ZR_NULL) {
        return ZR_FALSE;
    }

    if (object->garbageCollectMark.storageKind != ZR_GARBAGE_COLLECT_STORAGE_KIND_OLD_MOVABLE ||
        object->garbageCollectMark.regionKind != ZR_GARBAGE_COLLECT_REGION_KIND_OLD) {
        return ZR_FALSE;
    }
    if (!garbage_collector_object_is_live_after_major(collector, object)) {
        return ZR_FALSE;
    }

    if (garbage_collector_ignore_registry_contains(collector, object) ||
        object->ownershipControl != ZR_NULL ||
        object->traceGcFunction != ZR_NULL ||
        object->scanMarkGcFunction != ZR_NULL) {
        return ZR_FALSE;
    }

    return garbage_collector_object_supports_evacuation(state, object);
}

static SZrGarbageCollectRegionDescriptor *garbage_collector_find_old_compaction_region_descriptor(
        SZrGarbageCollector *collector,
        SZrRawObject *object) {
    TZrSize regionDescriptorIndex;

    if (collector == ZR_NULL || collector->regions == ZR_NULL || object == ZR_NULL ||
        object->garbageCollectMark.regionId == 0u) {
        return ZR_NULL;
    }

    regionDescriptorIndex = object->garbageCollectMark.regionDescriptorIndex;
    if (regionDescriptorIndex < collector->regionCount) {
        SZrGarbageCollectRegionDescriptor *region = &collector->regions[regionDescriptorIndex];

        if (region->id == object->garbageCollectMark.regionId) {
            return region;
        }
    }

    for (regionDescriptorIndex = 0; regionDescriptorIndex < collector->regionCount; regionDescriptorIndex++) {
        SZrGarbageCollectRegionDescriptor *region = &collector->regions[regionDescriptorIndex];

        if (region->id == object->garbageCollectMark.regionId) {
            object->garbageCollectMark.regionDescriptorIndex = regionDescriptorIndex;
            return region;
        }
    }

    return ZR_NULL;
}

static TZrUInt32 garbage_collector_next_old_compaction_scan_epoch(SZrGarbageCollector *collector) {
    TZrSize index;

    if (collector == ZR_NULL) {
        return 0u;
    }

    collector->oldCompactionScanEpoch++;
    if (collector->oldCompactionScanEpoch != 0u) {
        return collector->oldCompactionScanEpoch;
    }

    for (index = 0; index < collector->regionCount; index++) {
        collector->regions[index].compactionSeenEpoch = 0u;
    }
    collector->oldCompactionScanEpoch = 1u;
    return collector->oldCompactionScanEpoch;
}

static TZrBool garbage_collector_old_compactable_region_seen_before(SZrGarbageCollector *collector,
                                                                    SZrState *state,
                                                                    SZrRawObject *head,
                                                                    const SZrRawObject *limit,
                                                                    TZrUInt32 regionId) {
    SZrRawObject *object = head;

    while (object != ZR_NULL && object != limit) {
        if (garbage_collector_object_can_old_compact(collector, state, object) &&
            object->garbageCollectMark.regionId == regionId) {
            return ZR_TRUE;
        }
        object = object->next;
    }

    return ZR_FALSE;
}

static TZrUInt64 garbage_collector_old_region_capacity(const SZrGarbageCollector *collector) {
    TZrUInt64 youngCapacity;
    TZrUInt64 multiplier;
    TZrUInt64 oldCapacity;

    if (collector == ZR_NULL) {
        return 1u;
    }

    youngCapacity = collector->youngRegionSize > 0 ? collector->youngRegionSize : 1u;
    multiplier = collector->youngRegionCountTarget > 0 ? collector->youngRegionCountTarget : 1u;
    oldCapacity = youngCapacity * multiplier;
    return oldCapacity > 0 ? oldCapacity : youngCapacity;
}

static TZrBool garbage_collector_should_compact_old_regions(SZrState *state, TZrBool forceCompact) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrUInt64 liveBytes = 0u;
    TZrUInt64 capacity;
    TZrUInt64 fragmentationPercent;
    TZrUInt32 liveRegionCount = 0u;
    TZrUInt32 compactionScanEpoch;

    if (forceCompact) {
        return ZR_TRUE;
    }

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return ZR_FALSE;
    }

    collector = state->global->garbageCollector;
    if (collector->fragmentationCompactThreshold >= 100u) {
        return ZR_FALSE;
    }

    compactionScanEpoch = garbage_collector_next_old_compaction_scan_epoch(collector);
    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        if (garbage_collector_object_can_old_compact(collector, state, object)) {
            SZrGarbageCollectRegionDescriptor *region;

            liveBytes += (TZrUInt64)garbage_collector_get_object_base_size_fast(object);
            if (object->garbageCollectMark.regionId != 0u) {
                region = garbage_collector_find_old_compaction_region_descriptor(collector, object);
                if (region != ZR_NULL) {
                    if (region->compactionSeenEpoch != compactionScanEpoch) {
                        region->compactionSeenEpoch = compactionScanEpoch;
                        liveRegionCount++;
                    }
                } else if (!garbage_collector_old_compactable_region_seen_before(collector,
                                                                                 state,
                                                                                 collector->gcObjectList,
                                                                                 object,
                                                                                 object->garbageCollectMark.regionId)) {
                    /*
                     * Live objects normally carry a valid region descriptor index. Keep the old prefix-scan
                     * behavior only as a consistency fallback when legacy/stale metadata cannot be resolved.
                     */
                    liveRegionCount++;
                }
            }
        }
        object = object->next;
    }

    if (liveBytes == 0u || liveRegionCount <= 1u) {
        return ZR_FALSE;
    }

    capacity = garbage_collector_old_region_capacity(collector) * (TZrUInt64)liveRegionCount;
    if (capacity <= liveBytes) {
        return ZR_FALSE;
    }

    fragmentationPercent = (capacity - liveBytes) * 100u / capacity;
    return fragmentationPercent >= collector->fragmentationCompactThreshold;
}

static TZrSize garbage_collector_run_old_compaction(SZrState *state) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrSize work = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return 0;
    }

    collector = state->global->garbageCollector;
    garbage_collector_clear_forwarding_metadata(collector);
    collector->currentOldRegionId = 0u;
    collector->currentOldRegionIndex = ZR_MAX_SIZE;
    collector->currentOldRegionUsedBytes = 0u;

    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        SZrRawObject *nextObject = object->next;

        /*
         * GC objects are individually allocated nodes, not semispace bump ranges.
         * Old-space compaction only needs to repack logical region bookkeeping, so
         * compactable objects can keep stable addresses and avoid clone+rewrite+free.
         */
        if (garbage_collector_object_can_old_compact(collector, state, object) &&
            garbage_collector_reassign_old_compaction_target(
                    state, object, garbage_collector_get_object_base_size_fast(object))) {
            work++;
        }

        object = nextObject;
    }
    return work;
}

static TZrSize garbage_collector_estimate_old_compaction_work(
        SZrState *state) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrSize work = 0u;

    if (state == ZR_NULL || state->global == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL) {
        return 0u;
    }
    collector = state->global->garbageCollector;
    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        if (garbage_collector_object_can_old_compact(
                    collector, state, object)) {
            work++;
        }
        object = object->next;
    }
    return work;
}

static TZrSize garbage_collector_run_minor_evacuation(SZrState *state) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrRawObject *object = collector->gcObjectList;
    TZrSize work = 0;

    while (object != ZR_NULL && object != collector->minorOldBoundary) {
        SZrRawObject *nextObject = object->next;

        if (object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE) {
            if (garbage_collector_object_is_live_in_minor(object)) {
                EZrGarbageCollectRegionKind regionKind;
                EZrGarbageCollectStorageKind storageKind;
                EZrGarbageCollectGenerationalObjectStatus generationalStatus;
                EZrGarbageCollectPromotionReason promotionReason;
                TZrUInt32 survivalAge;
                TZrSize objectSize = garbage_collector_get_object_base_size_fast(object);

                garbage_collector_minor_target_for_object(collector,
                                                          object,
                                                          &regionKind,
                                                          &storageKind,
                                                          &generationalStatus,
                                                          &promotionReason,
                                                          &survivalAge);
                if (garbage_collector_object_supports_evacuation(state, object) &&
                    !garbage_collector_should_reassign_minor_in_place(object)) {
                    SZrRawObject *promotedObject = garbage_collector_clone_for_minor_evacuation(state,
                                                                                                 object,
                                                                                                 objectSize,
                                                                                                 regionKind,
                                                                                                 storageKind,
                                                                                                 generationalStatus,
                                                                                                 promotionReason,
                                                                                                 survivalAge);

                    if (promotedObject != ZR_NULL) {
                        ZrCore_Profile_RecordMemoryFromState(state,
                                                             ZR_PROFILE_MEMORY_PROMOTED_BYTES,
                                                             (TZrUInt64)objectSize);
                        garbage_collector_remember_promoted_minor_object(state, promotedObject);
                        work++;
                    }
                } else {
                    garbage_collector_reassign_minor_target(state,
                                                            object,
                                                            regionKind,
                                                            storageKind,
                                                            generationalStatus,
                                                            promotionReason,
                                                            survivalAge,
                                                            objectSize);
                    garbage_collector_remember_promoted_minor_object(state, object);
                    ZrCore_Profile_RecordMemoryFromState(state,
                                                         ZR_PROFILE_MEMORY_PROMOTED_BYTES,
                                                         (TZrUInt64)objectSize);
                    work++;
                }
            } else {
                object->garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_UNREFERENCED;
            }
        }

        object = nextObject;
    }

    return work;
}

static TZrSize garbage_collector_rewrite_minor_forwarding(SZrState *state) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrSize work = 0;

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->garbageCollector == ZR_NULL) {
        return 0;
    }

    collector = state->global->garbageCollector;
    work += garbage_collector_rewrite_forwarded_roots(state);

    TZrSize index = 0u;
    object = collector->minorRewriteOverflow ? collector->gcObjectList :
             (collector->minorRewriteCount ? collector->minorRewriteObjects[0] : ZR_NULL);
    while (object != ZR_NULL) {
        SZrRawObject *next = collector->minorRewriteOverflow ? object->next :
                (++index < collector->minorRewriteCount ? collector->minorRewriteObjects[index] : ZR_NULL);
        if (!collector->minorRewriteOverflow && object->garbageCollectMark.forwardingAddress != ZR_NULL)
            object = object->garbageCollectMark.forwardingAddress;
        if (object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_UNREFERENCED &&
            object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED &&
            object->garbageCollectMark.forwardingAddress == ZR_NULL &&
            garbage_collector_object_can_hold_gc_references(object) &&
            (!collector->minorRewriteOverflow || collector->minorCollectionEpoch == 0u ||
             object->garbageCollectMark.minorScanEpoch == collector->minorCollectionEpoch)) {
            /*
             * After root/registry slots are redirected, forwarded from-space originals are
             * about to be freed. Only objects reached by the current minor mark/evacuation
             * pass can still hold stale from-space interior pointers.
             */
            work += garbage_collector_rewrite_object_graph(state, object);
        }
        object = next;
    }

    return work;
}

static TZrSize garbage_collector_free_minor_from_space(SZrState *state) {
    SZrGarbageCollector *collector = state->global->garbageCollector;
    SZrRawObject **current = &collector->gcObjectList;
    TZrSize work = 0;

    while (*current != ZR_NULL && *current != collector->minorOldBoundary) {
        SZrRawObject *object = *current;
        TZrBool shouldFree = ZR_FALSE;

        if (object->garbageCollectMark.storageKind == ZR_GARBAGE_COLLECT_STORAGE_KIND_YOUNG_MOVABLE) {
            shouldFree = object->garbageCollectMark.forwardingAddress != ZR_NULL ||
                         object->garbageCollectMark.status ==
                                 ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_UNREFERENCED;
        }

        if (shouldFree) {
            *current = object->next;
            garbage_collector_free_object(state, object);
            work++;
            continue;
        }

        current = &object->next;
    }

    garbage_collector_consolidate_minor_prefix(collector);
    return work;
}

/* Embedded functions are not on gcObjectList. A forced major collection may
 * restart marking without changing the generation, so their old black/gray
 * marks must be discarded along with their allocated owner's marks. */
static TZrSize garbage_collector_reset_embedded_function_marks(
        SZrGarbageCollector *collector, SZrFunction *function) {
    TZrSize work = 0u;
    for (TZrUInt32 index = 0u; index < function->childFunctionLength; ++index) {
        SZrFunction *child = &function->childFunctionList[index];
        if (child->super.type != ZR_RAW_OBJECT_TYPE_FUNCTION ||
            ZrCore_RawObject_IsReleased(&child->super)) {
            continue;
        }
        child->super.garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED;
        child->super.garbageCollectMark.generation = collector->gcGeneration;
        child->super.gcList = ZR_NULL;
        work += 1u + garbage_collector_reset_embedded_function_marks(collector, child);
    }
    return work;
}

TZrSize garbage_collector_prepare_major_collection(SZrState *state) {
    SZrGarbageCollector *collector;
    SZrRawObject *object;
    TZrSize work = 0u;

    if (state == ZR_NULL || state->global == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL) {
        return 0u;
    }
    collector = state->global->garbageCollector;
    collector->minorOldBoundary = ZR_NULL;
    garbage_collector_clear_forwarding_metadata(collector);
    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        if (object->type == ZR_RAW_OBJECT_TYPE_FUNCTION && !ZrCore_RawObject_IsReleased(object)) {
            work += garbage_collector_reset_embedded_function_marks(collector, ZR_CAST_FUNCTION(state, object));
        }
        if (object->garbageCollectMark.status == ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_PERMANENT) {
            object->garbageCollectMark.generation = ZR_GC_OTHER_GENERATION(collector);
            object->gcList = ZR_NULL;
            work++;
        } else if (object->garbageCollectMark.status != ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_RELEASED) {
            object->garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED;
            object->garbageCollectMark.generation = collector->gcGeneration;
            object->gcList = ZR_NULL;
            work++;
        }
        object = object->next;
    }
    return work;
}

TZrSize garbage_collector_finish_generational_major_collection(
        SZrState *state,
        TZrBool forceCompact,
        TZrBool *outDidCompact) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;
    TZrSize work = 0;
    TZrSize sweepIterationCount = 0;
    const TZrSize maxSweepIterations = ZR_GC_GENERATIONAL_FULL_SWEEP_ITERATION_LIMIT;
    SZrRawObject **previousSweeper = ZR_NULL;
    SZrRawObject *previousSweepObject = ZR_NULL;
    SZrRawObject *object;
    TZrBool didCompact = ZR_FALSE;
    TZrBool wasConcurrentMajor = collector->concurrentMajorActive;
    TZrUInt64 phaseStartedUs;
    TZrUInt64 phaseDurationUs;

    if (outDidCompact != ZR_NULL) {
        *outDidCompact = ZR_FALSE;
    }

    collector->collectionPhase = ZR_GARBAGE_COLLECT_COLLECTION_PHASE_MAJOR_REMARK;
    collector->statsSnapshot.collectionPhase = collector->collectionPhase;
    phaseStartedUs = garbage_collector_now_us();
    work += garbage_collector_atomic(state, ZR_FALSE);
    phaseDurationUs = garbage_collector_now_us() - phaseStartedUs;
    if (phaseDurationUs == 0u) {
        phaseDurationUs = 1u;
    }
    if (wasConcurrentMajor) {
        ZrCore_Profile_RecordPauseFromState(state, phaseDurationUs);
        collector->statsSnapshot.concurrentMajorRemarkPauseCount++;
        collector->statsSnapshot.concurrentMajorRemarkPauseTotalUs +=
                phaseDurationUs;
        if (collector->statsSnapshot.concurrentMajorRemarkPauseMaxUs <
            phaseDurationUs) {
            collector->statsSnapshot.concurrentMajorRemarkPauseMaxUs =
                    phaseDurationUs;
        }
    }

    collector->collectionPhase = ZR_GARBAGE_COLLECT_COLLECTION_PHASE_SWEEP;
    collector->statsSnapshot.collectionPhase = collector->collectionPhase;
    garbage_collector_enter_sweep(state);

    while (collector->gcRunningStatus != ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END) {
        if (++sweepIterationCount > maxSweepIterations) {
            collector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END;
            collector->gcObjectListSweeper = ZR_NULL;
            break;
        }

        if (collector->gcObjectListSweeper == previousSweeper && previousSweeper != ZR_NULL &&
            *previousSweeper == previousSweepObject) {
            collector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END;
            collector->gcObjectListSweeper = ZR_NULL;
            break;
        }
        previousSweeper = collector->gcObjectListSweeper;
        previousSweepObject = previousSweeper != ZR_NULL ? *previousSweeper : ZR_NULL;
        sweepIterationCount = 0u;
        garbage_collector_sweep_step(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END, NULL);
    }

    garbage_collector_check_sizes(state, global);
    while (collector->waitToReleaseObjectList != ZR_NULL) {
        garbage_collector_run_a_few_finalizers(state, ZR_GC_FINALIZER_BATCH_MAX);
    }

    object = collector->gcObjectList;
    while (object != ZR_NULL) {
        if (!garbage_collector_object_is_unreferenced_fast(collector, object) &&
            object->garbageCollectMark.generationalStatus == ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_NEW) {
            object->garbageCollectMark.generationalStatus = ZR_GARBAGE_COLLECT_GENERATIONAL_OBJECT_STATUS_SURVIVAL;
        }
        object = object->next;
    }

    if (garbage_collector_should_compact_old_regions(state, forceCompact)) {
        TZrSize estimatedWork =
                garbage_collector_estimate_old_compaction_work(state);

        if (!forceCompact &&
            (collector->pauseBudgetUs == 0u ||
             (TZrUInt64)estimatedWork > collector->pauseBudgetUs)) {
            collector->statsSnapshot.compactDeferredCount++;
        } else {
            collector->collectionPhase =
                    ZR_GARBAGE_COLLECT_COLLECTION_PHASE_COMPACT;
            collector->statsSnapshot.collectionPhase = collector->collectionPhase;
            phaseStartedUs = garbage_collector_now_us();
            work += garbage_collector_run_old_compaction(state);
            phaseDurationUs = garbage_collector_now_us() - phaseStartedUs;
            if (phaseDurationUs == 0u) {
                phaseDurationUs = 1u;
            }
            collector->statsSnapshot.compactPauseCount++;
            collector->statsSnapshot.compactPauseTotalUs += phaseDurationUs;
            if (collector->statsSnapshot.compactPauseMaxUs < phaseDurationUs) {
                collector->statsSnapshot.compactPauseMaxUs = phaseDurationUs;
            }
            ZrCore_Profile_RecordPauseFromState(state, phaseDurationUs);
            garbage_collector_check_sizes(state, global);
            didCompact = ZR_TRUE;
        }
    }

    collector->waitToScanObjectList = ZR_NULL;
    collector->waitToScanAgainObjectList = ZR_NULL;
    collector->waitToReleaseObjectList = ZR_NULL;
    collector->releasedObjectList = ZR_NULL;
    collector->gcObjectListSweeper = ZR_NULL;
    collector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED;
    collector->aliveMemories = (TZrSize)garbage_collector_old_live_bytes(collector);

    if (outDidCompact != ZR_NULL) {
        *outDidCompact = didCompact;
    }

    return work;
}

static TZrSize garbage_collector_run_generational_major_collection(SZrState *state,
                                                                   TZrBool forceCompact,
                                                                   TZrBool *outDidCompact) {
    SZrGarbageCollector *collector;
    TZrSize work;

    if (state == ZR_NULL || state->global == ZR_NULL ||
        state->global->garbageCollector == ZR_NULL) {
        if (outDidCompact != ZR_NULL) {
            *outDidCompact = ZR_FALSE;
        }
        return 0u;
    }

    collector = state->global->garbageCollector;
    work = garbage_collector_prepare_major_collection(state);
    collector->collectionPhase =
            ZR_GARBAGE_COLLECT_COLLECTION_PHASE_MAJOR_MARK_CONCURRENT;
    collector->statsSnapshot.collectionPhase = collector->collectionPhase;
    ZrGarbageCollectorRestartCollection(state);
    work += ZrGarbageCollectorPropagateAll(state);
    work += garbage_collector_finish_generational_major_collection(
            state, forceCompact, outDidCompact);
    return work;
}

TZrSize garbage_collector_run_generational_full(SZrState *state) {
    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_FULL_COLLECTION_COUNT, 1u);
    return garbage_collector_run_generational_major_collection(state, ZR_TRUE, ZR_NULL);
}

TZrSize garbage_collector_process_weak_tables(SZrState *state) {
    return garbage_collector_prune_weak_strings(state, ZR_FALSE);
}

TZrSize garbage_collector_atomic(SZrState *state, TZrBool deferStringPrune) {
    SZrGlobalState *global;
    TZrSize work = 0;
    SZrRawObject *stateObject;

    if (state == ZR_NULL) {
        return 0;
    }

    global = state->global;
    if (global == ZR_NULL || global->garbageCollector == ZR_NULL) {
        return 0;
    }

    global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_ATOMIC;

    stateObject = ZR_CAST_RAW_OBJECT_AS_SUPER(state);
    if (stateObject != ZR_NULL &&
        stateObject->type < ZR_RAW_OBJECT_TYPE_CLOSURE_ENUM_MAX &&
        stateObject->type != ZR_RAW_OBJECT_TYPE_INVALID) {
        ZrGarbageCollectorReallyMarkObject(state, stateObject);
    }

    if (ZrCore_Value_IsGarbageCollectable(&global->loadedModulesRegistry)) {
        garbage_collector_mark_value(state, &global->loadedModulesRegistry);
    }
    if (global->errorPrototype != ZR_NULL) {
        garbage_collector_mark_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->errorPrototype));
    }
    if (global->stackFramePrototype != ZR_NULL) {
        garbage_collector_mark_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->stackFramePrototype));
    }
    if (global->hasUnhandledExceptionHandler &&
        ZrCore_Value_IsGarbageCollectable(&global->unhandledExceptionHandler)) {
        garbage_collector_mark_value(state, &global->unhandledExceptionHandler);
    }

    work += garbage_collector_mark_string_roots(state);
    work += garbage_collector_mark_ignored_roots(state);
    work += garbage_collector_mark_domain_roots(state);

    for (TZrSize i = 0; i < ZR_VALUE_TYPE_ENUM_MAX; i++) {
        if (global->basicTypeObjectPrototype[i] != ZR_NULL) {
            garbage_collector_mark_object(state, ZR_CAST_RAW_OBJECT_AS_SUPER(global->basicTypeObjectPrototype[i]));
        }
    }

    /* Stack stores do not use heap write barriers. Rescan every parked
     * mutator, including attached states outside gcObjectList, at remark. */
    work += garbage_collector_snapshot_concurrent_thread_roots(state);
    work += garbage_collector_snapshot_ignored_trace_roots(state);
    work += ZrGarbageCollectorPropagateAll(state);
    work += garbage_collector_finalize_scanned(state);
    if (!deferStringPrune) work += garbage_collector_process_weak_tables(state);
    else garbage_collector_begin_weak_string_prune(state);
    global->garbageCollector->gcGeneration = ZR_GC_OTHER_GENERATION(global->garbageCollector);
    return work;
}

int garbage_collector_sweep_step(SZrState *state,
                                 EZrGarbageCollectRunningStatus nextstate,
                                 SZrRawObject **nextlist) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;
    int sweepBudget;

    if (collector->gcObjectListSweeper) {
        TZrMemoryOffset olddebt = ZrCore_GarbageCollector_GetDebtSpace(collector);
        TZrUInt64 maxSweepSliceBudget = (TZrUInt64)ZR_GC_SWEEP_SLICE_BUDGET_MAX;
        int count;

        sweepBudget = (collector->gcSweepSliceBudget == 0)
                              ? 1
                              : (collector->gcSweepSliceBudget > maxSweepSliceBudget
                                         ? (int)maxSweepSliceBudget
                                         : (int)collector->gcSweepSliceBudget);
        collector->gcObjectListSweeper =
                garbage_collector_sweep_list(state, collector->gcObjectListSweeper, sweepBudget, &count);
        collector->managedMemories += ZrCore_GarbageCollector_GetDebtSpace(collector) - olddebt;
        if (collector->gcObjectListSweeper != ZR_NULL && *collector->gcObjectListSweeper == ZR_NULL) {
            collector->gcRunningStatus = nextstate;
            collector->gcObjectListSweeper = nextlist;
        }
        return count;
    }

    collector->gcRunningStatus = nextstate;
    collector->gcObjectListSweeper = nextlist;
    return 0;
}

TZrSize garbage_collector_single_step(SZrState *state) {
    SZrGlobalState *global = state->global;
    TZrSize work;

    switch (global->garbageCollector->gcRunningStatus) {
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED:
            ZrGarbageCollectorRestartCollection(state);
            global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION;
            work = 1;
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION:
            if (global->garbageCollector->waitToScanObjectList == NULL) {
                if (global->garbageCollector->waitToScanAgainObjectList != ZR_NULL) {
                    global->garbageCollector->waitToScanObjectList =
                            global->garbageCollector->waitToScanAgainObjectList;
                    global->garbageCollector->waitToScanAgainObjectList = ZR_NULL;
                    work = 0;
                } else {
                    global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_BEFORE_ATOMIC;
                    work = 0;
                }
            } else {
                work = ZrGarbageCollectorPropagateMark(state);
                garbage_collector_scan_finalizers(global, ZR_GC_FINALIZER_SCAN_PER_MARK_STEP);
            }
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_BEFORE_ATOMIC:
            work = garbage_collector_atomic(state, ZR_TRUE);
            garbage_collector_enter_sweep(state);
            global->garbageCollector->gcRunningStatus =
                    ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS;
            global->garbageCollector->managedMemories = global->garbageCollector->managedMemories;
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_OBJECTS:
            if (global->garbageCollector->weakStringPruneActive) {
                work = garbage_collector_weak_string_prune_slice(state);
                if (global->garbageCollector->weakStringPruneActive) break;
            }
            work = garbage_collector_sweep_step(
                    state,
                    ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_WAIT_TO_RELEASE_OBJECTS,
                    &global->garbageCollector->waitToReleaseObjectList);
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_WAIT_TO_RELEASE_OBJECTS:
            work = garbage_collector_sweep_step(
                    state,
                    ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_RELEASED_OBJECTS,
                    &global->garbageCollector->waitToReleaseObjectList);
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_RELEASED_OBJECTS:
            work = garbage_collector_sweep_step(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END, NULL);
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_SWEEP_END:
            garbage_collector_check_sizes(state, global);
            global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_END;
            work = 0;
            break;
        case ZR_GARBAGE_COLLECT_RUNNING_STATUS_END:
            if (global->garbageCollector->waitToReleaseObjectList &&
                !global->garbageCollector->isImmediateGcFlag) {
                global->garbageCollector->stopImmediateGcFlag = 0;
                work = garbage_collector_run_a_few_finalizers(state, ZR_GC_FINALIZER_BATCH_MAX);
            } else {
                global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED;
                work = 0;
            }
            break;
        default:
            return 0;
    }

    return work;
}

TZrBool garbage_collector_is_generational_mode(SZrGlobalState *global) {
    return global->garbageCollector->gcMode == ZR_GARBAGE_COLLECT_MODE_GENERATIONAL ||
           global->garbageCollector->atomicMemories != 0;
}

void garbage_collector_full_inc(SZrState *state, SZrGlobalState *global) {
    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_FULL_COLLECTION_COUNT, 1u);
    garbage_collector_run_until_state(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    garbage_collector_run_until_state(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_FLAG_PROPAGATION);
    global->garbageCollector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_BEFORE_ATOMIC;
    garbage_collector_run_until_state(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_END);
    garbage_collector_run_until_state(state, ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED);
    ZrCore_GarbageCollector_AddDebtSpace(global, -ZR_GC_DEBT_CREDIT_BYTES);
}

TZrBool gcrunning(SZrGlobalState *global) {
    return global->garbageCollector->gcStatus == ZR_GARBAGE_COLLECT_STATUS_RUNNING;
}

void garbage_collector_run_generational_step(SZrState *state) {
    SZrGlobalState *global = state->global;
    SZrGarbageCollector *collector = global->garbageCollector;
    TZrUInt64 oldBytes = garbage_collector_old_live_bytes(collector);
    TZrUInt64 baseline = collector->aliveMemories;
    TZrUInt64 percent = collector->gcPauseThresholdPercent;
    TZrUInt64 threshold;
    TZrSize work = 0;
    TZrBool explicitRequest = (collector->gcFlags & ZR_GC_FLAG_EXPLICIT_COLLECTION_REQUEST) != 0u;
    TZrBool forceFull;
    TZrBool requestMajor;
    TZrBool didCompact = ZR_FALSE;

    /* Compare old-space growth with the last completed major's live size.
     * Comparing the current heap with a multiple of itself never starts a
     * major collection. A floor avoids repeatedly tracing tiny startup heaps. */
    threshold = percent != 0u && baseline > (TZrUInt64)ZR_MAX_MEMORY_OFFSET / percent
            ? (TZrUInt64)ZR_MAX_MEMORY_OFFSET : baseline * percent / 100u;
    if (threshold < 4u * 1024u * 1024u) threshold = 4u * 1024u * 1024u;
    garbage_collector_check_sizes(state, global);

    forceFull = collector->scheduledCollectionKind == ZR_GARBAGE_COLLECT_COLLECTION_KIND_FULL ||
                (!explicitRequest &&
                 collector->heapLimitBytes > 0 &&
                 collector->managedMemories >= collector->heapLimitBytes);
    requestMajor = collector->scheduledCollectionKind == ZR_GARBAGE_COLLECT_COLLECTION_KIND_MAJOR ||
                   (!explicitRequest && oldBytes > threshold);

    if (collector->concurrentMajorActive) {
        if (forceFull) {
            collector->concurrentMajorForceCompact = ZR_TRUE;
        }
        work += garbage_collector_concurrent_major_mark_slice(
                state,
                collector->workerCount > 0u
                        ? (TZrSize)collector->workerCount * 8u
                        : 8u);
        if (collector->concurrentMajorMarkDrained) {
            work += garbage_collector_concurrent_major_finish(
                    state, &didCompact);
            collector->statsSnapshot.lastCollectionKind =
                    didCompact ? ZR_GARBAGE_COLLECT_COLLECTION_KIND_FULL
                               : ZR_GARBAGE_COLLECT_COLLECTION_KIND_MAJOR;
        }
        collector->gcLastStepWork = work > 0u ? work : 1u;
        return;
    }

    if (forceFull) {
        ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_FULL_COLLECTION_COUNT, 1u);
        work += garbage_collector_run_generational_major_collection(state, ZR_TRUE, &didCompact);
        collector->scheduledCollectionKind = ZR_GARBAGE_COLLECT_COLLECTION_KIND_MINOR;
        collector->gcFlags &= ~ZR_GC_FLAG_EXPLICIT_COLLECTION_REQUEST;
        collector->statsSnapshot.lastCollectionKind =
                ZR_GARBAGE_COLLECT_COLLECTION_KIND_FULL;
        collector->gcLastStepWork = work > 0 ? work : 1;
        return;
    }

    if (requestMajor) {
        work += garbage_collector_concurrent_major_begin(state, ZR_FALSE);
        collector->statsSnapshot.lastCollectionKind =
                ZR_GARBAGE_COLLECT_COLLECTION_KIND_MAJOR;
        collector->gcLastStepWork = work > 0 ? work : 1;
        return;
    }

    TZrUInt64 youngBytes = garbage_collector_young_bytes(collector);
    TZrUInt64 target = garbage_collector_nursery_target(collector);
    if (!explicitRequest && youngBytes < target) {
        collector->minorCollectionDeferred = ZR_TRUE;
        collector->nextStepDebtBytes = target - youngBytes;
        ZrCore_GarbageCollector_AddDebtSpace(global, -ZrCore_GarbageCollector_GetDebtSpace(collector));
        collector->collectionPhase = ZR_GARBAGE_COLLECT_COLLECTION_PHASE_IDLE;
        collector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED;
        collector->gcLastStepWork = 0u;
        return;
    }
    collector->minorYoungBytesBefore = youngBytes;
    ZrCore_Profile_RecordMemoryFromState(state, ZR_PROFILE_MEMORY_MINOR_COLLECTION_COUNT, 1u);
    work += garbage_collector_restart_minor_collection(state);
    work += ZrGarbageCollectorPropagateAll(state);
    work += garbage_collector_finalize_unreachable(state, ZR_TRUE, ZR_FALSE);
    collector->collectionPhase = ZR_GARBAGE_COLLECT_COLLECTION_PHASE_MINOR_EVACUATE;
    collector->statsSnapshot.collectionPhase = collector->collectionPhase;
    work += garbage_collector_run_minor_evacuation(state);
    work += garbage_collector_rewrite_minor_forwarding(state);
    work += garbage_collector_free_minor_from_space(state);

    collector->waitToScanObjectList = ZR_NULL;
    collector->waitToScanAgainObjectList = ZR_NULL;
    collector->waitToReleaseObjectList = ZR_NULL;
    collector->releasedObjectList = ZR_NULL;
    collector->gcRunningStatus = ZR_GARBAGE_COLLECT_RUNNING_STATUS_PAUSED;
    collector->gcStatus = ZR_GARBAGE_COLLECT_STATUS_STOP_BY_SELF;
    collector->gcFlags &= ~ZR_GC_FLAG_EXPLICIT_COLLECTION_REQUEST;
    collector->collectionPhase = ZR_GARBAGE_COLLECT_COLLECTION_PHASE_IDLE;
    collector->statsSnapshot.collectionPhase = collector->collectionPhase;
    TZrUInt64 remainingYoung = garbage_collector_young_bytes(collector);
    collector->nextStepDebtBytes = target > remainingYoung ? target - remainingYoung : 65536u;
    collector->gcLastStepWork = work > 0 ? work : 1;
    garbage_collector_check_sizes(state, global);
}
