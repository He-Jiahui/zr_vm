#include <string.h>

#include "unity.h"

#include "harness/runtime_support.h"
#include "type_inference/dataflow/reference_fact_index.h"
#include "zr_vm_core/array.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/semantic.h"

#define NODE_COUNT 60u
#define OFFSET_LIMIT 40u

static SZrState *g_state;
static SZrSemanticContext *g_context;
static SZrAstNode g_nodes[NODE_COUNT];
static TZrUInt32 g_random;

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    g_context = ZrParser_SemanticContext_New(g_state);
    TEST_ASSERT_NOT_NULL(g_context);
    memset(g_nodes, 0, sizeof(g_nodes));
    g_random = 7u;
}

void tearDown(void) {
    ZrParser_SemanticContext_Free(g_context);
    ZrTests_Runtime_State_Destroy(g_state);
}

static TZrSize next_random(TZrSize limit) {
    g_random = g_random * 1103515245u + 12345u;
    return (TZrSize)((g_random >> 16u) % (TZrUInt32)limit);
}

static SZrFileRange offset_range(TZrSize start, TZrSize end) {
    SZrFileRange range;

    memset(&range, 0, sizeof(range));
    range.start.offset = start;
    range.end.offset = end;
    range.start.line = 1;
    range.end.line = 1;
    range.start.column = (TZrInt32)start + 1;
    range.end.column = (TZrInt32)end + 1;
    return range;
}

/* Mostly ordinary ranges, and some that end before they start or have no offsets. */
static SZrFileRange random_range(void) {
    TZrSize start = next_random(OFFSET_LIMIT);
    TZrSize end = start + next_random(8u);
    TZrSize shape = next_random(10u);
    SZrFileRange range = offset_range(start, end);

    if (shape == 0u) {
        range = offset_range(end, start);
    } else if (shape == 1u) {
        range.start.offset = 0u;
        range.end.offset = 0u;
    }
    return range;
}

static void append_fact(SZrAstNode *node, SZrFileRange range, EZrSemanticReferenceKind kind, TZrSymbolId symbolId) {
    SZrSemanticReferenceFact fact;

    memset(&fact, 0, sizeof(fact));
    fact.node = node;
    fact.range = range;
    fact.kind = kind;
    fact.symbolId = symbolId;
    fact.isResolved = ZR_TRUE;
    ZrCore_Array_Construct(&fact.definitionRanges);
    ZrCore_Array_Construct(&fact.argumentMappings);
    ZrCore_Array_Push(g_state, &g_context->referenceFacts, &fact);
}

static SZrSemanticReferenceFact *fact_at(TZrSize index) {
    return (SZrSemanticReferenceFact *)ZrCore_Array_Get(&g_context->referenceFacts, index);
}

static TZrBool has_offsets(const SZrFileRange *range) {
    return range->start.offset > 0u || range->end.offset > 0u;
}

/* The two rules by which an analysis may give a fact to a node. Without offsets any fact may match. */
static TZrBool may_own(const SZrAstNode *node, const SZrSemanticReferenceFact *fact) {
    if (fact->node == node || !has_offsets(&node->location) || !has_offsets(&fact->range)) {
        return ZR_TRUE;
    }
    return fact->range.start.offset >= node->location.start.offset &&
           fact->range.end.offset <= node->location.end.offset;
}

