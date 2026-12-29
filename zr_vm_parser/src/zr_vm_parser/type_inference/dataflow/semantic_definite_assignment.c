#include "type_inference/dataflow/dataflow.h"
#include "type_inference/dataflow/dataflow_definite_assignment.h"
#include "type_inference/dataflow/flow_facts.h"
#include "type_inference/dataflow/semantic_da_ast.h"

#include "zr_vm_core/array.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/cfg.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"

#include <stdlib.h>

/** @brief The place of a fact's node in the AST preorder. */
typedef struct SZrSemanticDaPosition {
    TZrSize begin;
    TZrSize factIndex;
} SZrSemanticDaPosition;

/**
 * @brief Shared by all CFG roots of one file.
 * @note positions is sorted; unplaced holds the facts whose node is not in the AST. Together they cover every
 *       fact of flow once. found is the result of the last search.
 */
typedef struct SZrSemanticDaFile {
    SZrSemanticContext *context;
    SZrFlowFacts flow;
    SZrSemanticDaAstIndex astIndex;
    SZrSemanticDaPosition *positions;
    TZrSize positionCount;
    TZrSize *unplaced;
    TZrSize unplacedCount;
    TZrSize *found;
    TZrSize foundCount;
} SZrSemanticDaFile;

/**
 * @brief 在单个 CFG 根分析期间借用文件级表、根表与 READ 聚合缓冲。
 * @note 两个按 root->reads 索引的缓冲由 solve_root 分配和释放。
 */
typedef struct SZrSemanticDaAnalysis {
    const SZrSemanticDaFile *file;
    const SZrFlowRoot *root;
    EZrParserDefiniteAssignmentState *readStates;
    TZrBool *readStateSeen;
    TZrSize slotCount;
} SZrSemanticDaAnalysis;

/** @brief 以指针身份或字符串值比较两个 source 名称；两个空名称不匹配。 */
static TZrBool semantic_da_same_source(SZrString *left, SZrString *right) {
    if (left == right) {
        return ZR_TRUE;
    }
    return left != ZR_NULL &&
           right != ZR_NULL &&
           ZrCore_String_Equal(left, right);
}

/** @brief 仅把正 offset 视作可用于字节区间比较的位置。 */
static TZrBool semantic_da_has_offset(const SZrFilePosition *position) {
    return position != ZR_NULL && position->offset > 0;
}

