#include "type_inference/dataflow/dataflow.h"
#include "type_inference/dataflow/reference_fact_index.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/cfg.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"

#include <stdlib.h>

/* 每个符号槽最多保留八个不同到达范围；超限时置槽内 rangeOverflow，表示候选集合可能不完整。 */
#define ZR_SEMANTIC_RD_MAX_DEFINITION_RANGES 8U
/* A statement owns at most this many separate expressions. */
#define ZR_SEMANTIC_RD_MAX_STATEMENT_NODES 2U
#define ZR_SEMANTIC_RD_NO_INDEX ZR_MAX_SIZE

/* UNKNOWN 表示没有可知到达范围；SINGLE 仅表示可证明的唯一范围；合流无法证明唯一时为 AMBIGUOUS。 */
typedef enum EZrSemanticRdSlotState {
    ZR_SEMANTIC_RD_SLOT_UNKNOWN = 0,
    ZR_SEMANTIC_RD_SLOT_SINGLE,
    ZR_SEMANTIC_RD_SLOT_AMBIGUOUS
} EZrSemanticRdSlotState;

/* range 只作 SINGLE 的兼容标量；ranges 保存有界备选，rangeOverflow 说明备选可能不完整。 */
typedef struct SZrSemanticRdSlot {
    EZrSemanticRdSlotState state;
    SZrFileRange range;
    SZrFileRange ranges[ZR_SEMANTIC_RD_MAX_DEFINITION_RANGES];
    TZrSize rangeCount;
    TZrBool rangeOverflow;
} SZrSemanticRdSlot;

/* 两个数组按相同索引并行保存 canonical symbol identity 与入口声明范围。 */
typedef struct SZrSemanticRdSymbolMap {
    SZrArray symbolIds;
    SZrArray declarationRanges;
} SZrSemanticRdSymbolMap;

/* A fact that a statement applies, with its symbol slot and read snapshot in the current root. */
typedef struct SZrSemanticRdOwnedFact {
    TZrSize factIndex;
    TZrSize symbolIndex;
    TZrSize readIndex;
} SZrSemanticRdOwnedFact;

/* The facts of one statement are facts[firstFact .. firstFact + factCount) of its root, in fact order. */
typedef struct SZrSemanticRdStatement {
    const SZrAstNode *statement;
    TZrSize firstFact;
    TZrSize factCount;
} SZrSemanticRdStatement;

/* Shared by all roots of one file. rootSymbolByFileSymbol and readByFact hold NO_INDEX between two roots. */
typedef struct SZrSemanticRdFile {
    SZrSemanticContext *context;
    SZrSemanticRdSymbolMap symbols;
    SZrReferenceFactIndex factIndex;
    TZrSize *fileSymbolByFact;
    TZrSize *rootSymbolByFileSymbol;
    TZrSize *readByFact;
    TZrSize factCount;
} SZrSemanticRdFile;

/* The symbols, statements and reads of one CFG root. */
typedef struct SZrSemanticRdRoot {
    SZrSemanticRdSymbolMap symbols;
    SZrArray statements; /* SZrSemanticRdStatement, sorted by statement address */
    SZrArray facts;      /* SZrSemanticRdOwnedFact */
    SZrArray reads;      /* fact index of each read snapshot */
} SZrSemanticRdRoot;

/* 一次同步求解的回调数据；context/root 借用，两个 read snapshot 缓冲只在求解期间拥有。 */
typedef struct SZrSemanticRdAnalysis {
    SZrSemanticContext *context;
    const SZrSemanticRdRoot *root;
    SZrSemanticRdSlot *readSlots;
    TZrBool *readSlotSeen;
} SZrSemanticRdAnalysis;

/* source 一致先按指针 identity（含双 NULL）；仅双方非空时比较字符串内容。 */
static TZrBool semantic_rd_same_source(SZrString *left, SZrString *right) {
    if (left == right) {
        return ZR_TRUE;
    }
    return left != ZR_NULL &&
           right != ZR_NULL &&
           ZrCore_String_Equal(left, right);
}

static TZrBool semantic_rd_has_offset(const SZrFilePosition *position) {
    return position != ZR_NULL && position->offset > 0;
}

static TZrBool semantic_rd_range_is_known(const SZrFileRange *range) {
    if (range == ZR_NULL) {
        return ZR_FALSE;
    }

    return range->source != ZR_NULL ||
           range->start.line != 0 ||
           range->start.column != 0 ||
           range->start.offset != 0 ||
           range->end.line != 0 ||
           range->end.column != 0 ||
           range->end.offset != 0;
}

/* 定义备选按同源位置去重，避免把同一声明的不同访问重复发布。 */
static TZrBool semantic_rd_ranges_equal(const SZrFileRange *left,
                                        const SZrFileRange *right) {
    if (left == ZR_NULL || right == ZR_NULL ||
        !semantic_rd_same_source(left->source, right->source)) {
        return ZR_FALSE;
    }

    if (semantic_rd_has_offset(&left->start) ||
        semantic_rd_has_offset(&left->end) ||
        semantic_rd_has_offset(&right->start) ||
        semantic_rd_has_offset(&right->end)) {
        return left->start.offset == right->start.offset &&
               left->end.offset == right->end.offset;
    }

    return left->start.line == right->start.line &&
           left->start.column == right->start.column &&
           left->end.line == right->end.line &&
           left->end.column == right->end.column;
}

