/* AOTIR to platform IR for side-effect-free integer functions. */
#include "zr_vm_core/aot_ir_machine.h"

#include <stdlib.h>
#include <string.h>

#define VALUE_NONE ZR_MIR_ID_NONE

typedef struct ScalarName {
    TZrUInt32 id;       /* AOTIR value or block id */
    TZrUInt32 machine;  /* register, or MIR block */
    TZrUInt32 index;    /* defining instruction, or AOTIR block index */
} ScalarName;

typedef struct ScalarLowering {
    const SZrAotIrModule *module;
    const SZrAotIrFunction *source;
    TZrExecIrTypeToken integerType;
    SZrMirFunction *target;
    ScalarName *values;
    ScalarName *blocks;
    TZrUInt32 fault;
    SZrAotIrDiagnostic *diagnostic;
} ScalarLowering;

static EZrAotIrStatus scalar_fail(ScalarLowering *l, EZrAotIrStatus status, TZrUInt32 instructionId,
                                  TZrUInt64 expected, TZrUInt64 actual) {
    if (l->diagnostic != ZR_NULL) {
        memset(l->diagnostic, 0, sizeof(*l->diagnostic));
        l->diagnostic->status = status;
        l->diagnostic->functionId = l->source != ZR_NULL ? l->source->id : 0u;
        l->diagnostic->instructionId = instructionId;
        l->diagnostic->expected = expected;
        l->diagnostic->actual = actual;
    }
    return status;
}

static int scalar_name_order(const void *left, const void *right) {
    TZrUInt32 a = ((const ScalarName *)left)->id, b = ((const ScalarName *)right)->id;
    return a < b ? -1 : a > b;
}

static const ScalarName *scalar_find(const ScalarName *names, TZrUInt32 count, TZrUInt32 id) {
    ScalarName key;
    key.id = id;
    return count == 0u ? ZR_NULL : (const ScalarName *)bsearch(&key, names, count, sizeof(key), scalar_name_order);
}

static TZrBool scalar_is_unary_copy(TZrUInt32 opcode) {
    return (TZrBool)(opcode == ZR_EXEC_IR_OPCODE_COPY || opcode == ZR_EXEC_IR_OPCODE_MOVE ||
                     opcode == ZR_EXEC_IR_OPCODE_CONVERT);
}

/* Operand and result counts are fixed by the opcode; types are i64 except for comparisons. */
static EZrAotIrStatus scalar_check_instruction(ScalarLowering *l, const SZrAotIrInstruction *in) {
    TZrUInt32 operands = 0u, results = 1u;
    TZrBool integer = ZR_TRUE;

    switch ((EZrExecIrOpcode)in->opcode) {
        case ZR_EXEC_IR_OPCODE_NOP: results = 0u; integer = ZR_FALSE; break;
        case ZR_EXEC_IR_OPCODE_CONSTANT: break;
        case ZR_EXEC_IR_OPCODE_PHI: operands = in->operands.count; break;
        case ZR_EXEC_IR_OPCODE_COPY:
        case ZR_EXEC_IR_OPCODE_MOVE:
        case ZR_EXEC_IR_OPCODE_CONVERT:
        case ZR_EXEC_IR_OPCODE_NEG: operands = 1u; break;
        case ZR_EXEC_IR_OPCODE_ADD:
        case ZR_EXEC_IR_OPCODE_SUB:
        case ZR_EXEC_IR_OPCODE_MUL:
        case ZR_EXEC_IR_OPCODE_DIV: operands = 2u; break;
        case ZR_EXEC_IR_OPCODE_COMPARE: operands = 2u; integer = ZR_FALSE; break;
        case ZR_EXEC_IR_OPCODE_BRANCH: results = 0u; integer = ZR_FALSE; break;
        case ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH:
        case ZR_EXEC_IR_OPCODE_SWITCH: operands = 1u; results = 0u; integer = ZR_FALSE; break;
        case ZR_EXEC_IR_OPCODE_RETURN: operands = 1u; results = 0u; break;
        default: return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, 0u, in->opcode);
    }
    if (in->operands.count != operands || in->results.count != results) {
        return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, operands, in->operands.count);
    }
    if (integer && in->typeToken != l->integerType) {
        return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, l->integerType, in->typeToken);
    }
    if ((in->flags & ~ZR_EXEC_IR_FLAG_MAY_THROW) != 0u || in->memoryIn.count != 0u || in->memoryOut.count != 0u ||
        in->bindingRow != 0u) {
        return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, 0u, in->flags);
    }
    if (in->opcode == ZR_EXEC_IR_OPCODE_CONSTANT) {
        const SZrExecIrConstant *constant;
        if (in->layoutId >= l->module->constantCount) {
            return scalar_fail(l, ZR_AOT_IR_INVALID_RANGE, in->id, l->module->constantCount, in->layoutId);
        }
        constant = &l->module->constantPool[in->layoutId];
        if (constant->flags != 0u || constant->typeToken != l->integerType) {
            return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, l->integerType, constant->typeToken);
        }
    }
    return ZR_AOT_IR_OK;
}