/** @brief source 或任一非零端点字段存在时，视为可参与 fact 归属匹配的范围。 */
static TZrBool semantic_da_range_is_known(const SZrFileRange *range) {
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

/**
 * @brief 在同一 source 内判断外层 AST 范围是否覆盖事实范围。
 * @note 两边都有 offset 信息时优先比较字节端点；否则退回行列端点。
 */
static TZrBool semantic_da_range_contains_range(const SZrFileRange *outer,
                                                const SZrFileRange *inner) {
    if (outer == ZR_NULL || inner == ZR_NULL ||
        !semantic_da_range_is_known(outer) ||
        !semantic_da_range_is_known(inner) ||
        !semantic_da_same_source(outer->source, inner->source)) {
        return ZR_FALSE;
    }

    if ((semantic_da_has_offset(&outer->start) ||
         semantic_da_has_offset(&outer->end)) &&
        (semantic_da_has_offset(&inner->start) ||
         semantic_da_has_offset(&inner->end))) {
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

/* Real AST identity decides ownership; only synthetic facts may use ranges. */
static TZrBool semantic_da_node_contains_fact(const SZrSemanticDaFile *file,
                                              SZrAstNode *node,
                                              const SZrSemanticReferenceFact *fact) {
    EZrSemanticDaAstMatch match;

    if (node == ZR_NULL || fact == ZR_NULL) {
        return ZR_FALSE;
    }
    match = ZrParser_SemanticDaAst_Match(&file->astIndex, node, fact->node);
    return match == ZR_SEMANTIC_DA_AST_INCLUDED ||
           (match == ZR_SEMANTIC_DA_AST_LEGACY &&
            semantic_da_range_contains_range(&node->location, &fact->range));
}

static TZrBool semantic_da_ranges_equal(const SZrFileRange *left,
                                       const SZrFileRange *right) {
    return semantic_da_range_is_known(left) && semantic_da_range_is_known(right) &&
           semantic_da_same_source(left->source, right->source) &&
           left->start.offset == right->start.offset &&
           left->start.line == right->start.line &&
           left->start.column == right->start.column &&
           left->end.offset == right->end.offset &&
           left->end.line == right->end.line &&
           left->end.column == right->end.column;
}

/**
 * @brief Resolve a declaration by AST identity, or exact range for synthetic facts.
 * @pre file->found holds the facts of the statement; both rules only accept facts from there.
 */
static TZrBool semantic_da_find_declared_symbol(const SZrSemanticDaFile *file,
                                               const SZrAstNode *statement,
                                               TZrSize *outSymbol) {
    const SZrAstNode *pattern = statement->data.variableDeclaration.pattern;

    for (TZrSize pass = 0; pass < 2; pass++) {
        TZrSize symbol = ZR_FLOW_NO_INDEX;

        for (TZrSize position = 0; position < file->foundCount; position++) {
            TZrSize factIndex = file->found[position];
            const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                    &file->context->referenceFacts, factIndex);

            if (fact->kind != ZR_SEMANTIC_REFERENCE_DECLARATION) {
                continue;
            }
            if (pass == 0 ? (fact->node != statement && fact->node != pattern)
                          : (ZrParser_SemanticDaAst_Match(&file->astIndex, pattern, fact->node) !=
                                     ZR_SEMANTIC_DA_AST_LEGACY ||
                             !semantic_da_ranges_equal(&pattern->location, &fact->range))) {
                continue;
            }
            if (symbol != ZR_FLOW_NO_INDEX && symbol != file->flow.symbolByFact[factIndex]) {
                return ZR_FALSE;
            }
            symbol = file->flow.symbolByFact[factIndex];
        }
        if (symbol != ZR_FLOW_NO_INDEX) {
            *outSymbol = symbol;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/** @brief 将三值数据流状态写回语义 fact；未知默认保守映射为 MAYBE_INIT。 */
static EZrSemanticDefiniteAssignmentState semantic_da_to_reference_state(
        EZrParserDefiniteAssignmentState state) {
    switch (state) {
        case ZR_PARSER_DEFINITE_ASSIGNMENT_UNINIT:
            return ZR_SEMANTIC_DEFINITE_ASSIGNMENT_UNINIT;
        case ZR_PARSER_DEFINITE_ASSIGNMENT_INIT:
            return ZR_SEMANTIC_DEFINITE_ASSIGNMENT_INIT;
        case ZR_PARSER_DEFINITE_ASSIGNMENT_MAYBE_INIT:
        default:
            return ZR_SEMANTIC_DEFINITE_ASSIGNMENT_MAYBE_INIT;
    }
}

/**
 * @brief 将语义 fact 状态转成数据流域状态，UNKNOWN 与未识别值落到 MAYBE_INIT。
 * TODO: 全仓当前只有此定义而没有调用；确认它是待接入的回读边界还是可删的遗留 helper。
 */
static EZrParserDefiniteAssignmentState semantic_da_from_reference_state(
        EZrSemanticDefiniteAssignmentState state) {
    switch (state) {
        case ZR_SEMANTIC_DEFINITE_ASSIGNMENT_UNINIT:
            return ZR_PARSER_DEFINITE_ASSIGNMENT_UNINIT;
        case ZR_SEMANTIC_DEFINITE_ASSIGNMENT_INIT:
            return ZR_PARSER_DEFINITE_ASSIGNMENT_INIT;
        case ZR_SEMANTIC_DEFINITE_ASSIGNMENT_MAYBE_INIT:
        case ZR_SEMANTIC_DEFINITE_ASSIGNMENT_UNKNOWN:
        default:
            return ZR_PARSER_DEFINITE_ASSIGNMENT_MAYBE_INIT;
    }
}

/** @brief 同一 READ fact 多次经过 CFG 时保留相同状态，任意状态冲突归为 MAYBE_INIT。 */
static EZrParserDefiniteAssignmentState semantic_da_join_state(
        EZrParserDefiniteAssignmentState left,
        EZrParserDefiniteAssignmentState right) {
    return left == right ? left : ZR_PARSER_DEFINITE_ASSIGNMENT_MAYBE_INIT;
}

/** @brief 无 initializer 的变量声明从 UNINIT 开始，其余 statement 默认按 INIT。 */
static EZrParserDefiniteAssignmentState semantic_da_declaration_state(SZrAstNode *statement) {
    if (statement != ZR_NULL &&
        statement->type == ZR_AST_VARIABLE_DECLARATION &&
        statement->data.variableDeclaration.value == ZR_NULL) {
        return ZR_PARSER_DEFINITE_ASSIGNMENT_UNINIT;
    }
    return ZR_PARSER_DEFINITE_ASSIGNMENT_INIT;
}

/** @brief 处理变量声明 fact 时先标成 UNINIT，使 initializer 内的自读仍看见未赋值；其他声明沿用 statement 状态。 */
static EZrParserDefiniteAssignmentState semantic_da_declaration_fact_state(SZrAstNode *statement) {
    if (statement != ZR_NULL && statement->type == ZR_AST_VARIABLE_DECLARATION) {
        return ZR_PARSER_DEFINITE_ASSIGNMENT_UNINIT;
    }
    return semantic_da_declaration_state(statement);
}

/** @brief 同步更新当前 fact 的可查询状态和它对应的路径状态槽。 */
static void semantic_da_apply_fact_state(void *state,
                                         const SZrSemanticDaAnalysis *analysis,
                                         TZrSize slot,
                                         SZrSemanticReferenceFact *fact,
                                         EZrParserDefiniteAssignmentState value) {
    fact->definiteAssignmentState = semantic_da_to_reference_state(value);
    fact->hasDefiniteAssignmentState = ZR_TRUE;
    ZrParser_DefiniteAssignment_Set(state, analysis->slotCount, slot, value);
}

/** @brief 读取当前路径的 READ 状态，并累计跨 worklist 访问的 join 结果。 */
static void semantic_da_read_fact_state(const void *state,
                                        const SZrSemanticDaAnalysis *analysis,
                                        const SZrFlowFact *owned,
                                        SZrSemanticReferenceFact *fact) {
    EZrParserDefiniteAssignmentState value =
            ZrParser_DefiniteAssignment_Get(state, analysis->slotCount, owned->slot);
    EZrParserDefiniteAssignmentState *joined = &analysis->readStates[owned->readIndex];

    if (analysis->readStateSeen[owned->readIndex]) {
        *joined = semantic_da_join_state(*joined, value);
    } else {
        *joined = value;
        analysis->readStateSeen[owned->readIndex] = ZR_TRUE;
    }
    fact->definiteAssignmentState = semantic_da_to_reference_state(value);
    fact->hasDefiniteAssignmentState = ZR_TRUE;
}

/** @brief 仅把成功 CFG 分析中见过的 READ 聚合状态写回相同事实。 */
static void semantic_da_apply_read_states(const SZrSemanticDaAnalysis *analysis) {
    SZrArray *facts = &analysis->file->context->referenceFacts;

    for (TZrSize readIndex = 0; readIndex < analysis->root->reads.length; readIndex++) {
        TZrSize factIndex = *(TZrSize *)ZrCore_Array_Get((SZrArray *)&analysis->root->reads, readIndex);
        SZrSemanticReferenceFact *fact = (SZrSemanticReferenceFact *)ZrCore_Array_Get(facts, factIndex);

        if (analysis->readStateSeen[readIndex]) {
            fact->definiteAssignmentState = semantic_da_to_reference_state(analysis->readStates[readIndex]);
            fact->hasDefiniteAssignmentState = ZR_TRUE;
        }
    }
}

/** @brief class/struct 方法的可执行体；抽象方法没有 body。 */
static SZrAstNode *semantic_da_method_body(SZrAstNode *node) {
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

/** @brief 事实落在某个成员方法体内时，类型声明语句不能再把它当成自己的 transfer。 */
static TZrBool semantic_da_fact_in_member_method(const SZrSemanticDaFile *file,
                                                 SZrAstNode *typeNode,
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
        SZrAstNode *body = semantic_da_method_body(members->nodes[index]);
        if (semantic_da_node_contains_fact(file, body, fact)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/**
 * @brief 按 statement 的已知表达式子节点或节点范围筛选本次 transfer 应消费的事实。
 * @note block、catch、switch-default 与 try 语句不直接归属事实；class/struct 不接收已落入方法体的事实。
 * TODO: parser 将 lambda body 保存在 initializer 内，compiler 会编译 block 并产生 READ facts；未列 statement 的范围回退仍可能把嵌套 lambda fact 归入外层 statement。先定闭包创建/调用的 DA 语义，再用合法嵌套 lambda fixture 核对 fact/query 边界。
 */
/* The AST index below replaces the historical range-only lambda fallback. */
static TZrBool semantic_da_fact_in_statement(const SZrSemanticDaFile *file,
                                             SZrAstNode *statement,
                                             const SZrSemanticReferenceFact *fact) {
    if (statement == ZR_NULL || fact == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (statement->type) {
        case ZR_AST_VARIABLE_DECLARATION:
            return (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION && fact->node == statement) ||
                   semantic_da_node_contains_fact(file, statement->data.variableDeclaration.pattern, fact) ||
                   semantic_da_node_contains_fact(file, statement->data.variableDeclaration.value, fact);
        case ZR_AST_EXPRESSION_STATEMENT:
            return semantic_da_node_contains_fact(file, statement->data.expressionStatement.expr, fact);
        case ZR_AST_RETURN_STATEMENT:
            return semantic_da_node_contains_fact(file, statement->data.returnStatement.expr, fact);
        case ZR_AST_THROW_STATEMENT:
            return semantic_da_node_contains_fact(file, statement->data.throwStatement.expr, fact);
        case ZR_AST_BREAK_CONTINUE_STATEMENT:
            return semantic_da_node_contains_fact(file, statement->data.breakContinueStatement.expr, fact);
        case ZR_AST_IF_EXPRESSION:
            return semantic_da_node_contains_fact(file, statement->data.ifExpression.condition, fact);
        case ZR_AST_WHILE_LOOP:
            return semantic_da_node_contains_fact(file, statement->data.whileLoop.cond, fact);
        case ZR_AST_FOR_LOOP:
            return semantic_da_node_contains_fact(file, statement->data.forLoop.cond, fact);
        case ZR_AST_FOREACH_LOOP:
            return semantic_da_node_contains_fact(file, statement->data.foreachLoop.expr, fact) ||
                   semantic_da_node_contains_fact(file, statement->data.foreachLoop.pattern, fact);
        case ZR_AST_SWITCH_EXPRESSION:
            return semantic_da_node_contains_fact(file, statement->data.switchExpression.expr, fact);
        case ZR_AST_SWITCH_CASE:
            return semantic_da_node_contains_fact(file, statement->data.switchCase.value, fact);
        case ZR_AST_BLOCK:
        case ZR_AST_CATCH_CLAUSE:
        case ZR_AST_SWITCH_DEFAULT:
        case ZR_AST_TRY_CATCH_FINALLY_STATEMENT:
            return ZR_FALSE;
        case ZR_AST_CLASS_DECLARATION:
        case ZR_AST_STRUCT_DECLARATION:
            return semantic_da_node_contains_fact(file, statement, fact) &&
                   !semantic_da_fact_in_member_method(file, statement, fact);
        case ZR_AST_FUNCTION_DECLARATION: {
            EZrSemanticDaAstMatch match =
                    ZrParser_SemanticDaAst_Match(&file->astIndex, statement, fact->node);
            return match == ZR_SEMANTIC_DA_AST_INCLUDED ||
                   (match == ZR_SEMANTIC_DA_AST_LEGACY &&
                    semantic_da_range_contains_range(&statement->data.functionDeclaration.nameLocation,
                                                     &fact->range));
        }
        default:
            return semantic_da_node_contains_fact(file, statement, fact);
    }
}

static int semantic_da_position_compare(const void *left, const void *right) {
    const SZrSemanticDaPosition *a = (const SZrSemanticDaPosition *)left;
    const SZrSemanticDaPosition *b = (const SZrSemanticDaPosition *)right;

    if (a->begin != b->begin) {
        return a->begin < b->begin ? -1 : 1;
    }
    if (a->factIndex != b->factIndex) {
        return a->factIndex < b->factIndex ? -1 : 1;
    }
    return 0;
}

static int semantic_da_fact_index_compare(const void *left, const void *right) {
    TZrSize a = *(const TZrSize *)left;
    TZrSize b = *(const TZrSize *)right;

    if (a == b) {
        return 0;
    }
    return a < b ? -1 : 1;
}

/** @brief First position at or after the given place in the preorder. */
static TZrSize semantic_da_first_position(const SZrSemanticDaFile *file, TZrSize begin) {
    TZrSize low = 0;
    TZrSize high = file->positionCount;

    while (low < high) {
        TZrSize middle = low + (high - low) / 2;
        if (file->positions[middle].begin < begin) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low;
}

/**
 * @brief Leaves in file->found, in fact order, every fact that semantic_da_fact_in_statement accepts, and others.
 * @note A fact with an AST node belongs to the statement only if the node lies in the statement's subtree.
 */
static void semantic_da_find_statement_facts(SZrSemanticDaFile *file, const SZrAstNode *statement) {
    TZrSize begin = 0;
    TZrSize end = ZR_MAX_SIZE;

    file->foundCount = 0;
    if (!ZrParser_SemanticDaAst_Interval(&file->astIndex, statement, &begin, &end)) {
        begin = 0;
        end = ZR_MAX_SIZE;
    }
    for (TZrSize position = semantic_da_first_position(file, begin);
         position < file->positionCount && file->positions[position].begin < end;
         position++) {
        file->found[file->foundCount++] = file->positions[position].factIndex;
    }
    for (TZrSize position = 0; position < file->unplacedCount; position++) {
        file->found[file->foundCount++] = file->unplaced[position];
    }
    if (file->foundCount > 1) {
        qsort(file->found, file->foundCount, sizeof(*file->found), semantic_da_fact_index_compare);
    }
}

/** @brief Collects a statement's facts and, for a simple declaration, the slot it declares. */
static TZrBool semantic_da_visit_statement(SZrFlowFacts *facts,
                                           SZrFlowRoot *root,
                                           SZrFlowStatement *flowStatement,
                                           SZrAstNode *statement,
                                           void *userData) {
    SZrSemanticDaFile *file = (SZrSemanticDaFile *)userData;

    semantic_da_find_statement_facts(file, statement);
    if (statement->type == ZR_AST_VARIABLE_DECLARATION &&
        statement->data.variableDeclaration.pattern != ZR_NULL &&
        statement->data.variableDeclaration.pattern->type == ZR_AST_IDENTIFIER_LITERAL) {
        TZrSize symbol;

        if (semantic_da_find_declared_symbol(file, statement, &symbol) &&
            !ZrParser_FlowRoot_AddSymbol(facts, root, symbol, &flowStatement->declaredSlot)) {
            return ZR_FALSE;
        }
    }
    for (TZrSize position = 0; position < file->foundCount; position++) {
        TZrSize factIndex = file->found[position];
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &file->context->referenceFacts, factIndex);

        if (semantic_da_fact_in_statement(file, statement, fact) &&
            !ZrParser_FlowRoot_AddFact(facts, root, factIndex)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/**
 * @brief 对一个 CFG statement 按引用事实顺序执行 declaration、read 与 write 状态转移。
 * @note 简单声明先重置 UNINIT，处理 initializer facts 后才按是否存在 initializer 置为 INIT。
 */
static void semantic_da_transfer_statement(SZrAstNode *statement, void *state, void *userData) {
    SZrSemanticDaAnalysis *analysis = (SZrSemanticDaAnalysis *)userData;
    const SZrFlowStatement *owner = ZrParser_FlowRoot_FindStatement(analysis->root, statement);

    if (state == ZR_NULL || owner == ZR_NULL) {
        return;
    }

    if (owner->declaredSlot != ZR_FLOW_NO_INDEX) {
        ZrParser_DefiniteAssignment_Set(state,
                                        analysis->slotCount,
                                        owner->declaredSlot,
                                        ZR_PARSER_DEFINITE_ASSIGNMENT_UNINIT);
    }

    for (TZrSize index = 0; index < owner->factCount; index++) {
        const SZrFlowFact *owned = ZrParser_FlowRoot_FactAt(analysis->root, owner->firstFact + index);
        SZrSemanticReferenceFact *fact = (SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &analysis->file->context->referenceFacts, owned->factIndex);
        EZrParserDefiniteAssignmentState value = ZR_PARSER_DEFINITE_ASSIGNMENT_INIT;

        if (fact->kind == ZR_SEMANTIC_REFERENCE_READ) {
            semantic_da_read_fact_state(state, analysis, owned, fact);
            continue;
        }
        if (fact->kind == ZR_SEMANTIC_REFERENCE_DECLARATION) {
            value = semantic_da_declaration_fact_state(statement);
        }
        semantic_da_apply_fact_state(state, analysis, owned->slot, fact, value);
    }

    if (owner->declaredSlot != ZR_FLOW_NO_INDEX && statement->data.variableDeclaration.value != ZR_NULL) {
        ZrParser_DefiniteAssignment_Set(state,
                                        analysis->slotCount,
                                        owner->declaredSlot,
                                        ZR_PARSER_DEFINITE_ASSIGNMENT_INIT);
    }
}

/**
 * @brief 为一个独立 CFG 根初始化该根的符号向量。
 * TODO: 当前所有槽都从 INIT 开始，局部声明再由 transfer 重置；核对跨函数/捕获/模块符号是否都应视作该根入口已初始化。
 */
static void semantic_da_init_entry(void *state, void *userData) {
    const SZrSemanticDaAnalysis *analysis = (const SZrSemanticDaAnalysis *)userData;

    ZrParser_DefiniteAssignment_InitState(state,
                                          analysis->slotCount,
                                          ZR_PARSER_DEFINITE_ASSIGNMENT_INIT);
}

/** @brief 把 definite-assignment 三值格的逐槽合并委托给通用 worklist 回调接口。 */
static TZrBool semantic_da_join(void *dst, const void *src, void *userData) {
    const SZrSemanticDaAnalysis *analysis = (const SZrSemanticDaAnalysis *)userData;

    return ZrParser_DefiniteAssignment_Join(dst, src, analysis->slotCount);
}

static TZrPtr semantic_da_alloc(const SZrSemanticContext *context, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(context->state->global, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
}

static void semantic_da_release(const SZrSemanticContext *context, TZrPtr buffer, TZrSize size) {
    if (buffer != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(context->state->global, buffer, size, ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
}

/** @brief 运行前向数据流并在成功后提交聚合 READ 状态；两份 read 缓冲在此分配和释放。 */
static TZrBool semantic_da_solve_root(const SZrSemanticDaFile *file,
                                      const SZrParserCfg *cfg,
                                      const SZrFlowRoot *root) {
    SZrSemanticContext *context = file->context;
    TZrSize readCount = root->reads.length;
    TZrSize stateSize = readCount * sizeof(EZrParserDefiniteAssignmentState);
    SZrParserDataflowResult result;
    SZrParserDataflowAnalysis analysis;
    SZrSemanticDaAnalysis semanticAnalysis;
    TZrBool ok = ZR_TRUE;

    semanticAnalysis.file = file;
    semanticAnalysis.root = root;
    semanticAnalysis.readStates = ZR_NULL;
    semanticAnalysis.readStateSeen = ZR_NULL;
    /* The solver does not accept an empty state. */
    semanticAnalysis.slotCount = root->symbols.length > 0 ? root->symbols.length : 1;
    if (readCount > 0) {
        semanticAnalysis.readStates =
                (EZrParserDefiniteAssignmentState *)semantic_da_alloc(context, stateSize);
        semanticAnalysis.readStateSeen = (TZrBool *)semantic_da_alloc(context, readCount * sizeof(TZrBool));
        ok = semanticAnalysis.readStates != ZR_NULL && semanticAnalysis.readStateSeen != ZR_NULL;
    }

    ZrParser_DataflowResult_Init(&result);
    if (ok) {
        if (readCount > 0) {
            ZrCore_Memory_RawSet(semanticAnalysis.readStateSeen, 0, readCount * sizeof(TZrBool));
        }
        analysis.direction = ZR_PARSER_DATAFLOW_FORWARD;
        analysis.stateSize = ZrParser_DefiniteAssignment_StateSize(semanticAnalysis.slotCount);
        analysis.initEntry = semantic_da_init_entry;
        analysis.join = semantic_da_join;
        analysis.transferStatement = semantic_da_transfer_statement;
        analysis.userData = &semanticAnalysis;
        ok = ZrParser_Dataflow_Run(context->state, cfg, &analysis, &result);
    }
    if (ok) {
        semantic_da_apply_read_states(&semanticAnalysis);
    }
    ZrParser_DataflowResult_Free(context->state, &result);
    semantic_da_release(context, semanticAnalysis.readStates, stateSize);
    semantic_da_release(context, semanticAnalysis.readStateSeen, readCount * sizeof(TZrBool));
    return ok;
}

/**
 * @brief 为一个 AST 分析根构建 CFG 与根表，再求解。
 * TODO: transfer 期间会即时改写 fact，而 LSP caller 忽略 FALSE 后仍物化/查询诊断；明确失败时部分 fact 是否可见及应由哪层截断发布。
 */
static TZrBool semantic_da_run_cfg_for_root(SZrSemanticDaFile *file, SZrAstNode *rootNode) {
    SZrState *state = file->context->state;
    SZrParserCfg cfg;
    SZrFlowRoot root;
    TZrBool ok;

    if (file->flow.symbolCount == 0) {
        return ZR_TRUE;
    }

    ZrCore_Memory_RawSet(&root, 0, sizeof(root));
    ZrParser_Cfg_Init(state, &cfg);
    ok = ZrParser_Cfg_BuildWithSemanticContext(state, &cfg, rootNode, file->context) &&
         ZrParser_FlowRoot_Build(&file->flow, &cfg, semantic_da_visit_statement, file, &root) &&
         semantic_da_solve_root(file, &cfg, &root);
    ZrParser_FlowRoot_Free(&file->flow, &root);
    ZrParser_Cfg_Free(state, &cfg);
    return ok;
}

/**
 * @brief 为 script、function、独立 block，以及调用方传入的方法体 block 运行 CFG。
 * @note class/struct 方法体由 VisitCfgRoots 以 body block 传入，不再包进类型声明语句。
 */
static TZrBool semantic_da_resolve_cfg_root(SZrAstNode *root, void *userData) {
    SZrSemanticDaFile *file = (SZrSemanticDaFile *)userData;

    if (root->type != ZR_AST_SCRIPT && root->type != ZR_AST_FUNCTION_DECLARATION &&
        root->type != ZR_AST_BLOCK) {
        SZrAstNode wrapper = {0};
        SZrAstNodeArray statements = {0};
        statements.nodes = &root;
        statements.count = 1;
        wrapper.type = ZR_AST_SCRIPT;
        wrapper.location = root->location;
        wrapper.data.script.statements = &statements;
        return semantic_da_run_cfg_for_root(file, &wrapper);
    }
    return semantic_da_run_cfg_for_root(file, root);
}

static void semantic_da_file_free(SZrSemanticDaFile *file) {
    TZrSize count = file->flow.factCount;

    semantic_da_release(file->context, file->positions, count * sizeof(*file->positions));
    semantic_da_release(file->context, file->unplaced, count * sizeof(*file->unplaced));
    semantic_da_release(file->context, file->found, count * sizeof(*file->found));
    ZrParser_FlowFacts_Free(&file->flow);
    ZrParser_SemanticDaAst_Free(&file->astIndex);
}

static TZrBool semantic_da_file_build(SZrSemanticDaFile *file, SZrAstNode *root) {
    SZrSemanticContext *context = file->context;
    TZrSize count;

    if (!ZrParser_SemanticDaAst_Build(context->state, root, &file->astIndex) ||
        !ZrParser_FlowFacts_Init(context, &file->flow)) {
        return ZR_FALSE;
    }
    count = file->flow.factCount;
    if (count == 0) {
        return ZR_TRUE;
    }
    if (count > ZR_MAX_SIZE / sizeof(*file->positions)) {
        return ZR_FALSE;
    }
    file->positions = (SZrSemanticDaPosition *)semantic_da_alloc(context, count * sizeof(*file->positions));
    file->unplaced = (TZrSize *)semantic_da_alloc(context, count * sizeof(*file->unplaced));
    file->found = (TZrSize *)semantic_da_alloc(context, count * sizeof(*file->found));
    if (file->positions == ZR_NULL || file->unplaced == ZR_NULL || file->found == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize factIndex = 0; factIndex < count; factIndex++) {
        const SZrSemanticReferenceFact *fact = (const SZrSemanticReferenceFact *)ZrCore_Array_Get(
                &context->referenceFacts, factIndex);
        SZrSemanticDaPosition position;
        TZrSize end;

        if (file->flow.symbolByFact[factIndex] == ZR_FLOW_NO_INDEX) {
            continue;
        }
        if (ZrParser_SemanticDaAst_Interval(&file->astIndex, fact->node, &position.begin, &end)) {
            position.factIndex = factIndex;
            file->positions[file->positionCount++] = position;
        } else {
            file->unplaced[file->unplacedCount++] = factIndex;
        }
    }
    qsort(file->positions, file->positionCount, sizeof(*file->positions), semantic_da_position_compare);
    return ZR_TRUE;
}

/**
 * @brief 用 AST 的前向 CFG 合并 resolved reference facts 的 definite-assignment 状态。
 * @pre context、referenceFacts 与 root 在整个调用期间保持有效；函数借用它们，并会修改匹配 fact 的状态字段。
 * @return 输入无效或任一分配、CFG、dataflow 失败时返回 FALSE。
 */
TZrBool ZrParser_SemanticFacts_ResolveControlFlowDefiniteAssignments(
        SZrSemanticContext *context,
        SZrAstNode *root) {
    SZrSemanticDaFile file;
    TZrBool ok;

    if (context == ZR_NULL ||
        context->state == ZR_NULL ||
        root == ZR_NULL ||
        !context->referenceFacts.isValid) {
        return ZR_FALSE;
    }

    ZrCore_Memory_RawSet(&file, 0, sizeof(file));
    file.context = context;
    file.flow.context = context;
    ZrParser_SemanticDaAst_Init(&file.astIndex);
    ok = semantic_da_file_build(&file, root) &&
         ZrParser_SemanticDaAst_VisitCfgRoots(&file.astIndex, semantic_da_resolve_cfg_root, &file);
    semantic_da_file_free(&file);
    return ok;
}
