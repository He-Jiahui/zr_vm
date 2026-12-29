#ifndef ZR_VM_PARSER_SEMANTIC_NODE_INDEX_H
#define ZR_VM_PARSER_SEMANTIC_NODE_INDEX_H

#include "zr_vm_parser/semantic.h"

#define ZR_SEMANTIC_NODE_INDEX_NONE ((TZrSize)-1)

/** @brief A fact array, its index, and where a fact of this array keeps its node. */
typedef struct SZrSemanticNodeFacts {
    const SZrArray *facts;
    const SZrSemanticNodeIndex *index;
    TZrSize nodeOffset;
} SZrSemanticNodeFacts;

void ZrParser_SemanticNodeIndex_Init(SZrSemanticNodeIndex *index);
/** @brief Forgets all facts and keeps the memory for the next analysis. */
void ZrParser_SemanticNodeIndex_Reset(SZrSemanticNodeIndex *index);
void ZrParser_SemanticNodeIndex_Free(SZrState *state, SZrSemanticNodeIndex *index);

/**
 * @brief Adds the last fact of the array. Call this once after each push.
 * @note If facts were added or removed in another way, the index is built again from the array.
 *       Without memory the index is dropped, and lookups scan the array.
 */
void ZrParser_SemanticNodeIndex_AddLast(
        SZrState *state,
        SZrSemanticNodeIndex *index,
        const SZrArray *facts,
        TZrSize nodeOffset);

/**
 * @brief Returns the position of the first fact of a node, or NONE. Next continues in the order of the array.
 * @note Neither function changes the index. An index that does not match the array is not used.
 * @pre A fact in the array may lose its node, but must not get another one.
 */
TZrSize ZrParser_SemanticNodeIndex_First(const SZrSemanticNodeFacts *source, const SZrAstNode *node);
TZrSize ZrParser_SemanticNodeIndex_Next(
        const SZrSemanticNodeFacts *source,
        const SZrAstNode *node,
        TZrSize position);

#endif
