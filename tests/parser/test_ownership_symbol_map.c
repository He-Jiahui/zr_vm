#include <string.h>

#include "unity.h"

#include "harness/runtime_support.h"
#include "type_inference/dataflow/dataflow_ownership_facts.h"
#include "zr_vm_core/array.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"

static SZrState *g_state;
static SZrSemanticContext *g_context;
static SZrSemanticOwnershipSymbolMap g_map;

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    g_context = ZrParser_SemanticContext_New(g_state);
    TEST_ASSERT_NOT_NULL(g_context);
    ZrParser_DataflowOwnership_SymbolMapConstruct(&g_map);
}

void tearDown(void) {
    ZrParser_DataflowOwnership_SymbolMapFree(g_context, &g_map);
    ZrParser_SemanticContext_Free(g_context);
    ZrTests_Runtime_State_Destroy(g_state);
}

static SZrSemanticReferenceFact *append_fact(EZrSemanticReferenceKind kind,
                                             TZrSymbolId symbolId,
                                             TZrTypeId typeId,
                                             EZrOwnershipQualifier qualifier) {
    SZrSemanticReferenceFact fact;

    memset(&fact, 0, sizeof(fact));
    fact.kind = kind;
    fact.symbolId = symbolId;
    fact.typeId = typeId;
    fact.ownershipQualifier = qualifier;
    fact.isResolved = ZR_TRUE;
    ZrCore_Array_Construct(&fact.definitionRanges);
    ZrCore_Array_Construct(&fact.argumentMappings);
    ZrCore_Array_Push(g_state, &g_context->referenceFacts, &fact);
    return (SZrSemanticReferenceFact *)ZrCore_Array_Get(&g_context->referenceFacts,
                                                        g_context->referenceFacts.length - 1u);
}

static void append_type(TZrTypeId typeId, EZrOwnershipQualifier qualifier) {
    SZrSemanticTypeRecord type;

    memset(&type, 0, sizeof(type));
    type.id = typeId;
    type.ownershipQualifier = qualifier;
    ZrParser_InferredType_Init(g_state, &type.inferredType, ZR_VALUE_TYPE_OBJECT);
    ZrCore_Array_Push(g_state, &g_context->types, &type);
}

static void assert_entry(TZrSize index, TZrSymbolId symbolId, EZrOwnershipQualifier qualifier) {
    const SZrSemanticOwnershipSymbolEntry *entry = ZrParser_DataflowOwnership_SymbolEntry(&g_map, index);

    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_EQUAL_UINT32(symbolId, entry->symbolId);
    TEST_ASSERT_EQUAL_INT(qualifier, entry->qualifier);
    TEST_ASSERT_TRUE(entry->regionId != ZR_SEMANTIC_ID_INVALID);
}

static void test_qualifier_comes_from_reference_then_declaration_then_type(void) {
    append_type(7u, ZR_OWNERSHIP_QUALIFIER_WEAK);
    append_type(5u, ZR_OWNERSHIP_QUALIFIER_SHARED);
    append_type(9u, ZR_OWNERSHIP_QUALIFIER_NONE);

    append_fact(ZR_SEMANTIC_REFERENCE_READ, 30u, 5u, ZR_OWNERSHIP_QUALIFIER_BORROWED);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 20u, 5u, ZR_OWNERSHIP_QUALIFIER_NONE);
    append_fact(ZR_SEMANTIC_REFERENCE_WRITE, 10u, 7u, ZR_OWNERSHIP_QUALIFIER_NONE);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 40u, 9u, ZR_OWNERSHIP_QUALIFIER_NONE);
    /* The declarations of symbol 20 come after its first use. The first one with a qualifier is used. */
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 20u, 5u, ZR_OWNERSHIP_QUALIFIER_NONE);
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 20u, 5u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 20u, 5u, ZR_OWNERSHIP_QUALIFIER_LOANED);

    TEST_ASSERT_TRUE(ZrParser_DataflowOwnership_SymbolMapBuild(g_context, &g_map));
    TEST_ASSERT_EQUAL_UINT64(3u, g_map.entries.length);
    assert_entry(0u, 30u, ZR_OWNERSHIP_QUALIFIER_BORROWED);
    assert_entry(1u, 20u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    assert_entry(2u, 10u, ZR_OWNERSHIP_QUALIFIER_WEAK);
}

