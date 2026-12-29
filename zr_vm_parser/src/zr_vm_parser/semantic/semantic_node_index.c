#include "semantic/semantic_node_index.h"

#include <stdint.h>

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"

#define ZR_SEMANTIC_NODE_INDEX_INITIAL_SLOTS ((TZrSize)64)

/* An empty slot has no node. first and last are positions in the fact array. */
typedef struct SZrSemanticNodeSlot {
    const SZrAstNode *node;
    TZrSize first;
    TZrSize last;
} SZrSemanticNodeSlot;

static const SZrAstNode *node_index_fact_node(const SZrArray *facts, TZrSize nodeOffset, TZrSize position) {
    return *(SZrAstNode *const *)(facts->head + position * facts->elementSize + nodeOffset);
}

/* The slot of the node, or the empty slot where it belongs. The number of slots is a power of two. */
static SZrSemanticNodeSlot *node_index_slot(const SZrArray *slots, const SZrAstNode *node) {
    TZrSize mask = slots->length - 1;
    uint64_t hash = (uint64_t)((uintptr_t)node >> 4) * UINT64_C(0x9E3779B97F4A7C15);
    TZrSize position = (TZrSize)(hash >> 32) & mask;
    SZrSemanticNodeSlot *entries = (SZrSemanticNodeSlot *)slots->head;

    while (entries[position].node != ZR_NULL && entries[position].node != node) {
        position = (position + 1) & mask;
    }
    return &entries[position];
}

static void node_index_clear_slots(SZrArray *slots) {
    if (slots->isValid) {
        ZrCore_Memory_RawSet(slots->head, 0, slots->length * slots->elementSize);
    }
}

/* Keeps at least half of the slots empty. */
static TZrBool node_index_reserve_slot(SZrState *state, SZrSemanticNodeIndex *index) {
    SZrArray grown;
    TZrSize count = index->slots.isValid ? index->slots.length : 0;

    if (index->nodeCount < count / 2) {
        return ZR_TRUE;
    }
    if (count > ZR_MAX_SIZE / 2) {
        return ZR_FALSE;
    }
    count = count == 0 ? ZR_SEMANTIC_NODE_INDEX_INITIAL_SLOTS : count * 2;
    if (!ZrCore_Array_TryInit(state, &grown, sizeof(SZrSemanticNodeSlot), count)) {
        return ZR_FALSE;
    }
    grown.length = count;
    node_index_clear_slots(&grown);
    for (TZrSize position = 0; index->slots.isValid && position < index->slots.length; position++) {
        const SZrSemanticNodeSlot *slot = (const SZrSemanticNodeSlot *)ZrCore_Array_Get(&index->slots, position);
        if (slot->node != ZR_NULL) {
            *node_index_slot(&grown, slot->node) = *slot;
        }
    }
    ZrCore_Array_Free(state, &index->slots);
    index->slots = grown;
    return ZR_TRUE;
}

static TZrBool node_index_add(SZrState *state, SZrSemanticNodeIndex *index, const SZrAstNode *node) {
    TZrSize none = ZR_SEMANTIC_NODE_INDEX_NONE;
    TZrSize position;
    SZrSemanticNodeSlot *slot;

    if (!index->next.isValid &&
        !ZrCore_Array_TryInit(state, &index->next, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_SMALL)) {
        return ZR_FALSE;
    }
    if (!node_index_reserve_slot(state, index) || !ZrCore_Array_TryPush(state, &index->next, &none)) {
        return ZR_FALSE;
    }
    if (node == ZR_NULL) {
        return ZR_TRUE;
    }
    position = index->next.length - 1;
    slot = node_index_slot(&index->slots, node);
    if (slot->node == ZR_NULL) {
        slot->node = node;
        slot->first = position;
        index->nodeCount++;
    } else {
        ZrCore_Array_Set(&index->next, slot->last, &position);
    }
    slot->last = position;
    return ZR_TRUE;
}

void ZrParser_SemanticNodeIndex_Init(SZrSemanticNodeIndex *index) {
    ZrCore_Array_Construct(&index->slots);
    ZrCore_Array_Construct(&index->next);
    index->nodeCount = 0;
}

void ZrParser_SemanticNodeIndex_Reset(SZrSemanticNodeIndex *index) {
    node_index_clear_slots(&index->slots);
    ZrCore_Array_Empty(&index->next);
    index->nodeCount = 0;
}

void ZrParser_SemanticNodeIndex_Free(SZrState *state, SZrSemanticNodeIndex *index) {
    ZrCore_Array_Free(state, &index->slots);
    ZrCore_Array_Free(state, &index->next);
    index->nodeCount = 0;
}

void ZrParser_SemanticNodeIndex_AddLast(
        SZrState *state,
        SZrSemanticNodeIndex *index,
        const SZrArray *facts,
        TZrSize nodeOffset) {
    if (index->next.length + 1 != facts->length) {
        ZrParser_SemanticNodeIndex_Reset(index);
    }
    while (index->next.length < facts->length) {
        if (!node_index_add(state, index, node_index_fact_node(facts, nodeOffset, index->next.length))) {
            ZrParser_SemanticNodeIndex_Free(state, index);
            return;
        }
    }
}

static TZrBool node_index_matches(const SZrSemanticNodeFacts *source) {
    return source->index->slots.isValid && source->index->next.length == source->facts->length;
}

static TZrSize node_index_scan(const SZrSemanticNodeFacts *source, const SZrAstNode *node, TZrSize position) {
    for (; position < source->facts->length; position++) {
        if (node_index_fact_node(source->facts, source->nodeOffset, position) == node) {
            return position;
        }
    }
    return ZR_SEMANTIC_NODE_INDEX_NONE;
}

/* A fact can lose its node after it was added. The index is then wrong for this node, so scan instead. */
static TZrSize node_index_checked(
        const SZrSemanticNodeFacts *source,
        const SZrAstNode *node,
        TZrSize found,
        TZrSize scanFrom) {
    if (found == ZR_SEMANTIC_NODE_INDEX_NONE ||
        node_index_fact_node(source->facts, source->nodeOffset, found) == node) {
        return found;
    }
    return node_index_scan(source, node, scanFrom);
}

TZrSize ZrParser_SemanticNodeIndex_First(const SZrSemanticNodeFacts *source, const SZrAstNode *node) {
    const SZrSemanticNodeSlot *slot;

    if (node == ZR_NULL || !source->facts->isValid) {
        return ZR_SEMANTIC_NODE_INDEX_NONE;
    }
    if (!node_index_matches(source)) {
        return node_index_scan(source, node, 0);
    }
    slot = node_index_slot(&source->index->slots, node);
    return slot->node != ZR_NULL ? node_index_checked(source, node, slot->first, 0)
                                 : ZR_SEMANTIC_NODE_INDEX_NONE;
}

TZrSize ZrParser_SemanticNodeIndex_Next(
        const SZrSemanticNodeFacts *source,
        const SZrAstNode *node,
        TZrSize position) {
    if (!node_index_matches(source)) {
        return node_index_scan(source, node, position + 1);
    }
    return node_index_checked(source,
                              node,
                              *(const TZrSize *)ZrCore_Array_Get((SZrArray *)&source->index->next, position),
                              position + 1);
}
