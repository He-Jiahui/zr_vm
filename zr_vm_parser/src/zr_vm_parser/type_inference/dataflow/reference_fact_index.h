#ifndef ZR_VM_PARSER_TYPE_INFERENCE_REFERENCE_FACT_INDEX_H
#define ZR_VM_PARSER_TYPE_INFERENCE_REFERENCE_FACT_INDEX_H

#include "zr_vm_parser/semantic_facts.h"

/** @brief One sort key with the fact it belongs to. */
typedef struct SZrReferenceFactKey {
    TZrUInt64 key;
    TZrSize factIndex;
} SZrReferenceFactKey;

/**
 * @brief Finds the facts that a statement can own without scanning all facts of the file.
 * @note Holds resolved declaration, read and write facts. A query returns every fact that has one of the
 *       given nodes or lies in one of the given ranges, and may return others: the caller applies its own test.
 *       Valid while no fact is added or removed and no fact changes its node or range.
 */
typedef struct SZrReferenceFactIndex {
    SZrReferenceFactKey *byStart; /* facts whose range has ordered offsets */
    TZrSize byStartCount;
    SZrReferenceFactKey *byNode;
    TZrSize byNodeCount;
    TZrSize *unordered; /* facts that only a line and column can place */
    TZrSize unorderedCount;
    TZrSize *found;
    TZrSize foundCount;
    TZrBool *isFound;
    TZrSize factCount;
} SZrReferenceFactIndex;

/** @brief True for the facts that Build puts in the index. */
ZR_PARSER_API TZrBool ZrParser_ReferenceFactIndex_Accepts(const SZrSemanticReferenceFact *fact);

/** @brief Builds the index; Free is required also after a failure. */
ZR_PARSER_API TZrBool ZrParser_ReferenceFactIndex_Build(
        const SZrSemanticContext *context,
        SZrReferenceFactIndex *index);

ZR_PARSER_API void ZrParser_ReferenceFactIndex_Free(
        const SZrSemanticContext *context,
        SZrReferenceFactIndex *index);

/** @brief Starts a query and drops the result of the previous one. */
ZR_PARSER_API void ZrParser_ReferenceFactIndex_Begin(SZrReferenceFactIndex *index);

/** @brief Adds the facts of this node and the facts in its location. */
ZR_PARSER_API void ZrParser_ReferenceFactIndex_AddNode(
        SZrReferenceFactIndex *index,
        const SZrAstNode *node);

ZR_PARSER_API void ZrParser_ReferenceFactIndex_AddRange(
        SZrReferenceFactIndex *index,
        const SZrFileRange *range);

/** @brief Sorts index->found by fact order. */
ZR_PARSER_API void ZrParser_ReferenceFactIndex_End(SZrReferenceFactIndex *index);

#endif // ZR_VM_PARSER_TYPE_INFERENCE_REFERENCE_FACT_INDEX_H