static EZrAotIrStatus scalar_check_function(ScalarLowering *l) {
    const SZrAotIrModule *module = l->module;
    const SZrAotIrFunction *f = l->source;
    const TZrUInt64 effects = module->contract.declaredEffects | f->contract.declaredEffects;

    if (module->flags != 0u || module->target.requiredCapabilities != 0u ||
        module->contract.requiredCapabilities != 0u || f->contract.requiredCapabilities != 0u ||
        (effects & ~(TZrUInt64)ZR_EXECUTION_EFFECT_THROW) != 0u || f->memoryTokenCount != 0u ||
        f->gcRootCount != 0u || f->deoptAggregateCount != 0u || f->relocationCount != 0u) {
        return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, 0u, 0u, 1u);
    }
    for (TZrUInt32 i = 0u; i < f->instructionCount; ++i) {
        EZrAotIrStatus status = scalar_check_instruction(l, &f->instructions[i]);
        if (status != ZR_AOT_IR_OK) return status;
    }
    return ZR_AOT_IR_OK;
}

static EZrAotIrStatus scalar_assign_names(ScalarLowering *l) {
    const SZrAotIrFunction *f = l->source;
    TZrUInt32 count = 0u;

    l->values = (ScalarName *)calloc((size_t)f->resultCount + 1u, sizeof(*l->values));
    l->blocks = (ScalarName *)calloc((size_t)f->blockCount + 1u, sizeof(*l->blocks));
    if (l->values == ZR_NULL || l->blocks == ZR_NULL) {
        return scalar_fail(l, ZR_AOT_IR_OUT_OF_MEMORY, 0u, 1u, 0u);
    }
    for (TZrUInt32 i = 0u; i < f->instructionCount; ++i) {
        const SZrAotIrInstruction *in = &f->instructions[i];
        if (in->results.count == 0u) continue;
        /* Results may not share pool entries, so count cannot pass resultCount. */
        if (count == f->resultCount) return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, count, count + 1u);
        l->values[count].id = f->resultPool[in->results.offset];
        l->values[count].index = i;
        l->values[count].machine = ZrCore_MachineIr_NewReg(
                l->target, in->opcode == ZR_EXEC_IR_OPCODE_COMPARE ? ZR_MIR_TYPE_I1 : ZR_MIR_TYPE_I64);
        ++count;
    }
    if (count != f->resultCount) return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, 0u, f->resultCount, count);
    qsort(l->values, count, sizeof(*l->values), scalar_name_order);
    for (TZrUInt32 i = 1u; i < count; ++i) {
        if (l->values[i].id == l->values[i - 1u].id) {
            return scalar_fail(l, ZR_AOT_IR_DUPLICATE_ID, f->instructions[l->values[i].index].id, 1u, 2u);
        }
    }
    for (TZrUInt32 i = 0u; i < f->blockCount; ++i) {
        l->blocks[i].id = f->blocks[i].id;
        l->blocks[i].index = i;
        l->blocks[i].machine = ZrCore_MachineIr_NewBlock(l->target);
    }
    qsort(l->blocks, f->blockCount, sizeof(*l->blocks), scalar_name_order);
    return ZR_AOT_IR_OK;
}