static void test_first_record_of_a_type_is_used(void) {
    append_type(6u, ZR_OWNERSHIP_QUALIFIER_NONE);
    append_type(4u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    append_type(6u, ZR_OWNERSHIP_QUALIFIER_SHARED);
    append_type(4u, ZR_OWNERSHIP_QUALIFIER_WEAK);

    append_fact(ZR_SEMANTIC_REFERENCE_READ, 1u, 6u, ZR_OWNERSHIP_QUALIFIER_NONE);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 2u, 4u, ZR_OWNERSHIP_QUALIFIER_NONE);

    TEST_ASSERT_TRUE(ZrParser_DataflowOwnership_SymbolMapBuild(g_context, &g_map));
    TEST_ASSERT_EQUAL_UINT64(1u, g_map.entries.length);
    assert_entry(0u, 2u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
}

static void test_other_facts_get_no_entry(void) {
    append_fact(ZR_SEMANTIC_REFERENCE_CALL, 1u, 0u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, ZR_SEMANTIC_ID_INVALID, 0u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 2u, 0u, ZR_OWNERSHIP_QUALIFIER_UNIQUE)->isResolved = ZR_FALSE;
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 3u, 0u, ZR_OWNERSHIP_QUALIFIER_NONE);

    TEST_ASSERT_TRUE(ZrParser_DataflowOwnership_SymbolMapBuild(g_context, &g_map));
    TEST_ASSERT_EQUAL_UINT64(0u, g_map.entries.length);
}

static void test_facts_of_owned_symbols_are_listed_in_order(void) {
    SZrDataflowOwnershipFacts facts;
    SZrAstNode nodes[2];
    const EZrOwnershipQualifier none = ZR_OWNERSHIP_QUALIFIER_NONE;

    memset(&facts, 0, sizeof(facts));
    memset(nodes, 0, sizeof(nodes));
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 8u, 0u, ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 3u, 0u, ZR_OWNERSHIP_QUALIFIER_SHARED);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 8u, 0u, none)->node = &nodes[1];
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 8u, 0u, none)->node = &nodes[0];
    /* The same read twice, and a read of another symbol at the same node. */
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 8u, 0u, none)->node = &nodes[1];
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 3u, 0u, none)->node = &nodes[1];
    append_fact(ZR_SEMANTIC_REFERENCE_WRITE, 3u, 0u, none);
    append_fact(ZR_SEMANTIC_REFERENCE_CALL, 3u, 0u, none);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 99u, 0u, none);
    /* An unresolved read hides the resolved one after it. */
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 3u, 0u, none)->node = &nodes[0];
    ((SZrSemanticReferenceFact *)ZrCore_Array_Get(&g_context->referenceFacts, 9u))->isResolved = ZR_FALSE;
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 3u, 0u, none)->node = &nodes[0];

    TEST_ASSERT_TRUE(ZrParser_DataflowOwnership_SymbolMapBuild(g_context, &g_map));
    TEST_ASSERT_TRUE(ZrParser_DataflowOwnership_FactsBuild(g_context, &g_map, &facts));
    TEST_ASSERT_EQUAL_UINT64(3u, facts.readCount);
    TEST_ASSERT_EQUAL_UINT64(2u, facts.reads[0].factIndex);
    TEST_ASSERT_EQUAL_UINT64(0u, facts.reads[0].symbolIndex);
    TEST_ASSERT_EQUAL_UINT64(3u, facts.reads[1].factIndex);
    TEST_ASSERT_EQUAL_UINT64(5u, facts.reads[2].factIndex);
    TEST_ASSERT_EQUAL_UINT64(1u, facts.reads[2].symbolIndex);
    TEST_ASSERT_EQUAL_UINT64(3u, facts.writeCount);
    TEST_ASSERT_EQUAL_UINT64(0u, facts.writes[0].factIndex);
    TEST_ASSERT_EQUAL_UINT64(1u, facts.writes[1].factIndex);
    TEST_ASSERT_EQUAL_UINT64(6u, facts.writes[2].factIndex);
    ZrParser_DataflowOwnership_FactsFree(g_context, &facts);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_qualifier_comes_from_reference_then_declaration_then_type);
    RUN_TEST(test_first_record_of_a_type_is_used);
    RUN_TEST(test_other_facts_get_no_entry);
    RUN_TEST(test_facts_of_owned_symbols_are_listed_in_order);
    return UNITY_END();
}
