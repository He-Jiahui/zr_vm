#ifndef ZR_VM_PARSER_TYPE_INFERENCE_DATAFLOW_OWNERSHIP_FACTS_H
#define ZR_VM_PARSER_TYPE_INFERENCE_DATAFLOW_OWNERSHIP_FACTS_H

#include "type_inference/dataflow/dataflow_ownership_symbols.h"

/** @brief A reference fact of a symbol that has a slot in the ownership state. */
typedef struct SZrDataflowOwnershipFact {
    TZrSize factIndex;
    TZrSize symbolIndex;
} SZrDataflowOwnershipFact;

/**
 * @brief The reference facts that can change or check the ownership state, both lists in fact order.
 * @note reads has the resolved reads. Of several reads of one symbol at one node, only the first counts,
 *       so that one read in the source does not move a value twice.
 *       writes has the writes and declarations.
 */
typedef struct SZrDataflowOwnershipFacts {
    SZrDataflowOwnershipFact *reads;
    TZrSize readCount;
    SZrDataflowOwnershipFact *writes;
    TZrSize writeCount;
    TZrSize capacity;
} SZrDataflowOwnershipFacts;

/**
 * @brief Collects the facts for one analysis.
 * @pre facts is zeroed; the symbols come from the same reference facts, which must not change until Free.
 * @return FALSE when there is no memory; Free is still allowed.
 */
TZrBool ZrParser_DataflowOwnership_FactsBuild(
        const SZrSemanticContext *context,
        const SZrSemanticOwnershipSymbolMap *symbols,
        SZrDataflowOwnershipFacts *facts);
void ZrParser_DataflowOwnership_FactsFree(
        const SZrSemanticContext *context,
        SZrDataflowOwnershipFacts *facts);

#endif