static TZrUInt32 scalar_value(const ScalarLowering *l, TZrUInt32 id) {
    const ScalarName *name = scalar_find(l->values, l->source->resultCount, id);
    return name != ZR_NULL ? name->machine : VALUE_NONE;
}

static TZrUInt32 scalar_operand(const ScalarLowering *l, const SZrAotIrInstruction *in, TZrUInt32 index) {
    return scalar_value(l, l->source->operandPool[in->operands.offset + index]);
}

static TZrBool scalar_is_condition(const ScalarLowering *l, TZrUInt32 reg) {
    return (TZrBool)(l->target->regTypes[reg] == ZR_MIR_TYPE_I1);
}

/* Comparisons used as integers are 0 or 1. */
static TZrUInt32 scalar_integer(ScalarLowering *l, TZrUInt32 reg) {
    SZrMirInstruction *out;
    TZrUInt32 wide;

    if (!scalar_is_condition(l, reg)) return reg;
    wide = ZrCore_MachineIr_NewReg(l->target, ZR_MIR_TYPE_I64);
    out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_ZEXT, ZR_MIR_TYPE_I64);
    out->sourceType = ZR_MIR_TYPE_I1;
    out->dst = wide;
    out->a = ZrCore_MachineIr_Reg(reg);
    return wide;
}

static void scalar_branch(ScalarLowering *l, TZrUInt32 target) {
    ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_BR, ZR_MIR_TYPE_VOID)->target0 = target;
}

static void scalar_move(ScalarLowering *l, TZrUInt32 dst, SZrMirOperand source) {
    SZrMirInstruction *out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_MOV, l->target->regTypes[dst]);
    out->dst = dst;
    out->a = source;
}

static TZrUInt32 scalar_compare(ScalarLowering *l, EZrMirPredicate predicate, TZrUInt32 left, SZrMirOperand right) {
    TZrUInt32 result = ZrCore_MachineIr_NewReg(l->target, ZR_MIR_TYPE_I1);
    SZrMirInstruction *out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_ICMP, ZR_MIR_TYPE_I64);
    out->predicate = predicate;
    out->dst = result;
    out->a = ZrCore_MachineIr_Reg(left);
    out->b = right;
    return result;
}

/* Leaves through the fault exit when condition holds, else continues in a new block. */
static void scalar_fault_if(ScalarLowering *l, TZrUInt32 condition) {
    TZrUInt32 next = ZrCore_MachineIr_NewBlock(l->target);
    SZrMirInstruction *out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
    out->a = ZrCore_MachineIr_Reg(condition);
    out->target0 = l->fault;
    out->target1 = next;
    ZrCore_MachineIr_BeginBlock(l->target, next);
}

static void scalar_checked(ScalarLowering *l, EZrMirOpcode opcode, TZrUInt32 dst, SZrMirOperand left, TZrUInt32 right) {
    TZrUInt32 overflow = ZrCore_MachineIr_NewReg(l->target, ZR_MIR_TYPE_I1);
    SZrMirInstruction *out = ZrCore_MachineIr_Append(l->target, opcode, ZR_MIR_TYPE_I64);
    out->dst = dst;
    out->dst2 = overflow;
    out->a = left;
    out->b = ZrCore_MachineIr_Reg(right);
    scalar_fault_if(l, overflow);
}

static void scalar_divide(ScalarLowering *l, TZrUInt32 dst, TZrUInt32 left, TZrUInt32 right) {
    TZrUInt32 minimum, minusOne, both = ZrCore_MachineIr_NewReg(l->target, ZR_MIR_TYPE_I1);
    SZrMirInstruction *out;

    scalar_fault_if(l, scalar_compare(l, ZR_MIR_EQ, right, ZrCore_MachineIr_Imm(0)));
    minimum = scalar_compare(l, ZR_MIR_EQ, left, ZrCore_MachineIr_Imm(INT64_MIN));
    minusOne = scalar_compare(l, ZR_MIR_EQ, right, ZrCore_MachineIr_Imm(-1));
    out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_AND, ZR_MIR_TYPE_I1);
    out->dst = both;
    out->a = ZrCore_MachineIr_Reg(minimum);
    out->b = ZrCore_MachineIr_Reg(minusOne);
    scalar_fault_if(l, both);
    out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_SDIV, ZR_MIR_TYPE_I64);
    out->dst = dst;
    out->a = ZrCore_MachineIr_Reg(left);
    out->b = ZrCore_MachineIr_Reg(right);
}

