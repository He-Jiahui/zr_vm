#include <string.h>

#include "unity.h"

#include "harness/runtime_support.h"
#include "type_inference/dataflow/flow_facts.h"
#include "zr_vm_core/array.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/semantic.h"

static SZrState *g_state;
static SZrSemanticContext *g_context;
static SZrFlowFacts g_facts;
static SZrFlowRoot g_root;
static SZrParserCfg g_cfg;
static SZrAstNode g_statements[3];

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    g_context = ZrParser_SemanticContext_New(g_state);
    TEST_ASSERT_NOT_NULL(g_context);
    memset(g_statements, 0, sizeof(g_statements));
    ZrParser_Cfg_Init(g_state, &g_cfg);
}

void tearDown(void) {
    ZrParser_Cfg_Free(g_state, &g_cfg);
    ZrParser_SemanticContext_Free(g_context);
    ZrTests_Runtime_State_Destroy(g_state);
}

static void append_fact(EZrSemanticReferenceKind kind, TZrSymbolId symbolId) {
    SZrSemanticReferenceFact fact;

    memset(&fact, 0, sizeof(fact));
    fact.kind = kind;
    fact.symbolId = symbolId;
    fact.isResolved = ZR_TRUE;
    ZrCore_Array_Construct(&fact.definitionRanges);
    ZrCore_Array_Construct(&fact.argumentMappings);
    ZrCore_Array_Push(g_state, &g_context->referenceFacts, &fact);
}

/* Symbol 90 has facts 0 and 3, symbol 20 has facts 1 and 4. Fact 2 is a call and is not covered. */
static void append_two_symbols(void) {
    append_fact(ZR_SEMANTIC_REFERENCE_DECLARATION, 90u);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 20u);
    append_fact(ZR_SEMANTIC_REFERENCE_CALL, 90u);
    append_fact(ZR_SEMANTIC_REFERENCE_READ, 90u);
    append_fact(ZR_SEMANTIC_REFERENCE_WRITE, 20u);
}

static TZrBool visit(SZrFlowFacts *facts,
                     SZrFlowRoot *root,
                     SZrFlowStatement *flowStatement,
                     SZrAstNode *statement,
                     void *userData) {
    TZrSize *visits = (TZrSize *)userData;

    (*visits)++;
    if (statement == &g_statements[0]) {
        return ZrParser_FlowRoot_AddFact(facts, root, 1u) && ZrParser_FlowRoot_AddFact(facts, root, 3u);
    }
    if (statement == &g_statements[1]) {
        return ZrParser_FlowRoot_AddSymbol(facts, root, facts->symbolByFact[0], &flowStatement->declaredSlot);
    }
    return ZR_TRUE;
}

static void append_block(SZrAstNode *statement) {
    ZrParser_Cfg_AppendBlock(g_state, &g_cfg, ZR_PARSER_CFG_BLOCK_STATEMENT, statement);
}

static TZrSize slot_of(TZrSize factIndex) {
    return g_facts.slotBySymbol[g_facts.symbolByFact[factIndex]];
}

static void assert_tables_are_clear(void) {
    for (TZrSize index = 0u; index < g_facts.factCount; index++) {
        TEST_ASSERT_TRUE(g_facts.slotBySymbol[index] == ZR_FLOW_NO_INDEX);
        TEST_ASSERT_TRUE(g_facts.readByFact[index] == ZR_FLOW_NO_INDEX);
    }
}

static void test_facts_of_one_symbol_share_a_number(void) {
    append_two_symbols();
    TEST_ASSERT_TRUE(ZrParser_FlowFacts_Init(g_context, &g_facts));
    TEST_ASSERT_EQUAL_UINT64(2u, g_facts.symbolCount);
    TEST_ASSERT_EQUAL_UINT64(g_facts.symbolByFact[0], g_facts.symbolByFact[3]);
    TEST_ASSERT_EQUAL_UINT64(g_facts.symbolByFact[1], g_facts.symbolByFact[4]);
    TEST_ASSERT_TRUE(g_facts.symbolByFact[0] != g_facts.symbolByFact[1]);
    TEST_ASSERT_TRUE(g_facts.symbolByFact[2] == ZR_FLOW_NO_INDEX);
    assert_tables_are_clear();
    ZrParser_FlowFacts_Free(&g_facts);
}

static void test_root_finds_the_facts_of_each_statement(void) {
    const SZrFlowStatement *statement;
    TZrSize visits = 0u;

    append_two_symbols();
    /* The first statement has two blocks, as a finally body can have. */
    append_block(&g_statements[0]);
    append_block(&g_statements[2]);
    append_block(&g_statements[1]);
    append_block(ZR_NULL);
    append_block(&g_statements[0]);
    TEST_ASSERT_TRUE(ZrParser_FlowFacts_Init(g_context, &g_facts));
    TEST_ASSERT_TRUE(ZrParser_FlowRoot_Build(&g_facts, &g_cfg, visit, &visits, &g_root));
    TEST_ASSERT_EQUAL_UINT64(4u, visits);
    TEST_ASSERT_EQUAL_UINT64(2u, g_root.symbols.length);
    TEST_ASSERT_EQUAL_UINT64(2u, g_root.reads.length);

    statement = ZrParser_FlowRoot_FindStatement(&g_root, &g_statements[0]);
    TEST_ASSERT_NOT_NULL(statement);
    TEST_ASSERT_EQUAL_UINT64(2u, statement->factCount);
    TEST_ASSERT_TRUE(statement->declaredSlot == ZR_FLOW_NO_INDEX);
    for (TZrSize position = 0u; position < 2u; position++) {
        const SZrFlowFact *fact = ZrParser_FlowRoot_FactAt(&g_root, statement->firstFact + position);
        TEST_ASSERT_EQUAL_UINT64(position == 0u ? 1u : 3u, fact->factIndex);
        TEST_ASSERT_EQUAL_UINT64(slot_of(fact->factIndex), fact->slot);
        TEST_ASSERT_EQUAL_UINT64(position, fact->readIndex);
    }

    statement = ZrParser_FlowRoot_FindStatement(&g_root, &g_statements[1]);
    TEST_ASSERT_NOT_NULL(statement);
    TEST_ASSERT_EQUAL_UINT64(0u, statement->factCount);
    TEST_ASSERT_EQUAL_UINT64(slot_of(0u), statement->declaredSlot);
    TEST_ASSERT_NULL(ZrParser_FlowRoot_FindStatement(&g_root, &g_statements[2]));

    ZrParser_FlowRoot_Free(&g_facts, &g_root);
    assert_tables_are_clear();
    ZrParser_FlowFacts_Free(&g_facts);
}

static void test_context_without_facts(void) {
    TZrSize visits = 0u;

    append_block(&g_statements[2]);
    TEST_ASSERT_TRUE(ZrParser_FlowFacts_Init(g_context, &g_facts));
    TEST_ASSERT_EQUAL_UINT64(0u, g_facts.symbolCount);
    TEST_ASSERT_TRUE(ZrParser_FlowRoot_Build(&g_facts, &g_cfg, visit, &visits, &g_root));
    TEST_ASSERT_NULL(ZrParser_FlowRoot_FindStatement(&g_root, &g_statements[2]));
    ZrParser_FlowRoot_Free(&g_facts, &g_root);
    ZrParser_FlowFacts_Free(&g_facts);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_facts_of_one_symbol_share_a_number);
    RUN_TEST(test_root_finds_the_facts_of_each_statement);
    RUN_TEST(test_context_without_facts);
    return UNITY_END();
}
