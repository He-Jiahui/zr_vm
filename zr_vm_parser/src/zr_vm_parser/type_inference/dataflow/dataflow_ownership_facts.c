#include "type_inference/dataflow/dataflow_ownership_facts.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/memory.h"
#include "zr_vm_parser/semantic_facts.h"

typedef struct SZrOwnershipRead {
    const SZrAstNode *node;
    SZrDataflowOwnershipFact fact;
} SZrOwnershipRead;

static const SZrSemanticReferenceFact *ownership_fact_at(const SZrSemanticContext *context, TZrSize factIndex) {
    return (const SZrSemanticReferenceFact *)ZrCore_Array_Get((SZrArray *)&context->referenceFacts, factIndex);
}

/* Puts the reads of one symbol at one node next to each other, the first one in front. */
static int ownership_read_compare(const void *left, const void *right) {
    const SZrOwnershipRead *a = (const SZrOwnershipRead *)left;
    const SZrOwnershipRead *b = (const SZrOwnershipRead *)right;

    if (a->node != b->node) {
        return (uintptr_t)a->node < (uintptr_t)b->node ? -1 : 1;
    }
    if (a->fact.symbolIndex != b->fact.symbolIndex) {
        return a->fact.symbolIndex < b->fact.symbolIndex ? -1 : 1;
    }
    if (a->fact.factIndex != b->fact.factIndex) {
        return a->fact.factIndex < b->fact.factIndex ? -1 : 1;
    }
    return 0;
}

static int ownership_fact_compare(const void *left, const void *right) {
    TZrSize a = ((const SZrDataflowOwnershipFact *)left)->factIndex;
    TZrSize b = ((const SZrDataflowOwnershipFact *)right)->factIndex;

    if (a == b) {
        return 0;
    }
    return a < b ? -1 : 1;
}

/* An unresolved read also hides the later ones of its group. */
static void ownership_facts_keep_first_reads(const SZrSemanticContext *context,
                                             SZrOwnershipRead *found,
                                             TZrSize count,
                                             SZrDataflowOwnershipFacts *facts) {
    if (count > 1) {
        qsort(found, count, sizeof(*found), ownership_read_compare);
    }
    for (TZrSize index = 0; index < count; index++) {
        if (index > 0 &&
            found[index].node == found[index - 1].node &&
            found[index].fact.symbolIndex == found[index - 1].fact.symbolIndex) {
            continue;
        }
        if (ownership_fact_at(context, found[index].fact.factIndex)->isResolved) {
            facts->reads[facts->readCount++] = found[index].fact;
        }
    }
    if (facts->readCount > 1) {
        qsort(facts->reads, facts->readCount, sizeof(*facts->reads), ownership_fact_compare);
    }
}

static void ownership_facts_collect(const SZrSemanticContext *context,
                                    const SZrSemanticOwnershipSymbolMap *symbols,
                                    SZrOwnershipRead *found,
                                    SZrDataflowOwnershipFacts *facts) {
    TZrSize foundCount = 0;

    for (TZrSize index = 0; index < facts->capacity; index++) {
        const SZrSemanticReferenceFact *reference = ownership_fact_at(context, index);
        SZrDataflowOwnershipFact fact;

        if (reference->kind != ZR_SEMANTIC_REFERENCE_READ &&
            reference->kind != ZR_SEMANTIC_REFERENCE_WRITE &&
            reference->kind != ZR_SEMANTIC_REFERENCE_DECLARATION) {
            continue;
        }
        if (!ZrParser_DataflowOwnership_SymbolFind(symbols, reference->symbolId, &fact.symbolIndex)) {
            continue;
        }
        fact.factIndex = index;
        if (reference->kind == ZR_SEMANTIC_REFERENCE_READ) {
            found[foundCount].node = reference->node;
            found[foundCount++].fact = fact;
        } else {
            facts->writes[facts->writeCount++] = fact;
        }
    }
    ownership_facts_keep_first_reads(context, found, foundCount, facts);
}

static TZrPtr ownership_facts_alloc(const SZrSemanticContext *context, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(context->state->global, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
}

static void ownership_facts_release(const SZrSemanticContext *context, TZrPtr buffer, TZrSize size) {
    if (buffer != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(context->state->global, buffer, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
}

TZrBool ZrParser_DataflowOwnership_FactsBuild(
        const SZrSemanticContext *context,
        const SZrSemanticOwnershipSymbolMap *symbols,
        SZrDataflowOwnershipFacts *facts) {
    TZrSize count = context->referenceFacts.length;
    SZrOwnershipRead *found;
    TZrBool ok;

    if (count == 0) {
        return ZR_TRUE;
    }
    if (count > ZR_MAX_SIZE / sizeof(*found)) {
        return ZR_FALSE;
    }
    facts->capacity = count;
    facts->reads = (SZrDataflowOwnershipFact *)ownership_facts_alloc(context, count * sizeof(*facts->reads));
    facts->writes = (SZrDataflowOwnershipFact *)ownership_facts_alloc(context, count * sizeof(*facts->writes));
    found = (SZrOwnershipRead *)ownership_facts_alloc(context, count * sizeof(*found));
    ok = facts->reads != ZR_NULL && facts->writes != ZR_NULL && found != ZR_NULL;
    if (ok) {
        ownership_facts_collect(context, symbols, found, facts);
    }
    ownership_facts_release(context, found, count * sizeof(*found));
    return ok;
}

void ZrParser_DataflowOwnership_FactsFree(
        const SZrSemanticContext *context,
        SZrDataflowOwnershipFacts *facts) {
    ownership_facts_release(context, facts->reads, facts->capacity * sizeof(*facts->reads));
    ownership_facts_release(context, facts->writes, facts->capacity * sizeof(*facts->writes));
    memset(facts, 0, sizeof(*facts));
}