/* Block to jump to for one CFG edge.  An edge into phis gets its own block, begun
 * later by scalar_emit_edges, because the copies must run on that edge only. */
typedef struct ScalarEdge {
    TZrUInt32 machine;
    TZrUInt32 blockIndex;
} ScalarEdge;

static TZrBool scalar_has_phi(const ScalarLowering *l, TZrUInt32 blockIndex) {
    const SZrAotIrBlock *block = &l->source->blocks[blockIndex];
    return (TZrBool)(block->instructions.count != 0u &&
                     l->source->instructions[block->instructions.offset].opcode == ZR_EXEC_IR_OPCODE_PHI);
}

static ScalarEdge scalar_edge(ScalarLowering *l, TZrUInt32 successorId) {
    const ScalarName *block = scalar_find(l->blocks, l->source->blockCount, successorId);
    ScalarEdge edge = {VALUE_NONE, VALUE_NONE};
    if (block == ZR_NULL) return edge;
    edge.blockIndex = block->index;
    edge.machine = scalar_has_phi(l, block->index) ? ZrCore_MachineIr_NewBlock(l->target) : block->machine;
    return edge;
}

/* Phis read their inputs in parallel, so every input is copied before any phi is written. */
static EZrAotIrStatus scalar_emit_edge(ScalarLowering *l, TZrUInt32 predecessorId, ScalarEdge edge) {
    const SZrAotIrFunction *f = l->source;
    const SZrAotIrBlock *block = &f->blocks[edge.blockIndex];
    const SZrAotIrInstruction *phis = &f->instructions[block->instructions.offset];
    TZrUInt32 count = 0u;
    TZrUInt32 *copies;

    if (!scalar_has_phi(l, edge.blockIndex)) return ZR_AOT_IR_OK;
    while (count < block->instructions.count && phis[count].opcode == ZR_EXEC_IR_OPCODE_PHI) ++count;
    copies = (TZrUInt32 *)malloc(count * sizeof(*copies));
    if (copies == ZR_NULL) return scalar_fail(l, ZR_AOT_IR_OUT_OF_MEMORY, 0u, 1u, 0u);
    ZrCore_MachineIr_BeginBlock(l->target, edge.machine);
    for (TZrUInt32 i = 0u; i < count; ++i) {
        TZrUInt32 value = VALUE_NONE;
        for (TZrUInt32 j = 0u; j < phis[i].phiIncoming.count; ++j) {
            const SZrAotIrPhiIncoming *incoming = &f->phiIncomingPool[phis[i].phiIncoming.offset + j];
            if (incoming->predecessorBlockId == predecessorId) value = scalar_value(l, incoming->valueId);
        }
        if (value == VALUE_NONE) {
            free(copies);
            return scalar_fail(l, ZR_AOT_IR_INVALID_CFG, phis[i].id, predecessorId, 0u);
        }
        value = scalar_integer(l, value);
        copies[i] = ZrCore_MachineIr_NewReg(l->target, ZR_MIR_TYPE_I64);
        scalar_move(l, copies[i], ZrCore_MachineIr_Reg(value));
    }
    for (TZrUInt32 i = 0u; i < count; ++i) {
        scalar_move(l, scalar_value(l, f->resultPool[phis[i].results.offset]), ZrCore_MachineIr_Reg(copies[i]));
    }
    free(copies);
    scalar_branch(l, scalar_find(l->blocks, f->blockCount, block->id)->machine);
    return ZR_AOT_IR_OK;
}