static TZrBool is_found(const SZrReferenceFactIndex *index, TZrSize factIndex) {
    for (TZrSize position = 0u; position < index->foundCount; position++) {
        if (index->found[position] == factIndex) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static void test_query_finds_every_fact_a_node_may_own(void) {
    SZrReferenceFactIndex index;

    for (TZrSize position = 0u; position < NODE_COUNT; position++) {
        g_nodes[position].type = ZR_AST_IDENTIFIER_LITERAL;
        g_nodes[position].location = random_range();
        append_fact(&g_nodes[position], random_range(), ZR_SEMANTIC_REFERENCE_READ, 1u + (TZrSymbolId)position);
        append_fact(&g_nodes[next_random(NODE_COUNT)], random_range(), ZR_SEMANTIC_REFERENCE_WRITE, 5u);
    }
    TEST_ASSERT_TRUE(ZrParser_ReferenceFactIndex_Build(g_context, &index));

    for (TZrSize first = 0u; first < NODE_COUNT; first++) {
        const SZrAstNode *left = &g_nodes[first];
        const SZrAstNode *right = &g_nodes[next_random(NODE_COUNT)];

        ZrParser_ReferenceFactIndex_Begin(&index);
        ZrParser_ReferenceFactIndex_AddNode(&index, left);
        ZrParser_ReferenceFactIndex_AddNode(&index, right);
        ZrParser_ReferenceFactIndex_End(&index);
        for (TZrSize factIndex = 0u; factIndex < g_context->referenceFacts.length; factIndex++) {
            if (may_own(left, fact_at(factIndex)) || may_own(right, fact_at(factIndex))) {
                TEST_ASSERT_TRUE(is_found(&index, factIndex));
            }
        }
        for (TZrSize position = 1u; position < index.foundCount; position++) {
            TEST_ASSERT_TRUE(index.found[position - 1u] < index.found[position]);
        }
    }
    ZrParser_ReferenceFactIndex_Free(g_context, &index);
}

static void test_query_leaves_out_facts_elsewhere(void) {
    SZrReferenceFactIndex index;

    for (TZrSize position = 0u; position < NODE_COUNT; position++) {
        g_nodes[position].location = offset_range(position * 10u + 1u, position * 10u + 5u);
        append_fact(&g_nodes[position], g_nodes[position].location, ZR_SEMANTIC_REFERENCE_READ, 3u);
    }
    TEST_ASSERT_TRUE(ZrParser_ReferenceFactIndex_Build(g_context, &index));
    ZrParser_ReferenceFactIndex_Begin(&index);
    ZrParser_ReferenceFactIndex_AddNode(&index, &g_nodes[30]);
    ZrParser_ReferenceFactIndex_AddNode(&index, ZR_NULL);
    ZrParser_ReferenceFactIndex_End(&index);
    TEST_ASSERT_EQUAL_UINT64(1u, index.foundCount);
    TEST_ASSERT_EQUAL_UINT64(30u, index.found[0]);

    ZrParser_ReferenceFactIndex_Begin(&index);
    ZrParser_ReferenceFactIndex_End(&index);
    TEST_ASSERT_EQUAL_UINT64(0u, index.foundCount);
    ZrParser_ReferenceFactIndex_Free(g_context, &index);
}

static void test_unusable_facts_are_not_indexed(void) {
    SZrFileRange range = offset_range(2u, 6u);
    SZrReferenceFactIndex index;

    g_nodes[0].location = range;
    append_fact(&g_nodes[0], range, ZR_SEMANTIC_REFERENCE_READ, 3u);
    append_fact(&g_nodes[0], range, ZR_SEMANTIC_REFERENCE_READ, ZR_SEMANTIC_ID_INVALID);
    append_fact(&g_nodes[0], range, ZR_SEMANTIC_REFERENCE_CALL, 3u);
    append_fact(&g_nodes[0], range, ZR_SEMANTIC_REFERENCE_WRITE, 3u);
    fact_at(3u)->isResolved = ZR_FALSE;
    TEST_ASSERT_TRUE(ZrParser_ReferenceFactIndex_Build(g_context, &index));
    ZrParser_ReferenceFactIndex_Begin(&index);
    ZrParser_ReferenceFactIndex_AddNode(&index, &g_nodes[0]);
    ZrParser_ReferenceFactIndex_End(&index);
    TEST_ASSERT_EQUAL_UINT64(1u, index.foundCount);
    TEST_ASSERT_EQUAL_UINT64(0u, index.found[0]);
    ZrParser_ReferenceFactIndex_Free(g_context, &index);
}

static void test_context_without_facts(void) {
    SZrReferenceFactIndex index;

    TEST_ASSERT_TRUE(ZrParser_ReferenceFactIndex_Build(g_context, &index));
    ZrParser_ReferenceFactIndex_Begin(&index);
    ZrParser_ReferenceFactIndex_AddNode(&index, &g_nodes[0]);
    ZrParser_ReferenceFactIndex_End(&index);
    TEST_ASSERT_EQUAL_UINT64(0u, index.foundCount);
    ZrParser_ReferenceFactIndex_Free(g_context, &index);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_query_finds_every_fact_a_node_may_own);
    RUN_TEST(test_query_leaves_out_facts_elsewhere);
    RUN_TEST(test_unusable_facts_are_not_indexed);
    RUN_TEST(test_context_without_facts);
    return UNITY_END();
}
