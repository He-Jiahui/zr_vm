#include <stddef.h>
#include <string.h>

#include "unity.h"

#include "harness/runtime_support.h"
#include "semantic/semantic_node_index.h"
#include "zr_vm_core/array.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"

#define NODE_COUNT 300u

static SZrState *g_state;
static SZrSemanticContext *g_context;
static SZrAstNode g_nodes[NODE_COUNT];

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    g_context = ZrParser_SemanticContext_New(g_state);
    TEST_ASSERT_NOT_NULL(g_context);
    memset(g_nodes, 0, sizeof(g_nodes));
}

void tearDown(void) {
    ZrParser_SemanticContext_Free(g_context);
    ZrTests_Runtime_State_Destroy(g_state);
}

static void append_reference(SZrAstNode *node, EZrSemanticReferenceKind kind, TZrSymbolId symbolId) {
    SZrSemanticReferenceFact fact;

    memset(&fact, 0, sizeof(fact));
    fact.node = node;
    fact.kind = kind;
    fact.symbolId = symbolId;
    ZrCore_Array_Construct(&fact.definitionRanges);
    ZrCore_Array_Construct(&fact.argumentMappings);
    TEST_ASSERT_TRUE(ZrParser_SemanticFacts_AppendReference(g_context, &fact));
}

static void append_expression(SZrAstNode *node, TZrTypeId typeId) {
    SZrSemanticExpressionFact fact;

    memset(&fact, 0, sizeof(fact));
    fact.node = node;
    fact.typeId = typeId;
    ZrParser_InferredType_Init(g_state, &fact.inferredType, ZR_VALUE_TYPE_INT64);
    TEST_ASSERT_TRUE(ZrParser_SemanticFacts_AppendExpression(g_context, &fact));
}

static TZrBool index_is_in_use(void) {
    return g_context->referenceFactsByNode.next.length == g_context->referenceFacts.length;
}

/* Compares every node and kind with a scan over all references. */
static void assert_references_match_scan(void) {
    for (TZrSize node = 0u; node < NODE_COUNT; node++) {
        for (int kind = ZR_SEMANTIC_REFERENCE_DECLARATION; kind <= ZR_SEMANTIC_REFERENCE_CALL; kind++) {
            const SZrSemanticReferenceFact *expected = ZR_NULL;

            for (TZrSize index = 0u; expected == ZR_NULL && index < g_context->referenceFacts.length; index++) {
                const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                        &g_context->referenceFacts, index);
                if (fact->node == &g_nodes[node] && (int)fact->kind == kind) {
                    expected = fact;
                }
            }
            TEST_ASSERT_EQUAL_PTR(expected,
                                  ZrParser_SemanticFacts_FindReferenceByNodeAndKind(
                                          g_context, &g_nodes[node], (EZrSemanticReferenceKind)kind));
        }
    }
}

static void append_mixed_references(void) {
    static const EZrSemanticReferenceKind kinds[] = {
            ZR_SEMANTIC_REFERENCE_READ, ZR_SEMANTIC_REFERENCE_CALL, ZR_SEMANTIC_REFERENCE_WRITE};

    for (TZrSize index = 0u; index < 1000u; index++) {
        SZrAstNode *node = index % 11u == 0u ? ZR_NULL : &g_nodes[(index * 37u) % (NODE_COUNT - 20u)];
        append_reference(node, kinds[(index / 5u) % 3u], (TZrSymbolId)(index + 1u));
    }
}

static void test_lookup_equals_a_scan(void) {
    append_mixed_references();
    TEST_ASSERT_TRUE(index_is_in_use());
    assert_references_match_scan();
    TEST_ASSERT_NULL(ZrParser_SemanticFacts_FindReferenceByNodeAndKind(
            g_context, ZR_NULL, ZR_SEMANTIC_REFERENCE_READ));
}

static void test_expression_of_a_node_is_replaced(void) {
    for (TZrSize round = 1u; round <= 2u; round++) {
        for (TZrSize node = 0u; node < NODE_COUNT; node++) {
            append_expression(&g_nodes[node], (TZrTypeId)(round * 1000u + node));
        }
        append_expression(ZR_NULL, 1u);
    }
    /* Facts without a node are never replaced. */
    TEST_ASSERT_EQUAL_UINT64(NODE_COUNT + 2u, g_context->expressionFacts.length);
    for (TZrSize node = 0u; node < NODE_COUNT; node++) {
        const SZrSemanticExpressionFact *fact =
                ZrParser_SemanticFacts_FindExpressionByNode(g_context, &g_nodes[node]);
        TEST_ASSERT_NOT_NULL(fact);
        TEST_ASSERT_EQUAL_UINT32(2000u + node, fact->typeId);
    }
}

static void test_changes_outside_append_are_seen(void) {
    SZrSemanticReferenceFact *facts;

    append_mixed_references();
    /* Remove a fact in the middle. Lookups scan until the next append builds the index again. */
    facts = (SZrSemanticReferenceFact *)ZrCore_Array_Get(&g_context->referenceFacts, 0u);
    memmove(&facts[400], &facts[401], (g_context->referenceFacts.length - 401u) * sizeof(*facts));
    g_context->referenceFacts.length--;
    TEST_ASSERT_FALSE(index_is_in_use());
    assert_references_match_scan();
    append_reference(&g_nodes[NODE_COUNT - 1u], ZR_SEMANTIC_REFERENCE_READ, 5000u);
    TEST_ASSERT_TRUE(index_is_in_use());
    assert_references_match_scan();
}

static void test_fact_that_lost_its_node_is_not_found(void) {
    append_reference(&g_nodes[3], ZR_SEMANTIC_REFERENCE_READ, 1u);
    append_reference(&g_nodes[4], ZR_SEMANTIC_REFERENCE_READ, 2u);
    append_reference(&g_nodes[3], ZR_SEMANTIC_REFERENCE_READ, 3u);
    append_reference(&g_nodes[3], ZR_SEMANTIC_REFERENCE_WRITE, 4u);
    for (TZrSize index = 0u; index < 4u; index++) {
        SZrSemanticReferenceFact *fact =
                (SZrSemanticReferenceFact *)ZrCore_Array_Get(&g_context->referenceFacts, index);
        SZrAstNode *node = fact->node;

        fact->node = ZR_NULL;
        TEST_ASSERT_TRUE(index_is_in_use());
        assert_references_match_scan();
        fact->node = node;
        assert_references_match_scan();
    }
}

static void test_reset_forgets_all_nodes(void) {
    append_mixed_references();
    append_expression(&g_nodes[1], 7u);
    ZrParser_SemanticContext_Reset(g_context);
    TEST_ASSERT_NULL(ZrParser_SemanticFacts_FindExpressionByNode(g_context, &g_nodes[1]));
    assert_references_match_scan();
    append_reference(&g_nodes[2], ZR_SEMANTIC_REFERENCE_WRITE, 3u);
    TEST_ASSERT_TRUE(index_is_in_use());
    assert_references_match_scan();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_lookup_equals_a_scan);
    RUN_TEST(test_expression_of_a_node_is_replaced);
    RUN_TEST(test_changes_outside_append_are_seen);
    RUN_TEST(test_fact_that_lost_its_node_is_not_found);
    RUN_TEST(test_reset_forgets_all_nodes);
    return UNITY_END();
}