static EZrAotIrStatus scalar_emit_terminator(ScalarLowering *l, const SZrAotIrBlock *block,
                                             const SZrAotIrInstruction *in) {
    const TZrUInt32 *successors = &l->source->successorPool[in->successors.offset];
    const TZrUInt32 count = in->successors.count;
    EZrAotIrStatus status = ZR_AOT_IR_OK;
    ScalarEdge *edges;
    SZrMirInstruction *out;
    TZrUInt32 value;

    if (count == 0u || (in->opcode == ZR_EXEC_IR_OPCODE_BRANCH && count != 1u) ||
        (in->opcode == ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH && count != 2u)) {
        return scalar_fail(l, ZR_AOT_IR_INVALID_CFG, in->id, 1u, count);
    }
    edges = (ScalarEdge *)malloc(count * sizeof(*edges));
    if (edges == ZR_NULL) return scalar_fail(l, ZR_AOT_IR_OUT_OF_MEMORY, in->id, 1u, 0u);
    for (TZrUInt32 i = 0u; i < count; ++i) {
        edges[i] = scalar_edge(l, successors[i]);
        if (edges[i].blockIndex == VALUE_NONE) {
            free(edges);
            return scalar_fail(l, ZR_AOT_IR_INVALID_CFG, in->id, successors[i], 0u);
        }
    }
    if (count == 1u) {
        scalar_branch(l, edges[0].machine);
    } else if (in->opcode == ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH) {
        value = scalar_operand(l, in, 0u);
        if (!scalar_is_condition(l, value)) value = scalar_compare(l, ZR_MIR_NE, value, ZrCore_MachineIr_Imm(0));
        out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
        out->a = ZrCore_MachineIr_Reg(value);
        out->target0 = edges[0].machine;
        out->target1 = edges[1].machine;
    } else {
        /* Selectors past the end, negative ones included, take the last successor. */
        value = scalar_integer(l, scalar_operand(l, in, 0u));
        out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_SWITCH, ZR_MIR_TYPE_I64);
        out->a = ZrCore_MachineIr_Reg(value);
        out->target0 = edges[count - 1u].machine;
        for (TZrUInt32 i = 0u; i + 1u < count; ++i) {
            ZrCore_MachineIr_AppendExtra(l->target, ZrCore_MachineIr_Imm((TZrInt64)i), ZR_MIR_TYPE_I64,
                                         edges[i].machine);
        }
    }
    for (TZrUInt32 i = 0u; i < count && status == ZR_AOT_IR_OK; ++i) {
        status = scalar_emit_edge(l, block->id, edges[i]);
    }
    free(edges);
    return status;
}

static EZrAotIrStatus scalar_emit_compare(ScalarLowering *l, const SZrAotIrInstruction *in, TZrUInt32 dst) {
    TZrUInt32 left = scalar_integer(l, scalar_operand(l, in, 0u));
    TZrUInt32 right = scalar_integer(l, scalar_operand(l, in, 1u));
    EZrMirPredicate predicate;
    SZrMirInstruction *out;

    switch (in->typeToken) {
        case ZR_EXEC_IR_COMPARE_KIND_EQUAL: predicate = ZR_MIR_EQ; break;
        case ZR_EXEC_IR_COMPARE_KIND_NOT_EQUAL: predicate = ZR_MIR_NE; break;
        case ZR_EXEC_IR_COMPARE_KIND_LESS: predicate = ZR_MIR_SLT; break;
        case ZR_EXEC_IR_COMPARE_KIND_LESS_EQUAL: predicate = ZR_MIR_SLE; break;
        case ZR_EXEC_IR_COMPARE_KIND_GREATER: predicate = ZR_MIR_SGT; break;
        case ZR_EXEC_IR_COMPARE_KIND_GREATER_EQUAL: predicate = ZR_MIR_SGE; break;
        default: return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, in->id, 0u, in->typeToken);
    }
    out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_ICMP, ZR_MIR_TYPE_I64);
    out->predicate = predicate;
    out->dst = dst;
    out->a = ZrCore_MachineIr_Reg(left);
    out->b = ZrCore_MachineIr_Reg(right);
    return ZR_AOT_IR_OK;
}

static void scalar_emit_return(ScalarLowering *l, const SZrAotIrInstruction *in) {
    TZrUInt32 value = scalar_integer(l, scalar_operand(l, in, 0u));
    SZrMirInstruction *out = ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_STORE, ZR_MIR_TYPE_I64);
    out->a = ZrCore_MachineIr_Reg(value);
    out->b = ZrCore_MachineIr_Reg(0u);
    ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_RET, ZR_MIR_TYPE_I32)->a = ZrCore_MachineIr_Imm(1);
}

