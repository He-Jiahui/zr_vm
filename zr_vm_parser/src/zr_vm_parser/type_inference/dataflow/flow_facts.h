#ifndef ZR_VM_PARSER_TYPE_INFERENCE_FLOW_FACTS_H
#define ZR_VM_PARSER_TYPE_INFERENCE_FLOW_FACTS_H

#include "zr_vm_parser/cfg.h"
#include "zr_vm_parser/semantic_facts.h"

#define ZR_FLOW_NO_INDEX ZR_MAX_SIZE

/**
 * @brief Numbers the symbols of one file for the forward analyses of its reference facts.
 * @note Covers resolved declaration, read and write facts. slotBySymbol and readByFact describe the root that
 *       is being analyzed; every entry is ZR_FLOW_NO_INDEX between two roots.
 *       Valid while no fact is added or removed.
 */
typedef struct SZrFlowFacts {
    SZrSemanticContext *context;
    TZrSize factCount;
    TZrSize symbolCount;
    TZrSize *symbolByFact; /* ZR_FLOW_NO_INDEX for a fact that is not covered */
    TZrSize *slotBySymbol;
    TZrSize *readByFact;
} SZrFlowFacts;

/** @brief A fact that a statement applies, with the slot of its symbol and, for a read, its snapshot. */
typedef struct SZrFlowFact {
    TZrSize factIndex;
    TZrSize slot;
    TZrSize readIndex;
} SZrFlowFact;

/** @brief The facts of a statement are facts[firstFact .. firstFact + factCount) of its root, in fact order. */
typedef struct SZrFlowStatement {
    const SZrAstNode *statement;
    TZrSize declaredSlot; /* ZR_FLOW_NO_INDEX unless the analysis sets it */
    TZrSize firstFact;
    TZrSize factCount;
} SZrFlowStatement;

/** @brief What one CFG root needs: only symbols of facts that its statements apply have a slot. */
typedef struct SZrFlowRoot {
    SZrArray symbols;    /* symbol number of each slot */
    SZrArray statements; /* SZrFlowStatement, sorted by statement address */
    SZrArray facts;      /* SZrFlowFact */
    SZrArray reads;      /* fact index of each read snapshot */
} SZrFlowRoot;

/** @brief Adds the facts of flowStatement->statement with FlowRoot_AddFact, in fact order. */
typedef TZrBool (*TZrFlowStatementVisitor)(SZrFlowFacts *facts,
                                           SZrFlowRoot *root,
                                           SZrFlowStatement *flowStatement,
                                           SZrAstNode *statement,
                                           void *userData);

ZR_PARSER_API TZrBool ZrParser_FlowFacts_Accepts(const SZrSemanticReferenceFact *fact);

/** @brief Free is required also after a failure. */
ZR_PARSER_API TZrBool ZrParser_FlowFacts_Init(SZrSemanticContext *context, SZrFlowFacts *facts);
ZR_PARSER_API void ZrParser_FlowFacts_Free(SZrFlowFacts *facts);

/** @brief Visits every block statement of the CFG once. FlowRoot_Free is required also after a failure. */
ZR_PARSER_API TZrBool ZrParser_FlowRoot_Build(SZrFlowFacts *facts,
                                              const SZrParserCfg *cfg,
                                              TZrFlowStatementVisitor visitor,
                                              void *userData,
                                              SZrFlowRoot *root);
ZR_PARSER_API void ZrParser_FlowRoot_Free(SZrFlowFacts *facts, SZrFlowRoot *root);

ZR_PARSER_API TZrBool ZrParser_FlowRoot_AddSymbol(SZrFlowFacts *facts,
                                                  SZrFlowRoot *root,
                                                  TZrSize symbol,
                                                  TZrSize *outSlot);
ZR_PARSER_API TZrBool ZrParser_FlowRoot_AddFact(SZrFlowFacts *facts, SZrFlowRoot *root, TZrSize factIndex);

/** @brief Null when the statement has neither facts nor a declared slot. */
ZR_PARSER_API const SZrFlowStatement *ZrParser_FlowRoot_FindStatement(const SZrFlowRoot *root,
                                                                      const SZrAstNode *statement);
ZR_PARSER_API const SZrFlowFact *ZrParser_FlowRoot_FactAt(const SZrFlowRoot *root, TZrSize position);

#endif // ZR_VM_PARSER_TYPE_INFERENCE_FLOW_FACTS_H