/* 范围回退先按 source 指针/非空文本判等（双 NULL 也相等），再按 offset 或行列比较。 */
static TZrBool semantic_rd_range_contains_range(const SZrFileRange *outer,
                                                const SZrFileRange *inner) {
    if (outer == ZR_NULL || inner == ZR_NULL ||
        !semantic_rd_range_is_known(outer) ||
        !semantic_rd_range_is_known(inner) ||
        !semantic_rd_same_source(outer->source, inner->source)) {
        return ZR_FALSE;
    }

    if ((semantic_rd_has_offset(&outer->start) ||
         semantic_rd_has_offset(&outer->end)) &&
        (semantic_rd_has_offset(&inner->start) ||
         semantic_rd_has_offset(&inner->end))) {
        return inner->start.offset >= outer->start.offset &&
               inner->end.offset <= outer->end.offset;
    }

    if (inner->start.line < outer->start.line ||
        inner->end.line > outer->end.line) {
        return ZR_FALSE;
    }
    if (inner->start.line == outer->start.line &&
        inner->start.column < outer->start.column) {
        return ZR_FALSE;
    }
    if (inner->end.line == outer->end.line &&
        inner->end.column > outer->end.column) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool semantic_rd_node_contains_fact(SZrAstNode *node,
                                              const SZrSemanticReferenceFact *fact) {
    if (node == ZR_NULL || fact == ZR_NULL) {
        return ZR_FALSE;
    }
    if (fact->node == node) {
        return ZR_TRUE;
    }
    return semantic_rd_range_contains_range(&node->location, &fact->range);
}

static TZrBool semantic_rd_reference_is_symbol_definition(
        const SZrSemanticReferenceFact *fact) {
    if (fact == ZR_NULL ||
        !fact->isResolved ||
        fact->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }

    return fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION ||
           fact->kind == ZR_SEMANTIC_REFERENCE_WRITE;
}

/* 声明优先其声明范围，写入使用自身位置；该规则统一线性和 CFG 定义投影。 */
static void semantic_rd_reference_set_own_definition(SZrSemanticReferenceFact *fact) {
    if (!semantic_rd_reference_is_symbol_definition(fact)) {
        return;
    }

    if (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION &&
        semantic_rd_range_is_known(&fact->declarationRange)) {
        fact->definitionRange = fact->declarationRange;
    } else {
        fact->definitionRange = fact->range;
    }
    fact->hasDefinitionRange = semantic_rd_range_is_known(&fact->definitionRange);
}

static TZrBool semantic_rd_symbol_map_find(const SZrSemanticRdSymbolMap *map,
                                           TZrSymbolId symbolId,
                                           TZrSize *outIndex) {
    TZrSize index;

    if (outIndex != ZR_NULL) {
        *outIndex = 0;
    }
    if (map == ZR_NULL ||
        !map->symbolIds.isValid ||
        symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }

    for (index = 0; index < map->symbolIds.length; index++) {
        TZrSymbolId *candidate =
                (TZrSymbolId *)ZrCore_Array_Get((SZrArray *)&map->symbolIds, index);
        if (candidate != ZR_NULL && *candidate == symbolId) {
            if (outIndex != ZR_NULL) {
                *outIndex = index;
            }
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static SZrFileRange *semantic_rd_symbol_map_range_at(const SZrSemanticRdSymbolMap *map,
                                                     TZrSize index) {
    if (map == ZR_NULL || !map->declarationRanges.isValid ||
        index >= map->declarationRanges.length) {
        return ZR_NULL;
    }
    return (SZrFileRange *)ZrCore_Array_Get((SZrArray *)&map->declarationRanges, index);
}

/* map 新项必须同步追加两条平行数组；已有 identity 只补缺失的声明范围。 */
static TZrBool semantic_rd_symbol_map_add_or_update(SZrState *state,
                                                    SZrSemanticRdSymbolMap *map,
                                                    TZrSymbolId symbolId,
                                                    const SZrFileRange *declarationRange) {
    TZrSize index;
    SZrFileRange emptyRange;
    SZrFileRange rangeCopy;

    if (state == ZR_NULL ||
        map == ZR_NULL ||
        !map->symbolIds.isValid ||
        !map->declarationRanges.isValid ||
        symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }

    if (semantic_rd_symbol_map_find(map, symbolId, &index)) {
        SZrFileRange *storedRange = semantic_rd_symbol_map_range_at(map, index);
        if (storedRange != ZR_NULL &&
            !semantic_rd_range_is_known(storedRange) &&
            semantic_rd_range_is_known(declarationRange)) {
            *storedRange = *declarationRange;
        }
        return ZR_TRUE;
    }

    ZrCore_Memory_RawSet(&emptyRange, 0, sizeof(emptyRange));
    rangeCopy = semantic_rd_range_is_known(declarationRange)
                        ? *declarationRange
                        : emptyRange;
    ZrCore_Array_Push(state, &map->symbolIds, &symbolId);
    ZrCore_Array_Push(state, &map->declarationRanges, &rangeCopy);
    return ZR_TRUE;
}

static const SZrFileRange *semantic_rd_fact_declaration_range(
        const SZrSemanticReferenceFact *fact) {
    if (fact == ZR_NULL) {
        return ZR_NULL;
    }
    if (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION &&
        fact->hasDefinitionRange &&
        semantic_rd_range_is_known(&fact->definitionRange)) {
        return &fact->definitionRange;
    }
    if (semantic_rd_range_is_known(&fact->declarationRange)) {
        return &fact->declarationRange;
    }
    if (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION) {
        return &fact->range;
    }
    return ZR_NULL;
}

/* BUG: Array_Init 仍可能留下 isValid=true、head=null；非空匹配事实会继续 Push 空 head。 */
static TZrBool semantic_rd_build_symbol_map(SZrSemanticContext *context,
                                            SZrSemanticRdSymbolMap *map) {
    TZrSize capacity;
    TZrSize index;

    if (context == ZR_NULL ||
        context->state == ZR_NULL ||
        map == ZR_NULL ||
        !context->referenceFacts.isValid) {
        return ZR_FALSE;
    }

    capacity = context->referenceFacts.length > 0
                       ? context->referenceFacts.length
                       : ZR_PARSER_INITIAL_CAPACITY_TINY;
    ZrCore_Array_Init(context->state, &map->symbolIds, sizeof(TZrSymbolId), capacity);
    ZrCore_Array_Init(context->state, &map->declarationRanges, sizeof(SZrFileRange), capacity);

    for (index = 0; index < context->referenceFacts.length; index++) {
        SZrSemanticReferenceFact *fact =
                (SZrSemanticReferenceFact *)ZrCore_Array_Get(&context->referenceFacts, index);
        if (fact == ZR_NULL ||
            !fact->isResolved ||
            fact->symbolId == ZR_SEMANTIC_ID_INVALID) {
            continue;
        }
        if (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION ||
            fact->kind == ZR_SEMANTIC_REFERENCE_READ ||
            fact->kind == ZR_SEMANTIC_REFERENCE_WRITE) {
            if (!semantic_rd_symbol_map_add_or_update(context->state,
                                                      map,
                                                      fact->symbolId,
                                                      semantic_rd_fact_declaration_range(fact))) {
                return ZR_FALSE;
            }
        }
    }

    return ZR_TRUE;
}

static void semantic_rd_free_symbol_map(SZrSemanticContext *context,
                                        SZrSemanticRdSymbolMap *map) {
    if (context == ZR_NULL || context->state == ZR_NULL || map == ZR_NULL) {
        return;
    }
    ZrCore_Array_Free(context->state, &map->symbolIds);
    ZrCore_Array_Free(context->state, &map->declarationRanges);
}

/* TODO: byte count 使用整个 context 的 symbol 数，但尚无可证明的 count 上限或 checked-size gate。
 * CFG 的 block 上限只约束图节点，不能证明该槽数或 read-fact 临时数组的大小安全。 */
static TZrSize semantic_rd_state_size(TZrSize symbolCount) {
    return sizeof(SZrSemanticRdSlot) * symbolCount;
}

static SZrSemanticRdSlot *semantic_rd_slot(void *state, TZrSize symbolIndex) {
    if (state == ZR_NULL) {
        return ZR_NULL;
    }
    return &((SZrSemanticRdSlot *)state)[symbolIndex];
}

/* 覆盖定义时丢弃旧路径候选和溢出标记；未知 range 不留下旧标量。 */
static void semantic_rd_set_slot(void *state,
                                 TZrSize symbolIndex,
                                 EZrSemanticRdSlotState slotState,
                                 const SZrFileRange *range) {
    SZrSemanticRdSlot *slot = semantic_rd_slot(state, symbolIndex);

    if (slot == ZR_NULL) {
        return;
    }

    slot->state = slotState;
    slot->rangeCount = 0;
    slot->rangeOverflow = ZR_FALSE;
    if (range != ZR_NULL && semantic_rd_range_is_known(range)) {
        slot->range = *range;
        slot->ranges[0] = *range;
        slot->rangeCount = 1;
    } else {
        ZrCore_Memory_RawSet(&slot->range, 0, sizeof(slot->range));
    }
}

static TZrBool semantic_rd_slot_has_range(const SZrSemanticRdSlot *slot,
                                          const SZrFileRange *range) {
    TZrSize index;

    if (slot == ZR_NULL || range == ZR_NULL || !semantic_rd_range_is_known(range)) {
        return ZR_FALSE;
    }

    for (index = 0; index < slot->rangeCount; index++) {
        if (semantic_rd_ranges_equal(&slot->ranges[index], range)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* 只收已知且不同的范围；达到固定上限后保留 overflow 信号而不写越界。 */
static TZrBool semantic_rd_slot_add_range(SZrSemanticRdSlot *slot,
                                          const SZrFileRange *range) {
    if (slot == ZR_NULL || range == ZR_NULL || !semantic_rd_range_is_known(range)) {
        return ZR_FALSE;
    }
    if (semantic_rd_slot_has_range(slot, range)) {
        return ZR_FALSE;
    }
    if (slot->rangeCount >= ZR_SEMANTIC_RD_MAX_DEFINITION_RANGES) {
        slot->rangeOverflow = ZR_TRUE;
        return ZR_FALSE;
    }

    slot->ranges[slot->rangeCount] = *range;
    slot->rangeCount++;
    return ZR_TRUE;
}

/* 合并已保存候选并传播 overflow；返回值报告新增可见候选，而非所有标志变化。 */
static TZrBool semantic_rd_slot_add_ranges(SZrSemanticRdSlot *dst,
                                           const SZrSemanticRdSlot *src) {
    TZrSize index;
    TZrBool changed = ZR_FALSE;

    if (dst == ZR_NULL || src == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < src->rangeCount; index++) {
        if (semantic_rd_slot_add_range(dst, &src->ranges[index])) {
            changed = ZR_TRUE;
        }
    }
    if (src->rangeOverflow) {
        dst->rangeOverflow = ZR_TRUE;
    }
    return changed;
}

/* predecessor join 将不同唯一范围提升为模糊集合；changed 决定后继是否重新入队。 */
static TZrBool semantic_rd_merge_slot(SZrSemanticRdSlot *dst,
                                      const SZrSemanticRdSlot *src) {
    TZrBool changed;

    if (dst == ZR_NULL || src == ZR_NULL) {
        return ZR_FALSE;
    }

    if (dst->state == src->state) {
        if (dst->state != ZR_SEMANTIC_RD_SLOT_SINGLE ||
            semantic_rd_ranges_equal(&dst->range, &src->range)) {
            return semantic_rd_slot_add_ranges(dst, src);
        }
    }

    if (dst->state == ZR_SEMANTIC_RD_SLOT_UNKNOWN &&
        src->state == ZR_SEMANTIC_RD_SLOT_UNKNOWN) {
        return ZR_FALSE;
    }

    if (dst->state == ZR_SEMANTIC_RD_SLOT_SINGLE &&
        src->state == ZR_SEMANTIC_RD_SLOT_SINGLE &&
        semantic_rd_ranges_equal(&dst->range, &src->range)) {
        return semantic_rd_slot_add_ranges(dst, src);
    }

    changed = dst->state != ZR_SEMANTIC_RD_SLOT_AMBIGUOUS;
    if (dst->state == ZR_SEMANTIC_RD_SLOT_SINGLE) {
        (void)semantic_rd_slot_add_range(dst, &dst->range);
    }
    if (src->state == ZR_SEMANTIC_RD_SLOT_SINGLE) {
        changed = semantic_rd_slot_add_range(dst, &src->range) || changed;
    }
    changed = semantic_rd_slot_add_ranges(dst, src) || changed;

    dst->state = ZR_SEMANTIC_RD_SLOT_AMBIGUOUS;
    ZrCore_Memory_RawSet(&dst->range, 0, sizeof(dst->range));
    return changed;
}

/* 声明/写入是覆盖型 transfer：当前 symbol 槽改为事实自身的定义位置。 */
static void semantic_rd_apply_definition_fact(void *state,
                                              TZrSize symbolIndex,
                                              SZrSemanticReferenceFact *fact) {
    semantic_rd_reference_set_own_definition(fact);
    if (fact->hasDefinitionRange) {
        semantic_rd_set_slot(state,
                             symbolIndex,
                             ZR_SEMANTIC_RD_SLOT_SINGLE,
                             &fact->definitionRange);
    }
}

/* 每次重算 READ 投影前先释放旧数组，避免重复 worklist 访问累积旧路径。 */
static void semantic_rd_clear_fact_definition_ranges(SZrSemanticContext *context,
                                                     SZrSemanticReferenceFact *fact) {
    if (context == ZR_NULL || context->state == ZR_NULL || fact == ZR_NULL) {
        return;
    }

    if (fact->definitionRanges.isValid) {
        ZrCore_Array_Free(context->state, &fact->definitionRanges);
    }
    ZrCore_Array_Construct(&fact->definitionRanges);
}

/* BUG: 清空后的数组在此重建；若 Array_Init 的底层分配失败，紧随其后的 Push 会用空 head。 */
static TZrBool semantic_rd_append_fact_definition_range(SZrSemanticContext *context,
                                                        SZrSemanticReferenceFact *fact,
                                                        const SZrFileRange *range) {
    SZrFileRange rangeCopy;

    if (context == ZR_NULL ||
        context->state == ZR_NULL ||
        fact == ZR_NULL ||
        range == ZR_NULL ||
        !semantic_rd_range_is_known(range)) {
        return ZR_FALSE;
    }

    if (!fact->definitionRanges.isValid) {
        ZrCore_Array_Init(context->state,
                          &fact->definitionRanges,
                          sizeof(SZrFileRange),
                          ZR_PARSER_INITIAL_CAPACITY_TINY);
    }
    rangeCopy = *range;
    ZrCore_Array_Push(context->state, &fact->definitionRanges, &rangeCopy);
    return ZR_TRUE;
}

/* READ 既保留多路径候选供 DefinitionsOf 查询，也只在 SINGLE 时填充兼容标量字段。
 * TODO: rangeOverflow 未投影到 fact，需核实下游是否允许把截断数组当完整候选。 */
static void semantic_rd_apply_read_slot_to_fact(SZrSemanticContext *context,
                                                SZrSemanticReferenceFact *fact,
                                                const SZrSemanticRdSlot *slot) {
    TZrSize index;

    if (fact == ZR_NULL || slot == ZR_NULL) {
        return;
    }

    semantic_rd_clear_fact_definition_ranges(context, fact);
    for (index = 0; index < slot->rangeCount; index++) {
        (void)semantic_rd_append_fact_definition_range(context, fact, &slot->ranges[index]);
    }

    if (slot->state == ZR_SEMANTIC_RD_SLOT_SINGLE &&
        semantic_rd_range_is_known(&slot->range)) {
        fact->definitionRange = slot->range;
        fact->hasDefinitionRange = ZR_TRUE;
        return;
    }

    fact->hasDefinitionRange = ZR_FALSE;
}

/* 同一 READ 可被 worklist 多次访问；快照必须按路径合并，不能采用最后一次覆盖。 */
static void semantic_rd_record_read_slot(SZrSemanticRdAnalysis *analysis,
                                         TZrSize readIndex,
                                         const SZrSemanticRdSlot *value) {
    if (analysis->readSlotSeen[readIndex]) {
        (void)semantic_rd_merge_slot(&analysis->readSlots[readIndex], value);
        return;
    }

    analysis->readSlots[readIndex] = *value;
    analysis->readSlotSeen[readIndex] = ZR_TRUE;
}

/* 读取当前输入槽形成一次路径快照；跨访问的聚合由 readSlots 单独负责。 */
static void semantic_rd_apply_read_fact(void *state,
                                        SZrSemanticRdAnalysis *analysis,
                                        const SZrSemanticRdOwnedFact *owned) {
    const SZrSemanticRdSlot *slot = semantic_rd_slot(state, owned->symbolIndex);
    SZrSemanticRdSlot value;

    semantic_rd_set_slot(&value, 0, ZR_SEMANTIC_RD_SLOT_UNKNOWN, ZR_NULL);
    if (slot->state == ZR_SEMANTIC_RD_SLOT_SINGLE &&
        semantic_rd_range_is_known(&slot->range)) {
        semantic_rd_set_slot(&value, 0, ZR_SEMANTIC_RD_SLOT_SINGLE, &slot->range);
    } else if (slot->state == ZR_SEMANTIC_RD_SLOT_AMBIGUOUS) {
        value = *slot;
    }

    semantic_rd_record_read_slot(analysis, owned->readIndex, &value);
}

/* solver 成功后再提交每个已见 READ 的聚合快照；未见事实保留先前线性结果。 */
static void semantic_rd_apply_read_slots(SZrSemanticRdAnalysis *analysis) {
    const SZrArray *reads = &analysis->root->reads;

    for (TZrSize readIndex = 0; readIndex < reads->length; readIndex++) {
        TZrSize factIndex = *(TZrSize *)ZrCore_Array_Get((SZrArray *)reads, readIndex);

        if (analysis->readSlotSeen[readIndex]) {
            semantic_rd_apply_read_slot_to_fact(
                    analysis->context,
                    (SZrSemanticReferenceFact *)ZrCore_Array_Get(&analysis->context->referenceFacts, factIndex),
                    &analysis->readSlots[readIndex]);
        }
    }
}

/** @brief class/struct 方法的可执行体；抽象方法没有 body。 */
static SZrAstNode *semantic_rd_method_body(SZrAstNode *node) {
    if (node == ZR_NULL) {
        return ZR_NULL;
    }
    switch (node->type) {
        case ZR_AST_CLASS_METHOD:
            return node->data.classMethod.body;
        case ZR_AST_STRUCT_METHOD:
            return node->data.structMethod.body;
        default:
            return ZR_NULL;
    }
}

/** @brief 事实落在成员方法体内时，类型声明的整段范围不能再线性接收它。 */
static TZrBool semantic_rd_fact_in_member_method(SZrAstNode *typeNode,
                                                 const SZrSemanticReferenceFact *fact) {
    SZrAstNodeArray *members = ZR_NULL;
    TZrSize index;

    if (typeNode == ZR_NULL) {
        return ZR_FALSE;
    }
    if (typeNode->type == ZR_AST_CLASS_DECLARATION) {
        members = typeNode->data.classDeclaration.members;
    } else if (typeNode->type == ZR_AST_STRUCT_DECLARATION) {
        members = typeNode->data.structDeclaration.members;
    }
    if (members == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < members->count; index++) {
        SZrAstNode *body = semantic_rd_method_body(members->nodes[index]);
        if (semantic_rd_node_contains_fact(body, fact)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* 各语句只认自己负责的直接表达式；块和控制流容器不抢走子体 facts。未特判的 AST 才用整节点。
 * A function declaration owns only its name, which has no node; see semantic_rd_fact_in_statement. */
static TZrSize semantic_rd_statement_nodes(SZrAstNode *statement,
                                           SZrAstNode *nodes[ZR_SEMANTIC_RD_MAX_STATEMENT_NODES]) {
    nodes[0] = ZR_NULL;
    nodes[1] = ZR_NULL;
    switch (statement->type) {
        case ZR_AST_VARIABLE_DECLARATION:
            nodes[0] = statement->data.variableDeclaration.pattern;
            nodes[1] = statement->data.variableDeclaration.value;
            return 2U;
        case ZR_AST_FOREACH_LOOP:
            nodes[0] = statement->data.foreachLoop.expr;
            nodes[1] = statement->data.foreachLoop.pattern;
            return 2U;
        case ZR_AST_EXPRESSION_STATEMENT:
            nodes[0] = statement->data.expressionStatement.expr;
            return 1U;
        case ZR_AST_RETURN_STATEMENT:
            nodes[0] = statement->data.returnStatement.expr;
            return 1U;
        case ZR_AST_THROW_STATEMENT:
            nodes[0] = statement->data.throwStatement.expr;
            return 1U;
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            nodes[0] = statement->data.breakContinueStatement.expr;
            return 1U;
        case ZR_AST_IF_EXPRESSION:
            nodes[0] = statement->data.ifExpression.condition;
            return 1U;
        case ZR_AST_WHILE_LOOP:
            nodes[0] = statement->data.whileLoop.cond;
            return 1U;
        case ZR_AST_FOR_LOOP:
            nodes[0] = statement->data.forLoop.cond;
            return 1U;
        case ZR_AST_SWITCH_EXPRESSION:
            nodes[0] = statement->data.switchExpression.expr;
            return 1U;
        case ZR_AST_SWITCH_CASE:
            nodes[0] = statement->data.switchCase.value;
            return 1U;
        case ZR_AST_BLOCK:
        case ZR_AST_CATCH_CLAUSE:
        case ZR_AST_SWITCH_DEFAULT:
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
        case ZR_AST_FUNCTION_DECLARATION:
            return 0U;
        default:
            nodes[0] = statement;
            return 1U;
    }
}

/* class/struct 声明排除方法体。 */
static TZrBool semantic_rd_fact_in_statement(SZrAstNode *statement,
                                             const SZrSemanticReferenceFact *fact) {
    SZrAstNode *nodes[ZR_SEMANTIC_RD_MAX_STATEMENT_NODES];
    TZrSize nodeCount;

    if (statement->type == ZR_AST_FUNCTION_DECLARATION) {
        return semantic_rd_range_contains_range(&statement->data.functionDeclaration.nameLocation,
                                                &fact->range);
    }
    nodeCount = semantic_rd_statement_nodes(statement, nodes);
    for (TZrSize index = 0; index < nodeCount; index++) {
        if (semantic_rd_node_contains_fact(nodes[index], fact)) {
            return !semantic_rd_fact_in_member_method(statement, fact);
        }
    }
    return ZR_FALSE;
}

/* Leaves every fact that semantic_rd_fact_in_statement accepts in index->found, and possibly others. */
static void semantic_rd_find_statement_facts(SZrReferenceFactIndex *index, SZrAstNode *statement) {
    SZrAstNode *nodes[ZR_SEMANTIC_RD_MAX_STATEMENT_NODES];
    TZrSize nodeCount;

    ZrParser_ReferenceFactIndex_Begin(index);
    if (statement->type == ZR_AST_FUNCTION_DECLARATION) {
        ZrParser_ReferenceFactIndex_AddRange(index, &statement->data.functionDeclaration.nameLocation);
    }
    nodeCount = semantic_rd_statement_nodes(statement, nodes);
    for (TZrSize nodeIndex = 0; nodeIndex < nodeCount; nodeIndex++) {
        ZrParser_ReferenceFactIndex_AddNode(index, nodes[nodeIndex]);
    }
    ZrParser_ReferenceFactIndex_End(index);
}

static int semantic_rd_statement_compare(const void *left, const void *right) {
    const SZrAstNode *a = ((const SZrSemanticRdStatement *)left)->statement;
    const SZrAstNode *b = ((const SZrSemanticRdStatement *)right)->statement;

    if (a == b) {
        return 0;
    }
    return a < b ? -1 : 1;
}

/* Dataflow 会重访语句；每次都从当前 out-state 顺序应用该语句拥有的 resolved facts。 */
static void semantic_rd_transfer_statement(SZrAstNode *statement, void *state, void *userData) {
    SZrSemanticRdAnalysis *analysis = (SZrSemanticRdAnalysis *)userData;
    const SZrSemanticRdRoot *root = analysis->root;
    const SZrSemanticRdStatement *owner;
    SZrSemanticRdStatement key;

    if (statement == ZR_NULL || state == ZR_NULL || root->statements.length == 0) {
        return;
    }
    key.statement = statement;
    owner = (const SZrSemanticRdStatement *)bsearch(&key,
                                                    root->statements.head,
                                                    root->statements.length,
                                                    sizeof(key),
                                                    semantic_rd_statement_compare);
    if (owner == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < owner->factCount; index++) {
        const SZrSemanticRdOwnedFact *owned = (const SZrSemanticRdOwnedFact *)ZrCore_Array_Get(
                (SZrArray *)&root->facts, owner->firstFact + index);
        SZrSemanticReferenceFact *fact = (SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &analysis->context->referenceFacts, owned->factIndex);

        if (fact->kind == ZR_SEMANTIC_REFERENCE_READ) {
            semantic_rd_apply_read_fact(state, analysis, owned);
        } else {
            semantic_rd_apply_definition_fact(state, owned->symbolIndex, fact);
        }
    }
}

/* 入口把全局 map 中已知声明范围作为初始可导航定义，其余槽保持 UNKNOWN。 */
static void semantic_rd_init_entry(void *state, void *userData) {
    SZrSemanticRdAnalysis *analysis = (SZrSemanticRdAnalysis *)userData;
    TZrSize index;

    if (state == ZR_NULL || analysis == ZR_NULL) {
        return;
    }

    ZrCore_Memory_RawSet(state,
                         0,
                         semantic_rd_state_size(analysis->root->symbols.symbolIds.length));
    for (index = 0; index < analysis->root->symbols.symbolIds.length; index++) {
        const SZrFileRange *declarationRange =
                semantic_rd_symbol_map_range_at(&analysis->root->symbols, index);
        if (semantic_rd_range_is_known(declarationRange)) {
            semantic_rd_set_slot(state,
                                 index,
                                 ZR_SEMANTIC_RD_SLOT_SINGLE,
                                 declarationRange);
        }
    }
}

/* predecessor 状态按 symbol 槽逐项合并；只要一个槽变化就请求 worklist 重算。 */
static TZrBool semantic_rd_join(void *dst, const void *src, void *userData) {
    SZrSemanticRdAnalysis *analysis = (SZrSemanticRdAnalysis *)userData;
    TZrSize index;
    TZrBool changed = ZR_FALSE;

    if (dst == ZR_NULL ||
        src == ZR_NULL ||
        analysis == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < analysis->root->symbols.symbolIds.length; index++) {
        SZrSemanticRdSlot *dstSlot = &((SZrSemanticRdSlot *)dst)[index];
        const SZrSemanticRdSlot *srcSlot = &((const SZrSemanticRdSlot *)src)[index];

        if (semantic_rd_merge_slot(dstSlot, srcSlot)) {
            changed = ZR_TRUE;
        }
    }

    return changed;
}

static TZrPtr semantic_rd_alloc(SZrSemanticContext *context, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(context->state->global, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
}

static void semantic_rd_release(SZrSemanticContext *context, TZrPtr buffer, TZrSize size) {
    if (buffer != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(context->state->global, buffer, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
}

static TZrBool semantic_rd_root_init(SZrSemanticContext *context, SZrSemanticRdRoot *root) {
    SZrState *state = context->state;

    return ZrCore_Array_TryInit(state, &root->symbols.symbolIds, sizeof(TZrSymbolId),
                                ZR_PARSER_INITIAL_CAPACITY_TINY) &&
           ZrCore_Array_TryInit(state, &root->symbols.declarationRanges, sizeof(SZrFileRange),
                                ZR_PARSER_INITIAL_CAPACITY_TINY) &&
           ZrCore_Array_TryInit(state, &root->statements, sizeof(SZrSemanticRdStatement),
                                ZR_PARSER_INITIAL_CAPACITY_TINY) &&
           ZrCore_Array_TryInit(state, &root->facts, sizeof(SZrSemanticRdOwnedFact),
                                ZR_PARSER_INITIAL_CAPACITY_TINY) &&
           ZrCore_Array_TryInit(state, &root->reads, sizeof(TZrSize), ZR_PARSER_INITIAL_CAPACITY_TINY);
}

/* Also clears what this root left in the tables of the file. */
static void semantic_rd_root_free(SZrSemanticRdFile *file, SZrSemanticRdRoot *root) {
    SZrState *state = file->context->state;

    for (TZrSize index = 0; index < root->facts.length; index++) {
        const SZrSemanticRdOwnedFact *owned =
                (const SZrSemanticRdOwnedFact *)ZrCore_Array_Get(&root->facts, index);
        file->readByFact[owned->factIndex] = ZR_SEMANTIC_RD_NO_INDEX;
        file->rootSymbolByFileSymbol[file->fileSymbolByFact[owned->factIndex]] = ZR_SEMANTIC_RD_NO_INDEX;
    }
    semantic_rd_free_symbol_map(file->context, &root->symbols);
    ZrCore_Array_Free(state, &root->statements);
    ZrCore_Array_Free(state, &root->facts);
    ZrCore_Array_Free(state, &root->reads);
}

/* Records the fact first, so that semantic_rd_root_free finds its table entries after a failure. */
static TZrBool semantic_rd_root_add_fact(SZrSemanticRdFile *file,
                                         SZrSemanticRdRoot *root,
                                         TZrSize factIndex) {
    SZrState *state = file->context->state;
    const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
            &file->context->referenceFacts, factIndex);
    TZrSize fileSymbol = file->fileSymbolByFact[factIndex];
    TZrSize *rootSymbol = &file->rootSymbolByFileSymbol[fileSymbol];
    SZrSemanticRdOwnedFact owned;
    TZrSymbolId symbolId = fact->symbolId;

    owned.factIndex = factIndex;
    owned.symbolIndex = *rootSymbol != ZR_SEMANTIC_RD_NO_INDEX ? *rootSymbol : root->symbols.symbolIds.length;
    owned.readIndex = file->readByFact[factIndex];
    if (fact->kind == ZR_SEMANTIC_REFERENCE_READ && owned.readIndex == ZR_SEMANTIC_RD_NO_INDEX) {
        owned.readIndex = root->reads.length;
    }
    if (!ZrCore_Array_TryPush(state, &root->facts, &owned)) {
        return ZR_FALSE;
    }
    if (owned.readIndex != file->readByFact[factIndex]) {
        file->readByFact[factIndex] = owned.readIndex;
        if (!ZrCore_Array_TryPush(state, &root->reads, &factIndex)) {
            return ZR_FALSE;
        }
    }
    if (*rootSymbol != ZR_SEMANTIC_RD_NO_INDEX) {
        return ZR_TRUE;
    }
    *rootSymbol = owned.symbolIndex;
    return ZrCore_Array_TryPush(state, &root->symbols.symbolIds, &symbolId) &&
           ZrCore_Array_TryPush(state,
                                &root->symbols.declarationRanges,
                                semantic_rd_symbol_map_range_at(&file->symbols, fileSymbol));
}

/* Finds the facts of every block statement once, before the solver starts to revisit blocks.
 * Only symbols of these facts get a slot. Slots evolve independently per symbol (init, join and
 * transfer never mix symbols), so every included symbol reaches the same fixpoint as with all symbols
 * of the file, and the state copied per block scales with the root. */
static TZrBool semantic_rd_root_build(SZrSemanticRdFile *file,
                                      const SZrParserCfg *cfg,
                                      SZrSemanticRdRoot *root) {
    SZrSemanticContext *context = file->context;

    for (TZrSize blockIndex = 0; blockIndex < cfg->blocks.length; blockIndex++) {
        const SZrParserCfgBlock *block =
                (const SZrParserCfgBlock *)ZrCore_Array_Get((SZrArray *)&cfg->blocks, blockIndex);
        SZrSemanticRdStatement owner;

        if (block->statement == ZR_NULL) {
            continue;
        }
        owner.statement = block->statement;
        owner.firstFact = root->facts.length;
        semantic_rd_find_statement_facts(&file->factIndex, block->statement);
        for (TZrSize index = 0; index < file->factIndex.foundCount; index++) {
            TZrSize factIndex = file->factIndex.found[index];
            const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                    &context->referenceFacts, factIndex);

            if (semantic_rd_fact_in_statement(block->statement, fact) &&
                !semantic_rd_root_add_fact(file, root, factIndex)) {
                return ZR_FALSE;
            }
        }
        owner.factCount = root->facts.length - owner.firstFact;
        if (owner.factCount > 0 && !ZrCore_Array_TryPush(context->state, &root->statements, &owner)) {
            return ZR_FALSE;
        }
    }
    /* A statement can have several blocks; their fact lists are equal, so any of them may be found. */
    if (root->statements.length > 1) {
        qsort(root->statements.head,
              root->statements.length,
              sizeof(SZrSemanticRdStatement),
              semantic_rd_statement_compare);
    }
    return ZR_TRUE;
}

/* The reads of this root are written to their facts only after the solver has succeeded. */
static TZrBool semantic_rd_solve_root(SZrSemanticContext *context,
                                      const SZrParserCfg *cfg,
                                      const SZrSemanticRdRoot *root) {
    SZrParserDataflowResult result;
    SZrParserDataflowAnalysis analysis;
    SZrSemanticRdAnalysis semanticAnalysis;
    TZrSize readCount = root->reads.length;
    TZrBool ok = ZR_TRUE;

    if (root->symbols.symbolIds.length == 0) {
        return ZR_TRUE;
    }

    semanticAnalysis.context = context;
    semanticAnalysis.root = root;
    semanticAnalysis.readSlots = ZR_NULL;
    semanticAnalysis.readSlotSeen = ZR_NULL;
    if (readCount > 0) {
        semanticAnalysis.readSlots =
                (SZrSemanticRdSlot *)semantic_rd_alloc(context, readCount * sizeof(SZrSemanticRdSlot));
        semanticAnalysis.readSlotSeen = (TZrBool *)semantic_rd_alloc(context, readCount * sizeof(TZrBool));
        ok = semanticAnalysis.readSlots != ZR_NULL && semanticAnalysis.readSlotSeen != ZR_NULL;
    }

    ZrParser_DataflowResult_Init(&result);
    if (ok) {
        if (readCount > 0) {
            ZrCore_Memory_RawSet(semanticAnalysis.readSlotSeen, 0, readCount * sizeof(TZrBool));
        }
        analysis.direction = ZR_PARSER_DATAFLOW_FORWARD;
        analysis.stateSize = semantic_rd_state_size(root->symbols.symbolIds.length);
        analysis.initEntry = semantic_rd_init_entry;
        analysis.join = semantic_rd_join;
        analysis.transferStatement = semantic_rd_transfer_statement;
        analysis.userData = &semanticAnalysis;
        ok = ZrParser_Dataflow_Run(context->state, cfg, &analysis, &result);
    }
    if (ok) {
        semantic_rd_apply_read_slots(&semanticAnalysis);
    }
    ZrParser_DataflowResult_Free(context->state, &result);
    semantic_rd_release(context, semanticAnalysis.readSlots, readCount * sizeof(SZrSemanticRdSlot));
    semantic_rd_release(context, semanticAnalysis.readSlotSeen, readCount * sizeof(TZrBool));
    return ok;
}

static TZrBool semantic_rd_run_cfg_for_root(SZrSemanticRdFile *file, SZrAstNode *rootNode) {
    SZrSemanticContext *context = file->context;
    SZrSemanticRdRoot root;
    SZrParserCfg cfg;
    TZrBool ok;

    if (rootNode == ZR_NULL || file->symbols.symbolIds.length == 0) {
        return ZR_TRUE;
    }

    ZrCore_Memory_RawSet(&root, 0, sizeof(root));
    ZrParser_Cfg_Init(context->state, &cfg);
    ok = ZrParser_Cfg_BuildWithSemanticContext(context->state, &cfg, rootNode, context) &&
         semantic_rd_root_init(context, &root) &&
         semantic_rd_root_build(file, &cfg, &root) &&
         semantic_rd_solve_root(context, &cfg, &root);
    semantic_rd_root_free(file, &root);
    ZrParser_Cfg_Free(context->state, &cfg);
    return ok;
}

static TZrBool semantic_rd_resolve_node(SZrSemanticRdFile *file, SZrAstNode *node);

/* 函数 root 求解后只递归 block 的直接子项，避免把当前函数 body 当普通语句再次扫描。 */
static TZrBool semantic_rd_resolve_function_like_body(SZrSemanticRdFile *file, SZrAstNode *body) {
    TZrSize index;

    if (body == ZR_NULL || body->type != ZR_AST_BLOCK || body->data.block.body == ZR_NULL) {
        return ZR_TRUE;
    }

    for (index = 0; index < body->data.block.body->count; index++) {
        if (!semantic_rd_resolve_node(file, body->data.block.body->nodes[index])) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* 方法体用 body block 做 CFG 根：Cfg 只从 script、block 和 function declaration 抽取语句列表。 */
static TZrBool semantic_rd_resolve_method(SZrSemanticRdFile *file, SZrAstNode *method) {
    SZrAstNode *body = semantic_rd_method_body(method);

    if (body == ZR_NULL) {
        return ZR_TRUE;
    }
    if (!semantic_rd_run_cfg_for_root(file, body)) {
        return ZR_FALSE;
    }
    return semantic_rd_resolve_function_like_body(file, body);
}

/* script、function 与 class/struct 方法体各自建 CFG。类型声明只负责进入成员，不把方法体并进一条直线。 */
static TZrBool semantic_rd_resolve_node(SZrSemanticRdFile *file, SZrAstNode *node) {
    TZrSize index;

    if (node == ZR_NULL) {
        return ZR_TRUE;
    }

    switch (node->type) {
        case ZR_AST_SCRIPT:
            if (!semantic_rd_run_cfg_for_root(file, node)) {
                return ZR_FALSE;
            }
            if (node->data.script.statements == ZR_NULL) {
                return ZR_TRUE;
            }
            for (index = 0; index < node->data.script.statements->count; index++) {
                if (!semantic_rd_resolve_node(file, node->data.script.statements->nodes[index])) {
                    return ZR_FALSE;
                }
            }
            return ZR_TRUE;
        case ZR_AST_FUNCTION_DECLARATION:
            if (!semantic_rd_run_cfg_for_root(file, node)) {
                return ZR_FALSE;
            }
            return semantic_rd_resolve_function_like_body(file, node->data.functionDeclaration.body);
        case ZR_AST_CLASS_DECLARATION:
            if (node->data.classDeclaration.members == ZR_NULL) {
                return ZR_TRUE;
            }
            for (index = 0; index < node->data.classDeclaration.members->count; index++) {
                if (!semantic_rd_resolve_node(file, node->data.classDeclaration.members->nodes[index])) {
                    return ZR_FALSE;
                }
            }
            return ZR_TRUE;
        case ZR_AST_STRUCT_DECLARATION:
            if (node->data.structDeclaration.members == ZR_NULL) {
                return ZR_TRUE;
            }
            for (index = 0; index < node->data.structDeclaration.members->count; index++) {
                if (!semantic_rd_resolve_node(file, node->data.structDeclaration.members->nodes[index])) {
                    return ZR_FALSE;
                }
            }
            return ZR_TRUE;
        case ZR_AST_CLASS_METHOD:
        case ZR_AST_STRUCT_METHOD:
            return semantic_rd_resolve_method(file, node);
        case ZR_AST_BLOCK:
            return semantic_rd_resolve_function_like_body(file, node);
        default:
            return ZR_TRUE;
    }
}

static void semantic_rd_file_free(SZrSemanticRdFile *file) {
    TZrSize tableSize = file->factCount * sizeof(TZrSize);

    semantic_rd_release(file->context, file->fileSymbolByFact, tableSize);
    semantic_rd_release(file->context, file->rootSymbolByFileSymbol, tableSize);
    semantic_rd_release(file->context, file->readByFact, tableSize);
    ZrParser_ReferenceFactIndex_Free(file->context, &file->factIndex);
    semantic_rd_free_symbol_map(file->context, &file->symbols);
}

/* No file has more symbols than facts, so the fact count bounds all three tables. */
static TZrBool semantic_rd_file_build(SZrSemanticRdFile *file) {
    SZrSemanticContext *context = file->context;
    TZrSize factCount = context->referenceFacts.length;
    TZrSize tableSize = factCount * sizeof(TZrSize);

    if (!semantic_rd_build_symbol_map(context, &file->symbols)) {
        return ZR_FALSE;
    }
    if (factCount == 0) {
        return ZR_TRUE;
    }
    file->factCount = factCount;
    file->fileSymbolByFact = (TZrSize *)semantic_rd_alloc(context, tableSize);
    file->rootSymbolByFileSymbol = (TZrSize *)semantic_rd_alloc(context, tableSize);
    file->readByFact = (TZrSize *)semantic_rd_alloc(context, tableSize);
    if (file->fileSymbolByFact == ZR_NULL || file->rootSymbolByFileSymbol == ZR_NULL ||
        file->readByFact == ZR_NULL || !ZrParser_ReferenceFactIndex_Build(context, &file->factIndex)) {
        return ZR_FALSE;
    }
    for (TZrSize factIndex = 0; factIndex < factCount; factIndex++) {
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &context->referenceFacts, factIndex);

        file->fileSymbolByFact[factIndex] = ZR_SEMANTIC_RD_NO_INDEX;
        file->rootSymbolByFileSymbol[factIndex] = ZR_SEMANTIC_RD_NO_INDEX;
        file->readByFact[factIndex] = ZR_SEMANTIC_RD_NO_INDEX;
        if (ZrParser_ReferenceFactIndex_Accepts(fact) &&
            !semantic_rd_symbol_map_find(&file->symbols, fact->symbolId, &file->fileSymbolByFact[factIndex])) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

TZrBool ZrParser_SemanticFacts_ResolveControlFlowReachingDefinitions(
        SZrSemanticContext *context,
        SZrAstNode *root) {
    SZrSemanticRdFile file;
    TZrBool ok;

    if (context == ZR_NULL ||
        context->state == ZR_NULL ||
        root == ZR_NULL ||
        !context->referenceFacts.isValid) {
        return ZR_FALSE;
    }

    ZrCore_Memory_RawSet(&file, 0, sizeof(file));
    file.context = context;
    ok = semantic_rd_file_build(&file) && semantic_rd_resolve_node(&file, root);
    semantic_rd_file_free(&file);
    return ok;
}