static EZrAotIrStatus scalar_emit_instruction(ScalarLowering *l, const SZrAotIrBlock *block,
                                              const SZrAotIrInstruction *in) {
    TZrUInt32 dst = in->results.count != 0u ? scalar_value(l, l->source->resultPool[in->results.offset]) : VALUE_NONE;
    TZrUInt32 left, right;

    if (in->opcode != ZR_EXEC_IR_OPCODE_PHI) {
        for (TZrUInt32 i = 0u; i < in->operands.count; ++i) {
            if (scalar_operand(l, in, i) == VALUE_NONE) {
                return scalar_fail(l, ZR_AOT_IR_INVALID_ID, in->id, 1u, l->source->operandPool[in->operands.offset + i]);
            }
        }
    }
    if (scalar_is_unary_copy(in->opcode)) {
        scalar_move(l, dst, ZrCore_MachineIr_Reg(scalar_integer(l, scalar_operand(l, in, 0u))));
        return ZR_AOT_IR_OK;
    }
    switch ((EZrExecIrOpcode)in->opcode) {
        case ZR_EXEC_IR_OPCODE_NOP:
        case ZR_EXEC_IR_OPCODE_PHI: /* written on the incoming edges */
            return ZR_AOT_IR_OK;
        case ZR_EXEC_IR_OPCODE_CONSTANT: {
            TZrInt64 bits;
            memcpy(&bits, &l->module->constantPool[in->layoutId].bits, sizeof(bits));
            scalar_move(l, dst, ZrCore_MachineIr_Imm(bits));
            return ZR_AOT_IR_OK;
        }
        case ZR_EXEC_IR_OPCODE_NEG:
            right = scalar_integer(l, scalar_operand(l, in, 0u));
            scalar_checked(l, ZR_MIR_OP_SSUB_OVERFLOW, dst, ZrCore_MachineIr_Imm(0), right);
            return ZR_AOT_IR_OK;
        case ZR_EXEC_IR_OPCODE_COMPARE:
            return scalar_emit_compare(l, in, dst);
        case ZR_EXEC_IR_OPCODE_RETURN:
            scalar_emit_return(l, in);
            return ZR_AOT_IR_OK;
        case ZR_EXEC_IR_OPCODE_BRANCH:
        case ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH:
        case ZR_EXEC_IR_OPCODE_SWITCH:
            return scalar_emit_terminator(l, block, in);
        default:
            break;
    }
    left = scalar_integer(l, scalar_operand(l, in, 0u));
    right = scalar_integer(l, scalar_operand(l, in, 1u));
    if (in->opcode == ZR_EXEC_IR_OPCODE_DIV) {
        scalar_divide(l, dst, left, right);
    } else {
        scalar_checked(l,
                       in->opcode == ZR_EXEC_IR_OPCODE_ADD   ? ZR_MIR_OP_SADD_OVERFLOW
                       : in->opcode == ZR_EXEC_IR_OPCODE_SUB ? ZR_MIR_OP_SSUB_OVERFLOW
                                                             : ZR_MIR_OP_SMUL_OVERFLOW,
                       dst, ZrCore_MachineIr_Reg(left), right);
    }
    return ZR_AOT_IR_OK;
}

