#include "type_inference/dataflow/flow_facts.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_parser/semantic.h"

#include <stdlib.h>

typedef struct SZrFlowSymbolKey {
    TZrSymbolId symbolId;
    TZrSize factIndex;
} SZrFlowSymbolKey;

static int flow_symbol_key_compare(const void *left, const void *right) {
    const SZrFlowSymbolKey *a = (const SZrFlowSymbolKey *)left;
    const SZrFlowSymbolKey *b = (const SZrFlowSymbolKey *)right;

    if (a->symbolId != b->symbolId) {
        return a->symbolId < b->symbolId ? -1 : 1;
    }
    if (a->factIndex != b->factIndex) {
        return a->factIndex < b->factIndex ? -1 : 1;
    }
    return 0;
}

static int flow_statement_compare(const void *left, const void *right) {
    const SZrAstNode *a = ((const SZrFlowStatement *)left)->statement;
    const SZrAstNode *b = ((const SZrFlowStatement *)right)->statement;

    if (a == b) {
        return 0;
    }
    return a < b ? -1 : 1;
}

static TZrPtr flow_facts_alloc(const SZrSemanticContext *context, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(context->state->global, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
}

static void flow_facts_release(const SZrSemanticContext *context, TZrPtr buffer, TZrSize size) {
    if (buffer != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(context->state->global, buffer, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
}

TZrBool ZrParser_FlowFacts_Accepts(const SZrSemanticReferenceFact *fact) {
    if (fact == ZR_NULL || !fact->isResolved || fact->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    return fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION ||
           fact->kind == ZR_SEMANTIC_REFERENCE_READ ||
           fact->kind == ZR_SEMANTIC_REFERENCE_WRITE;
}

/* Facts of one symbol are neighbours after the sort, so each new ID gets the next number. */
static void flow_facts_number_symbols(SZrFlowFacts *facts, SZrFlowSymbolKey *keys) {
    TZrSize keyCount = 0u;

    for (TZrSize factIndex = 0u; factIndex < facts->factCount; factIndex++) {
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &facts->context->referenceFacts, factIndex);

        facts->symbolByFact[factIndex] = ZR_FLOW_NO_INDEX;
        facts->slotBySymbol[factIndex] = ZR_FLOW_NO_INDEX;
        facts->readByFact[factIndex] = ZR_FLOW_NO_INDEX;
        if (ZrParser_FlowFacts_Accepts(fact)) {
            keys[keyCount].symbolId = fact->symbolId;
            keys[keyCount].factIndex = factIndex;
            keyCount++;
        }
    }
    qsort(keys, keyCount, sizeof(*keys), flow_symbol_key_compare);
    for (TZrSize position = 0u; position < keyCount; position++) {
        if (position == 0u || keys[position].symbolId != keys[position - 1u].symbolId) {
            facts->symbolCount++;
        }
        facts->symbolByFact[keys[position].factIndex] = facts->symbolCount - 1u;
    }
}

TZrBool ZrParser_FlowFacts_Init(SZrSemanticContext *context, SZrFlowFacts *facts) {
    TZrSize count = context->referenceFacts.length;
    SZrFlowSymbolKey *keys;
    TZrSize tableSize;

    ZrCore_Memory_RawSet(facts, 0, sizeof(*facts));
    facts->context = context;
    if (count == 0u) {
        return ZR_TRUE;
    }
    if (count > ZR_MAX_SIZE / sizeof(*keys)) {
        return ZR_FALSE;
    }

    /* A file has at most as many symbols as facts. */
    tableSize = count * sizeof(TZrSize);
    facts->factCount = count;
    facts->symbolByFact = (TZrSize *)flow_facts_alloc(context, tableSize);
    facts->slotBySymbol = (TZrSize *)flow_facts_alloc(context, tableSize);
    facts->readByFact = (TZrSize *)flow_facts_alloc(context, tableSize);
    if (facts->symbolByFact == ZR_NULL || facts->slotBySymbol == ZR_NULL || facts->readByFact == ZR_NULL) {
        return ZR_FALSE;
    }
    keys = (SZrFlowSymbolKey *)flow_facts_alloc(context, count * sizeof(*keys));
    if (keys == ZR_NULL) {
        return ZR_FALSE;
    }
    flow_facts_number_symbols(facts, keys);
    flow_facts_release(context, keys, count * sizeof(*keys));
    return ZR_TRUE;
}

void ZrParser_FlowFacts_Free(SZrFlowFacts *facts) {
    TZrSize tableSize = facts->factCount * sizeof(TZrSize);

    flow_facts_release(facts->context, facts->symbolByFact, tableSize);
    flow_facts_release(facts->context, facts->slotBySymbol, tableSize);
    flow_facts_release(facts->context, facts->readByFact, tableSize);
    ZrCore_Memory_RawSet(facts, 0, sizeof(*facts));
}

TZrBool ZrParser_FlowRoot_AddSymbol(SZrFlowFacts *facts,
                                    SZrFlowRoot *root,
                                    TZrSize symbol,
                                    TZrSize *outSlot) {
    if (facts->slotBySymbol[symbol] == ZR_FLOW_NO_INDEX) {
        if (!ZrCore_Array_TryPush(facts->context->state, &root->symbols, &symbol)) {
            return ZR_FALSE;
        }
        facts->slotBySymbol[symbol] = root->symbols.length - 1u;
    }
    *outSlot = facts->slotBySymbol[symbol];
    return ZR_TRUE;
}

/* Statements can overlap, so a read may come up again; it keeps its snapshot. */
TZrBool ZrParser_FlowRoot_AddFact(SZrFlowFacts *facts, SZrFlowRoot *root, TZrSize factIndex) {
    SZrState *state = facts->context->state;
    const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
            &facts->context->referenceFacts, factIndex);
    SZrFlowFact entry;

    entry.factIndex = factIndex;
    if (!ZrParser_FlowRoot_AddSymbol(facts, root, facts->symbolByFact[factIndex], &entry.slot)) {
        return ZR_FALSE;
    }
    if (fact->kind == ZR_SEMANTIC_REFERENCE_READ && facts->readByFact[factIndex] == ZR_FLOW_NO_INDEX) {
        if (!ZrCore_Array_TryPush(state, &root->reads, &factIndex)) {
            return ZR_FALSE;
        }
        facts->readByFact[factIndex] = root->reads.length - 1u;
    }
    entry.readIndex = facts->readByFact[factIndex];
    return ZrCore_Array_TryPush(state, &root->facts, &entry);
}

static TZrBool flow_root_init(SZrState *state, SZrFlowRoot *root) {
    TZrSize capacity = ZR_PARSER_INITIAL_CAPACITY_TINY;

    ZrCore_Memory_RawSet(root, 0, sizeof(*root));
    return ZrCore_Array_TryInit(state, &root->symbols, sizeof(TZrSize), capacity) &&
           ZrCore_Array_TryInit(state, &root->statements, sizeof(SZrFlowStatement), capacity) &&
           ZrCore_Array_TryInit(state, &root->facts, sizeof(SZrFlowFact), capacity) &&
           ZrCore_Array_TryInit(state, &root->reads, sizeof(TZrSize), capacity);
}

TZrBool ZrParser_FlowRoot_Build(SZrFlowFacts *facts,
                                const SZrParserCfg *cfg,
                                TZrFlowStatementVisitor visitor,
                                void *userData,
                                SZrFlowRoot *root) {
    SZrState *state = facts->context->state;

    if (!flow_root_init(state, root)) {
        return ZR_FALSE;
    }
    for (TZrSize blockIndex = 0u; blockIndex < cfg->blocks.length; blockIndex++) {
        const SZrParserCfgBlock *block =
                (const SZrParserCfgBlock *)ZrCore_Array_Get((SZrArray *)&cfg->blocks, blockIndex);
        SZrFlowStatement flowStatement;

        if (block->statement == ZR_NULL) {
            continue;
        }
        flowStatement.statement = block->statement;
        flowStatement.declaredSlot = ZR_FLOW_NO_INDEX;
        flowStatement.firstFact = root->facts.length;
        if (!visitor(facts, root, &flowStatement, block->statement, userData)) {
            return ZR_FALSE;
        }
        flowStatement.factCount = root->facts.length - flowStatement.firstFact;
        if ((flowStatement.factCount > 0u || flowStatement.declaredSlot != ZR_FLOW_NO_INDEX) &&
            !ZrCore_Array_TryPush(state, &root->statements, &flowStatement)) {
            return ZR_FALSE;
        }
    }
    /* A statement can have several blocks; their fact lists are equal, so any of them may be found. */
    if (root->statements.length > 1u) {
        qsort(root->statements.head,
              root->statements.length,
              sizeof(SZrFlowStatement),
              flow_statement_compare);
    }
    return ZR_TRUE;
}

void ZrParser_FlowRoot_Free(SZrFlowFacts *facts, SZrFlowRoot *root) {
    SZrState *state = facts->context->state;

    for (TZrSize slot = 0u; slot < root->symbols.length; slot++) {
        facts->slotBySymbol[*(TZrSize *)ZrCore_Array_Get(&root->symbols, slot)] = ZR_FLOW_NO_INDEX;
    }
    for (TZrSize readIndex = 0u; readIndex < root->reads.length; readIndex++) {
        facts->readByFact[*(TZrSize *)ZrCore_Array_Get(&root->reads, readIndex)] = ZR_FLOW_NO_INDEX;
    }
    ZrCore_Array_Free(state, &root->symbols);
    ZrCore_Array_Free(state, &root->statements);
    ZrCore_Array_Free(state, &root->facts);
    ZrCore_Array_Free(state, &root->reads);
}

const SZrFlowStatement *ZrParser_FlowRoot_FindStatement(const SZrFlowRoot *root,
                                                        const SZrAstNode *statement) {
    SZrFlowStatement key;

    if (root->statements.length == 0u) {
        return ZR_NULL;
    }
    key.statement = statement;
    return (const SZrFlowStatement *)bsearch(&key,
                                             root->statements.head,
                                             root->statements.length,
                                             sizeof(key),
                                             flow_statement_compare);
}

const SZrFlowFact *ZrParser_FlowRoot_FactAt(const SZrFlowRoot *root, TZrSize position) {
    return (const SZrFlowFact *)ZrCore_Array_Get((SZrArray *)&root->facts, position);
}
