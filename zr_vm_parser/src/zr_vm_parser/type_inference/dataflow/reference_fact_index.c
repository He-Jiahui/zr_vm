#include "type_inference/dataflow/reference_fact_index.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_parser/semantic.h"

#include <stdint.h>
#include <stdlib.h>

static int reference_fact_key_compare(const void *left, const void *right) {
    const SZrReferenceFactKey *a = (const SZrReferenceFactKey *)left;
    const SZrReferenceFactKey *b = (const SZrReferenceFactKey *)right;

    if (a->key != b->key) {
        return a->key < b->key ? -1 : 1;
    }
    if (a->factIndex != b->factIndex) {
        return a->factIndex < b->factIndex ? -1 : 1;
    }
    return 0;
}

static int reference_fact_position_compare(const void *left, const void *right) {
    TZrSize a = *(const TZrSize *)left;
    TZrSize b = *(const TZrSize *)right;

    if (a == b) {
        return 0;
    }
    return a < b ? -1 : 1;
}

static TZrPtr reference_fact_index_alloc(const SZrSemanticContext *context, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(context->state->global, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
}

static void reference_fact_index_release(const SZrSemanticContext *context, TZrPtr buffer, TZrSize size) {
    if (buffer != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(context->state->global, buffer, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
}

TZrBool ZrParser_ReferenceFactIndex_Accepts(const SZrSemanticReferenceFact *fact) {
    if (fact == ZR_NULL || !fact->isResolved || fact->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    return fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION ||
           fact->kind == ZR_SEMANTIC_REFERENCE_READ ||
           fact->kind == ZR_SEMANTIC_REFERENCE_WRITE;
}

/* A range that ends before it starts would break the search by start offset. */
static TZrBool reference_fact_has_ordered_offsets(const SZrFileRange *range) {
    return range->end.offset > 0u && range->start.offset <= range->end.offset;
}

TZrBool ZrParser_ReferenceFactIndex_Build(const SZrSemanticContext *context,
                                          SZrReferenceFactIndex *index) {
    TZrSize count;

    ZrCore_Memory_RawSet(index, 0, sizeof(*index));
    count = context->referenceFacts.length;
    if (count == 0u) {
        return ZR_TRUE;
    }

    index->factCount = count;
    index->byStart = (SZrReferenceFactKey *)reference_fact_index_alloc(context, count * sizeof(*index->byStart));
    index->byNode = (SZrReferenceFactKey *)reference_fact_index_alloc(context, count * sizeof(*index->byNode));
    index->unordered = (TZrSize *)reference_fact_index_alloc(context, count * sizeof(*index->unordered));
    index->found = (TZrSize *)reference_fact_index_alloc(context, count * sizeof(*index->found));
    index->isFound = (TZrBool *)reference_fact_index_alloc(context, count * sizeof(*index->isFound));
    if (index->byStart == ZR_NULL || index->byNode == ZR_NULL || index->unordered == ZR_NULL ||
        index->found == ZR_NULL || index->isFound == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrCore_Memory_RawSet(index->isFound, 0, count * sizeof(*index->isFound));

    for (TZrSize factIndex = 0u; factIndex < count; factIndex++) {
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                (SZrArray *)&context->referenceFacts, factIndex);
        SZrReferenceFactKey entry;

        if (!ZrParser_ReferenceFactIndex_Accepts(fact)) {
            continue;
        }
        entry.factIndex = factIndex;
        if (fact->node != ZR_NULL) {
            entry.key = (TZrUInt64)(uintptr_t)fact->node;
            index->byNode[index->byNodeCount++] = entry;
        }
        if (reference_fact_has_ordered_offsets(&fact->range)) {
            entry.key = (TZrUInt64)fact->range.start.offset;
            index->byStart[index->byStartCount++] = entry;
        } else {
            index->unordered[index->unorderedCount++] = factIndex;
        }
    }
    qsort(index->byStart, index->byStartCount, sizeof(*index->byStart), reference_fact_key_compare);
    qsort(index->byNode, index->byNodeCount, sizeof(*index->byNode), reference_fact_key_compare);
    return ZR_TRUE;
}

void ZrParser_ReferenceFactIndex_Free(const SZrSemanticContext *context,
                                      SZrReferenceFactIndex *index) {
    TZrSize count = index->factCount;

    reference_fact_index_release(context, index->byStart, count * sizeof(*index->byStart));
    reference_fact_index_release(context, index->byNode, count * sizeof(*index->byNode));
    reference_fact_index_release(context, index->unordered, count * sizeof(*index->unordered));
    reference_fact_index_release(context, index->found, count * sizeof(*index->found));
    reference_fact_index_release(context, index->isFound, count * sizeof(*index->isFound));
    ZrCore_Memory_RawSet(index, 0, sizeof(*index));
}

static void reference_fact_index_add(SZrReferenceFactIndex *index, TZrSize factIndex) {
    if (!index->isFound[factIndex]) {
        index->isFound[factIndex] = ZR_TRUE;
        index->found[index->foundCount++] = factIndex;
    }
}

/* First entry whose key is not below the given one. */
static TZrSize reference_fact_index_lower_bound(const SZrReferenceFactKey *entries,
                                                TZrSize count,
                                                TZrUInt64 key) {
    TZrSize low = 0u;
    TZrSize high = count;

    while (low < high) {
        TZrSize middle = low + (high - low) / 2u;
        if (entries[middle].key < key) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    return low;
}

static void reference_fact_index_add_keys(SZrReferenceFactIndex *index,
                                          const SZrReferenceFactKey *entries,
                                          TZrSize count,
                                          TZrUInt64 firstKey,
                                          TZrUInt64 lastKey) {
    TZrSize position = reference_fact_index_lower_bound(entries, count, firstKey);

    while (position < count && entries[position].key <= lastKey) {
        reference_fact_index_add(index, entries[position].factIndex);
        position++;
    }
}

void ZrParser_ReferenceFactIndex_Begin(SZrReferenceFactIndex *index) {
    for (TZrSize position = 0u; position < index->foundCount; position++) {
        index->isFound[index->found[position]] = ZR_FALSE;
    }
    index->foundCount = 0u;
}

void ZrParser_ReferenceFactIndex_AddRange(SZrReferenceFactIndex *index, const SZrFileRange *range) {
    TZrUInt64 first = 0u;
    TZrUInt64 last = UINT64_MAX;

    /* Without offsets the caller compares lines and columns, which can match any fact. */
    if (range->start.offset > 0u || range->end.offset > 0u) {
        first = (TZrUInt64)range->start.offset;
        last = (TZrUInt64)range->end.offset;
    }
    reference_fact_index_add_keys(index, index->byStart, index->byStartCount, first, last);
    for (TZrSize position = 0u; position < index->unorderedCount; position++) {
        reference_fact_index_add(index, index->unordered[position]);
    }
}

void ZrParser_ReferenceFactIndex_AddNode(SZrReferenceFactIndex *index, const SZrAstNode *node) {
    TZrUInt64 key;

    if (node == ZR_NULL) {
        return;
    }
    key = (TZrUInt64)(uintptr_t)node;
    reference_fact_index_add_keys(index, index->byNode, index->byNodeCount, key, key);
    ZrParser_ReferenceFactIndex_AddRange(index, &node->location);
}

void ZrParser_ReferenceFactIndex_End(SZrReferenceFactIndex *index) {
    if (index->foundCount > 1u) {
        qsort(index->found, index->foundCount, sizeof(*index->found), reference_fact_position_compare);
    }
}
