#include "type_inference/dataflow/dataflow.h"
#include "type_inference/dataflow/flow_facts.h"
#include "type_inference/dataflow/reference_fact_index.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/cfg.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"

/* 每个符号槽最多保留八个不同到达范围；超限时置槽内 rangeOverflow，表示候选集合可能不完整。 */
#define ZR_SEMANTIC_RD_MAX_DEFINITION_RANGES 8U
/* A statement owns at most this many separate expressions. */
#define ZR_SEMANTIC_RD_MAX_STATEMENT_NODES 2U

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

/* Shared by all roots of one file. */
typedef struct SZrSemanticRdFile {
    SZrSemanticContext *context;
    SZrFlowFacts flow;
    SZrReferenceFactIndex factIndex;
    SZrFileRange *declarationRanges; /* 入口声明范围 of each symbol */
} SZrSemanticRdFile;

/* 一次同步求解的回调数据；file/root 借用，两个 read snapshot 缓冲只在求解期间拥有。 */
typedef struct SZrSemanticRdAnalysis {
    const SZrSemanticRdFile *file;
    const SZrFlowRoot *root;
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
                                        const SZrFlowFact *owned) {
    const SZrSemanticRdSlot *slot = semantic_rd_slot(state, owned->slot);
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
    SZrSemanticContext *context = analysis->file->context;
    const SZrArray *reads = &analysis->root->reads;

    for (TZrSize readIndex = 0; readIndex < reads->length; readIndex++) {
        TZrSize factIndex = *(TZrSize *)ZrCore_Array_Get((SZrArray *)reads, readIndex);

        if (analysis->readSlotSeen[readIndex]) {
            semantic_rd_apply_read_slot_to_fact(
                    context,
                    (SZrSemanticReferenceFact *)ZrCore_Array_Get(&context->referenceFacts, factIndex),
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

/* Dataflow 会重访语句；每次都从当前 out-state 顺序应用该语句拥有的 resolved facts。 */
static void semantic_rd_transfer_statement(SZrAstNode *statement, void *state, void *userData) {
    SZrSemanticRdAnalysis *analysis = (SZrSemanticRdAnalysis *)userData;
    const SZrFlowStatement *owner = ZrParser_FlowRoot_FindStatement(analysis->root, statement);

    if (state == ZR_NULL || owner == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0; index < owner->factCount; index++) {
        const SZrFlowFact *owned = ZrParser_FlowRoot_FactAt(analysis->root, owner->firstFact + index);
        SZrSemanticReferenceFact *fact = (SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &analysis->file->context->referenceFacts, owned->factIndex);

        if (fact->kind == ZR_SEMANTIC_REFERENCE_READ) {
            semantic_rd_apply_read_fact(state, analysis, owned);
        } else {
            semantic_rd_apply_definition_fact(state, owned->slot, fact);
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
                         semantic_rd_state_size(analysis->root->symbols.length));
    for (index = 0; index < analysis->root->symbols.length; index++) {
        TZrSize symbol = *(TZrSize *)ZrCore_Array_Get((SZrArray *)&analysis->root->symbols, index);
        const SZrFileRange *declarationRange = &analysis->file->declarationRanges[symbol];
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

    for (index = 0; index < analysis->root->symbols.length; index++) {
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

/* Finds the facts of every block statement once, before the solver starts to revisit blocks.
 * Slots evolve independently per symbol (init, join and transfer never mix symbols), so the symbols of
 * these facts reach the same fixpoint as with all symbols of the file. */
static TZrBool semantic_rd_visit_statement(SZrFlowFacts *facts,
                                           SZrFlowRoot *root,
                                           SZrFlowStatement *flowStatement,
                                           SZrAstNode *statement,
                                           void *userData) {
    SZrReferenceFactIndex *factIndex = &((SZrSemanticRdFile *)userData)->factIndex;

    ZR_UNUSED_PARAMETER(flowStatement);
    semantic_rd_find_statement_facts(factIndex, statement);
    for (TZrSize position = 0; position < factIndex->foundCount; position++) {
        TZrSize index = factIndex->found[position];
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &facts->context->referenceFacts, index);

        if (semantic_rd_fact_in_statement(statement, fact) && !ZrParser_FlowRoot_AddFact(facts, root, index)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* The reads of this root are written to their facts only after the solver has succeeded. */
static TZrBool semantic_rd_solve_root(const SZrSemanticRdFile *file,
                                      const SZrParserCfg *cfg,
                                      const SZrFlowRoot *root) {
    SZrSemanticContext *context = file->context;
    SZrParserDataflowResult result;
    SZrParserDataflowAnalysis analysis;
    SZrSemanticRdAnalysis semanticAnalysis;
    TZrSize readCount = root->reads.length;
    TZrBool ok = ZR_TRUE;

    if (root->symbols.length == 0) {
        return ZR_TRUE;
    }

    semanticAnalysis.file = file;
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
        analysis.stateSize = semantic_rd_state_size(root->symbols.length);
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
    SZrFlowRoot root;
    SZrParserCfg cfg;
    TZrBool ok;

    if (rootNode == ZR_NULL || file->flow.symbolCount == 0) {
        return ZR_TRUE;
    }

    ZrCore_Memory_RawSet(&root, 0, sizeof(root));
    ZrParser_Cfg_Init(context->state, &cfg);
    ok = ZrParser_Cfg_BuildWithSemanticContext(context->state, &cfg, rootNode, context) &&
         ZrParser_FlowRoot_Build(&file->flow, &cfg, semantic_rd_visit_statement, file, &root) &&
         semantic_rd_solve_root(file, &cfg, &root);
    ZrParser_FlowRoot_Free(&file->flow, &root);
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
    semantic_rd_release(file->context,
                        file->declarationRanges,
                        file->flow.symbolCount * sizeof(*file->declarationRanges));
    ZrParser_ReferenceFactIndex_Free(file->context, &file->factIndex);
    ZrParser_FlowFacts_Free(&file->flow);
}

/* The first fact with a known declaration range decides for its symbol. */
static TZrBool semantic_rd_file_build(SZrSemanticRdFile *file) {
    SZrSemanticContext *context = file->context;
    TZrSize size;

    if (!ZrParser_FlowFacts_Init(context, &file->flow)) {
        return ZR_FALSE;
    }
    if (file->flow.symbolCount == 0) {
        return ZR_TRUE;
    }
    size = file->flow.symbolCount * sizeof(*file->declarationRanges);
    file->declarationRanges = (SZrFileRange *)semantic_rd_alloc(context, size);
    if (file->declarationRanges == ZR_NULL || !ZrParser_ReferenceFactIndex_Build(context, &file->factIndex)) {
        return ZR_FALSE;
    }
    ZrCore_Memory_RawSet(file->declarationRanges, 0, size);
    for (TZrSize factIndex = 0; factIndex < file->flow.factCount; factIndex++) {
        TZrSize symbol = file->flow.symbolByFact[factIndex];
        const SZrFileRange *range;

        if (symbol == ZR_FLOW_NO_INDEX || semantic_rd_range_is_known(&file->declarationRanges[symbol])) {
            continue;
        }
        range = semantic_rd_fact_declaration_range((const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &context->referenceFacts, factIndex));
        if (semantic_rd_range_is_known(range)) {
            file->declarationRanges[symbol] = *range;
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