static EZrAotIrStatus scalar_emit_body(ScalarLowering *l) {
    const SZrAotIrFunction *f = l->source;
    TZrUInt32 prologue = ZrCore_MachineIr_NewBlock(l->target);
    TZrUInt32 entry = VALUE_NONE;

    l->fault = ZrCore_MachineIr_NewBlock(l->target);
    for (TZrUInt32 i = 0u; i < f->blockCount; ++i) {
        if ((f->blocks[i].flags & ZR_EXEC_IR_BLOCK_FLAG_ENTRY) != 0u) {
            entry = scalar_find(l->blocks, f->blockCount, f->blocks[i].id)->machine;
        }
        if ((f->blocks[i].flags & ~(ZR_EXEC_IR_BLOCK_FLAG_ENTRY | ZR_EXEC_IR_BLOCK_FLAG_COLD)) != 0u) {
            return scalar_fail(l, ZR_AOT_IR_UNSUPPORTED, f->blocks[i].terminatorInstructionId, 0u, f->blocks[i].flags);
        }
    }
    if (entry == VALUE_NONE) return scalar_fail(l, ZR_AOT_IR_INVALID_CFG, 0u, 1u, 0u);
    /* A loop may return to the AOTIR entry, which the platform IR entry does not allow. */
    ZrCore_MachineIr_BeginBlock(l->target, prologue);
    scalar_branch(l, entry);
    for (TZrUInt32 i = 0u; i < f->blockCount; ++i) {
        const SZrAotIrBlock *block = &f->blocks[i];
        ZrCore_MachineIr_BeginBlock(l->target, scalar_find(l->blocks, f->blockCount, block->id)->machine);
        for (TZrUInt32 j = 0u; j < block->instructions.count; ++j) {
            EZrAotIrStatus status =
                    scalar_emit_instruction(l, block, &f->instructions[block->instructions.offset + j]);
            if (status != ZR_AOT_IR_OK) return status;
        }
    }
    ZrCore_MachineIr_BeginBlock(l->target, l->fault);
    ZrCore_MachineIr_Append(l->target, ZR_MIR_OP_RET, ZR_MIR_TYPE_I32)->a = ZrCore_MachineIr_Imm(0);
    return ZR_AOT_IR_OK;
}

EZrAotIrStatus ZrCore_AotIr_LowerScalarToMachineIr(const SZrAotIrModule *module,
                                                   TZrUInt32 functionId,
                                                   const TZrChar *symbol,
                                                   SZrMirModule *machine,
                                                   SZrAotIrDiagnostic *diagnostic) {
    static const EZrMirType PARAMETERS[1] = {ZR_MIR_TYPE_PTR};
    ScalarLowering l;
    SZrAotIrCallableAbi abi;
    SZrMachineDiagnostic machineDiagnostic;
    EZrMachineStatus machineStatus;
    EZrAotIrStatus status;

    memset(&l, 0, sizeof(l));
    l.diagnostic = diagnostic;
    if (symbol == ZR_NULL || symbol[0] == '\0' || machine == ZR_NULL) {
        return scalar_fail(&l, ZR_AOT_IR_INVALID_ARGUMENT, 0u, 1u, 0u);
    }
    status = ZrCore_AotIr_RequireExecutableAbi(module, functionId, &abi, diagnostic);
    if (status != ZR_AOT_IR_OK) return status;
    l.module = module;
    l.integerType = abi.returnTypeToken;
    for (TZrUInt32 i = 0u; i < module->functionCount; ++i) {
        if (module->functions[i].id == functionId) l.source = &module->functions[i];
    }
    if (l.source == ZR_NULL || abi.kind != ZR_AOT_IR_CALLABLE_ABI_NOARGS_I64) {
        return scalar_fail(&l, ZR_AOT_IR_UNSUPPORTED, 0u, ZR_AOT_IR_CALLABLE_ABI_NOARGS_I64, abi.kind);
    }
    status = scalar_check_function(&l);
    if (status != ZR_AOT_IR_OK) return status;
    l.target = ZrCore_MachineIr_AddFunction(machine, symbol, ZR_TRUE, ZR_MIR_TYPE_I32, PARAMETERS, 1u);
    if (l.target == ZR_NULL) {
        return scalar_fail(&l, machine->outOfMemory ? ZR_AOT_IR_OUT_OF_MEMORY : ZR_AOT_IR_DUPLICATE_ID, 0u, 1u, 0u);
    }
    status = scalar_assign_names(&l);
    if (status == ZR_AOT_IR_OK) status = scalar_emit_body(&l);
    free(l.values);
    free(l.blocks);
    if (status != ZR_AOT_IR_OK) return status;
    /* Also proves that every value is defined on every path to its uses. */
    machineStatus = ZrCore_MachineIr_Verify(machine, &machineDiagnostic);
    if (machineStatus != ZR_MACHINE_OK) {
        return scalar_fail(&l,
                           machineStatus == ZR_MACHINE_OUT_OF_MEMORY ? ZR_AOT_IR_OUT_OF_MEMORY : ZR_AOT_IR_INVALID_CFG,
                           0u, ZR_MACHINE_OK, machineStatus);
    }
    return ZR_AOT_IR_OK;
}
